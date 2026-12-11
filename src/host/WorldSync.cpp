#include "host/WorldSync.h"

#include "host/StyleUiForm.h"
#include "host/WorldMarks.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/server/ServerStoppingEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/network/packet/Packet.h"
#include "ll/api/service/Bedrock.h"
#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/deps/core/utility/ReadOnlyBinaryStream.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/platform/UUID.h"
#include "mc/server/ServerPlayer.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"
#include "mod/Glow.h"

#ifdef GLOW_CLIENT
#include "ClientStyleStore.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include <random>
#endif

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace glow::sync {
namespace {

using ll::network::PacketBase;
using ll::network::PacketHandlerBase;
using ll::network::PacketSide;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

auto invalidPacket() {
    return nonstd::make_unexpected(
        Bedrock::ErrorInfo<std::error_code>{std::make_error_code(std::errc::bad_message)}
    );
}

struct Hello final : PacketBase<Hello> {
    static constexpr std::string_view CustomPacketId{"glow:observer_hello"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Server};
    static constexpr bool             Optional{true};

    uint64_t nonce{};

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto value = stream.getUnsignedInt64();
        if (!value || *value == 0) return invalidPacket();
        nonce = *value;
        return stream.ensureReadCompleted();
    }
};

struct Update final : PacketBase<Update> {
    static constexpr std::string_view CustomPacketId{"glow:observer_update"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Client};
    static constexpr bool             Optional{true};

    uint64_t                         nonce{};
    uint64_t                         sequence{};
    uint32_t                         flags{};
    core::OutlineSettings            settings{};
    std::vector<core::RuntimeChange> changes;

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedInt64(sequence, "sequence", nullptr);
        stream.writeUnsignedVarInt(
            flags | (settings.darkEdge ? core::kSyncDarkEdgeFlag : 0) | (settings.halo ? core::kSyncHaloFlag : 0),
            "flags",
            nullptr
        );
        stream.writeUnsignedVarInt(settings.maxTargets, "maxTargets", nullptr);
        stream.writeUnsignedVarInt(static_cast<uint32_t>(changes.size()), "count", nullptr);
        for (auto const& change : changes) {
            stream.writeUnsignedInt64(std::bit_cast<uint64_t>(change.actor), "actor", nullptr);
            stream.writeUnsignedInt64(change.binding.runtimeId, "runtimeId", nullptr);
            stream.writeUnsignedVarInt(change.binding.rgb, "rgb", nullptr);
        }
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token = stream.getUnsignedInt64();
        const auto index = stream.getUnsignedInt64();
        const auto bits  = stream.getUnsignedVarInt();
        const auto limit = stream.getUnsignedVarInt();
        const auto count = stream.getUnsignedVarInt();
        if (!token || !*token || !index || !*index || !bits || (*bits & ~15u)
            || !limit || *limit < core::kMinMaxTargets || *limit > core::kMaxMaxTargets
            || !count || *count > core::kSyncPacketRows) {
            return invalidPacket();
        }
        nonce    = *token;
        sequence = *index;
        flags    = *bits & (core::kSyncBeginSnapshot | core::kSyncEndBatch);
        settings = {bool(*bits & core::kSyncDarkEdgeFlag), bool(*bits & core::kSyncHaloFlag), *limit};
        changes.clear();
        changes.reserve(*count);
        for (uint32_t i = 0; i < *count; ++i) {
            const auto actor   = stream.getUnsignedInt64();
            const auto runtime = stream.getUnsignedInt64();
            const auto rgb     = stream.getUnsignedVarInt();
            if (!actor || !*actor || !runtime || !rgb || *rgb > core::kEraseMarkSentinel
                || (*rgb == core::kEraseMarkSentinel ? *runtime != 0 : *runtime == 0)) {
                return invalidPacket();
            }
            changes.push_back({std::bit_cast<int64_t>(*actor), {*runtime, *rgb}});
        }
        return stream.ensureReadCompleted();
    }
};

void writeTarget(BinaryStream& stream, GlowTargetKeyV1 target) {
    stream.writeUnsignedVarInt(target.kind, "kind", nullptr);
    stream.writeUnsignedInt64(target.first, "first", nullptr);
    stream.writeUnsignedInt64(target.second, "second", nullptr);
}

std::optional<GlowTargetKeyV1> readTarget(ReadOnlyBinaryStream& stream) {
    const auto kind   = stream.getUnsignedVarInt();
    const auto first  = stream.getUnsignedInt64();
    const auto second = stream.getUnsignedInt64();
    if (!kind || !first || !second) return std::nullopt;
    const GlowTargetKeyV1 target{*kind, 0, *first, *second};
    return core::isValidTargetKey(target) ? std::optional{target} : std::nullopt;
}

struct MarkRequest final : PacketBase<MarkRequest> {
    static constexpr std::string_view CustomPacketId{"glow:mark_request"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Server};
    static constexpr bool             Optional{true};

    uint64_t      nonce{};
    uint64_t      id{};
    core::MarkKey mark{};
    uint32_t      rgb{};

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedInt64(id, "request", nullptr);
        stream.writeUnsignedInt64(mark.viewer.first, "viewerFirst", nullptr);
        stream.writeUnsignedInt64(mark.viewer.second, "viewerSecond", nullptr);
        writeTarget(stream, mark.target);
        stream.writeUnsignedVarInt(rgb, "rgbOrClear", nullptr);
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token   = stream.getUnsignedInt64();
        const auto request = stream.getUnsignedInt64();
        const auto first   = stream.getUnsignedInt64();
        const auto second  = stream.getUnsignedInt64();
        const auto target  = readTarget(stream);
        const auto color   = stream.getUnsignedVarInt();
        if (!token || !*token || !request || !*request || !first || !second || (!*first && !*second)
            || !target || !color || *color > core::kEraseMarkSentinel) {
            return invalidPacket();
        }
        nonce = *token;
        id    = *request;
        mark  = {{*first, *second}, *target};
        rgb   = *color;
        return stream.ensureReadCompleted();
    }
};

struct MarkRequestTtl final : PacketBase<MarkRequestTtl> {
    static constexpr std::string_view CustomPacketId{"glow:mark_request_ttl"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Server};
    static constexpr bool             Optional{true};

    uint64_t      nonce{};
    uint64_t      id{};
    core::MarkKey mark{};
    uint32_t      rgb{};
    uint64_t      durationMs{};

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedInt64(id, "request", nullptr);
        stream.writeUnsignedInt64(mark.viewer.first, "viewerFirst", nullptr);
        stream.writeUnsignedInt64(mark.viewer.second, "viewerSecond", nullptr);
        writeTarget(stream, mark.target);
        stream.writeUnsignedVarInt(rgb, "rgbOrClear", nullptr);
        stream.writeUnsignedInt64(durationMs, "durationMs", nullptr);
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token   = stream.getUnsignedInt64();
        const auto request = stream.getUnsignedInt64();
        const auto first   = stream.getUnsignedInt64();
        const auto second  = stream.getUnsignedInt64();
        const auto target  = readTarget(stream);
        const auto color   = stream.getUnsignedVarInt();
        const auto ttl     = stream.getUnsignedInt64();
        if (!token || !*token || !request || !*request || !first || !second || (!*first && !*second)
            || !target || !color || *color > core::kEraseMarkSentinel || !ttl || !*ttl
            || *ttl > core::kMaxMarkDurationMs) {
            return invalidPacket();
        }
        nonce      = *token;
        id         = *request;
        mark       = {{*first, *second}, *target};
        rgb        = *color;
        durationMs = *ttl;
        return stream.ensureReadCompleted();
    }
};

struct MarkReply final : PacketBase<MarkReply> {
    static constexpr std::string_view CustomPacketId{"glow:mark_reply"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Client};
    static constexpr bool             Optional{true};

    uint64_t nonce{};
    uint64_t id{};
    uint32_t status{};

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedInt64(id, "request", nullptr);
        stream.writeUnsignedVarInt(status, "status", nullptr);
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token   = stream.getUnsignedInt64();
        const auto request = stream.getUnsignedInt64();
        const auto result  = stream.getUnsignedVarInt();
        if (!token || !*token || !request || !*request || !result
            || (*result > GLOW_STORAGE_ERROR && *result != GLOW_DENIED)) {
            return invalidPacket();
        }
        nonce  = *token;
        id     = *request;
        status = *result;
        return stream.ensureReadCompleted();
    }
};

struct MarkView final : PacketBase<MarkView> {
    static constexpr std::string_view CustomPacketId{"glow:mark_view"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Client};
    static constexpr bool             Optional{true};

    uint64_t                            nonce{};
    uint64_t                            sequence{};
    uint32_t                            flags{};
    std::vector<core::PersistentChange> changes;

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedInt64(sequence, "sequence", nullptr);
        stream.writeUnsignedVarInt(flags, "flags", nullptr);
        stream.writeUnsignedVarInt(static_cast<uint32_t>(changes.size()), "count", nullptr);
        for (auto const& change : changes) {
            writeTarget(stream, change.target);
            stream.writeUnsignedVarInt(change.rgb, "rgbOrClear", nullptr);
        }
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token = stream.getUnsignedInt64();
        const auto index = stream.getUnsignedInt64();
        const auto bits  = stream.getUnsignedVarInt();
        const auto count = stream.getUnsignedVarInt();
        if (!token || !*token || !index || !*index || !bits
            || (*bits & ~(core::kSyncBeginSnapshot | core::kSyncEndBatch))
            || !count || *count > core::kSyncPacketRows) {
            return invalidPacket();
        }
        nonce    = *token;
        sequence = *index;
        flags    = *bits;
        changes.clear();
        changes.reserve(*count);
        for (uint32_t i = 0; i < *count; ++i) {
            const auto target = readTarget(stream);
            const auto rgb    = stream.getUnsignedVarInt();
            if (!target || !rgb || *rgb > core::kEraseMarkSentinel) return invalidPacket();
            changes.push_back({*target, *rgb});
        }
        return stream.ensureReadCompleted();
    }
};

struct TimingUpdate final : PacketBase<TimingUpdate> {
    static constexpr std::string_view CustomPacketId{"glow:observer_timing"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Client};
    static constexpr bool             Optional{true};

    struct Entry {
        int64_t  actor{};
        uint64_t remainingMs{}; // >0 = active deadline, 0 = clear
    };

    uint64_t           nonce{};
    std::vector<Entry> changes;

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedVarInt(static_cast<uint32_t>(changes.size()), "count", nullptr);
        for (auto const& change : changes) {
            stream.writeUnsignedInt64(std::bit_cast<uint64_t>(change.actor), "actor", nullptr);
            stream.writeUnsignedInt64(change.remainingMs, "remainingMs", nullptr);
        }
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token = stream.getUnsignedInt64();
        const auto count = stream.getUnsignedVarInt();
        if (!token || !*token || !count || *count > core::kSyncPacketRows) return invalidPacket();
        nonce = *token;
        changes.clear();
        changes.reserve(*count);
        for (uint32_t i = 0; i < *count; ++i) {
            const auto actor = stream.getUnsignedInt64();
            const auto rem   = stream.getUnsignedInt64();
            if (!actor || !*actor || !rem || *rem > core::kMaxMarkDurationMs) return invalidPacket();
            changes.push_back({std::bit_cast<int64_t>(*actor), *rem});
        }
        return stream.ensureReadCompleted();
    }
};

struct MarkTimingView final : PacketBase<MarkTimingView> {
    static constexpr std::string_view CustomPacketId{"glow:mark_timing"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Client};
    static constexpr bool             Optional{true};

    struct Entry {
        GlowTargetKeyV1 target{};
        uint64_t        remainingMs{}; // >0 = active deadline, 0 = clear
    };

    uint64_t           nonce{};
    std::vector<Entry> changes;

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedVarInt(static_cast<uint32_t>(changes.size()), "count", nullptr);
        for (auto const& change : changes) {
            writeTarget(stream, change.target);
            stream.writeUnsignedInt64(change.remainingMs, "remainingMs", nullptr);
        }
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token = stream.getUnsignedInt64();
        const auto count = stream.getUnsignedVarInt();
        if (!token || !*token || !count || *count > core::kSyncPacketRows) return invalidPacket();
        nonce = *token;
        changes.clear();
        changes.reserve(*count);
        for (uint32_t i = 0; i < *count; ++i) {
            const auto target = readTarget(stream);
            const auto rem    = stream.getUnsignedInt64();
            if (!target || !rem || *rem > core::kMaxMarkDurationMs) return invalidPacket();
            changes.push_back({*target, *rem});
        }
        return stream.ensureReadCompleted();
    }
};

void writeClientStyle(BinaryStream& stream, core::ClientStyleConfig const& input) {
    const auto cfg = core::sanitizeClientStyle(input);
    stream.writeBool(cfg.enabled, "enabled", nullptr);
    stream.writeFloat(cfg.widthScale, "widthScale", nullptr);
    stream.writeFloat(cfg.haloIntensity, "haloIntensity", nullptr);
    stream.writeByte(static_cast<uint8_t>(cfg.darkEdge), "darkEdge", nullptr);
    stream.writeByte(static_cast<uint8_t>(cfg.halo), "halo", nullptr);
    stream.writeString(cfg.toggleKey, "toggleKey", nullptr);
    stream.writeString(cfg.uiKey, "uiKey", nullptr);
}

std::optional<core::ClientStyleConfig> readClientStyle(ReadOnlyBinaryStream& stream) {
    const auto enabled       = stream.getBool();
    const auto widthScale    = stream.getFloat();
    const auto haloIntensity = stream.getFloat();
    const auto darkEdgeByte  = stream.getByte();
    const auto haloByte      = stream.getByte();
    const auto toggleKey     = stream.getString(32);
    const auto uiKey         = stream.getString(32);
    if (!enabled || !widthScale || !haloIntensity || !darkEdgeByte || !haloByte || !toggleKey || !uiKey
        || *darkEdgeByte > static_cast<uint8_t>(core::StyleOverride::On)
        || *haloByte > static_cast<uint8_t>(core::StyleOverride::On)
        || !core::normalizeClientHotkeyName(*toggleKey)
        || !core::normalizeClientHotkeyName(*uiKey)) {
        return std::nullopt;
    }
    core::ClientStyleConfig cfg;
    cfg.enabled       = *enabled;
    cfg.widthScale    = *widthScale;
    cfg.haloIntensity = *haloIntensity;
    cfg.darkEdge      = static_cast<core::StyleOverride>(*darkEdgeByte);
    cfg.halo          = static_cast<core::StyleOverride>(*haloByte);
    cfg.toggleKey     = *toggleKey;
    cfg.uiKey         = *uiKey;
    return core::sanitizeClientStyle(std::move(cfg));
}

struct StyleUiOpen final : PacketBase<StyleUiOpen> {
    static constexpr std::string_view CustomPacketId{"glow:style_ui_open"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Server};
    static constexpr bool             Optional{true};

    uint64_t                nonce{};
    bool                    fromChat{true};
    core::ClientStyleConfig config{};

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeBool(fromChat, "fromChat", nullptr);
        writeClientStyle(stream, config);
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token = stream.getUnsignedInt64();
        const auto chat  = stream.getBool();
        const auto cfg   = readClientStyle(stream);
        if (!token || !*token || !chat || !cfg) return invalidPacket();
        nonce    = *token;
        fromChat = *chat;
        config   = *cfg;
        return stream.ensureReadCompleted();
    }
};

struct StyleUiApply final : PacketBase<StyleUiApply> {
    static constexpr std::string_view CustomPacketId{"glow:style_ui_apply"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Client};
    static constexpr bool             Optional{true};

    uint64_t                nonce{};
    core::ClientStyleConfig config{};

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        writeClientStyle(stream, config);
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token = stream.getUnsignedInt64();
        const auto cfg   = readClientStyle(stream);
        if (!token || !*token || !cfg) return invalidPacket();
        nonce  = *token;
        config = *cfg;
        return stream.ensureReadCompleted();
    }
};

struct BlockUpdate final : PacketBase<BlockUpdate> {
    static constexpr std::string_view CustomPacketId{"glow:block_update"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Client};
    static constexpr bool             Optional{true};

    uint64_t                              nonce{};
    uint64_t                              sequence{};
    uint32_t                              flags{};
    std::vector<core::BlockRuntimeChange> changes;

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedInt64(sequence, "sequence", nullptr);
        stream.writeUnsignedVarInt(flags, "flags", nullptr);
        stream.writeUnsignedVarInt(static_cast<uint32_t>(changes.size()), "count", nullptr);
        for (auto const& change : changes) {
            stream.writeVarInt(change.pos.dimension, "dimension", nullptr);
            stream.writeVarInt(change.pos.x, "x", nullptr);
            stream.writeVarInt(change.pos.y, "y", nullptr);
            stream.writeVarInt(change.pos.z, "z", nullptr);
            stream.writeUnsignedVarInt(change.binding.rgb, "rgb", nullptr);
            stream.writeUnsignedInt64(change.binding.remainingMs, "remainingMs", nullptr);
        }
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token = stream.getUnsignedInt64();
        const auto index = stream.getUnsignedInt64();
        const auto bits  = stream.getUnsignedVarInt();
        const auto count = stream.getUnsignedVarInt();
        if (!token || !*token || !index || !*index || !bits || (*bits & ~15u)
            || !count || *count > core::kSyncPacketRows) {
            return invalidPacket();
        }
        nonce    = *token;
        sequence = *index;
        flags    = *bits;
        changes.clear();
        changes.reserve(*count);
        for (uint32_t i = 0; i < *count; ++i) {
            const auto dim = stream.getVarInt();
            const auto x   = stream.getVarInt();
            const auto y   = stream.getVarInt();
            const auto z   = stream.getVarInt();
            const auto rgb = stream.getUnsignedVarInt();
            const auto rem = stream.getUnsignedInt64();
            if (!dim || !x || !y || !z || !rgb || !rem || *rgb > core::kEraseMarkSentinel
                || *rem > core::kMaxMarkDurationMs || (*rgb == core::kEraseMarkSentinel && *rem != 0)) {
                return invalidPacket();
            }
            const core::BlockCoordKey pos{*dim, *x, *y, *z};
            if (!core::isValidBlockCoord(pos)) return invalidPacket();
            changes.push_back({pos, {*rgb, *rem}});
        }
        return stream.ensureReadCompleted();
    }
};

struct BlockMarkRequest final : PacketBase<BlockMarkRequest> {
    static constexpr std::string_view CustomPacketId{"glow:block_mark_request"};
    static constexpr uint32_t         PacketVersion{1};
    static constexpr PacketSide       Side{PacketSide::Server};
    static constexpr bool             Optional{true};

    uint64_t            nonce{};
    uint64_t            id{};
    GlowPlayerKeyV1     viewer{};
    core::BlockCoordKey pos{};
    uint32_t            rgb{};
    uint64_t            durationMs{};

    void write(BinaryStream& stream) const override {
        stream.writeUnsignedInt64(nonce, "nonce", nullptr);
        stream.writeUnsignedInt64(id, "request", nullptr);
        stream.writeUnsignedInt64(viewer.first, "viewerFirst", nullptr);
        stream.writeUnsignedInt64(viewer.second, "viewerSecond", nullptr);
        stream.writeVarInt(pos.dimension, "dimension", nullptr);
        stream.writeVarInt(pos.x, "x", nullptr);
        stream.writeVarInt(pos.y, "y", nullptr);
        stream.writeVarInt(pos.z, "z", nullptr);
        stream.writeUnsignedVarInt(rgb, "rgbOrClear", nullptr);
        stream.writeUnsignedInt64(durationMs, "durationMs", nullptr);
    }

    Bedrock::Result<void> read(ReadOnlyBinaryStream& stream) override {
        const auto token   = stream.getUnsignedInt64();
        const auto request = stream.getUnsignedInt64();
        const auto first   = stream.getUnsignedInt64();
        const auto second  = stream.getUnsignedInt64();
        const auto dim     = stream.getVarInt();
        const auto x       = stream.getVarInt();
        const auto y       = stream.getVarInt();
        const auto z       = stream.getVarInt();
        const auto color   = stream.getUnsignedVarInt();
        const auto ttl     = stream.getUnsignedInt64();
        if (!token || !*token || !request || !*request || !first || !second
            || !dim || !x || !y || !z || !color || !ttl || *color > core::kEraseMarkSentinel
            || *ttl > core::kMaxMarkDurationMs || (*color == core::kEraseMarkSentinel && *ttl != 0)) {
            return invalidPacket();
        }
        const GlowPlayerKeyV1     vk{*first, *second};
        const core::BlockCoordKey bp{*dim, *x, *y, *z};
        if (!core::isValidPlayerKey(vk) || !core::isValidBlockCoord(bp)) return invalidPacket();
        nonce      = *token;
        id         = *request;
        viewer     = vk;
        pos        = bp;
        rgb        = *color;
        durationMs = *ttl;
        return stream.ensureReadCompleted();
    }
};

struct HelloRequest {
    NetworkIdentifier network;
    SubClientId       subId;
    uint64_t          nonce;
};

struct Session {
    HelloRequest                                            peer;
    Clock::time_point                                       accepted;
    uint64_t                                                sequence{};
    core::RuntimeWorldView                                  sent;
    uint64_t                                                lastRequest{};
    uint64_t                                                markSequence{};
    core::PersistentMarks                                   sentMarks;
    std::map<int64_t, int64_t>                              sentExpiries;
    std::map<core::TargetIdentity, int64_t>                 sentMarkExpiries;
    Clock::time_point                                       lastStyleUi{};
    uint64_t                                                blockSequence{};
    bool                                                    sentBlockMerge{true};
    bool                                                    sentBlockClearOnBreak{true};
    std::map<core::BlockCoordKey, std::pair<uint32_t, int64_t>> sentBlocks;
};

struct QueuedMarkRequest {
    NetworkIdentifier network;
    SubClientId       subId;
    MarkRequest       request;
    uint64_t          durationMs{};
};

struct QueuedBlockMarkRequest {
    NetworkIdentifier network;
    SubClientId       subId;
    BlockMarkRequest  request;
};

struct QueuedStyleUiRequest {
    NetworkIdentifier network;
    SubClientId       subId;
    StyleUiOpen       request;
};

std::mutex                             requestsMutex;
std::vector<HelloRequest>              requests;
std::vector<QueuedMarkRequest>         markRequests;
std::vector<QueuedBlockMarkRequest>    blockMarkRequests;
std::vector<QueuedStyleUiRequest>      styleUiRequests;
std::map<core::ViewerIdentity, Session> sessions;
Clock::time_point                      lastSweep;
uint64_t                               lastSyncedRevision{};
uint64_t                               lastSyncedBlockRevision{};
Level const*                           serverLevel{};

ll::event::ListenerPtr serverTick;
ll::event::ListenerPtr serverStopping;

struct HelloHandler final : PacketHandlerBase<HelloHandler, Hello> {
    void handlePacket(NetworkIdentifier const& from, NetEventCallback&, PacketSide, Hello const& msg) const {
        std::lock_guard lock(requestsMutex);
        const auto      old = std::ranges::find_if(requests, [&](auto const& req) {
            return req.subId == msg.mSenderSubId && req.network == from;
        });
        if (old != requests.end()) old->nonce = msg.nonce;
        else if (requests.size() < 256) requests.push_back({from, msg.mSenderSubId, msg.nonce});
    }
};

struct MarkRequestHandler final : PacketHandlerBase<MarkRequestHandler, MarkRequest> {
    void handlePacket(NetworkIdentifier const& from, NetEventCallback&, PacketSide, MarkRequest const& msg) const {
        std::lock_guard lock(requestsMutex);
        if (markRequests.size() >= 256) return;
        const auto pendingForPeer = std::ranges::count_if(markRequests, [&](auto const& queued) {
            return queued.network == from && queued.subId == msg.mSenderSubId;
        });
        if (pendingForPeer < 32) markRequests.push_back({from, msg.mSenderSubId, msg, 0});
    }
};

struct MarkRequestTtlHandler final : PacketHandlerBase<MarkRequestTtlHandler, MarkRequestTtl> {
    void handlePacket(NetworkIdentifier const& from, NetEventCallback&, PacketSide, MarkRequestTtl const& msg) const {
        std::lock_guard lock(requestsMutex);
        if (markRequests.size() >= 256) return;
        const auto pendingForPeer = std::ranges::count_if(markRequests, [&](auto const& queued) {
            return queued.network == from && queued.subId == msg.mSenderSubId;
        });
        if (pendingForPeer < 32) {
            MarkRequest base;
            base.nonce = msg.nonce;
            base.id    = msg.id;
            base.mark  = msg.mark;
            base.rgb   = msg.rgb;
            markRequests.push_back({from, msg.mSenderSubId, base, msg.durationMs});
        }
    }
};

struct StyleUiOpenHandler final : PacketHandlerBase<StyleUiOpenHandler, StyleUiOpen> {
    void handlePacket(NetworkIdentifier const& from, NetEventCallback&, PacketSide, StyleUiOpen const& msg) const {
        std::lock_guard lock(requestsMutex);
        if (styleUiRequests.size() >= 64) return;
        const auto existing = std::ranges::find_if(styleUiRequests, [&](auto const& q) {
            return q.network == from && q.subId == msg.mSenderSubId;
        });
        if (existing != styleUiRequests.end()) existing->request = msg;
        else styleUiRequests.push_back({from, msg.mSenderSubId, msg});
    }
};

struct BlockMarkRequestHandler final : PacketHandlerBase<BlockMarkRequestHandler, BlockMarkRequest> {
    void handlePacket(NetworkIdentifier const& from, NetEventCallback&, PacketSide, BlockMarkRequest const& msg) const {
        std::lock_guard lock(requestsMutex);
        if (blockMarkRequests.size() >= 256) return;
        const auto pendingForPeer = std::ranges::count_if(blockMarkRequests, [&](auto const& queued) {
            return queued.network == from && queued.subId == msg.mSenderSubId;
        });
        if (pendingForPeer < 32) blockMarkRequests.push_back({from, msg.mSenderSubId, msg});
    }
};

uint32_t applyRemoteMark(
    Level&                 level,
    CommandPermissionLevel permission,
    MarkRequest const&     request,
    uint64_t               durationMs
) {
    if (permission < CommandPermissionLevel::GameDirectors) return GLOW_DENIED;
    auto const& [viewer, target] = request.mark;
    auto const* observer         = level.getPlayer(mce::UUID{viewer.first, viewer.second});
    if (!observer) return GLOW_NOT_FOUND;

    if (request.rgb == core::kEraseMarkSentinel) return host::clearMark(viewer, target);

    auto const* actor = target.kind == GLOW_TARGET_ACTOR
                          ? level.fetchEntity(ActorUniqueID{std::bit_cast<int64_t>(target.first)}, false)
                          : level.getPlayer(mce::UUID{target.first, target.second});
    if (!actor) {
        GlowRgbV1  current{};
        const auto result = host::readMark(viewer, target, &current);
        if (result != GLOW_OK) return result;
    } else if (actor->isPlayer() && target.kind != GLOW_TARGET_PLAYER) {
        return GLOW_INVALID_ARGUMENT;
    }
    const auto color = core::unpackRgb(request.rgb);
    return durationMs > 0 ? host::setMarkWithTtl(viewer, target, color, durationMs)
                          : host::setMark(viewer, target, color);
}

std::optional<uint32_t> acceptMarkRequest(
    Level&                   level,
    Session&                 session,
    QueuedMarkRequest const& queued,
    CommandPermissionLevel   permission
) {
    auto const& request = queued.request;
    if (session.peer.network != queued.network || session.peer.subId != queued.subId
        || session.peer.nonce != request.nonce || request.id <= session.lastRequest) {
        return std::nullopt;
    }
    session.lastRequest = request.id;
    return applyRemoteMark(level, permission, request, queued.durationMs);
}

void sendMarkView(Player const& player, Session& session, std::vector<core::StoredMark> const& marks) {
    auto [current, changes] = core::computePersistentDiff(session.sentMarks, marks);
    const bool snapshot     = session.markSequence == 0;
    if (!snapshot && changes.empty()) return;

    size_t start = 0;
    do {
        const auto end = std::min(start + core::kSyncPacketRows, changes.size());
        MarkView   packet;
        packet.nonce    = session.peer.nonce;
        packet.sequence = ++session.markSequence;
        if (snapshot && start == 0) packet.flags |= core::kSyncBeginSnapshot;
        if (end == changes.size()) packet.flags |= core::kSyncEndBatch;
        packet.changes.assign(
            changes.begin() + static_cast<std::ptrdiff_t>(start),
            changes.begin() + static_cast<std::ptrdiff_t>(end)
        );
        packet.sendTo(player);
        start = end;
    } while (start < changes.size());
    session.sentMarks = std::move(current);
}

void sendMarkTimingDiff(
    Player const&                     player,
    Session&                          session,
    std::vector<core::StoredMark> const& marks,
    int64_t                           nowEpochMs
) {
    std::map<core::TargetIdentity, int64_t> current;
    for (auto const& mark : marks) {
        if (mark.expiresAtMs > 0) current.emplace(core::targetIdentity(mark.target), mark.expiresAtMs);
    }
    if (current == session.sentMarkExpiries) return;

    std::vector<MarkTimingView::Entry> diff;
    for (auto const& [targetId, expMs] : current) {
        auto it = session.sentMarkExpiries.find(targetId);
        if (it == session.sentMarkExpiries.end() || it->second != expMs) {
            auto const [kind, first, second] = targetId;
            const auto remMs = static_cast<uint64_t>(std::max<int64_t>(1, expMs - nowEpochMs));
            diff.push_back({{kind, 0u, first, second}, remMs});
        }
    }
    for (auto const& [targetId, ignored] : session.sentMarkExpiries) {
        (void)ignored;
        if (!current.contains(targetId)) {
            auto const [kind, first, second] = targetId;
            diff.push_back({{kind, 0u, first, second}, 0ull});
        }
    }

    for (size_t start = 0; start < diff.size(); start += core::kSyncPacketRows) {
        const auto     end = std::min(start + core::kSyncPacketRows, diff.size());
        MarkTimingView msg;
        msg.nonce = session.peer.nonce;
        msg.changes.assign(
            diff.begin() + static_cast<std::ptrdiff_t>(start),
            diff.begin() + static_cast<std::ptrdiff_t>(end)
        );
        msg.sendTo(player);
    }
    session.sentMarkExpiries = std::move(current);
}

void sendUpdate(Player const& player, Session& session, core::RuntimeWorldView current) {
    auto       changes  = core::computeRuntimeDiff(session.sent, current);
    const bool snapshot = session.sequence == 0;
    if (!snapshot && changes.empty() && current.settings == session.sent.settings) return;

    size_t start = 0;
    do {
        const auto end = std::min(start + core::kSyncPacketRows, changes.size());
        Update     msg;
        msg.nonce    = session.peer.nonce;
        msg.sequence = ++session.sequence;
        msg.settings = current.settings;
        if (snapshot && start == 0) msg.flags |= core::kSyncBeginSnapshot;
        if (end == changes.size()) msg.flags |= core::kSyncEndBatch;
        msg.changes.assign(
            changes.begin() + static_cast<std::ptrdiff_t>(start),
            changes.begin() + static_cast<std::ptrdiff_t>(end)
        );
        msg.sendTo(player);
        start = end;
    } while (start < changes.size());
    session.sent = std::move(current);
}

void sendTimingDiff(
    Player const&                    player,
    Session&                         session,
    std::map<int64_t, int64_t>       current,
    int64_t                          nowEpochMs
) {
    if (current == session.sentExpiries) return;

    std::vector<TimingUpdate::Entry> diff;
    for (auto const& [actor, expMs] : current) {
        auto it = session.sentExpiries.find(actor);
        if (it == session.sentExpiries.end() || it->second != expMs) {
            const auto remMs = static_cast<uint64_t>(std::max<int64_t>(1, expMs - nowEpochMs));
            diff.push_back({actor, remMs});
        }
    }
    for (auto const& [actor, ignored] : session.sentExpiries) {
        (void)ignored;
        if (!current.contains(actor)) {
            diff.push_back({actor, 0ull});
        }
    }

    for (size_t start = 0; start < diff.size(); start += core::kSyncPacketRows) {
        const auto   end = std::min(start + core::kSyncPacketRows, diff.size());
        TimingUpdate msg;
        msg.nonce = session.peer.nonce;
        msg.changes.assign(
            diff.begin() + static_cast<std::ptrdiff_t>(start),
            diff.begin() + static_cast<std::ptrdiff_t>(end)
        );
        msg.sendTo(player);
    }
    session.sentExpiries = std::move(current);
}

void sendBlockUpdate(
    Player const&                        player,
    Session&                             session,
    core::OutlineSettings const&         settings,
    std::span<core::ResolvedBlockMark const> blocks,
    int64_t                              nowEpochMs
) {
    std::map<core::BlockCoordKey, std::pair<uint32_t, int64_t>> current;
    for (auto const& b : blocks) {
        current.emplace(b.pos, std::pair{core::packRgb(b.color), b.expiresAtMs});
    }

    std::vector<core::BlockRuntimeChange> changes;
    for (auto const& [pos, val] : current) {
        auto it = session.sentBlocks.find(pos);
        if (it == session.sentBlocks.end() || it->second != val) {
            const uint64_t remMs = val.second > 0 ? static_cast<uint64_t>(std::max<int64_t>(1, val.second - nowEpochMs))
                                                  : 0ull;
            changes.push_back({pos, {val.first, remMs}});
        }
    }
    for (auto const& [pos, ignored] : session.sentBlocks) {
        (void)ignored;
        if (!current.contains(pos)) {
            changes.push_back({pos, {core::kEraseMarkSentinel, 0ull}});
        }
    }

    const bool snapshot     = session.blockSequence == 0;
    const bool flagsChanged = (settings.blockMerge != session.sentBlockMerge)
                           || (settings.blockClearOnBreak != session.sentBlockClearOnBreak);
    if (!snapshot && changes.empty() && !flagsChanged) return;

    const uint32_t settingFlags = (settings.blockMerge ? core::kSyncBlockMergeFlag : 0u)
                                | (settings.blockClearOnBreak ? core::kSyncBlockClearOnBreakFlag : 0u);
    size_t start = 0;
    do {
        const auto  end = std::min(start + core::kSyncPacketRows, changes.size());
        BlockUpdate msg;
        msg.nonce    = session.peer.nonce;
        msg.sequence = ++session.blockSequence;
        msg.flags    = settingFlags;
        if (snapshot && start == 0) msg.flags |= core::kSyncBeginSnapshot;
        if (end == changes.size()) msg.flags |= core::kSyncEndBatch;
        msg.changes.assign(
            changes.begin() + static_cast<std::ptrdiff_t>(start),
            changes.begin() + static_cast<std::ptrdiff_t>(end)
        );
        msg.sendTo(player);
        start = end;
    } while (start < changes.size());
    session.sentBlocks            = std::move(current);
    session.sentBlockMerge        = settings.blockMerge;
    session.sentBlockClearOnBreak = settings.blockClearOnBreak;
}

void clearServer() {
    sessions.clear();
    {
        std::lock_guard lock(requestsMutex);
        requests.clear();
        markRequests.clear();
        blockMarkRequests.clear();
        styleUiRequests.clear();
    }
    lastSweep               = {};
    lastSyncedRevision      = 0;
    lastSyncedBlockRevision = 0;
    serverLevel             = nullptr;
}

void tickServer(Level& level) {
    if (serverLevel != &level) {
        if (serverLevel) clearServer();
        serverLevel = &level;
    }

    const auto now                  = Clock::now();
    const auto currentRevision      = host::worldRevision();
    const auto currentBlockRevision = host::blockWorldRevision();
    bool       hasPending           = false;
    {
        std::lock_guard lock(requestsMutex);
        hasPending = !requests.empty() || !markRequests.empty() || !blockMarkRequests.empty()
                  || !styleUiRequests.empty();
    }
    if (currentRevision == lastSyncedRevision && currentBlockRevision == lastSyncedBlockRevision
        && !hasPending && (now - lastSweep < 150ms)) {
        return;
    }
    lastSweep               = now;
    lastSyncedRevision      = currentRevision;
    lastSyncedBlockRevision = currentBlockRevision;

    std::vector<HelloRequest>           pending;
    std::vector<QueuedMarkRequest>      mutations;
    std::vector<QueuedBlockMarkRequest> blockMutations;
    std::vector<QueuedStyleUiRequest>   uiRequests;
    {
        std::lock_guard lock(requestsMutex);
        pending.swap(requests);
        mutations.swap(markRequests);
        blockMutations.swap(blockMarkRequests);
        uiRequests.swap(styleUiRequests);
    }

    auto const network = ll::service::getServerNetworkHandler();
    if (!network) {
        sessions.clear();
        return;
    }

    for (auto const& hello : pending) {
        auto* player = network->_getServerPlayer(hello.network, hello.subId);
        if (!player) continue;
        const auto viewer = host::playerKey(*player);
        const auto key    = core::viewerIdentity(viewer);
        const auto old    = sessions.find(key);
        if (old != sessions.end() && hello.subId == old->second.peer.subId
            && hello.network == old->second.peer.network) {
            if (hello.nonce == old->second.peer.nonce || now - old->second.accepted < 1s) continue;
        }
        sessions.insert_or_assign(key, Session{hello, now});
        Glow::getInstance().getSelf().getLogger().info(
            "Glow observer synchronization started ({})",
            player->getRealName()
        );
    }

    for (auto const& queued : mutations) {
        auto* sender = network->_getServerPlayer(queued.network, queued.subId);
        if (!sender || &sender->getLevel() != &level) {
            continue;
        }
        const auto viewer = host::playerKey(*sender);
        const auto found  = sessions.find(core::viewerIdentity(viewer));
        if (found == sessions.end()) continue;
        const auto status = acceptMarkRequest(level, found->second, queued, sender->getCommandPermissionLevel());
        if (!status) continue;
        MarkReply reply;
        reply.nonce  = queued.request.nonce;
        reply.id     = queued.request.id;
        reply.status = *status;
        reply.sendTo(*sender);
    }

    for (auto const& queued : blockMutations) {
        auto* sender = network->_getServerPlayer(queued.network, queued.subId);
        if (!sender || &sender->getLevel() != &level) continue;
        const auto viewer = host::playerKey(*sender);
        const auto found  = sessions.find(core::viewerIdentity(viewer));
        if (found == sessions.end()) continue;
        auto&       session = found->second;
        auto const& req     = queued.request;
        if (session.peer.network != queued.network || session.peer.subId != queued.subId
            || session.peer.nonce != req.nonce || req.id <= session.lastRequest) {
            continue;
        }
        session.lastRequest = req.id;
        uint32_t status{};
        if (sender->getCommandPermissionLevel() < CommandPermissionLevel::GameDirectors) {
            status = GLOW_DENIED;
        } else if (!level.getPlayer(mce::UUID{req.viewer.first, req.viewer.second})) {
            status = GLOW_NOT_FOUND;
        } else {
            const GlowBlockPosV1 apiPos = core::toApiBlockPos(req.pos);
            if (req.rgb == core::kEraseMarkSentinel) {
                status = host::clearBlockMark(req.viewer, apiPos);
            } else {
                status = host::setBlockMark(req.viewer, apiPos, core::unpackRgb(req.rgb), req.durationMs);
            }
        }
        MarkReply reply;
        reply.nonce  = req.nonce;
        reply.id     = req.id;
        reply.status = status;
        reply.sendTo(*sender);
    }

    for (auto const& uiReq : uiRequests) {
        auto* sender = network->_getServerPlayer(uiReq.network, uiReq.subId);
        if (!sender || &sender->getLevel() != &level) continue;
        const auto viewer = host::playerKey(*sender);
        const auto found  = sessions.find(core::viewerIdentity(viewer));
        if (found == sessions.end()) continue;
        auto& session = found->second;
        if (session.peer.network != uiReq.network || session.peer.subId != uiReq.subId
            || session.peer.nonce != uiReq.request.nonce || (now - session.lastStyleUi < 300ms)) {
            continue;
        }
        session.lastStyleUi = now;
        const auto peerCopy = session.peer;
        host::scheduleStyleUiForm(
            viewer,
            uiReq.request.config,
            [peerCopy, viewer](core::ClientStyleConfig const& updated) {
                auto const net = ll::service::getServerNetworkHandler();
                if (!net) return;
                if (auto* targetPlayer = net->_getServerPlayer(peerCopy.network, peerCopy.subId)) {
                    if (core::viewerIdentity(host::playerKey(*targetPlayer)) == core::viewerIdentity(viewer)) {
                        StyleUiApply reply;
                        reply.nonce  = peerCopy.nonce;
                        reply.config = updated;
                        reply.sendTo(*targetPlayer);
                    }
                }
            },
            uiReq.request.fromChat ? 150 : 0
        );
    }

    const int64_t nowEpoch = core::nowEpochMs();
    for (auto it = sessions.begin(); it != sessions.end();) {
        auto& session = it->second;
        auto* player  = network->_getServerPlayer(session.peer.network, session.peer.subId);
        if (!player) {
            it = sessions.erase(it);
            continue;
        }
        const auto viewer = host::playerKey(*player);
        if (it->first != core::viewerIdentity(viewer)) {
            it = sessions.erase(it);
            continue;
        }
        const auto settings = host::outlineSettings();
        if (auto const rows = host::loadMarks(level, viewer)) {
            core::RuntimeWorldView     current{settings, {}};
            std::map<int64_t, int64_t> currentExpiries;
            for (auto const& mark : host::resolveEffectiveMarks(level, viewer, *rows, player)) {
                current.marks.emplace(
                    mark.actor,
                    core::RuntimeBinding{mark.runtimeId, core::packRgb(mark.color)}
                );
                if (mark.expiresAtMs > 0) currentExpiries.emplace(mark.actor, mark.expiresAtMs);
            }
            sendUpdate(*player, session, std::move(current));
            sendTimingDiff(*player, session, std::move(currentExpiries), nowEpoch);
            sendMarkView(*player, session, *rows);
            sendMarkTimingDiff(*player, session, *rows, nowEpoch);
        }
        const auto blockMarks = host::resolveBlockMarks(level, viewer, player);
        sendBlockUpdate(*player, session, settings, blockMarks, nowEpoch);
        ++it;
    }
    lastSyncedRevision      = host::worldRevision();
    lastSyncedBlockRevision = host::blockWorldRevision();
}

#ifdef GLOW_CLIENT

std::mutex                                    clientMutex;
Level const*                                  clientLevel{};
uint64_t                                      clientNonce{};
uint64_t                                      clientSequence{};
constexpr auto                                snapshotTimeout = 5s;
constexpr auto                                     noDeadline      = Clock::time_point::max();
Clock::time_point                                  bindingDeadline = noDeadline;
Clock::time_point                                  markDeadline    = noDeadline;
Clock::time_point                                  blockDeadline   = noDeadline;
std::optional<core::RuntimeWorldView>              committedView;
std::optional<core::RuntimeWorldView>              incoming;
std::shared_ptr<core::RuntimeWorldView const>      currentView;
uint64_t                                           blockSequence{};
std::optional<core::BlockWorldView>                committedBlockView;
std::optional<core::BlockWorldView>                incomingBlockView;
std::shared_ptr<core::BlockWorldView const>        currentBlockView;
ll::event::ListenerPtr                             clientExit;

GlowPlayerKeyV1                                   clientViewer{};
bool                                              remoteSupported{};
uint64_t                                          markSequence{};
std::optional<core::PersistentMarks>              markView;
std::optional<core::PersistentMarks>              incomingMarks;
std::map<int64_t, Clock::time_point>              clientActorDeadlines;
std::map<core::TargetIdentity, Clock::time_point> clientTargetDeadlines;
std::map<core::BlockCoordKey, Clock::time_point>  clientBlockDeadlines;
bool                                              pendingStyleUiRequest{};
bool                                              pendingStyleUiFromChat{};
core::ClientStyleConfig                           pendingStyleUiCfg{};

struct PendingRequest {
    std::optional<MarkRequest>      packet;
    std::optional<MarkRequestTtl>   ttlPacket;
    std::optional<BlockMarkRequest> blockPacket;
    Clock::time_point               expires;
    uint32_t                        status{GLOW_QUEUED};
    bool                            sent{};
};
std::map<uint64_t, PendingRequest> remoteRequests;
uint64_t                           lastRequestId{};

void finishRequest(PendingRequest& request, uint32_t status, Clock::time_point now) {
    request.status  = status;
    request.expires = now + 60s;
}

void expireRequests(Clock::time_point now) {
    for (auto it = remoteRequests.begin(); it != remoteRequests.end();) {
        auto& request = it->second;
        if (now < request.expires) {
            ++it;
        } else if (request.status == GLOW_QUEUED) {
            finishRequest(request, GLOW_TIMEOUT, now);
            ++it;
        } else {
            it = remoteRequests.erase(it);
        }
    }
}

void resetMarkSync() {
    markSequence = 0;
    markView.reset();
    incomingMarks.reset();
    clientTargetDeadlines.clear();
    const auto now = Clock::now();
    for (auto& [id, request] : remoteRequests) {
        (void)id;
        if (request.status == GLOW_QUEUED) finishRequest(request, GLOW_SESSION_LOST, now);
    }
}

void receiveMarkReply(MarkReply const& msg) {
    std::lock_guard lock(clientMutex);
    if (!remoteSupported || msg.nonce != clientNonce) return;
    const auto now = Clock::now();
    expireRequests(now);
    const auto found = remoteRequests.find(msg.id);
    if (found != remoteRequests.end() && found->second.status == GLOW_QUEUED && found->second.sent) {
        finishRequest(found->second, msg.status, now);
    }
}

struct MarkReplyHandler final : PacketHandlerBase<MarkReplyHandler, MarkReply> {
    void handlePacket(NetworkIdentifier const&, NetEventCallback&, PacketSide, MarkReply const& msg) const {
        receiveMarkReply(msg);
    }
};

void restartClientSync() {
    resetMarkSync();
    clientNonce     = 0;
    clientSequence  = 0;
    blockSequence   = 0;
    bindingDeadline = noDeadline;
    markDeadline    = noDeadline;
    blockDeadline   = noDeadline;
    committedView.reset();
    incoming.reset();
    currentView.reset();
    committedBlockView.reset();
    incomingBlockView.reset();
    currentBlockView.reset();
    clientActorDeadlines.clear();
    clientBlockDeadlines.clear();
    pendingStyleUiRequest = false;
}

bool shouldSendHello(Clock::time_point now) {
    if (now >= bindingDeadline || now >= markDeadline || now >= blockDeadline) restartClientSync();
    if (clientNonce) return false;

    std::random_device random;
    do {
        clientNonce = (uint64_t{random()} << 32) | random();
    } while (!clientNonce);
    bindingDeadline = now + snapshotTimeout;
    return true;
}

void resetClient(Level const* level) {
    clientLevel     = level;
    clientViewer    = {};
    remoteSupported = false;
    restartClientSync();
}

struct UpdateHandler final : PacketHandlerBase<UpdateHandler, Update> {
    void handlePacket(NetworkIdentifier const&, NetEventCallback&, PacketSide, Update const& msg) const {
        std::lock_guard lock(clientMutex);
        const bool      hadView = committedView.has_value();
        const auto      result  = core::applyOrderedBatch(
            clientNonce,
            msg.nonce,
            msg.sequence,
            msg.flags,
            clientSequence,
            committedView,
            incoming,
            [&](core::RuntimeWorldView& dst) {
                dst.settings = msg.settings;
                for (auto const& change : msg.changes) {
                    if (change.binding.rgb == core::kEraseMarkSentinel) {
                        dst.marks.erase(change.actor);
                        clientActorDeadlines.erase(change.actor);
                    } else {
                        dst.marks.insert_or_assign(change.actor, change.binding);
                    }
                }
            }
        );
        if (result == core::SyncBatchStatus::Ignored) return;
        if (result == core::SyncBatchStatus::GapDetected) {
            restartClientSync();
            return;
        }
        if (result == core::SyncBatchStatus::Committed) {
            bindingDeadline = noDeadline;
            if (!hadView) {
                if (remoteSupported && !markSequence) markDeadline = Clock::now() + snapshotTimeout;
                Glow::getInstance().getSelf().getLogger().info("Glow received initial observer snapshot");
            }
            currentView = std::make_shared<core::RuntimeWorldView const>(*committedView);
        } else {
            bindingDeadline = Clock::now() + snapshotTimeout;
        }
    }
};

struct TimingUpdateHandler final : PacketHandlerBase<TimingUpdateHandler, TimingUpdate> {
    void handlePacket(NetworkIdentifier const&, NetEventCallback&, PacketSide, TimingUpdate const& msg) const {
        std::lock_guard lock(clientMutex);
        if (!clientNonce || msg.nonce != clientNonce) return;
        const auto now = Clock::now();
        for (auto const& change : msg.changes) {
            if (change.remainingMs > 0) {
                clientActorDeadlines.insert_or_assign(
                    change.actor,
                    now + std::chrono::milliseconds{change.remainingMs}
                );
            } else {
                clientActorDeadlines.erase(change.actor);
            }
        }
    }
};

struct MarkTimingViewHandler final : PacketHandlerBase<MarkTimingViewHandler, MarkTimingView> {
    void handlePacket(NetworkIdentifier const&, NetEventCallback&, PacketSide, MarkTimingView const& msg) const {
        std::lock_guard lock(clientMutex);
        if (!remoteSupported || !clientNonce || msg.nonce != clientNonce) return;
        const auto now = Clock::now();
        for (auto const& change : msg.changes) {
            const auto id = core::targetIdentity(change.target);
            if (change.remainingMs > 0) {
                clientTargetDeadlines.insert_or_assign(id, now + std::chrono::milliseconds{change.remainingMs});
            } else {
                clientTargetDeadlines.erase(id);
            }
        }
    }
};

struct StyleUiApplyHandler final : PacketHandlerBase<StyleUiApplyHandler, StyleUiApply> {
    void handlePacket(NetworkIdentifier const&, NetEventCallback&, PacketSide, StyleUiApply const& msg) const {
        {
            std::lock_guard lock(clientMutex);
            if (!clientNonce || msg.nonce != clientNonce) return;
        }
        client::applyClientStyleFromUi(msg.config);
    }
};

void receiveMarkView(MarkView const& msg) {
    std::lock_guard lock(clientMutex);
    if (!remoteSupported) return;
    const auto result = core::applyOrderedBatch(
        clientNonce,
        msg.nonce,
        msg.sequence,
        msg.flags,
        markSequence,
        markView,
        incomingMarks,
        [&](core::PersistentMarks& dst) {
            for (auto const& change : msg.changes) {
                const auto id = core::targetIdentity(change.target);
                if (change.rgb == core::kEraseMarkSentinel) {
                    dst.erase(id);
                    clientTargetDeadlines.erase(id);
                } else {
                    dst.insert_or_assign(id, change.rgb);
                }
            }
        }
    );
    if (result == core::SyncBatchStatus::Ignored) return;
    if (result == core::SyncBatchStatus::GapDetected) {
        restartClientSync();
        return;
    }
    markDeadline = (result == core::SyncBatchStatus::Committed) ? noDeadline : Clock::now() + snapshotTimeout;
}

struct MarkViewHandler final : PacketHandlerBase<MarkViewHandler, MarkView> {
    void handlePacket(NetworkIdentifier const&, NetEventCallback&, PacketSide, MarkView const& msg) const {
        receiveMarkView(msg);
    }
};

struct BlockUpdateHandler final : PacketHandlerBase<BlockUpdateHandler, BlockUpdate> {
    void handlePacket(NetworkIdentifier const&, NetEventCallback&, PacketSide, BlockUpdate const& msg) const {
        std::lock_guard lock(clientMutex);
        const auto      now    = Clock::now();
        const auto      result = core::applyOrderedBatch(
            clientNonce,
            msg.nonce,
            msg.sequence,
            msg.flags & (core::kSyncBeginSnapshot | core::kSyncEndBatch),
            blockSequence,
            committedBlockView,
            incomingBlockView,
            [&](core::BlockWorldView& dst) {
                dst.blockMerge        = bool(msg.flags & core::kSyncBlockMergeFlag);
                dst.blockClearOnBreak = bool(msg.flags & core::kSyncBlockClearOnBreakFlag);
                if (msg.flags & core::kSyncBeginSnapshot) clientBlockDeadlines.clear();
                for (auto const& change : msg.changes) {
                    if (change.binding.rgb == core::kEraseMarkSentinel) {
                        dst.blocks.erase(change.pos);
                        clientBlockDeadlines.erase(change.pos);
                    } else {
                        dst.blocks.insert_or_assign(change.pos, change.binding);
                        if (change.binding.remainingMs > 0) {
                            clientBlockDeadlines.insert_or_assign(
                                change.pos,
                                now + std::chrono::milliseconds{change.binding.remainingMs}
                            );
                        } else {
                            clientBlockDeadlines.erase(change.pos);
                        }
                    }
                }
            }
        );
        if (result == core::SyncBatchStatus::Ignored) return;
        if (result == core::SyncBatchStatus::GapDetected) {
            restartClientSync();
            return;
        }
        if (result == core::SyncBatchStatus::Committed) {
            blockDeadline    = noDeadline;
            currentBlockView = std::make_shared<core::BlockWorldView const>(*committedBlockView);
        } else {
            blockDeadline = now + snapshotTimeout;
        }
    }
};

#endif

} // namespace

void enable() {
    (void)Hello::sRegistered;
    (void)Update::sRegistered;
    (void)MarkRequest::sRegistered;
    (void)MarkRequestTtl::sRegistered;
    (void)MarkReply::sRegistered;
    (void)MarkView::sRegistered;
    (void)TimingUpdate::sRegistered;
    (void)MarkTimingView::sRegistered;
    (void)StyleUiOpen::sRegistered;
    (void)StyleUiApply::sRegistered;
    (void)BlockUpdate::sRegistered;
    (void)BlockMarkRequest::sRegistered;
    auto& events = ll::event::EventBus::getInstance();
#ifdef GLOW_CLIENT
    clientExit = events.emplaceListener<ll::event::ClientExitLevelEvent>([](auto&) {
        std::lock_guard lock(clientMutex);
        resetClient(nullptr);
    });
#endif
    serverStopping = events.emplaceListener<ll::event::ServerStoppingEvent>([](auto&) { clearServer(); });
    serverTick     = events.emplaceListener<ll::event::ServerLevelTickEvent>([](auto& event) { tickServer(event.level()); });
}

void disable() {
    auto& events = ll::event::EventBus::getInstance();
    events.removeListener(serverTick);
    events.removeListener(serverStopping);
    clearServer();
#ifdef GLOW_CLIENT
    events.removeListener(clientExit);
    std::lock_guard lock(clientMutex);
    resetClient(nullptr);
#endif
}

#ifdef GLOW_CLIENT
std::shared_ptr<core::RuntimeWorldView const> updateClient(Level const& level, Player const& player) {
    std::optional<Hello>                          request;
    std::vector<MarkRequest>                      mutations;
    std::vector<MarkRequestTtl>                   ttlMutations;
    std::vector<BlockMarkRequest>                 blockMutations;
    std::optional<StyleUiOpen>                    uiOpen;
    std::shared_ptr<core::RuntimeWorldView const> view;
    const auto                                    viewer = host::playerKey(player);
    const auto                                    subId  = player.getClientSubId();
    {
        std::lock_guard lock(clientMutex);
        const bool      canSync    = Hello::canSendToServer();
        const bool      canRequest = canSync && MarkRequest::canSendToServer();
        if (clientLevel != &level || clientViewer.first != viewer.first || clientViewer.second != viewer.second
            || (clientNonce && (!canSync || remoteSupported != canRequest))) {
            resetClient(&level);
        }
        clientViewer    = viewer;
        remoteSupported = canRequest;
        const auto now  = Clock::now();
        if (canSync && shouldSendHello(now)) {
            request.emplace();
            request->nonce        = clientNonce;
            request->mSenderSubId = subId;
        }
        expireRequests(now);
        if (markView) {
            for (auto& [id, pending] : remoteRequests) {
                (void)id;
                if (pending.sent || pending.status != GLOW_QUEUED) continue;
                pending.sent = true;
                if (pending.packet) {
                    pending.packet->mSenderSubId = subId;
                    mutations.push_back(*pending.packet);
                } else if (pending.ttlPacket) {
                    pending.ttlPacket->mSenderSubId = subId;
                    ttlMutations.push_back(*pending.ttlPacket);
                } else if (pending.blockPacket) {
                    pending.blockPacket->mSenderSubId = subId;
                    blockMutations.push_back(*pending.blockPacket);
                }
            }
        }
        if (pendingStyleUiRequest && clientNonce && committedView && StyleUiOpen::canSendToServer()) {
            uiOpen.emplace();
            uiOpen->nonce        = clientNonce;
            uiOpen->fromChat     = pendingStyleUiFromChat;
            uiOpen->config       = pendingStyleUiCfg;
            uiOpen->mSenderSubId = subId;
            pendingStyleUiRequest = false;
        }
        view = currentView;
    }
    if (request) request->sendToServer();
    for (auto const& mutation : mutations) mutation.sendToServer();
    for (auto const& mutation : ttlMutations) mutation.sendToServer();
    for (auto const& mutation : blockMutations) mutation.sendToServer();
    if (uiOpen) uiOpen->sendToServer();
    return view;
}

std::map<int64_t, Clock::time_point> currentClientDeadlines() {
    std::lock_guard lock(clientMutex);
    return clientActorDeadlines;
}

std::shared_ptr<core::BlockWorldView const> updateClientBlocks(Level const& level, Player const&) {
    std::lock_guard lock(clientMutex);
    return clientLevel == &level ? currentBlockView : nullptr;
}

std::map<core::BlockCoordKey, Clock::time_point> currentClientBlockDeadlines() {
    std::lock_guard lock(clientMutex);
    return clientBlockDeadlines;
}

bool requestStyleUiOpen(core::ClientStyleConfig const& cfg, bool fromChat) {
    std::lock_guard lock(clientMutex);
    if (!clientLevel || !clientNonce || !committedView || !StyleUiOpen::canSendToServer()) return false;
    pendingStyleUiRequest  = true;
    pendingStyleUiFromChat = fromChat;
    pendingStyleUiCfg      = core::sanitizeClientStyle(cfg);
    return true;
}
#endif

GlowContextV1 remoteContext() {
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (clientLevel) {
        const auto caps = remoteSupported ? uint32_t{GLOW_CAP_READ | GLOW_CAP_REMOTE_REQUEST} : 0u;
        const auto state =
            markView ? GLOW_SYNC_READY : (remoteSupported ? GLOW_SYNC_WAITING : GLOW_SYNC_UNAVAILABLE);
        return {GLOW_ROLE_REMOTE, caps, static_cast<uint32_t>(state), 0, clientViewer};
    }
#endif
    return {};
}

uint32_t readRemoteMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1* output) {
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (!output || !core::isValidMarkKey({viewer, target})) return GLOW_INVALID_ARGUMENT;
    if (!clientLevel) return GLOW_NO_WORLD;
    if (viewer.first != clientViewer.first || viewer.second != clientViewer.second) return GLOW_DENIED;
    if (!remoteSupported) return GLOW_UNSUPPORTED;
    if (!markView) return GLOW_SYNC_PENDING;
    const auto id   = core::targetIdentity(target);
    const auto mark = markView->find(id);
    if (mark == markView->end()) return GLOW_NOT_FOUND;
    if (const auto dIt = clientTargetDeadlines.find(id); dIt != clientTargetDeadlines.end()) {
        if (Clock::now() >= dIt->second) return GLOW_NOT_FOUND;
    }
    *output = core::unpackRgb(mark->second);
    return GLOW_OK;
#else
    (void)viewer;
    (void)target;
    (void)output;
    return GLOW_NO_WORLD;
#endif
}

uint32_t readRemoteMarkInfo(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowMarkInfoV1* output) {
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (!output || !core::isValidMarkKey({viewer, target})) return GLOW_INVALID_ARGUMENT;
    if (!clientLevel) return GLOW_NO_WORLD;
    if (viewer.first != clientViewer.first || viewer.second != clientViewer.second) return GLOW_DENIED;
    if (!remoteSupported) return GLOW_UNSUPPORTED;
    if (!markView) return GLOW_SYNC_PENDING;
    const auto id   = core::targetIdentity(target);
    const auto mark = markView->find(id);
    if (mark == markView->end()) return GLOW_NOT_FOUND;
    uint64_t remainingMs = 0;
    if (const auto dIt = clientTargetDeadlines.find(id); dIt != clientTargetDeadlines.end()) {
        const auto now = Clock::now();
        if (now >= dIt->second) return GLOW_NOT_FOUND;
        remainingMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(dIt->second - now).count());
    }
    std::memset(output, 0, sizeof(*output));
    output->color        = core::unpackRgb(mark->second);
    output->remaining_ms = remainingMs;
    return GLOW_OK;
#else
    (void)viewer;
    (void)target;
    (void)output;
    return GLOW_NO_WORLD;
#endif
}

uint32_t requestRemoteMark(core::MarkKey mark, std::optional<GlowRgbV1> color, uint64_t* id) {
    if (!id || !core::isValidMarkKey(mark)) return GLOW_INVALID_ARGUMENT;
    if (host::hasWorld()) return GLOW_UNSUPPORTED;
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (!clientLevel) return GLOW_NO_WORLD;
    if (!remoteSupported) return GLOW_UNSUPPORTED;
    if (!markView) return GLOW_SYNC_PENDING;
    const auto now = Clock::now();
    expireRequests(now);
    if (remoteRequests.size() >= 128
        || std::ranges::count_if(remoteRequests, [](auto const& pair) {
               return pair.second.status == GLOW_QUEUED;
           }) >= 32) {
        return GLOW_BUSY;
    }

    MarkRequest packet;
    packet.nonce = clientNonce;
    packet.id    = ++lastRequestId;
    packet.mark  = mark;
    packet.rgb   = color ? core::packRgb(*color) : core::kEraseMarkSentinel;
    PendingRequest pending;
    pending.packet  = packet;
    pending.expires = now + 10s;
    remoteRequests.emplace(packet.id, std::move(pending));
    *id = packet.id;
    return GLOW_QUEUED;
#else
    (void)color;
    return GLOW_NO_WORLD;
#endif
}

uint32_t requestRemoteMarkWithTtl(core::MarkKey mark, GlowRgbV1 color, uint64_t durationMs, uint64_t* id) {
    if (durationMs == 0) return requestRemoteMark(mark, color, id);
    if (!id || !core::isValidMarkKey(mark) || durationMs > core::kMaxMarkDurationMs) return GLOW_INVALID_ARGUMENT;
    if (host::hasWorld()) return GLOW_UNSUPPORTED;
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (!clientLevel) return GLOW_NO_WORLD;
    if (!remoteSupported || !MarkRequestTtl::canSendToServer()) return GLOW_UNSUPPORTED;
    if (!markView) return GLOW_SYNC_PENDING;
    const auto now = Clock::now();
    expireRequests(now);
    if (remoteRequests.size() >= 128
        || std::ranges::count_if(remoteRequests, [](auto const& pair) {
               return pair.second.status == GLOW_QUEUED;
           }) >= 32) {
        return GLOW_BUSY;
    }

    MarkRequestTtl packet;
    packet.nonce      = clientNonce;
    packet.id         = ++lastRequestId;
    packet.mark       = mark;
    packet.rgb        = core::packRgb(color);
    packet.durationMs = durationMs;
    PendingRequest pending;
    pending.ttlPacket = packet;
    pending.expires   = now + 10s;
    remoteRequests.emplace(packet.id, std::move(pending));
    *id = packet.id;
    return GLOW_QUEUED;
#else
    (void)color;
    return GLOW_NO_WORLD;
#endif
}

uint32_t pollRemoteResult(uint64_t id, uint32_t* status) {
    if (!status || !id) return GLOW_INVALID_ARGUMENT;
    if (host::hasWorld()) return GLOW_UNSUPPORTED;
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (!clientLevel) return GLOW_NO_WORLD;
    const auto now = Clock::now();
    expireRequests(now);
    const auto found = remoteRequests.find(id);
    if (found == remoteRequests.end()) return GLOW_NOT_FOUND;
    if (found->second.status == GLOW_QUEUED) return GLOW_QUEUED;
    *status = found->second.status;
    remoteRequests.erase(found);
    return GLOW_OK;
#else
    return GLOW_NO_WORLD;
#endif
}

uint32_t readRemoteBlockMarkInfo(GlowPlayerKeyV1 viewer, GlowBlockPosV1 pos, GlowMarkInfoV1* output) {
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (!output || !core::isValidPlayerKey(viewer) || !core::isValidBlockPos(pos)) return GLOW_INVALID_ARGUMENT;
    if (!clientLevel) return GLOW_NO_WORLD;
    if (viewer.first != clientViewer.first || viewer.second != clientViewer.second) return GLOW_DENIED;
    if (!remoteSupported) return GLOW_UNSUPPORTED;
    if (!committedBlockView) return GLOW_SYNC_PENDING;
    const auto coord = core::toBlockCoordKey(pos);
    const auto mark  = committedBlockView->blocks.find(coord);
    if (mark == committedBlockView->blocks.end()) return GLOW_NOT_FOUND;
    uint64_t remainingMs = 0;
    if (const auto dIt = clientBlockDeadlines.find(coord); dIt != clientBlockDeadlines.end()) {
        const auto now = Clock::now();
        if (now >= dIt->second) return GLOW_NOT_FOUND;
        remainingMs =
            static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(dIt->second - now).count());
    }
    std::memset(output, 0, sizeof(*output));
    output->color        = core::unpackRgb(mark->second.rgb);
    output->remaining_ms = remainingMs;
    return GLOW_OK;
#else
    (void)viewer;
    (void)pos;
    (void)output;
    return GLOW_NO_WORLD;
#endif
}

uint32_t requestRemoteBlockMark(
    GlowPlayerKeyV1          viewer,
    GlowBlockPosV1           pos,
    std::optional<GlowRgbV1> color,
    uint64_t                 durationMs,
    uint64_t*                outRequestId
) {
    if (!outRequestId || !core::isValidPlayerKey(viewer) || !core::isValidBlockPos(pos)
        || (!color ? durationMs != 0 : durationMs > core::kMaxMarkDurationMs)) {
        return GLOW_INVALID_ARGUMENT;
    }
    if (host::hasWorld()) return GLOW_UNSUPPORTED;
#ifdef GLOW_CLIENT
    std::lock_guard lock(clientMutex);
    if (!clientLevel) return GLOW_NO_WORLD;
    if (!remoteSupported || !BlockMarkRequest::canSendToServer()) return GLOW_UNSUPPORTED;
    if (!markView) return GLOW_SYNC_PENDING;
    const auto now = Clock::now();
    expireRequests(now);
    if (remoteRequests.size() >= 128
        || std::ranges::count_if(remoteRequests, [](auto const& pair) {
               return pair.second.status == GLOW_QUEUED;
           }) >= 32) {
        return GLOW_BUSY;
    }

    BlockMarkRequest packet;
    packet.nonce      = clientNonce;
    packet.id         = ++lastRequestId;
    packet.viewer     = viewer;
    packet.pos        = core::toBlockCoordKey(pos);
    packet.rgb        = color ? core::packRgb(*color) : core::kEraseMarkSentinel;
    packet.durationMs = durationMs;
    PendingRequest pending;
    pending.blockPacket = packet;
    pending.expires     = now + 10s;
    remoteRequests.emplace(packet.id, std::move(pending));
    *outRequestId = packet.id;
    return GLOW_QUEUED;
#else
    (void)color;
    (void)durationMs;
    return GLOW_NO_WORLD;
#endif
}

} // namespace glow::sync

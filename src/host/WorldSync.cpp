#include "host/WorldSync.h"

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
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include <random>
#endif

#include <algorithm>
#include <bit>
#include <chrono>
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

    uint64_t                       nonce{};
    uint64_t                       sequence{};
    uint32_t                       flags{};
    core::OutlineSettings          settings{};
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
        nonce    = *token;
        id       = *request;
        mark     = {{*first, *second}, *target};
        rgb      = *color;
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

    uint64_t                          nonce{};
    uint64_t                          sequence{};
    uint32_t                          flags{};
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

struct HelloRequest {
    NetworkIdentifier network;
    SubClientId       subId;
    uint64_t          nonce;
};

struct Session {
    HelloRequest          peer;
    Clock::time_point     accepted;
    uint64_t              sequence{};
    core::RuntimeWorldView sent;
    uint64_t              lastRequest{};
    uint64_t              markSequence{};
    core::PersistentMarks sentMarks;
};

struct QueuedMarkRequest {
    NetworkIdentifier network;
    SubClientId       subId;
    MarkRequest       request;
};

std::mutex                        requestsMutex;
std::vector<HelloRequest>         requests;
std::vector<QueuedMarkRequest>    markRequests;
std::map<core::ViewerIdentity, Session> sessions;
Clock::time_point                 lastSweep;
uint64_t                          lastSyncedRevision{};
Level const*                      serverLevel{};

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
        if (pendingForPeer < 32) markRequests.push_back({from, msg.mSenderSubId, msg});
    }
};

uint32_t applyRemoteMark(Level& level, CommandPermissionLevel permission, MarkRequest const& request) {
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
    return host::setMark(viewer, target, core::unpackRgb(request.rgb));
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
    return applyRemoteMark(level, permission, request);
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

void clearServer() {
    sessions.clear();
    {
        std::lock_guard lock(requestsMutex);
        requests.clear();
        markRequests.clear();
    }
    lastSweep          = {};
    lastSyncedRevision = 0;
    serverLevel        = nullptr;
}

void tickServer(Level& level) {
    if (serverLevel != &level) {
        if (serverLevel) clearServer();
        serverLevel = &level;
    }

    const auto now             = Clock::now();
    const auto currentRevision = host::worldRevision();
    bool       hasPending      = false;
    {
        std::lock_guard lock(requestsMutex);
        hasPending = !requests.empty() || !markRequests.empty();
    }
    if (currentRevision == lastSyncedRevision && !hasPending && (now - lastSweep < 150ms)) return;
    lastSweep          = now;
    lastSyncedRevision = currentRevision;

    std::vector<HelloRequest>      pending;
    std::vector<QueuedMarkRequest> mutations;
    {
        std::lock_guard lock(requestsMutex);
        pending.swap(requests);
        mutations.swap(markRequests);
    }

    auto const network = ll::service::getServerNetworkHandler();
    if (!network) {
        sessions.clear();
        return;
    }

    for (auto const& hello : pending) {
        auto* player = network->_getServerPlayer(hello.network, hello.subId);
        if (!player || !Update::canSendTo(*player)) continue;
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
        if (!sender || &sender->getLevel() != &level || !MarkReply::canSendTo(*sender)
            || !MarkView::canSendTo(*sender)) {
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

    for (auto it = sessions.begin(); it != sessions.end();) {
        auto& session = it->second;
        auto* player  = network->_getServerPlayer(session.peer.network, session.peer.subId);
        if (!player || !Update::canSendTo(*player)) {
            it = sessions.erase(it);
            continue;
        }
        const auto viewer = host::playerKey(*player);
        if (it->first != core::viewerIdentity(viewer)) {
            it = sessions.erase(it);
            continue;
        }
        if (auto const rows = host::loadMarks(level, viewer)) {
            core::RuntimeWorldView current{host::outlineSettings(), {}};
            for (auto const& mark : host::resolveMarks(level, *rows, player)) {
                current.marks.emplace(
                    mark.actor,
                    core::RuntimeBinding{mark.runtimeId, core::packRgb(mark.color)}
                );
            }
            sendUpdate(*player, session, std::move(current));
            if (MarkReply::canSendTo(*player) && MarkView::canSendTo(*player)) {
                sendMarkView(*player, session, *rows);
            }
        }
        ++it;
    }
    lastSyncedRevision = host::worldRevision();
}

#ifdef GLOW_CLIENT

std::mutex                                    clientMutex;
Level const*                                  clientLevel{};
uint64_t                                      clientNonce{};
uint64_t                                      clientSequence{};
constexpr auto                                snapshotTimeout = 5s;
constexpr auto                                noDeadline      = Clock::time_point::max();
Clock::time_point                             bindingDeadline = noDeadline;
Clock::time_point                             markDeadline    = noDeadline;
std::optional<core::RuntimeWorldView>         committedView;
std::optional<core::RuntimeWorldView>         incoming;
std::shared_ptr<core::RuntimeWorldView const> currentView;
ll::event::ListenerPtr                        clientExit;

GlowPlayerKeyV1                       clientViewer{};
bool                                  remoteSupported{};
uint64_t                              markSequence{};
std::optional<core::PersistentMarks>  markView;
std::optional<core::PersistentMarks>  incomingMarks;

struct PendingRequest {
    MarkRequest       packet;
    Clock::time_point expires;
    uint32_t          status{GLOW_QUEUED};
    bool              sent{};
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
    bindingDeadline = noDeadline;
    markDeadline    = noDeadline;
    committedView.reset();
    incoming.reset();
    currentView.reset();
}

bool shouldSendHello(Clock::time_point now) {
    if (now >= bindingDeadline || now >= markDeadline) restartClientSync();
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
                    if (change.binding.rgb == core::kEraseMarkSentinel) dst.marks.erase(change.actor);
                    else dst.marks.insert_or_assign(change.actor, change.binding);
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
                if (change.rgb == core::kEraseMarkSentinel) dst.erase(id);
                else dst.insert_or_assign(id, change.rgb);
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

#endif

} // namespace

void enable() {
    (void)Hello::sRegistered;
    (void)Update::sRegistered;
    (void)MarkRequest::sRegistered;
    (void)MarkReply::sRegistered;
    (void)MarkView::sRegistered;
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
    std::optional<Hello>                        request;
    std::vector<MarkRequest>                    mutations;
    std::shared_ptr<core::RuntimeWorldView const> view;
    const auto                                  viewer = host::playerKey(player);
    const auto                                  subId  = player.getClientSubId();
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
                pending.packet.mSenderSubId = subId;
                pending.sent                = true;
                mutations.push_back(pending.packet);
            }
        }
        view = currentView;
    }
    if (request) request->sendToServer();
    for (auto const& mutation : mutations) mutation.sendToServer();
    return view;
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
    const auto mark = markView->find(core::targetIdentity(target));
    if (mark == markView->end()) return GLOW_NOT_FOUND;
    *output = core::unpackRgb(mark->second);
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
    remoteRequests.emplace(packet.id, PendingRequest{packet, now + 10s});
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

} // namespace glow::sync

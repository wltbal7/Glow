#include "glow/api_v1.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/Bedrock.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/platform/UUID.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#ifdef GLOW_PROBE_SERVER
#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/event/command/ServerCommandRegisterEvent.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#endif

#ifdef GLOW_PROBE_CLIENT
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#endif

#include <Windows.h>
#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

namespace glow_probe {

#ifdef GLOW_PROBE_SERVER
struct ProbeCommand {
    std::string action;
};
#endif

namespace {

GlowApiV1 const* resolveGlowApi() {
    using GetApiFn = GlowApiV1 const* (*)();
    HMODULE mod    = GetModuleHandleW(L"Glow.dll");
    if (!mod) return nullptr;
    auto fn = reinterpret_cast<GetApiFn>(GetProcAddress(mod, "glowGetApiV1"));
    if (!fn) return nullptr;
    GlowApiV1 const* api = fn();
    if (!api || api->version != 1 || api->size < sizeof(GlowApiV1)) return nullptr;
    return api;
}

GlowPlayerKeyV1 toPlayerKey(Player const& player) {
    auto const& uuid = player.getUuid();
    return {uuid.a, uuid.b};
}

Actor const* findActorByName(Level const& level, std::string_view name) {
    for (auto const* actor : level.getRuntimeActorList()) {
        if (actor && !actor->isPlayer() && actor->getNameTag() == name) return actor;
    }
    return nullptr;
}

GlowTargetKeyV1 toActorTargetKey(Actor const& actor) {
    return {GLOW_TARGET_ACTOR, 0, static_cast<uint64_t>(actor.getOrCreateUniqueID().rawID), 0};
}

bool sameColor(GlowRgbV1 a, GlowRgbV1 b) {
    return a.red == b.red && a.green == b.green && a.blue == b.blue;
}

void writeTextFile(std::filesystem::path const& path, std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

#ifdef GLOW_PROBE_SERVER

constexpr GlowPlayerKeyV1 kOtherViewer{0x1111222233334444ULL, 0x5555666677778888ULL};

class GlowApiProbeMod {
public:
    static GlowApiProbeMod& getInstance() {
        static GlowApiProbeMod instance;
        return instance;
    }

    GlowApiProbeMod() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load() {
        getSelf().getLogger().info("GlowApiProbe loading (server)");
        auto& bus    = ll::event::EventBus::getInstance();
        mCmdListener = bus.emplaceListener<ll::event::ServerCommandRegisterEvent>([this](auto&) { registerCommand(); });
        return true;
    }

    bool enable() {
        getSelf().getLogger().info("GlowApiProbe enabled (server)");
        return true;
    }

    bool disable() {
        if (mCmdListener) ll::event::EventBus::getInstance().removeListener(mCmdListener);
        mCmdListener = {};
        return true;
    }

private:
    ll::mod::NativeMod&    mSelf;
    ll::event::ListenerPtr mCmdListener;

    void registerCommand() {
        auto& cmd = ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
            "glowprobe",
            "Verify Glow public C API v1 on BDS",
            CommandPermissionLevel::GameDirectors
        );
        cmd.overload<ProbeCommand>().required("action").execute(
            [this](CommandOrigin const& origin, CommandOutput& output, ProbeCommand const& params) {
                runAction(origin, output, params.action);
            }
        );
    }

    void runAction(CommandOrigin const& origin, CommandOutput& output, std::string_view action) {
        auto const* api = resolveGlowApi();
        if (!api) {
            output.error("[GlowApiProbe] Failed to resolve Glow.dll::glowGetApiV1");
            return;
        }
        auto* level = origin.getLevel();
        if (!level) {
            output.error("[GlowApiProbe] No active level");
            return;
        }

        if (action == "local") {
            GlowContextV1 ctx{};
            if (api->get_context(&ctx) != GLOW_OK || ctx.role != GLOW_ROLE_AUTHORITY
                || (ctx.capabilities & (GLOW_CAP_READ | GLOW_CAP_LOCAL_WRITE)) != (GLOW_CAP_READ | GLOW_CAP_LOCAL_WRITE)
                || ctx.sync != GLOW_SYNC_READY) {
                output.error("[GlowApiProbe] Unexpected local get_context result");
                return;
            }
            std::optional<GlowPlayerKeyV1> viewer;
            level->forEachPlayer([&](Player& p) {
                viewer = toPlayerKey(p);
                return false;
            });
            if (!viewer) {
                output.error("[GlowApiProbe] No online player viewer found");
                return;
            }
            auto const* actor = findActorByName(*level, "mp_skel_a");
            if (!actor) {
                output.error("[GlowApiProbe] Target actor mp_skel_a not found");
                return;
            }
            const auto target = toActorTargetKey(*actor);

            uint64_t dummyReq = 0;
            uint32_t dummySt  = 0;
            if (api->request_set_mark(*viewer, target, {1, 2, 3}, &dummyReq) != GLOW_UNSUPPORTED
                || api->poll_result(1, &dummySt) != GLOW_UNSUPPORTED) {
                output.error("[GlowApiProbe] Local authority did not return GLOW_UNSUPPORTED for async API");
                return;
            }

            constexpr GlowRgbV1 expected{255, 64, 192};
            if (api->set_mark(*viewer, target, expected) != GLOW_OK) {
                output.error("[GlowApiProbe] set_mark failed");
                return;
            }
            GlowRgbV1 got{};
            if (api->get_mark(*viewer, target, &got) != GLOW_OK || !sameColor(got, expected)) {
                output.error("[GlowApiProbe] get_mark mismatch after set_mark");
                return;
            }
            writeTextFile(
                getSelf().getModDir() / "local-receipt.json",
                fmt::format(
                    "{{\n  \"ok\": true,\n  \"role\": {},\n  \"capabilities\": {},\n  \"sync\": {},\n  \"targetId\": {},\n  \"rgb\": [{}, {}, {}]\n}}\n",
                    ctx.role,
                    ctx.capabilities,
                    ctx.sync,
                    target.first,
                    got.red,
                    got.green,
                    got.blue
                )
            );
            getSelf().getLogger().info("[GlowApiProbe] LOCAL_PASS");
            output.success("[GlowApiProbe] LOCAL_PASS");
            return;
        }

        if (action == "otherviewer") {
            auto const* actor = findActorByName(*level, "mp_skel_iso");
            if (!actor) {
                output.error("[GlowApiProbe] Target actor mp_skel_iso not found");
                return;
            }
            const auto          target = toActorTargetKey(*actor);
            constexpr GlowRgbV1 red{255, 0, 0};
            if (api->set_mark(kOtherViewer, target, red) != GLOW_OK) {
                output.error("[GlowApiProbe] otherviewer set_mark failed");
                return;
            }
            GlowRgbV1 got{};
            if (api->get_mark(kOtherViewer, target, &got) != GLOW_OK || !sameColor(got, red)) {
                output.error("[GlowApiProbe] otherviewer get_mark mismatch");
                return;
            }
            getSelf().getLogger().info("[GlowApiProbe] OTHER_VIEWER_SET");
            output.success("[GlowApiProbe] OTHER_VIEWER_SET");
            return;
        }

        if (action == "clear") {
            if (auto const* iso = findActorByName(*level, "mp_skel_iso")) {
                const auto target = toActorTargetKey(*iso);
                if (api->clear_mark(kOtherViewer, target) != GLOW_OK) {
                    output.error("[GlowApiProbe] Failed clearing kOtherViewer mark");
                    return;
                }
                GlowRgbV1 got{};
                if (api->get_mark(kOtherViewer, target, &got) != GLOW_NOT_FOUND) {
                    output.error("[GlowApiProbe] Expected GLOW_NOT_FOUND for kOtherViewer");
                    return;
                }
            }
            level->forEachPlayer([&](Player& p) {
                const auto viewer = toPlayerKey(p);
                if (auto const* a = findActorByName(*level, "mp_skel_a")) {
                    const auto target = toActorTargetKey(*a);
                    (void)api->clear_mark(viewer, target);
                }
                return true;
            });
            getSelf().getLogger().info("[GlowApiProbe] CLEAR_PASS");
            output.success("[GlowApiProbe] CLEAR_PASS");
            return;
        }

        output.error("[GlowApiProbe] Unknown action; expected local | otherviewer | clear");
    }
};

#elif defined(GLOW_PROBE_CLIENT)

class GlowApiProbeMod {
public:
    static GlowApiProbeMod& getInstance() {
        static GlowApiProbeMod instance;
        return instance;
    }

    GlowApiProbeMod() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load() {
        getSelf().getLogger().info("GlowApiProbe loading (client)");
        return true;
    }

    bool enable() {
        auto& bus     = ll::event::EventBus::getInstance();
        mExitListener = bus.emplaceListener<ll::event::ClientExitLevelEvent>([this](auto&) { resetState(); });
        mTickListener = bus.emplaceListener<ll::event::ClientLevelTickEvent>([this](auto& ev) { onTick(ev.level()); });
        getSelf().getLogger().info("GlowApiProbe enabled (client)");
        return true;
    }

    bool disable() {
        auto& bus = ll::event::EventBus::getInstance();
        bus.removeListener(mTickListener);
        bus.removeListener(mExitListener);
        resetState();
        return true;
    }

private:
    enum class Phase {
        Idle,
        PollingOpSet,
        WaitingOpSetReplica,
        PollingOpClear,
        WaitingOpClearReplica,
        PollingDeop
    };

    ll::mod::NativeMod&    mSelf;
    ll::event::ListenerPtr mTickListener;
    ll::event::ListenerPtr mExitListener;
    Phase                  mPhase{Phase::Idle};
    uint64_t               mRequestId{};
    int                    mTicksRemaining{};
    GlowPlayerKeyV1        mViewer{};
    GlowTargetKeyV1        mTarget{};

    void resetState() {
        mPhase          = Phase::Idle;
        mRequestId      = 0;
        mTicksRemaining = 0;
        mViewer         = {};
        mTarget         = {};
    }

    void failProbe(std::string const& file, std::string const& reason) {
        getSelf().getLogger().error("[GlowApiProbe] FAIL: {}", reason);
        writeTextFile(
            getSelf().getModDir() / file,
            fmt::format("{{\n  \"ok\": false,\n  \"error\": \"{}\"\n}}\n", reason)
        );
        resetState();
    }

    void onTick(Level& level) {
        auto const* api = resolveGlowApi();
        if (!api) return;

        if (mPhase == Phase::Idle) {
            const auto trigger = getSelf().getModDir() / "trigger.txt";
            std::error_code ec;
            if (!std::filesystem::exists(trigger, ec)) return;
            std::string cmd;
            {
                std::ifstream in(trigger, std::ios::binary);
                std::getline(in, cmd);
            }
            std::filesystem::remove(trigger, ec);
            while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == '\n' || cmd.back() == ' ')) cmd.pop_back();
            startTrigger(level, *api, cmd);
            return;
        }

        if (--mTicksRemaining <= 0) {
            const auto file = (mPhase == Phase::PollingDeop) ? "deop-receipt.json" : "op-receipt.json";
            failProbe(file, "Timed out waiting for async C API completion");
            return;
        }

        if (mPhase == Phase::PollingOpSet) {
            uint32_t   status = 0;
            const auto poll   = api->poll_result(mRequestId, &status);
            if (poll == GLOW_QUEUED) return;
            if (poll != GLOW_OK || status != GLOW_OK) {
                failProbe("op-receipt.json", fmt::format("request_set_mark failed poll={} status={}", poll, status));
                return;
            }
            mPhase          = Phase::WaitingOpSetReplica;
            mTicksRemaining = 40;
            return;
        }

        if (mPhase == Phase::WaitingOpSetReplica) {
            GlowRgbV1 got{};
            if (api->get_mark(mViewer, mTarget, &got) != GLOW_OK || !sameColor(got, {0, 255, 128})) return;
            const auto req = api->request_clear_mark(mViewer, mTarget, &mRequestId);
            if (req != GLOW_QUEUED || mRequestId == 0) {
                failProbe("op-receipt.json", fmt::format("request_clear_mark returned {}", req));
                return;
            }
            mPhase          = Phase::PollingOpClear;
            mTicksRemaining = 200;
            return;
        }

        if (mPhase == Phase::PollingOpClear) {
            uint32_t   status = 0;
            const auto poll   = api->poll_result(mRequestId, &status);
            if (poll == GLOW_QUEUED) return;
            if (poll != GLOW_OK || status != GLOW_OK) {
                failProbe("op-receipt.json", fmt::format("request_clear_mark failed poll={} status={}", poll, status));
                return;
            }
            mPhase          = Phase::WaitingOpClearReplica;
            mTicksRemaining = 40;
            return;
        }

        if (mPhase == Phase::WaitingOpClearReplica) {
            GlowRgbV1 got{};
            if (api->get_mark(mViewer, mTarget, &got) != GLOW_NOT_FOUND) return;
            writeTextFile(
                getSelf().getModDir() / "op-receipt.json",
                fmt::format(
                    "{{\n  \"ok\": true,\n  \"targetId\": {},\n  \"wrongViewerDenied\": true,\n  \"initialMarkRgb\": [255, 64, 192],\n  \"remoteSetRgb\": [0, 255, 128],\n  \"remoteCleared\": true\n}}\n",
                    mTarget.first
                )
            );
            getSelf().getLogger().info("[GlowApiProbe] REMOTE_OP_PASS");
            resetState();
            return;
        }

        if (mPhase == Phase::PollingDeop) {
            uint32_t   status = 0;
            const auto poll   = api->poll_result(mRequestId, &status);
            if (poll == GLOW_QUEUED) return;
            if (poll != GLOW_OK || status != GLOW_DENIED) {
                failProbe("deop-receipt.json", fmt::format("Expected GLOW_DENIED, got poll={} status={}", poll, status));
                return;
            }
            writeTextFile(
                getSelf().getModDir() / "deop-receipt.json",
                fmt::format("{{\n  \"ok\": true,\n  \"status\": {}\n}}\n", status)
            );
            getSelf().getLogger().info("[GlowApiProbe] REMOTE_DEOP_PASS");
            resetState();
        }
    }

    void startTrigger(Level& level, GlowApiV1 const& api, std::string_view cmd) {
        const auto  client = ll::service::getClientInstance();
        auto const* player = client ? client->getLocalPlayer() : nullptr;
        if (!player) {
            failProbe("op-receipt.json", "No LocalPlayer");
            return;
        }
        GlowContextV1 ctx{};
        if (api.get_context(&ctx) != GLOW_OK || ctx.role != GLOW_ROLE_REMOTE
            || (ctx.capabilities & (GLOW_CAP_READ | GLOW_CAP_REMOTE_REQUEST))
                   != (GLOW_CAP_READ | GLOW_CAP_REMOTE_REQUEST)
            || ctx.sync != GLOW_SYNC_READY) {
            failProbe("op-receipt.json", fmt::format("Unexpected remote context role={} caps={} sync={}", ctx.role, ctx.capabilities, ctx.sync));
            return;
        }
        const auto localKey = toPlayerKey(*player);
        if (ctx.viewer.first != localKey.first || ctx.viewer.second != localKey.second) {
            failProbe("op-receipt.json", "Context viewer UUID mismatch");
            return;
        }
        auto const* actor = findActorByName(level, "mp_skel_a");
        if (!actor) {
            failProbe("op-receipt.json", "Target actor mp_skel_a not found on client");
            return;
        }
        mViewer = ctx.viewer;
        mTarget = toActorTargetKey(*actor);

        if (cmd == "run_op") {
            GlowRgbV1 got{};
            if (api.get_mark(mViewer, mTarget, &got) != GLOW_OK || !sameColor(got, {255, 64, 192})) {
                failProbe("op-receipt.json", "Expected initial mark RGB {255,64,192} missing from replica");
                return;
            }
            const GlowPlayerKeyV1 wrongViewer{mViewer.first ^ 1ULL, mViewer.second};
            if (api.get_mark(wrongViewer, mTarget, &got) != GLOW_DENIED) {
                failProbe("op-receipt.json", "Expected GLOW_DENIED for wrong viewer get_mark");
                return;
            }
            const auto req = api.request_set_mark(mViewer, mTarget, {0, 255, 128}, &mRequestId);
            if (req != GLOW_QUEUED || mRequestId == 0) {
                failProbe("op-receipt.json", fmt::format("request_set_mark returned {}", req));
                return;
            }
            mPhase          = Phase::PollingOpSet;
            mTicksRemaining = 200;
            return;
        }

        if (cmd == "run_deop") {
            const auto req = api.request_set_mark(mViewer, mTarget, {255, 0, 0}, &mRequestId);
            if (req != GLOW_QUEUED || mRequestId == 0) {
                failProbe("deop-receipt.json", fmt::format("deop request_set_mark returned {}", req));
                return;
            }
            mPhase          = Phase::PollingDeop;
            mTicksRemaining = 200;
            return;
        }

        failProbe("op-receipt.json", fmt::format("Unknown trigger command '{}'", cmd));
    }
};

#endif

} // namespace
} // namespace glow_probe

LL_REGISTER_MOD(glow_probe::GlowApiProbeMod, glow_probe::GlowApiProbeMod::getInstance());

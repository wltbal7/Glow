#include "ClientStyleStore.h"
#include "host/WorldMarks.h"
#include "host/WorldSync.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/server/ServerStoppingEvent.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/service/Bedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/platform/UUID.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorType.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/dimension/DimensionType.h"
#include "render/GlowMaskTypes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace glow::render {

void enableDrawCapture();
void disableDrawCapture();

namespace {

using Clock = std::chrono::steady_clock;

ll::event::ListenerPtr gServerTick;
ll::event::ListenerPtr gClientTick;
ll::event::ListenerPtr gWorldStopping;
ll::event::ListenerPtr gWorldExit;

std::atomic<std::shared_ptr<GlowPlayerKeyV1 const>>               gObserver;
std::mutex                                                        gLocalDeadlineMutex;
std::map<int64_t, std::pair<int64_t, Clock::time_point>>          gLocalDeadlines;
std::map<core::BlockCoordKey, std::pair<int64_t, Clock::time_point>> gLocalBlockDeadlines;

void collectCandidates(
    Level&                                      level,
    Player const&                               viewer,
    core::RuntimeWorldView const&               view,
    std::map<int64_t, Clock::time_point> const& deadlines
) {
    if (view.marks.empty()) {
        publishMarks({}, view.settings);
        return;
    }
    const auto               dimension = viewer.getDimensionId();
    std::vector<OutlineMark> marks;
    for (auto const* actor : level.getRuntimeActorList()) {
        if (!actor || actor->getDimensionId() != dimension) continue;
        const auto id        = actor->getOrCreateUniqueID().rawID;
        const auto runtimeId = actor->getRuntimeID().rawID;
        const auto color     = view.marks.find(id);
        const bool bound     = color != view.marks.end() && runtimeId == color->second.runtimeId;
        if (!bound) continue;
        auto coverage = ModelCoverage::All;
        if (actor->isType(ActorType::Slime)) coverage = ModelCoverage::SlimeShell;
        else if (actor->isType(ActorType::Warden)) coverage = ModelCoverage::WardenBody;
        else if (actor->isType(ActorType::AreaEffectCloud)) coverage = ModelCoverage::AreaEffectCloud;
        const auto                          dIt = deadlines.find(id);
        std::optional<Clock::time_point>    expiresAt;
        if (dIt != deadlines.end()) expiresAt = dIt->second;
        marks.push_back({id, runtimeId, color->second.rgb, coverage, expiresAt});
    }
    std::ranges::sort(marks, {}, &OutlineMark::id);
    publishMarks(std::move(marks), view.settings);
}

void collectMarks(ll::event::ServerLevelTickEvent& event) {
    const auto  currentObserver = gObserver.load();
    auto const* viewer          = currentObserver
                                    ? event.level().getPlayer(mce::UUID{currentObserver->first, currentObserver->second})
                                    : nullptr;
    if (!viewer) {
        std::lock_guard lock(gLocalDeadlineMutex);
        gLocalDeadlines.clear();
        gLocalBlockDeadlines.clear();
        publishMarks({});
        publishBlockMarks({});
        return;
    }
    const int64_t                        nowEpoch  = core::nowEpochMs();
    const auto                           nowSteady = Clock::now();
    core::RuntimeWorldView               view{host::outlineSettings(), {}};
    std::map<int64_t, Clock::time_point> deadlines;
    {
        std::lock_guard lock(gLocalDeadlineMutex);
        for (auto const& mark : host::resolveMarks(event.level(), *currentObserver, viewer)) {
            view.marks.emplace(mark.actor, core::RuntimeBinding{mark.runtimeId, core::packRgb(mark.color)});
            if (mark.expiresAtMs > 0) {
                auto it = gLocalDeadlines.find(mark.actor);
                if (it == gLocalDeadlines.end() || it->second.first != mark.expiresAtMs) {
                    const auto remMs = std::max<int64_t>(0, mark.expiresAtMs - nowEpoch);
                    const auto tp    = nowSteady + std::chrono::milliseconds{remMs};
                    it               = gLocalDeadlines.insert_or_assign(mark.actor, std::pair{mark.expiresAtMs, tp}).first;
                }
                deadlines.emplace(mark.actor, it->second.second);
            }
        }
        std::erase_if(gLocalDeadlines, [&](auto const& pair) { return !deadlines.contains(pair.first); });
    }
    collectCandidates(event.level(), *viewer, view, deadlines);

    const int32_t                 viewerDim = static_cast<int32_t>(viewer->getDimensionId());
    std::vector<BlockOutlineMark> blockMarks;
    {
        std::lock_guard lock(gLocalDeadlineMutex);
        for (auto const& mark : host::resolveBlockMarks(event.level(), *currentObserver, viewer)) {
            if (mark.pos.dimension != viewerDim) continue;
            std::optional<Clock::time_point> expiresAt;
            if (mark.expiresAtMs > 0) {
                auto it = gLocalBlockDeadlines.find(mark.pos);
                if (it == gLocalBlockDeadlines.end() || it->second.first != mark.expiresAtMs) {
                    const auto remMs = std::max<int64_t>(0, mark.expiresAtMs - nowEpoch);
                    const auto tp    = nowSteady + std::chrono::milliseconds{remMs};
                    it = gLocalBlockDeadlines.insert_or_assign(mark.pos, std::pair{mark.expiresAtMs, tp}).first;
                }
                expiresAt = it->second.second;
            }
            blockMarks.push_back({mark.pos, core::packRgb(mark.color), expiresAt});
        }
        std::ranges::sort(blockMarks, {}, &BlockOutlineMark::pos);
        std::erase_if(gLocalBlockDeadlines, [&](auto const& pair) {
            return !std::ranges::binary_search(blockMarks, pair.first, {}, &BlockOutlineMark::pos);
        });
    }
    publishBlockMarks(std::move(blockMarks), view.settings);
}

void applyMarks(ll::event::ClientLevelTickEvent& event) {
    client::ensureClientStyleCommandRegistered();
    const auto  client = ll::service::getClientInstance();
    auto const* player = client ? client->getLocalPlayer() : nullptr;
    if (player) {
        const auto key = host::playerKey(*player);
        const auto old = gObserver.load();
        if (!old || old->first != key.first || old->second != key.second) {
            gObserver.store(std::make_shared<GlowPlayerKeyV1 const>(key));
        }
        if (!ll::service::getLevel()) {
            const auto view      = sync::updateClient(event.level(), *player);
            const auto blockView = sync::updateClientBlocks(event.level(), *player);
            if (view) collectCandidates(event.level(), *player, *view, sync::currentClientDeadlines());
            else publishMarks({});

            if (blockView) {
                const int32_t                 viewerDim = static_cast<int32_t>(player->getDimensionId());
                const auto                    deadlines = sync::currentClientBlockDeadlines();
                std::vector<BlockOutlineMark> blockMarks;
                blockMarks.reserve(blockView->blocks.size());
                for (auto const& [pos, binding] : blockView->blocks) {
                    if (pos.dimension != viewerDim) continue;
                    std::optional<Clock::time_point> expiresAt;
                    if (const auto dIt = deadlines.find(pos); dIt != deadlines.end()) expiresAt = dIt->second;
                    blockMarks.push_back({pos, binding.rgb, expiresAt});
                }
                auto settings              = view ? view->settings : core::OutlineSettings{};
                settings.blockMerge        = blockView->blockMerge;
                settings.blockClearOnBreak = blockView->blockClearOnBreak;
                publishBlockMarks(std::move(blockMarks), settings);
            } else {
                publishBlockMarks({});
            }
        }
    } else {
        gObserver.store(nullptr);
        publishMarks({});
        publishBlockMarks({});
    }
}

} // namespace

bool enableOutlineRendering() {
    enableDrawCapture();
    auto& bus      = ll::event::EventBus::getInstance();
    gWorldStopping = bus.emplaceListener<ll::event::ServerStoppingEvent>([](auto&) {
        {
            std::lock_guard lock(gLocalDeadlineMutex);
            gLocalDeadlines.clear();
            gLocalBlockDeadlines.clear();
        }
        gObserver.store(nullptr);
        publishMarks({});
        publishBlockMarks({});
    });
    gWorldExit = bus.emplaceListener<ll::event::ClientExitLevelEvent>([](auto&) {
        {
            std::lock_guard lock(gLocalDeadlineMutex);
            gLocalDeadlines.clear();
            gLocalBlockDeadlines.clear();
        }
        gObserver.store(nullptr);
        publishMarks({});
        publishBlockMarks({});
    });
    gServerTick = bus.emplaceListener<ll::event::ServerLevelTickEvent>(collectMarks);
    gClientTick = bus.emplaceListener<ll::event::ClientLevelTickEvent>(applyMarks);
    return true;
}

void disableOutlineRendering() {
    auto& bus = ll::event::EventBus::getInstance();
    bus.removeListener<ll::event::ServerLevelTickEvent>(gServerTick);
    bus.removeListener<ll::event::ServerStoppingEvent>(gWorldStopping);
    bus.removeListener<ll::event::ClientExitLevelEvent>(gWorldExit);
    bus.removeListener<ll::event::ClientLevelTickEvent>(gClientTick);
    {
        std::lock_guard lock(gLocalDeadlineMutex);
        gLocalDeadlines.clear();
        gLocalBlockDeadlines.clear();
    }
    gObserver.store(nullptr);
    publishMarks({});
    publishBlockMarks({});
    disableDrawCapture();
    gClientTick.reset();
    gServerTick.reset();
    gWorldExit.reset();
    gWorldStopping.reset();
}

} // namespace glow::render

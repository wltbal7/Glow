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
#include "render/GlowMaskTypes.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace glow::render {

void enableDrawCapture();
void disableDrawCapture();

namespace {

ll::event::ListenerPtr gServerTick;
ll::event::ListenerPtr gClientTick;
ll::event::ListenerPtr gWorldStopping;
ll::event::ListenerPtr gWorldExit;

std::atomic<std::shared_ptr<GlowPlayerKeyV1 const>> gObserver;

void collectCandidates(Level& level, Player const& viewer, core::RuntimeWorldView const& view) {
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
        marks.push_back({id, runtimeId, color->second.rgb, coverage});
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
        publishMarks({});
        return;
    }
    core::RuntimeWorldView view{host::outlineSettings(), {}};
    for (auto const& mark : host::resolveMarks(event.level(), *currentObserver, viewer)) {
        view.marks.emplace(mark.actor, core::RuntimeBinding{mark.runtimeId, core::packRgb(mark.color)});
    }
    collectCandidates(event.level(), *viewer, view);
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
            const auto view = sync::updateClient(event.level(), *player);
            if (view) collectCandidates(event.level(), *player, *view);
            else publishMarks({});
        }
    } else {
        gObserver.store(nullptr);
        publishMarks({});
    }
}

} // namespace

bool enableOutlineRendering() {
    enableDrawCapture();
    auto& bus      = ll::event::EventBus::getInstance();
    gWorldStopping = bus.emplaceListener<ll::event::ServerStoppingEvent>([](auto&) {
        gObserver.store(nullptr);
        publishMarks({});
    });
    gWorldExit = bus.emplaceListener<ll::event::ClientExitLevelEvent>([](auto&) {
        gObserver.store(nullptr);
        publishMarks({});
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
    gObserver.store(nullptr);
    publishMarks({});
    disableDrawCapture();
    gClientTick.reset();
    gServerTick.reset();
    gWorldExit.reset();
    gWorldStopping.reset();
}

} // namespace glow::render

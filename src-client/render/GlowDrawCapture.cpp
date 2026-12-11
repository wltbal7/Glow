#include "core/Selection.h"
#include "host/WorldMarks.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/Bedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/actor/ActorRenderDispatcher.h"
#include "mc/client/renderer/actor/v2/DataDrivenRendererV2.h"
#include "mc/client/renderer/game/ItemInHandRenderer.h"
#include "mc/client/renderer/game/LevelRenderer.h"
#include "mc/client/renderer/game/LevelRendererPlayer.h"
#include "mc/deps/minecraft_renderer/framebuilder/FrameBuilder.h"
#include "mc/deps/minecraft_renderer/objects/FrameRenderObject.h"
#include "mc/deps/minecraft_renderer/objects/ViewRenderObject.h"
#include "mc/deps/renderer/Camera.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorFlags.h"
#include "mc/world/actor/ActorType.h"
#include "mc/world/actor/OminousItemSpawner.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mod/Glow.h"
#include "render/BlockOutlineShapes.h"
#include "render/GlowCloudOutline.h"
#include "render/GlowMaskTypes.h"

#include <Windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace glow::render {

void logRender(std::string_view message) {
    Glow::getInstance().getSelf().getLogger().info("{}", message);
}

int hookMemory(void* target, void* detour, void** original) {
    return ll::memory::hook(target, detour, original, ll::memory::HookPriority::Normal);
}

void unhookMemory(void* target, void* detour) {
    ll::memory::unhook(target, detour);
}

namespace {

using namespace mce::framebuilder;
using ll::memory::FuncPtr;

using MeshSubmission = std::variant<
    std::reference_wrapper<RenderEnvironmentalTextDescription const>,
    std::reference_wrapper<RenderNametagDescription const>,
    std::reference_wrapper<RenderMeshFallbackDescription const>,
    std::reference_wrapper<RenderChunkGeometryDescription const>,
    std::reference_wrapper<RenderChunkOccludersDescription const>,
    std::reference_wrapper<RenderCrackDescription const>,
    std::reference_wrapper<RenderItemInHandDescription const>,
    std::reference_wrapper<RenderSkinnedMeshDescription const>,
    std::reference_wrapper<RenderBlockSelectionOverlayBlockEntityDescription const>,
    std::reference_wrapper<BlockChangesDescription const>,
    std::reference_wrapper<RenderBatchActorDescription const>>;

using InsertMesh    = void (*)(FrameBuilder*, MeshSubmission const*);
using GenerateFrame = unsigned (*)(DataDrivenRendererV2*, GameplayRelatedRenderData const*);
using IsInvisible   = bool (*)(Actor const*);
using TryAddActor   = bool (*)(DataDrivenRendererV2*, Actor*, std::shared_ptr<ActorRenderer> const*, ShadowContext);
using SubmitAttachable = void (*)(void*, ItemStack const*, AttachableSlotIndex const*, void*, Actor*);

struct MarkSnapshot {
    std::vector<OutlineMark> marks;
    core::OutlineSettings    settings;
};

struct SubmittedActor {
    OutlineMark const*       mark{};
    float                    distanceSquared{};
    std::vector<ModelMatrix> models;
};

struct FrameSelection {
    MarkSnapshot const&                         snapshot;
    glm::vec3                                   camera;
    Actor const*                                excludedPlayer{};
    std::unordered_map<int64_t, SubmittedActor> submitted;
};

struct BlockMarkSnapshot {
    std::vector<BlockOutlineMark> marks;
    core::OutlineSettings         settings{};
};

struct CapturedCamera {
    bool        valid{};
    glm::mat4x4 view{1.0f};
    glm::mat4x4 proj{1.0f};
    glm::vec3   pos{0.0f};
    float       zNear{0.025f};
    float       zFar{256.0f};
};

std::atomic<std::shared_ptr<MarkSnapshot const>>      gPublishedMarks;
std::atomic<std::shared_ptr<BlockMarkSnapshot const>> gPublishedBlocks;
thread_local FrameSelection*                            tlFrameSelection{};
thread_local DataDrivenRendererV2*                      tlActiveRenderer{};

FuncPtr          gInsertTarget{};
FuncPtr          gGenerateTarget{};
FuncPtr          gInvisibleTarget{};
FuncPtr          gTryAddTarget{};
FuncPtr          gAttachableTarget{};
GenerateFrame    gOriginalGenerate{};
InsertMesh       gOriginalInsert{};
IsInvisible      gOriginalInvisible{};
TryAddActor      gOriginalTryAdd{};
SubmitAttachable gOriginalSubmitAttachable{};
bool             gD3D12Installed{};
std::once_flag   gInstallOnce;
std::once_flag   gBlockCamLogOnce;

std::mutex               gSelectionMutex;
std::mutex               gBlockSelectionMutex;
std::mutex               gCameraMutex;
CapturedCamera           gCapturedCamera;
std::atomic_uint64_t     gBlockFrameSeq{1};
std::vector<OutlineMark> gActiveMarks;
core::OutlineSettings    gLastSettings;

thread_local Actor const*                                        tlQueueingHiddenBody{};
thread_local std::vector<std::pair<DataDrivenRendererV2*, int64_t>> tlHiddenBodies;
thread_local Actor const*                                        tlLegacyRenderActor{};

auto& logger() {
    return Glow::getInstance().getSelf().getLogger();
}

OutlineMark const* markedActor(Actor const& actor) {
    if (!tlFrameSelection || &actor == tlFrameSelection->excludedPlayer) return nullptr;
    const auto  id    = actor.getOrCreateUniqueID().rawID;
    const auto& marks = tlFrameSelection->snapshot.marks;
    const auto  mark  = std::ranges::lower_bound(marks, id, {}, &OutlineMark::id);
    return mark != marks.end() && mark->id == id && mark->runtimeId == actor.getRuntimeID().rawID ? &*mark : nullptr;
}

void captureModel(Actor const& actor, OutlineMark const& mark, void const* bytes) {
    auto& submitted = tlFrameSelection->submitted;
    auto  candidate = submitted.find(mark.id);
    if (candidate == submitted.end()) {
        const auto&     position = actor.getPosition();
        const glm::vec3 delta    = glm::vec3{position.x, position.y, position.z} - tlFrameSelection->camera;
        const float     distance = glm::dot(delta, delta);
        candidate                = submitted.emplace(
            mark.id,
            SubmittedActor{&mark, std::isfinite(distance) ? distance : std::numeric_limits<float>::infinity(), {}}
        ).first;
    }
    ModelMatrix model{};
    std::memcpy(model.data(), bytes, sizeof(model));
    auto& models = candidate->second.models;
    if (std::ranges::none_of(models, [&](ModelMatrix const& existing) {
            return std::memcmp(existing.data(), model.data(), sizeof(model)) == 0;
        })) {
        models.push_back(model);
    }
}

void activateSelection(std::vector<OutlineMark> ids, core::OutlineSettings settings) {
    const bool changed = gActiveMarks != ids;
    if (!changed && settings == gLastSettings) return;
    commitFrameSelection(ids, settings, {});
    gLastSettings = settings;
    if (changed) {
        setOutlineTraceActive(!ids.empty());
        logger().info("Glow: {} selected targets", ids.size());
        gActiveMarks = std::move(ids);
    }
}

void finishFrame(std::shared_ptr<MarkSnapshot const> const& snapshot, FrameSelection const& frame) {
    std::vector<SubmittedActor const*> nearest;
    nearest.reserve(frame.submitted.size());
    for (auto const& [id, candidate] : frame.submitted) {
        (void)id;
        nearest.push_back(&candidate);
    }

    core::selectNearestMarks(
        nearest,
        snapshot->settings.maxTargets,
        [](SubmittedActor const* item) { return item->distanceSquared; },
        [](SubmittedActor const* item) { return item->mark->id; }
    );

    std::vector<OutlineMark> ids;
    ids.reserve(nearest.size());
    std::vector<SelectedActorMatrices> modelBatches;
    modelBatches.reserve(nearest.size());
    for (auto const* candidate : nearest) {
        ids.push_back(*candidate->mark);
        modelBatches.push_back({candidate->mark->id, &candidate->models});
    }
    std::ranges::sort(ids, {}, &OutlineMark::id);

    std::lock_guard lock(gSelectionMutex);
    if (gPublishedMarks.load() != snapshot) return;
    const bool changed = gActiveMarks != ids;
    if (changed || snapshot->settings != gLastSettings || !modelBatches.empty()) {
        commitFrameSelection(ids, snapshot->settings, modelBatches);
    }
    gLastSettings = snapshot->settings;
    if (changed) {
        setOutlineTraceActive(!ids.empty());
        logger().info("Glow: {} selected targets", ids.size());
        gActiveMarks = std::move(ids);
    }
}

constexpr uintptr_t kEnqueueVisibilityCheck = 0x6eba7d9;
constexpr uintptr_t kModelVisibilityCheck   = 0x59784fa;

template <size_t Size>
FuncPtr checkedGameFunction(uintptr_t rva, unsigned char const (&prefix)[Size]) {
    const auto               module    = GetModuleHandleW(nullptr);
    auto* const              candidate = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(module) + rva);
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(candidate, &region, sizeof(region)) || region.AllocationBase != module
        || region.State != MEM_COMMIT || (region.Protect & (PAGE_GUARD | PAGE_NOACCESS))
        || std::memcmp(candidate, prefix, Size) != 0) {
        return nullptr;
    }
    return candidate;
}

bool invisible(Actor const* actor) {
    const bool hidden = gOriginalInvisible(actor);
    if (!hidden) return false;
    const auto caller =
        reinterpret_cast<uintptr_t>(_ReturnAddress()) - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (caller == kEnqueueVisibilityCheck && actor == tlQueueingHiddenBody) return false;
    if (caller == kModelVisibilityCheck && tlActiveRenderer
        && std::ranges::find(tlHiddenBodies, std::pair{tlActiveRenderer, actor->getOrCreateUniqueID().rawID})
               != tlHiddenBodies.end()) {
        return false;
    }
    return true;
}

bool tryAddActor(
    DataDrivenRendererV2*                   renderer,
    Actor*                                  actor,
    std::shared_ptr<ActorRenderer> const*   actorRenderer,
    ShadowContext                           shadow
) {
    if (!actor || !gD3D12Installed || shadow == ShadowContext::ShadowOnly
        || shadow == ShadowContext::PlayerShadowMapOnly || !markedActor(*actor) || !gOriginalInvisible(actor)
        || actor->getStatusFlag(ActorFlags::RendersWhenInvisible)) {
        return gOriginalTryAdd(renderer, actor, actorRenderer, shadow);
    }
    const auto  id       = actor->getOrCreateUniqueID().rawID;
    const auto* previous = std::exchange(tlQueueingHiddenBody, actor);
    const bool  queued   = gOriginalTryAdd(renderer, actor, actorRenderer, shadow);
    tlQueueingHiddenBody = previous;
    if (queued) {
        const auto key = std::pair{renderer, id};
        if (std::ranges::find(tlHiddenBodies, key) == tlHiddenBodies.end()) tlHiddenBodies.push_back(key);
    }
    return false;
}

void submitAttachable(
    void*                      context,
    ItemStack const*           item,
    AttachableSlotIndex const* slot,
    void*                      data,
    Actor*                     actor
) {
    const auto caller =
        reinterpret_cast<uintptr_t>(_ReturnAddress()) - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (caller == 0x6ec8c88 && tlActiveRenderer && actor && slot && !tlHiddenBodies.empty()
        && (*slot == AttachableSlotIndex::CarriedItem || *slot == AttachableSlotIndex::OffhandItem)
        && std::ranges::find(tlHiddenBodies, std::pair{tlActiveRenderer, actor->getOrCreateUniqueID().rawID})
               != tlHiddenBodies.end()) {
        static bool logged{};
        if (!std::exchange(logged, true)) logger().info("Glow: skipped duplicate held-item model");
        return;
    }
    gOriginalSubmitAttachable(context, item, slot, data, actor);
}

void installInvisibleCapture() {
    constexpr unsigned char flagPrefix[]    = {0x48, 0x8b, 0x51, 0x10, 0x8b, 0x41, 0x18, 0x48, 0x8b, 0x4a, 0x48};
    constexpr unsigned char enqueuePrefix[] = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x40};
    constexpr unsigned char attachablePrefix[] = {
        0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53,
        0x48, 0x81, 0xec, 0x68, 0x01, 0x00, 0x00
    };

    auto* const flag       = checkedGameFunction(0xbc4f70, flagPrefix);
    auto* const enqueue    = checkedGameFunction(0x6eba680, enqueuePrefix);
    auto* const attachable = checkedGameFunction(0x58bdad0, attachablePrefix);
    if (!flag || !enqueue || !attachable) return;

    if (ll::memory::hook(
            attachable,
            ll::memory::toFuncPtr(&submitAttachable),
            reinterpret_cast<FuncPtr*>(&gOriginalSubmitAttachable),
            ll::memory::HookPriority::Normal
        ) != 0) {
        return;
    }
    gAttachableTarget = attachable;

    if (ll::memory::hook(
            flag,
            ll::memory::toFuncPtr(&invisible),
            reinterpret_cast<FuncPtr*>(&gOriginalInvisible),
            ll::memory::HookPriority::Normal
        ) != 0) {
        return;
    }
    gInvisibleTarget = flag;

    const auto status = ll::memory::hook(
        enqueue,
        ll::memory::toFuncPtr(&tryAddActor),
        reinterpret_cast<FuncPtr*>(&gOriginalTryAdd),
        ll::memory::HookPriority::Normal
    );
    if (status == 0) {
        gTryAddTarget = enqueue;
    } else {
        ll::memory::unhook(gInvisibleTarget, ll::memory::toFuncPtr(&invisible));
        gInvisibleTarget = nullptr;
    }
    logger().info("Glow: invisible actor capture hook={}", status);
}

template <class T>
std::span<T const> capturedVector(void const* scratch, size_t field) {
    const auto*              bytes = static_cast<unsigned char const*>(scratch) + field;
    std::array<uintptr_t, 2> range{};
    std::memcpy(range.data(), bytes, sizeof(range));
    if (range[0] == 0 || range[1] < range[0] || (range[1] - range[0]) % sizeof(T) != 0
        || range[1] - range[0] > 64 * 1024 * 1024) {
        return {};
    }
    return {reinterpret_cast<T const*>(range[0]), (range[1] - range[0]) / sizeof(T)};
}

void inspectBatch() {
    if (!tlFrameSelection || !tlActiveRenderer) return;
    const auto* scratch = tlActiveRenderer->mFrameScratch.get();
    if (!scratch) return;
    auto const& actors     = *scratch->mRenderEntries->mActorsToRender;
    auto const& renderData = *scratch->mRenderEntries->mActorRenderData;
    const auto  transforms = capturedVector<std::array<unsigned char, 88>>(scratch, 0x1b8);
    if (transforms.size() != actors.size() || renderData.size() != actors.size()) return;
    for (size_t i = 0; i < actors.size(); ++i) {
        auto* actor = actors[i];
        if (!actor) continue;
        const auto shadow = static_cast<ShadowContext>(renderData[i].mShadowContext);
        if (shadow == ShadowContext::ShadowOnly || shadow == ShadowContext::PlayerShadowMapOnly) continue;
        auto const* mark = markedActor(*actor);
        if (!mark) continue;
        auto const* data = transforms[i].data();
        if (std::ranges::find(tlHiddenBodies, std::pair{tlActiveRenderer, mark->id}) != tlHiddenBodies.end()) {
            captureModel(*actor, *mark, data);
            enableMaskOnlyDraws();
            constexpr size_t modelWOffset = 15 * sizeof(float);
            std::memcpy(const_cast<unsigned char*>(data) + modelWOffset, &kMaskOnlyModelW, sizeof(kMaskOnlyModelW));
        }
        captureModel(*actor, *mark, data);
    }
}

Actor const* selectLegacyRenderActor(BaseActorRenderContext const& context, Actor const& actor) {
    if (!tlFrameSelection || context.mIsRenderingOnMap) return nullptr;
    ScreenContext const& screen = context.mScreenContext;
    if (screen.isDrawingUI || screen.isDrawingFirstPersonObjects) return nullptr;
    if (markedActor(actor)) return &actor;

    auto const* owner = tlLegacyRenderActor;
    if (!owner || !owner->isType(ActorType::OminousItemSpawner) || !actor.isType(ActorType::ItemEntity)) return nullptr;
    auto const& spawner = static_cast<OminousItemSpawner const&>(*owner);
    if (Actor::tryGetFromEntity(spawner.mDisplayEntity->lock(), false) != &actor) return nullptr;
    static std::atomic_bool logged{};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        logger().info(
            "Glow: attributed ominous display actor {} to spawner {}",
            actor.getOrCreateUniqueID().rawID,
            owner->getOrCreateUniqueID().rawID
        );
    }
    return owner;
}

using LegacyRender =
    void (ActorRenderDispatcher::*)(BaseActorRenderContext&, Actor&, Vec3 const&, Vec3 const&, Vec2 const&, bool);
using LegacyRenderSimple = void (ActorRenderDispatcher::*)(BaseActorRenderContext&, Actor&, bool);

LL_TYPE_INSTANCE_HOOK(
    CaptureLegacyRender,
    ll::memory::HookPriority::Normal,
    ActorRenderDispatcher,
    static_cast<LegacyRender>(&ActorRenderDispatcher::render),
    void,
    BaseActorRenderContext& context,
    Actor&                  actor,
    Vec3 const&             camera,
    Vec3 const&             location,
    Vec2 const&             rotation,
    bool                    ignoreLighting
) {
    const auto saved = std::exchange(tlLegacyRenderActor, selectLegacyRenderActor(context, actor));
    origin(context, actor, camera, location, rotation, ignoreLighting);
    tlLegacyRenderActor = saved;
}

LL_TYPE_INSTANCE_HOOK(
    CaptureLegacyRenderSimple,
    ll::memory::HookPriority::Normal,
    ActorRenderDispatcher,
    static_cast<LegacyRenderSimple>(&ActorRenderDispatcher::render),
    void,
    BaseActorRenderContext& context,
    Actor&                  actor,
    bool                    ignoreLighting
) {
    const auto saved = std::exchange(tlLegacyRenderActor, selectLegacyRenderActor(context, actor));
    origin(context, actor, ignoreLighting);
    tlLegacyRenderActor = saved;
}

LL_TYPE_INSTANCE_HOOK(
    CaptureHeldItemRender,
    ll::memory::HookPriority::Normal,
    ItemInHandRenderer,
    &ItemInHandRenderer::renderItem,
    void,
    BaseActorRenderContext& context,
    Actor&                  actor,
    ItemStack const&        item,
    bool                    posAndRotSetByJSON,
    ItemContextFlags        flags,
    bool                    useMatrixAsIs,
    bool                    renderingMainHand
) {
    const auto saved = std::exchange(tlLegacyRenderActor, selectLegacyRenderActor(context, actor));
    origin(context, actor, item, posAndRotSetByJSON, flags, useMatrixAsIs, renderingMainHand);
    tlLegacyRenderActor = saved;
}

void captureLegacyMesh(MeshSubmission const& submission, Actor const& actor, void const* caller) {
    auto const* mark = markedActor(actor);
    if (mark && actor.isType(ActorType::OminousItemSpawner)) {
        static std::atomic_uint submissions{};
        const auto              bit = 1u << submission.index();
        if (!(submissions.fetch_or(bit, std::memory_order_relaxed) & bit)) {
            logger().info("Glow: ominous item submission {} for spawner {}", submission.index(), mark->id);
        }
    }
    if (!mark) return;
    if (const auto* mesh = std::get_if<std::reference_wrapper<RenderSkinnedMeshDescription const>>(&submission)) {
        captureModel(actor, *mark, &mesh->get());
    } else if (const auto* item = std::get_if<std::reference_wrapper<RenderItemInHandDescription const>>(&submission)) {
        constexpr size_t itemModelOffset = 0x38;
        captureModel(actor, *mark, reinterpret_cast<unsigned char const*>(&item->get()) + itemModelOffset);
    } else if (const auto* fallback =
                   std::get_if<std::reference_wrapper<RenderMeshFallbackDescription const>>(&submission)) {
        constexpr uintptr_t blockActorSubmit      = 0x4def742;
        constexpr size_t    blockActorModelOffset = 0x90;
        const auto          image                 = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if (reinterpret_cast<uintptr_t>(caller) == image + blockActorSubmit) {
            captureModel(actor, *mark, reinterpret_cast<unsigned char const*>(&fallback->get()) + blockActorModelOffset);
        }
    }
}

void insertMesh(FrameBuilder* builder, MeshSubmission const* submission) {
    if (tlLegacyRenderActor && submission) captureLegacyMesh(*submission, *tlLegacyRenderActor, _ReturnAddress());
    if (tlActiveRenderer && submission && submission->index() == 10) inspectBatch();
    gOriginalInsert(builder, submission);
}

unsigned generateFrame(DataDrivenRendererV2* renderer, GameplayRelatedRenderData const* inputs) {
    auto* const previous = tlActiveRenderer;
    tlActiveRenderer     = renderer;
    const auto result    = gOriginalGenerate(renderer, inputs);
    tlActiveRenderer     = previous;
    return result;
}

void installProbes(FrameBuilder& builder) {
    constexpr uintptr_t     generateRva = 0x6eba910;
    constexpr unsigned char prologue[]{
        0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x28, 0x05, 0, 0
    };
    const auto               address = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + generateRva;
    MEMORY_BASIC_INFORMATION region{};
    if (VirtualQuery(reinterpret_cast<void*>(address), &region, sizeof(region))
        && region.AllocationBase == GetModuleHandleW(nullptr)
        && std::memcmp(reinterpret_cast<void const*>(address), prologue, sizeof(prologue)) == 0) {
        auto       target = reinterpret_cast<FuncPtr>(address);
        const auto status = ll::memory::hook(
            target,
            ll::memory::toFuncPtr(&generateFrame),
            reinterpret_cast<FuncPtr*>(&gOriginalGenerate),
            ll::memory::HookPriority::Normal
        );
        if (status == 0) gGenerateTarget = target;
        logger().info("Glow capture: DDRv2 frame function hook={}", status);
    }

    using InsertMember = void (FrameBuilder::*)(MeshSubmission);
    const auto slot    = ll::memory::getVtableIndex(static_cast<InsertMember>(&FrameBuilder::_insert));
    if (slot) {
        auto       target = (*reinterpret_cast<FuncPtr**>(&builder))[*slot];
        FuncPtr    original{};
        const auto status =
            ll::memory::hook(target, ll::memory::toFuncPtr(&insertMesh), &original, ll::memory::HookPriority::Normal);
        if (status == 0) {
            gOriginalInsert = reinterpret_cast<InsertMesh>(original);
            gInsertTarget   = target;
        }
        logger().info("Glow capture: FrameBuilder slot {} hook={}", *slot, status);
    } else {
        logger().warn("Glow capture: FrameBuilder slot unresolved");
    }

    if (probeAndInstallD3D12Hooks()) {
        gD3D12Installed = true;
    } else {
        logger().warn("Glow capture: D3D12 probe initialization failed");
    }

    if (gGenerateTarget && gInsertTarget && gD3D12Installed) {
        installInvisibleCapture();
    }
}

bool isFiniteMat4(glm::mat4x4 const& m) noexcept {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            if (!std::isfinite(m[c][r])) return false;
        }
    }
    return true;
}

std::array<float, 16> toFloatArray(glm::mat4x4 const& m) noexcept {
    std::array<float, 16> out{};
    std::memcpy(out.data(), &m[0][0], sizeof(out));
    return out;
}

void storeCameraSnapshot(::mce::Camera const& camera) {
    glm::mat4x4 const view  = *camera.viewMatrixStack->top()._m;
    glm::mat4x4 const proj  = *camera.projectionMatrixStack->top()._m;
    glm::vec3 const   pos   = *camera.mPosition;
    const float       zNear = camera.mZNear;
    const float       zFar  = camera.mZFar;
    if (!isFiniteMat4(view) || !isFiniteMat4(proj) || proj[0][0] == 0.0f || proj[1][1] == 0.0f) return;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return;
    std::lock_guard lock(gCameraMutex);
    gCapturedCamera = {
        true,
        view,
        proj,
        pos,
        (std::isfinite(zNear) && zNear > 0.0f) ? zNear : 0.025f,
        (std::isfinite(zFar) && zFar > zNear) ? zFar : 256.0f
    };
}

LL_TYPE_INSTANCE_HOOK(
    SetupCameraProbe,
    ll::memory::HookPriority::Normal,
    LevelRendererPlayer,
    &LevelRendererPlayer::setupCamera,
    void,
    ::mce::Camera& camera,
    float          a
) {
    origin(camera, a);
    storeCameraSnapshot(camera);
}

void submitBlockFrameForView(
    BlockMarkSnapshot const&   blockSnapshot,
    BlockSource const*         region,
    glm::vec3 const&           camPos,
    ::mce::Camera const*       fallbackCamera
) {
    if (!region || blockSnapshot.marks.empty()) {
        commitBlockFrame(nullptr);
        return;
    }

    CapturedCamera cam{};
    {
        std::lock_guard lock(gCameraMutex);
        cam = gCapturedCamera;
    }
    if (!cam.valid && fallbackCamera) {
        storeCameraSnapshot(*fallbackCamera);
        std::lock_guard lock(gCameraMutex);
        cam = gCapturedCamera;
    }
    if (!cam.valid) {
        commitBlockFrame(nullptr);
        return;
    }

    std::vector<core::BlockOutlineCandidate> candidates;
    candidates.reserve(blockSnapshot.marks.size());
    const bool keepAirBox = !blockSnapshot.settings.blockClearOnBreak;
    for (auto const& mark : blockSnapshot.marks) {
        auto boxes = extractBlockOutlineBoxes(*region, mark.pos, keepAirBox);
        if (boxes.empty()) continue;
        const double dx     = (static_cast<double>(mark.pos.x) + 0.5) - static_cast<double>(camPos.x);
        const double dy     = (static_cast<double>(mark.pos.y) + 0.5) - static_cast<double>(camPos.y);
        const double dz     = (static_cast<double>(mark.pos.z) + 0.5) - static_cast<double>(camPos.z);
        const double distSq = dx * dx + dy * dy + dz * dz;
        const int64_t expMs = mark.localExpiresAt
                              ? (std::max<int64_t>)(
                                    1,
                                    std::chrono::duration_cast<std::chrono::milliseconds>(
                                        mark.localExpiresAt->time_since_epoch()
                                    ).count()
                                )
                              : 0;
        candidates.push_back({mark.pos, mark.rgb, expMs, distSq, std::move(boxes)});
    }
    if (candidates.empty()) {
        commitBlockFrame(nullptr);
        return;
    }

    auto groups = core::assignBlockOwnerGroups(
        candidates,
        core::kMaxMaxTargets,
        blockSnapshot.settings.blockMerge
    );
    if (groups.empty()) {
        commitBlockFrame(nullptr);
        return;
    }

    glm::mat4x4 viewRel = cam.view;
    const double cx     = static_cast<double>(camPos.x);
    const double cy     = static_cast<double>(camPos.y);
    const double cz     = static_cast<double>(camPos.z);
    const double rx     = static_cast<double>(cam.view[0][0]) * cx
                      + static_cast<double>(cam.view[1][0]) * cy
                      + static_cast<double>(cam.view[2][0]) * cz
                      + static_cast<double>(cam.view[3][0]);
    const double ry     = static_cast<double>(cam.view[0][1]) * cx
                      + static_cast<double>(cam.view[1][1]) * cy
                      + static_cast<double>(cam.view[2][1]) * cz
                      + static_cast<double>(cam.view[3][1]);
    const double rz     = static_cast<double>(cam.view[0][2]) * cx
                      + static_cast<double>(cam.view[1][2]) * cy
                      + static_cast<double>(cam.view[2][2]) * cz
                      + static_cast<double>(cam.view[3][2]);
    const double tx     = static_cast<double>(cam.view[3][0]);
    const double ty     = static_cast<double>(cam.view[3][1]);
    const double tz     = static_cast<double>(cam.view[3][2]);
    const double errWorld  = std::sqrt(rx * rx + ry * ry + rz * rz);
    const double errCamRel = std::sqrt(tx * tx + ty * ty + tz * tz);
    const double posLen    = std::sqrt(cx * cx + cy * cy + cz * cz);
    if (errWorld < errCamRel && posLen > 0.01) {
        viewRel[3][0] = static_cast<float>(rx);
        viewRel[3][1] = static_cast<float>(ry);
        viewRel[3][2] = static_cast<float>(rz);
    }

    std::call_once(gBlockCamLogOnce, [&] {
        logger().info(
            "Glow block camera diag: viewPos=({:.2f},{:.2f},{:.2f}) camObjPos=({:.2f},{:.2f},{:.2f}) "
            "|t|={:.3f} |R*p+t|={:.3f} proj22={:.5f} proj23={:.5f} proj32={:.5f} proj33={:.5f} zNear={:.4f} zFar={:.1f}",
            camPos.x,
            camPos.y,
            camPos.z,
            cam.pos.x,
            cam.pos.y,
            cam.pos.z,
            errCamRel,
            errWorld,
            cam.proj[2][2],
            cam.proj[2][3],
            cam.proj[3][2],
            cam.proj[3][3],
            cam.zNear,
            cam.zFar
        );
    });

    auto sub      = std::make_shared<BlockFrameSubmission>();
    sub->frameId  = gBlockFrameSeq.fetch_add(1, std::memory_order_relaxed);
    sub->viewRel  = toFloatArray(viewRel);
    sub->proj     = toFloatArray(cam.proj);
    sub->zNear    = cam.zNear;
    sub->zFar     = cam.zFar;
    sub->settings = blockSnapshot.settings;
    core::buildBlockGroupMesh(
        groups,
        camPos.x,
        camPos.y,
        camPos.z,
        sub->vertices,
        sub->indices,
        sub->groups
    );
    if (sub->groups.empty()) {
        commitBlockFrame(nullptr);
    } else {
        commitBlockFrame(std::move(sub));
    }
}

LL_TYPE_INSTANCE_HOOK(
    RenderLevelProbe,
    ll::memory::HookPriority::Normal,
    LevelRenderer,
    &LevelRenderer::renderLevel,
    void,
    ScreenContext&           context,
    FrameRenderObject const& frame
) {
    if (auto* builder = context.frameBuilder->get()) {
        std::call_once(gInstallOnce, [&] { installProbes(*builder); });
    }
    const auto snapshot      = gPublishedMarks.load();
    const auto blockSnapshot = gPublishedBlocks.load();
    if ((!snapshot && !blockSnapshot) || !gD3D12Installed) {
        origin(context, frame);
        return;
    }

    const auto  client = ll::service::getClientInstance();
    auto const* player = client ? client->getLocalPlayer() : nullptr;
    if (!player) {
        origin(context, frame);
        return;
    }

    const auto& playerPosition = player->getPosition();
    glm::vec3   camera{playerPosition.x, playerPosition.y, playerPosition.z};
    const auto& views = *frame.mViews;
    const auto  view  = std::ranges::find_if(views, [&](ViewRenderObject const& candidate) {
        return !candidate.mViewData->mIsShadowPass
            && candidate.mClientData->mClientSubId == static_cast<uchar>(player->getClientSubId());
    });
    if (view != views.end()) camera = *view->mViewData->mCameraPos;

    if (snapshot && gGenerateTarget && gInsertTarget) {
        FrameSelection selection{*snapshot, camera, client->getRenderPlayerModel() ? nullptr : player, {}};
        auto*          previous = std::exchange(tlFrameSelection, &selection);
        tlHiddenBodies.clear();
        origin(context, frame);
        tlHiddenBodies.clear();
        tlFrameSelection = previous;
        finishFrame(snapshot, selection);
    } else {
        origin(context, frame);
    }

    if (blockSnapshot) {
        BlockSource* region = client->getRegion();
        if (!region) region = &player->getDimension().getBlockSourceFromMainChunkSource();
        submitBlockFrameForView(*blockSnapshot, region, camera, &context.camera);
    } else {
        commitBlockFrame(nullptr);
    }
}

} // namespace

bool selectCloudOutline(int64_t id, uint64_t runtimeId, float x, float y, float z) {
    if (!tlFrameSelection) return false;
    const auto& marks = tlFrameSelection->snapshot.marks;
    const auto  mark  = std::ranges::lower_bound(marks, id, {}, &OutlineMark::id);
    if (mark == marks.end() || mark->id != id || mark->runtimeId != runtimeId
        || mark->coverage != ModelCoverage::AreaEffectCloud) {
        return false;
    }
    const auto  delta    = glm::vec3{x, y, z} - tlFrameSelection->camera;
    const float distance = glm::dot(delta, delta);
    if (!std::isfinite(distance)) return false;
    tlFrameSelection->submitted.try_emplace(id, SubmittedActor{&*mark, distance, {}});
    return true;
}

void publishMarks(std::vector<OutlineMark> ids, core::OutlineSettings settings) {
    std::lock_guard lock(gSelectionMutex);
    const auto      previous = gPublishedMarks.load();
    setCloudOutlineActive(std::ranges::any_of(ids, [](auto const& mark) {
        return mark.coverage == ModelCoverage::AreaEffectCloud;
    }));
    if (ids.empty()) {
        gPublishedMarks.store(nullptr);
        activateSelection({}, settings);
    } else if (!previous || previous->marks != ids || previous->settings != settings) {
        gPublishedMarks.store(std::make_shared<MarkSnapshot const>(MarkSnapshot{std::move(ids), settings}));
    }
}

void publishBlockMarks(std::vector<BlockOutlineMark> marks, core::OutlineSettings settings) {
    std::lock_guard lock(gBlockSelectionMutex);
    const auto      previous = gPublishedBlocks.load();
    if (marks.empty()) {
        gPublishedBlocks.store(nullptr);
        commitBlockFrame(nullptr);
    } else if (!previous || previous->marks != marks || previous->settings != settings) {
        gPublishedBlocks.store(
            std::make_shared<BlockMarkSnapshot const>(BlockMarkSnapshot{std::move(marks), settings})
        );
    }
}

void enableDrawCapture() {
    enableCloudOutline();
    SetupCameraProbe::hook();
    RenderLevelProbe::hook();
    const auto detailed = CaptureLegacyRender::hook();
    const auto simple   = CaptureLegacyRenderSimple::hook();
    const auto heldItem = CaptureHeldItemRender::hook();
    logger().info("Glow: individual actor render hooks {} {} held item {}", detailed, simple, heldItem);
}

void disableDrawCapture() {
    disableCloudOutline();
    CaptureHeldItemRender::unhook();
    CaptureLegacyRenderSimple::unhook();
    CaptureLegacyRender::unhook();
    RenderLevelProbe::unhook();
    SetupCameraProbe::unhook();
    if (gTryAddTarget) ll::memory::unhook(gTryAddTarget, ll::memory::toFuncPtr(&tryAddActor));
    if (gAttachableTarget) ll::memory::unhook(gAttachableTarget, ll::memory::toFuncPtr(&submitAttachable));
    if (gInvisibleTarget) ll::memory::unhook(gInvisibleTarget, ll::memory::toFuncPtr(&invisible));
    if (gD3D12Installed) {
        uninstallD3D12Hooks();
        gD3D12Installed = false;
    }
    if (gGenerateTarget) ll::memory::unhook(gGenerateTarget, ll::memory::toFuncPtr(&generateFrame));
    if (gInsertTarget) ll::memory::unhook(gInsertTarget, ll::memory::toFuncPtr(&insertMesh));
}

} // namespace glow::render

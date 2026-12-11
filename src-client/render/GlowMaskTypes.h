#pragma once

#include "core/BlockOutline.h"
#include "core/MarkTypes.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

struct ID3D12Device;
struct ID3D12GraphicsCommandList;

namespace glow::render {

enum class ModelCoverage : uint8_t {
    All             = 0,
    SlimeShell      = 1,
    WardenBody      = 2,
    AreaEffectCloud = 3
};

struct OutlineMark {
    int64_t                                       id{};
    uint64_t                                      runtimeId{};
    std::optional<uint32_t>                       rgb;
    ModelCoverage                                 coverage{};
    std::optional<std::chrono::steady_clock::time_point> localExpiresAt;

    bool operator==(OutlineMark const&) const = default;
};

// The native affine model matrix stores 1.0f in component [15]. A distinct finite value
// tags extra mask-only draws for invisible actors without altering their world pose.
inline constexpr float    kMaskOnlyModelW = 0.99999905f;
inline constexpr uint32_t kMaxMaskOwners  = 254;

using ModelMatrix = std::array<float, 16>;

struct ModelOwner {
    int64_t       id{};
    uint16_t      colorIndex{};
    ModelCoverage coverage{};
};

/// Immutable flat open-addressed hash table published per frame for lock-free DrawIndexedInstanced lookups.
class ActiveModelTable {
public:
    struct Entry {
        ModelMatrix   model{};
        uint64_t      hash{};
        int64_t       id{};
        uint16_t      colorIndex{};
        ModelCoverage coverage{};
        uint8_t       state{}; // 0 = empty, 1 = unique owner, 2 = ambiguous (multiple owners share matrix)
    };

    ActiveModelTable() = default;

    explicit ActiveModelTable(std::vector<Entry> items) {
        if (items.empty()) return;
        size_t cap = 64;
        while (cap < items.size() * 2) cap <<= 1;
        mSlots.resize(cap);
        mMask = cap - 1;
        for (auto const& item : items) {
            size_t idx = static_cast<size_t>(item.hash) & mMask;
            while (mSlots[idx].state != 0) idx = (idx + 1) & mMask;
            mSlots[idx] = item;
        }
        mSize = items.size();
    }

    [[nodiscard]] bool empty() const noexcept { return mSize == 0; }

    [[nodiscard]] static uint64_t hashModel(ModelMatrix const& model) noexcept {
        auto const words = std::bit_cast<std::array<uint64_t, 8>>(model);
        uint64_t   h     = 0;
        for (uint64_t w : words) {
            w ^= w >> 30;
            w *= 0xbf58476d1ce4e5b9ull;
            w ^= w >> 27;
            w *= 0x94d049bb133111ebull;
            w ^= w >> 31;
            h ^= w + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        }
        return h == 0 ? 1 : h;
    }

    [[nodiscard]] std::optional<ModelOwner> find(ModelMatrix const& model) const noexcept {
        if (mSlots.empty()) return std::nullopt;
        const uint64_t h   = hashModel(model);
        size_t         idx = static_cast<size_t>(h) & mMask;
        for (;;) {
            auto const& slot = mSlots[idx];
            if (slot.state == 0) return std::nullopt;
            if (slot.hash == h && std::memcmp(slot.model.data(), model.data(), sizeof(ModelMatrix)) == 0) {
                if (slot.state != 1) return std::nullopt;
                return ModelOwner{slot.id, slot.colorIndex, slot.coverage};
            }
            idx = (idx + 1) & mMask;
        }
    }

private:
    std::vector<Entry> mSlots;
    size_t             mMask{};
    size_t             mSize{};
};

struct CloudIndexRun {
    int64_t  actorId{};
    uint64_t runtimeId{};
    unsigned first{};
    unsigned count{};

    bool operator==(CloudIndexRun const&) const = default;
};

struct SelectedActorMatrices {
    int64_t                        id{};
    std::vector<ModelMatrix> const* models{};
};

struct BlockOutlineMark {
    core::BlockCoordKey                                 pos{};
    uint32_t                                            rgb{};
    std::optional<std::chrono::steady_clock::time_point> localExpiresAt;

    bool operator==(BlockOutlineMark const&) const = default;
};

struct BlockFrameSubmission {
    uint64_t                          frameId{};
    std::array<float, 16>             viewRel{};
    std::array<float, 16>             proj{};
    float                             zNear{0.025f};
    float                             zFar{256.0f};
    core::OutlineSettings             settings{};
    std::vector<core::BlockVertex>    vertices;
    std::vector<uint32_t>             indices;
    std::vector<core::BlockDrawGroup> groups;
};

// Lifecycle (ClientRuntime -> GlowObserverBridge -> GlowDrawCapture -> GlowD3D12Hooks/Renderer)
bool enableOutlineRendering();
void disableOutlineRendering();

// GlowObserverBridge <-> GlowDrawCapture
void publishMarks(std::vector<OutlineMark> ids, core::OutlineSettings settings = {});
void publishBlockMarks(std::vector<BlockOutlineMark> marks, core::OutlineSettings settings = {});
bool selectCloudOutline(int64_t id, uint64_t runtimeId, float x, float y, float z);

// GlowDrawCapture <-> GlowD3D12Hooks / GlowMaskRenderer
bool  probeAndInstallD3D12Hooks();
void  installD3D12Hooks(ID3D12Device* device, ID3D12GraphicsCommandList* list);
void  uninstallD3D12Hooks();
void  setOutlineTraceActive(bool active);
void  enableMaskOnlyDraws();
bool  onNativeDrawIndexed(
    void*        commandList,
    unsigned int indices,
    unsigned int instances,
    unsigned int start,
    int          base,
    unsigned int first
);
void  commitFrameSelection(
     std::span<OutlineMark const>          selectedMarks,
     core::OutlineSettings                 settings,
     std::span<SelectedActorMatrices const> frameModels
 );
void commitBlockFrame(std::shared_ptr<BlockFrameSubmission const> frame);

// Diagnostic logging helper implemented in GlowDrawCapture
void logRender(std::string_view message);
int  hookMemory(void* target, void* detour, void** original);
void unhookMemory(void* target, void* detour);

} // namespace glow::render

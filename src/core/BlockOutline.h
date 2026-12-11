#pragma once

#include "core/MarkTypes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace glow::core {

struct BlockBox {
    float minX{};
    float minY{};
    float minZ{};
    float maxX{};
    float maxY{};
    float maxZ{};

    bool operator==(BlockBox const&) const = default;
};

struct BlockVertex {
    float x{};
    float y{};
    float z{};
};

struct BlockOutlineCandidate {
    BlockCoordKey         pos{};
    uint32_t              rgb{};
    int64_t               expiresAtMs{};
    double                distSq{};
    std::vector<BlockBox> boxes;
};

struct BlockOwnerGroup {
    uint32_t                                  groupIndex{};
    uint32_t                                  rgb{};
    int64_t                                   expiresAtMs{};
    double                                    minDistSq{};
    std::vector<BlockOutlineCandidate const*> blocks;
};

struct BlockDrawGroup {
    uint32_t groupIndex{};
    uint32_t rgb{};
    int64_t  expiresAtMs{};
    uint32_t startIndex{};
    uint32_t indexCount{};
};

struct BlockCoordHash {
    size_t operator()(BlockCoordKey const& k) const noexcept {
        uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(k.dimension)) * 0x9e3779b97f4a7c15ull;
        auto     mix = [&h](int32_t v) noexcept {
            uint64_t x = static_cast<uint64_t>(static_cast<uint32_t>(v));
            x ^= x >> 16;
            x *= 0xbf58476d1ce4e5b9ull;
            x ^= x >> 13;
            h ^= x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        };
        mix(k.x);
        mix(k.y);
        mix(k.z);
        return static_cast<size_t>(h);
    }
};

struct BlockColorBucket {
    uint32_t rgb{};
    int64_t  bucket{};

    bool operator==(BlockColorBucket const&) const = default;
};

struct BlockColorBucketHash {
    size_t operator()(BlockColorBucket const& k) const noexcept {
        const uint64_t a = uint64_t{k.rgb} * 0x9e3779b97f4a7c15ull;
        const uint64_t b = static_cast<uint64_t>(k.bucket) * 0xbf58476d1ce4e5b9ull;
        return static_cast<size_t>(a ^ (b + (a << 6) + (a >> 2)));
    }
};

inline int64_t blockExpiryBucket(int64_t expiresAtMs) noexcept {
    if (expiresAtMs <= 0) return 0;
    return std::max<int64_t>(1, expiresAtMs / 250);
}

inline bool isValidBlockBox(BlockBox const& box) noexcept {
    return std::isfinite(box.minX) && std::isfinite(box.minY) && std::isfinite(box.minZ)
        && std::isfinite(box.maxX) && std::isfinite(box.maxY) && std::isfinite(box.maxZ)
        && (box.maxX - box.minX) > 1e-4f && (box.maxY - box.minY) > 1e-4f && (box.maxZ - box.minZ) > 1e-4f;
}

inline bool isUnitBlockBox(BlockCoordKey const& pos, BlockBox const& box) noexcept {
    constexpr float eps = 1e-4f;
    return std::abs(box.minX - static_cast<float>(pos.x)) < eps
        && std::abs(box.minY - static_cast<float>(pos.y)) < eps
        && std::abs(box.minZ - static_cast<float>(pos.z)) < eps
        && std::abs(box.maxX - static_cast<float>(pos.x + 1)) < eps
        && std::abs(box.maxY - static_cast<float>(pos.y + 1)) < eps
        && std::abs(box.maxZ - static_cast<float>(pos.z + 1)) < eps;
}

inline bool hasUnitCube(BlockOutlineCandidate const& block) noexcept {
    return block.boxes.size() == 1 && isUnitBlockBox(block.pos, block.boxes[0]);
}

/// Groups visible blocks into silhouette owner slots nearest-first.
/// When mergeAdjacentSameColor is true, 6-connected blocks with the same RGB and 250ms expiry bucket
/// share one owner slot so GlowMaskPass renders their joint outer silhouette cleanly without interior seams.
inline std::vector<BlockOwnerGroup> assignBlockOwnerGroups(
    std::vector<BlockOutlineCandidate> const& candidates,
    size_t                                    maxOwnerSlots,
    bool                                      mergeAdjacentSameColor
) {
    if (candidates.empty() || maxOwnerSlots == 0) return {};

    std::vector<BlockOutlineCandidate const*> sorted;
    sorted.reserve(candidates.size());
    for (auto const& c : candidates) {
        if (!c.boxes.empty()) sorted.push_back(&c);
    }
    if (sorted.empty()) return {};

    auto compareDist = [](BlockOutlineCandidate const* a, BlockOutlineCandidate const* b) {
        const double da = std::isfinite(a->distSq) ? a->distSq : std::numeric_limits<double>::infinity();
        const double db = std::isfinite(b->distSq) ? b->distSq : std::numeric_limits<double>::infinity();
        if (da != db) return da < db;
        return a->pos < b->pos;
    };
    std::sort(sorted.begin(), sorted.end(), compareDist);

    if (!mergeAdjacentSameColor) {
        const size_t                   limit = (std::min)(sorted.size(), maxOwnerSlots);
        std::vector<BlockOwnerGroup>   groups;
        groups.reserve(limit);
        for (size_t i = 0; i < limit; ++i) {
            auto const* b = sorted[i];
            groups.push_back(BlockOwnerGroup{
                static_cast<uint32_t>(i),
                b->rgb,
                b->expiresAtMs,
                b->distSq,
                {b}
            });
        }
        return groups;
    }

    std::unordered_map<BlockCoordKey, size_t, BlockCoordHash> coordToIndex;
    coordToIndex.reserve(sorted.size());
    for (size_t i = 0; i < sorted.size(); ++i) {
        coordToIndex.try_emplace(sorted[i]->pos, i);
    }

    constexpr std::array<std::array<int32_t, 3>, 6> kNeighbors{{
        {-1, 0, 0},
        {1, 0, 0},
        {0, -1, 0},
        {0, 1, 0},
        {0, 0, -1},
        {0, 0, 1},
    }};

    struct Component {
        uint32_t                                  rgb{};
        int64_t                                   bucket{};
        int64_t                                   expiresAtMs{};
        double                                    minDistSq{};
        BlockCoordKey                             anchor{};
        std::vector<BlockOutlineCandidate const*> blocks;
    };

    std::vector<uint8_t>   visited(sorted.size(), 0);
    std::vector<size_t>    stack;
    std::vector<Component> components;

    for (size_t i = 0; i < sorted.size(); ++i) {
        if (visited[i]) continue;
        visited[i] = 1;
        stack.clear();
        stack.push_back(i);

        Component comp;
        comp.rgb       = sorted[i]->rgb;
        comp.bucket    = blockExpiryBucket(sorted[i]->expiresAtMs);
        comp.expiresAtMs = sorted[i]->expiresAtMs;
        comp.minDistSq = sorted[i]->distSq;
        comp.anchor    = sorted[i]->pos;

        while (!stack.empty()) {
            const size_t idx = stack.back();
            stack.pop_back();
            auto const* cur = sorted[idx];
            comp.blocks.push_back(cur);
            if (cur->distSq < comp.minDistSq || (cur->distSq == comp.minDistSq && cur->pos < comp.anchor)) {
                comp.minDistSq = cur->distSq;
                comp.anchor    = cur->pos;
            }
            if (cur->expiresAtMs > 0 && (comp.expiresAtMs <= 0 || cur->expiresAtMs < comp.expiresAtMs)) {
                comp.expiresAtMs = cur->expiresAtMs;
            }

            for (auto const& d : kNeighbors) {
                const BlockCoordKey nPos{
                    cur->pos.dimension,
                    cur->pos.x + d[0],
                    cur->pos.y + d[1],
                    cur->pos.z + d[2]
                };
                const auto it = coordToIndex.find(nPos);
                if (it == coordToIndex.end() || visited[it->second]) continue;
                auto const* neighbor = sorted[it->second];
                if (neighbor->rgb == comp.rgb && blockExpiryBucket(neighbor->expiresAtMs) == comp.bucket) {
                    visited[it->second] = 1;
                    stack.push_back(it->second);
                }
            }
        }
        std::sort(comp.blocks.begin(), comp.blocks.end(), compareDist);
        components.push_back(std::move(comp));
    }

    std::sort(components.begin(), components.end(), [](Component const& a, Component const& b) {
        const double da = std::isfinite(a.minDistSq) ? a.minDistSq : std::numeric_limits<double>::infinity();
        const double db = std::isfinite(b.minDistSq) ? b.minDistSq : std::numeric_limits<double>::infinity();
        if (da != db) return da < db;
        return a.anchor < b.anchor;
    });

    const size_t                 primaryCount = (std::min)(components.size(), maxOwnerSlots);
    std::vector<BlockOwnerGroup> groups;
    groups.reserve(primaryCount);
    std::unordered_map<BlockColorBucket, size_t, BlockColorBucketHash> foldMap;
    foldMap.reserve(primaryCount);

    for (size_t i = 0; i < primaryCount; ++i) {
        auto& comp = components[i];
        foldMap.try_emplace({comp.rgb, comp.bucket}, i);
        groups.push_back(BlockOwnerGroup{
            static_cast<uint32_t>(i),
            comp.rgb,
            comp.expiresAtMs,
            comp.minDistSq,
            std::move(comp.blocks)
        });
    }

    for (size_t i = primaryCount; i < components.size(); ++i) {
        auto const& comp = components[i];
        const auto  it   = foldMap.find({comp.rgb, comp.bucket});
        if (it == foldMap.end()) continue;
        auto& target = groups[it->second].blocks;
        target.insert(target.end(), comp.blocks.begin(), comp.blocks.end());
    }

    return groups;
}

/// Builds camera-relative triangle meshes per BlockOwnerGroup.
/// Adjacent unit cubes within the same merged group have their shared interior faces culled.
inline void buildBlockGroupMesh(
    std::vector<BlockOwnerGroup> const& groups,
    double                              camX,
    double                              camY,
    double                              camZ,
    std::vector<BlockVertex>&           outVertices,
    std::vector<uint32_t>&              outIndices,
    std::vector<BlockDrawGroup>&        outDraws
) {
    outVertices.clear();
    outIndices.clear();
    outDraws.clear();
    if (groups.empty()) return;

    auto emitQuad = [&](BlockVertex a, BlockVertex b, BlockVertex c, BlockVertex d) {
        const uint32_t base = static_cast<uint32_t>(outVertices.size());
        outVertices.push_back(a);
        outVertices.push_back(b);
        outVertices.push_back(c);
        outVertices.push_back(d);
        outIndices.push_back(base + 0u);
        outIndices.push_back(base + 1u);
        outIndices.push_back(base + 2u);
        outIndices.push_back(base + 0u);
        outIndices.push_back(base + 2u);
        outIndices.push_back(base + 3u);
    };

    auto emitBox = [&](float x0, float y0, float z0, float x1, float y1, float z1, uint32_t faceMask) {
        const BlockVertex v000{x0, y0, z0};
        const BlockVertex v100{x1, y0, z0};
        const BlockVertex v010{x0, y1, z0};
        const BlockVertex v110{x1, y1, z0};
        const BlockVertex v001{x0, y0, z1};
        const BlockVertex v101{x1, y0, z1};
        const BlockVertex v011{x0, y1, z1};
        const BlockVertex v111{x1, y1, z1};

        if (faceMask & (1u << 0u)) emitQuad(v000, v001, v011, v010); // -X
        if (faceMask & (1u << 1u)) emitQuad(v101, v100, v110, v111); // +X
        if (faceMask & (1u << 2u)) emitQuad(v000, v100, v101, v001); // -Y
        if (faceMask & (1u << 3u)) emitQuad(v011, v111, v110, v010); // +Y
        if (faceMask & (1u << 4u)) emitQuad(v100, v000, v010, v110); // -Z
        if (faceMask & (1u << 5u)) emitQuad(v001, v101, v111, v011); // +Z
    };

    std::unordered_set<BlockCoordKey, BlockCoordHash> unitSet;
    for (auto const& group : groups) {
        unitSet.clear();
        if (group.blocks.size() > 1) {
            unitSet.reserve(group.blocks.size());
            for (auto const* b : group.blocks) {
                if (hasUnitCube(*b)) unitSet.insert(b->pos);
            }
        }

        const uint32_t startIndex = static_cast<uint32_t>(outIndices.size());
        for (auto const* b : group.blocks) {
            if (!unitSet.empty() && hasUnitCube(*b)) {
                uint32_t faceMask = 0;
                if (!unitSet.contains({b->pos.dimension, b->pos.x - 1, b->pos.y, b->pos.z})) faceMask |= (1u << 0u);
                if (!unitSet.contains({b->pos.dimension, b->pos.x + 1, b->pos.y, b->pos.z})) faceMask |= (1u << 1u);
                if (!unitSet.contains({b->pos.dimension, b->pos.x, b->pos.y - 1, b->pos.z})) faceMask |= (1u << 2u);
                if (!unitSet.contains({b->pos.dimension, b->pos.x, b->pos.y + 1, b->pos.z})) faceMask |= (1u << 3u);
                if (!unitSet.contains({b->pos.dimension, b->pos.x, b->pos.y, b->pos.z - 1})) faceMask |= (1u << 4u);
                if (!unitSet.contains({b->pos.dimension, b->pos.x, b->pos.y, b->pos.z + 1})) faceMask |= (1u << 5u);
                if (faceMask == 0) continue;
                emitBox(
                    static_cast<float>(static_cast<double>(b->pos.x) - camX),
                    static_cast<float>(static_cast<double>(b->pos.y) - camY),
                    static_cast<float>(static_cast<double>(b->pos.z) - camZ),
                    static_cast<float>(static_cast<double>(b->pos.x + 1) - camX),
                    static_cast<float>(static_cast<double>(b->pos.y + 1) - camY),
                    static_cast<float>(static_cast<double>(b->pos.z + 1) - camZ),
                    faceMask
                );
            } else {
                for (auto const& box : b->boxes) {
                    if (!isValidBlockBox(box)) continue;
                    emitBox(
                        static_cast<float>(static_cast<double>(box.minX) - camX),
                        static_cast<float>(static_cast<double>(box.minY) - camY),
                        static_cast<float>(static_cast<double>(box.minZ) - camZ),
                        static_cast<float>(static_cast<double>(box.maxX) - camX),
                        static_cast<float>(static_cast<double>(box.maxY) - camY),
                        static_cast<float>(static_cast<double>(box.maxZ) - camZ),
                        0x3Fu
                    );
                }
            }
        }

        const uint32_t indexCount = static_cast<uint32_t>(outIndices.size()) - startIndex;
        if (indexCount > 0) {
            outDraws.push_back({group.groupIndex, group.rgb, group.expiresAtMs, startIndex, indexCount});
        }
    }
}

} // namespace glow::core

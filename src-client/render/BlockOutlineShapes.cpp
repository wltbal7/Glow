#include "render/BlockOutlineShapes.h"

#include "mc/deps/core/math/Vec3.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockType.h"
#include "mc/world/phys/AABB.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace glow::render {
namespace {

constexpr size_t kMaxBoxesPerBlock = 16;

core::BlockBox unitCubeBox(core::BlockCoordKey const& pos) noexcept {
    return {
        static_cast<float>(pos.x),
        static_cast<float>(pos.y),
        static_cast<float>(pos.z),
        static_cast<float>(pos.x + 1),
        static_cast<float>(pos.y + 1),
        static_cast<float>(pos.z + 1)
    };
}

std::optional<core::BlockBox> normalizeAabbToWorld(AABB const& aabb, BlockPos const& pos) noexcept {
    const float rawMinX = std::min(aabb.min.x, aabb.max.x);
    const float rawMinY = std::min(aabb.min.y, aabb.max.y);
    const float rawMinZ = std::min(aabb.min.z, aabb.max.z);
    const float rawMaxX = std::max(aabb.min.x, aabb.max.x);
    const float rawMaxY = std::max(aabb.min.y, aabb.max.y);
    const float rawMaxZ = std::max(aabb.min.z, aabb.max.z);
    if (!core::isValidBlockBox({rawMinX, rawMinY, rawMinZ, rawMaxX, rawMaxY, rawMaxZ})) return std::nullopt;

    const float cx = 0.5f * (rawMinX + rawMaxX);
    const float cy = 0.5f * (rawMinY + rawMaxY);
    const float cz = 0.5f * (rawMinZ + rawMaxZ);

    const auto sqDist = [](float x0, float y0, float z0, float x1, float y1, float z1) noexcept {
        const float dx = x0 - x1;
        const float dy = y0 - y1;
        const float dz = z0 - z1;
        return dx * dx + dy * dy + dz * dz;
    };
    const float distLocalSq = sqDist(cx, cy, cz, 0.5f, 0.5f, 0.5f);
    const float distWorldSq = sqDist(
        cx,
        cy,
        cz,
        static_cast<float>(pos.x) + 0.5f,
        static_cast<float>(pos.y) + 0.5f,
        static_cast<float>(pos.z) + 0.5f
    );
    const bool  isLocal = distLocalSq < distWorldSq;
    const float offX    = isLocal ? static_cast<float>(pos.x) : 0.0f;
    const float offY    = isLocal ? static_cast<float>(pos.y) : 0.0f;
    const float offZ    = isLocal ? static_cast<float>(pos.z) : 0.0f;

    const core::BlockBox box{
        rawMinX + offX,
        rawMinY + offY,
        rawMinZ + offZ,
        rawMaxX + offX,
        rawMaxY + offY,
        rawMaxZ + offZ
    };
    return core::isValidBlockBox(box) ? std::optional{box} : std::nullopt;
}

} // namespace

std::vector<core::BlockBox> extractBlockOutlineBoxes(
    BlockSource const&         region,
    core::BlockCoordKey const& pos,
    bool                       keepAirBox
) {
    const BlockPos bpos{pos.x, pos.y, pos.z};
    if (bpos.y < region.getMinHeight() || bpos.y >= region.getMaxHeight()) return {};
    if (!region.getChunk(bpos.x >> 4, bpos.z >> 4)) return {};

    Block const& block = region.getBlock(bpos);
    if (block.isAir()) {
        if (!keepAirBox) return {};
        return {unitCubeBox(pos)};
    }

    BlockType const& type = block.getBlockType();
    const AABB       testBox{
        Vec3{static_cast<float>(pos.x - 1), static_cast<float>(pos.y - 1), static_cast<float>(pos.z - 1)},
        Vec3{static_cast<float>(pos.x + 2), static_cast<float>(pos.y + 2), static_cast<float>(pos.z + 2)}
    };

    std::vector<AABB> rawBoxes;
    type.addAABBs(block, region, bpos, &testBox, rawBoxes);
    if (rawBoxes.empty()) {
        type.addCollisionShapes(block, region, bpos, &testBox, rawBoxes, {});
    }

    AABB       outlineBuf;
    AABB       visualBuf;
    const auto outline = normalizeAabbToWorld(type.getOutline(block, region, bpos, outlineBuf), bpos);
    const auto visual  = normalizeAabbToWorld(type.getVisualShapeInWorld(block, region, bpos, visualBuf), bpos);

    std::vector<core::BlockBox> result;
    if (!rawBoxes.empty()) {
        if (rawBoxes.size() > kMaxBoxesPerBlock) rawBoxes.resize(kMaxBoxesPerBlock);
        result.reserve(rawBoxes.size());
        for (auto const& raw : rawBoxes) {
            const auto norm = normalizeAabbToWorld(raw, bpos);
            if (!norm) continue;
            if (outline) {
                const core::BlockBox clamped{
                    std::max(norm->minX, outline->minX),
                    std::max(norm->minY, outline->minY),
                    std::max(norm->minZ, outline->minZ),
                    std::min(norm->maxX, outline->maxX),
                    std::min(norm->maxY, outline->maxY),
                    std::min(norm->maxZ, outline->maxZ)
                };
                result.push_back(core::isValidBlockBox(clamped) ? clamped : *norm);
            } else {
                result.push_back(*norm);
            }
        }
    }

    if (result.empty()) {
        if (outline) result.push_back(*outline);
        else if (visual) result.push_back(*visual);
        else result.push_back(unitCubeBox(pos));
    }
    return result;
}

} // namespace glow::render

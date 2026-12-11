#pragma once

#include "core/BlockOutline.h"

#include <vector>

class BlockSource;

namespace glow::render {

[[nodiscard]] std::vector<core::BlockBox> extractBlockOutlineBoxes(
    BlockSource const&         region,
    core::BlockCoordKey const& pos,
    bool                       keepAirBox
);

} // namespace glow::render

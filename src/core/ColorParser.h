#pragma once

#include "glow/api_v1.h"

#include <optional>
#include <string_view>

namespace glow::core {

/// Parses a color name (case-insensitive) or #RRGGBB / 0xRRGGBB / RRGGBB hex string (optionally quoted).
std::optional<GlowRgbV1> parseColor(std::string_view input);

} // namespace glow::core

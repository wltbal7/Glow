#include "core/ColorParser.h"
#include "core/MarkTypes.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <string>
#include <utility>

namespace glow::core {
namespace {

constexpr bool isHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

std::optional<GlowRgbV1> parseHex6(std::string_view hex) {
    if (hex.size() != 6 || !std::ranges::all_of(hex, isHexDigit)) return std::nullopt;
    uint32_t   value{};
    const auto result = std::from_chars(hex.data(), hex.data() + hex.size(), value, 16);
    if (result.ec == std::errc{} && result.ptr == hex.data() + hex.size()) {
        return unpackRgb(value);
    }
    return std::nullopt;
}

} // namespace

std::optional<GlowRgbV1> parseColor(std::string_view input) {
    while (!input.empty() && (input.front() == ' ' || input.front() == '\t')) input.remove_prefix(1);
    while (!input.empty() && (input.back() == ' ' || input.back() == '\t')) input.remove_suffix(1);
    if (input.size() >= 2 && ((input.front() == '"' && input.back() == '"') || (input.front() == '\'' && input.back() == '\''))) {
        input.remove_prefix(1);
        input.remove_suffix(1);
    }
    if (input.empty()) return std::nullopt;

    if (input.size() == 7 && input.front() == '#') {
        return parseHex6(input.substr(1));
    }
    if (input.size() == 8 && input[0] == '0' && (input[1] == 'x' || input[1] == 'X')) {
        return parseHex6(input.substr(2));
    }
    if (input.size() == 6) {
        if (const auto rgb = parseHex6(input)) return rgb;
    }

    if (input.size() > 32) return std::nullopt;
    std::string lower(input);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });

    static constexpr std::array<std::pair<std::string_view, uint32_t>, 30> kNamedColors{{
        {"aqua",         0x00ffff},
        {"black",        0x000000},
        {"blue",         0x0000ff},
        {"brown",        0x8b4513},
        {"cyan",         0x00ffff},
        {"dark_aqua",    0x00aaaa},
        {"dark_blue",    0x0000aa},
        {"dark_gray",    0x555555},
        {"dark_green",   0x00aa00},
        {"dark_grey",    0x555555},
        {"dark_purple",  0xaa00aa},
        {"dark_red",     0xaa0000},
        {"gold",         0xffd700},
        {"gray",         0x808080},
        {"green",        0x00ff00},
        {"grey",         0x808080},
        {"light_purple", 0xff55ff},
        {"lime",         0x80ff00},
        {"magenta",      0xff00ff},
        {"maroon",       0x800000},
        {"navy",         0x000080},
        {"olive",        0x808000},
        {"orange",       0xffa500},
        {"pink",         0xff69b4},
        {"purple",       0x800080},
        {"red",          0xff0000},
        {"silver",       0xc0c0c0},
        {"teal",         0x008080},
        {"white",        0xffffff},
        {"yellow",       0xffff00},
    }};

    for (auto const& [name, rgb] : kNamedColors) {
        if (name == lower) return unpackRgb(rgb);
    }
    return std::nullopt;
}

} // namespace glow::core

#pragma once

#include "glow/api_v1.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace glow::core {

inline constexpr uint32_t kMinMaxTargets     = 1;
inline constexpr uint32_t kMaxMaxTargets     = 254;
inline constexpr uint32_t kDefaultMaxTargets = 32;
inline constexpr uint32_t kEraseMarkSentinel = 0x01000000u;
inline constexpr size_t   kMaxTagRuleLength  = 128;

struct OutlineSettings {
    bool     darkEdge{true};
    bool     halo{false};
    uint32_t maxTargets{kDefaultMaxTargets};

    bool operator==(OutlineSettings const&) const = default;
};

struct MarkKey {
    GlowPlayerKeyV1 viewer{};
    GlowTargetKeyV1 target{};
};

struct StoredMark {
    GlowTargetKeyV1 target{};
    GlowRgbV1       color{};
};

struct TagRuleKey {
    GlowPlayerKeyV1 viewer{};
    std::string     tag;
};

struct StoredTagRule {
    GlowPlayerKeyV1 viewer{};
    std::string     tag;
    GlowRgbV1       color{};

    bool operator==(StoredTagRule const& other) const noexcept {
        return viewer.first == other.viewer.first && viewer.second == other.viewer.second && tag == other.tag
            && color.red == other.color.red && color.green == other.color.green && color.blue == other.color.blue;
    }
};

struct ResolvedMark {
    int64_t   actor{};
    uint64_t  runtimeId{};
    GlowRgbV1 color{};
};

using ViewerIdentity = std::pair<uint64_t, uint64_t>;
using TargetIdentity = std::tuple<uint32_t, uint64_t, uint64_t>;

constexpr ViewerIdentity viewerIdentity(GlowPlayerKeyV1 viewer) noexcept {
    return {viewer.first, viewer.second};
}

constexpr TargetIdentity targetIdentity(GlowTargetKeyV1 target) noexcept {
    return {target.kind, target.first, target.second};
}

constexpr bool isWildcardPlayerKey(GlowPlayerKeyV1 viewer) noexcept {
    return viewer.first == 0 && viewer.second == 0;
}

constexpr bool isValidPlayerKey(GlowPlayerKeyV1 viewer) noexcept {
    return viewer.first != 0 || viewer.second != 0;
}

constexpr bool isValidTagName(std::string_view tag) noexcept {
    if (tag.empty() || tag.size() > kMaxTagRuleLength) return false;
    if (tag.front() == ' ' || tag.back() == ' ') return false;
    for (unsigned char ch : tag) {
        if (ch < 0x20u || ch == 0x7Fu) return false;
    }
    return true;
}

constexpr bool isValidTagRuleKey(TagRuleKey const& rule) noexcept {
    return (isWildcardPlayerKey(rule.viewer) || isValidPlayerKey(rule.viewer)) && isValidTagName(rule.tag);
}

constexpr bool isValidTargetKey(GlowTargetKeyV1 target) noexcept {
    if (target.reserved != 0) return false;
    if (target.kind == GLOW_TARGET_ACTOR) return target.first != 0 && target.second == 0;
    return target.kind == GLOW_TARGET_PLAYER && (target.first != 0 || target.second != 0);
}

constexpr bool isValidMarkKey(MarkKey const& mark) noexcept {
    return isValidPlayerKey(mark.viewer) && isValidTargetKey(mark.target);
}

constexpr uint32_t packRgb(GlowRgbV1 color) noexcept {
    return (uint32_t{color.red} << 16) | (uint32_t{color.green} << 8) | uint32_t{color.blue};
}

constexpr GlowRgbV1 unpackRgb(uint32_t rgb) noexcept {
    return {
        static_cast<uint8_t>((rgb >> 16) & 0xFFu),
        static_cast<uint8_t>((rgb >> 8) & 0xFFu),
        static_cast<uint8_t>(rgb & 0xFFu)
    };
}

} // namespace glow::core

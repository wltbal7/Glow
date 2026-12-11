#pragma once

#include "glow/api_v1.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace glow::core {

inline constexpr uint32_t kMinMaxTargets         = 1;
inline constexpr uint32_t kMaxMaxTargets         = 254;
inline constexpr uint32_t kDefaultMaxTargets     = 32;
inline constexpr uint32_t kEraseMarkSentinel     = 0x01000000u;
inline constexpr size_t   kMaxTagRuleLength      = 128;
inline constexpr size_t   kMaxRuleKeyLength      = 256;
inline constexpr uint64_t kMaxMarkDurationMs     = 365ull * 24ull * 60ull * 60ull * 1000ull;
inline constexpr float    kMaxRuleDistance       = 1024.0f;
inline constexpr int64_t  kExpiryBlinkWindowMs   = 2000;
inline constexpr float    kDefaultBlockRuleDistance = 16.0f;
inline constexpr float    kMaxBlockRuleDistance  = 48.0f;
inline constexpr uint32_t kMaxBlockFillVolume    = 4096u;
inline constexpr size_t   kMaxSyncedBlocksPerViewer = 1024u;

struct OutlineSettings {
    bool     darkEdge{true};
    bool     halo{false};
    uint32_t maxTargets{kDefaultMaxTargets};
    bool     blockMerge{true};
    bool     blockClearOnBreak{true};

    bool operator==(OutlineSettings const&) const = default;
};

struct MarkKey {
    GlowPlayerKeyV1 viewer{};
    GlowTargetKeyV1 target{};
};

struct StoredMark {
    GlowTargetKeyV1 target{};
    GlowRgbV1       color{};
    int64_t         expiresAtMs{0};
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

struct AutoRuleSpec {
    std::string tag;
    std::string entityType;
    float       maxDistance{0.0f};
    uint32_t    maxHealthPct{0};

    bool operator==(AutoRuleSpec const&) const = default;
};

struct AutoRuleKey {
    GlowPlayerKeyV1 viewer{};
    AutoRuleSpec    spec;
};

struct StoredAutoRule {
    GlowPlayerKeyV1 viewer{};
    std::string     ruleKey;
    AutoRuleSpec    spec;
    GlowRgbV1       color{};

    bool operator==(StoredAutoRule const& other) const noexcept {
        return viewer.first == other.viewer.first && viewer.second == other.viewer.second && ruleKey == other.ruleKey
            && spec == other.spec && color.red == other.color.red && color.green == other.color.green
            && color.blue == other.color.blue;
    }
};

struct ResolvedMark {
    int64_t   actor{};
    uint64_t  runtimeId{};
    GlowRgbV1 color{};
    int64_t   expiresAtMs{0};
};

struct BlockCoordKey {
    int32_t dimension{};
    int32_t x{};
    int32_t y{};
    int32_t z{};

    auto operator<=>(BlockCoordKey const&) const = default;
};

struct BlockMarkKey {
    GlowPlayerKeyV1 viewer{};
    BlockCoordKey   pos{};
};

struct StoredBlockMark {
    BlockCoordKey pos{};
    GlowRgbV1     color{};
    int64_t       expiresAtMs{0};

    bool operator==(StoredBlockMark const& other) const noexcept {
        return pos == other.pos && color.red == other.color.red && color.green == other.color.green
            && color.blue == other.color.blue && expiresAtMs == other.expiresAtMs;
    }
};

struct BlockAutoRuleSpec {
    std::string blockType;
    float       maxDistance{0.0f};

    bool operator==(BlockAutoRuleSpec const&) const = default;
};

struct BlockAutoRuleKey {
    GlowPlayerKeyV1   viewer{};
    BlockAutoRuleSpec spec;
};

struct StoredBlockAutoRule {
    GlowPlayerKeyV1   viewer{};
    std::string       ruleKey;
    BlockAutoRuleSpec spec;
    GlowRgbV1         color{};

    bool operator==(StoredBlockAutoRule const& other) const noexcept {
        return viewer.first == other.viewer.first && viewer.second == other.viewer.second && ruleKey == other.ruleKey
            && spec == other.spec && color.red == other.color.red && color.green == other.color.green
            && color.blue == other.color.blue;
    }
};

struct ResolvedBlockMark {
    BlockCoordKey pos{};
    GlowRgbV1     color{};
    int64_t       expiresAtMs{0};

    bool operator==(ResolvedBlockMark const& other) const noexcept {
        return pos == other.pos && color.red == other.color.red && color.green == other.color.green
            && color.blue == other.color.blue && expiresAtMs == other.expiresAtMs;
    }
};

constexpr bool isValidBlockCoord(BlockCoordKey const& pos) noexcept {
    return pos.x >= -30'000'000 && pos.x <= 30'000'000 && pos.z >= -30'000'000 && pos.z <= 30'000'000
        && pos.y >= -1024 && pos.y <= 2048;
}

constexpr bool isValidBlockPos(GlowBlockPosV1 pos) noexcept {
    return isValidBlockCoord({pos.dimension, pos.x, pos.y, pos.z});
}

constexpr BlockCoordKey toBlockCoordKey(GlowBlockPosV1 pos) noexcept {
    return {pos.dimension, pos.x, pos.y, pos.z};
}

constexpr GlowBlockPosV1 toApiBlockPos(BlockCoordKey const& pos) noexcept {
    return {pos.dimension, pos.x, pos.y, pos.z};
}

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

inline int64_t nowEpochMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

/// Computes normalized outline opacity in [0, 1] for timed marks.
/// Permanent marks or marks with >= 2000 ms remaining stay solid (1.0f).
/// During the final 2000 ms, smoothly pulses at 3.5 Hz in [0.18f, 1.0f].
inline float computeExpiryPulseAlpha(int64_t remainingMs) noexcept {
    if (remainingMs <= 0) return 0.0f;
    if (remainingMs >= kExpiryBlinkWindowMs) return 1.0f;
    const double elapsedSec = static_cast<double>(kExpiryBlinkWindowMs - remainingMs) / 1000.0;
    const double wave       = 0.5 + 0.5 * std::cos(elapsedSec * 2.0 * std::numbers::pi * 3.5);
    return static_cast<float>(0.18 + 0.82 * wave);
}

/// Packs an active palette slot.
/// Bits 0..23 hold RGB, bit 24 marks the owner active, and bits 25..31 hold optional
/// quantized opacity in [1, 127] (0 means full opacity 1.0f for v1.0/v1.1 compatibility).
inline uint32_t packPaletteEntry(uint8_t r, uint8_t g, uint8_t b, float alphaScale = 1.0f) noexcept {
    const uint32_t base = 0x01000000u | (uint32_t{r} << 16) | (uint32_t{g} << 8) | uint32_t{b};
    if (!std::isfinite(alphaScale) || alphaScale >= 0.999f) return base;
    if (alphaScale <= 0.0f) return 0u;
    const auto clamped = std::clamp(alphaScale, 0.0f, 1.0f);
    const auto q       = static_cast<uint32_t>(std::clamp<long>(std::lround(clamped * 127.0f), 1L, 127L));
    return base | (q << 25u);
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

inline std::string_view trimAsciiWs(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

inline std::optional<std::string> normalizeNamespacedIdentifier(std::string_view raw) {
    auto trimmed = trimAsciiWs(raw);
    if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
        trimmed = trimAsciiWs(trimmed.substr(1, trimmed.size() - 2));
    }
    if (trimmed.empty() || trimmed.size() > kMaxTagRuleLength) return std::nullopt;

    std::string lower;
    lower.reserve(trimmed.size() + 10);
    int colonCount = 0;
    for (unsigned char ch : trimmed) {
        const unsigned char c = static_cast<unsigned char>(std::tolower(ch));
        if (c == ':') ++colonCount;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-' || c == ':';
        if (!ok) return std::nullopt;
        lower.push_back(static_cast<char>(c));
    }
    if (lower == "any" || colonCount > 1 || lower.front() == ':' || lower.back() == ':') return std::nullopt;
    if (colonCount == 0) lower.insert(0, "minecraft:");
    if (lower.size() > kMaxTagRuleLength) return std::nullopt;
    if (lower.find(':') == lower.size() - 1) return std::nullopt;
    return lower;
}

inline std::optional<std::string> normalizeEntityType(std::string_view raw) {
    return normalizeNamespacedIdentifier(raw);
}

inline std::optional<std::string> normalizeBlockType(std::string_view raw) {
    return normalizeNamespacedIdentifier(raw);
}

inline float roundDistanceValue(float value) noexcept {
    if (!std::isfinite(value) || value <= 0.0f) return 0.0f;
    return std::round(value * 100.0f) / 100.0f;
}

inline std::string formatRuleDistance(float distance) {
    std::array<char, 32> buf{};
    auto [ptr, ec] = std::to_chars(
        buf.data(),
        buf.data() + buf.size(),
        roundDistanceValue(distance),
        std::chars_format::fixed,
        2
    );
    if (ec != std::errc{}) return "0";
    std::string text(buf.data(), ptr);
    while (text.size() > 1 && text.back() == '0') text.pop_back();
    if (!text.empty() && text.back() == '.') text.pop_back();
    return text;
}

inline std::string canonicalAutoRuleKey(AutoRuleSpec const& spec) {
    if (!spec.tag.empty() && spec.entityType.empty() && spec.maxDistance <= 0.0f && spec.maxHealthPct == 0u) {
        return spec.tag;
    }
    std::string key;
    auto        appendClause = [&](std::string_view clause) {
        if (!key.empty()) key.push_back(',');
        key.append(clause);
    };
    if (!spec.tag.empty()) appendClause("tag=" + spec.tag);
    if (!spec.entityType.empty()) appendClause("type=" + spec.entityType);
    if (spec.maxDistance > 0.0f) appendClause("range=" + formatRuleDistance(spec.maxDistance));
    if (spec.maxHealthPct > 0u) appendClause("hp<=" + std::to_string(spec.maxHealthPct));
    return key;
}

inline bool isValidAutoRuleSpec(AutoRuleSpec const& spec) noexcept {
    if (spec.tag.empty() && spec.entityType.empty() && spec.maxDistance <= 0.0f && spec.maxHealthPct == 0u) {
        return false;
    }
    if (!spec.tag.empty() && !isValidTagName(spec.tag)) return false;
    if (!spec.entityType.empty()) {
        const auto norm = normalizeEntityType(spec.entityType);
        if (!norm || *norm != spec.entityType) return false;
    }
    if (spec.maxDistance != 0.0f) {
        if (!std::isfinite(spec.maxDistance) || spec.maxDistance <= 0.0f || spec.maxDistance > kMaxRuleDistance) {
            return false;
        }
    }
    if (spec.maxHealthPct > 100u) return false;
    return canonicalAutoRuleKey(spec).size() <= kMaxRuleKeyLength;
}

inline bool isValidAutoRuleKey(AutoRuleKey const& rule) noexcept {
    return (isWildcardPlayerKey(rule.viewer) || isValidPlayerKey(rule.viewer)) && isValidAutoRuleSpec(rule.spec);
}

inline float effectiveBlockRuleDistance(BlockAutoRuleSpec const& spec) noexcept {
    if (!std::isfinite(spec.maxDistance) || spec.maxDistance <= 0.0f) return kDefaultBlockRuleDistance;
    const float rounded = roundDistanceValue(spec.maxDistance);
    return rounded > 0.0f ? rounded : kDefaultBlockRuleDistance;
}

inline std::string canonicalBlockRuleKey(BlockAutoRuleSpec const& spec) {
    return "block=" + spec.blockType + ",range=" + formatRuleDistance(effectiveBlockRuleDistance(spec));
}

inline bool isValidBlockAutoRuleSpec(BlockAutoRuleSpec const& spec) noexcept {
    if (spec.blockType.empty()) return false;
    const auto norm = normalizeBlockType(spec.blockType);
    if (!norm || *norm != spec.blockType) return false;
    if (spec.maxDistance != 0.0f) {
        if (!std::isfinite(spec.maxDistance) || spec.maxDistance <= 0.0f || spec.maxDistance > kMaxBlockRuleDistance) {
            return false;
        }
        if (roundDistanceValue(spec.maxDistance) <= 0.0f) return false;
    }
    return canonicalBlockRuleKey(spec).size() <= kMaxRuleKeyLength;
}

inline bool isValidBlockAutoRuleKey(BlockAutoRuleKey const& rule) noexcept {
    return (isWildcardPlayerKey(rule.viewer) || isValidPlayerKey(rule.viewer)) && isValidBlockAutoRuleSpec(rule.spec);
}

constexpr bool isValidBlockMarkKey(BlockMarkKey const& mark) noexcept {
    return isValidPlayerKey(mark.viewer) && isValidBlockCoord(mark.pos);
}

inline std::optional<AutoRuleSpec> parseAutoRuleExpression(std::string_view raw) {
    auto trimmed = trimAsciiWs(raw);
    if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
        trimmed = trimAsciiWs(trimmed.substr(1, trimmed.size() - 2));
    }
    if (trimmed.empty()) return std::nullopt;

    if (trimmed.find('=') == std::string_view::npos && trimmed.find(',') == std::string_view::npos
        && trimmed.find('<') == std::string_view::npos) {
        AutoRuleSpec spec;
        spec.tag = std::string(trimmed);
        return isValidAutoRuleSpec(spec) ? std::optional{spec} : std::nullopt;
    }

    AutoRuleSpec spec;
    bool         hasTag = false;
    bool         hasType = false;
    bool         hasRange = false;
    bool         hasHp = false;

    size_t pos = 0;
    while (pos <= trimmed.size()) {
        const size_t           comma  = trimmed.find(',', pos);
        const std::string_view clause = trimAsciiWs(
            comma == std::string_view::npos ? trimmed.substr(pos) : trimmed.substr(pos, comma - pos)
        );
        if (clause.empty()) return std::nullopt;

        const size_t eq = clause.find('=');
        if (eq == std::string_view::npos || eq == 0) return std::nullopt;

        std::string_view keyPart = clause.substr(0, eq);
        const bool       hasLe   = keyPart.ends_with('<');
        if (hasLe) keyPart.remove_suffix(1);
        keyPart = trimAsciiWs(keyPart);

        std::string keyLower;
        keyLower.reserve(keyPart.size());
        for (unsigned char ch : keyPart) keyLower.push_back(static_cast<char>(std::tolower(ch)));

        const std::string_view valPart = trimAsciiWs(clause.substr(eq + 1));
        if (valPart.empty()) return std::nullopt;

        if (keyLower == "tag" && !hasLe && !hasTag) {
            spec.tag = std::string(valPart);
            hasTag   = true;
        } else if (keyLower == "type" && !hasLe && !hasType) {
            const auto norm = normalizeEntityType(valPart);
            if (!norm) return std::nullopt;
            spec.entityType = *norm;
            hasType         = true;
        } else if ((keyLower == "range" || keyLower == "distance" || keyLower == "dist" || keyLower == "r")
                   && !hasLe && !hasRange) {
            float      dist{};
            auto [ptr, ec] = std::from_chars(valPart.data(), valPart.data() + valPart.size(), dist);
            if (ec != std::errc{} || ptr != valPart.data() + valPart.size() || !std::isfinite(dist) || dist <= 0.0f
                || dist > kMaxRuleDistance) {
                return std::nullopt;
            }
            spec.maxDistance = roundDistanceValue(dist);
            if (spec.maxDistance <= 0.0f) return std::nullopt;
            hasRange         = true;
        } else if ((keyLower == "hp" || keyLower == "health") && !hasHp) {
            auto hpText = valPart;
            if (hpText.ends_with('%')) hpText.remove_suffix(1);
            hpText = trimAsciiWs(hpText);
            uint32_t   pct{};
            auto [ptr, ec] = std::from_chars(hpText.data(), hpText.data() + hpText.size(), pct);
            if (ec != std::errc{} || ptr != hpText.data() + hpText.size() || pct < 1u || pct > 100u) {
                return std::nullopt;
            }
            spec.maxHealthPct = pct;
            hasHp             = true;
        } else {
            return std::nullopt;
        }

        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }

    return isValidAutoRuleSpec(spec) ? std::optional{spec} : std::nullopt;
}

constexpr int autoRuleSpecificity(AutoRuleSpec const& spec) noexcept {
    return (!spec.tag.empty() ? 4 : 0) + (!spec.entityType.empty() ? 2 : 0)
         + (spec.maxDistance > 0.0f ? 1 : 0) + (spec.maxHealthPct > 0u ? 1 : 0);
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

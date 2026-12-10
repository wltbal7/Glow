#pragma once

#include "core/MarkTypes.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace glow::core {

enum class StyleOverride : uint8_t {
    Auto = 0,
    Off  = 1,
    On   = 2
};

inline constexpr float kMinWidthScale    = 0.5f;
inline constexpr float kMaxWidthScale    = 2.0f;
inline constexpr float kMinHaloIntensity = 0.0f;
inline constexpr float kMaxHaloIntensity = 2.0f;

inline constexpr std::array<char const*, 19> kClientHotkeyNames{
    "NONE",
    "F6",
    "F7",
    "F8",
    "F9",
    "F10",
    "F11",
    "F12",
    "G",
    "H",
    "J",
    "K",
    "L",
    "O",
    "P",
    "V",
    "B",
    "N",
    "M"
};

struct ClientStyleConfig {
    int           version{1};
    bool          enabled{true};
    float         widthScale{1.0f};
    float         haloIntensity{1.0f};
    StyleOverride darkEdge{StyleOverride::Auto};
    StyleOverride halo{StyleOverride::Auto};
    std::string   toggleKey{"F7"};
    std::string   uiKey{"F8"};

    bool operator==(ClientStyleConfig const&) const = default;
};

constexpr char const* styleOverrideName(StyleOverride mode) noexcept {
    switch (mode) {
    case StyleOverride::Off: return "off";
    case StyleOverride::On: return "on";
    case StyleOverride::Auto:
    default: return "auto";
    }
}

inline std::optional<StyleOverride> parseStyleOverride(std::string_view input) noexcept {
    if (input.size() < 2 || input.size() > 4) return std::nullopt;
    std::array<char, 4> lower{};
    for (size_t i = 0; i < input.size(); ++i) {
        lower[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(input[i])));
    }
    const std::string_view text(lower.data(), input.size());
    if (text == "auto") return StyleOverride::Auto;
    if (text == "off") return StyleOverride::Off;
    if (text == "on") return StyleOverride::On;
    return std::nullopt;
}

inline std::optional<int> parseClientHotkeyCode(std::string_view name) noexcept {
    auto trimmed = trimAsciiWs(name);
    if (trimmed.empty() || trimmed.size() > 8) return std::nullopt;
    std::array<char, 8> upper{};
    for (size_t i = 0; i < trimmed.size(); ++i) {
        upper[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(trimmed[i])));
    }
    const std::string_view text(upper.data(), trimmed.size());
    if (text == "NONE" || text == "OFF" || text == "UNBOUND") return 0;
    if (text.size() == 1 && text[0] >= 'A' && text[0] <= 'Z') return static_cast<int>(text[0]);
    if (text.size() >= 2 && text[0] == 'F') {
        int        fn{};
        auto [ptr, ec] = std::from_chars(text.data() + 1, text.data() + text.size(), fn);
        if (ec == std::errc{} && ptr == text.data() + text.size() && fn >= 1 && fn <= 12) {
            return 0x70 + (fn - 1); // Win32 VK_F1..VK_F12
        }
    }
    return std::nullopt;
}

inline std::optional<std::string> normalizeClientHotkeyName(std::string_view name) {
    const auto code = parseClientHotkeyCode(name);
    if (!code) return std::nullopt;
    if (*code == 0) return std::string("NONE");
    if (*code >= 'A' && *code <= 'Z') return std::string(1, static_cast<char>(*code));
    if (*code >= 0x70 && *code <= 0x7B) return "F" + std::to_string(*code - 0x70 + 1);
    return std::nullopt;
}

inline ClientStyleConfig sanitizeClientStyle(ClientStyleConfig cfg) noexcept {
    cfg.version       = 1;
    cfg.widthScale    = std::isfinite(cfg.widthScale) ? std::clamp(cfg.widthScale, kMinWidthScale, kMaxWidthScale) : 1.0f;
    cfg.haloIntensity = std::isfinite(cfg.haloIntensity)
                          ? std::clamp(cfg.haloIntensity, kMinHaloIntensity, kMaxHaloIntensity)
                          : 1.0f;
    if (cfg.darkEdge != StyleOverride::Auto && cfg.darkEdge != StyleOverride::Off && cfg.darkEdge != StyleOverride::On) {
        cfg.darkEdge = StyleOverride::Auto;
    }
    if (cfg.halo != StyleOverride::Auto && cfg.halo != StyleOverride::Off && cfg.halo != StyleOverride::On) {
        cfg.halo = StyleOverride::Auto;
    }
    cfg.toggleKey = normalizeClientHotkeyName(cfg.toggleKey).value_or("F7");
    cfg.uiKey     = normalizeClientHotkeyName(cfg.uiKey).value_or("F8");
    return cfg;
}

constexpr OutlineSettings applyClientStyleOverrides(
    OutlineSettings const&   world,
    ClientStyleConfig const& local
) noexcept {
    OutlineSettings effective = world;
    if (local.darkEdge != StyleOverride::Auto) effective.darkEdge = (local.darkEdge == StyleOverride::On);
    if (local.halo != StyleOverride::Auto) effective.halo = (local.halo == StyleOverride::On);
    return effective;
}

inline std::string serializeClientStyleJson(ClientStyleConfig const& input) {
    const auto cfg       = sanitizeClientStyle(input);
    auto       formatNum = [](float value) {
        std::array<char, 32> buf{};
        auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), value, std::chars_format::fixed, 3);
        if (ec != std::errc{}) return std::string("1.0");
        std::string text(buf.data(), ptr);
        while (text.size() > 3 && text.back() == '0' && text[text.size() - 2] != '.') text.pop_back();
        return text;
    };
    return std::string("{\n")
         + "  \"version\": 1,\n"
         + "  \"enabled\": " + (cfg.enabled ? "true" : "false") + ",\n"
         + "  \"widthScale\": " + formatNum(cfg.widthScale) + ",\n"
         + "  \"haloIntensity\": " + formatNum(cfg.haloIntensity) + ",\n"
         + "  \"darkEdge\": \"" + styleOverrideName(cfg.darkEdge) + "\",\n"
         + "  \"halo\": \"" + styleOverrideName(cfg.halo) + "\",\n"
         + "  \"toggleKey\": \"" + cfg.toggleKey + "\",\n"
         + "  \"uiKey\": \"" + cfg.uiKey + "\"\n"
         + "}\n";
}

namespace detail {

inline void skipJsonWs(std::string_view text, size_t& pos) noexcept {
    while (pos < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[pos]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos;
        else break;
    }
}

inline bool parseJsonBool(std::string_view text, size_t& pos, bool& out) noexcept {
    if (text.substr(pos).starts_with("true")) {
        pos += 4;
        out = true;
        return true;
    }
    if (text.substr(pos).starts_with("false")) {
        pos += 5;
        out = false;
        return true;
    }
    return false;
}

inline bool parseJsonString(std::string_view text, size_t& pos, std::string& out) {
    if (pos >= text.size() || text[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < text.size()) {
        const char ch = text[pos++];
        if (ch == '"') return true;
        if (static_cast<unsigned char>(ch) < 0x20u) return false;
        if (ch == '\\') {
            if (pos >= text.size()) return false;
            const char esc = text[pos++];
            switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (pos + 4 > text.size()) return false;
                uint32_t cp = 0;
                for (int i = 0; i < 4; ++i) {
                    const char h = text[pos++];
                    cp <<= 4u;
                    if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                    else return false;
                }
                if (cp <= 0x7Fu) out.push_back(static_cast<char>(cp));
                else out.push_back('?');
                break;
            }
            default: return false;
            }
        } else {
            out.push_back(ch);
        }
    }
    return false;
}

inline bool parseJsonNumber(std::string_view text, size_t& pos, double& out) noexcept {
    if (pos >= text.size()) return false;
    const size_t start = pos;
    if (text[pos] == '-') ++pos;
    if (pos >= text.size() || !std::isdigit(static_cast<unsigned char>(text[pos]))) return false;
    if (text[pos] == '0') {
        ++pos;
    } else {
        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) ++pos;
    }
    if (pos < text.size() && text[pos] == '.') {
        ++pos;
        if (pos >= text.size() || !std::isdigit(static_cast<unsigned char>(text[pos]))) return false;
        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) ++pos;
    }
    if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
        ++pos;
        if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) ++pos;
        if (pos >= text.size() || !std::isdigit(static_cast<unsigned char>(text[pos]))) return false;
        while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) ++pos;
    }
    double parsed{};
    auto [ptr, ec] = std::from_chars(text.data() + start, text.data() + pos, parsed);
    if (ec != std::errc{} || ptr != text.data() + pos) return false;
    out = parsed;
    return true;
}

inline bool skipJsonValue(std::string_view text, size_t& pos, int depth = 0) {
    if (depth > 32) return false;
    skipJsonWs(text, pos);
    if (pos >= text.size()) return false;
    const char ch = text[pos];
    if (ch == '"') {
        std::string ignored;
        return parseJsonString(text, pos, ignored);
    }
    if (ch == '{') {
        ++pos;
        skipJsonWs(text, pos);
        if (pos < text.size() && text[pos] == '}') {
            ++pos;
            return true;
        }
        std::string ignoredKey;
        for (;;) {
            skipJsonWs(text, pos);
            if (!parseJsonString(text, pos, ignoredKey)) return false;
            skipJsonWs(text, pos);
            if (pos >= text.size() || text[pos] != ':') return false;
            ++pos;
            if (!skipJsonValue(text, pos, depth + 1)) return false;
            skipJsonWs(text, pos);
            if (pos >= text.size()) return false;
            if (text[pos] == '}') {
                ++pos;
                return true;
            }
            if (text[pos] != ',') return false;
            ++pos;
        }
    }
    if (ch == '[') {
        ++pos;
        skipJsonWs(text, pos);
        if (pos < text.size() && text[pos] == ']') {
            ++pos;
            return true;
        }
        for (;;) {
            if (!skipJsonValue(text, pos, depth + 1)) return false;
            skipJsonWs(text, pos);
            if (pos >= text.size()) return false;
            if (text[pos] == ']') {
                ++pos;
                return true;
            }
            if (text[pos] != ',') return false;
            ++pos;
        }
    }
    if (text.substr(pos).starts_with("true")) {
        pos += 4;
        return true;
    }
    if (text.substr(pos).starts_with("false")) {
        pos += 5;
        return true;
    }
    if (text.substr(pos).starts_with("null")) {
        pos += 4;
        return true;
    }
    double ignoredNum{};
    return parseJsonNumber(text, pos, ignoredNum);
}

} // namespace detail

inline bool parseClientStyleJson(std::string_view json, ClientStyleConfig& out) {
    // Strip UTF-8 BOM if present.
    if (json.size() >= 3 && static_cast<unsigned char>(json[0]) == 0xEF
        && static_cast<unsigned char>(json[1]) == 0xBB && static_cast<unsigned char>(json[2]) == 0xBF) {
        json.remove_prefix(3);
    }
    size_t pos = 0;
    detail::skipJsonWs(json, pos);
    if (pos >= json.size() || json[pos] != '{') return false;
    ++pos;

    ClientStyleConfig parsed{};
    detail::skipJsonWs(json, pos);
    if (pos < json.size() && json[pos] == '}') {
        ++pos;
        detail::skipJsonWs(json, pos);
        if (pos != json.size()) return false;
        out = sanitizeClientStyle(parsed);
        return true;
    }

    std::string key;
    std::string strVal;
    for (;;) {
        detail::skipJsonWs(json, pos);
        if (!detail::parseJsonString(json, pos, key)) return false;
        detail::skipJsonWs(json, pos);
        if (pos >= json.size() || json[pos] != ':') return false;
        ++pos;
        detail::skipJsonWs(json, pos);

        if (key == "enabled") {
            bool flag{};
            if (!detail::parseJsonBool(json, pos, flag)) return false;
            parsed.enabled = flag;
        } else if (key == "widthScale") {
            double num{};
            if (!detail::parseJsonNumber(json, pos, num)) return false;
            parsed.widthScale = static_cast<float>(num);
        } else if (key == "haloIntensity") {
            double num{};
            if (!detail::parseJsonNumber(json, pos, num)) return false;
            parsed.haloIntensity = static_cast<float>(num);
        } else if (key == "darkEdge" || key == "halo") {
            if (!detail::parseJsonString(json, pos, strVal)) return false;
            const auto mode = parseStyleOverride(strVal);
            if (!mode) return false;
            if (key == "darkEdge") parsed.darkEdge = *mode;
            else parsed.halo = *mode;
        } else if (key == "toggleKey" || key == "uiKey") {
            if (!detail::parseJsonString(json, pos, strVal)) return false;
            const auto normKey = normalizeClientHotkeyName(strVal);
            if (!normKey) return false;
            if (key == "toggleKey") parsed.toggleKey = *normKey;
            else parsed.uiKey = *normKey;
        } else if (key == "version") {
            double num{};
            if (!detail::parseJsonNumber(json, pos, num)) return false;
            parsed.version = static_cast<int>(num);
        } else {
            if (!detail::skipJsonValue(json, pos)) return false;
        }

        detail::skipJsonWs(json, pos);
        if (pos >= json.size()) return false;
        if (json[pos] == '}') {
            ++pos;
            break;
        }
        if (json[pos] != ',') return false;
        ++pos;
    }
    detail::skipJsonWs(json, pos);
    if (pos != json.size()) return false;

    out = sanitizeClientStyle(parsed);
    return true;
}

} // namespace glow::core

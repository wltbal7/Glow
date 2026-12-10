#include "host/StyleUiForm.h"

#include "ll/api/form/CustomForm.h"
#include "mc/network/packet/ModalFormCancelReason.h"
#include "mc/platform/UUID.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

namespace glow::host {
namespace {

using Clock = std::chrono::steady_clock;

struct PendingStyleForm {
    GlowPlayerKeyV1         viewer{};
    core::ClientStyleConfig initialCfg{};
    StyleUiApplyCallback    onApplied;
    Clock::time_point       readyAt{};
    int                     retriesLeft{4};
};

std::mutex                   gPendingMutex;
std::deque<PendingStyleForm> gPendingForms;

std::optional<bool> readBoolResult(ll::form::CustomFormResult const& result, char const* name, bool fallback) {
    if (!result) return std::nullopt;
    const auto it = result->find(name);
    if (it == result->end()) return fallback;
    if (auto const* u = std::get_if<uint64>(&it->second)) return *u != 0;
    if (auto const* d = std::get_if<double>(&it->second)) return *d != 0.0;
    if (auto const* s = std::get_if<std::string>(&it->second)) return *s == "true" || *s == "1";
    return fallback;
}

double readNumberResult(ll::form::CustomFormResult const& result, char const* name, double fallback) {
    if (!result) return fallback;
    const auto it = result->find(name);
    if (it == result->end()) return fallback;
    if (auto const* d = std::get_if<double>(&it->second)) return std::isfinite(*d) ? *d : fallback;
    if (auto const* u = std::get_if<uint64>(&it->second)) return static_cast<double>(*u);
    return fallback;
}

std::string readStringResult(ll::form::CustomFormResult const& result, char const* name, std::string const& fallback) {
    if (!result) return fallback;
    const auto it = result->find(name);
    if (it == result->end()) return fallback;
    if (auto const* s = std::get_if<std::string>(&it->second)) return *s;
    return fallback;
}

std::pair<std::vector<std::string>, size_t> buildHotkeyOptions(std::string const& current) {
    std::vector<std::string> options;
    options.reserve(core::kClientHotkeyNames.size() + 1);
    size_t selected = 0;
    bool   found    = false;
    for (auto const* keyName : core::kClientHotkeyNames) {
        if (current == keyName) {
            selected = options.size();
            found    = true;
        }
        options.emplace_back(keyName);
    }
    if (!found && !current.empty()) {
        selected = options.size();
        options.push_back(current);
    }
    return {std::move(options), selected};
}

void enqueueRetry(PendingStyleForm form, std::chrono::milliseconds delay) {
    form.readyAt = Clock::now() + delay;
    std::lock_guard lock(gPendingMutex);
    if (gPendingForms.size() < 64) gPendingForms.push_back(std::move(form));
}

void sendStyleFormToPlayer(Player& player, PendingStyleForm entry) {
    const auto                    cfg         = core::sanitizeClientStyle(entry.initialCfg);
    const std::vector<std::string> modeOptions{"auto", "off", "on"};
    auto [toggleOptions, toggleIdx] = buildHotkeyOptions(cfg.toggleKey);
    auto [uiOptions, uiIdx]         = buildHotkeyOptions(cfg.uiKey);

    ll::form::CustomForm form("Glow Client Settings");
    form.setSubmitButton("Apply");
    form.appendLabel("Configure your local Glow outline style and hotkeys. Changes are saved to client_style.json.");
    form.appendToggle("enabled", "Show Glow Outlines (Local)", cfg.enabled);
    form.appendSlider(
        "width_pct",
        "Outline Width Scale (percent)",
        50.0,
        200.0,
        5.0,
        std::clamp(std::round(static_cast<double>(cfg.widthScale) * 100.0), 50.0, 200.0)
    );
    form.appendSlider(
        "halo_pct",
        "Halo Intensity (percent)",
        0.0,
        200.0,
        10.0,
        std::clamp(std::round(static_cast<double>(cfg.haloIntensity) * 100.0), 0.0, 200.0)
    );
    form.appendDropdown("dark_edge", "Dark Edge Override", modeOptions, static_cast<size_t>(cfg.darkEdge));
    form.appendDropdown("halo", "Halo Glow Override", modeOptions, static_cast<size_t>(cfg.halo));
    form.appendDropdown("toggle_key", "Toggle Outlines Hotkey", toggleOptions, toggleIdx);
    form.appendDropdown("ui_key", "Open Settings Hotkey", uiOptions, uiIdx);
    form.appendToggle("reset", "Reset All Local Settings to Default", false);

    form.sendTo(
        player,
        [captured = std::move(entry)](
            Player&,
            ll::form::CustomFormResult const& result,
            ll::form::FormCancelReason        cancelReason
        ) mutable {
            if (!result) {
                if (cancelReason && *cancelReason == ModalFormCancelReason::UserBusy && captured.retriesLeft > 0) {
                    --captured.retriesLeft;
                    enqueueRetry(std::move(captured), std::chrono::milliseconds{180});
                }
                return;
            }

            if (readBoolResult(result, "reset", false).value_or(false)) {
                if (captured.onApplied) captured.onApplied(core::ClientStyleConfig{});
                return;
            }

            core::ClientStyleConfig updated = captured.initialCfg;
            updated.enabled       = readBoolResult(result, "enabled", updated.enabled).value_or(updated.enabled);
            updated.widthScale    = static_cast<float>(readNumberResult(result, "width_pct", 100.0) / 100.0);
            updated.haloIntensity = static_cast<float>(readNumberResult(result, "halo_pct", 100.0) / 100.0);

            if (const auto darkEdge = core::parseStyleOverride(readStringResult(result, "dark_edge", "auto"))) {
                updated.darkEdge = *darkEdge;
            }
            if (const auto halo = core::parseStyleOverride(readStringResult(result, "halo", "auto"))) {
                updated.halo = *halo;
            }
            if (const auto tKey = core::normalizeClientHotkeyName(readStringResult(result, "toggle_key", updated.toggleKey))) {
                updated.toggleKey = *tKey;
            }
            if (const auto uKey = core::normalizeClientHotkeyName(readStringResult(result, "ui_key", updated.uiKey))) {
                updated.uiKey = *uKey;
            }
            updated = core::sanitizeClientStyle(std::move(updated));

            if (captured.onApplied) captured.onApplied(updated);
        }
    );
}

} // namespace

void scheduleStyleUiForm(
    GlowPlayerKeyV1         viewer,
    core::ClientStyleConfig initialCfg,
    StyleUiApplyCallback    onApplied,
    int                     initialDelayMs
) {
    if (!core::isValidPlayerKey(viewer) || !onApplied) return;
    const auto clampedDelay = std::clamp(initialDelayMs, 0, 2000);
    std::lock_guard lock(gPendingMutex);
    // Replace any pending unshown request for the same viewer so double-taps collapse cleanly.
    std::erase_if(gPendingForms, [&](PendingStyleForm const& existing) {
        return existing.viewer.first == viewer.first && existing.viewer.second == viewer.second;
    });
    if (gPendingForms.size() < 64) {
        gPendingForms.push_back(PendingStyleForm{
            viewer,
            core::sanitizeClientStyle(std::move(initialCfg)),
            std::move(onApplied),
            Clock::now() + std::chrono::milliseconds{clampedDelay},
            4
        });
    }
}

void tickStyleUiForms(Level& level) {
    std::vector<PendingStyleForm> ready;
    const auto                    now = Clock::now();
    {
        std::lock_guard lock(gPendingMutex);
        if (gPendingForms.empty()) return;
        for (auto it = gPendingForms.begin(); it != gPendingForms.end();) {
            if (it->readyAt <= now) {
                ready.push_back(std::move(*it));
                it = gPendingForms.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& item : ready) {
        if (auto* player = level.getPlayer(mce::UUID{item.viewer.first, item.viewer.second})) {
            sendStyleFormToPlayer(*player, std::move(item));
        }
    }
}

void clearStyleUiForms() {
    std::lock_guard lock(gPendingMutex);
    gPendingForms.clear();
}

} // namespace glow::host

#include "ClientStyleStore.h"

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/service/Bedrock.h"
#include "mc/server/commands/CommandFlag.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/server/commands/CommandRegistry.h"
#include "mod/Glow.h"

#if __has_include("ll/api/event/command/ClientCommandRegisterEvent.h")
#include "ll/api/event/command/ClientCommandRegisterEvent.h"
#define GLOW_HAS_CLIENT_CMD_EVENT 1
#else
#define GLOW_HAS_CLIENT_CMD_EVENT 0
#endif

#include <fmt/format.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>

namespace glow::client {

struct StyleEmptyParams {};

struct StyleFloatParams {
    float value{};
};

struct StyleModeParams {
    std::string mode;
};

namespace {

std::mutex              gStyleMutex;
core::ClientStyleConfig gStyle{};
bool                    gStyleInitialized = false;

std::mutex             gCommandMutex;
ll::event::ListenerPtr gClientCommandListener;

std::filesystem::path resolveConfigPath() {
    auto const& dir = Glow::getInstance().getSelf().getConfigDir();
    if (dir.empty()) return {};
    return dir / "client_style.json";
}

bool readFileText(std::filesystem::path const& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const auto endPos = in.tellg();
    if (endPos < 0 || endPos > 1024 * 1024) return false;
    out.resize(static_cast<size_t>(endPos));
    in.seekg(0, std::ios::beg);
    if (!out.empty()) in.read(out.data(), static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(in) || in.eof();
}

bool writeConfigAtomic(std::filesystem::path const& path, core::ClientStyleConfig const& cfg) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;

    const auto temp = path.parent_path() / "client_style.json.tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        const auto json = core::serializeClientStyleJson(cfg);
        out.write(json.data(), static_cast<std::streamsize>(json.size()));
        out.flush();
        if (!out) {
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(path, rmEc);
        ec.clear();
        std::filesystem::rename(temp, path, ec);
        if (ec) {
            std::filesystem::remove(temp, rmEc);
            return false;
        }
    }
    return true;
}

std::string formatStyleSummary(core::ClientStyleConfig const& cfg, std::filesystem::path const& path) {
    return fmt::format(
        "Glow client style: widthScale={:.2f}, haloIntensity={:.2f}, darkEdge={}, halo={} ({})",
        cfg.widthScale,
        cfg.haloIntensity,
        core::styleOverrideName(cfg.darkEdge),
        core::styleOverrideName(cfg.halo),
        path.empty() ? std::string("in-memory") : path.string()
    );
}

bool mutateAndPersist(auto&& mutator) {
    std::lock_guard lock(gStyleMutex);
    auto            updated = gStyle;
    mutator(updated);
    updated = core::sanitizeClientStyle(updated);
    const auto path = resolveConfigPath();
    if (!path.empty() && !writeConfigAtomic(path, updated)) {
        Glow::getInstance().getSelf().getLogger().warn("Glow could not persist {}", path.string());
        return false;
    }
    gStyle = updated;
    return true;
}

void registerGlowStyleCommand() {
    auto& command = ll::command::CommandRegistrar::getInstance(true).getOrCreateCommand(
        "glowstyle",
        "Configure local Glow outline width, halo intensity, and style overrides",
        CommandPermissionLevel::Any
    );
    command.overload<StyleEmptyParams>().execute([](CommandOrigin const&, CommandOutput& output, StyleEmptyParams const&) {
        output.success(formatStyleSummary(currentClientStyle(), clientStylePath()));
    });
    command.overload<StyleEmptyParams>()
        .text("show")
        .execute([](CommandOrigin const&, CommandOutput& output, StyleEmptyParams const&) {
            output.success(formatStyleSummary(currentClientStyle(), clientStylePath()));
        });
    command.overload<StyleEmptyParams>()
        .text("reload")
        .execute([](CommandOrigin const&, CommandOutput& output, StyleEmptyParams const&) {
            if (!reloadClientStyle()) {
                output.error("Glow could not reload client_style.json; keeping current style.");
                return;
            }
            output.success("Reloaded " + formatStyleSummary(currentClientStyle(), clientStylePath()));
        });
    command.overload<StyleEmptyParams>()
        .text("reset")
        .execute([](CommandOrigin const&, CommandOutput& output, StyleEmptyParams const&) {
            if (!resetClientStyle()) {
                output.error("Glow could not save default client_style.json.");
                return;
            }
            output.success("Reset " + formatStyleSummary(currentClientStyle(), clientStylePath()));
        });
    command.overload<StyleFloatParams>()
        .text("width")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, StyleFloatParams const& params) {
            if (!std::isfinite(params.value) || params.value < core::kMinWidthScale || params.value > core::kMaxWidthScale) {
                output.error(fmt::format(
                    "Glow width scale must be between {:.1f} and {:.1f}.",
                    core::kMinWidthScale,
                    core::kMaxWidthScale
                ));
                return;
            }
            if (!setClientStyleWidth(params.value)) {
                output.error("Glow could not save client_style.json.");
                return;
            }
            output.success(formatStyleSummary(currentClientStyle(), clientStylePath()));
        });
    command.overload<StyleFloatParams>()
        .text("halo_intensity")
        .required("value")
        .execute([](CommandOrigin const&, CommandOutput& output, StyleFloatParams const& params) {
            if (!std::isfinite(params.value) || params.value < core::kMinHaloIntensity
                || params.value > core::kMaxHaloIntensity) {
                output.error(fmt::format(
                    "Glow halo_intensity must be between {:.1f} and {:.1f}.",
                    core::kMinHaloIntensity,
                    core::kMaxHaloIntensity
                ));
                return;
            }
            if (!setClientStyleHaloIntensity(params.value)) {
                output.error("Glow could not save client_style.json.");
                return;
            }
            output.success(formatStyleSummary(currentClientStyle(), clientStylePath()));
        });
    command.overload<StyleModeParams>()
        .text("dark_edge")
        .required("mode")
        .execute([](CommandOrigin const&, CommandOutput& output, StyleModeParams const& params) {
            const auto parsed = core::parseStyleOverride(params.mode);
            if (!parsed) {
                output.error("Glow dark_edge override accepts auto, on, or off.");
                return;
            }
            if (!setClientStyleDarkEdge(*parsed)) {
                output.error("Glow could not save client_style.json.");
                return;
            }
            output.success(formatStyleSummary(currentClientStyle(), clientStylePath()));
        });
    command.overload<StyleModeParams>()
        .text("halo")
        .required("mode")
        .execute([](CommandOrigin const&, CommandOutput& output, StyleModeParams const& params) {
            const auto parsed = core::parseStyleOverride(params.mode);
            if (!parsed) {
                output.error("Glow halo override accepts auto, on, or off.");
                return;
            }
            if (!setClientStyleHalo(*parsed)) {
                output.error("Glow could not save client_style.json.");
                return;
            }
            output.success(formatStyleSummary(currentClientStyle(), clientStylePath()));
        });
}

} // namespace

void initClientStyle() {
    {
        std::lock_guard lock(gStyleMutex);
        if (!gStyleInitialized) {
            const auto      path = resolveConfigPath();
            std::error_code ec;
            if (!path.empty() && std::filesystem::is_regular_file(path, ec)) {
                std::string             text;
                core::ClientStyleConfig parsed;
                if (readFileText(path, text) && core::parseClientStyleJson(text, parsed)) {
                    gStyle = parsed;
                } else {
                    Glow::getInstance().getSelf().getLogger().warn(
                        "Glow client_style.json is malformed; using default style"
                    );
                }
            } else if (!path.empty()) {
                writeConfigAtomic(path, gStyle);
            }
            gStyleInitialized = true;
        }
    }

#if GLOW_HAS_CLIENT_CMD_EVENT
    {
        std::lock_guard lock(gCommandMutex);
        if (!gClientCommandListener) {
            gClientCommandListener = ll::event::EventBus::getInstance()
                                         .emplaceListener<ll::event::command::ClientCommandRegisterEvent>(
                                             [](auto&) { ensureClientStyleCommandRegistered(); },
                                             ll::event::EventPriority::Low
                                         );
        }
    }
#endif
    ensureClientStyleCommandRegistered();
}

void shutdownClientStyle() {
#if GLOW_HAS_CLIENT_CMD_EVENT
    if (gClientCommandListener) {
        ll::event::EventBus::getInstance().removeListener(gClientCommandListener);
        gClientCommandListener.reset();
    }
#endif
}

void ensureClientStyleCommandRegistered() {
    auto registry = ll::service::getCommandRegistry(true);
    if (!registry) return;
    std::lock_guard lock(gCommandMutex);
    if (registry->findCommand("glowstyle")) return;
    registerGlowStyleCommand();
    Glow::getInstance().getSelf().getLogger().info("Glow registered client command /glowstyle");
}

core::ClientStyleConfig currentClientStyle() {
    std::lock_guard lock(gStyleMutex);
    return gStyle;
}

std::filesystem::path clientStylePath() {
    return resolveConfigPath();
}

bool reloadClientStyle() {
    std::lock_guard lock(gStyleMutex);
    const auto      path = resolveConfigPath();
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec)) return false;
    std::string             text;
    core::ClientStyleConfig parsed;
    if (!readFileText(path, text) || !core::parseClientStyleJson(text, parsed)) {
        Glow::getInstance().getSelf().getLogger().warn("Glow could not parse {}", path.string());
        return false;
    }
    gStyle = parsed;
    return true;
}

bool resetClientStyle() {
    return mutateAndPersist([](core::ClientStyleConfig& cfg) { cfg = {}; });
}

bool setClientStyleWidth(float widthScale) {
    return mutateAndPersist([widthScale](core::ClientStyleConfig& cfg) { cfg.widthScale = widthScale; });
}

bool setClientStyleHaloIntensity(float haloIntensity) {
    return mutateAndPersist([haloIntensity](core::ClientStyleConfig& cfg) { cfg.haloIntensity = haloIntensity; });
}

bool setClientStyleDarkEdge(core::StyleOverride mode) {
    return mutateAndPersist([mode](core::ClientStyleConfig& cfg) { cfg.darkEdge = mode; });
}

bool setClientStyleHalo(core::StyleOverride mode) {
    return mutateAndPersist([mode](core::ClientStyleConfig& cfg) { cfg.halo = mode; });
}

} // namespace glow::client

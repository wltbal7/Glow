#include "host/WorldMarks.h"

#include "core/ColorParser.h"
#include "host/MarkStorage.h"
#include "host/StyleUiForm.h"
#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/command/Optional.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/command/ExecuteCommandEvent.h"
#include "ll/api/event/command/ServerCommandRegisterEvent.h"
#include "ll/api/event/entity/MobDieEvent.h"
#include "ll/api/event/server/ServerStoppingEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "mc/common/Globals.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/platform/UUID.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandSelector.h"
#include "mc/server/commands/MinecraftCommands.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorType.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/ActorDimensionTransferManager.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/storage/LevelStorage.h"
#include "mod/Glow.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_set>

namespace glow::host {

enum class ObserverKeyword { players };
enum class DurationKeyword { duration };

struct ClearSelection {
    CommandSelector<Actor>                         targets;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct ConfigSetting {
    std::string setting;
    std::string value;
};

struct TargetLimit {
    std::string setting;
    int         count;
};

struct SetSelection {
    CommandSelector<Actor>                         targets;
    std::string                                    color;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
    ll::command::Optional<DurationKeyword>         duration;
    ll::command::Optional<float>                   seconds;
};

struct SetRuleSelection {
    std::string                                    tag;
    std::string                                    color;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct ClearRuleSelection {
    std::string                                    tag;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct TypeRuleSelection {
    std::string                                    entity_type;
    std::string                                    color;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct TypeRuleRangeSelection {
    std::string                                    entity_type;
    std::string                                    color;
    float                                          blocks{};
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct TypeRuleHpSelection {
    std::string                                    entity_type;
    std::string                                    color;
    int                                            max_hp{};
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct TypeRuleRangeHpSelection {
    std::string                                    entity_type;
    std::string                                    color;
    float                                          blocks{};
    int                                            max_hp{};
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct TagRuleRangeSelection {
    std::string                                    tag;
    std::string                                    color;
    float                                          blocks{};
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct TagRuleHpSelection {
    std::string                                    tag;
    std::string                                    color;
    int                                            max_hp{};
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct TagRuleRangeHpSelection {
    std::string                                    tag;
    std::string                                    color;
    float                                          blocks{};
    int                                            max_hp{};
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct ClearTypeRuleSelection {
    std::string                                    entity_type;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct ClearAllRulesSelection {
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct ListRuleSelection {};

namespace {

std::mutex            worldMutex;
MarkStorage           storage;
Level const*          worldLevel{};
std::thread::id       worldThread;
std::atomic<uint64_t> cachedRevision{0};

ll::event::ListenerPtr tickListener;
ll::event::ListenerPtr commandListener;
ll::event::ListenerPtr commandUsageListener;
ll::event::ListenerPtr stopListener;
ll::event::ListenerPtr deathListener;

void logStorage(bool isError, std::string_view message) {
    if (isError) Glow::getInstance().getSelf().getLogger().error("{}", message);
    else Glow::getInstance().getSelf().getLogger().warn("{}", message);
}

void syncRevisionLocked() { cachedRevision.store(storage.revision(), std::memory_order_release); }

bool openWorldLocked(Level& level) {
    auto const& raw = static_cast<std::string const&>(level.getLevelStorage().getFullPath());
    const std::filesystem::path folder(std::u8string_view(reinterpret_cast<char8_t const*>(raw.data()), raw.size()));
    if (worldLevel != &level || storage.folder() != folder) {
        if (worldLevel != nullptr) storage.close(logStorage);
        storage.reset(folder);
        worldLevel  = &level;
        worldThread = std::this_thread::get_id();
        syncRevisionLocked();
    }
    const bool ok = storage.ensureOpen(logStorage);
    syncRevisionLocked();
    return ok;
}

bool openWorld(Level& level) {
    std::lock_guard lock(worldMutex);
    return openWorldLocked(level);
}

void closeWorld() {
    clearStyleUiForms();
    std::lock_guard lock(worldMutex);
    storage.close(logStorage);
    worldLevel  = nullptr;
    worldThread = {};
    syncRevisionLocked();
}

uint32_t mutate(
    std::span<core::MarkKey const> rows,
    std::optional<GlowRgbV1>       color,
    size_t*                        changed     = nullptr,
    int64_t                        expiresAtMs = 0
) {
    if (expiresAtMs < 0 || !std::ranges::all_of(rows, core::isValidMarkKey)) return GLOW_INVALID_ARGUMENT;
    std::lock_guard lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto status = storage.mutateMarks(rows, color, changed, expiresAtMs);
    syncRevisionLocked();
    return status;
}

uint32_t mutateAutoRules(
    std::span<core::AutoRuleKey const> rows,
    std::optional<GlowRgbV1>           color,
    size_t*                            changed = nullptr
) {
    if (!std::ranges::all_of(rows, core::isValidAutoRuleKey)) return GLOW_INVALID_ARGUMENT;
    std::lock_guard lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto status = storage.mutateAutoRules(rows, color, changed);
    syncRevisionLocked();
    return status;
}

void forgetActorMarks(Actor const& actor) {
    if (actor.isPlayer() || actor.isClientSide()) return;
    std::lock_guard lock(worldMutex);
    if (storage.folder().empty() || worldLevel != &actor.getLevel() || worldThread != std::this_thread::get_id()) return;
    const auto key = targetKey(actor);
    if (!core::isValidTargetKey(key) || key.kind != GLOW_TARGET_ACTOR) return;
    const auto id = std::bit_cast<int64_t>(key.first);
    if (!storage.forgetActor(id)) {
        Glow::getInstance().getSelf().getLogger().warn("Glow could not persist a pending entity removal; will retry");
    }
    syncRevisionLocked();
}

struct ActorTransfer {
    static thread_local ActorTransfer const* active;
    ActorTransfer const*                     previous{active};
    Actor const&                             actor;

    explicit ActorTransfer(Actor const& target) : actor(target) { active = this; }
    ~ActorTransfer() { active = previous; }

    static bool contains(Actor const& target) {
        for (auto* transfer = active; transfer; transfer = transfer->previous) {
            if (&transfer->actor == &target) return true;
        }
        return false;
    }
};
thread_local ActorTransfer const* ActorTransfer::active{};

LL_TYPE_INSTANCE_HOOK(
    PreserveDimensionTransfer,
    ll::memory::HookPriority::Normal,
    ActorDimensionTransferManager,
    &ActorDimensionTransferManager::actorChangeDimension,
    void,
    Actor&                               actor,
    ActorDimensionTransferRequest const& request
) {
    const ActorTransfer transfer{actor};
    origin(actor, request);
}

LL_TYPE_INSTANCE_HOOK(
    RemovePermanentMarks,
    ll::memory::HookPriority::Normal,
    Actor,
    &Actor::$remove,
    void
) {
    origin();
    if (!mRemoved || mProcessedOnChunkDiscard || mMovedToUnloadedChunk || mMovedToLimbo
        || isClientSide() || isPlayer() || getLevel().mTearingDown || ActorTransfer::contains(*this)) {
        return;
    }
    forgetActorMarks(*this);
}

// Bind relative origin so command blocks resolve @p and r= from the execution position.
template <class Selector>
void bindRelativeOrigin(Selector& selector) {
    auto& native = reinterpret_cast<CommandSelectorBase&>(selector);
    if (native.mDistanceFiltered && !native.mPositionFiltered) {
        auto& position      = native.mPosition;
        position.mRelativeX = true;
        position.mRelativeY = true;
        position.mRelativeZ = true;
    }
}

template <class Params>
void applySelection(
    CommandOrigin const&     origin,
    CommandOutput&           output,
    Params const&            params,
    std::optional<GlowRgbV1> color,
    uint64_t                 durationMs = 0
) {
    auto targetSelector = params.targets;
    auto viewerSelector = *params.viewers;
    bindRelativeOrigin(targetSelector);
    bindRelativeOrigin(viewerSelector);

    auto targets = targetSelector.results(origin);
    auto viewers = viewerSelector.results(origin);
    if (targets.empty()) {
        output.error("No glow targets matched.");
        return;
    }
    if (viewers.empty()) {
        output.error("No glow observers matched.");
        return;
    }
    auto* level = origin.getLevel();
    if (!level || !openWorld(*level)) {
        output.error("Glow world storage is unavailable.");
        return;
    }

    std::vector<core::MarkKey> rows;
    rows.reserve(targets.size() * viewers.size());
    for (auto* viewer : viewers) {
        for (auto* target : targets) {
            if (viewer && target) rows.push_back({playerKey(*viewer), targetKey(*target)});
        }
    }

    const int64_t expiresAtMs = durationMs > 0 ? core::nowEpochMs() + static_cast<int64_t>(durationMs) : 0;
    size_t        changed{};
    const auto    status = mutate(rows, color, &changed, expiresAtMs);
    if (status != GLOW_OK) {
        output.error(fmt::format("Glow mark update failed ({}).", status));
        return;
    }

    auto message = durationMs > 0
                     ? fmt::format(
                           "Glow updated {} timed record(s) ({:.2f}s) for {} target(s) and {} observer(s).",
                           changed,
                           static_cast<double>(durationMs) / 1000.0,
                           targets.size(),
                           viewers.size()
                       )
                     : fmt::format(
                           "Glow updated {} records for {} target(s) and {} observer(s).",
                           changed,
                           targets.size(),
                           viewers.size()
                       );
    if (color) {
        bool ghost   = false;
        bool iceBall = false;
        for (auto const* actor : targets) {
            if (!actor) continue;
            const auto type = actor->getEntityTypeId();
            ghost |= type == ActorType::ElderGuardianGhost;
            iceBall |= type == ActorType::IceBall;
        }
        if (ghost) {
            message += "\nminecraft:elder_guardian_ghost has no persistent vanilla world mesh. "
                       "The guardian curse apparition is a camera effect.";
        }
        if (iceBall) {
            message += "\nThe vanilla minecraft:ice_ball sprite is supplied by the Drop 4 of 2026 experiment.";
        }
    }
    output.success(message);
}

template <class Value>
void updateSetting(
    CommandOrigin const&          origin,
    CommandOutput&                output,
    std::string_view              name,
    Value core::OutlineSettings::* field,
    Value                         value
) {
    auto* level = origin.getLevel();
    if (!level || !openWorld(*level)) {
        output.error("Glow world storage is unavailable.");
        return;
    }
    {
        std::lock_guard lock(worldMutex);
        if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
            output.error("Glow world storage is unavailable on this thread.");
            return;
        }
        auto updated   = storage.settings();
        updated.*field = value;
        if (!storage.updateSettings(updated)) {
            output.error("Glow could not save the setting.");
            return;
        }
        syncRevisionLocked();
    }
    if constexpr (std::is_same_v<Value, bool>) {
        output.success(fmt::format("Glow {}: {}.", name, value ? "on" : "off"));
    } else {
        output.success(fmt::format("Glow {}: {}.", name, value));
    }
}

constexpr std::string_view setUsage =
    "Usage: /glow set <targets> <color> players <observers> [duration <seconds>] "
    "(quote \"#RRGGBB\", or use 0xRRGGBB / RRGGBB)";
constexpr std::string_view clearUsage = "Usage: /glow clear <targets> players <observers>";
constexpr std::string_view ruleUsage =
    "Usage: /glow rule set <tag|expr> <color> [players <observers>], "
    "/glow rule type <entity_type> <color> [range <blocks>] [hp <max_pct>] [players <observers>], "
    "/glow rule tag <tag> <color> [range <blocks>] [hp <max_pct>] [players <observers>], "
    "/glow rule clear <tag|expr> [players <observers>], /glow rule clear_type <entity_type> [players <observers>], "
    "/glow rule clear_all [players <observers>], or /glow rule list";

std::optional<std::vector<GlowPlayerKeyV1>> resolveRuleViewers(
    CommandOrigin const&                           origin,
    CommandOutput&                                 output,
    ll::command::Optional<ObserverKeyword> const&  players,
    ll::command::Optional<CommandSelector<Player>> const& viewersOpt
) {
    if (players.has_value() != viewersOpt.has_value()) {
        output.error(std::string(ruleUsage));
        return std::nullopt;
    }
    std::vector<GlowPlayerKeyV1> result;
    if (viewersOpt.has_value()) {
        auto viewerSelector = *viewersOpt;
        bindRelativeOrigin(viewerSelector);
        auto viewers = viewerSelector.results(origin);
        if (viewers.empty()) {
            output.error("No glow observers matched.");
            return std::nullopt;
        }
        result.reserve(viewers.size());
        for (auto* viewer : viewers) {
            if (viewer) result.push_back(playerKey(*viewer));
        }
        if (result.empty()) {
            output.error("No glow observers matched.");
            return std::nullopt;
        }
    } else {
        result.push_back(GlowPlayerKeyV1{});
    }
    return result;
}

void applyAutoRuleSpec(
    CommandOrigin const&                                  origin,
    CommandOutput&                                        output,
    core::AutoRuleSpec const&                             spec,
    std::optional<GlowRgbV1>                              color,
    ll::command::Optional<ObserverKeyword> const&         players,
    ll::command::Optional<CommandSelector<Player>> const& viewersOpt
) {
    if (!core::isValidAutoRuleSpec(spec)) {
        output.error("Glow auto-rule parameters are out of range or invalid.");
        return;
    }
    const auto viewerKeys = resolveRuleViewers(origin, output, players, viewersOpt);
    if (!viewerKeys) return;

    auto* level = origin.getLevel();
    if (!level || !openWorld(*level)) {
        output.error("Glow world storage is unavailable.");
        return;
    }

    std::vector<core::AutoRuleKey> rows;
    rows.reserve(viewerKeys->size());
    for (auto const& vk : *viewerKeys) rows.push_back({vk, spec});

    size_t     changed{};
    const auto status = mutateAutoRules(rows, color, &changed);
    if (status != GLOW_OK) {
        output.error(fmt::format("Glow rule update failed ({}).", status));
        return;
    }
    output.success(fmt::format(
        "Glow updated {} auto-glow rule(s) for '{}' ({}).",
        changed,
        core::canonicalAutoRuleKey(spec),
        viewersOpt.has_value() ? fmt::format("{} observer(s)", viewerKeys->size()) : std::string("all observers")
    ));
}

std::optional<core::AutoRuleSpec> buildConditionRule(
    CommandOutput& output,
    std::string_view tag,
    std::string_view entityTypeRaw,
    float            rangeBlocks,
    int              maxHp
) {
    core::AutoRuleSpec spec;
    if (!tag.empty()) {
        if (!core::isValidTagName(tag)) {
            output.error("Glow tag name must be 1..128 non-control characters without leading or trailing spaces.");
            return std::nullopt;
        }
        spec.tag = std::string(tag);
    }
    if (!entityTypeRaw.empty()) {
        const auto norm = core::normalizeEntityType(entityTypeRaw);
        if (!norm) {
            output.error("Glow entity_type must be a valid Bedrock identifier (e.g. skeleton or minecraft:skeleton).");
            return std::nullopt;
        }
        spec.entityType = *norm;
    }
    if (rangeBlocks != 0.0f) {
        if (!std::isfinite(rangeBlocks) || rangeBlocks <= 0.0f || rangeBlocks > core::kMaxRuleDistance) {
            output.error(fmt::format("Glow rule range must be between 0.1 and {:.0f} blocks.", core::kMaxRuleDistance));
            return std::nullopt;
        }
        spec.maxDistance = core::roundDistanceValue(rangeBlocks);
        if (spec.maxDistance <= 0.0f) {
            output.error("Glow rule range is too small.");
            return std::nullopt;
        }
    }
    if (maxHp != 0) {
        if (maxHp < 1 || maxHp > 100) {
            output.error("Glow rule hp threshold percentage must be between 1 and 100.");
            return std::nullopt;
        }
        spec.maxHealthPct = static_cast<uint32_t>(maxHp);
    }
    if (!core::isValidAutoRuleSpec(spec)) {
        output.error("Glow auto-rule specification is invalid.");
        return std::nullopt;
    }
    return spec;
}

std::optional<GlowRgbV1> requireCommandColor(CommandOutput& output, std::string_view input) {
    const auto color = parseColor(input);
    if (!color) {
        output.error("Glow color must be a supported name, \"#RRGGBB\", 0xRRGGBB, or RRGGBB.");
        return std::nullopt;
    }
    return color;
}

void listAutoRules(CommandOrigin const& origin, CommandOutput& output) {
    auto* level = origin.getLevel();
    if (!level || !openWorld(*level)) {
        output.error("Glow world storage is unavailable.");
        return;
    }

    std::optional<std::vector<core::StoredAutoRule>> rules;
    {
        std::lock_guard lock(worldMutex);
        if (storage.isOpen() && worldLevel == level) {
            rules = storage.loadAllAutoRules();
        }
    }
    if (!rules) {
        output.error("Glow auto-glow rules are unavailable.");
        return;
    }
    if (rules->empty()) {
        output.success("Glow auto-glow rules: none.");
        return;
    }

    std::string message = fmt::format("Glow auto-glow rules ({}):", rules->size());
    for (auto const& rule : *rules) {
        std::string scope = "all";
        if (!core::isWildcardPlayerKey(rule.viewer)) {
            const mce::UUID uuid{rule.viewer.first, rule.viewer.second};
            if (auto const* player = level->getPlayer(uuid)) {
                scope = fmt::format("{} ({})", player->getRealName(), uuid.asString());
            } else {
                scope = uuid.asString();
            }
        }
        const bool pureTag = !rule.spec.tag.empty() && rule.spec.entityType.empty()
                          && rule.spec.maxDistance <= 0.0f && rule.spec.maxHealthPct == 0u;
        if (pureTag) {
            message += fmt::format(
                "\n- tag={} color=#{:02X}{:02X}{:02X} viewer={}",
                rule.spec.tag,
                rule.color.red,
                rule.color.green,
                rule.color.blue,
                scope
            );
        } else {
            message += fmt::format(
                "\n- rule={} color=#{:02X}{:02X}{:02X} viewer={}",
                rule.ruleKey,
                rule.color.red,
                rule.color.green,
                rule.color.blue,
                scope
            );
        }
    }
    output.success(message);
}

std::string_view nextCommandWord(std::string_view& text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) return {};
    text.remove_prefix(begin);
    const auto end  = text.find_first_of(" \t\r\n");
    const auto word = text.substr(0, end);
    text.remove_prefix(word.size());
    return word;
}

void showParserUsage(ll::event::ExecutedCommandEvent const& event) {
    const auto& failed = MCRESULT_FailedToParseCommand();
    const auto& result = event.result();
    if (event.suppressOutput() || result.mSuccess || result.mCategory != failed.mCategory
        || result.mCode != failed.mCode) {
        return;
    }

    auto const& context = event.commandContext();
    auto const* origin  = context.mOrigin.get();
    if (!origin || origin->getPermissionsLevel() < CommandPermissionLevel::GameDirectors) return;
    std::string_view text = context.mCommand;
    auto             name = nextCommandWord(text);
    if (name.starts_with('/')) name.remove_prefix(1);
    if (name != "glow") return;
    const auto operation = nextCommandWord(text);
    const auto usage     = operation == "set"   ? setUsage
                         : operation == "clear" ? clearUsage
                         : operation == "rule"  ? ruleUsage
                                                : std::string_view{};
    if (usage.empty()) return;
    CommandOutput output{CommandOutputType::AllOutput};
    output.error(usage);
    event.minecraftCommands().handleOutput(*origin, output);
}

std::optional<core::AutoRuleSpec> ruleSpecFromApi(GlowAutoRuleV1 const* rule) {
    if (!rule || rule->size < sizeof(GlowAutoRuleV1)) return std::nullopt;
    if (!core::isWildcardPlayerKey(rule->viewer) && !core::isValidPlayerKey(rule->viewer)) return std::nullopt;

    core::AutoRuleSpec spec;
    if (rule->tag && rule->tag[0] != '\0') spec.tag = rule->tag;
    if (rule->entity_type && rule->entity_type[0] != '\0') {
        const auto norm = core::normalizeEntityType(rule->entity_type);
        if (!norm) return std::nullopt;
        spec.entityType = *norm;
    }
    if (rule->max_distance != 0.0f) {
        if (!std::isfinite(rule->max_distance) || rule->max_distance <= 0.0f
            || rule->max_distance > core::kMaxRuleDistance) {
            return std::nullopt;
        }
        spec.maxDistance = core::roundDistanceValue(rule->max_distance);
        if (spec.maxDistance <= 0.0f) return std::nullopt;
    }
    if (rule->max_health_pct > 100u) return std::nullopt;
    spec.maxHealthPct = rule->max_health_pct;
    return core::isValidAutoRuleSpec(spec) ? std::optional{std::move(spec)} : std::nullopt;
}

void registerCommands() {
    auto& command = ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
        "glow",
        "Set entity outlines for specific observers",
        CommandPermissionLevel::GameDirectors
    );
    command.overload<SetSelection>()
        .text("set")
        .required("targets")
        .required("color")
        .optional("players")
        .optional("viewers")
        .optional("duration")
        .optional("seconds")
        .execute([](CommandOrigin const& origin, CommandOutput& output, SetSelection const& params) {
            if (!params.players.has_value() || !params.viewers.has_value()) {
                output.error(std::string(setUsage));
                return;
            }
            if (params.duration.has_value() != params.seconds.has_value()) {
                output.error(std::string(setUsage));
                return;
            }
            uint64_t durationMs = 0;
            if (params.seconds.has_value()) {
                const float sec = *params.seconds;
                if (!std::isfinite(sec) || sec <= 0.0f
                    || static_cast<double>(sec) * 1000.0 > static_cast<double>(core::kMaxMarkDurationMs)) {
                    output.error("Glow duration must be > 0 and at most 31536000 seconds.");
                    return;
                }
                durationMs = std::max<uint64_t>(1ull, static_cast<uint64_t>(std::llround(static_cast<double>(sec) * 1000.0)));
            }
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applySelection(origin, output, params, color, durationMs);
        });
    command.overload<ClearSelection>()
        .text("clear")
        .required("targets")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ClearSelection const& params) {
            if (!params.players.has_value() || !params.viewers.has_value()) {
                output.error(std::string(clearUsage));
                return;
            }
            applySelection(origin, output, params, std::nullopt);
        });
    command.overload<ConfigSetting>()
        .text("config")
        .required("setting")
        .required("value")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ConfigSetting const& params) {
            const auto& setting = params.setting;
            const auto& value   = params.value;
            if (setting != "darkEdge" && setting != "dark_edge" && setting != "halo") {
                output.error("Usage: /glow config darkEdge|halo on|off or /glow config maxTargets <count>.");
                return;
            }
            if (value != "on" && value != "off") {
                output.error("Glow darkEdge and halo accept on or off.");
                return;
            }
            if (setting == "halo") {
                updateSetting(origin, output, "halo", &core::OutlineSettings::halo, value == "on");
            } else {
                updateSetting(origin, output, "darkEdge", &core::OutlineSettings::darkEdge, value == "on");
            }
        });
    command.overload<TargetLimit>()
        .text("config")
        .required("setting")
        .required("count")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TargetLimit const& params) {
            if (params.setting != "maxTargets" && params.setting != "max_targets") {
                output.error("Numeric values can only set Glow maxTargets.");
                return;
            }
            if (params.count < static_cast<int>(core::kMinMaxTargets)
                || params.count > static_cast<int>(core::kMaxMaxTargets)) {
                output.error(
                    fmt::format("Glow maxTargets must be between {} and {}.", core::kMinMaxTargets, core::kMaxMaxTargets)
                );
                return;
            }
            updateSetting(
                origin,
                output,
                "maxTargets",
                &core::OutlineSettings::maxTargets,
                static_cast<uint32_t>(params.count)
            );
        });

    // /glow rule set <tag|expr> <color> [players <viewers>]
    command.overload<SetRuleSelection>()
        .text("rule")
        .text("set")
        .required("tag")
        .required("color")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, SetRuleSelection const& params) {
            const auto spec = core::parseAutoRuleExpression(params.tag);
            if (!spec) {
                output.error(
                    "Glow rule must be a tag (1..128 chars) or expression like "
                    "\"type=skeleton,range=12,hp<=50\"."
                );
                return;
            }
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });

    // /glow rule type <entity_type> <color> [range <blocks>] [hp <max_hp>] [players <viewers>]
    command.overload<TypeRuleSelection>()
        .text("rule")
        .text("type")
        .required("entity_type")
        .required("color")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TypeRuleSelection const& params) {
            const auto spec = buildConditionRule(output, {}, params.entity_type, 0.0f, 0);
            if (!spec) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });
    command.overload<TypeRuleRangeSelection>()
        .text("rule")
        .text("type")
        .required("entity_type")
        .required("color")
        .text("range")
        .required("blocks")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TypeRuleRangeSelection const& params) {
            const auto spec = buildConditionRule(output, {}, params.entity_type, params.blocks, 0);
            if (!spec) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });
    command.overload<TypeRuleHpSelection>()
        .text("rule")
        .text("type")
        .required("entity_type")
        .required("color")
        .text("hp")
        .required("max_hp")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TypeRuleHpSelection const& params) {
            const auto spec = buildConditionRule(output, {}, params.entity_type, 0.0f, params.max_hp);
            if (!spec) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });
    command.overload<TypeRuleRangeHpSelection>()
        .text("rule")
        .text("type")
        .required("entity_type")
        .required("color")
        .text("range")
        .required("blocks")
        .text("hp")
        .required("max_hp")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TypeRuleRangeHpSelection const& params) {
            const auto spec = buildConditionRule(output, {}, params.entity_type, params.blocks, params.max_hp);
            if (!spec) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });

    // /glow rule tag <tag> <color> range <blocks> [hp <max_hp>] [players <viewers>]
    command.overload<TagRuleRangeSelection>()
        .text("rule")
        .text("tag")
        .required("tag")
        .required("color")
        .text("range")
        .required("blocks")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TagRuleRangeSelection const& params) {
            const auto spec = buildConditionRule(output, params.tag, {}, params.blocks, 0);
            if (!spec) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });
    command.overload<TagRuleHpSelection>()
        .text("rule")
        .text("tag")
        .required("tag")
        .required("color")
        .text("hp")
        .required("max_hp")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TagRuleHpSelection const& params) {
            const auto spec = buildConditionRule(output, params.tag, {}, 0.0f, params.max_hp);
            if (!spec) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });
    command.overload<TagRuleRangeHpSelection>()
        .text("rule")
        .text("tag")
        .required("tag")
        .required("color")
        .text("range")
        .required("blocks")
        .text("hp")
        .required("max_hp")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, TagRuleRangeHpSelection const& params) {
            const auto spec = buildConditionRule(output, params.tag, {}, params.blocks, params.max_hp);
            if (!spec) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            applyAutoRuleSpec(origin, output, *spec, color, params.players, params.viewers);
        });

    command.overload<ClearRuleSelection>()
        .text("rule")
        .text("clear")
        .required("tag")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ClearRuleSelection const& params) {
            const auto spec = core::parseAutoRuleExpression(params.tag);
            if (!spec) {
                output.error("Glow rule must be a valid tag or rule expression.");
                return;
            }
            applyAutoRuleSpec(origin, output, *spec, std::nullopt, params.players, params.viewers);
        });

    command.overload<ClearTypeRuleSelection>()
        .text("rule")
        .text("clear_type")
        .required("entity_type")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ClearTypeRuleSelection const& params) {
            const auto normType = core::normalizeEntityType(params.entity_type);
            if (!normType) {
                output.error("Glow entity_type must be a valid Bedrock identifier.");
                return;
            }
            if (params.players.has_value() != params.viewers.has_value()) {
                output.error(std::string(ruleUsage));
                return;
            }
            auto* level = origin.getLevel();
            if (!level || !openWorld(*level)) {
                output.error("Glow world storage is unavailable.");
                return;
            }
            size_t totalChanged = 0;
            if (params.viewers.has_value()) {
                auto viewerSelector = *params.viewers;
                bindRelativeOrigin(viewerSelector);
                auto viewers = viewerSelector.results(origin);
                if (viewers.empty()) {
                    output.error("No glow observers matched.");
                    return;
                }
                std::lock_guard lock(worldMutex);
                if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                    output.error("Glow world storage is unavailable on this thread.");
                    return;
                }
                for (auto* viewer : viewers) {
                    if (!viewer) continue;
                    size_t c{};
                    if (storage.clearAutoRulesByType(playerKey(*viewer), *normType, &c) == GLOW_OK) totalChanged += c;
                }
                syncRevisionLocked();
            } else {
                std::lock_guard lock(worldMutex);
                if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                    output.error("Glow world storage is unavailable on this thread.");
                    return;
                }
                storage.clearAutoRulesByType(std::nullopt, *normType, &totalChanged);
                syncRevisionLocked();
            }
            output.success(fmt::format("Glow cleared {} auto-glow rule(s) matching type '{}'.", totalChanged, *normType));
        });

    command.overload<ClearAllRulesSelection>()
        .text("rule")
        .text("clear_all")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ClearAllRulesSelection const& params) {
            if (params.players.has_value() != params.viewers.has_value()) {
                output.error(std::string(ruleUsage));
                return;
            }
            auto* level = origin.getLevel();
            if (!level || !openWorld(*level)) {
                output.error("Glow world storage is unavailable.");
                return;
            }
            std::vector<GlowPlayerKeyV1> viewerKeys;
            if (params.viewers.has_value()) {
                auto viewerSelector = *params.viewers;
                bindRelativeOrigin(viewerSelector);
                auto viewers = viewerSelector.results(origin);
                if (viewers.empty()) {
                    output.error("No glow observers matched.");
                    return;
                }
                for (auto* viewer : viewers) {
                    if (viewer) viewerKeys.push_back(playerKey(*viewer));
                }
            }
            size_t   changed{};
            uint32_t status{};
            {
                std::lock_guard lock(worldMutex);
                if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                    output.error("Glow world storage is unavailable on this thread.");
                    return;
                }
                status = storage.clearAllAutoRules(viewerKeys, &changed);
                syncRevisionLocked();
            }
            if (status != GLOW_OK) {
                output.error(fmt::format("Glow rule clear failed ({}).", status));
                return;
            }
            output.success(fmt::format("Glow cleared {} auto-glow rule(s).", changed));
        });

    command.overload<ListRuleSelection>()
        .text("rule")
        .text("list")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ListRuleSelection const&) {
            listAutoRules(origin, output);
        });
}

} // namespace

std::optional<GlowRgbV1> parseColor(std::string_view input) { return core::parseColor(input); }

GlowPlayerKeyV1 playerKey(Player const& player) {
    auto const& uuid = player.getUuid();
    return {uuid.a, uuid.b};
}

GlowTargetKeyV1 targetKey(Actor const& actor) {
    if (actor.isPlayer()) {
        const auto key = playerKey(static_cast<Player const&>(actor));
        return {GLOW_TARGET_PLAYER, 0, key.first, key.second};
    }
    return {GLOW_TARGET_ACTOR, 0, static_cast<uint64_t>(actor.getOrCreateUniqueID().rawID), 0};
}

std::optional<std::vector<core::StoredMark>> loadMarks(Level& level, GlowPlayerKeyV1 viewer) {
    std::lock_guard lock(worldMutex);
    if (!openWorldLocked(level) || worldLevel != &level) return std::nullopt;
    const auto nowEpoch = core::nowEpochMs();
    storage.purgeExpiredMarks(nowEpoch);
    syncRevisionLocked();
    return storage.loadViewerMarks(viewer, nowEpoch);
}

std::vector<core::ResolvedMark> resolveMarks(
    Level&                            level,
    std::span<core::StoredMark const> rows,
    Player const*                     dimensionObserver
) {
    std::vector<core::ResolvedMark> results;
    results.reserve(rows.size());
    for (auto const& row : rows) {
        auto* actor = row.target.kind == GLOW_TARGET_ACTOR
                        ? level.fetchEntity(ActorUniqueID{std::bit_cast<int64_t>(row.target.first)}, false)
                        : level.getPlayer(mce::UUID{row.target.first, row.target.second});
        if (actor && (!dimensionObserver || actor->getDimensionId() == dimensionObserver->getDimensionId())) {
            const auto runtimeId = actor->getRuntimeID().rawID;
            if (runtimeId != 0) {
                results.push_back({actor->getOrCreateUniqueID().rawID, runtimeId, row.color, row.expiresAtMs});
            }
        }
    }
    return results;
}

std::vector<core::ResolvedMark> resolveEffectiveMarks(
    Level&                            level,
    GlowPlayerKeyV1                   viewer,
    std::span<core::StoredMark const> explicitRows,
    Player const*                     dimensionObserver
) {
    auto results = resolveMarks(level, explicitRows, dimensionObserver);

    MarkStorage::AutoRuleSnapshot ruleSnapshot;
    {
        std::lock_guard lock(worldMutex);
        if (openWorldLocked(level) && worldLevel == &level && storage.hasAutoRules()) {
            ruleSnapshot = storage.snapshotAutoRules(viewer);
        }
    }
    if (ruleSnapshot.empty()) return results;

    std::unordered_set<int64_t> explicitIds;
    explicitIds.reserve(results.size());
    for (auto const& mark : results) explicitIds.insert(mark.actor);

    std::optional<Vec3> observerPos;
    if (dimensionObserver) observerPos = dimensionObserver->getPosition();

    const std::vector<std::string> emptyTags;
    for (auto const* actor : level.getRuntimeActorList()) {
        if (!actor || (dimensionObserver && actor->getDimensionId() != dimensionObserver->getDimensionId())) continue;
        const auto runtimeId = actor->getRuntimeID().rawID;
        if (runtimeId == 0) continue;
        if (ruleSnapshot.onlyTagRules && !actor->hasTags()) continue;
        const auto uniqueId = actor->getOrCreateUniqueID().rawID;
        if (explicitIds.contains(uniqueId)) continue;

        const std::vector<std::string> actorTags = actor->hasTags() ? actor->getTags() : emptyTags;
        std::optional<double>          distSq;
        if (observerPos) {
            auto const& actorPos = actor->getPosition();
            const double dx      = static_cast<double>(actorPos.x) - static_cast<double>(observerPos->x);
            const double dy      = static_cast<double>(actorPos.y) - static_cast<double>(observerPos->y);
            const double dz      = static_cast<double>(actorPos.z) - static_cast<double>(observerPos->z);
            distSq               = dx * dx + dy * dy + dz * dz;
        }
        std::optional<int> hp;
        std::optional<int> maxHp;
        if (ruleSnapshot.needsHealth) {
            hp    = actor->getHealth();
            maxHp = actor->getMaxHealth();
        }
        if (const auto color = MarkStorage::matchAutoRuleSnapshot(
                ruleSnapshot,
                actorTags,
                actor->getTypeName(),
                distSq,
                hp,
                maxHp
            )) {
            results.push_back({uniqueId, runtimeId, *color, 0});
        }
    }
    return results;
}

std::vector<core::ResolvedMark> resolveMarks(
    Level&          level,
    GlowPlayerKeyV1 viewer,
    Player const*   dimensionObserver
) {
    const auto rows = loadMarks(level, viewer);
    return rows ? resolveEffectiveMarks(level, viewer, *rows, dimensionObserver) : std::vector<core::ResolvedMark>{};
}

core::OutlineSettings outlineSettings() {
    std::lock_guard lock(worldMutex);
    return storage.settings();
}

uint64_t worldRevision() { return cachedRevision.load(std::memory_order_acquire); }

void enable() {
    auto& events = ll::event::EventBus::getInstance();
    stopListener = events.emplaceListener<ll::event::ServerStoppingEvent>([](auto&) { closeWorld(); });
    deathListener = events.emplaceListener<ll::event::MobDieEvent>([](auto& event) { forgetActorMarks(event.self()); });
    if (PreserveDimensionTransfer::hook() != 0 || RemovePermanentMarks::hook() != 0) {
        Glow::getInstance().getSelf().getLogger().warn("Glow could not monitor permanent entity removal");
    }
    commandUsageListener = events.emplaceListener<ll::event::ExecutedCommandEvent>(showParserUsage);
    commandListener      = events.emplaceListener<ll::event::ServerCommandRegisterEvent>([](auto&) { registerCommands(); });
    tickListener         = events.emplaceListener<ll::event::ServerLevelTickEvent>([](auto& event) {
        {
            std::lock_guard lock(worldMutex);
            if (openWorldLocked(event.level())) {
                storage.purgeExpiredMarks(core::nowEpochMs());
                syncRevisionLocked();
            }
        }
        tickStyleUiForms(event.level());
    });
}

void disable() {
    auto& events = ll::event::EventBus::getInstance();
    events.removeListener<ll::event::ServerLevelTickEvent>(tickListener);
    events.removeListener<ll::event::ServerCommandRegisterEvent>(commandListener);
    events.removeListener<ll::event::ServerStoppingEvent>(stopListener);
    events.removeListener<ll::event::MobDieEvent>(deathListener);
    events.removeListener<ll::event::ExecutedCommandEvent>(commandUsageListener);
    RemovePermanentMarks::unhook();
    PreserveDimensionTransfer::unhook();
    closeWorld();
}

GlowContextV1 localContext() {
    std::lock_guard lock(worldMutex);
    if (!worldLevel) return {};
    if (!storage.isOpen()) return {GLOW_ROLE_AUTHORITY, 0, GLOW_SYNC_UNAVAILABLE, 0, {}};
    return {GLOW_ROLE_AUTHORITY, GLOW_CAP_READ | GLOW_CAP_LOCAL_WRITE, GLOW_SYNC_READY, 0, {}};
}

bool hasWorld() {
    std::lock_guard lock(worldMutex);
    return worldLevel != nullptr;
}

uint32_t setMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1 color) {
    const core::MarkKey mark{viewer, target};
    return mutate({&mark, 1}, color, nullptr, 0);
}

uint32_t setMarkWithTtl(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1 color, uint64_t durationMs) {
    if (durationMs > core::kMaxMarkDurationMs) return GLOW_INVALID_ARGUMENT;
    const core::MarkKey mark{viewer, target};
    const int64_t       expiresAtMs = durationMs == 0 ? 0 : core::nowEpochMs() + static_cast<int64_t>(durationMs);
    return mutate({&mark, 1}, color, nullptr, expiresAtMs);
}

uint32_t clearMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target) {
    const core::MarkKey mark{viewer, target};
    return mutate({&mark, 1}, std::nullopt);
}

uint32_t readMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1* output) {
    std::lock_guard lock(worldMutex);
    if (!output || !core::isValidMarkKey({viewer, target})) return GLOW_INVALID_ARGUMENT;
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    return storage.readMark(viewer, target, output, core::nowEpochMs());
}

uint32_t readMarkInfo(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowMarkInfoV1* output) {
    std::lock_guard lock(worldMutex);
    if (!output || !core::isValidMarkKey({viewer, target})) return GLOW_INVALID_ARGUMENT;
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    return storage.readMarkInfo(viewer, target, output, core::nowEpochMs());
}

uint32_t setAutoRule(GlowAutoRuleV1 const* rule) {
    const auto spec = ruleSpecFromApi(rule);
    if (!spec) return GLOW_INVALID_ARGUMENT;
    const core::AutoRuleKey key{rule->viewer, *spec};
    return mutateAutoRules({&key, 1}, rule->color);
}

uint32_t clearAutoRule(GlowAutoRuleV1 const* rule) {
    const auto spec = ruleSpecFromApi(rule);
    if (!spec) return GLOW_INVALID_ARGUMENT;
    const core::AutoRuleKey key{rule->viewer, *spec};
    return mutateAutoRules({&key, 1}, std::nullopt);
}

} // namespace glow::host

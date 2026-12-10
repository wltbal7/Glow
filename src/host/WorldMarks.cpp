#include "host/WorldMarks.h"

#include "core/ColorParser.h"
#include "host/MarkStorage.h"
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
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_set>

namespace glow::host {

enum class ObserverKeyword { players };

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

struct ListRuleSelection {};

namespace {

std::mutex               worldMutex;
MarkStorage              storage;
Level const*             worldLevel{};
std::thread::id          worldThread;
std::atomic<uint64_t>    cachedRevision{0};

ll::event::ListenerPtr tickListener;
ll::event::ListenerPtr commandListener;
ll::event::ListenerPtr commandUsageListener;
ll::event::ListenerPtr stopListener;
ll::event::ListenerPtr deathListener;

void logStorage(bool isError, std::string_view message) {
    if (isError) Glow::getInstance().getSelf().getLogger().error("{}", message);
    else Glow::getInstance().getSelf().getLogger().warn("{}", message);
}

void syncRevisionLocked() {
    cachedRevision.store(storage.revision(), std::memory_order_release);
}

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
    std::lock_guard lock(worldMutex);
    storage.close(logStorage);
    worldLevel  = nullptr;
    worldThread = {};
    syncRevisionLocked();
}

uint32_t mutate(std::span<core::MarkKey const> rows, std::optional<GlowRgbV1> color, size_t* changed = nullptr) {
    if (!std::ranges::all_of(rows, core::isValidMarkKey)) return GLOW_INVALID_ARGUMENT;
    std::lock_guard lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto status = storage.mutateMarks(rows, color, changed);
    syncRevisionLocked();
    return status;
}

uint32_t mutateTagRules(
    std::span<core::TagRuleKey const> rows,
    std::optional<GlowRgbV1>          color,
    size_t*                           changed = nullptr
) {
    if (!std::ranges::all_of(rows, core::isValidTagRuleKey)) return GLOW_INVALID_ARGUMENT;
    std::lock_guard lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto status = storage.mutateTagRules(rows, color, changed);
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
    std::optional<GlowRgbV1> color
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

    size_t     changed{};
    const auto status = mutate(rows, color, &changed);
    if (status != GLOW_OK) {
        output.error(fmt::format("Glow mark update failed ({}).", status));
        return;
    }

    auto message = fmt::format(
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
    CommandOrigin const&         origin,
    CommandOutput&               output,
    std::string_view             name,
    Value core::OutlineSettings::* field,
    Value                        value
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
    "Usage: /glow set <targets> <color> players <observers> (quote \"#RRGGBB\", or use 0xRRGGBB / RRGGBB)";
constexpr std::string_view clearUsage = "Usage: /glow clear <targets> players <observers>";
constexpr std::string_view ruleUsage =
    "Usage: /glow rule set <tag> <color> [players <observers>], "
    "/glow rule clear <tag> [players <observers>], or /glow rule list";

template <class Params>
void applyRuleSelection(
    CommandOrigin const&     origin,
    CommandOutput&           output,
    Params const&            params,
    std::optional<GlowRgbV1> color
) {
    if (!core::isValidTagName(params.tag)) {
        output.error("Glow tag name must be 1..128 non-control characters without leading or trailing spaces.");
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

    std::vector<core::TagRuleKey> rows;
    size_t                        observerCount = 1;
    if (params.viewers.has_value()) {
        auto viewerSelector = *params.viewers;
        bindRelativeOrigin(viewerSelector);
        auto viewers = viewerSelector.results(origin);
        if (viewers.empty()) {
            output.error("No glow observers matched.");
            return;
        }
        observerCount = viewers.size();
        rows.reserve(observerCount);
        for (auto* viewer : viewers) {
            if (viewer) rows.push_back({playerKey(*viewer), params.tag});
        }
    } else {
        rows.push_back({GlowPlayerKeyV1{}, params.tag});
    }

    size_t     changed{};
    const auto status = mutateTagRules(rows, color, &changed);
    if (status != GLOW_OK) {
        output.error(fmt::format("Glow tag rule update failed ({}).", status));
        return;
    }
    output.success(fmt::format(
        "Glow updated {} tag rule(s) for tag '{}' ({}).",
        changed,
        params.tag,
        params.viewers.has_value() ? fmt::format("{} observer(s)", observerCount) : std::string("all observers")
    ));
}

void listTagRules(CommandOrigin const& origin, CommandOutput& output) {
    auto* level = origin.getLevel();
    if (!level || !openWorld(*level)) {
        output.error("Glow world storage is unavailable.");
        return;
    }

    std::optional<std::vector<core::StoredTagRule>> rules;
    {
        std::lock_guard lock(worldMutex);
        if (storage.isOpen() && worldLevel == level) {
            rules = storage.loadAllTagRules();
        }
    }
    if (!rules) {
        output.error("Glow tag rules are unavailable.");
        return;
    }
    if (rules->empty()) {
        output.success("Glow tag rules: none.");
        return;
    }

    std::string message = fmt::format("Glow tag rules ({}):", rules->size());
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
        message += fmt::format(
            "\n- tag={} color=#{:02X}{:02X}{:02X} viewer={}",
            rule.tag,
            rule.color.red,
            rule.color.green,
            rule.color.blue,
            scope
        );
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
        .execute([](CommandOrigin const& origin, CommandOutput& output, SetSelection const& params) {
            if (!params.players.has_value() || !params.viewers.has_value()) {
                output.error(std::string(setUsage));
                return;
            }
            const auto color = parseColor(params.color);
            if (!color) {
                output.error("Glow color must be a supported name, \"#RRGGBB\", 0xRRGGBB, or RRGGBB.");
                return;
            }
            applySelection(origin, output, params, color);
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
    command.overload<SetRuleSelection>()
        .text("rule")
        .text("set")
        .required("tag")
        .required("color")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, SetRuleSelection const& params) {
            const auto color = parseColor(params.color);
            if (!color) {
                output.error("Glow color must be a supported name, \"#RRGGBB\", 0xRRGGBB, or RRGGBB.");
                return;
            }
            applyRuleSelection(origin, output, params, color);
        });
    command.overload<ClearRuleSelection>()
        .text("rule")
        .text("clear")
        .required("tag")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ClearRuleSelection const& params) {
            applyRuleSelection(origin, output, params, std::nullopt);
        });
    command.overload<ListRuleSelection>()
        .text("rule")
        .text("list")
        .execute([](CommandOrigin const& origin, CommandOutput& output, ListRuleSelection const&) {
            listTagRules(origin, output);
        });
}

} // namespace

std::optional<GlowRgbV1> parseColor(std::string_view input) {
    return core::parseColor(input);
}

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
    return storage.loadViewerMarks(viewer);
}

std::vector<core::ResolvedMark> resolveMarks(
    Level&                             level,
    std::span<core::StoredMark const>  rows,
    Player const*                      dimensionObserver
) {
    std::vector<core::ResolvedMark> results;
    results.reserve(rows.size());
    for (auto const& row : rows) {
        auto* actor = row.target.kind == GLOW_TARGET_ACTOR
                        ? level.fetchEntity(ActorUniqueID{std::bit_cast<int64_t>(row.target.first)}, false)
                        : level.getPlayer(mce::UUID{row.target.first, row.target.second});
        if (actor && (!dimensionObserver || actor->getDimensionId() == dimensionObserver->getDimensionId())) {
            const auto runtimeId = actor->getRuntimeID().rawID;
            if (runtimeId != 0) results.push_back({actor->getOrCreateUniqueID().rawID, runtimeId, row.color});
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

    MarkStorage::TagRuleSnapshot ruleSnapshot;
    {
        std::lock_guard lock(worldMutex);
        if (openWorldLocked(level) && worldLevel == &level && storage.hasTagRules()) {
            ruleSnapshot = storage.snapshotTagRules(viewer);
        }
    }
    if (ruleSnapshot.empty()) return results;

    std::unordered_set<int64_t> explicitIds;
    explicitIds.reserve(results.size());
    for (auto const& mark : results) explicitIds.insert(mark.actor);

    for (auto const* actor : level.getRuntimeActorList()) {
        if (!actor || (dimensionObserver && actor->getDimensionId() != dimensionObserver->getDimensionId())) continue;
        const auto runtimeId = actor->getRuntimeID().rawID;
        if (runtimeId == 0 || !actor->hasTags()) continue;
        const auto uniqueId = actor->getOrCreateUniqueID().rawID;
        if (explicitIds.contains(uniqueId)) continue;
        const auto tags = actor->getTags();
        if (const auto color = MarkStorage::matchTagRuleSnapshot(ruleSnapshot, tags)) {
            results.push_back({uniqueId, runtimeId, *color});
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

uint64_t worldRevision() {
    return cachedRevision.load(std::memory_order_acquire);
}

void enable() {
    auto& events = ll::event::EventBus::getInstance();
    stopListener = events.emplaceListener<ll::event::ServerStoppingEvent>([](auto&) { closeWorld(); });
    deathListener = events.emplaceListener<ll::event::MobDieEvent>([](auto& event) { forgetActorMarks(event.self()); });
    if (PreserveDimensionTransfer::hook() != 0 || RemovePermanentMarks::hook() != 0) {
        Glow::getInstance().getSelf().getLogger().warn("Glow could not monitor permanent entity removal");
    }
    commandUsageListener = events.emplaceListener<ll::event::ExecutedCommandEvent>(showParserUsage);
    commandListener      = events.emplaceListener<ll::event::ServerCommandRegisterEvent>([](auto&) { registerCommands(); });
    tickListener         = events.emplaceListener<ll::event::ServerLevelTickEvent>([](auto& event) { openWorld(event.level()); });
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
    return mutate({&mark, 1}, color);
}

uint32_t clearMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target) {
    const core::MarkKey mark{viewer, target};
    return mutate({&mark, 1}, std::nullopt);
}

uint32_t readMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1* output) {
    std::lock_guard lock(worldMutex);
    if (!output || !core::isValidMarkKey({viewer, target})) return GLOW_INVALID_ARGUMENT;
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    return storage.readMark(viewer, target, output);
}

} // namespace glow::host

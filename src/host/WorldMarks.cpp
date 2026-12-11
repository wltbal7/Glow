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
#include "ll/api/event/world/BlockChangedEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "mc/common/Globals.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/platform/UUID.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandPosition.h"
#include "mc/server/commands/CommandSelector.h"
#include "mc/server/commands/CurrentCmdVersion.h"
#include "mc/server/commands/MinecraftCommands.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorType.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/ActorDimensionTransferManager.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/storage/LevelStorage.h"
#include "mod/Glow.h"

#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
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

struct BlockSetParams {
    CommandPosition                                pos;
    std::string                                    color;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
    ll::command::Optional<DurationKeyword>         duration;
    ll::command::Optional<float>                   seconds;
};

struct BlockClearParams {
    CommandPosition                                pos;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct BlockFillParams {
    CommandPosition                                from;
    CommandPosition                                to;
    std::string                                    color;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
    ll::command::Optional<DurationKeyword>         duration;
    ll::command::Optional<float>                   seconds;
};

struct BlockClearAreaParams {
    CommandPosition                                from;
    CommandPosition                                to;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct BlockClearAllParams {
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct BlockRuleSetParams {
    std::string                                    block_type;
    std::string                                    color;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct BlockRuleSetRangeParams {
    std::string                                    block_type;
    std::string                                    color;
    float                                          blocks{};
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct BlockRuleClearParams {
    std::string                                    block_type;
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct BlockRuleClearAllParams {
    ll::command::Optional<ObserverKeyword>         players;
    ll::command::Optional<CommandSelector<Player>> viewers;
};

struct BlockRuleListParams {};

namespace {

std::mutex            worldMutex;
MarkStorage           storage;
Level const*          worldLevel{};
std::thread::id       worldThread;
std::atomic<uint64_t> cachedRevision{0};
std::atomic<uint64_t> cachedBlockRevision{0};

constexpr size_t                            kRecentBlockChangesCap = 256;
uint64_t                                    blockChangeSeq{0};
std::array<core::BlockCoordKey, kRecentBlockChangesCap> recentBlockChanges{};

struct CachedRuleBlockHit {
    core::BlockCoordKey pos{};
    std::string         normalizedType;
};

struct BlockRuleScanCache {
    uint64_t                                blockRevision{0};
    uint64_t                                blockChangeSeq{0};
    int32_t                                 dimension{0};
    Vec3                                    scanCenter{};
    std::chrono::steady_clock::time_point   builtAt{};
    float                                   maxRadius{0.0f};
    std::vector<CachedRuleBlockHit>         hits;
};

std::map<core::ViewerIdentity, BlockRuleScanCache> blockRuleScanCaches;

ll::event::ListenerPtr tickListener;
ll::event::ListenerPtr commandListener;
ll::event::ListenerPtr commandUsageListener;
ll::event::ListenerPtr stopListener;
ll::event::ListenerPtr deathListener;
ll::event::ListenerPtr blockChangedListener;

void logStorage(bool isError, std::string_view message) {
    if (isError) Glow::getInstance().getSelf().getLogger().error("{}", message);
    else Glow::getInstance().getSelf().getLogger().warn("{}", message);
}

void syncRevisionLocked() {
    cachedRevision.store(storage.revision(), std::memory_order_release);
    cachedBlockRevision.store(storage.blockRevision(), std::memory_order_release);
}

bool openWorldLocked(Level& level) {
    auto const& raw = static_cast<std::string const&>(level.getLevelStorage().getFullPath());
    const std::filesystem::path folder(std::u8string_view(reinterpret_cast<char8_t const*>(raw.data()), raw.size()));
    if (worldLevel != &level || storage.folder() != folder) {
        if (worldLevel != nullptr) storage.close(logStorage);
        storage.reset(folder);
        worldLevel     = &level;
        worldThread    = std::this_thread::get_id();
        blockChangeSeq = 0;
        blockRuleScanCaches.clear();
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
    worldLevel     = nullptr;
    worldThread    = {};
    blockChangeSeq = 0;
    blockRuleScanCaches.clear();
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
constexpr std::string_view blockUsage =
    "Usage: /glow block set <pos> <color> [players <observers>] [duration <seconds>], "
    "/glow block clear <pos> [players <observers>], "
    "/glow block fill <from> <to> <color> [players <observers>] [duration <seconds>], "
    "/glow block clear_area <from> <to> [players <observers>], "
    "/glow block clear_all [players <observers>], or "
    "/glow block rule set|clear|clear_all|list";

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
                         : operation == "block" ? blockUsage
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
            const bool isDarkEdge = (setting == "darkEdge" || setting == "dark_edge");
            const bool isHalo     = (setting == "halo");
            const bool isMerge    = (setting == "blockMerge" || setting == "block_merge");
            const bool isClearBrk = (setting == "blockClearOnBreak" || setting == "block_clear_on_break");
            if (!isDarkEdge && !isHalo && !isMerge && !isClearBrk) {
                output.error(
                    "Usage: /glow config darkEdge|halo|blockMerge|blockClearOnBreak on|off "
                    "or /glow config maxTargets <count>."
                );
                return;
            }
            if (value != "on" && value != "off") {
                output.error("Glow boolean settings accept on or off.");
                return;
            }
            const bool enabled = (value == "on");
            if (isHalo) {
                updateSetting(origin, output, "halo", &core::OutlineSettings::halo, enabled);
            } else if (isDarkEdge) {
                updateSetting(origin, output, "darkEdge", &core::OutlineSettings::darkEdge, enabled);
            } else if (isMerge) {
                updateSetting(origin, output, "blockMerge", &core::OutlineSettings::blockMerge, enabled);
            } else {
                updateSetting(origin, output, "blockClearOnBreak", &core::OutlineSettings::blockClearOnBreak, enabled);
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

    auto resolveOriginDim = [](CommandOrigin const& origin, CommandOutput& output) -> std::optional<int32_t> {
        auto const* dim = origin.getDimension();
        if (!dim) {
            output.error("Glow cannot determine the execution dimension.");
            return std::nullopt;
        }
        return static_cast<int32_t>(dim->getDimensionId().mValue);
    };

    auto resolveCmdBlockPos = [](CommandOrigin const& origin, CommandPosition const& pos, int32_t dim) {
        const auto bp = pos.getBlockPos(static_cast<int>(CurrentCmdVersion::Latest), origin, Vec3{0.0f, 0.0f, 0.0f});
        return core::BlockCoordKey{dim, bp.x, bp.y, bp.z};
    };

    auto resolveBlockViewers = [](
                                   CommandOrigin const&                                  origin,
                                   CommandOutput&                                        output,
                                   ll::command::Optional<ObserverKeyword> const&         playersOpt,
                                   ll::command::Optional<CommandSelector<Player>> const& viewersOpt,
                                   bool                                                  allowEmptyForAll
                               ) -> std::optional<std::vector<GlowPlayerKeyV1>> {
        if (playersOpt.has_value() != viewersOpt.has_value()) {
            output.error(std::string(blockUsage));
            return std::nullopt;
        }
        std::vector<GlowPlayerKeyV1> result;
        if (viewersOpt.has_value()) {
            auto viewerSelector = *viewersOpt;
            bindRelativeOrigin(viewerSelector);
            auto viewers = viewerSelector.results(origin);
            for (auto* viewer : viewers) {
                if (viewer) result.push_back(playerKey(*viewer));
            }
            if (result.empty()) {
                output.error("No glow observers matched.");
                return std::nullopt;
            }
            return result;
        }
        if (auto const* caller = origin.getEntity(); caller && caller->isPlayer()) {
            result.push_back(playerKey(*static_cast<Player const*>(caller)));
            return result;
        }
        if (allowEmptyForAll) return result;
        output.error("Console callers must specify players <observers> for block marks.");
        return std::nullopt;
    };

    auto parseOptionalDurationMs = [](
                                       CommandOutput&                               output,
                                       ll::command::Optional<DurationKeyword> const& durOpt,
                                       ll::command::Optional<float> const&           secOpt
                                   ) -> std::optional<uint64_t> {
        if (durOpt.has_value() != secOpt.has_value()) {
            output.error(std::string(blockUsage));
            return std::nullopt;
        }
        if (!secOpt.has_value()) return 0ull;
        const float sec = *secOpt;
        if (!std::isfinite(sec) || sec <= 0.0f
            || static_cast<double>(sec) * 1000.0 > static_cast<double>(core::kMaxMarkDurationMs)) {
            output.error("Glow duration must be > 0 and at most 31536000 seconds.");
            return std::nullopt;
        }
        return std::max<uint64_t>(1ull, static_cast<uint64_t>(std::llround(static_cast<double>(sec) * 1000.0)));
    };

    auto applyBlockRows = [](
                              CommandOrigin const&              origin,
                              CommandOutput&                    output,
                              std::span<core::BlockMarkKey const> rows,
                              std::optional<GlowRgbV1>          color,
                              uint64_t                          durationMs,
                              size_t                            blockCount,
                              size_t                            observerCount
                          ) {
        auto* level = origin.getLevel();
        if (!level || !openWorld(*level)) {
            output.error("Glow world storage is unavailable.");
            return;
        }
        const int64_t expiresAtMs = durationMs > 0 ? core::nowEpochMs() + static_cast<int64_t>(durationMs) : 0;
        size_t        changed{};
        uint32_t      status{};
        {
            std::lock_guard lock(worldMutex);
            if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                output.error("Glow world storage is unavailable on this thread.");
                return;
            }
            status = storage.mutateBlockMarks(rows, color, &changed, expiresAtMs);
            syncRevisionLocked();
        }
        if (status != GLOW_OK) {
            output.error(fmt::format("Glow block mark update failed ({}).", status));
            return;
        }
        if (durationMs > 0) {
            output.success(fmt::format(
                "Glow updated {} timed block record(s) ({:.2f}s) across {} block(s) for {} observer(s).",
                changed,
                static_cast<double>(durationMs) / 1000.0,
                blockCount,
                observerCount
            ));
        } else {
            output.success(fmt::format(
                "Glow updated {} block record(s) across {} block(s) for {} observer(s).",
                changed,
                blockCount,
                observerCount
            ));
        }
    };

    auto applyBlockRule = [](
                              CommandOrigin const&                                  origin,
                              CommandOutput&                                        output,
                              std::string_view                                      rawBlockType,
                              std::string_view                                      colorText,
                              float                                                 rangeBlocks,
                              ll::command::Optional<ObserverKeyword> const&         playersOpt,
                              ll::command::Optional<CommandSelector<Player>> const& viewersOpt
                          ) {
        const auto normType = core::normalizeBlockType(rawBlockType);
        if (!normType) {
            output.error("Glow block_type must be a valid Bedrock identifier (e.g. chest or minecraft:diamond_ore).");
            return;
        }
        const auto color = requireCommandColor(output, colorText);
        if (!color) return;
        float dist = core::kDefaultBlockRuleDistance;
        if (rangeBlocks != 0.0f) {
            if (!std::isfinite(rangeBlocks) || rangeBlocks <= 0.0f || rangeBlocks > core::kMaxBlockRuleDistance) {
                output.error(
                    fmt::format("Glow block rule range must be between 0.1 and {:.0f} blocks.", core::kMaxBlockRuleDistance)
                );
                return;
            }
            dist = core::roundDistanceValue(rangeBlocks);
            if (dist <= 0.0f) {
                output.error("Glow block rule range is too small.");
                return;
            }
        }
        const core::BlockAutoRuleSpec spec{*normType, dist};
        if (!core::isValidBlockAutoRuleSpec(spec)) {
            output.error("Glow block auto-rule specification is invalid.");
            return;
        }
        const auto viewerKeys = resolveRuleViewers(origin, output, playersOpt, viewersOpt);
        if (!viewerKeys) return;
        auto* level = origin.getLevel();
        if (!level || !openWorld(*level)) {
            output.error("Glow world storage is unavailable.");
            return;
        }
        std::vector<core::BlockAutoRuleKey> rows;
        rows.reserve(viewerKeys->size());
        for (auto const& vk : *viewerKeys) rows.push_back({vk, spec});
        size_t   changed{};
        uint32_t status{};
        {
            std::lock_guard lock(worldMutex);
            if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                output.error("Glow world storage is unavailable on this thread.");
                return;
            }
            status = storage.mutateBlockAutoRules(rows, color, &changed);
            syncRevisionLocked();
        }
        if (status != GLOW_OK) {
            output.error(fmt::format("Glow block rule update failed ({}).", status));
            return;
        }
        output.success(fmt::format(
            "Glow updated {} block auto-glow rule(s) for '{}' ({}).",
            changed,
            core::canonicalBlockRuleKey(spec),
            viewersOpt.has_value() ? fmt::format("{} observer(s)", viewerKeys->size()) : std::string("all observers")
        ));
    };

    // /glow block set <pos> <color> [players <viewers>] [duration <seconds>]
    command.overload<BlockSetParams>()
        .text("block")
        .text("set")
        .required("pos")
        .required("color")
        .optional("players")
        .optional("viewers")
        .optional("duration")
        .optional("seconds")
        .execute([=](CommandOrigin const& origin, CommandOutput& output, BlockSetParams const& params) {
            const auto dim = resolveOriginDim(origin, output);
            if (!dim) return;
            const auto coord = resolveCmdBlockPos(origin, params.pos, *dim);
            if (!core::isValidBlockCoord(coord)) {
                output.error("Glow block coordinates are out of range.");
                return;
            }
            const auto durationMs = parseOptionalDurationMs(output, params.duration, params.seconds);
            if (!durationMs) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            const auto viewers = resolveBlockViewers(origin, output, params.players, params.viewers, false);
            if (!viewers) return;
            std::vector<core::BlockMarkKey> rows;
            rows.reserve(viewers->size());
            for (auto const& vk : *viewers) rows.push_back({vk, coord});
            applyBlockRows(origin, output, rows, color, *durationMs, 1, viewers->size());
        });

    // /glow block clear <pos> [players <viewers>]
    command.overload<BlockClearParams>()
        .text("block")
        .text("clear")
        .required("pos")
        .optional("players")
        .optional("viewers")
        .execute([=](CommandOrigin const& origin, CommandOutput& output, BlockClearParams const& params) {
            const auto dim = resolveOriginDim(origin, output);
            if (!dim) return;
            const auto coord = resolveCmdBlockPos(origin, params.pos, *dim);
            if (!core::isValidBlockCoord(coord)) {
                output.error("Glow block coordinates are out of range.");
                return;
            }
            const auto viewers = resolveBlockViewers(origin, output, params.players, params.viewers, true);
            if (!viewers) return;
            if (viewers->empty()) {
                auto* level = origin.getLevel();
                if (!level || !openWorld(*level)) {
                    output.error("Glow world storage is unavailable.");
                    return;
                }
                size_t   changed{};
                uint32_t status{};
                {
                    std::lock_guard lock(worldMutex);
                    if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                        output.error("Glow world storage is unavailable on this thread.");
                        return;
                    }
                    status = storage.clearBlockMarksAtPos(coord, &changed);
                    syncRevisionLocked();
                }
                if (status != GLOW_OK) {
                    output.error(fmt::format("Glow block clear failed ({}).", status));
                    return;
                }
                output.success(fmt::format("Glow cleared {} block record(s) at ({}, {}, {}).", changed, coord.x, coord.y, coord.z));
                return;
            }
            std::vector<core::BlockMarkKey> rows;
            rows.reserve(viewers->size());
            for (auto const& vk : *viewers) rows.push_back({vk, coord});
            applyBlockRows(origin, output, rows, std::nullopt, 0, 1, viewers->size());
        });

    // /glow block fill <from> <to> <color> [players <viewers>] [duration <seconds>]
    command.overload<BlockFillParams>()
        .text("block")
        .text("fill")
        .required("from")
        .required("to")
        .required("color")
        .optional("players")
        .optional("viewers")
        .optional("duration")
        .optional("seconds")
        .execute([=](CommandOrigin const& origin, CommandOutput& output, BlockFillParams const& params) {
            const auto dim = resolveOriginDim(origin, output);
            if (!dim) return;
            const auto a = resolveCmdBlockPos(origin, params.from, *dim);
            const auto b = resolveCmdBlockPos(origin, params.to, *dim);
            if (!core::isValidBlockCoord(a) || !core::isValidBlockCoord(b)) {
                output.error("Glow block coordinates are out of range.");
                return;
            }
            const auto durationMs = parseOptionalDurationMs(output, params.duration, params.seconds);
            if (!durationMs) return;
            const auto color = requireCommandColor(output, params.color);
            if (!color) return;
            const auto viewers = resolveBlockViewers(origin, output, params.players, params.viewers, false);
            if (!viewers) return;

            const int64_t x0  = std::min(a.x, b.x);
            const int64_t x1  = std::max(a.x, b.x);
            const int64_t y0  = std::min(a.y, b.y);
            const int64_t y1  = std::max(a.y, b.y);
            const int64_t z0  = std::min(a.z, b.z);
            const int64_t z1  = std::max(a.z, b.z);
            const int64_t dx  = x1 - x0 + 1;
            const int64_t dy  = y1 - y0 + 1;
            const int64_t dz  = z1 - z0 + 1;
            if (dx > core::kMaxBlockFillVolume || dy > core::kMaxBlockFillVolume || dz > core::kMaxBlockFillVolume
                || dx * dy > core::kMaxBlockFillVolume || (dx * dy * dz) > core::kMaxBlockFillVolume) {
                output.error(fmt::format("Glow block fill volume exceeds maximum {} blocks.", core::kMaxBlockFillVolume));
                return;
            }
            const size_t                    blockCount = static_cast<size_t>(dx * dy * dz);
            std::vector<core::BlockMarkKey> rows;
            rows.reserve(blockCount * viewers->size());
            for (auto const& vk : *viewers) {
                for (int32_t x = static_cast<int32_t>(x0); x <= static_cast<int32_t>(x1); ++x) {
                    for (int32_t y = static_cast<int32_t>(y0); y <= static_cast<int32_t>(y1); ++y) {
                        for (int32_t z = static_cast<int32_t>(z0); z <= static_cast<int32_t>(z1); ++z) {
                            rows.push_back({vk, {*dim, x, y, z}});
                        }
                    }
                }
            }
            applyBlockRows(origin, output, rows, color, *durationMs, blockCount, viewers->size());
        });

    // /glow block clear_area <from> <to> [players <viewers>]
    command.overload<BlockClearAreaParams>()
        .text("block")
        .text("clear_area")
        .required("from")
        .required("to")
        .optional("players")
        .optional("viewers")
        .execute([=](CommandOrigin const& origin, CommandOutput& output, BlockClearAreaParams const& params) {
            const auto dim = resolveOriginDim(origin, output);
            if (!dim) return;
            const auto a = resolveCmdBlockPos(origin, params.from, *dim);
            const auto b = resolveCmdBlockPos(origin, params.to, *dim);
            if (!core::isValidBlockCoord(a) || !core::isValidBlockCoord(b)) {
                output.error("Glow block coordinates are out of range.");
                return;
            }
            const int64_t x0 = std::min(a.x, b.x);
            const int64_t x1 = std::max(a.x, b.x);
            const int64_t y0 = std::min(a.y, b.y);
            const int64_t y1 = std::max(a.y, b.y);
            const int64_t z0 = std::min(a.z, b.z);
            const int64_t z1 = std::max(a.z, b.z);
            const int64_t dx = x1 - x0 + 1;
            const int64_t dy = y1 - y0 + 1;
            const int64_t dz = z1 - z0 + 1;
            if (dx > core::kMaxBlockFillVolume || dy > core::kMaxBlockFillVolume || dz > core::kMaxBlockFillVolume
                || dx * dy > core::kMaxBlockFillVolume || (dx * dy * dz) > core::kMaxBlockFillVolume) {
                output.error(fmt::format("Glow block clear_area volume exceeds maximum {} blocks.", core::kMaxBlockFillVolume));
                return;
            }
            const auto viewers = resolveBlockViewers(origin, output, params.players, params.viewers, true);
            if (!viewers) return;
            auto* level = origin.getLevel();
            if (!level || !openWorld(*level)) {
                output.error("Glow world storage is unavailable.");
                return;
            }
            size_t   changed{};
            uint32_t status{};
            {
                std::lock_guard lock(worldMutex);
                if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                    output.error("Glow world storage is unavailable on this thread.");
                    return;
                }
                status = storage.clearBlockMarksInArea(
                    *viewers,
                    {*dim, static_cast<int32_t>(x0), static_cast<int32_t>(y0), static_cast<int32_t>(z0)},
                    {*dim, static_cast<int32_t>(x1), static_cast<int32_t>(y1), static_cast<int32_t>(z1)},
                    &changed
                );
                syncRevisionLocked();
            }
            if (status != GLOW_OK) {
                output.error(fmt::format("Glow block clear_area failed ({}).", status));
                return;
            }
            output.success(fmt::format("Glow cleared {} block record(s).", changed));
        });

    // /glow block clear_all [players <viewers>]
    command.overload<BlockClearAllParams>()
        .text("block")
        .text("clear_all")
        .optional("players")
        .optional("viewers")
        .execute([=](CommandOrigin const& origin, CommandOutput& output, BlockClearAllParams const& params) {
            const auto viewers = resolveBlockViewers(origin, output, params.players, params.viewers, true);
            if (!viewers) return;
            auto* level = origin.getLevel();
            if (!level || !openWorld(*level)) {
                output.error("Glow world storage is unavailable.");
                return;
            }
            size_t   changed{};
            uint32_t status{};
            {
                std::lock_guard lock(worldMutex);
                if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                    output.error("Glow world storage is unavailable on this thread.");
                    return;
                }
                status = storage.clearAllBlockMarks(*viewers, &changed);
                syncRevisionLocked();
            }
            if (status != GLOW_OK) {
                output.error(fmt::format("Glow block clear_all failed ({}).", status));
                return;
            }
            output.success(fmt::format("Glow cleared {} block record(s).", changed));
        });

    // /glow block rule set <block_type> <color> [players <viewers>]
    command.overload<BlockRuleSetParams>()
        .text("block")
        .text("rule")
        .text("set")
        .required("block_type")
        .required("color")
        .optional("players")
        .optional("viewers")
        .execute([=](CommandOrigin const& origin, CommandOutput& output, BlockRuleSetParams const& params) {
            applyBlockRule(origin, output, params.block_type, params.color, 0.0f, params.players, params.viewers);
        });

    // /glow block rule set <block_type> <color> range <blocks> [players <viewers>]
    command.overload<BlockRuleSetRangeParams>()
        .text("block")
        .text("rule")
        .text("set")
        .required("block_type")
        .required("color")
        .text("range")
        .required("blocks")
        .optional("players")
        .optional("viewers")
        .execute([=](CommandOrigin const& origin, CommandOutput& output, BlockRuleSetRangeParams const& params) {
            applyBlockRule(
                origin,
                output,
                params.block_type,
                params.color,
                params.blocks,
                params.players,
                params.viewers
            );
        });

    // /glow block rule clear <block_type> [players <viewers>]
    command.overload<BlockRuleClearParams>()
        .text("block")
        .text("rule")
        .text("clear")
        .required("block_type")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, BlockRuleClearParams const& params) {
            const auto normType = core::normalizeBlockType(params.block_type);
            if (!normType) {
                output.error("Glow block_type must be a valid Bedrock identifier.");
                return;
            }
            if (params.players.has_value() != params.viewers.has_value()) {
                output.error(std::string(blockUsage));
                return;
            }
            auto* level = origin.getLevel();
            if (!level || !openWorld(*level)) {
                output.error("Glow world storage is unavailable.");
                return;
            }
            std::optional<std::vector<GlowPlayerKeyV1>> viewerKeys;
            if (params.viewers.has_value()) {
                viewerKeys = resolveRuleViewers(origin, output, params.players, params.viewers);
                if (!viewerKeys) return;
            }
            size_t   changed{};
            uint32_t status = GLOW_OK;
            {
                std::lock_guard lock(worldMutex);
                if (!storage.isOpen() || worldThread != std::this_thread::get_id()) {
                    output.error("Glow world storage is unavailable on this thread.");
                    return;
                }
                if (!viewerKeys) {
                    status = storage.clearBlockAutoRulesByType(std::nullopt, *normType, &changed);
                } else {
                    for (auto const& vk : *viewerKeys) {
                        size_t one{};
                        status = storage.clearBlockAutoRulesByType(vk, *normType, &one);
                        if (status != GLOW_OK) break;
                        changed += one;
                    }
                }
                syncRevisionLocked();
            }
            if (status != GLOW_OK) {
                output.error(fmt::format("Glow block rule clear failed ({}).", status));
                return;
            }
            output.success(fmt::format("Glow cleared {} block auto-glow rule(s) matching '{}'.", changed, *normType));
        });

    // /glow block rule clear_all [players <viewers>]
    command.overload<BlockRuleClearAllParams>()
        .text("block")
        .text("rule")
        .text("clear_all")
        .optional("players")
        .optional("viewers")
        .execute([](CommandOrigin const& origin, CommandOutput& output, BlockRuleClearAllParams const& params) {
            if (params.players.has_value() != params.viewers.has_value()) {
                output.error(std::string(blockUsage));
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
                for (auto* viewer : viewers) {
                    if (viewer) viewerKeys.push_back(playerKey(*viewer));
                }
                if (viewerKeys.empty()) {
                    output.error("No glow observers matched.");
                    return;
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
                status = storage.clearAllBlockAutoRules(viewerKeys, &changed);
                syncRevisionLocked();
            }
            if (status != GLOW_OK) {
                output.error(fmt::format("Glow block rule clear failed ({}).", status));
                return;
            }
            output.success(fmt::format("Glow cleared {} block auto-glow rule(s).", changed));
        });

    // /glow block rule list
    command.overload<BlockRuleListParams>()
        .text("block")
        .text("rule")
        .text("list")
        .execute([](CommandOrigin const& origin, CommandOutput& output, BlockRuleListParams const&) {
            auto* level = origin.getLevel();
            if (!level || !openWorld(*level)) {
                output.error("Glow world storage is unavailable.");
                return;
            }
            std::optional<std::vector<core::StoredBlockAutoRule>> rules;
            {
                std::lock_guard lock(worldMutex);
                if (storage.isOpen() && worldLevel == level) rules = storage.loadAllBlockAutoRules();
            }
            if (!rules) {
                output.error("Glow block auto-glow rules are unavailable.");
                return;
            }
            if (rules->empty()) {
                output.success("Glow block auto-glow rules: none.");
                return;
            }
            std::string message = fmt::format("Glow block auto-glow rules ({}):", rules->size());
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
                    "\n- rule={} color=#{:02X}{:02X}{:02X} viewer={}",
                    rule.ruleKey,
                    rule.color.red,
                    rule.color.green,
                    rule.color.blue,
                    scope
                );
            }
            output.success(message);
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

uint64_t blockWorldRevision() { return cachedBlockRevision.load(std::memory_order_acquire); }

std::optional<std::vector<core::StoredBlockMark>> loadBlockMarks(Level& level, GlowPlayerKeyV1 viewer) {
    std::lock_guard lock(worldMutex);
    if (!openWorldLocked(level) || worldLevel != &level) return std::nullopt;
    const auto nowEpoch = core::nowEpochMs();
    storage.purgeExpiredBlockMarks(nowEpoch);
    syncRevisionLocked();
    return storage.loadViewerBlockMarks(viewer, nowEpoch);
}

std::vector<core::ResolvedBlockMark> resolveEffectiveBlockMarks(
    Level&                                 level,
    GlowPlayerKeyV1                        viewer,
    std::span<core::StoredBlockMark const> explicitRows,
    Player const*                          dimensionObserver
) {
    MarkStorage::BlockAutoRuleSnapshot ruleSnapshot;
    core::OutlineSettings              settings{};
    uint64_t                           curBlockRev{};
    uint64_t                           curChangeSeq{};
    {
        std::lock_guard lock(worldMutex);
        if (openWorldLocked(level) && worldLevel == &level) {
            settings     = storage.settings();
            curBlockRev  = storage.blockRevision();
            curChangeSeq = blockChangeSeq;
            if (storage.hasBlockAutoRules()) ruleSnapshot = storage.snapshotBlockAutoRules(viewer);
        }
    }

    const std::optional<int32_t> observerDim =
        dimensionObserver ? std::optional<int32_t>{static_cast<int32_t>(dimensionObserver->getDimensionId().mValue)}
                          : std::nullopt;
    const std::optional<Vec3> observerPos =
        dimensionObserver ? std::optional<Vec3>{dimensionObserver->getPosition()} : std::nullopt;
    BlockSource const* region =
        dimensionObserver ? &dimensionObserver->getDimension().getBlockSourceFromMainChunkSource() : nullptr;

    std::vector<core::ResolvedBlockMark>               results;
    std::unordered_set<core::BlockCoordKey, core::BlockCoordHash> explicitCoords;
    results.reserve(explicitRows.size());
    explicitCoords.reserve(explicitRows.size());

    for (auto const& row : explicitRows) {
        if (observerDim && row.pos.dimension != *observerDim) continue;
        if (settings.blockClearOnBreak && region) {
            const BlockPos bp{row.pos.x, row.pos.y, row.pos.z};
            if (region->getChunk(bp.x >> 4, bp.z >> 4) && region->getBlock(bp).isAir()) continue;
        }
        explicitCoords.insert(row.pos);
        results.push_back({row.pos, row.color, row.expiresAtMs});
    }

    if (!ruleSnapshot.empty() && dimensionObserver && region && observerDim && observerPos) {
        std::vector<CachedRuleBlockHit> hitsSnapshot;
        bool                            needScan = true;
        const auto                      nowSteady = std::chrono::steady_clock::now();
        const auto                      viewerId  = core::viewerIdentity(viewer);

        {
            std::lock_guard lock(worldMutex);
            auto&           cache = blockRuleScanCaches[viewerId];
            if (cache.blockRevision == curBlockRev && cache.dimension == *observerDim
                && (nowSteady - cache.builtAt) < std::chrono::milliseconds{500}) {
                const double dx = static_cast<double>(observerPos->x) - static_cast<double>(cache.scanCenter.x);
                const double dy = static_cast<double>(observerPos->y) - static_cast<double>(cache.scanCenter.y);
                const double dz = static_cast<double>(observerPos->z) - static_cast<double>(cache.scanCenter.z);
                if (dx * dx + dy * dy + dz * dz < 4.0) {
                    bool dirty = false;
                    if (curChangeSeq != cache.blockChangeSeq) {
                        if (curChangeSeq - cache.blockChangeSeq > kRecentBlockChangesCap) {
                            dirty = true;
                        } else {
                            const double r = static_cast<double>(ruleSnapshot.maxRadius) + 2.0;
                            const double rSq = r * r;
                            for (uint64_t seq = cache.blockChangeSeq; seq < curChangeSeq; ++seq) {
                                auto const& ch = recentBlockChanges[seq % kRecentBlockChangesCap];
                                if (ch.dimension != *observerDim) continue;
                                const double cdx = (ch.x + 0.5) - observerPos->x;
                                const double cdy = (ch.y + 0.5) - observerPos->y;
                                const double cdz = (ch.z + 0.5) - observerPos->z;
                                if (cdx * cdx + cdy * cdy + cdz * cdz <= rSq) {
                                    dirty = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (!dirty) {
                        cache.blockChangeSeq = curChangeSeq;
                        hitsSnapshot         = cache.hits;
                        needScan             = false;
                    }
                }
            }
        }

        if (needScan) {
            std::unordered_set<std::string_view> targetTypeNames;
            for (auto const& r : ruleSnapshot.viewerRules) targetTypeNames.insert(r.spec.blockType);
            for (auto const& r : ruleSnapshot.globalRules) targetTypeNames.insert(r.spec.blockType);

            std::unordered_map<BlockType const*, std::string> matchedTypeNames;
            const int rCeil = static_cast<int>(std::ceil(ruleSnapshot.maxRadius)) + 2;
            const int x0    = static_cast<int>(std::floor(observerPos->x)) - rCeil;
            const int x1    = static_cast<int>(std::floor(observerPos->x)) + rCeil;
            const int yMin  = region->getMinHeight();
            const int yMax  = region->getMaxHeight() - 1;
            const int y0    = std::max(yMin, static_cast<int>(std::floor(observerPos->y)) - rCeil);
            const int y1    = std::min(yMax, static_cast<int>(std::floor(observerPos->y)) + rCeil);
            const int z0    = static_cast<int>(std::floor(observerPos->z)) - rCeil;
            const int z1    = static_cast<int>(std::floor(observerPos->z)) + rCeil;

            auto floorDiv16 = [](int v) noexcept { return v >= 0 ? (v >> 4) : ((v - 15) / 16); };
            const int cx0   = floorDiv16(x0);
            const int cx1   = floorDiv16(x1);
            const int cz0   = floorDiv16(z0);
            const int cz1   = floorDiv16(z1);

            for (int cx = cx0; cx <= cx1; ++cx) {
                const int bx0 = std::max(x0, cx * 16);
                const int bx1 = std::min(x1, cx * 16 + 15);
                for (int cz = cz0; cz <= cz1; ++cz) {
                    if (!region->getChunk(cx, cz)) continue;
                    const int bz0 = std::max(z0, cz * 16);
                    const int bz1 = std::min(z1, cz * 16 + 15);
                    for (int x = bx0; x <= bx1; ++x) {
                        for (int z = bz0; z <= bz1; ++z) {
                            for (int y = y0; y <= y1; ++y) {
                                auto const&      block = region->getBlock(BlockPos{x, y, z});
                                BlockType const* bt    = &block.getBlockType();
                                auto             it    = matchedTypeNames.find(bt);
                                if (it == matchedTypeNames.end()) {
                                    std::string normalized;
                                    if (!block.isAir()) {
                                        if (const auto norm = core::normalizeBlockType(bt->getTypeName())) {
                                            if (targetTypeNames.contains(*norm)) normalized = *norm;
                                        }
                                    }
                                    it = matchedTypeNames.emplace(bt, std::move(normalized)).first;
                                }
                                if (!it->second.empty()) {
                                    hitsSnapshot.push_back({{*observerDim, x, y, z}, it->second});
                                }
                            }
                        }
                    }
                }
            }

            std::lock_guard lock(worldMutex);
            auto&           cache = blockRuleScanCaches[viewerId];
            cache.blockRevision   = curBlockRev;
            cache.blockChangeSeq  = curChangeSeq;
            cache.dimension       = *observerDim;
            cache.scanCenter      = *observerPos;
            cache.builtAt         = nowSteady;
            cache.maxRadius       = ruleSnapshot.maxRadius;
            cache.hits            = hitsSnapshot;
        }

        for (auto const& hit : hitsSnapshot) {
            if (explicitCoords.contains(hit.pos)) continue;
            const double dx = (static_cast<double>(hit.pos.x) + 0.5) - static_cast<double>(observerPos->x);
            const double dy = (static_cast<double>(hit.pos.y) + 0.5) - static_cast<double>(observerPos->y);
            const double dz = (static_cast<double>(hit.pos.z) + 0.5) - static_cast<double>(observerPos->z);
            const double d2 = dx * dx + dy * dy + dz * dz;
            if (const auto color = MarkStorage::matchBlockAutoRuleSnapshot(ruleSnapshot, hit.normalizedType, d2)) {
                results.push_back({hit.pos, *color, 0});
            }
        }
    }

    if (observerPos && results.size() > core::kMaxSyncedBlocksPerViewer) {
        auto distToObs = [&](core::BlockCoordKey const& p) {
            const double dx = (static_cast<double>(p.x) + 0.5) - static_cast<double>(observerPos->x);
            const double dy = (static_cast<double>(p.y) + 0.5) - static_cast<double>(observerPos->y);
            const double dz = (static_cast<double>(p.z) + 0.5) - static_cast<double>(observerPos->z);
            return dx * dx + dy * dy + dz * dz;
        };
        std::ranges::sort(results, [&](auto const& a, auto const& b) {
            const double da = distToObs(a.pos);
            const double db = distToObs(b.pos);
            if (da != db) return da < db;
            return a.pos < b.pos;
        });
        results.resize(core::kMaxSyncedBlocksPerViewer);
    } else if (results.size() > core::kMaxSyncedBlocksPerViewer) {
        std::ranges::sort(results, {}, &core::ResolvedBlockMark::pos);
        results.resize(core::kMaxSyncedBlocksPerViewer);
    }
    return results;
}

std::vector<core::ResolvedBlockMark> resolveBlockMarks(
    Level&          level,
    GlowPlayerKeyV1 viewer,
    Player const*   dimensionObserver
) {
    const auto rows = loadBlockMarks(level, viewer);
    return rows ? resolveEffectiveBlockMarks(level, viewer, *rows, dimensionObserver)
                : std::vector<core::ResolvedBlockMark>{};
}

void enable() {
    auto& events = ll::event::EventBus::getInstance();
    stopListener = events.emplaceListener<ll::event::ServerStoppingEvent>([](auto&) { closeWorld(); });
    deathListener = events.emplaceListener<ll::event::MobDieEvent>([](auto& event) { forgetActorMarks(event.self()); });
    blockChangedListener = events.emplaceListener<ll::event::BlockChangedEvent>([](ll::event::BlockChangedEvent& event) {
        if (event.layer() != 0) return;
        std::lock_guard lock(worldMutex);
        auto&           bs = event.blockSource();
        if (!worldLevel || worldLevel != &bs.getLevel() || worldThread != std::this_thread::get_id()
            || !storage.isOpen()) {
            return;
        }
        const core::BlockCoordKey coord{
            static_cast<int32_t>(bs.getDimensionId().mValue),
            event.pos().x,
            event.pos().y,
            event.pos().z
        };
        if (!core::isValidBlockCoord(coord)) return;
        recentBlockChanges[blockChangeSeq % kRecentBlockChangesCap] = coord;
        ++blockChangeSeq;
        if (storage.settings().blockClearOnBreak && event.newBlock().isAir() && storage.hasAnyBlockMarksAt(coord)) {
            storage.clearBlockMarksAtPos(coord);
            syncRevisionLocked();
        }
    });
    if (PreserveDimensionTransfer::hook() != 0 || RemovePermanentMarks::hook() != 0) {
        Glow::getInstance().getSelf().getLogger().warn("Glow could not monitor permanent entity removal");
    }
    commandUsageListener = events.emplaceListener<ll::event::ExecutedCommandEvent>(showParserUsage);
    commandListener      = events.emplaceListener<ll::event::ServerCommandRegisterEvent>([](auto&) { registerCommands(); });
    tickListener         = events.emplaceListener<ll::event::ServerLevelTickEvent>([](auto& event) {
        {
            std::lock_guard lock(worldMutex);
            if (openWorldLocked(event.level())) {
                const auto now = core::nowEpochMs();
                storage.purgeExpiredMarks(now);
                storage.purgeExpiredBlockMarks(now);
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
    events.removeListener<ll::event::BlockChangedEvent>(blockChangedListener);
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

uint32_t setBlockMark(GlowPlayerKeyV1 viewer, GlowBlockPosV1 pos, GlowRgbV1 color, uint64_t durationMs) {
    if (!core::isValidPlayerKey(viewer) || !core::isValidBlockPos(pos) || durationMs > core::kMaxMarkDurationMs) {
        return GLOW_INVALID_ARGUMENT;
    }
    const core::BlockMarkKey key{viewer, core::toBlockCoordKey(pos)};
    const int64_t            expiresAtMs = durationMs == 0 ? 0 : core::nowEpochMs() + static_cast<int64_t>(durationMs);
    std::lock_guard          lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto status = storage.mutateBlockMarks({&key, 1}, color, nullptr, expiresAtMs);
    syncRevisionLocked();
    return status;
}

uint32_t clearBlockMark(GlowPlayerKeyV1 viewer, GlowBlockPosV1 pos) {
    if (!core::isValidPlayerKey(viewer) || !core::isValidBlockPos(pos)) return GLOW_INVALID_ARGUMENT;
    const core::BlockMarkKey key{viewer, core::toBlockCoordKey(pos)};
    std::lock_guard          lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto status = storage.mutateBlockMarks({&key, 1}, std::nullopt);
    syncRevisionLocked();
    return status;
}

uint32_t readBlockMarkInfo(GlowPlayerKeyV1 viewer, GlowBlockPosV1 pos, GlowMarkInfoV1* output) {
    if (!output || !core::isValidPlayerKey(viewer) || !core::isValidBlockPos(pos)) return GLOW_INVALID_ARGUMENT;
    std::lock_guard lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto nowEpoch = core::nowEpochMs();
    const auto coord    = core::toBlockCoordKey(pos);
    const auto rc       = storage.readBlockMarkInfo(viewer, coord, output, nowEpoch);
    if (rc == GLOW_OK) return GLOW_OK;
    if (rc != GLOW_NOT_FOUND || !storage.hasBlockAutoRules() || !worldLevel) return rc;

    auto const* observer = worldLevel->getPlayer(mce::UUID{viewer.first, viewer.second});
    if (!observer || static_cast<int32_t>(observer->getDimensionId().mValue) != coord.dimension) {
        return GLOW_NOT_FOUND;
    }
    auto const& region = observer->getDimension().getBlockSourceFromMainChunkSource();
    const BlockPos bp{coord.x, coord.y, coord.z};
    if (!region.getChunk(bp.x >> 4, bp.z >> 4)) return GLOW_NOT_FOUND;
    auto const& block = region.getBlock(bp);
    if (block.isAir()) return GLOW_NOT_FOUND;
    const auto normType = core::normalizeBlockType(block.getBlockType().getTypeName());
    if (!normType) return GLOW_NOT_FOUND;

    const auto snap = storage.snapshotBlockAutoRules(viewer);
    auto const& obsPos = observer->getPosition();
    const double dx = (static_cast<double>(coord.x) + 0.5) - static_cast<double>(obsPos.x);
    const double dy = (static_cast<double>(coord.y) + 0.5) - static_cast<double>(obsPos.y);
    const double dz = (static_cast<double>(coord.z) + 0.5) - static_cast<double>(obsPos.z);
    const auto matched = MarkStorage::matchBlockAutoRuleSnapshot(snap, *normType, dx * dx + dy * dy + dz * dz);
    if (!matched) return GLOW_NOT_FOUND;

    std::memset(output, 0, sizeof(*output));
    output->color        = *matched;
    output->remaining_ms = 0;
    return GLOW_OK;
}

uint32_t setBlockAutoRule(GlowBlockAutoRuleV1 const* rule) {
    if (!rule || rule->size < sizeof(GlowBlockAutoRuleV1) || rule->reserved != 0 || rule->reserved_pad != 0
        || !rule->block_type) {
        return GLOW_INVALID_ARGUMENT;
    }
    if (!core::isWildcardPlayerKey(rule->viewer) && !core::isValidPlayerKey(rule->viewer)) return GLOW_INVALID_ARGUMENT;
    const auto normType = core::normalizeBlockType(rule->block_type);
    if (!normType) return GLOW_INVALID_ARGUMENT;
    if (rule->max_distance != 0.0f
        && (!std::isfinite(rule->max_distance) || rule->max_distance <= 0.0f
            || rule->max_distance > core::kMaxBlockRuleDistance)) {
        return GLOW_INVALID_ARGUMENT;
    }
    const core::BlockAutoRuleSpec spec{*normType, rule->max_distance};
    if (!core::isValidBlockAutoRuleSpec(spec)) return GLOW_INVALID_ARGUMENT;
    const core::BlockAutoRuleKey key{rule->viewer, spec};
    std::lock_guard              lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    const auto status = storage.mutateBlockAutoRules({&key, 1}, rule->color);
    syncRevisionLocked();
    return status;
}

uint32_t clearBlockAutoRule(GlowBlockAutoRuleV1 const* rule) {
    if (!rule || rule->size < sizeof(GlowBlockAutoRuleV1) || rule->reserved != 0 || rule->reserved_pad != 0
        || !rule->block_type) {
        return GLOW_INVALID_ARGUMENT;
    }
    if (!core::isWildcardPlayerKey(rule->viewer) && !core::isValidPlayerKey(rule->viewer)) return GLOW_INVALID_ARGUMENT;
    const auto normType = core::normalizeBlockType(rule->block_type);
    if (!normType) return GLOW_INVALID_ARGUMENT;
    std::lock_guard lock(worldMutex);
    if (!storage.isOpen()) return worldLevel ? GLOW_STORAGE_ERROR : GLOW_NO_WORLD;
    if (worldThread != std::this_thread::get_id()) return GLOW_WRONG_THREAD;
    uint32_t status{};
    if (rule->max_distance == 0.0f) {
        status = storage.clearBlockAutoRulesByType(rule->viewer, *normType);
    } else {
        if (!std::isfinite(rule->max_distance) || rule->max_distance <= 0.0f
            || rule->max_distance > core::kMaxBlockRuleDistance) {
            return GLOW_INVALID_ARGUMENT;
        }
        const core::BlockAutoRuleSpec spec{*normType, rule->max_distance};
        if (!core::isValidBlockAutoRuleSpec(spec)) return GLOW_INVALID_ARGUMENT;
        const core::BlockAutoRuleKey key{rule->viewer, spec};
        status = storage.mutateBlockAutoRules({&key, 1}, std::nullopt);
    }
    syncRevisionLocked();
    return status;
}

} // namespace glow::host

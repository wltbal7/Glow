#include "host/MarkStorage.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <string>
#include <system_error>

namespace glow::host {
namespace {

struct FinalizeStatement {
    void operator()(sqlite3_stmt* statement) const { sqlite3_finalize(statement); }
};
using Statement = std::unique_ptr<sqlite3_stmt, FinalizeStatement>;

bool exec(sqlite3* database, char const* sql) {
    return sqlite3_exec(database, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

Statement prepare(sqlite3* db, char const* sql) {
    sqlite3_stmt* handle{};
    if (sqlite3_prepare_v2(db, sql, -1, &handle, nullptr) != SQLITE_OK) return {};
    return Statement{handle};
}

sqlite3_int64 sqlInteger(uint64_t value) { return std::bit_cast<int64_t>(value); }

int packColorInt(GlowRgbV1 color) { return static_cast<int>(core::packRgb(color)); }

GlowRgbV1 unpackColorInt(int color) { return core::unpackRgb(static_cast<uint32_t>(color)); }

bool bindMark(sqlite3_stmt* stmt, core::MarkKey const& mark) {
    return sqlite3_bind_int64(stmt, 1, sqlInteger(mark.viewer.first)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 2, sqlInteger(mark.viewer.second)) == SQLITE_OK
        && sqlite3_bind_int(stmt, 3, static_cast<int>(mark.target.kind)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 4, sqlInteger(mark.target.first)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 5, sqlInteger(mark.target.second)) == SQLITE_OK;
}

bool bindAutoRuleKey(sqlite3_stmt* stmt, GlowPlayerKeyV1 viewer, std::string_view ruleKey) {
    return sqlite3_bind_int64(stmt, 1, sqlInteger(viewer.first)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 2, sqlInteger(viewer.second)) == SQLITE_OK
        && sqlite3_bind_text(
               stmt,
               3,
               ruleKey.data(),
               static_cast<int>(ruleKey.size()),
               SQLITE_TRANSIENT
           ) == SQLITE_OK;
}

bool bindTextCol(sqlite3_stmt* stmt, int col, std::string_view text) {
    return sqlite3_bind_text(
               stmt,
               col,
               text.empty() ? "" : text.data(),
               static_cast<int>(text.size()),
               SQLITE_TRANSIENT
           ) == SQLITE_OK;
}

bool isExpiredEntry(MarkStorage::MarkEntry const& entry, int64_t nowEpochMs) noexcept {
    return entry.expiresAtMs > 0 && entry.expiresAtMs <= nowEpochMs;
}

std::optional<GlowRgbV1> findBestMatchingTagRule(
    std::map<std::string, GlowRgbV1> const& rules,
    std::span<std::string const>            actorTags
) {
    if (rules.empty() || actorTags.empty()) return std::nullopt;
    std::string_view bestTag;
    GlowRgbV1        bestColor{};
    bool             matched = false;
    for (auto const& tag : actorTags) {
        if (matched && tag >= bestTag) continue;
        if (auto it = rules.find(tag); it != rules.end()) {
            bestTag   = it->first;
            bestColor = it->second;
            matched   = true;
        }
    }
    return matched ? std::optional{bestColor} : std::nullopt;
}

std::optional<GlowRgbV1> findBestMatchingAutoRule(
    std::span<MarkStorage::AutoRuleEntry const> rules,
    std::span<std::string const>                actorTags,
    std::string_view                            normalizedType,
    std::optional<double>                       distanceSq,
    std::optional<int>                          health,
    std::optional<int>                          maxHealth
) {
    for (auto const& entry : rules) {
        auto const& spec = entry.spec;
        if (!spec.tag.empty()) {
            if (std::ranges::find(actorTags, spec.tag) == actorTags.end()) continue;
        }
        if (!spec.entityType.empty()) {
            if (normalizedType.empty() || normalizedType != spec.entityType) continue;
        }
        if (spec.maxDistance > 0.0f) {
            if (!distanceSq || *distanceSq < 0.0) continue;
            const double limit = static_cast<double>(spec.maxDistance);
            if (*distanceSq > limit * limit) continue;
        }
        if (spec.maxHealthPct > 0u) {
            if (!health || !maxHealth || *maxHealth <= 0 || *health <= 0) continue;
            if (static_cast<int64_t>(*health) * 100LL
                > static_cast<int64_t>(*maxHealth) * static_cast<int64_t>(spec.maxHealthPct)) {
                continue;
            }
        }
        return entry.color;
    }
    return std::nullopt;
}

bool eraseActorSql(sqlite3* db, sqlite3_int64 actor) {
    auto stmt = prepare(db, "DELETE FROM marks WHERE target_kind=?1 AND target_a=?2 AND target_b=0");
    return stmt && sqlite3_bind_int(stmt.get(), 1, GLOW_TARGET_ACTOR) == SQLITE_OK
        && sqlite3_bind_int64(stmt.get(), 2, actor) == SQLITE_OK && sqlite3_step(stmt.get()) == SQLITE_DONE;
}

int readSchemaVersion(sqlite3* db) {
    auto version = prepare(db, "PRAGMA user_version");
    return version && sqlite3_step(version.get()) == SQLITE_ROW ? sqlite3_column_int(version.get(), 0) : -1;
}

bool tableExists(sqlite3* db, char const* name) {
    auto stmt = prepare(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1");
    return stmt && sqlite3_bind_text(stmt.get(), 1, name, -1, SQLITE_STATIC) == SQLITE_OK
        && sqlite3_step(stmt.get()) == SQLITE_ROW;
}

bool columnExists(sqlite3* db, char const* tableSql, std::string_view columnName) {
    auto stmt = prepare(db, tableSql);
    if (!stmt) return false;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        auto const* raw = reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(), 1));
        if (raw && std::string_view(raw) == columnName) return true;
    }
    return false;
}

bool needsSettingsLimitMigration(sqlite3* db) {
    auto stmt = prepare(db, "SELECT sql FROM sqlite_master WHERE type='table' AND name='settings'");
    if (!stmt || sqlite3_step(stmt.get()) != SQLITE_ROW) return false;
    auto const* text = reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(), 0));
    if (!text) return false;
    std::string_view ddl(text);
    return ddl.find("BETWEEN 1 AND 32") != std::string_view::npos;
}

void sortRuleBucket(std::vector<MarkStorage::AutoRuleEntry>& entries) {
    std::ranges::sort(entries, [](auto const& a, auto const& b) {
        const int sa = core::autoRuleSpecificity(a.spec);
        const int sb = core::autoRuleSpecificity(b.spec);
        if (sa != sb) return sa > sb;
        return a.ruleKey < b.ruleKey;
    });
}

void sortBlockRuleBucket(std::vector<MarkStorage::BlockAutoRuleEntry>& entries) {
    std::ranges::sort(entries, [](auto const& a, auto const& b) {
        if (a.spec.maxDistance != b.spec.maxDistance) return a.spec.maxDistance < b.spec.maxDistance;
        return a.ruleKey < b.ruleKey;
    });
}

std::optional<GlowRgbV1> findBestMatchingBlockAutoRule(
    std::span<MarkStorage::BlockAutoRuleEntry const> rules,
    std::string_view                                 normalizedType,
    double                                           distanceSq
) {
    if (normalizedType.empty() || distanceSq < 0.0) return std::nullopt;
    for (auto const& entry : rules) {
        if (entry.spec.blockType != normalizedType) continue;
        const double limit = static_cast<double>(entry.spec.maxDistance);
        if (distanceSq > limit * limit) continue;
        return entry.color;
    }
    return std::nullopt;
}

} // namespace

void MarkStorage::reset(std::filesystem::path const& worldFolder) {
    mDb.reset();
    mSettings = {};
    mFolder   = worldFolder;
    mRemovalJournal.reset(worldFolder);
    mColdRemovalJournal.reset(worldFolder);
    mNextAttempt = {};
    mMarksByViewer.clear();
    mAutoRulesByViewer.clear();
    mBlockMarksByViewer.clear();
    mBlockAutoRulesByViewer.clear();
    mBlockMarksByPos.clear();
    mNextExpiryMs      = 0;
    mNextBlockExpiryMs = 0;
    ++mRevision;
    ++mBlockRevision;
}

void MarkStorage::close(LogCallback const& log) {
    const bool coldStored = mColdRemovalJournal.flush(mDb.get(), eraseActorSql);
    if (!mRemovalJournal.flush(mDb.get(), eraseActorSql) || !coldStored) {
        if (log) log(false, "Glow could not durably record all entity removals before closing this world");
    }
    mDb.reset();
    mSettings = {};
    mFolder.clear();
    mRemovalJournal.reset();
    mColdRemovalJournal.reset();
    mNextAttempt = {};
    mMarksByViewer.clear();
    mAutoRulesByViewer.clear();
    mBlockMarksByViewer.clear();
    mBlockAutoRulesByViewer.clear();
    mBlockMarksByPos.clear();
    mNextExpiryMs      = 0;
    mNextBlockExpiryMs = 0;
    ++mRevision;
    ++mBlockRevision;
}

void MarkStorage::reloadBlockPosIndexLocked() {
    mBlockMarksByPos.clear();
    for (auto const& [viewer, blocks] : mBlockMarksByViewer) {
        for (auto const& [pos, entry] : blocks) {
            (void)entry;
            mBlockMarksByPos[pos].push_back(viewer);
        }
    }
}

void MarkStorage::recomputeNextExpiryLocked() noexcept {
    int64_t minExpiry = 0;
    for (auto const& [viewer, marks] : mMarksByViewer) {
        (void)viewer;
        for (auto const& [target, entry] : marks) {
            (void)target;
            if (entry.expiresAtMs > 0 && (minExpiry == 0 || entry.expiresAtMs < minExpiry)) {
                minExpiry = entry.expiresAtMs;
            }
        }
    }
    mNextExpiryMs = minExpiry;
}

void MarkStorage::recomputeNextBlockExpiryLocked() noexcept {
    int64_t minExpiry = 0;
    for (auto const& [viewer, blocks] : mBlockMarksByViewer) {
        (void)viewer;
        for (auto const& [pos, entry] : blocks) {
            (void)pos;
            if (entry.expiresAtMs > 0 && (minExpiry == 0 || entry.expiresAtMs < minExpiry)) {
                minExpiry = entry.expiresAtMs;
            }
        }
    }
    mNextBlockExpiryMs = minExpiry;
}

bool MarkStorage::reloadIndexFromDb() {
    auto stmt = prepare(
        mDb.get(),
        "SELECT viewer_a,viewer_b,target_kind,target_a,target_b,rgb,expires_at_ms FROM marks"
    );
    if (!stmt) return false;

    std::map<core::ViewerIdentity, ViewerMap> loaded;
    int                                       step{};
    while ((step = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        const core::ViewerIdentity viewer{
            std::bit_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 0)),
            std::bit_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 1))
        };
        const core::TargetIdentity target{
            static_cast<uint32_t>(sqlite3_column_int(stmt.get(), 2)),
            std::bit_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 3)),
            std::bit_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 4))
        };
        const int64_t expires = std::max<int64_t>(0, sqlite3_column_int64(stmt.get(), 6));
        loaded[viewer][target] = {unpackColorInt(sqlite3_column_int(stmt.get(), 5)), expires};
    }
    if (step != SQLITE_DONE) return false;

    auto ruleStmt = prepare(
        mDb.get(),
        "SELECT viewer_a,viewer_b,rule_key,tag,entity_type,max_distance,max_health_pct,rgb FROM auto_rules"
    );
    if (!ruleStmt) return false;

    std::map<core::ViewerIdentity, AutoRuleMap> loadedAutoRules;
    auto readTextCol = [&](int col) -> std::string {
        auto const* raw = reinterpret_cast<char const*>(sqlite3_column_text(ruleStmt.get(), col));
        const int   len = sqlite3_column_bytes(ruleStmt.get(), col);
        return (raw && len > 0) ? std::string(raw, static_cast<size_t>(len)) : std::string{};
    };
    while ((step = sqlite3_step(ruleStmt.get())) == SQLITE_ROW) {
        const core::ViewerIdentity viewer{
            std::bit_cast<uint64_t>(sqlite3_column_int64(ruleStmt.get(), 0)),
            std::bit_cast<uint64_t>(sqlite3_column_int64(ruleStmt.get(), 1))
        };
        std::string       ruleKey = readTextCol(2);
        core::AutoRuleSpec spec;
        spec.tag         = readTextCol(3);
        auto rawType     = readTextCol(4);
        if (!rawType.empty()) {
            const auto norm = core::normalizeEntityType(rawType);
            if (!norm) continue;
            spec.entityType = *norm;
        }
        spec.maxDistance = core::roundDistanceValue(static_cast<float>(sqlite3_column_double(ruleStmt.get(), 5)));
        const int hpInt  = sqlite3_column_int(ruleStmt.get(), 6);
        if (hpInt < 0 || hpInt > 100) continue;
        spec.maxHealthPct = static_cast<uint32_t>(hpInt);
        if (!core::isValidAutoRuleSpec(spec)) continue;
        const auto expectedKey = core::canonicalAutoRuleKey(spec);
        if (ruleKey.empty()) ruleKey = expectedKey;
        const auto color = unpackColorInt(sqlite3_column_int(ruleStmt.get(), 7));
        loadedAutoRules[viewer][ruleKey] = {ruleKey, std::move(spec), color};
    }
    if (step != SQLITE_DONE) return false;

    mMarksByViewer          = std::move(loaded);
    mAutoRulesByViewer      = std::move(loadedAutoRules);

    auto blockStmt = prepare(
        mDb.get(),
        "SELECT viewer_a,viewer_b,dimension,x,y,z,color,expires_at_ms FROM block_marks"
    );
    if (!blockStmt) return false;

    std::map<core::ViewerIdentity, BlockViewerMap> loadedBlockMarks;
    while ((step = sqlite3_step(blockStmt.get())) == SQLITE_ROW) {
        const core::ViewerIdentity viewer{
            std::bit_cast<uint64_t>(sqlite3_column_int64(blockStmt.get(), 0)),
            std::bit_cast<uint64_t>(sqlite3_column_int64(blockStmt.get(), 1))
        };
        const core::BlockCoordKey pos{
            sqlite3_column_int(blockStmt.get(), 2),
            sqlite3_column_int(blockStmt.get(), 3),
            sqlite3_column_int(blockStmt.get(), 4),
            sqlite3_column_int(blockStmt.get(), 5)
        };
        if (!core::isValidBlockCoord(pos)) continue;
        const int64_t expires = std::max<int64_t>(0, sqlite3_column_int64(blockStmt.get(), 7));
        loadedBlockMarks[viewer][pos] = {unpackColorInt(sqlite3_column_int(blockStmt.get(), 6)), expires};
    }
    if (step != SQLITE_DONE) return false;

    auto blockRuleStmt = prepare(
        mDb.get(),
        "SELECT viewer_a,viewer_b,rule_key,block_type,max_distance,color FROM block_auto_rules"
    );
    if (!blockRuleStmt) return false;

    std::map<core::ViewerIdentity, BlockAutoRuleMap> loadedBlockRules;
    auto readBlockRuleCol = [&](int col) -> std::string {
        auto const* raw = reinterpret_cast<char const*>(sqlite3_column_text(blockRuleStmt.get(), col));
        const int   len = sqlite3_column_bytes(blockRuleStmt.get(), col);
        return (raw && len > 0) ? std::string(raw, static_cast<size_t>(len)) : std::string{};
    };
    while ((step = sqlite3_step(blockRuleStmt.get())) == SQLITE_ROW) {
        const core::ViewerIdentity viewer{
            std::bit_cast<uint64_t>(sqlite3_column_int64(blockRuleStmt.get(), 0)),
            std::bit_cast<uint64_t>(sqlite3_column_int64(blockRuleStmt.get(), 1))
        };
        std::string             ruleKey = readBlockRuleCol(2);
        core::BlockAutoRuleSpec spec;
        const auto              norm = core::normalizeBlockType(readBlockRuleCol(3));
        if (!norm) continue;
        spec.blockType   = *norm;
        spec.maxDistance = core::roundDistanceValue(static_cast<float>(sqlite3_column_double(blockRuleStmt.get(), 4)));
        if (spec.maxDistance <= 0.0f) spec.maxDistance = core::kDefaultBlockRuleDistance;
        if (!core::isValidBlockAutoRuleSpec(spec)) continue;
        const auto expectedKey = core::canonicalBlockRuleKey(spec);
        if (ruleKey.empty()) ruleKey = expectedKey;
        const auto color = unpackColorInt(sqlite3_column_int(blockRuleStmt.get(), 5));
        loadedBlockRules[viewer][ruleKey] = {ruleKey, std::move(spec), color};
    }
    if (step != SQLITE_DONE) return false;

    mBlockMarksByViewer     = std::move(loadedBlockMarks);
    mBlockAutoRulesByViewer = std::move(loadedBlockRules);
    reloadBlockPosIndexLocked();
    recomputeNextExpiryLocked();
    recomputeNextBlockExpiryLocked();
    ++mRevision;
    ++mBlockRevision;
    return true;
}

void MarkStorage::retryRemovalsInternal() {
    auto      promoteCold   = [this](sqlite3*, sqlite3_int64 actor) { return mRemovalJournal.record(actor); };
    const int beforeChanges = mDb ? sqlite3_total_changes(mDb.get()) : 0;
    mColdRemovalJournal.retry(mDb.get(), promoteCold);
    mRemovalJournal.retry(mDb.get(), eraseActorSql);
    if (mDb && sqlite3_total_changes(mDb.get()) != beforeChanges) {
        reloadIndexFromDb();
    }
}

bool MarkStorage::ensureOpen(LogCallback const& log) {
    if (mDb) {
        retryRemovalsInternal();
        return true;
    }
    const auto now = std::chrono::steady_clock::now();
    if (mFolder.empty() || now < mNextAttempt) return false;
    mNextAttempt = now + std::chrono::seconds{1};

    auto promoteCold = [this](sqlite3*, sqlite3_int64 actor) { return mRemovalJournal.record(actor); };
    mColdRemovalJournal.retry(nullptr, promoteCold);

    std::error_code error;
    if (!std::filesystem::is_directory(mFolder, error)) return false;
    std::filesystem::create_directories(mFolder / "glow", error);
    if (error) return false;

    const auto file   = mFolder / "glow" / "state.sqlite3";
    sqlite3*   handle{};
    const auto status = sqlite3_open16(file.c_str(), &handle);
    Database   db{handle};
    if (status != SQLITE_OK) return false;

    const auto schema = readSchemaVersion(db.get());
    if (schema < 0) return false;
    if (schema > 5) {
        if (log) log(true, "Glow cannot use newer world mark schema " + std::to_string(schema));
        return false;
    }

    auto marker = prepare(db.get(), "SELECT 1 FROM sqlite_master WHERE type='table' AND name='glow_database_identity'");
    if (!marker) return false;
    const auto state = sqlite3_step(marker.get());
    marker.reset();
    if (state != SQLITE_ROW && state != SQLITE_DONE) return false;

    if (schema < 2 || state == SQLITE_DONE) {
        if (!exec(db.get(), "BEGIN IMMEDIATE")) return false;
        const auto currentSchema = readSchemaVersion(db.get());
        if (currentSchema < 0 || currentSchema > 5) return false;
        if (!exec(
                db.get(),
                "CREATE TABLE IF NOT EXISTS marks ("
                "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL, target_kind INTEGER NOT NULL,"
                "target_a INTEGER NOT NULL, target_b INTEGER NOT NULL, "
                "rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
                "expires_at_ms INTEGER NOT NULL DEFAULT 0,"
                "PRIMARY KEY(viewer_a, viewer_b, target_kind, target_a, target_b)) WITHOUT ROWID;"
                "CREATE INDEX IF NOT EXISTS marks_by_target ON marks(target_kind,target_a,target_b);"
                "CREATE TABLE IF NOT EXISTS settings ("
                "id INTEGER PRIMARY KEY CHECK(id=1),"
                "dark_edge INTEGER NOT NULL CHECK(dark_edge IN (0,1)),"
                "halo INTEGER NOT NULL CHECK(halo IN (0,1)),"
                "max_targets INTEGER NOT NULL CHECK(max_targets BETWEEN 1 AND 254),"
                "block_merge INTEGER NOT NULL DEFAULT 1 CHECK(block_merge IN (0,1)),"
                "block_clear_on_break INTEGER NOT NULL DEFAULT 1 CHECK(block_clear_on_break IN (0,1)));"
                "INSERT OR IGNORE INTO settings VALUES (1,1,0,32,1,1);"
                "CREATE TABLE IF NOT EXISTS auto_rules ("
                "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                "rule_key TEXT NOT NULL CHECK(length(rule_key) BETWEEN 1 AND 256),"
                "tag TEXT NOT NULL DEFAULT '',"
                "entity_type TEXT NOT NULL DEFAULT '',"
                "max_distance REAL NOT NULL DEFAULT 0.0,"
                "max_health_pct INTEGER NOT NULL DEFAULT 0 CHECK(max_health_pct BETWEEN 0 AND 100),"
                "rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
                "PRIMARY KEY(viewer_a, viewer_b, rule_key)) WITHOUT ROWID;"
                "CREATE TABLE IF NOT EXISTS block_marks ("
                "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                "dimension INTEGER NOT NULL, x INTEGER NOT NULL, y INTEGER NOT NULL, z INTEGER NOT NULL,"
                "color INTEGER NOT NULL CHECK(color BETWEEN 0 AND 16777215),"
                "expires_at_ms INTEGER NOT NULL DEFAULT 0,"
                "PRIMARY KEY(viewer_a, viewer_b, dimension, x, y, z)) WITHOUT ROWID;"
                "CREATE INDEX IF NOT EXISTS block_marks_by_pos ON block_marks(dimension, x, y, z);"
                "CREATE TABLE IF NOT EXISTS block_auto_rules ("
                "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                "rule_key TEXT NOT NULL CHECK(length(rule_key) BETWEEN 1 AND 256),"
                "block_type TEXT NOT NULL,"
                "max_distance REAL NOT NULL,"
                "color INTEGER NOT NULL CHECK(color BETWEEN 0 AND 16777215),"
                "PRIMARY KEY(viewer_a, viewer_b, rule_key)) WITHOUT ROWID;"
                "CREATE TABLE IF NOT EXISTS glow_database_identity("
                "singleton INTEGER PRIMARY KEY CHECK(singleton=1),part_a INTEGER NOT NULL,part_b INTEGER NOT NULL);"
                "INSERT INTO glow_database_identity SELECT 1,random(),random() "
                "WHERE NOT EXISTS(SELECT 1 FROM glow_database_identity);"
                "PRAGMA user_version=5; COMMIT;"
            )) {
            exec(db.get(), "ROLLBACK");
            if (log) log(true, "Glow could not open its world mark database");
            return false;
        }
    } else {
        if (needsSettingsLimitMigration(db.get())) {
            if (exec(db.get(), "BEGIN IMMEDIATE")) {
                if (!exec(
                        db.get(),
                        "CREATE TABLE settings_new ("
                        "id INTEGER PRIMARY KEY CHECK(id=1),"
                        "dark_edge INTEGER NOT NULL CHECK(dark_edge IN (0,1)),"
                        "halo INTEGER NOT NULL CHECK(halo IN (0,1)),"
                        "max_targets INTEGER NOT NULL CHECK(max_targets BETWEEN 1 AND 254));"
                        "INSERT INTO settings_new SELECT id,dark_edge,halo,max_targets FROM settings;"
                        "DROP TABLE settings;"
                        "ALTER TABLE settings_new RENAME TO settings;"
                        "COMMIT;"
                    )) {
                    exec(db.get(), "ROLLBACK");
                }
            }
        }
        if (schema < 4) {
            if (!exec(db.get(), "BEGIN IMMEDIATE")) return false;
            bool ok = true;
            if (!columnExists(db.get(), "PRAGMA table_info(marks)", "expires_at_ms")) {
                ok = exec(db.get(), "ALTER TABLE marks ADD COLUMN expires_at_ms INTEGER NOT NULL DEFAULT 0;");
            }
            if (ok) {
                ok = exec(
                    db.get(),
                    "CREATE TABLE IF NOT EXISTS auto_rules ("
                    "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                    "rule_key TEXT NOT NULL CHECK(length(rule_key) BETWEEN 1 AND 256),"
                    "tag TEXT NOT NULL DEFAULT '',"
                    "entity_type TEXT NOT NULL DEFAULT '',"
                    "max_distance REAL NOT NULL DEFAULT 0.0,"
                    "max_health_pct INTEGER NOT NULL DEFAULT 0 CHECK(max_health_pct BETWEEN 0 AND 100),"
                    "rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
                    "PRIMARY KEY(viewer_a, viewer_b, rule_key)) WITHOUT ROWID;"
                );
            }
            if (ok && tableExists(db.get(), "tag_rules")) {
                ok = exec(
                    db.get(),
                    "INSERT OR IGNORE INTO auto_rules "
                    "(viewer_a, viewer_b, rule_key, tag, entity_type, max_distance, max_health_pct, rgb) "
                    "SELECT viewer_a, viewer_b, tag, tag, '', 0.0, 0, rgb FROM tag_rules;"
                    "DROP TABLE tag_rules;"
                );
            }
            if (ok) ok = exec(db.get(), "PRAGMA user_version=4; COMMIT;");
            if (!ok) {
                exec(db.get(), "ROLLBACK");
                if (log) log(true, "Glow could not migrate its world mark database to schema v4");
                return false;
            }
        }
        if (schema < 5) {
            if (!exec(db.get(), "BEGIN IMMEDIATE")) return false;
            bool ok = true;
            if (!columnExists(db.get(), "PRAGMA table_info(settings)", "block_merge")) {
                ok = exec(
                    db.get(),
                    "ALTER TABLE settings ADD COLUMN block_merge INTEGER NOT NULL DEFAULT 1 "
                    "CHECK(block_merge IN (0,1));"
                );
            }
            if (ok && !columnExists(db.get(), "PRAGMA table_info(settings)", "block_clear_on_break")) {
                ok = exec(
                    db.get(),
                    "ALTER TABLE settings ADD COLUMN block_clear_on_break INTEGER NOT NULL DEFAULT 1 "
                    "CHECK(block_clear_on_break IN (0,1));"
                );
            }
            if (ok) {
                ok = exec(
                    db.get(),
                    "CREATE TABLE IF NOT EXISTS block_marks ("
                    "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                    "dimension INTEGER NOT NULL, x INTEGER NOT NULL, y INTEGER NOT NULL, z INTEGER NOT NULL,"
                    "color INTEGER NOT NULL CHECK(color BETWEEN 0 AND 16777215),"
                    "expires_at_ms INTEGER NOT NULL DEFAULT 0,"
                    "PRIMARY KEY(viewer_a, viewer_b, dimension, x, y, z)) WITHOUT ROWID;"
                    "CREATE INDEX IF NOT EXISTS block_marks_by_pos ON block_marks(dimension, x, y, z);"
                    "CREATE TABLE IF NOT EXISTS block_auto_rules ("
                    "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                    "rule_key TEXT NOT NULL CHECK(length(rule_key) BETWEEN 1 AND 256),"
                    "block_type TEXT NOT NULL,"
                    "max_distance REAL NOT NULL,"
                    "color INTEGER NOT NULL CHECK(color BETWEEN 0 AND 16777215),"
                    "PRIMARY KEY(viewer_a, viewer_b, rule_key)) WITHOUT ROWID;"
                    "PRAGMA user_version=5; COMMIT;"
                );
            }
            if (!ok) {
                exec(db.get(), "ROLLBACK");
                if (log) log(true, "Glow could not migrate its world mark database to schema v5");
                return false;
            }
        }
    }

    auto settingsStmt = prepare(
        db.get(),
        "SELECT dark_edge,halo,max_targets,block_merge,block_clear_on_break FROM settings WHERE id=1"
    );
    if (!settingsStmt || sqlite3_step(settingsStmt.get()) != SQLITE_ROW) return false;
    const auto                  loadedMax = static_cast<uint32_t>(sqlite3_column_int(settingsStmt.get(), 2));
    const core::OutlineSettings loadedSettings{
        sqlite3_column_int(settingsStmt.get(), 0) != 0,
        sqlite3_column_int(settingsStmt.get(), 1) != 0,
        std::clamp(loadedMax, core::kMinMaxTargets, core::kMaxMaxTargets),
        sqlite3_column_int(settingsStmt.get(), 3) != 0,
        sqlite3_column_int(settingsStmt.get(), 4) != 0
    };
    settingsStmt.reset();

    auto identity = prepare(db.get(), "SELECT part_a,part_b FROM glow_database_identity WHERE singleton=1");
    if (!identity || sqlite3_step(identity.get()) != SQLITE_ROW
        || sqlite3_column_type(identity.get(), 0) != SQLITE_INTEGER
        || sqlite3_column_type(identity.get(), 1) != SQLITE_INTEGER) {
        return false;
    }
    const auto partA = sqlite3_column_int64(identity.get(), 0);
    const auto partB = sqlite3_column_int64(identity.get(), 1);
    identity.reset();

    mRemovalJournal.identify(partA, partB);
    mColdRemovalJournal.identify(partA, partB);
    mDb       = std::move(db);
    mSettings = loadedSettings;

    // Drain pending removal journals before building the initial in-memory index.
    mColdRemovalJournal.retry(mDb.get(), promoteCold);
    mRemovalJournal.retry(mDb.get(), eraseActorSql);

    if (!reloadIndexFromDb()) {
        mDb.reset();
        mMarksByViewer.clear();
        mAutoRulesByViewer.clear();
        mBlockMarksByViewer.clear();
        mBlockAutoRulesByViewer.clear();
        mBlockMarksByPos.clear();
        mNextExpiryMs      = 0;
        mNextBlockExpiryMs = 0;
        return false;
    }
    return true;
}

void MarkStorage::retryPendingRemovals() {
    if (mDb) retryRemovalsInternal();
}

uint32_t MarkStorage::mutateMarks(
    std::span<core::MarkKey const> rows,
    std::optional<GlowRgbV1>       color,
    size_t*                        changed,
    int64_t                        expiresAtMs
) {
    if (expiresAtMs < 0 || !std::ranges::all_of(rows, core::isValidMarkKey)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db  = mDb.get();
    char const* sql = color
                        ? "INSERT INTO marks (viewer_a,viewer_b,target_kind,target_a,target_b,rgb,expires_at_ms) "
                          "VALUES (?1,?2,?3,?4,?5,?6,?7) "
                          "ON CONFLICT DO UPDATE SET rgb=excluded.rgb, expires_at_ms=excluded.expires_at_ms "
                          "WHERE rgb<>excluded.rgb OR expires_at_ms<>excluded.expires_at_ms"
                        : "DELETE FROM marks WHERE viewer_a=?1 AND viewer_b=?2 "
                          "AND target_kind=?3 AND target_a=?4 AND target_b=?5";
    auto stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    for (auto const& mark : rows) {
        if (!bindMark(stmt.get(), mark)
            || (color
                && (sqlite3_bind_int(stmt.get(), 6, packColorInt(*color)) != SQLITE_OK
                    || sqlite3_bind_int64(stmt.get(), 7, expiresAtMs) != SQLITE_OK))
            || sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count += static_cast<size_t>(sqlite3_changes(db));
        sqlite3_reset(stmt.get());
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    // Update authoritative in-memory index ONLY after COMMIT succeeds.
    if (count > 0) {
        for (auto const& mark : rows) {
            const auto viewerKey = core::viewerIdentity(mark.viewer);
            const auto targetKey = core::targetIdentity(mark.target);
            if (color) {
                mMarksByViewer[viewerKey][targetKey] = {*color, expiresAtMs};
            } else if (auto vIt = mMarksByViewer.find(viewerKey); vIt != mMarksByViewer.end()) {
                vIt->second.erase(targetKey);
                if (vIt->second.empty()) mMarksByViewer.erase(vIt);
            }
        }
        recomputeNextExpiryLocked();
        ++mRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::readMark(
    GlowPlayerKeyV1 viewer,
    GlowTargetKeyV1 target,
    GlowRgbV1*      output,
    int64_t         nowEpochMs
) const {
    const core::MarkKey mark{viewer, target};
    if (!output || !core::isValidMarkKey(mark)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    const auto vIt = mMarksByViewer.find(core::viewerIdentity(viewer));
    if (vIt == mMarksByViewer.end()) return GLOW_NOT_FOUND;
    const auto tIt = vIt->second.find(core::targetIdentity(target));
    if (tIt == vIt->second.end() || isExpiredEntry(tIt->second, nowEpochMs)) return GLOW_NOT_FOUND;
    *output = tIt->second.color;
    return GLOW_OK;
}

uint32_t MarkStorage::readMarkInfo(
    GlowPlayerKeyV1 viewer,
    GlowTargetKeyV1 target,
    GlowMarkInfoV1* output,
    int64_t         nowEpochMs
) const {
    const core::MarkKey mark{viewer, target};
    if (!output || !core::isValidMarkKey(mark)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    const auto vIt = mMarksByViewer.find(core::viewerIdentity(viewer));
    if (vIt == mMarksByViewer.end()) return GLOW_NOT_FOUND;
    const auto tIt = vIt->second.find(core::targetIdentity(target));
    if (tIt == vIt->second.end() || isExpiredEntry(tIt->second, nowEpochMs)) return GLOW_NOT_FOUND;

    std::memset(output, 0, sizeof(*output));
    output->color = tIt->second.color;
    output->remaining_ms =
        tIt->second.expiresAtMs > 0 ? static_cast<uint64_t>(tIt->second.expiresAtMs - nowEpochMs) : 0ull;
    return GLOW_OK;
}

size_t MarkStorage::purgeExpiredMarks(int64_t nowEpochMs) {
    if (!mDb || mNextExpiryMs == 0 || nowEpochMs < mNextExpiryMs) return 0;

    auto stmt = prepare(mDb.get(), "DELETE FROM marks WHERE expires_at_ms>0 AND expires_at_ms<=?1");
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, nowEpochMs) != SQLITE_OK
        || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return 0;
    }
    const size_t sqlChanged = static_cast<size_t>(sqlite3_changes(mDb.get()));

    size_t erased = 0;
    for (auto vIt = mMarksByViewer.begin(); vIt != mMarksByViewer.end();) {
        erased += std::erase_if(vIt->second, [&](auto const& pair) {
            return isExpiredEntry(pair.second, nowEpochMs);
        });
        if (vIt->second.empty()) vIt = mMarksByViewer.erase(vIt);
        else ++vIt;
    }
    recomputeNextExpiryLocked();
    if (erased > 0 || sqlChanged > 0) ++mRevision;
    return erased;
}

std::optional<std::vector<core::StoredMark>> MarkStorage::loadViewerMarks(
    GlowPlayerKeyV1 viewer,
    int64_t         nowEpochMs
) const {
    if (!mDb) return std::nullopt;
    std::vector<core::StoredMark> rows;
    if (const auto vIt = mMarksByViewer.find(core::viewerIdentity(viewer)); vIt != mMarksByViewer.end()) {
        rows.reserve(vIt->second.size());
        for (auto const& [targetId, entry] : vIt->second) {
            if (isExpiredEntry(entry, nowEpochMs)) continue;
            auto const [kind, first, second] = targetId;
            rows.push_back({{kind, 0, first, second}, entry.color, entry.expiresAtMs});
        }
    }
    return rows;
}

uint32_t MarkStorage::mutateAutoRules(
    std::span<core::AutoRuleKey const> rows,
    std::optional<GlowRgbV1>           color,
    size_t*                            changed
) {
    if (!std::ranges::all_of(rows, core::isValidAutoRuleKey)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db  = mDb.get();
    char const* sql = color
                        ? "INSERT INTO auto_rules "
                          "(viewer_a,viewer_b,rule_key,tag,entity_type,max_distance,max_health_pct,rgb) "
                          "VALUES (?1,?2,?3,?4,?5,?6,?7,?8) "
                          "ON CONFLICT DO UPDATE SET "
                          "tag=excluded.tag,entity_type=excluded.entity_type,"
                          "max_distance=excluded.max_distance,max_health_pct=excluded.max_health_pct,"
                          "rgb=excluded.rgb "
                          "WHERE rgb<>excluded.rgb"
                        : "DELETE FROM auto_rules WHERE viewer_a=?1 AND viewer_b=?2 AND rule_key=?3";
    auto stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    std::vector<std::string> keys;
    keys.reserve(rows.size());
    size_t count = 0;
    for (auto const& rule : rows) {
        const auto ruleKey = core::canonicalAutoRuleKey(rule.spec);
        bool       ok      = bindAutoRuleKey(stmt.get(), rule.viewer, ruleKey);
        if (ok && color) {
            ok = bindTextCol(stmt.get(), 4, rule.spec.tag)
              && bindTextCol(stmt.get(), 5, rule.spec.entityType)
              && sqlite3_bind_double(stmt.get(), 6, static_cast<double>(core::roundDistanceValue(rule.spec.maxDistance)))
                     == SQLITE_OK
              && sqlite3_bind_int(stmt.get(), 7, static_cast<int>(rule.spec.maxHealthPct)) == SQLITE_OK
              && sqlite3_bind_int(stmt.get(), 8, packColorInt(*color)) == SQLITE_OK;
        }
        if (!ok || sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count += static_cast<size_t>(sqlite3_changes(db));
        keys.push_back(ruleKey);
        sqlite3_reset(stmt.get());
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto  viewerKey = core::viewerIdentity(rows[i].viewer);
            auto const& ruleKey   = keys[i];
            if (color) {
                auto normalizedSpec        = rows[i].spec;
                normalizedSpec.maxDistance = core::roundDistanceValue(normalizedSpec.maxDistance);
                mAutoRulesByViewer[viewerKey][ruleKey] = {ruleKey, std::move(normalizedSpec), *color};
            } else if (auto vIt = mAutoRulesByViewer.find(viewerKey); vIt != mAutoRulesByViewer.end()) {
                vIt->second.erase(ruleKey);
                if (vIt->second.empty()) mAutoRulesByViewer.erase(vIt);
            }
        }
        ++mRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::clearAutoRulesByType(
    std::optional<GlowPlayerKeyV1> viewer,
    std::string_view               normalizedType,
    size_t*                        changed
) {
    if (normalizedType.empty()) return GLOW_INVALID_ARGUMENT;
    if (viewer && !core::isWildcardPlayerKey(*viewer) && !core::isValidPlayerKey(*viewer)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db = mDb.get();
    char const* sql = viewer
                        ? "DELETE FROM auto_rules WHERE viewer_a=?1 AND viewer_b=?2 AND entity_type=?3"
                        : "DELETE FROM auto_rules WHERE entity_type=?1";
    auto        stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    bool ok = false;
    if (viewer) {
        ok = sqlite3_bind_int64(stmt.get(), 1, sqlInteger(viewer->first)) == SQLITE_OK
          && sqlite3_bind_int64(stmt.get(), 2, sqlInteger(viewer->second)) == SQLITE_OK
          && bindTextCol(stmt.get(), 3, normalizedType);
    } else {
        ok = bindTextCol(stmt.get(), 1, normalizedType);
    }
    if (!ok || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        stmt.reset();
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }
    const size_t count = static_cast<size_t>(sqlite3_changes(db));
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        if (viewer) {
            if (auto vIt = mAutoRulesByViewer.find(core::viewerIdentity(*viewer)); vIt != mAutoRulesByViewer.end()) {
                std::erase_if(vIt->second, [&](auto const& pair) { return pair.second.spec.entityType == normalizedType; });
                if (vIt->second.empty()) mAutoRulesByViewer.erase(vIt);
            }
        } else {
            for (auto vIt = mAutoRulesByViewer.begin(); vIt != mAutoRulesByViewer.end();) {
                std::erase_if(vIt->second, [&](auto const& pair) { return pair.second.spec.entityType == normalizedType; });
                if (vIt->second.empty()) vIt = mAutoRulesByViewer.erase(vIt);
                else ++vIt;
            }
        }
        ++mRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::clearAllAutoRules(
    std::span<GlowPlayerKeyV1 const> viewers,
    size_t*                          changed
) {
    if (!std::ranges::all_of(viewers, [](GlowPlayerKeyV1 v) {
            return core::isWildcardPlayerKey(v) || core::isValidPlayerKey(v);
        })) {
        return GLOW_INVALID_ARGUMENT;
    }
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db   = mDb.get();
    char const* sql  = viewers.empty() ? "DELETE FROM auto_rules" : "DELETE FROM auto_rules WHERE viewer_a=?1 AND viewer_b=?2";
    auto        stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    if (viewers.empty()) {
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count = static_cast<size_t>(sqlite3_changes(db));
    } else {
        for (auto const& viewer : viewers) {
            if (sqlite3_bind_int64(stmt.get(), 1, sqlInteger(viewer.first)) != SQLITE_OK
                || sqlite3_bind_int64(stmt.get(), 2, sqlInteger(viewer.second)) != SQLITE_OK
                || sqlite3_step(stmt.get()) != SQLITE_DONE) {
                stmt.reset();
                exec(db, "ROLLBACK");
                return GLOW_STORAGE_ERROR;
            }
            count += static_cast<size_t>(sqlite3_changes(db));
            sqlite3_reset(stmt.get());
        }
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        if (viewers.empty()) {
            mAutoRulesByViewer.clear();
        } else {
            for (auto const& viewer : viewers) {
                mAutoRulesByViewer.erase(core::viewerIdentity(viewer));
            }
        }
        ++mRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::mutateTagRules(
    std::span<core::TagRuleKey const> rows,
    std::optional<GlowRgbV1>          color,
    size_t*                           changed
) {
    if (!std::ranges::all_of(rows, core::isValidTagRuleKey)) return GLOW_INVALID_ARGUMENT;
    std::vector<core::AutoRuleKey> adapted;
    adapted.reserve(rows.size());
    for (auto const& row : rows) {
        core::AutoRuleSpec spec;
        spec.tag = row.tag;
        adapted.push_back({row.viewer, std::move(spec)});
    }
    return mutateAutoRules(adapted, color, changed);
}

std::optional<std::vector<core::StoredAutoRule>> MarkStorage::loadAllAutoRules() const {
    if (!mDb) return std::nullopt;
    std::vector<core::StoredAutoRule> rows;
    for (auto const& [viewer, rules] : mAutoRulesByViewer) {
        for (auto const& [key, entry] : rules) {
            (void)key;
            rows.push_back({{viewer.first, viewer.second}, entry.ruleKey, entry.spec, entry.color});
        }
    }
    return rows;
}

std::optional<std::vector<core::StoredTagRule>> MarkStorage::loadAllTagRules() const {
    if (!mDb) return std::nullopt;
    std::vector<core::StoredTagRule> rows;
    for (auto const& [viewer, rules] : mAutoRulesByViewer) {
        for (auto const& [key, entry] : rules) {
            if (!entry.spec.tag.empty() && entry.spec.entityType.empty() && entry.spec.maxDistance <= 0.0f
                && entry.spec.maxHealthPct == 0u) {
                rows.push_back({{viewer.first, viewer.second}, key, entry.color});
            }
        }
    }
    return rows;
}

MarkStorage::AutoRuleSnapshot MarkStorage::snapshotAutoRules(GlowPlayerKeyV1 viewer) const {
    AutoRuleSnapshot snapshot;
    if (!mDb || mAutoRulesByViewer.empty()) return snapshot;

    auto collectBucket = [&](AutoRuleMap const& src, std::vector<AutoRuleEntry>& dst) {
        dst.reserve(src.size());
        for (auto const& [key, entry] : src) {
            (void)key;
            if (!entry.spec.entityType.empty() || entry.spec.maxDistance > 0.0f || entry.spec.maxHealthPct > 0u
                || entry.spec.tag.empty()) {
                snapshot.onlyTagRules = false;
            }
            if (entry.spec.maxHealthPct > 0u) snapshot.needsHealth = true;
            dst.push_back(entry);
        }
        sortRuleBucket(dst);
    };

    if (core::isValidPlayerKey(viewer)) {
        if (auto vIt = mAutoRulesByViewer.find(core::viewerIdentity(viewer)); vIt != mAutoRulesByViewer.end()) {
            collectBucket(vIt->second, snapshot.viewerRules);
        }
    }
    if (auto gIt = mAutoRulesByViewer.find(core::ViewerIdentity{0, 0}); gIt != mAutoRulesByViewer.end()) {
        collectBucket(gIt->second, snapshot.globalRules);
    }
    return snapshot;
}

MarkStorage::TagRuleSnapshot MarkStorage::snapshotTagRules(GlowPlayerKeyV1 viewer) const {
    TagRuleSnapshot snapshot;
    if (!mDb || mAutoRulesByViewer.empty()) return snapshot;
    auto extractTagRules = [](AutoRuleMap const& src, std::map<std::string, GlowRgbV1>& dst) {
        for (auto const& [key, entry] : src) {
            if (!entry.spec.tag.empty() && entry.spec.entityType.empty() && entry.spec.maxDistance <= 0.0f
                && entry.spec.maxHealthPct == 0u) {
                dst.emplace(key, entry.color);
            }
        }
    };
    if (core::isValidPlayerKey(viewer)) {
        if (auto vIt = mAutoRulesByViewer.find(core::viewerIdentity(viewer)); vIt != mAutoRulesByViewer.end()) {
            extractTagRules(vIt->second, snapshot.viewerRules);
        }
    }
    if (auto gIt = mAutoRulesByViewer.find(core::ViewerIdentity{0, 0}); gIt != mAutoRulesByViewer.end()) {
        extractTagRules(gIt->second, snapshot.globalRules);
    }
    return snapshot;
}

std::optional<GlowRgbV1> MarkStorage::matchAutoRuleSnapshot(
    AutoRuleSnapshot const&      snapshot,
    std::span<std::string const> actorTags,
    std::string_view             actorTypeName,
    std::optional<double>        distanceSq,
    std::optional<int>           health,
    std::optional<int>           maxHealth
) {
    if (snapshot.empty()) return std::nullopt;
    std::string normalizedType;
    if (!actorTypeName.empty()) {
        if (const auto norm = core::normalizeEntityType(actorTypeName)) normalizedType = *norm;
    }
    if (auto hit = findBestMatchingAutoRule(snapshot.viewerRules, actorTags, normalizedType, distanceSq, health, maxHealth)) {
        return hit;
    }
    return findBestMatchingAutoRule(snapshot.globalRules, actorTags, normalizedType, distanceSq, health, maxHealth);
}

std::optional<GlowRgbV1> MarkStorage::matchTagRule(
    GlowPlayerKeyV1              viewer,
    std::span<std::string const> actorTags
) const {
    return matchTagRuleSnapshot(snapshotTagRules(viewer), actorTags);
}

std::optional<GlowRgbV1> MarkStorage::matchTagRuleSnapshot(
    TagRuleSnapshot const&       snapshot,
    std::span<std::string const> actorTags
) {
    if (auto hit = findBestMatchingTagRule(snapshot.viewerRules, actorTags)) return hit;
    return findBestMatchingTagRule(snapshot.globalRules, actorTags);
}

bool MarkStorage::updateSettings(core::OutlineSettings updated) {
    if (!mDb) return false;
    if (updated == mSettings) return true;
    auto statement = prepare(
        mDb.get(),
        "UPDATE settings SET dark_edge=?1,halo=?2,max_targets=?3,block_merge=?4,block_clear_on_break=?5 WHERE id=1"
    );
    if (!statement || sqlite3_bind_int(statement.get(), 1, updated.darkEdge) != SQLITE_OK
        || sqlite3_bind_int(statement.get(), 2, updated.halo) != SQLITE_OK
        || sqlite3_bind_int(statement.get(), 3, static_cast<int>(updated.maxTargets)) != SQLITE_OK
        || sqlite3_bind_int(statement.get(), 4, updated.blockMerge) != SQLITE_OK
        || sqlite3_bind_int(statement.get(), 5, updated.blockClearOnBreak) != SQLITE_OK
        || sqlite3_step(statement.get()) != SQLITE_DONE) {
        return false;
    }
    mSettings = updated;
    ++mRevision;
    ++mBlockRevision;
    return true;
}

uint32_t MarkStorage::mutateBlockMarks(
    std::span<core::BlockMarkKey const> rows,
    std::optional<GlowRgbV1>            color,
    size_t*                             changed,
    int64_t                             expiresAtMs
) {
    if (expiresAtMs < 0 || !std::ranges::all_of(rows, core::isValidBlockMarkKey)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db  = mDb.get();
    char const* sql = color
                        ? "INSERT INTO block_marks (viewer_a,viewer_b,dimension,x,y,z,color,expires_at_ms) "
                          "VALUES (?1,?2,?3,?4,?5,?6,?7,?8) "
                          "ON CONFLICT DO UPDATE SET color=excluded.color, expires_at_ms=excluded.expires_at_ms "
                          "WHERE color<>excluded.color OR expires_at_ms<>excluded.expires_at_ms"
                        : "DELETE FROM block_marks WHERE viewer_a=?1 AND viewer_b=?2 "
                          "AND dimension=?3 AND x=?4 AND y=?5 AND z=?6";
    auto stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    for (auto const& mark : rows) {
        bool ok = sqlite3_bind_int64(stmt.get(), 1, sqlInteger(mark.viewer.first)) == SQLITE_OK
               && sqlite3_bind_int64(stmt.get(), 2, sqlInteger(mark.viewer.second)) == SQLITE_OK
               && sqlite3_bind_int(stmt.get(), 3, mark.pos.dimension) == SQLITE_OK
               && sqlite3_bind_int(stmt.get(), 4, mark.pos.x) == SQLITE_OK
               && sqlite3_bind_int(stmt.get(), 5, mark.pos.y) == SQLITE_OK
               && sqlite3_bind_int(stmt.get(), 6, mark.pos.z) == SQLITE_OK;
        if (ok && color) {
            ok = sqlite3_bind_int(stmt.get(), 7, packColorInt(*color)) == SQLITE_OK
              && sqlite3_bind_int64(stmt.get(), 8, expiresAtMs) == SQLITE_OK;
        }
        if (!ok || sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count += static_cast<size_t>(sqlite3_changes(db));
        sqlite3_reset(stmt.get());
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        for (auto const& mark : rows) {
            const auto viewerKey = core::viewerIdentity(mark.viewer);
            if (color) {
                auto& viewerMap = mBlockMarksByViewer[viewerKey];
                const bool isNew = !viewerMap.contains(mark.pos);
                viewerMap[mark.pos] = {*color, expiresAtMs};
                if (isNew) {
                    auto& posVec = mBlockMarksByPos[mark.pos];
                    if (std::ranges::find(posVec, viewerKey) == posVec.end()) posVec.push_back(viewerKey);
                }
            } else if (auto vIt = mBlockMarksByViewer.find(viewerKey); vIt != mBlockMarksByViewer.end()) {
                if (vIt->second.erase(mark.pos) != 0) {
                    if (auto pIt = mBlockMarksByPos.find(mark.pos); pIt != mBlockMarksByPos.end()) {
                        std::erase(pIt->second, viewerKey);
                        if (pIt->second.empty()) mBlockMarksByPos.erase(pIt);
                    }
                }
                if (vIt->second.empty()) mBlockMarksByViewer.erase(vIt);
            }
        }
        recomputeNextBlockExpiryLocked();
        ++mBlockRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::clearBlockMarksAtPos(core::BlockCoordKey const& pos, size_t* changed) {
    if (!core::isValidBlockCoord(pos)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    if (!mBlockMarksByPos.contains(pos)) {
        if (changed) *changed = 0;
        return GLOW_OK;
    }

    auto stmt = prepare(mDb.get(), "DELETE FROM block_marks WHERE dimension=?1 AND x=?2 AND y=?3 AND z=?4");
    if (!stmt || !exec(mDb.get(), "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;
    if (sqlite3_bind_int(stmt.get(), 1, pos.dimension) != SQLITE_OK
        || sqlite3_bind_int(stmt.get(), 2, pos.x) != SQLITE_OK
        || sqlite3_bind_int(stmt.get(), 3, pos.y) != SQLITE_OK
        || sqlite3_bind_int(stmt.get(), 4, pos.z) != SQLITE_OK
        || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        stmt.reset();
        exec(mDb.get(), "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }
    const size_t count = static_cast<size_t>(sqlite3_changes(mDb.get()));
    stmt.reset();
    if (!exec(mDb.get(), "COMMIT")) {
        exec(mDb.get(), "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (auto pIt = mBlockMarksByPos.find(pos); pIt != mBlockMarksByPos.end()) {
        for (auto const& viewerKey : pIt->second) {
            if (auto vIt = mBlockMarksByViewer.find(viewerKey); vIt != mBlockMarksByViewer.end()) {
                vIt->second.erase(pos);
                if (vIt->second.empty()) mBlockMarksByViewer.erase(vIt);
            }
        }
        mBlockMarksByPos.erase(pIt);
    }
    if (count > 0) {
        recomputeNextBlockExpiryLocked();
        ++mBlockRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::clearBlockMarksInArea(
    std::span<GlowPlayerKeyV1 const> viewers,
    core::BlockCoordKey const&       minPos,
    core::BlockCoordKey const&       maxPos,
    size_t*                          changed
) {
    if (minPos.dimension != maxPos.dimension || minPos.x > maxPos.x || minPos.y > maxPos.y || minPos.z > maxPos.z
        || !core::isValidBlockCoord(minPos) || !core::isValidBlockCoord(maxPos)
        || !std::ranges::all_of(viewers, core::isValidPlayerKey)) {
        return GLOW_INVALID_ARGUMENT;
    }
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db  = mDb.get();
    char const* sql = viewers.empty()
                        ? "DELETE FROM block_marks WHERE dimension=?1 AND x BETWEEN ?2 AND ?3 AND y BETWEEN ?4 AND ?5 AND z BETWEEN ?6 AND ?7"
                        : "DELETE FROM block_marks WHERE viewer_a=?1 AND viewer_b=?2 AND dimension=?3 "
                          "AND x BETWEEN ?4 AND ?5 AND y BETWEEN ?6 AND ?7 AND z BETWEEN ?8 AND ?9";
    auto stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    if (viewers.empty()) {
        if (sqlite3_bind_int(stmt.get(), 1, minPos.dimension) != SQLITE_OK
            || sqlite3_bind_int(stmt.get(), 2, minPos.x) != SQLITE_OK
            || sqlite3_bind_int(stmt.get(), 3, maxPos.x) != SQLITE_OK
            || sqlite3_bind_int(stmt.get(), 4, minPos.y) != SQLITE_OK
            || sqlite3_bind_int(stmt.get(), 5, maxPos.y) != SQLITE_OK
            || sqlite3_bind_int(stmt.get(), 6, minPos.z) != SQLITE_OK
            || sqlite3_bind_int(stmt.get(), 7, maxPos.z) != SQLITE_OK
            || sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count = static_cast<size_t>(sqlite3_changes(db));
    } else {
        for (auto const& viewer : viewers) {
            if (sqlite3_bind_int64(stmt.get(), 1, sqlInteger(viewer.first)) != SQLITE_OK
                || sqlite3_bind_int64(stmt.get(), 2, sqlInteger(viewer.second)) != SQLITE_OK
                || sqlite3_bind_int(stmt.get(), 3, minPos.dimension) != SQLITE_OK
                || sqlite3_bind_int(stmt.get(), 4, minPos.x) != SQLITE_OK
                || sqlite3_bind_int(stmt.get(), 5, maxPos.x) != SQLITE_OK
                || sqlite3_bind_int(stmt.get(), 6, minPos.y) != SQLITE_OK
                || sqlite3_bind_int(stmt.get(), 7, maxPos.y) != SQLITE_OK
                || sqlite3_bind_int(stmt.get(), 8, minPos.z) != SQLITE_OK
                || sqlite3_bind_int(stmt.get(), 9, maxPos.z) != SQLITE_OK
                || sqlite3_step(stmt.get()) != SQLITE_DONE) {
                stmt.reset();
                exec(db, "ROLLBACK");
                return GLOW_STORAGE_ERROR;
            }
            count += static_cast<size_t>(sqlite3_changes(db));
            sqlite3_reset(stmt.get());
        }
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        auto inArea = [&](core::BlockCoordKey const& p) {
            return p.dimension == minPos.dimension && p.x >= minPos.x && p.x <= maxPos.x && p.y >= minPos.y
                && p.y <= maxPos.y && p.z >= minPos.z && p.z <= maxPos.z;
        };
        if (viewers.empty()) {
            for (auto vIt = mBlockMarksByViewer.begin(); vIt != mBlockMarksByViewer.end();) {
                std::erase_if(vIt->second, [&](auto const& pair) { return inArea(pair.first); });
                if (vIt->second.empty()) vIt = mBlockMarksByViewer.erase(vIt);
                else ++vIt;
            }
        } else {
            for (auto const& viewer : viewers) {
                if (auto vIt = mBlockMarksByViewer.find(core::viewerIdentity(viewer)); vIt != mBlockMarksByViewer.end()) {
                    std::erase_if(vIt->second, [&](auto const& pair) { return inArea(pair.first); });
                    if (vIt->second.empty()) mBlockMarksByViewer.erase(vIt);
                }
            }
        }
        reloadBlockPosIndexLocked();
        recomputeNextBlockExpiryLocked();
        ++mBlockRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::clearAllBlockMarks(std::span<GlowPlayerKeyV1 const> viewers, size_t* changed) {
    if (!std::ranges::all_of(viewers, core::isValidPlayerKey)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db   = mDb.get();
    char const* sql  = viewers.empty() ? "DELETE FROM block_marks" : "DELETE FROM block_marks WHERE viewer_a=?1 AND viewer_b=?2";
    auto        stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    if (viewers.empty()) {
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count = static_cast<size_t>(sqlite3_changes(db));
    } else {
        for (auto const& viewer : viewers) {
            if (sqlite3_bind_int64(stmt.get(), 1, sqlInteger(viewer.first)) != SQLITE_OK
                || sqlite3_bind_int64(stmt.get(), 2, sqlInteger(viewer.second)) != SQLITE_OK
                || sqlite3_step(stmt.get()) != SQLITE_DONE) {
                stmt.reset();
                exec(db, "ROLLBACK");
                return GLOW_STORAGE_ERROR;
            }
            count += static_cast<size_t>(sqlite3_changes(db));
            sqlite3_reset(stmt.get());
        }
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        if (viewers.empty()) {
            mBlockMarksByViewer.clear();
        } else {
            for (auto const& viewer : viewers) {
                mBlockMarksByViewer.erase(core::viewerIdentity(viewer));
            }
        }
        reloadBlockPosIndexLocked();
        recomputeNextBlockExpiryLocked();
        ++mBlockRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::readBlockMarkInfo(
    GlowPlayerKeyV1            viewer,
    core::BlockCoordKey const& pos,
    GlowMarkInfoV1*            output,
    int64_t                    nowEpochMs
) const {
    if (!output || !core::isValidPlayerKey(viewer) || !core::isValidBlockCoord(pos)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    const auto vIt = mBlockMarksByViewer.find(core::viewerIdentity(viewer));
    if (vIt == mBlockMarksByViewer.end()) return GLOW_NOT_FOUND;
    const auto pIt = vIt->second.find(pos);
    if (pIt == vIt->second.end() || isExpiredEntry(pIt->second, nowEpochMs)) return GLOW_NOT_FOUND;

    std::memset(output, 0, sizeof(*output));
    output->color = pIt->second.color;
    output->remaining_ms =
        pIt->second.expiresAtMs > 0 ? static_cast<uint64_t>(pIt->second.expiresAtMs - nowEpochMs) : 0ull;
    return GLOW_OK;
}

size_t MarkStorage::purgeExpiredBlockMarks(int64_t nowEpochMs) {
    if (!mDb || mNextBlockExpiryMs == 0 || nowEpochMs < mNextBlockExpiryMs) return 0;

    auto stmt = prepare(mDb.get(), "DELETE FROM block_marks WHERE expires_at_ms>0 AND expires_at_ms<=?1");
    if (!stmt || sqlite3_bind_int64(stmt.get(), 1, nowEpochMs) != SQLITE_OK
        || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return 0;
    }
    const size_t sqlChanged = static_cast<size_t>(sqlite3_changes(mDb.get()));

    size_t erased = 0;
    for (auto vIt = mBlockMarksByViewer.begin(); vIt != mBlockMarksByViewer.end();) {
        erased += std::erase_if(vIt->second, [&](auto const& pair) {
            return isExpiredEntry(pair.second, nowEpochMs);
        });
        if (vIt->second.empty()) vIt = mBlockMarksByViewer.erase(vIt);
        else ++vIt;
    }
    if (erased > 0 || sqlChanged > 0) {
        reloadBlockPosIndexLocked();
        recomputeNextBlockExpiryLocked();
        ++mBlockRevision;
    } else {
        recomputeNextBlockExpiryLocked();
    }
    return erased;
}

uint32_t MarkStorage::mutateBlockAutoRules(
    std::span<core::BlockAutoRuleKey const> rows,
    std::optional<GlowRgbV1>                color,
    size_t*                                 changed
) {
    if (!std::ranges::all_of(rows, core::isValidBlockAutoRuleKey)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db  = mDb.get();
    char const* sql = color
                        ? "INSERT INTO block_auto_rules "
                          "(viewer_a,viewer_b,rule_key,block_type,max_distance,color) "
                          "VALUES (?1,?2,?3,?4,?5,?6) "
                          "ON CONFLICT DO UPDATE SET "
                          "block_type=excluded.block_type,max_distance=excluded.max_distance,color=excluded.color "
                          "WHERE color<>excluded.color OR max_distance<>excluded.max_distance"
                        : "DELETE FROM block_auto_rules WHERE viewer_a=?1 AND viewer_b=?2 AND rule_key=?3";
    auto stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    std::vector<std::string> keys;
    keys.reserve(rows.size());
    size_t count = 0;
    for (auto const& rule : rows) {
        const auto ruleKey = core::canonicalBlockRuleKey(rule.spec);
        bool       ok      = bindAutoRuleKey(stmt.get(), rule.viewer, ruleKey);
        if (ok && color) {
            const float effDist = core::effectiveBlockRuleDistance(rule.spec);
            ok = bindTextCol(stmt.get(), 4, rule.spec.blockType)
              && sqlite3_bind_double(stmt.get(), 5, static_cast<double>(effDist)) == SQLITE_OK
              && sqlite3_bind_int(stmt.get(), 6, packColorInt(*color)) == SQLITE_OK;
        }
        if (!ok || sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count += static_cast<size_t>(sqlite3_changes(db));
        keys.push_back(ruleKey);
        sqlite3_reset(stmt.get());
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto  viewerKey = core::viewerIdentity(rows[i].viewer);
            auto const& ruleKey   = keys[i];
            if (color) {
                auto normalizedSpec        = rows[i].spec;
                normalizedSpec.maxDistance = core::effectiveBlockRuleDistance(normalizedSpec);
                mBlockAutoRulesByViewer[viewerKey][ruleKey] = {ruleKey, std::move(normalizedSpec), *color};
            } else if (auto vIt = mBlockAutoRulesByViewer.find(viewerKey); vIt != mBlockAutoRulesByViewer.end()) {
                vIt->second.erase(ruleKey);
                if (vIt->second.empty()) mBlockAutoRulesByViewer.erase(vIt);
            }
        }
        ++mBlockRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::clearBlockAutoRulesByType(
    std::optional<GlowPlayerKeyV1> viewer,
    std::string_view               normalizedBlockType,
    size_t*                        changed
) {
    if (normalizedBlockType.empty()) return GLOW_INVALID_ARGUMENT;
    if (viewer && !core::isWildcardPlayerKey(*viewer) && !core::isValidPlayerKey(*viewer)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db  = mDb.get();
    char const* sql = viewer
                        ? "DELETE FROM block_auto_rules WHERE viewer_a=?1 AND viewer_b=?2 AND block_type=?3"
                        : "DELETE FROM block_auto_rules WHERE block_type=?1";
    auto        stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    bool ok = false;
    if (viewer) {
        ok = sqlite3_bind_int64(stmt.get(), 1, sqlInteger(viewer->first)) == SQLITE_OK
          && sqlite3_bind_int64(stmt.get(), 2, sqlInteger(viewer->second)) == SQLITE_OK
          && bindTextCol(stmt.get(), 3, normalizedBlockType);
    } else {
        ok = bindTextCol(stmt.get(), 1, normalizedBlockType);
    }
    if (!ok || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        stmt.reset();
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }
    const size_t count = static_cast<size_t>(sqlite3_changes(db));
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        if (viewer) {
            if (auto vIt = mBlockAutoRulesByViewer.find(core::viewerIdentity(*viewer));
                vIt != mBlockAutoRulesByViewer.end()) {
                std::erase_if(vIt->second, [&](auto const& pair) {
                    return pair.second.spec.blockType == normalizedBlockType;
                });
                if (vIt->second.empty()) mBlockAutoRulesByViewer.erase(vIt);
            }
        } else {
            for (auto vIt = mBlockAutoRulesByViewer.begin(); vIt != mBlockAutoRulesByViewer.end();) {
                std::erase_if(vIt->second, [&](auto const& pair) {
                    return pair.second.spec.blockType == normalizedBlockType;
                });
                if (vIt->second.empty()) vIt = mBlockAutoRulesByViewer.erase(vIt);
                else ++vIt;
            }
        }
        ++mBlockRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::clearAllBlockAutoRules(
    std::span<GlowPlayerKeyV1 const> viewers,
    size_t*                          changed
) {
    if (!std::ranges::all_of(viewers, [](GlowPlayerKeyV1 v) {
            return core::isWildcardPlayerKey(v) || core::isValidPlayerKey(v);
        })) {
        return GLOW_INVALID_ARGUMENT;
    }
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db   = mDb.get();
    char const* sql  = viewers.empty() ? "DELETE FROM block_auto_rules"
                                       : "DELETE FROM block_auto_rules WHERE viewer_a=?1 AND viewer_b=?2";
    auto        stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    if (viewers.empty()) {
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            stmt.reset();
            exec(db, "ROLLBACK");
            return GLOW_STORAGE_ERROR;
        }
        count = static_cast<size_t>(sqlite3_changes(db));
    } else {
        for (auto const& viewer : viewers) {
            if (sqlite3_bind_int64(stmt.get(), 1, sqlInteger(viewer.first)) != SQLITE_OK
                || sqlite3_bind_int64(stmt.get(), 2, sqlInteger(viewer.second)) != SQLITE_OK
                || sqlite3_step(stmt.get()) != SQLITE_DONE) {
                stmt.reset();
                exec(db, "ROLLBACK");
                return GLOW_STORAGE_ERROR;
            }
            count += static_cast<size_t>(sqlite3_changes(db));
            sqlite3_reset(stmt.get());
        }
    }
    stmt.reset();
    if (!exec(db, "COMMIT")) {
        exec(db, "ROLLBACK");
        return GLOW_STORAGE_ERROR;
    }

    if (count > 0) {
        if (viewers.empty()) {
            mBlockAutoRulesByViewer.clear();
        } else {
            for (auto const& viewer : viewers) {
                mBlockAutoRulesByViewer.erase(core::viewerIdentity(viewer));
            }
        }
        ++mBlockRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

std::optional<std::vector<core::StoredBlockMark>> MarkStorage::loadViewerBlockMarks(
    GlowPlayerKeyV1 viewer,
    int64_t         nowEpochMs
) const {
    if (!mDb) return std::nullopt;
    std::vector<core::StoredBlockMark> rows;
    if (const auto vIt = mBlockMarksByViewer.find(core::viewerIdentity(viewer)); vIt != mBlockMarksByViewer.end()) {
        rows.reserve(vIt->second.size());
        for (auto const& [pos, entry] : vIt->second) {
            if (isExpiredEntry(entry, nowEpochMs)) continue;
            rows.push_back({pos, entry.color, entry.expiresAtMs});
        }
    }
    return rows;
}

std::optional<std::vector<core::StoredBlockAutoRule>> MarkStorage::loadAllBlockAutoRules() const {
    if (!mDb) return std::nullopt;
    std::vector<core::StoredBlockAutoRule> rows;
    for (auto const& [viewer, rules] : mBlockAutoRulesByViewer) {
        for (auto const& [key, entry] : rules) {
            (void)key;
            rows.push_back({{viewer.first, viewer.second}, entry.ruleKey, entry.spec, entry.color});
        }
    }
    return rows;
}

MarkStorage::BlockAutoRuleSnapshot MarkStorage::snapshotBlockAutoRules(GlowPlayerKeyV1 viewer) const {
    BlockAutoRuleSnapshot snapshot;
    if (!mDb || mBlockAutoRulesByViewer.empty()) return snapshot;

    auto collectBucket = [&](BlockAutoRuleMap const& src, std::vector<BlockAutoRuleEntry>& dst) {
        dst.reserve(src.size());
        for (auto const& [key, entry] : src) {
            (void)key;
            snapshot.maxRadius = (std::max)(snapshot.maxRadius, entry.spec.maxDistance);
            dst.push_back(entry);
        }
        sortBlockRuleBucket(dst);
    };

    if (core::isValidPlayerKey(viewer)) {
        if (auto vIt = mBlockAutoRulesByViewer.find(core::viewerIdentity(viewer));
            vIt != mBlockAutoRulesByViewer.end()) {
            collectBucket(vIt->second, snapshot.viewerRules);
        }
    }
    if (auto gIt = mBlockAutoRulesByViewer.find(core::ViewerIdentity{0, 0}); gIt != mBlockAutoRulesByViewer.end()) {
        collectBucket(gIt->second, snapshot.globalRules);
    }
    return snapshot;
}

std::optional<GlowRgbV1> MarkStorage::matchBlockAutoRuleSnapshot(
    BlockAutoRuleSnapshot const& snapshot,
    std::string_view             normalizedBlockType,
    double                       distanceSq
) {
    if (snapshot.empty() || normalizedBlockType.empty()) return std::nullopt;
    if (auto hit = findBestMatchingBlockAutoRule(snapshot.viewerRules, normalizedBlockType, distanceSq)) return hit;
    return findBestMatchingBlockAutoRule(snapshot.globalRules, normalizedBlockType, distanceSq);
}

bool MarkStorage::forgetActor(int64_t actorRawId) {
    if (actorRawId == 0) return true;
    const core::TargetIdentity key{GLOW_TARGET_ACTOR, std::bit_cast<uint64_t>(actorRawId), 0};
    auto                       removeInMemory = [&]() {
        bool erasedAny = false;
        for (auto vIt = mMarksByViewer.begin(); vIt != mMarksByViewer.end();) {
            if (vIt->second.erase(key) != 0) erasedAny = true;
            if (vIt->second.empty()) vIt = mMarksByViewer.erase(vIt);
            else ++vIt;
        }
        if (erasedAny) {
            recomputeNextExpiryLocked();
            ++mRevision;
        }
    };

    if (mDb && eraseActorSql(mDb.get(), actorRawId)) {
        removeInMemory();
        return true;
    }
    const bool saved = mDb ? mRemovalJournal.record(actorRawId) : mColdRemovalJournal.record(actorRawId);
    if (saved) removeInMemory();
    return saved;
}

} // namespace glow::host

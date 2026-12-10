#include "host/MarkStorage.h"

#include <algorithm>
#include <bit>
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

int packColorInt(GlowRgbV1 color) {
    return static_cast<int>(core::packRgb(color));
}

GlowRgbV1 unpackColorInt(int color) {
    return core::unpackRgb(static_cast<uint32_t>(color));
}

bool bindMark(sqlite3_stmt* stmt, core::MarkKey const& mark) {
    return sqlite3_bind_int64(stmt, 1, sqlInteger(mark.viewer.first)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 2, sqlInteger(mark.viewer.second)) == SQLITE_OK
        && sqlite3_bind_int(stmt, 3, static_cast<int>(mark.target.kind)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 4, sqlInteger(mark.target.first)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 5, sqlInteger(mark.target.second)) == SQLITE_OK;
}

bool bindTagRule(sqlite3_stmt* stmt, core::TagRuleKey const& rule) {
    return sqlite3_bind_int64(stmt, 1, sqlInteger(rule.viewer.first)) == SQLITE_OK
        && sqlite3_bind_int64(stmt, 2, sqlInteger(rule.viewer.second)) == SQLITE_OK
        && sqlite3_bind_text(
               stmt,
               3,
               rule.tag.data(),
               static_cast<int>(rule.tag.size()),
               SQLITE_TRANSIENT
           ) == SQLITE_OK;
}

std::optional<GlowRgbV1> findBestMatchingRule(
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

bool eraseActorSql(sqlite3* db, sqlite3_int64 actor) {
    auto stmt = prepare(db, "DELETE FROM marks WHERE target_kind=?1 AND target_a=?2 AND target_b=0");
    return stmt && sqlite3_bind_int(stmt.get(), 1, GLOW_TARGET_ACTOR) == SQLITE_OK
        && sqlite3_bind_int64(stmt.get(), 2, actor) == SQLITE_OK && sqlite3_step(stmt.get()) == SQLITE_DONE;
}

int readSchemaVersion(sqlite3* db) {
    auto version = prepare(db, "PRAGMA user_version");
    return version && sqlite3_step(version.get()) == SQLITE_ROW ? sqlite3_column_int(version.get(), 0) : -1;
}

bool needsSettingsLimitMigration(sqlite3* db) {
    auto stmt = prepare(db, "SELECT sql FROM sqlite_master WHERE type='table' AND name='settings'");
    if (!stmt || sqlite3_step(stmt.get()) != SQLITE_ROW) return false;
    auto const* text = reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(), 0));
    if (!text) return false;
    std::string_view ddl(text);
    return ddl.find("BETWEEN 1 AND 32") != std::string_view::npos;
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
    mTagRulesByViewer.clear();
    ++mRevision;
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
    mTagRulesByViewer.clear();
    ++mRevision;
}

bool MarkStorage::reloadIndexFromDb() {
    auto stmt = prepare(
        mDb.get(),
        "SELECT viewer_a,viewer_b,target_kind,target_a,target_b,rgb FROM marks"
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
        loaded[viewer][target] = unpackColorInt(sqlite3_column_int(stmt.get(), 5));
    }
    if (step != SQLITE_DONE) return false;

    auto tagStmt = prepare(mDb.get(), "SELECT viewer_a,viewer_b,tag,rgb FROM tag_rules");
    if (!tagStmt) return false;

    std::map<core::ViewerIdentity, TagRuleMap> loadedTagRules;
    while ((step = sqlite3_step(tagStmt.get())) == SQLITE_ROW) {
        const core::ViewerIdentity viewer{
            std::bit_cast<uint64_t>(sqlite3_column_int64(tagStmt.get(), 0)),
            std::bit_cast<uint64_t>(sqlite3_column_int64(tagStmt.get(), 1))
        };
        auto const* rawTag = reinterpret_cast<char const*>(sqlite3_column_text(tagStmt.get(), 2));
        const int   len    = sqlite3_column_bytes(tagStmt.get(), 2);
        if (!rawTag || len <= 0) continue;
        std::string tag(rawTag, static_cast<size_t>(len));
        if (!core::isValidTagName(tag)) continue;
        loadedTagRules[viewer][std::move(tag)] = unpackColorInt(sqlite3_column_int(tagStmt.get(), 3));
    }
    if (step != SQLITE_DONE) return false;

    mMarksByViewer    = std::move(loaded);
    mTagRulesByViewer = std::move(loadedTagRules);
    ++mRevision;
    return true;
}

void MarkStorage::retryRemovalsInternal() {
    auto promoteCold = [this](sqlite3*, sqlite3_int64 actor) { return mRemovalJournal.record(actor); };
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

    const auto file = mFolder / "glow" / "state.sqlite3";
    sqlite3*   handle{};
    const auto status = sqlite3_open16(file.c_str(), &handle);
    Database   db{handle};
    if (status != SQLITE_OK) return false;

    const auto schema = readSchemaVersion(db.get());
    if (schema < 0) return false;
    if (schema > 3) {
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
        if (currentSchema < 0 || currentSchema > 3) return false;
        if (!exec(
                db.get(),
                "CREATE TABLE IF NOT EXISTS marks ("
                "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL, target_kind INTEGER NOT NULL,"
                "target_a INTEGER NOT NULL, target_b INTEGER NOT NULL, rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND "
                "16777215),"
                "PRIMARY KEY(viewer_a, viewer_b, target_kind, target_a, target_b)) WITHOUT ROWID;"
                "CREATE INDEX IF NOT EXISTS marks_by_target ON marks(target_kind,target_a,target_b);"
                "CREATE TABLE IF NOT EXISTS settings ("
                "id INTEGER PRIMARY KEY CHECK(id=1),"
                "dark_edge INTEGER NOT NULL CHECK(dark_edge IN (0,1)),"
                "halo INTEGER NOT NULL CHECK(halo IN (0,1)),"
                "max_targets INTEGER NOT NULL CHECK(max_targets BETWEEN 1 AND 254));"
                "INSERT OR IGNORE INTO settings VALUES (1,1,0,32);"
                "CREATE TABLE IF NOT EXISTS tag_rules ("
                "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                "tag TEXT NOT NULL CHECK(length(tag) BETWEEN 1 AND 128),"
                "rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
                "PRIMARY KEY(viewer_a, viewer_b, tag)) WITHOUT ROWID;"
                "CREATE TABLE IF NOT EXISTS glow_database_identity("
                "singleton INTEGER PRIMARY KEY CHECK(singleton=1),part_a INTEGER NOT NULL,part_b INTEGER NOT NULL);"
                "INSERT INTO glow_database_identity SELECT 1,random(),random() "
                "WHERE NOT EXISTS(SELECT 1 FROM glow_database_identity);"
                "PRAGMA user_version=3; COMMIT;"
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
        if (schema == 2) {
            if (!exec(db.get(), "BEGIN IMMEDIATE")) return false;
            if (!exec(
                    db.get(),
                    "CREATE TABLE IF NOT EXISTS tag_rules ("
                    "viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
                    "tag TEXT NOT NULL CHECK(length(tag) BETWEEN 1 AND 128),"
                    "rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
                    "PRIMARY KEY(viewer_a, viewer_b, tag)) WITHOUT ROWID;"
                    "PRAGMA user_version=3; COMMIT;"
                )) {
                exec(db.get(), "ROLLBACK");
                if (log) log(true, "Glow could not migrate its world mark database");
                return false;
            }
        }
    }

    auto settingsStmt = prepare(db.get(), "SELECT dark_edge,halo,max_targets FROM settings WHERE id=1");
    if (!settingsStmt || sqlite3_step(settingsStmt.get()) != SQLITE_ROW) return false;
    const auto loadedMax = static_cast<uint32_t>(sqlite3_column_int(settingsStmt.get(), 2));
    const core::OutlineSettings loadedSettings{
        sqlite3_column_int(settingsStmt.get(), 0) != 0,
        sqlite3_column_int(settingsStmt.get(), 1) != 0,
        std::clamp(loadedMax, core::kMinMaxTargets, core::kMaxMaxTargets)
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
    size_t*                        changed
) {
    if (!std::ranges::all_of(rows, core::isValidMarkKey)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*      db  = mDb.get();
    char const* sql = color
                        ? "INSERT INTO marks VALUES (?1,?2,?3,?4,?5,?6) "
                          "ON CONFLICT DO UPDATE SET rgb=excluded.rgb WHERE rgb<>excluded.rgb"
                        : "DELETE FROM marks WHERE viewer_a=?1 AND viewer_b=?2 "
                          "AND target_kind=?3 AND target_a=?4 AND target_b=?5";
    auto stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    for (auto const& mark : rows) {
        if (!bindMark(stmt.get(), mark)
            || (color && sqlite3_bind_int(stmt.get(), 6, packColorInt(*color)) != SQLITE_OK)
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
                mMarksByViewer[viewerKey][targetKey] = *color;
            } else {
                if (auto vIt = mMarksByViewer.find(viewerKey); vIt != mMarksByViewer.end()) {
                    vIt->second.erase(targetKey);
                    if (vIt->second.empty()) mMarksByViewer.erase(vIt);
                }
            }
        }
        ++mRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

uint32_t MarkStorage::readMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1* output) const {
    const core::MarkKey mark{viewer, target};
    if (!output || !core::isValidMarkKey(mark)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    const auto vIt = mMarksByViewer.find(core::viewerIdentity(viewer));
    if (vIt == mMarksByViewer.end()) return GLOW_NOT_FOUND;
    const auto tIt = vIt->second.find(core::targetIdentity(target));
    if (tIt == vIt->second.end()) return GLOW_NOT_FOUND;
    *output = tIt->second;
    return GLOW_OK;
}

std::optional<std::vector<core::StoredMark>> MarkStorage::loadViewerMarks(GlowPlayerKeyV1 viewer) const {
    if (!mDb) return std::nullopt;
    std::vector<core::StoredMark> rows;
    if (const auto vIt = mMarksByViewer.find(core::viewerIdentity(viewer)); vIt != mMarksByViewer.end()) {
        rows.reserve(vIt->second.size());
        for (auto const& [targetId, color] : vIt->second) {
            auto const [kind, first, second] = targetId;
            rows.push_back({{kind, 0, first, second}, color});
        }
    }
    return rows;
}

uint32_t MarkStorage::mutateTagRules(
    std::span<core::TagRuleKey const> rows,
    std::optional<GlowRgbV1>          color,
    size_t*                           changed
) {
    if (!std::ranges::all_of(rows, core::isValidTagRuleKey)) return GLOW_INVALID_ARGUMENT;
    if (!mDb) return mFolder.empty() ? GLOW_NO_WORLD : GLOW_STORAGE_ERROR;

    auto*       db  = mDb.get();
    char const* sql = color
                        ? "INSERT INTO tag_rules VALUES (?1,?2,?3,?4) "
                          "ON CONFLICT DO UPDATE SET rgb=excluded.rgb WHERE rgb<>excluded.rgb"
                        : "DELETE FROM tag_rules WHERE viewer_a=?1 AND viewer_b=?2 AND tag=?3";
    auto stmt = prepare(db, sql);
    if (!stmt || !exec(db, "BEGIN IMMEDIATE")) return GLOW_STORAGE_ERROR;

    size_t count = 0;
    for (auto const& rule : rows) {
        if (!bindTagRule(stmt.get(), rule)
            || (color && sqlite3_bind_int(stmt.get(), 4, packColorInt(*color)) != SQLITE_OK)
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

    if (count > 0) {
        for (auto const& rule : rows) {
            const auto viewerKey = core::viewerIdentity(rule.viewer);
            if (color) {
                mTagRulesByViewer[viewerKey][rule.tag] = *color;
            } else if (auto vIt = mTagRulesByViewer.find(viewerKey); vIt != mTagRulesByViewer.end()) {
                vIt->second.erase(rule.tag);
                if (vIt->second.empty()) mTagRulesByViewer.erase(vIt);
            }
        }
        ++mRevision;
    }
    if (changed) *changed = count;
    return GLOW_OK;
}

std::optional<std::vector<core::StoredTagRule>> MarkStorage::loadAllTagRules() const {
    if (!mDb) return std::nullopt;
    std::vector<core::StoredTagRule> rows;
    for (auto const& [viewer, rules] : mTagRulesByViewer) {
        for (auto const& [tag, color] : rules) {
            rows.push_back({{viewer.first, viewer.second}, tag, color});
        }
    }
    return rows;
}

MarkStorage::TagRuleSnapshot MarkStorage::snapshotTagRules(GlowPlayerKeyV1 viewer) const {
    TagRuleSnapshot snapshot;
    if (!mDb || mTagRulesByViewer.empty()) return snapshot;
    if (core::isValidPlayerKey(viewer)) {
        if (auto vIt = mTagRulesByViewer.find(core::viewerIdentity(viewer)); vIt != mTagRulesByViewer.end()) {
            snapshot.viewerRules = vIt->second;
        }
    }
    if (auto gIt = mTagRulesByViewer.find(core::ViewerIdentity{0, 0}); gIt != mTagRulesByViewer.end()) {
        snapshot.globalRules = gIt->second;
    }
    return snapshot;
}

std::optional<GlowRgbV1> MarkStorage::matchTagRule(
    GlowPlayerKeyV1              viewer,
    std::span<std::string const> actorTags
) const {
    if (!mDb || mTagRulesByViewer.empty() || actorTags.empty()) return std::nullopt;
    if (core::isValidPlayerKey(viewer)) {
        if (auto vIt = mTagRulesByViewer.find(core::viewerIdentity(viewer)); vIt != mTagRulesByViewer.end()) {
            if (auto hit = findBestMatchingRule(vIt->second, actorTags)) return hit;
        }
    }
    if (auto gIt = mTagRulesByViewer.find(core::ViewerIdentity{0, 0}); gIt != mTagRulesByViewer.end()) {
        if (auto hit = findBestMatchingRule(gIt->second, actorTags)) return hit;
    }
    return std::nullopt;
}

std::optional<GlowRgbV1> MarkStorage::matchTagRuleSnapshot(
    TagRuleSnapshot const&       snapshot,
    std::span<std::string const> actorTags
) {
    if (auto hit = findBestMatchingRule(snapshot.viewerRules, actorTags)) return hit;
    return findBestMatchingRule(snapshot.globalRules, actorTags);
}

bool MarkStorage::updateSettings(core::OutlineSettings updated) {
    if (!mDb) return false;
    if (updated == mSettings) return true;
    auto statement = prepare(
        mDb.get(),
        "UPDATE settings SET dark_edge=?1,halo=?2,max_targets=?3 WHERE id=1"
    );
    if (!statement || sqlite3_bind_int(statement.get(), 1, updated.darkEdge) != SQLITE_OK
        || sqlite3_bind_int(statement.get(), 2, updated.halo) != SQLITE_OK
        || sqlite3_bind_int(statement.get(), 3, static_cast<int>(updated.maxTargets)) != SQLITE_OK
        || sqlite3_step(statement.get()) != SQLITE_DONE) {
        return false;
    }
    mSettings = updated;
    ++mRevision;
    return true;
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
        if (erasedAny) ++mRevision;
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

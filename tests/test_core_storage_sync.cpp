#include "core/ClientStyleConfig.h"
#include "core/ColorParser.h"
#include "core/MarkTypes.h"
#include "core/Selection.h"
#include "core/SyncCodec.h"
#include "host/MarkStorage.h"

#include <winsqlite/winsqlite3.h>

#include <array>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

static_assert(
    offsetof(GlowApiV1, poll_result) + sizeof(((GlowApiV1 const*)nullptr)->poll_result) == GLOW_API_V1_0_MIN_SIZE,
    "GlowApiV1 v1.0 prefix size must remain 64 bytes"
);

namespace {

int gFailures = 0;

void check(bool cond, char const* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
        ++gFailures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testColors() {
    using namespace glow::core;
    {
        auto c = parseColor("yellow");
        CHECK(c && c->red == 255 && c->green == 255 && c->blue == 0);
    }
    {
        auto c = parseColor("YELLOW");
        CHECK(c && c->red == 255 && c->green == 255 && c->blue == 0);
    }
    {
        auto c = parseColor("\"#FFD700\"");
        CHECK(c && c->red == 255 && c->green == 215 && c->blue == 0);
    }
    {
        auto c = parseColor("#1a2b3c");
        CHECK(c && c->red == 0x1a && c->green == 0x2b && c->blue == 0x3c);
    }
    {
        auto c = parseColor("0x1a2b3c");
        CHECK(c && c->red == 0x1a && c->green == 0x2b && c->blue == 0x3c);
    }
    {
        auto c = parseColor("0XFF33CC");
        CHECK(c && c->red == 0xff && c->green == 0x33 && c->blue == 0xcc);
    }
    {
        auto c = parseColor("\"0x00ff88\"");
        CHECK(c && c->red == 0x00 && c->green == 0xff && c->blue == 0x88);
    }
    {
        auto c = parseColor("ff33cc");
        CHECK(c && c->red == 0xff && c->green == 0x33 && c->blue == 0xcc);
    }
    {
        auto c = parseColor("00AA55");
        CHECK(c && c->red == 0x00 && c->green == 0xaa && c->blue == 0x55);
    }
    {
        auto c = parseColor("dark_purple");
        CHECK(c && c->red == 0xaa && c->green == 0x00 && c->blue == 0xaa);
    }
    CHECK(!parseColor("").has_value());
    CHECK(!parseColor("#12345").has_value());
    CHECK(!parseColor("#12345G").has_value());
    CHECK(!parseColor("0x12345").has_value());
    CHECK(!parseColor("0x1234567").has_value());
    CHECK(!parseColor("12345").has_value());
    CHECK(!parseColor("1234567").has_value());
    CHECK(!parseColor("12345g").has_value());
    CHECK(!parseColor("0x12345g").has_value());
    CHECK(!parseColor("+12345").has_value());
    CHECK(!parseColor("not_a_color").has_value());
}

void testSelection() {
    using namespace glow::core;
    struct Candidate {
        int64_t id;
        float   distSq;
    };

    std::vector<Candidate> empty;
    selectNearestMarks(empty, 32, [](auto const& c) { return c.distSq; }, [](auto const& c) { return c.id; });
    CHECK(empty.empty());

    std::vector<Candidate> tied{
        {30, 16.0f},
        {10, 16.0f},
        {20, 4.0f},
        {40, std::numeric_limits<float>::quiet_NaN()},
        {5,  16.0f}
    };
    selectNearestMarks(tied, 3, [](auto const& c) { return c.distSq; }, [](auto const& c) { return c.id; });
    CHECK(tied.size() == 3);
    CHECK(tied[0].id == 20);
    CHECK(tied[1].id == 5);
    CHECK(tied[2].id == 10);

    std::vector<Candidate> hundred;
    for (int i = 100; i >= 1; --i) hundred.push_back({i, static_cast<float>(i * i)});
    selectNearestMarks(hundred, 32, [](auto const& c) { return c.distSq; }, [](auto const& c) { return c.id; });
    CHECK(hundred.size() == 32);
    CHECK(hundred.front().id == 1);
    CHECK(hundred.back().id == 32);
}

void testStorageAndJournals() {
    namespace fs = std::filesystem;
    using namespace glow::host;
    using namespace glow::core;

    const fs::path root = fs::temp_directory_path() / "glowbe_unit_test_storage";
    fs::remove_all(root);
    const fs::path worldA = root / "worldA";
    const fs::path worldB = root / "worldB";
    fs::create_directories(worldA);
    fs::create_directories(worldB);

    const GlowPlayerKeyV1 alex{1, 100};
    const GlowPlayerKeyV1 sam{2, 200};
    const GlowTargetKeyV1 mob1{GLOW_TARGET_ACTOR, 0, 555, 0};
    const GlowTargetKeyV1 mob2{GLOW_TARGET_ACTOR, 0, 777, 0};
    const GlowRgbV1       red{255, 0, 0};
    const GlowRgbV1       blue{0, 0, 255};
    const GlowRgbV1       gold{255, 215, 0};

    {
        MarkStorage store;
        store.reset(worldA);
        CHECK(store.ensureOpen());
        CHECK(store.settings().darkEdge == true);
        CHECK(store.settings().halo == false);
        CHECK(store.settings().maxTargets == 32);

        size_t changed = 99;
        CHECK(store.mutateMarks(std::array{MarkKey{alex, mob1}}, red, &changed) == GLOW_OK && changed == 1);
        CHECK(store.mutateMarks(std::array{MarkKey{alex, mob1}}, red, &changed) == GLOW_OK && changed == 0);
        CHECK(store.mutateMarks(std::array{MarkKey{sam, mob1}}, blue, &changed) == GLOW_OK && changed == 1);

        // Overwrite color and clear -> no fallback to old color.
        CHECK(store.mutateMarks(std::array{MarkKey{alex, mob1}}, gold, &changed) == GLOW_OK && changed == 1);
        GlowRgbV1 readBack{};
        CHECK(store.readMark(alex, mob1, &readBack) == GLOW_OK && packRgb(readBack) == packRgb(gold));
        CHECK(store.readMark(sam, mob1, &readBack) == GLOW_OK && packRgb(readBack) == packRgb(blue));

        CHECK(store.mutateMarks(std::array{MarkKey{alex, mob1}}, std::nullopt, &changed) == GLOW_OK && changed == 1);
        CHECK(store.readMark(alex, mob1, &readBack) == GLOW_NOT_FOUND);
        CHECK(store.mutateMarks(std::array{MarkKey{alex, mob1}}, std::nullopt, &changed) == GLOW_OK && changed == 0);
        // Sam unaffected
        CHECK(store.readMark(sam, mob1, &readBack) == GLOW_OK && packRgb(readBack) == packRgb(blue));

        // Update settings including maxTargets > 32
        CHECK(store.updateSettings({false, true, 64}));
        CHECK(store.mutateMarks(std::array{MarkKey{alex, mob2}}, red, &changed) == GLOW_OK && changed == 1);
        store.close();
    }

    // Reopen worldA in a brand-new MarkStorage instance -> recovers persisted state & settings
    {
        MarkStorage store;
        store.reset(worldA);
        CHECK(store.ensureOpen());
        CHECK(store.settings().darkEdge == false);
        CHECK(store.settings().halo == true);
        CHECK(store.settings().maxTargets == 64);
        GlowRgbV1 readBack{};
        CHECK(store.readMark(alex, mob1, &readBack) == GLOW_NOT_FOUND);
        CHECK(store.readMark(sam, mob1, &readBack) == GLOW_OK && packRgb(readBack) == packRgb(blue));
        CHECK(store.readMark(alex, mob2, &readBack) == GLOW_OK && packRgb(readBack) == packRgb(red));

        // World B stays isolated
        store.close();
        store.reset(worldB);
        CHECK(store.ensureOpen());
        CHECK(store.settings().maxTargets == 32);
        CHECK(store.readMark(sam, mob1, &readBack) == GLOW_NOT_FOUND);
        store.close();
    }

    // Cold-start locked DB permanent removal recovery via ColdRemovalJournal
    {
        sqlite3* blocker{};
        const auto dbPath = (worldA / "glow" / "state.sqlite3").u8string();
        CHECK(sqlite3_open_v2(reinterpret_cast<char const*>(dbPath.c_str()), &blocker, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(blocker, "BEGIN EXCLUSIVE;", nullptr, nullptr, nullptr) == SQLITE_OK);

        MarkStorage store;
        store.reset(worldA);
        CHECK(!store.ensureOpen()); // Refused while exclusively locked
        CHECK(store.forgetActor(555)); // Recorded in ColdRemovalJournal

        sqlite3_exec(blocker, "ROLLBACK;", nullptr, nullptr, nullptr);
        sqlite3_close(blocker);

        std::this_thread::sleep_for(std::chrono::milliseconds(1100)); // Wait past 1s ensureOpen retry backoff
        CHECK(store.ensureOpen());
        GlowRgbV1 readBack{};
        CHECK(store.readMark(sam, mob1, &readBack) == GLOW_NOT_FOUND);
        // Re-insert sam+mob1 for next test
        CHECK(store.mutateMarks(std::array{MarkKey{sam, mob1}}, blue) == GLOW_OK);
        store.close();
    }

    {
        MarkStorage store;
        store.reset(worldA);
        CHECK(store.ensureOpen());

        sqlite3* blocker{};
        const auto dbPath = (worldA / "glow" / "state.sqlite3").u8string();
        CHECK(sqlite3_open_v2(reinterpret_cast<char const*>(dbPath.c_str()), &blocker, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(blocker, "BEGIN EXCLUSIVE;", nullptr, nullptr, nullptr) == SQLITE_OK);

        // Forget mob2 while main DB is exclusively locked -> falls back to RemovalJournal
        CHECK(store.forgetActor(777));
        GlowRgbV1 readBack{};
        CHECK(store.readMark(alex, mob2, &readBack) == GLOW_NOT_FOUND);

        sqlite3_exec(blocker, "ROLLBACK;", nullptr, nullptr, nullptr);
        sqlite3_close(blocker);
        store.close(); // Flushes RemovalJournal into main SQLite
    }

    // Reopen worldA to verify mob2 is durably gone from SQLite while sam+mob1 remains
    {
        MarkStorage store;
        store.reset(worldA);
        CHECK(store.ensureOpen());
        GlowRgbV1 readBack{};
        CHECK(store.readMark(alex, mob2, &readBack) == GLOW_NOT_FOUND);
        CHECK(store.readMark(sam, mob1, &readBack) == GLOW_OK);
        store.close();
    }

    // Newer schema version refusal without altering DB
    {
        sqlite3* raw{};
        const auto dbPath = (worldA / "glow" / "state.sqlite3").u8string();
        CHECK(sqlite3_open_v2(reinterpret_cast<char const*>(dbPath.c_str()), &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(raw, "PRAGMA user_version=99;", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(raw);

        MarkStorage store;
        store.reset(worldA);
        CHECK(!store.ensureOpen());
    }

    fs::remove_all(root);
}

void testSyncCodec() {
    using namespace glow::core;
    uint64_t                         lastSeq = 0;
    std::optional<RuntimeWorldView>  committed;
    std::optional<RuntimeWorldView>  incoming;

    // Missing initial snapshot flag -> GapDetected
    auto s1 = applyOrderedBatch(
        42, 42, 1, kSyncEndBatch, lastSeq, committed, incoming,
        [](RuntimeWorldView&) {}
    );
    CHECK(s1 == SyncBatchStatus::GapDetected);

    // Wrong nonce -> Ignored
    auto s2 = applyOrderedBatch(
        42, 99, 1, kSyncBeginSnapshot | kSyncEndBatch, lastSeq, committed, incoming,
        [](RuntimeWorldView&) {}
    );
    CHECK(s2 == SyncBatchStatus::Ignored);

    // Fragment 1 of snapshot
    auto s3 = applyOrderedBatch(
        42, 42, 1, kSyncBeginSnapshot, lastSeq, committed, incoming,
        [](RuntimeWorldView& v) { v.marks.emplace(10, RuntimeBinding{100, 0xFF0000}); }
    );
    CHECK(s3 == SyncBatchStatus::FragmentAdded && !committed.has_value());

    // Duplicate seq 1 -> Ignored
    auto s4 = applyOrderedBatch(
        42, 42, 1, kSyncBeginSnapshot | kSyncEndBatch, lastSeq, committed, incoming,
        [](RuntimeWorldView&) {}
    );
    CHECK(s4 == SyncBatchStatus::Ignored);

    // Fragment 2 completes snapshot
    auto s5 = applyOrderedBatch(
        42, 42, 2, kSyncEndBatch, lastSeq, committed, incoming,
        [](RuntimeWorldView& v) { v.marks.emplace(20, RuntimeBinding{200, 0x00FF00}); }
    );
    CHECK(s5 == SyncBatchStatus::Committed && committed.has_value() && committed->marks.size() == 2);

    // Sequence gap (expected 3, got 4) -> GapDetected
    auto s6 = applyOrderedBatch(
        42, 42, 4, kSyncEndBatch, lastSeq, committed, incoming,
        [](RuntimeWorldView&) {}
    );
    CHECK(s6 == SyncBatchStatus::GapDetected);

    // Diff calculation
    RuntimeWorldView next = *committed;
    next.marks.erase(10);
    next.marks[20].rgb = 0x0000FF;
    next.marks[30]     = {300, 0xFFFF00};
    auto diff          = computeRuntimeDiff(*committed, next);
    CHECK(diff.size() == 3);
}

void testTagRules() {
    namespace fs = std::filesystem;
    using namespace glow::host;
    using namespace glow::core;

    const fs::path root = fs::temp_directory_path() / "glowbe_unit_test_tag_rules";
    fs::remove_all(root);
    const fs::path worldMigrated = root / "worldMigrated";
    const fs::path worldFresh    = root / "worldFresh";
    fs::create_directories(worldMigrated / "glow");
    fs::create_directories(worldFresh);

    const GlowPlayerKeyV1 alex{1, 100};
    const GlowPlayerKeyV1 sam{2, 200};
    const GlowPlayerKeyV1 all{};
    const GlowTargetKeyV1 mob1{GLOW_TARGET_ACTOR, 0, 555, 0};
    const GlowRgbV1       red{255, 0, 0};
    const GlowRgbV1       cyan{0, 255, 255};
    const GlowRgbV1       gold{255, 215, 0};
    const GlowRgbV1       lime{50, 255, 50};

    // 1. Simulate legacy v1.0.0 SQLite database at PRAGMA user_version = 2 -> automatic upgrade to 3
    {
        sqlite3* db{};
        const auto dbPath = (worldMigrated / "glow" / "state.sqlite3").u8string();
        CHECK(sqlite3_open_v2(reinterpret_cast<char const*>(dbPath.c_str()), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(
            db,
            "CREATE TABLE marks (viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL, target_kind INTEGER NOT NULL,"
            "target_a INTEGER NOT NULL, target_b INTEGER NOT NULL, rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
            "PRIMARY KEY(viewer_a, viewer_b, target_kind, target_a, target_b)) WITHOUT ROWID;"
            "CREATE INDEX marks_by_target ON marks(target_kind,target_a,target_b);"
            "CREATE TABLE settings (id INTEGER PRIMARY KEY CHECK(id=1),dark_edge INTEGER NOT NULL CHECK(dark_edge IN (0,1)),"
            "halo INTEGER NOT NULL CHECK(halo IN (0,1)),max_targets INTEGER NOT NULL CHECK(max_targets BETWEEN 1 AND 254));"
            "INSERT INTO settings VALUES (1,0,1,48);"
            "CREATE TABLE glow_database_identity (singleton INTEGER PRIMARY KEY CHECK(singleton=1),part_a INTEGER NOT NULL,part_b INTEGER NOT NULL);"
            "INSERT INTO glow_database_identity VALUES (1,123,456);"
            "INSERT INTO marks VALUES (1,100,1,555,0,16711680);"
            "PRAGMA user_version=2;",
            nullptr,
            nullptr,
            nullptr
        ) == SQLITE_OK);
        sqlite3_close(db);

        MarkStorage store;
        store.reset(worldMigrated);
        CHECK(store.ensureOpen());
        CHECK(store.settings().darkEdge == false);
        CHECK(store.settings().halo == true);
        CHECK(store.settings().maxTargets == 48);
        GlowRgbV1 readBack{};
        CHECK(store.readMark(alex, mob1, &readBack) == GLOW_OK && packRgb(readBack) == packRgb(red));

        // Verify user_version upgraded automatically to 4
        sqlite3_stmt* verStmt{};
        sqlite3*      ro{};
        CHECK(sqlite3_open_v2(reinterpret_cast<char const*>(dbPath.c_str()), &ro, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
        CHECK(sqlite3_prepare_v2(ro, "PRAGMA user_version", -1, &verStmt, nullptr) == SQLITE_OK);
        CHECK(sqlite3_step(verStmt) == SQLITE_ROW && sqlite3_column_int(verStmt, 0) == 4);
        sqlite3_finalize(verStmt);
        sqlite3_close(ro);
        store.close();
    }

    // 2. Fresh DB rules CRUD, validation, deterministic precedence & persistence
    {
        MarkStorage store;
        store.reset(worldFresh);
        CHECK(store.ensureOpen());
        CHECK(!store.hasTagRules());

        // Validation rejections
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, ""}}, red) == GLOW_INVALID_ARGUMENT);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, " lead"}}, red) == GLOW_INVALID_ARGUMENT);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, "trail "}}, red) == GLOW_INVALID_ARGUMENT);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, "bad\ntag"}}, red) == GLOW_INVALID_ARGUMENT);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, std::string(kMaxTagRuleLength + 1, 'a')}}, red) == GLOW_INVALID_ARGUMENT);

        size_t changed = 99;
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, "boss"}}, gold, &changed) == GLOW_OK && changed == 1);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, "boss"}}, gold, &changed) == GLOW_OK && changed == 0);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{all, "alpha"}}, lime, &changed) == GLOW_OK && changed == 1);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{alex, "vip"}}, cyan, &changed) == GLOW_OK && changed == 1);
        CHECK(store.hasTagRules());

        // Viewer rule overrides global rule; lexicographical tie-break for multiple matching global rules
        std::array<std::string, 2> tagsBoth{"boss", "vip"};
        auto alexBoth = store.matchTagRule(alex, tagsBoth);
        CHECK(alexBoth && packRgb(*alexBoth) == packRgb(cyan));
        auto samBoth = store.matchTagRule(sam, tagsBoth);
        CHECK(samBoth && packRgb(*samBoth) == packRgb(gold));

        std::array<std::string, 2> tagsReverseOrder{"boss", "alpha"};
        auto snap = store.snapshotTagRules(sam);
        auto snapHit = MarkStorage::matchTagRuleSnapshot(snap, tagsReverseOrder);
        CHECK(snapHit && packRgb(*snapHit) == packRgb(lime)); // "alpha" < "boss"

        std::array<std::string, 1> unmatched{"other"};
        CHECK(!store.matchTagRule(alex, unmatched).has_value());
        store.close();
    }

    // Reopen fresh DB -> verify rules survive restart and can be deleted cleanly
    {
        MarkStorage store;
        store.reset(worldFresh);
        CHECK(store.ensureOpen());
        auto allRules = store.loadAllTagRules();
        CHECK(allRules && allRules->size() == 3);
        std::array<std::string, 1> vipTag{"vip"};
        CHECK(store.matchTagRule(alex, vipTag).has_value());

        size_t changed = 99;
        CHECK(store.mutateTagRules(std::array{TagRuleKey{alex, "vip"}}, std::nullopt, &changed) == GLOW_OK && changed == 1);
        CHECK(store.mutateTagRules(std::array{TagRuleKey{alex, "vip"}}, std::nullopt, &changed) == GLOW_OK && changed == 0);
        CHECK(!store.matchTagRule(alex, vipTag).has_value());
        store.close();
    }

    fs::remove_all(root);
}

void testClientStyleConfig() {
    using namespace glow::core;
    ClientStyleConfig defaults{};
    CHECK(defaults.version == 1);
    CHECK(defaults.enabled == true);
    CHECK(defaults.widthScale == 1.0f);
    CHECK(defaults.haloIntensity == 1.0f);
    CHECK(defaults.darkEdge == StyleOverride::Auto);
    CHECK(defaults.halo == StyleOverride::Auto);
    CHECK(defaults.toggleKey == "F7");
    CHECK(defaults.uiKey == "F8");

    ClientStyleConfig custom{};
    custom.enabled       = false;
    custom.widthScale    = 1.75f;
    custom.haloIntensity = 0.25f;
    custom.darkEdge      = StyleOverride::Off;
    custom.halo          = StyleOverride::On;
    custom.toggleKey     = "g";
    custom.uiKey         = "f9";
    const auto        json = serializeClientStyleJson(custom);
    ClientStyleConfig roundTrip{};
    CHECK(parseClientStyleJson(json, roundTrip));
    CHECK(roundTrip.enabled == false);
    CHECK(std::abs(roundTrip.widthScale - 1.75f) < 0.001f);
    CHECK(std::abs(roundTrip.haloIntensity - 0.25f) < 0.001f);
    CHECK(roundTrip.darkEdge == StyleOverride::Off);
    CHECK(roundTrip.halo == StyleOverride::On);
    CHECK(roundTrip.toggleKey == "G");
    CHECK(roundTrip.uiKey == "F9");

    // Hotkey validation
    CHECK(parseClientHotkeyCode("F7") == 0x76);
    CHECK(parseClientHotkeyCode("g") == 'G');
    CHECK(parseClientHotkeyCode("none") == 0);
    CHECK(!parseClientHotkeyCode("INVALID_KEY").has_value());

    // Override resolution
    OutlineSettings world{true, false, 32};
    OutlineSettings effective = applyClientStyleOverrides(world, roundTrip);
    CHECK(effective.darkEdge == false);
    CHECK(effective.halo == true);
    CHECK(effective.maxTargets == 32);

    OutlineSettings autoResolved = applyClientStyleOverrides(world, defaults);
    CHECK(autoResolved == world);

    // Clamping + NaN + unknown fields + v1.1 backward-compat JSON (without enabled/toggleKey/uiKey)
    ClientStyleConfig extreme{};
    extreme.widthScale    = 9.0f;
    extreme.haloIntensity = -3.0f;
    extreme               = sanitizeClientStyle(extreme);
    CHECK(extreme.widthScale == kMaxWidthScale);
    CHECK(extreme.haloIntensity == kMinHaloIntensity);

    extreme.widthScale    = std::numeric_limits<float>::quiet_NaN();
    extreme.haloIntensity = std::numeric_limits<float>::infinity();
    extreme               = sanitizeClientStyle(extreme);
    CHECK(extreme.widthScale == 1.0f);
    CHECK(extreme.haloIntensity == 1.0f);

    ClientStyleConfig withExtra{};
    CHECK(parseClientStyleJson(
        "\xEF\xBB\xBF{\"version\": 1, \"widthScale\": 10.0, \"haloIntensity\": -1.0, "
        "\"darkEdge\": \"ON\", \"halo\": \"Auto\", \"extra\": {\"nested\": [1, true, null]}}",
        withExtra
    ));
    CHECK(withExtra.enabled == true);
    CHECK(withExtra.toggleKey == "F7");
    CHECK(withExtra.uiKey == "F8");
    CHECK(withExtra.widthScale == kMaxWidthScale);
    CHECK(withExtra.haloIntensity == kMinHaloIntensity);
    CHECK(withExtra.darkEdge == StyleOverride::On);
    CHECK(withExtra.halo == StyleOverride::Auto);

    // Reject malformed inputs
    ClientStyleConfig rejected{};
    CHECK(!parseClientStyleJson("{", rejected));
    CHECK(!parseClientStyleJson("{\"darkEdge\": \"maybe\"}", rejected));
    CHECK(!parseClientStyleJson("{\"toggleKey\": \"NOT_A_KEY\"}", rejected));
    CHECK(!parseClientStyleJson("{\"widthScale\": 1.0} trailing", rejected));
}

void testTimedMarksAndPulse() {
    namespace fs = std::filesystem;
    using namespace glow::host;
    using namespace glow::core;

    CHECK(computeExpiryPulseAlpha(-10) == 0.0f);
    CHECK(computeExpiryPulseAlpha(0) == 0.0f);
    CHECK(computeExpiryPulseAlpha(2000) == 1.0f);
    CHECK(computeExpiryPulseAlpha(5000) == 1.0f);
    float minWave = 1.0f;
    float maxWave = 0.0f;
    for (int rem = 50; rem < 2000; rem += 50) {
        const float a = computeExpiryPulseAlpha(rem);
        CHECK(a >= 0.179f && a <= 1.001f);
        minWave = (std::min)(minWave, a);
        maxWave = (std::max)(maxWave, a);
    }
    CHECK(minWave < 0.35f && maxWave > 0.85f);

    CHECK(packPaletteEntry(0xAA, 0xBB, 0xCC, 1.0f) == 0x01AABBCCu);
    CHECK(packPaletteEntry(0xAA, 0xBB, 0xCC, 0.0f) == 0u);
    const uint32_t halfPacked = packPaletteEntry(0xAA, 0xBB, 0xCC, 0.5f);
    CHECK((halfPacked & 0x01FFFFFFu) == 0x01AABBCCu);
    const uint32_t alphaBits = (halfPacked >> 25u) & 127u;
    CHECK(alphaBits >= 62u && alphaBits <= 65u);

    const fs::path root = fs::temp_directory_path() / "glowbe_unit_test_ttl";
    fs::remove_all(root);
    fs::create_directories(root);

    const GlowPlayerKeyV1 alex{10, 20};
    const GlowTargetKeyV1 timedMob{GLOW_TARGET_ACTOR, 0, 111, 0};
    const GlowTargetKeyV1 permMob{GLOW_TARGET_ACTOR, 0, 222, 0};
    const GlowRgbV1       red{255, 0, 0};
    const GlowRgbV1       blue{0, 0, 255};
    const int64_t         t0 = 1000000;

    {
        MarkStorage store;
        store.reset(root);
        CHECK(store.ensureOpen());
        CHECK(store.mutateMarks(std::array{MarkKey{alex, timedMob}}, red, nullptr, t0 + 4000) == GLOW_OK);
        CHECK(store.mutateMarks(std::array{MarkKey{alex, permMob}}, blue, nullptr, 0) == GLOW_OK);

        GlowMarkInfoV1 info{};
        CHECK(store.readMarkInfo(alex, timedMob, &info, t0 + 1500) == GLOW_OK);
        CHECK(packRgb(info.color) == packRgb(red) && info.remaining_ms == 2500ull);
        CHECK(store.readMarkInfo(alex, permMob, &info, t0 + 1500) == GLOW_OK);
        CHECK(packRgb(info.color) == packRgb(blue) && info.remaining_ms == 0ull);
        store.close();
    }

    {
        MarkStorage store;
        store.reset(root);
        CHECK(store.ensureOpen());
        GlowRgbV1 colorOut{};
        CHECK(store.readMark(alex, timedMob, &colorOut, t0 + 3999) == GLOW_OK);
        CHECK(store.purgeExpiredMarks(t0 + 3999) == 0);
        CHECK(store.readMark(alex, timedMob, &colorOut, t0 + 4000) == GLOW_NOT_FOUND);
        const auto beforeRev = store.revision();
        CHECK(store.purgeExpiredMarks(t0 + 4000) == 1);
        CHECK(store.revision() > beforeRev);
        CHECK(store.readMark(alex, permMob, &colorOut, t0 + 999999) == GLOW_OK);
        store.close();
    }

    fs::remove_all(root);
}

void testAdvancedAutoRules() {
    namespace fs = std::filesystem;
    using namespace glow::host;
    using namespace glow::core;

    CHECK(normalizeEntityType("Skeleton") == std::optional<std::string>{"minecraft:skeleton"});
    CHECK(normalizeEntityType("custom:Boss_1") == std::optional<std::string>{"custom:boss_1"});
    CHECK(!normalizeEntityType("").has_value());
    CHECK(!normalizeEntityType("any").has_value());
    CHECK(!normalizeEntityType("bad type!").has_value());

    auto exprTag = parseAutoRuleExpression("glow_boss");
    CHECK(exprTag && exprTag->tag == "glow_boss" && canonicalAutoRuleKey(*exprTag) == "glow_boss");

    auto exprFull = parseAutoRuleExpression("\"type=skeleton,range=12,hp<=50%\"");
    CHECK(exprFull && exprFull->entityType == "minecraft:skeleton" && exprFull->maxDistance == 12.0f
          && exprFull->maxHealthPct == 50u);
    CHECK(!parseAutoRuleExpression("type=skeleton,hp<=150%").has_value());
    CHECK(!parseAutoRuleExpression("range=-5").has_value());
    CHECK(!parseAutoRuleExpression("unknown=1").has_value());

    const fs::path root = fs::temp_directory_path() / "glowbe_unit_test_v3_to_v4";
    fs::remove_all(root);
    const fs::path worldV3   = root / "worldV3";
    const fs::path worldRule = root / "worldRule";
    fs::create_directories(worldV3 / "glow");
    fs::create_directories(worldRule);

    const GlowPlayerKeyV1 alex{1, 10};
    const GlowPlayerKeyV1 sam{2, 20};
    const GlowPlayerKeyV1 all{};
    const GlowTargetKeyV1 mob1{GLOW_TARGET_ACTOR, 0, 901, 0};
    const GlowRgbV1       red{255, 0, 0};
    const GlowRgbV1       green{0, 255, 0};
    const GlowRgbV1       yellow{255, 255, 0};
    const GlowRgbV1       cyan{0, 255, 255};

    // Genuine schema v3 -> v4 upgrade preserving marks + tag_rules
    {
        sqlite3* db{};
        const auto dbPath = (worldV3 / "glow" / "state.sqlite3").u8string();
        CHECK(sqlite3_open_v2(reinterpret_cast<char const*>(dbPath.c_str()), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(
            db,
            "CREATE TABLE marks (viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL, target_kind INTEGER NOT NULL,"
            "target_a INTEGER NOT NULL, target_b INTEGER NOT NULL, rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
            "PRIMARY KEY(viewer_a, viewer_b, target_kind, target_a, target_b)) WITHOUT ROWID;"
            "CREATE TABLE settings (id INTEGER PRIMARY KEY CHECK(id=1),dark_edge INTEGER NOT NULL CHECK(dark_edge IN (0,1)),"
            "halo INTEGER NOT NULL CHECK(halo IN (0,1)),max_targets INTEGER NOT NULL CHECK(max_targets BETWEEN 1 AND 254));"
            "INSERT INTO settings VALUES (1,1,0,32);"
            "CREATE TABLE tag_rules (viewer_a INTEGER NOT NULL, viewer_b INTEGER NOT NULL,"
            "tag TEXT NOT NULL CHECK(length(tag) BETWEEN 1 AND 128),rgb INTEGER NOT NULL CHECK(rgb BETWEEN 0 AND 16777215),"
            "PRIMARY KEY(viewer_a, viewer_b, tag)) WITHOUT ROWID;"
            "INSERT INTO tag_rules VALUES (0,0,'legacy_tag',65535);"
            "CREATE TABLE glow_database_identity (singleton INTEGER PRIMARY KEY CHECK(singleton=1),part_a INTEGER NOT NULL,part_b INTEGER NOT NULL);"
            "INSERT INTO glow_database_identity VALUES (1,9,10);"
            "INSERT INTO marks VALUES (1,10,1,901,0,16711680);"
            "PRAGMA user_version=3;",
            nullptr,
            nullptr,
            nullptr
        ) == SQLITE_OK);
        sqlite3_close(db);

        MarkStorage store;
        store.reset(worldV3);
        CHECK(store.ensureOpen());
        GlowMarkInfoV1 info{};
        CHECK(store.readMarkInfo(alex, mob1, &info, 1000) == GLOW_OK);
        CHECK(packRgb(info.color) == packRgb(red) && info.remaining_ms == 0ull);
        auto migratedRules = store.loadAllAutoRules();
        CHECK(migratedRules && migratedRules->size() == 1 && migratedRules->front().ruleKey == "legacy_tag");
        std::array<std::string, 1> legacyTags{"legacy_tag"};
        CHECK(packRgb(*store.matchTagRule(sam, legacyTags)) == packRgb(cyan));
        store.close();
    }

    // Type + Range + HP precedence matching & bulk clear
    {
        MarkStorage store;
        store.reset(worldRule);
        CHECK(store.ensureOpen());
        AutoRuleSpec skelBase{};
        skelBase.entityType = "minecraft:skeleton";

        AutoRuleSpec skelRange{};
        skelRange.entityType  = "minecraft:skeleton";
        skelRange.maxDistance = 12.0f;

        AutoRuleSpec skelLowHp{};
        skelLowHp.entityType   = "minecraft:skeleton";
        skelLowHp.maxHealthPct = 50u;

        CHECK(store.mutateAutoRules(std::array{AutoRuleKey{all, skelBase}}, green) == GLOW_OK);
        CHECK(store.mutateAutoRules(std::array{AutoRuleKey{all, skelRange}}, yellow) == GLOW_OK);
        CHECK(store.mutateAutoRules(std::array{AutoRuleKey{alex, skelLowHp}}, red) == GLOW_OK);

        auto snapAlex = store.snapshotAutoRules(alex);
        auto snapSam  = store.snapshotAutoRules(sam);
        CHECK(!snapAlex.onlyTagRules && snapAlex.needsHealth);
        CHECK(!snapSam.onlyTagRules && !snapSam.needsHealth);

        const std::vector<std::string> noTags;
        // Alex low-HP skeleton -> viewer rule (red) overrides global rules
        auto hit1 = MarkStorage::matchAutoRuleSnapshot(snapAlex, noTags, "minecraft:skeleton", 25.0, 10, 20);
        CHECK(hit1 && packRgb(*hit1) == packRgb(red));
        // Sam near skeleton (5m <= 12m) -> higher-specificity range rule (yellow) beats bare type rule (green)
        auto hit2 = MarkStorage::matchAutoRuleSnapshot(snapSam, noTags, "skeleton", 144.0, 20, 20);
        CHECK(hit2 && packRgb(*hit2) == packRgb(yellow));
        // Sam far skeleton (13m > 12m) -> falls back to bare type rule (green)
        auto hit3 = MarkStorage::matchAutoRuleSnapshot(snapSam, noTags, "minecraft:skeleton", 169.0, 20, 20);
        CHECK(hit3 && packRgb(*hit3) == packRgb(green));

        size_t cleared{};
        CHECK(store.clearAutoRulesByType(all, "minecraft:skeleton", &cleared) == GLOW_OK && cleared == 2);
        auto remaining = store.loadAllAutoRules();
        CHECK(remaining && remaining->size() == 1);
        CHECK(store.clearAllAutoRules({}, &cleared) == GLOW_OK && cleared == 1);
        CHECK(!store.hasAutoRules());
        store.close();
    }

    fs::remove_all(root);
}

} // namespace

int main() {
    testColors();
    testSelection();
    testStorageAndJournals();
    testSyncCodec();
    testTagRules();
    testClientStyleConfig();
    testTimedMarksAndPulse();
    testAdvancedAutoRules();
    if (gFailures == 0) {
        std::cout << "[PASS] All core, storage, and sync tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << gFailures << " check(s) failed.\n";
    return 1;
}

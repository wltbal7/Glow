#include "core/ColorParser.h"
#include "core/MarkTypes.h"
#include "core/Selection.h"
#include "core/SyncCodec.h"
#include "host/MarkStorage.h"

#include <winsqlite/winsqlite3.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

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

} // namespace

int main() {
    testColors();
    testSelection();
    testStorageAndJournals();
    testSyncCodec();
    if (gFailures == 0) {
        std::cout << "[PASS] All core, storage, and sync tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << gFailures << " check(s) failed.\n";
    return 1;
}

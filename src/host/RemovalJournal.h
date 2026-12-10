#pragma once

#include <Windows.h>
#include <winsqlite/winsqlite3.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// Called with the authority's world mutex held.
namespace glow::host {

class ColdRemovalJournal;

class RemovalJournal {
    friend class ColdRemovalJournal;
    struct Close {
        void operator()(sqlite3* db) const { sqlite3_close(db); }
    };
    struct Finalize {
        void operator()(sqlite3_stmt* stmt) const { sqlite3_finalize(stmt); }
    };
    using Db    = std::unique_ptr<sqlite3, Close>;
    using Stmt  = std::unique_ptr<sqlite3_stmt, Finalize>;
    using Clock = std::chrono::steady_clock;
    static constexpr int applicationId = 0x474c5251;

    Db                      journal;
    using Key = std::array<sqlite3_int64, 2>;
    std::optional<Key>      worldKey;
    bool                    cold{};
    std::filesystem::path   folder;
    std::filesystem::path   explicitFile;
    std::set<sqlite3_int64> unsaved;
    bool                    pending{};
    Clock::time_point       next{};

    static Stmt statement(sqlite3* db, char const* sql) {
        sqlite3_stmt* raw{};
        if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK) return {};
        return Stmt{raw};
    }

    static bool execute(sqlite3* db, char const* sql) {
        return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }

    static bool databaseIdentity(std::filesystem::path const& database, Key& id) {
        HANDLE file = CreateFileW(
            database.c_str(),
            FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        if (file == INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION info{};
        const bool ok = GetFileInformationByHandle(file, &info) != FALSE;
        CloseHandle(file);
        if (!ok || !(info.nFileIndexHigh || info.nFileIndexLow)) return false;
        const auto index = (uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow;
        id               = {static_cast<sqlite3_int64>(info.dwVolumeSerialNumber), std::bit_cast<sqlite3_int64>(index)};
        return true;
    }

    static bool initialize(std::filesystem::path const& file, Key const& id) {
        sqlite3*   raw{};
        const auto rc = sqlite3_open16(file.c_str(), &raw);
        Db         db{raw};
        if (rc != SQLITE_OK
            || !execute(
                raw,
                "BEGIN IMMEDIATE; CREATE TABLE owner(part_a INTEGER NOT NULL,part_b INTEGER NOT NULL);"
                "CREATE TABLE removed(actor INTEGER PRIMARY KEY CHECK(actor<>0));"
                "PRAGMA application_id=0x474c5251; PRAGMA user_version=1;"
            )) {
            return false;
        }
        auto insert = statement(raw, "INSERT INTO owner VALUES(?1,?2)");
        return insert && sqlite3_bind_int64(insert.get(), 1, id[0]) == SQLITE_OK
            && sqlite3_bind_int64(insert.get(), 2, id[1]) == SQLITE_OK && sqlite3_step(insert.get()) == SQLITE_DONE
            && execute(raw, "COMMIT");
    }

    static bool publish(std::filesystem::path const& file, Key const& id) {
        wchar_t temp[MAX_PATH]{};
        if (!GetTempFileNameW(file.parent_path().c_str(), L"glr", 0, temp)) return false;
        if (initialize(temp, id) && MoveFileExW(temp, file.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        DeleteFileW(temp);
        return false;
    }

    bool open(bool create) {
        if (journal) return true;
        if (!cold && !worldKey) return false;
        Key        id   = worldKey.value_or(Key{});
        const auto file = !explicitFile.empty() ? explicitFile
                        : cold                  ? folder / "removed-cold-v1.sqlite3"
                                                : folder / ("removed-v1-" + std::to_string(id[0]) + "-" + std::to_string(id[1]) + ".sqlite3");
        std::error_code error;
        const bool      exists = std::filesystem::exists(file, error);
        if (error) return false;
        if (!exists && !create) {
            pending = false;
            return false;
        }
        if (cold && !databaseIdentity(folder / "state.sqlite3", id)) return false;
        if (!exists && !publish(file, id)) return false;
        {
            const auto attrs = GetFileAttributesW(file.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
                return false;
        }
        const auto name = file.u8string();
        sqlite3*   raw{};
        const int  flags = SQLITE_OPEN_READWRITE;
        const auto rc    = sqlite3_open_v2(reinterpret_cast<char const*>(name.c_str()), &raw, flags, nullptr);
        Db         db{raw};
        if (rc != SQLITE_OK) return false;
        auto version = statement(raw, "PRAGMA user_version");
        auto app     = statement(raw, "PRAGMA application_id");
        if (!version || sqlite3_step(version.get()) != SQLITE_ROW || sqlite3_column_int(version.get(), 0) != 1 || !app
            || sqlite3_step(app.get()) != SQLITE_ROW || sqlite3_column_int(app.get(), 0) != applicationId)
            return false;
        auto owner = statement(raw, "SELECT part_a,part_b FROM owner");
        if (!owner || sqlite3_step(owner.get()) != SQLITE_ROW || sqlite3_column_int64(owner.get(), 0) != id[0]
            || sqlite3_column_int64(owner.get(), 1) != id[1] || sqlite3_step(owner.get()) != SQLITE_DONE)
            return false;
        journal = std::move(db);
        return true;
    }

    bool store() {
        if (unsaved.empty()) return true;
        if (!open(true) || !execute(journal.get(), "BEGIN IMMEDIATE")) return false;
        auto insert = statement(journal.get(), "INSERT OR IGNORE INTO removed(actor) VALUES (?1)");
        bool ok     = bool(insert);
        for (auto id : unsaved) {
            if (!ok) break;
            ok = sqlite3_bind_int64(insert.get(), 1, id) == SQLITE_OK && sqlite3_step(insert.get()) == SQLITE_DONE;
            sqlite3_reset(insert.get());
        }
        insert.reset();
        if (ok && execute(journal.get(), "COMMIT")) {
            unsaved.clear();
            return true;
        }
        execute(journal.get(), "ROLLBACK");
        return false;
    }

public:
    void identify(sqlite3_int64 a, sqlite3_int64 b) { worldKey = Key{a, b}; }

    void reset(std::filesystem::path const& world = {}, bool startup = false) {
        explicitFile.clear();
        worldKey.reset();
        cold = startup;
        journal.reset();
        unsaved.clear();
        folder  = world.empty() ? world : world / "glow";
        pending = !folder.empty();
        next    = {};
    }

    bool record(sqlite3_int64 actor) {
        pending = true;
        unsaved.insert(actor);
        return store();
    }

    template <class Erase>
    bool flush(sqlite3* main, Erase erase) {
        next = {};
        retry(main, erase);
        return unsaved.empty();
    }

    template <class Erase>
    bool retry(sqlite3* main, Erase erase) {
        if (!pending || Clock::now() < next) return false;
        next = Clock::now() + std::chrono::seconds{1};
        if (!main) {
            store();
            return false;
        }
        bool anyErased = false;
        if (!store()) {
            for (auto i = unsaved.begin(); i != unsaved.end();) {
                if (!erase(main, *i)) return anyErased;
                anyErased = true;
                i         = unsaved.erase(i);
            }
        }
        if (!open(false) || !execute(journal.get(), "BEGIN IMMEDIATE")) return anyErased;
        auto rows            = statement(journal.get(), "SELECT actor FROM removed ORDER BY actor");
        bool mainTransaction = rows && execute(main, "BEGIN IMMEDIATE");
        bool ok              = mainTransaction;
        int  step            = SQLITE_ERROR;
        while (ok && (step = sqlite3_step(rows.get())) == SQLITE_ROW) {
            auto actor = sqlite3_column_int64(rows.get(), 0);
            ok         = actor != 0 && erase(main, actor);
        }
        rows.reset();
        ok = ok && step == SQLITE_DONE && execute(main, "COMMIT");
        if (mainTransaction && !ok) execute(main, "ROLLBACK");
        if (ok && execute(journal.get(), "DELETE FROM removed; COMMIT")) {
            pending = false;
            return true;
        }
        execute(journal.get(), "ROLLBACK");
        return anyErased;
    }
};

class ColdRemovalJournal {
    using Key   = RemovalJournal::Key;
    using Clock = std::chrono::steady_clock;
    std::filesystem::path       world;
    RemovalJournal              legacy;
    RemovalJournal              local;
    std::vector<RemovalJournal> restored;
    std::optional<Key>          logical;
    std::optional<Key>          physical;
    bool                        scanned{};
    bool                        needsWitness{};
    Clock::time_point           nextScan{};

    static std::string stem(Key const& owner) {
        return "removed-cold-v2-" + std::to_string(owner[0]) + "-" + std::to_string(owner[1]);
    }

    bool bindLocal() {
        if (physical) return true;
        Key id{};
        if (world.empty() || !RemovalJournal::databaseIdentity(world / "glow" / "state.sqlite3", id)) return false;
        physical           = id;
        local.worldKey     = id;
        local.explicitFile = world / "glow" / (stem(id) + ".sqlite3");
        return true;
    }

    static bool linkOrCopy(std::filesystem::path const& source, std::filesystem::path const& witness) {
        auto attrs = GetFileAttributesW(witness.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) return !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
        if (CreateHardLinkW(witness.c_str(), source.c_str(), nullptr)) return true;
        if (GetLastError() != ERROR_FILE_EXISTS && CopyFileW(source.c_str(), witness.c_str(), TRUE)) return true;
        attrs = GetFileAttributesW(witness.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    }

    bool ensureWitness() {
        if (!needsWitness) return true;
        if (!bindLocal()) return false;
        auto       witness = local.explicitFile;
        witness.replace_extension(".origin");
        const auto db = world / "glow" / "state.sqlite3";
        if (!linkOrCopy(db, witness)) return false;
        const auto wal   = world / "glow" / "state.sqlite3-wal";
        const auto attrs = GetFileAttributesW(wal.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES && GetLastError() != ERROR_FILE_NOT_FOUND) return false;
        if (attrs != INVALID_FILE_ATTRIBUTES && !linkOrCopy(wal, witness.native() + L"-wal")) return false;
        needsWitness = false;
        return true;
    }

    static std::optional<Key> readKey(std::filesystem::path const& file, char const* sql) {
        const auto name = file.u8string();
        sqlite3*   raw{};
        const auto rc = sqlite3_open_v2(reinterpret_cast<char const*>(name.c_str()), &raw, SQLITE_OPEN_READONLY, nullptr);
        RemovalJournal::Db db{raw};
        if (rc != SQLITE_OK) return {};
        auto s = RemovalJournal::statement(raw, sql);
        if (!s || sqlite3_step(s.get()) != SQLITE_ROW || sqlite3_column_type(s.get(), 0) != SQLITE_INTEGER
            || sqlite3_column_type(s.get(), 1) != SQLITE_INTEGER)
            return {};
        Key key{sqlite3_column_int64(s.get(), 0), sqlite3_column_int64(s.get(), 1)};
        if (sqlite3_step(s.get()) != SQLITE_DONE) return {};
        return key;
    }

    std::optional<bool> matchesWitness(std::filesystem::path const& witness, Key const& owner) const {
        Key        witnessId{};
        const auto attrs = GetFileAttributesW(witness.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES)
            return GetLastError() == ERROR_FILE_NOT_FOUND ? std::optional<bool>{false} : std::nullopt;
        if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        if (!RemovalJournal::databaseIdentity(witness, witnessId)) return {};
        if (witnessId == *physical) return true;
        if (witnessId == owner) return false;
        auto proof = readKey(witness, "SELECT part_a,part_b FROM glow_database_identity WHERE singleton=1");
        if (!proof) return {};
        return proof == logical;
    }

    bool discover() {
        const auto                          dir = world / "glow";
        std::error_code                     ec;
        bool                                complete = true;
        std::filesystem::directory_iterator it(dir, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            auto const& path = it->path();
            if (path.extension() != ".sqlite3" || !path.filename().native().starts_with(L"removed-cold-v2-")
                || path == local.explicitFile)
                continue;
            const auto owner = readKey(path, "SELECT part_a,part_b FROM owner");
            if (!owner) {
                complete = false;
                continue;
            }
            if (path.stem() != stem(*owner)) continue;
            auto witness = path;
            witness.replace_extension(".origin");
            const auto matches = matchesWitness(witness, *owner);
            if (!matches) {
                complete = false;
                continue;
            }
            if (!*matches) continue;
            RemovalJournal copy;
            copy.reset(world);
            copy.worldKey     = owner;
            copy.explicitFile = path;
            restored.push_back(std::move(copy));
        }
        return !ec && complete;
    }

public:
    void reset(std::filesystem::path const& dir = {}) {
        world = dir;
        legacy.reset(dir, true);
        local.reset(dir);
        restored.clear();
        logical.reset();
        physical.reset();
        scanned      = false;
        needsWitness = false;
        nextScan     = {};
    }

    void identify(sqlite3_int64 a, sqlite3_int64 b) { logical = Key{a, b}; }

    bool record(sqlite3_int64 actor) {
        local.pending = true;
        local.unsaved.insert(actor);
        needsWitness        = true;
        const bool portable = ensureWitness();
        return physical && local.store() && portable;
    }

    template <class Erase>
    bool retry(sqlite3* main, Erase erase) {
        bool anyErased = false;
        if (main) anyErased = legacy.retry(main, erase) || anyErased;
        if (needsWitness) {
            ensureWitness();
            if (physical) local.store();
        }
        if (!main || !logical || !bindLocal()) return anyErased;
        if (!scanned && Clock::now() >= nextScan) {
            nextScan = Clock::now() + std::chrono::seconds{1};
            restored.clear();
            scanned = discover();
        }
        anyErased = local.retry(main, erase) || anyErased;
        for (auto& copy : restored) {
            anyErased = copy.retry(main, erase) || anyErased;
        }
        return anyErased;
    }

    template <class Erase>
    bool flush(sqlite3* main, Erase erase) {
        local.next = {};
        for (auto& copy : restored) copy.next = {};
        retry(main, erase);
        const bool saved = bindLocal() ? local.flush(main, erase) : local.unsaved.empty();
        return legacy.flush(main, erase) && saved && (!needsWitness || (main && !local.pending));
    }
};

} // namespace glow::host

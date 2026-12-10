#pragma once

#include "core/MarkTypes.h"
#include "host/RemovalJournal.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace glow::host {

/// Self-contained SQLite + in-memory index store for world marks and settings.
/// Callers must hold their world mutex across calls.
class MarkStorage {
public:
    using LogCallback = std::function<void(bool isError, std::string_view message)>;

    MarkStorage()  = default;
    ~MarkStorage() = default;

    MarkStorage(MarkStorage const&)            = delete;
    MarkStorage& operator=(MarkStorage const&) = delete;

    void reset(std::filesystem::path const& worldFolder = {});
    bool ensureOpen(LogCallback const& log = {});
    void close(LogCallback const& log = {});

    [[nodiscard]] bool                  isOpen() const noexcept { return static_cast<bool>(mDb); }
    [[nodiscard]] std::filesystem::path const& folder() const noexcept { return mFolder; }
    [[nodiscard]] core::OutlineSettings const& settings() const noexcept { return mSettings; }
    [[nodiscard]] uint64_t              revision() const noexcept { return mRevision; }

    uint32_t mutateMarks(
        std::span<core::MarkKey const> rows,
        std::optional<GlowRgbV1>       color,
        size_t*                        changed = nullptr
    );
    uint32_t readMark(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1* output) const;

    std::optional<std::vector<core::StoredMark>> loadViewerMarks(GlowPlayerKeyV1 viewer) const;
    bool updateSettings(core::OutlineSettings updated);

    /// Erases marks for a permanently removed non-player actor, falling back to journals if locked/cold.
    /// Returns true if erased directly or durably journaled.
    bool forgetActor(int64_t actorRawId);

    /// Retries any pending journaled removals when open.
    void retryPendingRemovals();

private:
    struct CloseDatabase {
        void operator()(sqlite3* database) const { sqlite3_close(database); }
    };
    using Database = std::unique_ptr<sqlite3, CloseDatabase>;

    bool reloadIndexFromDb();
    void retryRemovalsInternal();

    Database                              mDb;
    RemovalJournal                        mRemovalJournal;
    ColdRemovalJournal                    mColdRemovalJournal;
    core::OutlineSettings                 mSettings{};
    std::filesystem::path                 mFolder;
    std::chrono::steady_clock::time_point mNextAttempt{};
    uint64_t                              mRevision{1};

    using ViewerMap = std::map<core::TargetIdentity, GlowRgbV1>;
    std::map<core::ViewerIdentity, ViewerMap> mMarksByViewer;
};

} // namespace glow::host

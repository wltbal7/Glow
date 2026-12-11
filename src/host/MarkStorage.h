#pragma once

#include "core/BlockOutline.h"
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
#include <unordered_map>
#include <vector>

namespace glow::host {

/// Self-contained SQLite + in-memory index store for world marks, auto-rules, and settings.
/// Callers must hold their world mutex across calls.
class MarkStorage {
public:
    using LogCallback = std::function<void(bool isError, std::string_view message)>;

    struct MarkEntry {
        GlowRgbV1 color{};
        int64_t   expiresAtMs{0};
    };

    struct AutoRuleEntry {
        std::string        ruleKey;
        core::AutoRuleSpec spec;
        GlowRgbV1          color{};
    };

    struct AutoRuleSnapshot {
        std::vector<AutoRuleEntry> viewerRules;
        std::vector<AutoRuleEntry> globalRules;
        bool                       onlyTagRules{true};
        bool                       needsHealth{false};

        [[nodiscard]] bool empty() const noexcept { return viewerRules.empty() && globalRules.empty(); }
    };

    struct BlockAutoRuleEntry {
        std::string             ruleKey;
        core::BlockAutoRuleSpec spec;
        GlowRgbV1               color{};
    };

    struct BlockAutoRuleSnapshot {
        std::vector<BlockAutoRuleEntry> viewerRules;
        std::vector<BlockAutoRuleEntry> globalRules;
        float                           maxRadius{0.0f};

        [[nodiscard]] bool empty() const noexcept { return viewerRules.empty() && globalRules.empty(); }
    };

    struct TagRuleSnapshot {
        std::map<std::string, GlowRgbV1> viewerRules;
        std::map<std::string, GlowRgbV1> globalRules;

        [[nodiscard]] bool empty() const noexcept { return viewerRules.empty() && globalRules.empty(); }
    };

    MarkStorage()  = default;
    ~MarkStorage() = default;

    MarkStorage(MarkStorage const&)            = delete;
    MarkStorage& operator=(MarkStorage const&) = delete;

    void reset(std::filesystem::path const& worldFolder = {});
    bool ensureOpen(LogCallback const& log = {});
    void close(LogCallback const& log = {});

    [[nodiscard]] bool                        isOpen() const noexcept { return static_cast<bool>(mDb); }
    [[nodiscard]] std::filesystem::path const& folder() const noexcept { return mFolder; }
    [[nodiscard]] core::OutlineSettings const& settings() const noexcept { return mSettings; }
    [[nodiscard]] uint64_t                    revision() const noexcept { return mRevision; }
    [[nodiscard]] uint64_t                    blockRevision() const noexcept { return mBlockRevision; }
    [[nodiscard]] bool                        hasAutoRules() const noexcept { return !mAutoRulesByViewer.empty(); }
    [[nodiscard]] bool                        hasTagRules() const noexcept { return hasAutoRules(); }
    [[nodiscard]] bool                        hasBlockAutoRules() const noexcept { return !mBlockAutoRulesByViewer.empty(); }
    [[nodiscard]] bool                        hasAnyBlockMarksAt(core::BlockCoordKey const& pos) const noexcept {
        return mBlockMarksByPos.contains(pos);
    }

    uint32_t mutateMarks(
        std::span<core::MarkKey const> rows,
        std::optional<GlowRgbV1>       color,
        size_t*                        changed     = nullptr,
        int64_t                        expiresAtMs = 0
    );
    uint32_t readMark(
        GlowPlayerKeyV1 viewer,
        GlowTargetKeyV1 target,
        GlowRgbV1*      output,
        int64_t         nowEpochMs = core::nowEpochMs()
    ) const;
    uint32_t readMarkInfo(
        GlowPlayerKeyV1 viewer,
        GlowTargetKeyV1 target,
        GlowMarkInfoV1* output,
        int64_t         nowEpochMs = core::nowEpochMs()
    ) const;
    size_t purgeExpiredMarks(int64_t nowEpochMs = core::nowEpochMs());

    uint32_t mutateAutoRules(
        std::span<core::AutoRuleKey const> rows,
        std::optional<GlowRgbV1>           color,
        size_t*                            changed = nullptr
    );
    uint32_t clearAutoRulesByType(
        std::optional<GlowPlayerKeyV1> viewer,
        std::string_view               normalizedType,
        size_t*                        changed = nullptr
    );
    uint32_t clearAllAutoRules(
        std::span<GlowPlayerKeyV1 const> viewers,
        size_t*                          changed = nullptr
    );

    uint32_t mutateTagRules(
        std::span<core::TagRuleKey const> rows,
        std::optional<GlowRgbV1>          color,
        size_t*                           changed = nullptr
    );

    std::optional<std::vector<core::StoredMark>> loadViewerMarks(
        GlowPlayerKeyV1 viewer,
        int64_t         nowEpochMs = core::nowEpochMs()
    ) const;
    std::optional<std::vector<core::StoredAutoRule>> loadAllAutoRules() const;
    std::optional<std::vector<core::StoredTagRule>>  loadAllTagRules() const;

    AutoRuleSnapshot snapshotAutoRules(GlowPlayerKeyV1 viewer) const;
    TagRuleSnapshot  snapshotTagRules(GlowPlayerKeyV1 viewer) const;

    static std::optional<GlowRgbV1> matchAutoRuleSnapshot(
        AutoRuleSnapshot const&      snapshot,
        std::span<std::string const> actorTags,
        std::string_view             actorTypeName,
        std::optional<double>        distanceSq,
        std::optional<int>           health,
        std::optional<int>           maxHealth
    );
    std::optional<GlowRgbV1> matchTagRule(
        GlowPlayerKeyV1              viewer,
        std::span<std::string const> actorTags
    ) const;
    static std::optional<GlowRgbV1> matchTagRuleSnapshot(
        TagRuleSnapshot const&       snapshot,
        std::span<std::string const> actorTags
    );

    uint32_t mutateBlockMarks(
        std::span<core::BlockMarkKey const> rows,
        std::optional<GlowRgbV1>            color,
        size_t*                             changed     = nullptr,
        int64_t                             expiresAtMs = 0
    );
    uint32_t clearBlockMarksAtPos(core::BlockCoordKey const& pos, size_t* changed = nullptr);
    uint32_t clearBlockMarksInArea(
        std::span<GlowPlayerKeyV1 const> viewers,
        core::BlockCoordKey const&       minPos,
        core::BlockCoordKey const&       maxPos,
        size_t*                          changed = nullptr
    );
    uint32_t clearAllBlockMarks(
        std::span<GlowPlayerKeyV1 const> viewers,
        size_t*                          changed = nullptr
    );
    uint32_t readBlockMarkInfo(
        GlowPlayerKeyV1            viewer,
        core::BlockCoordKey const& pos,
        GlowMarkInfoV1*            output,
        int64_t                    nowEpochMs = core::nowEpochMs()
    ) const;
    size_t purgeExpiredBlockMarks(int64_t nowEpochMs = core::nowEpochMs());

    uint32_t mutateBlockAutoRules(
        std::span<core::BlockAutoRuleKey const> rows,
        std::optional<GlowRgbV1>                color,
        size_t*                                 changed = nullptr
    );
    uint32_t clearBlockAutoRulesByType(
        std::optional<GlowPlayerKeyV1> viewer,
        std::string_view               normalizedBlockType,
        size_t*                        changed = nullptr
    );
    uint32_t clearAllBlockAutoRules(
        std::span<GlowPlayerKeyV1 const> viewers,
        size_t*                          changed = nullptr
    );

    std::optional<std::vector<core::StoredBlockMark>> loadViewerBlockMarks(
        GlowPlayerKeyV1 viewer,
        int64_t         nowEpochMs = core::nowEpochMs()
    ) const;
    std::optional<std::vector<core::StoredBlockAutoRule>> loadAllBlockAutoRules() const;
    BlockAutoRuleSnapshot                                 snapshotBlockAutoRules(GlowPlayerKeyV1 viewer) const;
    static std::optional<GlowRgbV1> matchBlockAutoRuleSnapshot(
        BlockAutoRuleSnapshot const& snapshot,
        std::string_view             normalizedBlockType,
        double                       distanceSq
    );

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
    void reloadBlockPosIndexLocked();
    void recomputeNextExpiryLocked() noexcept;
    void recomputeNextBlockExpiryLocked() noexcept;

    Database                              mDb;
    RemovalJournal                        mRemovalJournal;
    ColdRemovalJournal                    mColdRemovalJournal;
    core::OutlineSettings                 mSettings{};
    std::filesystem::path                 mFolder;
    std::chrono::steady_clock::time_point mNextAttempt{};
    uint64_t                              mRevision{1};
    uint64_t                              mBlockRevision{1};
    int64_t                               mNextExpiryMs{0};
    int64_t                               mNextBlockExpiryMs{0};

    using ViewerMap        = std::map<core::TargetIdentity, MarkEntry>;
    using AutoRuleMap      = std::map<std::string, AutoRuleEntry>;
    using BlockViewerMap   = std::map<core::BlockCoordKey, MarkEntry>;
    using BlockAutoRuleMap = std::map<std::string, BlockAutoRuleEntry>;
    std::map<core::ViewerIdentity, ViewerMap>        mMarksByViewer;
    std::map<core::ViewerIdentity, AutoRuleMap>      mAutoRulesByViewer;
    std::map<core::ViewerIdentity, BlockViewerMap>   mBlockMarksByViewer;
    std::map<core::ViewerIdentity, BlockAutoRuleMap> mBlockAutoRulesByViewer;
    std::unordered_map<core::BlockCoordKey, std::vector<core::ViewerIdentity>, core::BlockCoordHash> mBlockMarksByPos;
};

} // namespace glow::host

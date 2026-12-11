#pragma once

#include "core/MarkTypes.h"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace glow::core {

inline constexpr uint32_t kSyncPacketRows           = 128;
inline constexpr uint32_t kSyncBeginSnapshot        = 1u << 0;
inline constexpr uint32_t kSyncEndBatch             = 1u << 1;
inline constexpr uint32_t kSyncDarkEdgeFlag         = 1u << 2;
inline constexpr uint32_t kSyncHaloFlag             = 1u << 3;
inline constexpr uint32_t kSyncBlockMergeFlag       = 1u << 2;
inline constexpr uint32_t kSyncBlockClearOnBreakFlag = 1u << 3;

struct RuntimeBinding {
    uint64_t runtimeId{};
    uint32_t rgb{};

    bool operator==(RuntimeBinding const&) const = default;
};

struct RuntimeWorldView {
    OutlineSettings                settings{};
    std::map<int64_t, RuntimeBinding> marks;
};

struct BlockRuntimeBinding {
    uint32_t rgb{};
    uint64_t remainingMs{};

    bool operator==(BlockRuntimeBinding const&) const = default;
};

struct BlockRuntimeChange {
    BlockCoordKey       pos{};
    BlockRuntimeBinding binding{};
};

struct BlockWorldView {
    bool                                         blockMerge{true};
    bool                                         blockClearOnBreak{true};
    std::map<BlockCoordKey, BlockRuntimeBinding> blocks;
};

struct RuntimeChange {
    int64_t        actor{};
    RuntimeBinding binding{};
};

struct PersistentChange {
    GlowTargetKeyV1 target{};
    uint32_t        rgb{};
};

using PersistentMarks = std::map<TargetIdentity, uint32_t>;

/// Result of applying an ordered snapshot/delta batch on a client replica.
enum class SyncBatchStatus : uint8_t {
    Ignored,       // Wrong nonce or stale/duplicate sequence
    GapDetected,   // Sequence gap or missing initial snapshot -> caller must restart session
    FragmentAdded, // Batch fragment accepted, awaiting endBatch
    Committed      // Complete snapshot/delta committed
};

/// Pure state machine for applying ordered snapshot/delta batches (runtime bindings).
template <typename ViewMap, typename ApplyChangeFn>
SyncBatchStatus applyOrderedBatch(
    uint64_t                expectedNonce,
    uint64_t                packetNonce,
    uint64_t                packetSequence,
    uint32_t                packetFlags,
    uint64_t&               lastSequence,
    std::optional<ViewMap>& currentView,
    std::optional<ViewMap>& incomingView,
    ApplyChangeFn&&         applyFn
) {
    if (!expectedNonce || packetNonce != expectedNonce || packetSequence <= lastSequence) {
        return SyncBatchStatus::Ignored;
    }
    const bool isSnapshot = (packetFlags & kSyncBeginSnapshot) != 0;
    if (packetSequence != lastSequence + 1 || (!currentView && !incomingView && !isSnapshot)) {
        return SyncBatchStatus::GapDetected;
    }
    if (isSnapshot) {
        incomingView.emplace();
    } else if (!incomingView) {
        incomingView.emplace(*currentView);
    }
    applyFn(*incomingView);
    lastSequence = packetSequence;
    if (packetFlags & kSyncEndBatch) {
        currentView = std::move(*incomingView);
        incomingView.reset();
        return SyncBatchStatus::Committed;
    }
    return SyncBatchStatus::FragmentAdded;
}

inline std::vector<RuntimeChange> computeRuntimeDiff(
    RuntimeWorldView const& previous,
    RuntimeWorldView const& current
) {
    std::vector<RuntimeChange> changes;
    for (auto const& [actor, binding] : current.marks) {
        auto it = previous.marks.find(actor);
        if (it == previous.marks.end() || it->second != binding) {
            changes.push_back({actor, binding});
        }
    }
    for (auto const& [actor, ignored] : previous.marks) {
        (void)ignored;
        if (!current.marks.contains(actor)) {
            changes.push_back({actor, {0, kEraseMarkSentinel}});
        }
    }
    return changes;
}

inline std::pair<PersistentMarks, std::vector<PersistentChange>> computePersistentDiff(
    PersistentMarks const&       previous,
    std::vector<StoredMark> const& marks
) {
    PersistentMarks               current;
    std::vector<PersistentChange> changes;
    for (auto const& mark : marks) {
        const auto id  = targetIdentity(mark.target);
        const auto rgb = packRgb(mark.color);
        current.emplace(id, rgb);
        auto it = previous.find(id);
        if (it == previous.end() || it->second != rgb) {
            changes.push_back({mark.target, rgb});
        }
    }
    for (auto const& [id, ignored] : previous) {
        (void)ignored;
        if (!current.contains(id)) {
            auto const [kind, first, second] = id;
            changes.push_back({{kind, 0, first, second}, kEraseMarkSentinel});
        }
    }
    return {std::move(current), std::move(changes)};
}

} // namespace glow::core

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace glow::core {

/// Selects up to `maxTargets` candidates ordered by ascending `distanceSquared`,
/// breaking ties deterministically by ascending `id`.
template <typename Candidate, typename GetDistance, typename GetId>
void selectNearestMarks(
    std::vector<Candidate>& candidates,
    uint32_t                maxTargets,
    GetDistance&&           getDistance,
    GetId&&                 getId
) {
    const size_t limit = std::min(candidates.size(), static_cast<size_t>(maxTargets));
    auto         less  = [&](Candidate const& a, Candidate const& b) {
        const float daRaw = getDistance(a);
        const float dbRaw = getDistance(b);
        const float da    = std::isfinite(daRaw) ? daRaw : std::numeric_limits<float>::infinity();
        const float db    = std::isfinite(dbRaw) ? dbRaw : std::numeric_limits<float>::infinity();
        if (da != db) return da < db;
        return getId(a) < getId(b);
    };
    if (limit < candidates.size()) {
        std::ranges::partial_sort(candidates, candidates.begin() + static_cast<std::ptrdiff_t>(limit), less);
        candidates.resize(limit);
    } else {
        std::ranges::sort(candidates, less);
    }
}

} // namespace glow::core

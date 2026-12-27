#include "CorouteParallel.h"
#include <algorithm>

namespace native3d {
namespace coroute {

bool groupFootprintsConflict(const GroupFootprint& a, const GroupFootprint& b,
                             int64_t boxMargin) {
    for (int na : a.nets)
        for (int nb : b.nets)
            if (na == nb) return true;
    for (int sa : a.hbtSites)
        for (int sb : b.hbtSites)
            if (sa == sb) return true;
    if (a.hasBox && b.hasBox) {
        // Spatial separation is a conservative sufficient condition for wire/
        // via resource independence; equality on an axis is treated as
        // overlapping because boundary tracks can be shared.
        const int64_t aLow0 = int64_t(a.low[0]) - boxMargin;
        const int64_t aLow1 = int64_t(a.low[1]) - boxMargin;
        const int64_t aHigh0 = int64_t(a.high[0]) + boxMargin;
        const int64_t aHigh1 = int64_t(a.high[1]) + boxMargin;
        const int64_t bLow0 = int64_t(b.low[0]);
        const int64_t bLow1 = int64_t(b.low[1]);
        const int64_t bHigh0 = int64_t(b.high[0]);
        const int64_t bHigh1 = int64_t(b.high[1]);
        if (aLow0 <= bHigh0 && bLow0 <= aHigh0 &&
            aLow1 <= bHigh1 && bLow1 <= aHigh1)
            return true;
    }
    return false;
}

std::vector<std::vector<size_t>> planNonConflictingGroupBatches(
    const std::vector<GroupFootprint>& groups, int64_t boxMargin) {
    std::vector<std::vector<size_t>> batches;
    std::vector<size_t> order(groups.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    // Deterministic largest-first packing keeps batches compact while the
    // commit order remains the original group order.
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return groups[a].nets.size() > groups[b].nets.size() || 
               (groups[a].nets.size() == groups[b].nets.size() && a < b);
    });
    for (size_t gi : order) {
        bool placed = false;
        for (auto& batch : batches) {
            bool conflict = false;
            for (size_t bi : batch)
                if (groupFootprintsConflict(groups[bi], groups[gi], boxMargin)) {
                    conflict = true; break;
                }
            if (!conflict) {
                batch.push_back(gi);
                placed = true;
                break;
            }
        }
        if (!placed) batches.push_back({gi});
    }
    for (auto& batch : batches) std::sort(batch.begin(), batch.end());
    std::stable_sort(batches.begin(), batches.end(), [](const auto& a, const auto& b) {
        if (a.empty() || b.empty()) return !a.empty();
        return a.front() < b.front();
    });
    return batches;
}

}  // namespace coroute
}  // namespace native3d

#pragma once
// Safe non-conflicting group batch planner for Stage-3/Stage-4 cross-net
// collaborative solving.  Two groups are independent when their net sets,
// HBT site sets and expanded bounding boxes are pairwise disjoint; only such
// groups may prepare/search candidates concurrently.  All candidate results
// are still committed serially through RoutingGraph::replaceGroup validation,
// so a stale candidate can never violate capacity or HBT exclusivity.
#include "JdagTypes.h"
#include <cstdint>
#include <vector>

namespace native3d {
namespace coroute {

struct GroupFootprint {
    std::vector<int> nets;
    std::vector<int> hbtSites;
    XY low{{0, 0}};
    XY high{{0, 0}};
    bool hasBox = false;
};

bool groupFootprintsConflict(const GroupFootprint& a, const GroupFootprint& b,
                             int64_t boxMargin);
std::vector<std::vector<size_t>> planNonConflictingGroupBatches(
    const std::vector<GroupFootprint>& groups, int64_t boxMargin);

}  // namespace coroute
}  // namespace native3d

#pragma once
#include "JdagTypes.h"
#include "MedianRegion.h"

namespace native3d {

// Deterministic L1 rectangle / eight-region ordering.  The reported candidate
// width bounds the query, never the physical HBT site count.
struct PortalCandidates {
    std::vector<int> sites;
    size_t legal = 0, visited = 0;
    bool truncated = false;
    std::set<Resource> blocked;
};

MedianRegion unitTreeRegion(const std::vector<MedianRegion>& children);
PortalCandidates hbtCandidates(const RoutingGraph&, int net, const MedianRegion&,
                               size_t count, const ResourceReadView*, const Deadline&,
                               const std::set<int>* forced = nullptr);

}  // namespace native3d

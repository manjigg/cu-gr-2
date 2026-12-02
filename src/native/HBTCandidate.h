#pragma once
#include "PatternSearch.h"
#include "MedianRegion.h"
namespace native3d {
MedianRegion unitTreeRegion(const std::vector<MedianRegion>& children);
struct PortalCandidates {
    std::vector<int> sites;
    size_t legal=0,visited=0;
    bool truncated=false;
    std::set<Resource> blocked;
};
// Deterministic L1 rectangle / eight-region ordering; count bounds candidate width only.
PortalCandidates hbtCandidates(const RoutingGraph&,int,const MedianRegion&,size_t count,
                              const ResourceReadView*,const Deadline&);
}

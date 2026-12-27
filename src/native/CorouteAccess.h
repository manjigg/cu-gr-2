#pragma once
// Joint multi-root pin-access selection and FLUTE-ordered flexible terminal
// groups used by the Stage-1/Stage-4 route construction paths.
#include "JdagTypes.h"
#include "RoutingGraph.h"
#include <memory>
#include <vector>

namespace native3d {
std::vector<std::vector<GRPoint>> jointPatternAccess(
    const RoutingGraph& graph, int die,
    const std::vector<std::vector<GRPoint>>& access,
    double wireWeight, double viaWeight);
std::vector<std::vector<GRPoint>> fluteOrderedTerminals(
    const RoutingGraph& graph, int net,
    const std::shared_ptr<const ProjectedTopology>& topoPtr);
}  // namespace native3d

#pragma once
// Route-tree normalization (cycle elimination, leaf pruning, connectivity and
// terminal-access preservation) shared by the Stage-1/Stage-3/Stage-4 paths.
#include "JdagTypes.h"
#include "RoutingGraph.h"

namespace native3d {
bool normalizeRouteSlow(const RoutingGraph& graph, int net, Route& route);
bool normalizeRoute(const RoutingGraph& graph, int net, Route& route);
}  // namespace native3d

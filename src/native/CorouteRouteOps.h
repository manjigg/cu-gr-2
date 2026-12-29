#pragma once
// Route-tree normalization (cycle elimination, leaf pruning, connectivity and
// terminal-access preservation) shared by the Stage-1/Stage-3/Stage-4 paths.
#include "JdagTypes.h"
#include "RoutingGraph.h"
#include <functional>

namespace native3d {
using RouteTerminalAccess = std::vector<std::vector<GRPoint>>;

bool normalizeRouteSlow(const RoutingGraph& graph, int net, Route& route);
bool normalizeRoute(const RoutingGraph& graph, int net, Route& route);

// Graph-independent cores used by the implementations above and by lightweight
// unit tests.  Refinement never adds edges: inputTree is the original connected
// tree, route is the legacy first-access result, and edgeCost supplies the full
// route objective (normally RoutingGraph::cost).
bool normalizeRouteTopology(const RouteTerminalAccess& terminals, Route& route);
void refineRouteAccessPoints(const RouteTerminalAccess& terminals, const Route& inputTree,
                             Route& route,
                             const std::function<double(const Edges&)>& edgeCost);
Json accessRefinementProfile();
}  // namespace native3d

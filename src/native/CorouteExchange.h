#pragma once
// Unified dynamic resource prices and demand-driven multi-network resource
// exchange support for F2F-CoRoute.
//
// Prices are search guidance only: RoutingGraph adds extraPrice() inside
// stepCost/evaluateCompact but never inside PreparedRoute::cost()/baseCost(),
// so final physical evaluation remains the fixed unified wire/via/HBT cost.
#include "CorouteMath.h"
#include "CorouteOptimizer.h"
#include "DualForest.h"
#include "JdagTypes.h"
#include "RoutingGraph.h"
#include <string>
#include <unordered_map>
#include <vector>

namespace native3d {
namespace coroute {

struct DynamicPriceState {
    std::unordered_map<Resource, double> price;
    size_t updates = 0;
    size_t pricedResources = 0;
    double maxPrice = 0.0;
    double lastUpdateSeconds = 0.0;

    void reset();
    double update(const RoutingGraph& graph, double eta, double decay,
                  double ceiling, double saturation,
                  const std::unordered_map<Resource, double>& extraPressure = {});
    void apply(RoutingGraph& graph) const;
    double get(Resource r) const {
        auto it = price.find(r);
        return it == price.end() ? 0.0 : it->second;
    }
};

struct ExchangeCandidate {
    Route route{GRPoint(0, 0, 0, 0), {}};
    PreparedRoute prepared;
    double cost = 0.0;
    double pricedCost = 0.0;
    std::string method;
    std::vector<int> blockers;
    std::vector<Resource> contested;
    bool reverse = false;
    bool desired = false;
};

struct ExchangeStats {
    size_t groups = 0;
    size_t desires = 0;
    size_t reverseCalls = 0;
    size_t reverseCandidates = 0;
    size_t desireCandidates = 0;
    size_t timeoutCount = 0;
    size_t candidateBuilds = 0;
};

// Active exchange candidate generation for a small group of currently routed
// nets.  For each net A, a "desire" route is constructed under the group view
// (group's old routes logically released).  Resources used by A's desire route
// that are owned by another group member B become contested requirements.  A
// reverse candidate for B is then generated under B's group view with high
// search prices on those contested resources (and, when enabled, by invoking
// the Stage-2 dual-forest constructor for HBT move/local/borrow alternatives),
// requiring B's replacement route not to use the contested resources.
// All returned candidates are already prepared/validated under the group view;
// the caller still performs the joint 0-1 assignment and atomic replaceGroup.
void generateActiveExchangeCandidates(
    RoutingGraph& graph, const std::vector<int>& group,
    const std::vector<Route>& oldRoutes,
    const std::vector<PreparedRoute>& oldPrepared,
    const Deadline& parent, double netSeconds,
    const CoRouteConfig& cfg, const DynamicPriceState& basePrices,
    std::vector<std::vector<ExchangeCandidate>>& additions,
    ExchangeStats& stats,
    const std::unordered_map<int, double>* netTimeScales = nullptr);

}  // namespace coroute
}  // namespace native3d

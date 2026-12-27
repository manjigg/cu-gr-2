#pragma once
#include "CorouteMath.h"
#include "JdagTypes.h"
#include "MultiDieDesign.h"
#include <map>
#include <string>
#include <vector>

namespace native3d {
namespace coroute {

struct CoRouteConfig {
    bool enabled = false;
    bool resource_analysis = false;
    bool dual_forest = false;
    bool die_borrowing = false;
    bool high_order_hbt = false;
    bool synergy_enabled = true;
    bool rank_compression = false;
    bool joint_assignment = false;
    bool opportunity_cost = false;
    bool dynamic_pricing = false;
    bool dual_pruning = false;
    bool learned_ranking = false;
    bool hgnn = false;
    bool subtree_refinement = false;
    bool failure_expansion = true;
    bool local_path_reuse = true;
    bool incremental_reconnect = true;
    bool feedback_loop = true;
    bool local_pattern_all = true;
    bool dynamic_prices = true;
    bool exchange_enabled = true;
    bool parallel_execution = false;
    bool parallel_groups = true;
    // Additional Stage-1 landing/access co-optimization switch (part of the
    // unified access-resource model; disabled for the pure baseline).
    bool landing_access = false;

    double dual_seconds = 6.0;
    double borrow_seconds = 2.0;
    double joint_seconds = 6.0;
    double subtree_seconds = 8.0;
    int max_access = 8;
    int max_access_pins = 8;
    int dual_max_nets = 160;
    int dual_max_order = 4;
    int dual_max_transition_combos = 8;
    int dual_site_pool = 5;
    int joint_max_nets = 96;
    int joint_max_group = 4;
    int joint_max_candidates = 8;
    int dual_max_subsets_per_net = 24;
    int dual_state_budget = 64;
    double dual_net_seconds = 0.5;
    double joint_net_seconds = 0.25;
    double pricing_eta = 0.25;
    int pricing_iterations = 30;
    int subtree_min_pins = 3;
    int subtree_max_pins = 63;
    int subtree_max_nets = 1000;
    double subtree_net_seconds = 2.0;
    double subtree_min_lb_ratio = 1.02;
    int failure_expansion_levels = 2;
    int feedback_retries = 2;
    double local_pattern_seconds = 30.0;
    double price_eta = 0.25;
    double price_decay = 0.7;
    double price_ceiling = 0.5;
    double price_saturation = 0.75;
    double exchange_penalty = 6.0;
    double exchange_net_seconds = 0.05;
    double pattern_polish_seconds = 3.0;
    int pattern_polish_max_nets = 50000;
    int exchange_max_per_group = 1;
    double feedback_exchange_seconds = 0.05;
    int feedback_max_groups = 4;
    bool subtree_require_via = false;
    bool subtree_require_hbt = false;
    bool target_no_hbt_increase = false;
    std::string learned_model;
    std::string hgnn_model;
    std::string training_path;
    double learned_weight = 0.0;

    Json toJson() const;
};

CoRouteConfig parseCoRouteConfig(const Json& cfg);
bool coRouteEnabled(const Json& cfg);

// A physical route's decomposition into F_top, F_bottom and H after removing
// HBT edges.  P/Q are the partitions of the used HBT sites induced by the
// connected components on each die.  Compatible means |P|+|Q|=k+1 and the
// bipartite block graph is connected (hence a tree), matching the theorem
// used by the rank-based reducer.
struct ForestSummary {
    int hbtCount = 0;
    int topBlocks = 0;
    int bottomBlocks = 0;
    bool compatible = false;
    std::vector<int> topPartition;
    std::vector<int> bottomPartition;
    int topRelayComponents = 0;     // top components with only HBT landings
    int bottomRelayComponents = 0;  // bottom components with only HBT landings
    std::vector<int> sites;
};
ForestSummary analyzeForest(const RoutingGraph& graph, int net, const Route& route);

struct ResourceAnalysis;

// Net feature vector shared by the analysis and lightweight learned ranker.
// The order is fixed and documented in featureNames().
std::vector<std::string> featureNames();
std::vector<double> extractNetFeatures(const RoutingGraph& graph, int net,
                                       const PreparedRoute& prepared,
                                       const std::vector<std::pair<double, double>>& regionSlack,
                                       double baseCostWeightHbt,
                                       const ResourceAnalysis* analysis = nullptr);

// Fixed-length hyperedge feature vector for the C++ HGNN (A9).  Each
// hyperedge summarizes the real route resources in one (type, die) category
// or one layer; values are derived from the committed ledger and prepared
// route, never from synthetic labels.
std::vector<std::string> hypergraphFeatureNames();
std::vector<std::vector<double>> extractHypergraphFeatures(const RoutingGraph& graph,
                                                           int net,
                                                           const PreparedRoute& prepared);

// Learned-ranking bridge.  The model is optional; when no model file can be
// loaded the caller must fall back to deterministic ordering.
struct LearnedModel {
    bool loaded = false;
    bool hypergraph = false;
    LinearRanker linear;
    HypergraphRanker graph;
    std::string path;
};
bool loadLearnedModel(const std::string& path, bool hypergraph, LearnedModel& model);
double scoreWithModel(const LearnedModel& model, const std::vector<double>& features,
                      const std::vector<std::vector<double>>& hyperedges);

// Resource-utilization snapshot used by Stage 1 resource analysis.  The grid
// is only scanned over occupied resources; no capacity is fabricated.
struct ResourceAnalysis {
    size_t sites = 0;
    size_t sitesWithMultipleAccess = 0;
    size_t sitesWithMultipleDieAccess = 0;
    size_t totalSiteTransitions = 0;
    size_t usedHbtSites = 0;
    double wireCapacityUsed = 0;
    double viaCapacityUsed = 0;
    double hbtCapacityUsed = 0;
    double wireDemand = 0;
    double viaDemand = 0;
    double hbtDemand = 0;
    size_t occupiedWire = 0, occupiedVia = 0;
    size_t hotWire = 0, hotVia = 0, hotHbt = 0;
    std::map<int, double> layerDemand;
    std::map<int, double> layerCapacity;
    double topWireDemand = 0, bottomWireDemand = 0;
    double topWireCapacity = 0, bottomWireCapacity = 0;
    double topViaDemand = 0, bottomViaDemand = 0;
    double topViaCapacity = 0, bottomViaCapacity = 0;
    double topHbtDemand = 0, bottomHbtDemand = 0;
    double topHbtCapacity = 0, bottomHbtCapacity = 0;
    double minLayerRemainingRatio = 1.0;
    double maxLayerUtilization = 0.0, meanLayerUtilization = 0.0;
    double layerCongestionGradient = 0.0;
    size_t availableHbtSites = 0;
};
ResourceAnalysis analyzeResources(const RoutingGraph& graph);

// Deterministic opportunity score for net selection (bigger = more valuable
// to revisit).  All terms have physical units or normalized utilization.
double netOpportunityScore(const RoutingGraph& graph, int net,
                           const PreparedRoute& prepared,
                           const ResourceAnalysis& analysis,
                           double avgWireUtil, double avgViaUtil);

// Build training labels as JSONL.  Each line records a feature vector and
// the real cost delta observed or measured; no synthetic target is written.
struct TrainingSample {
    std::string benchmark;
    int net = -1;
    std::vector<double> features;
    std::vector<std::vector<double>> hyperedge_features;
    double delta = 0;
    double base_cost = 0;
    double candidate_cost = 0;
    // Collaboration opportunity / compute-budget label fields.  joint_gain
    // is the real observed joint optimization gain max(0, delta C_G) (for a
    // group solve it is the whole-group gain), search_seconds is the real
    // time spent exploring the candidate/group, and utility is the label
    // max(0, delta C_G) / (t_G + epsilon) used for ranking/budget allocation.
    double search_seconds = 0.0;
    double joint_gain = 0.0;
    double utility = 0.0;
    bool feasible = true;
    bool timed_out = false;
    std::string source;
};
void appendTrainingSample(const std::string& path, const TrainingSample& sample);
std::vector<TrainingSample> readTrainingSamples(const std::string& path);

}  // namespace coroute
}  // namespace native3d

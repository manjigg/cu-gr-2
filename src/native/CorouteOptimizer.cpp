#include "CorouteOptimizer.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <numeric>
#include <set>
#include <sstream>

namespace native3d {
namespace coroute {

CoRouteConfig parseCoRouteConfig(const Json& cfg) {
    CoRouteConfig out;
    if (!cfg.count("coroute") || !cfg.at("coroute").is_object()) return out;
    const auto& c = cfg.at("coroute");
    auto flag = [&](const char* key, bool fallback) {
        return c.value(key, fallback);
    };
    out.enabled = flag("enabled", false);
    out.resource_analysis = flag("resource_analysis", false);
    out.dual_forest = flag("dual_forest", false);
    out.die_borrowing = flag("die_borrowing", false);
    out.high_order_hbt = flag("high_order_hbt", false);
    out.synergy_enabled = flag("synergy_enabled", true);
    out.rank_compression = flag("rank_compression", false);
    out.joint_assignment = flag("joint_assignment", false);
    out.opportunity_cost = flag("opportunity_cost", false);
    out.dynamic_pricing = flag("dynamic_pricing", false);
    out.dual_pruning = flag("dual_pruning", false);
    out.learned_ranking = flag("learned_ranking", false);
    out.hgnn = flag("hgnn", false);
    out.subtree_refinement = flag("subtree_refinement", false);
    out.failure_expansion = flag("failure_expansion", true);
    out.local_path_reuse = flag("local_path_reuse", true);
    out.incremental_reconnect = flag("incremental_reconnect", true);
    out.feedback_loop = flag("feedback_loop", true);
    out.local_pattern_all = flag("local_pattern_all", true);
    out.dynamic_prices = flag("dynamic_prices", true);
    out.exchange_enabled = flag("exchange_enabled", true);
    out.parallel_execution = flag("parallel_execution", false);
    out.parallel_groups = flag("parallel_groups", true);
    out.landing_access = flag("landing_access", false);
    out.dual_seconds = c.value("dual_seconds", out.dual_seconds);
    out.borrow_seconds = c.value("borrow_seconds", out.borrow_seconds);
    out.joint_seconds = c.value("joint_seconds", out.joint_seconds);
    out.subtree_seconds = c.value("subtree_seconds", out.subtree_seconds);
    out.max_access = c.value("max_access", out.max_access);
    out.max_access_pins = c.value("max_access_pins", out.max_access_pins);
    out.dual_max_nets = c.value("dual_max_nets", out.dual_max_nets);
    out.dual_max_order = c.value("dual_max_order", out.dual_max_order);
    out.dual_max_transition_combos = c.value("dual_max_transition_combos",
                                             out.dual_max_transition_combos);
    out.dual_site_pool = c.value("dual_site_pool", out.dual_site_pool);
    out.joint_max_nets = c.value("joint_max_nets", out.joint_max_nets);
    out.joint_max_group = c.value("joint_max_group", out.joint_max_group);
    out.joint_max_candidates = c.value("joint_max_candidates", out.joint_max_candidates);
    out.dual_max_subsets_per_net = c.value("dual_max_subsets_per_net", out.dual_max_subsets_per_net);
    out.dual_state_budget = c.value("dual_state_budget", out.dual_state_budget);
    out.dual_net_seconds = c.value("dual_net_seconds", out.dual_net_seconds);
    out.joint_net_seconds = c.value("joint_net_seconds", out.joint_net_seconds);
    out.pricing_eta = c.value("pricing_eta", out.pricing_eta);
    out.pricing_iterations = c.value("pricing_iterations", out.pricing_iterations);
    out.subtree_min_pins = c.value("subtree_min_pins", out.subtree_min_pins);
    out.subtree_max_pins = c.value("subtree_max_pins", out.subtree_max_pins);
    out.subtree_max_nets = c.value("subtree_max_nets", out.subtree_max_nets);
    out.subtree_net_seconds = c.value("subtree_net_seconds", out.subtree_net_seconds);
    out.subtree_min_lb_ratio = c.value("subtree_min_lb_ratio", out.subtree_min_lb_ratio);
    out.failure_expansion_levels = c.value("failure_expansion_levels", out.failure_expansion_levels);
    out.feedback_retries = c.value("feedback_retries", out.feedback_retries);
    out.local_pattern_seconds = c.value("local_pattern_seconds", out.local_pattern_seconds);
    out.price_eta = c.value("price_eta", out.price_eta);
    out.price_decay = c.value("price_decay", out.price_decay);
    out.price_ceiling = c.value("price_ceiling", out.price_ceiling);
    out.price_saturation = c.value("price_saturation", out.price_saturation);
    out.exchange_penalty = c.value("exchange_penalty", out.exchange_penalty);
    out.exchange_net_seconds = c.value("exchange_net_seconds", out.exchange_net_seconds);
    out.pattern_polish_seconds = c.value("pattern_polish_seconds", out.pattern_polish_seconds);
    out.pattern_polish_max_nets = c.value("pattern_polish_max_nets", out.pattern_polish_max_nets);
    out.exchange_max_per_group = c.value("exchange_max_per_group", out.exchange_max_per_group);
    out.feedback_exchange_seconds = c.value("feedback_exchange_seconds", out.feedback_exchange_seconds);
    out.feedback_max_groups = c.value("feedback_max_groups", out.feedback_max_groups);
    out.subtree_require_via = c.value("subtree_require_via", out.subtree_require_via);
    out.subtree_require_hbt = c.value("subtree_require_hbt", out.subtree_require_hbt);
    out.target_no_hbt_increase = c.value("target_no_hbt_increase", out.target_no_hbt_increase);
    out.learned_model = c.value("learned_model", std::string());
    out.hgnn_model = c.value("hgnn_model", std::string());
    out.training_path = c.value("training_path", std::string());
    out.learned_weight = c.value("learned_weight", out.learned_weight);
    if ((out.learned_ranking || out.hgnn) && !c.count("learned_weight") &&
        out.learned_weight == 0.0)
        out.learned_weight = 1.0;
    if (!std::isfinite(out.learned_weight) || out.learned_weight < 0.0)
        throw std::invalid_argument("Invalid coroute learned weight");
    if (!std::isfinite(out.dual_seconds) || out.dual_seconds < 0 || !std::isfinite(out.joint_seconds) ||
        out.joint_seconds < 0 || !std::isfinite(out.borrow_seconds) || out.borrow_seconds < 0 ||
        !std::isfinite(out.subtree_seconds) || out.subtree_seconds < 0 || out.dual_max_order < 1 ||
        out.dual_site_pool < 1 || out.joint_max_group < 1 || out.joint_max_candidates < 1 ||
        out.failure_expansion_levels < 0 || out.feedback_retries < 0 ||
        out.dual_max_transition_combos < 1 || out.local_pattern_seconds < 0 ||
        !std::isfinite(out.local_pattern_seconds) || !std::isfinite(out.price_eta) ||
        out.price_eta < 0 || !std::isfinite(out.price_decay) || out.price_decay < 0 ||
        out.price_decay > 1 || !std::isfinite(out.price_ceiling) || out.price_ceiling < 0 ||
        !std::isfinite(out.price_saturation) || out.price_saturation < 0 ||
        out.price_saturation >= 1 || !std::isfinite(out.exchange_penalty) ||
        out.exchange_penalty < 0 || !std::isfinite(out.exchange_net_seconds) ||
        out.exchange_net_seconds <= 0 || out.exchange_max_per_group < 1 ||
        !std::isfinite(out.pattern_polish_seconds) || out.pattern_polish_seconds < 0 ||
        out.pattern_polish_max_nets < 0 ||
        !std::isfinite(out.feedback_exchange_seconds) || out.feedback_exchange_seconds < 0 ||
        out.feedback_max_groups < 0)
        throw std::invalid_argument("Invalid coroute configuration");
    return out;
}

Json CoRouteConfig::toJson() const {
    return Json{
        {"enabled", enabled}, {"resource_analysis", resource_analysis}, {"dual_forest", dual_forest},
        {"die_borrowing", die_borrowing}, {"high_order_hbt", high_order_hbt},
        {"synergy_enabled", synergy_enabled},
        {"rank_compression", rank_compression}, {"joint_assignment", joint_assignment},
        {"opportunity_cost", opportunity_cost}, {"dynamic_pricing", dynamic_pricing},
        {"dual_pruning", dual_pruning}, {"learned_ranking", learned_ranking},
        {"hgnn", hgnn}, {"subtree_refinement", subtree_refinement},
        {"failure_expansion", failure_expansion}, {"local_path_reuse", local_path_reuse},
        {"incremental_reconnect", incremental_reconnect}, {"feedback_loop", feedback_loop},
        {"local_pattern_all", local_pattern_all}, {"dynamic_prices", dynamic_prices},
        {"exchange_enabled", exchange_enabled},
        {"parallel_execution", parallel_execution},
        {"parallel_groups", parallel_groups}, {"landing_access", landing_access},
        {"dual_seconds", dual_seconds}, {"borrow_seconds", borrow_seconds},
        {"joint_seconds", joint_seconds}, {"subtree_seconds", subtree_seconds},
        {"max_access", max_access}, {"max_access_pins", max_access_pins},
        {"dual_max_nets", dual_max_nets}, {"dual_max_order", dual_max_order},
        {"dual_max_transition_combos", dual_max_transition_combos},
        {"dual_site_pool", dual_site_pool}, {"joint_max_nets", joint_max_nets},
        {"joint_max_group", joint_max_group}, {"joint_max_candidates", joint_max_candidates},
        {"dual_max_subsets_per_net", dual_max_subsets_per_net},
        {"dual_state_budget", dual_state_budget},
        {"dual_net_seconds", dual_net_seconds}, {"joint_net_seconds", joint_net_seconds},
        {"pricing_eta", pricing_eta}, {"pricing_iterations", pricing_iterations},
        {"subtree_min_pins", subtree_min_pins}, {"subtree_max_pins", subtree_max_pins},
        {"subtree_max_nets", subtree_max_nets}, {"subtree_net_seconds", subtree_net_seconds},
        {"subtree_min_lb_ratio", subtree_min_lb_ratio},
        {"failure_expansion_levels", failure_expansion_levels},
        {"feedback_retries", feedback_retries},
        {"local_pattern_seconds", local_pattern_seconds},
        {"price_eta", price_eta}, {"price_decay", price_decay},
        {"price_ceiling", price_ceiling}, {"price_saturation", price_saturation},
        {"exchange_penalty", exchange_penalty},
        {"exchange_net_seconds", exchange_net_seconds},
        {"pattern_polish_seconds", pattern_polish_seconds},
        {"pattern_polish_max_nets", pattern_polish_max_nets},
        {"exchange_max_per_group", exchange_max_per_group},
        {"feedback_exchange_seconds", feedback_exchange_seconds},
        {"feedback_max_groups", feedback_max_groups},
        {"subtree_require_via", subtree_require_via},
        {"subtree_require_hbt", subtree_require_hbt},
        {"target_no_hbt_increase", target_no_hbt_increase},
        {"learned_model", learned_model}, {"hgnn_model", hgnn_model},
        {"training_path", training_path},
        {"learned_weight", learned_weight}
    };
}

bool coRouteEnabled(const Json& cfg) {
    return cfg.count("coroute") && cfg.at("coroute").is_object() &&
           cfg.at("coroute").value("enabled", false);
}

namespace {
struct PointDsu {
    std::map<GRPoint, int> id;
    std::vector<int> parent;
    int get(const GRPoint& p) {
        auto it = id.find(p);
        if (it != id.end()) return it->second;
        const int n = int(parent.size());
        id.emplace(p, n);
        parent.push_back(n);
        return n;
    }
    int find(int x) {
        while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
        return x;
    }
    void unite(int a, int b) {
        a = find(a); b = find(b);
        if (a != b) parent[b] = a;
    }
};
}  // namespace

ForestSummary analyzeForest(const RoutingGraph& graph, int net, const Route& route) {
    ForestSummary out;
    PointDsu dsu;
    dsu.get(route.root);
    for (const auto& e : route.edges) {
        if (e.type == GREdgeType::HBT) continue;  // HBT is the inter-forest edge
        dsu.unite(dsu.get(e.a), dsu.get(e.b));
    }
    // Collect unique HBT sites and their landing endpoints on both dies.
    struct LandingPair { int site = -1; GRPoint top{0,0,0,0}, bottom{0,0,0,0}; bool hasTop = false, hasBottom = false; };
    std::map<int, LandingPair> pairs;
    std::set<int> pinPoints;  // point ids used by any access point of the net
    for (const auto& group : graph.terminals(net))
        for (const auto& p : group) pinPoints.insert(dsu.get(p));
    for (const auto& e : route.edges) {
        if (e.type != GREdgeType::HBT) continue;
        auto& lp = pairs[e.site];
        lp.site = e.site;
        for (GRPoint p : {e.a, e.b}) {
            if (p.dieIdx == 0) { lp.top = p; lp.hasTop = true; }
            else { lp.bottom = p; lp.hasBottom = true; }
        }
    }
    // Components per die: assign canonical labels according to first site
    // occurrence, so the partition is stable for a fixed sorted site list.
    std::map<int, int> topLabel, bottomLabel;
    out.sites.clear();
    for (const auto& item : pairs) out.sites.push_back(item.first);
    for (int site : out.sites) {
        const auto& lp = pairs.at(site);
        if (lp.hasTop) {
            const int root = dsu.find(dsu.get(lp.top));
            if (!topLabel.count(root)) {
                const int nxt = int(topLabel.size());
                topLabel[root] = nxt;
            }
            out.topPartition.push_back(topLabel[root]);
        }
        if (lp.hasBottom) {
            const int root = dsu.find(dsu.get(lp.bottom));
            if (!bottomLabel.count(root)) {
                const int nxt = int(bottomLabel.size());
                bottomLabel[root] = nxt;
            }
            out.bottomPartition.push_back(bottomLabel[root]);
        }
    }
    out.hbtCount = int(out.sites.size());
    out.topBlocks = partitionBlocks(out.topPartition);
    out.bottomBlocks = partitionBlocks(out.bottomPartition);
    if (out.hbtCount == 0) {
        out.compatible = true;
    } else {
        // Both landing sets must be complete for the partition theorem.
        bool complete = true;
        for (int site : out.sites) {
            complete = complete && pairs.at(site).hasTop && pairs.at(site).hasBottom;
        }
        out.compatible = complete && compatible(out.topPartition, out.bottomPartition, out.hbtCount);
    }
    // Relay components: die-local components containing HBT landings but no
    // original pin access point.
    std::set<int> topRoots, bottomRoots;
    for (int site : out.sites) {
        const auto& lp = pairs.at(site);
        if (lp.hasTop) topRoots.insert(dsu.find(dsu.get(lp.top)));
        if (lp.hasBottom) bottomRoots.insert(dsu.find(dsu.get(lp.bottom)));
    }
    auto hasPin = [&](int root) {
        return std::find(pinPoints.begin(), pinPoints.end(), root) != pinPoints.end();
    };
    for (int root : topRoots) if (!hasPin(root)) ++out.topRelayComponents;
    for (int root : bottomRoots) if (!hasPin(root)) ++out.bottomRelayComponents;
    return out;
}

std::vector<std::string> featureNames() {
    return {
        "log_pins", "log_hpwl", "bbox_w", "bbox_h", "top_pin_frac",
        "bottom_pin_frac", "single_die", "cross_die", "avg_access",
        "wire_um", "vias", "hbt_count", "base_cost", "wire_via_ratio",
        "region_wire_slack", "region_via_slack", "hbt_base_ratio", "log_region_used",
        "top_die_wire_util", "bottom_die_wire_util", "top_bottom_util_gap",
        "top_route_wire_frac", "bottom_route_wire_frac", "cross_die_gain",
        "min_layer_remaining_ratio", "layer_congestion_gradient", "via_stack_ratio",
        "hbt_competition", "hbt_density_local", "sharing_potential",
        "detour_ratio", "alternative_path_count"
    };
}

std::vector<std::string> hypergraphFeatureNames() {
    return {
        "log_demand", "mean_util", "max_util", "log_resources",
        "wire_fraction", "via_fraction", "hbt_fraction", "die_mean",
        "mean_remaining_ratio", "low_cap_fraction", "layer_norm", "log_capacity"
    };
}

std::vector<double> extractNetFeatures(const RoutingGraph& graph, int net,
                                       const PreparedRoute& prepared,
                                       const std::vector<std::pair<double, double>>& regionSlack,
                                       double baseCostWeightHbt,
                                       const ResourceAnalysis* analysis) {
    const auto& terminals = graph.terminals(net);
    const double units = std::max(1.0, double(graph.model.units));
    double pins = double(terminals.size());
    double hpwl_um = 0;
    double bboxW = 0, bboxH = 0;
    int topPins = 0, bottomPins = 0;
    double accessCount = 0;
    double extraAccess = 0;
    if (!terminals.empty()) {
        XY lo = graph.center(terminals.front().front());
        XY hi = lo;
        for (const auto& group : terminals) {
            if (!group.empty()) {
                const int die = group.front().dieIdx;
                if (die == 0) ++topPins;
                if (die == 1) ++bottomPins;
                accessCount += double(group.size());
                if (group.size() > 1) extraAccess += double(group.size() - 1);
                const XY xy = graph.center(group.front());
                for (int a : {0, 1}) {
                    lo[a] = std::min(lo[a], xy[a]);
                    hi[a] = std::max(hi[a], xy[a]);
                }
            }
        }
        bboxW = double(hi[0] - lo[0]) / units;
        bboxH = double(hi[1] - lo[1]) / units;
        hpwl_um = bboxW + bboxH;
    }
    const bool single = (topPins > 0) != (bottomPins > 0);
    const bool cross = topPins > 0 && bottomPins > 0;
    const double wire = prepared ? prepared->wirelength() : 0.0;
    const double vias = prepared ? double(prepared->vias()) : 0.0;
    const double hbt = prepared ? double(prepared->hbtSites().size()) : 0.0;
    const double cost = prepared ? prepared->cost() : 0.0;
    const double wireSlack = regionSlack.empty() ? 0.0 : regionSlack.front().first;
    const double viaSlack = regionSlack.empty() ? 0.0 : regionSlack.front().second;
    const double regionUsed = regionSlack.empty() || regionSlack.front().second == 0.0
        ? 0.0 : (1.0 - viaSlack) * 10.0;

    // Route-specific resource profile (top/bottom wire, via stack, sharing,
    // HBT competition).  These are computed from the committed route's own
    // resource list and the real ledger; missing resources contribute zero.
    double topRouteWire = 0.0, bottomRouteWire = 0.0;
    double viaResources = 0.0, totalResources = 0.0, lowCapResources = 0.0;
    double hbtUtilSum = 0.0, hbtMaxUtil = 0.0;
    int hbtSites = 0;
    if (prepared) {
        for (const auto& item : prepared->resources()) {
            const Resource id = item.first;
            const double amount = item.second;
            const ResourceLocation loc = graph.location(id);
            const double cap = graph.capacity(id);
            ++totalResources;
            if (cap > 0 && cap <= 2.0 + 1e-9) ++lowCapResources;
            if (loc.type == GREdgeType::WIRE) {
                if (loc.die == 0) topRouteWire += amount;
                else if (loc.die == 1) bottomRouteWire += amount;
            } else if (loc.type == GREdgeType::VIA) {
                ++viaResources;
            }
        }
        for (int site : prepared->hbtSites()) {
            const Resource id = graph.hbtResource(site);
            const double cap = graph.capacity(id);
            const double util = cap > 0 ? graph.usage(id) / cap : 0.0;
            hbtUtilSum += util;
            hbtMaxUtil = std::max(hbtMaxUtil, util);
            ++hbtSites;
        }
    }
    const double routeWireTotal = topRouteWire + bottomRouteWire;
    const double topRouteWireFrac = routeWireTotal > 1e-12 ? topRouteWire / routeWireTotal
                                                           : (single && bottomPins == 0 ? 1.0 : 0.5);
    const double bottomRouteWireFrac = routeWireTotal > 1e-12 ? bottomRouteWire / routeWireTotal
                                                               : 1.0 - topRouteWireFrac;
    const double viaStackRatio = totalResources > 0 ? viaResources / totalResources : 0.0;
    const double sharingPotential = totalResources > 0 ? lowCapResources / totalResources : 0.0;
    const double hbtCompetition = hbtSites > 0 ? (0.5 * hbtUtilSum / hbtSites + 0.5 * hbtMaxUtil) : 0.0;
    const double hbtDensity = (pins > 0 ? hbt / std::max(1.0, pins) : 0.0) * 0.5 +
        (analysis && analysis->sites > 0
             ? double(analysis->usedHbtSites) / double(analysis->sites) : 0.0) * 0.5;
    const double detourRatio = hpwl_um > 1e-9 ? wire / hpwl_um : 1.0;
    double alternativeCount = extraAccess;
    if (prepared) {
        for (int site : prepared->hbtSites()) {
            auto it = graph.sites.find(site);
            if (it != graph.sites.end() && it->second.transitions.size() > 1)
                alternativeCount += double(it->second.transitions.size() - 1);
        }
    }
    const double topWireUtil = analysis ? (analysis->topWireCapacity > 0
        ? std::min(1.0, analysis->topWireDemand / analysis->topWireCapacity) : 0.0) : 0.0;
    const double bottomWireUtil = analysis ? (analysis->bottomWireCapacity > 0
        ? std::min(1.0, analysis->bottomWireDemand / analysis->bottomWireCapacity) : 0.0) : 0.0;
    const double topViaUtil = analysis ? (analysis->topViaCapacity > 0
        ? std::min(1.0, analysis->topViaDemand / analysis->topViaCapacity) : 0.0) : 0.0;
    const double bottomViaUtil = analysis ? (analysis->bottomViaCapacity > 0
        ? std::min(1.0, analysis->bottomViaDemand / analysis->bottomViaCapacity) : 0.0) : 0.0;
    const double topBottomGap = 0.5 * ((topWireUtil - bottomWireUtil) +
                                       (topViaUtil - bottomViaUtil));
    double crossDieGain = 0.0;
    if (single) {
        const double own = topPins > 0 ? 0.5 * (topWireUtil + topViaUtil)
                                       : 0.5 * (bottomWireUtil + bottomViaUtil);
        const double other = topPins > 0 ? 0.5 * (bottomWireUtil + bottomViaUtil)
                                         : 0.5 * (topWireUtil + topViaUtil);
        crossDieGain = own - other;  // positive when the opposite die is less congested
    }
    const double minLayerRemaining = analysis ? analysis->minLayerRemainingRatio : 1.0;
    const double layerGradient = analysis ? analysis->layerCongestionGradient : 0.0;
    const double hbtBaseRatio = cost > 1e-12 ? (baseCostWeightHbt * hbt) / cost : 0.0;
    const double regionUsedLog = analysis
        ? std::log1p(double(analysis->occupiedWire + analysis->occupiedVia) * 1e-4)
        : std::log1p(std::max(0.0, regionUsed));

    return {
        std::log1p(std::max(0.0, pins)),
        std::log1p(std::max(0.0, hpwl_um)),
        bboxW, bboxH,
        pins > 0 ? double(topPins) / pins : 0.0,
        pins > 0 ? double(bottomPins) / pins : 0.0,
        single ? 1.0 : 0.0, cross ? 1.0 : 0.0,
        pins > 0 ? accessCount / pins : 0.0,
        wire, vias, hbt, cost,
        wire / std::max(1.0, vias),
        wireSlack, viaSlack,
        hbtBaseRatio, regionUsedLog,
        topWireUtil, bottomWireUtil, topBottomGap,
        topRouteWireFrac, bottomRouteWireFrac, crossDieGain,
        minLayerRemaining, layerGradient, viaStackRatio,
        hbtCompetition, hbtDensity, sharingPotential,
        detourRatio, alternativeCount
    };
}

namespace {
struct HyperAgg {
    double demand = 0.0, capacity = 0.0, utilSum = 0.0, maxUtil = 0.0;
    double count = 0.0, lowCap = 0.0;
    double wireCount = 0.0, viaCount = 0.0, hbtCount = 0.0;
    double layerSum = 0.0, dieSum = 0.0;
};
std::vector<double> hyperAggVector(const HyperAgg& a, double layerNormDiv) {
    const double count = std::max(1.0, a.count);
    const double meanUtil = a.utilSum / count;
    const double avgLayer = a.layerSum / count;
    return {
        std::log1p(std::max(0.0, a.demand)),
        meanUtil,
        a.maxUtil,
        std::log1p(std::max(0.0, a.count)),
        a.wireCount / count,
        a.viaCount / count,
        a.hbtCount / count,
        a.dieSum / count,
        std::max(0.0, 1.0 - std::min(1.0, meanUtil)),
        a.lowCap / count,
        std::max(0.0, avgLayer) / std::max(1.0, layerNormDiv),
        std::log1p(std::max(0.0, a.capacity))
    };
}
}  // namespace

std::vector<std::vector<double>> extractHypergraphFeatures(const RoutingGraph& graph,
                                                           int net,
                                                           const PreparedRoute& prepared) {
    (void)net;
    HyperAgg cat[5];  // wire top/bottom, via top/bottom, hbt
    std::map<int, HyperAgg> layerAgg;  // key = die*1000 + layer
    const int die0Layers = int(graph.model.dies[0]->grid.getNumLayers());
    const int totalLayers = std::max(1, die0Layers + int(graph.model.dies[1]->grid.getNumLayers()) - 1);
    if (prepared) {
        for (const auto& item : prepared->resources()) {
            const Resource id = item.first;
            const double amount = item.second;
            const ResourceLocation loc = graph.location(id);
            const double cap = graph.capacity(id);
            const double usage = graph.usage(id);
            const double util = cap > 0 ? std::min(10.0, usage / cap) : 0.0;
            const bool lowCap = cap > 0 && cap <= 2.0 + 1e-9;
            int category = 4;
            double dieValue = 0.5;
            if (loc.type == GREdgeType::WIRE) {
                category = loc.die == 0 ? 0 : 1;
                dieValue = loc.die == 0 ? 0.0 : 1.0;
            } else if (loc.type == GREdgeType::VIA) {
                category = loc.die == 0 ? 2 : 3;
                dieValue = loc.die == 0 ? 0.0 : 1.0;
            }
            auto add = [&](HyperAgg& a) {
                a.demand += amount;
                a.capacity += cap;
                a.utilSum += util;
                a.maxUtil = std::max(a.maxUtil, util);
                a.count += 1.0;
                a.lowCap += lowCap ? 1.0 : 0.0;
                a.dieSum += dieValue;
                if (loc.type == GREdgeType::WIRE) a.wireCount += 1.0;
                else if (loc.type == GREdgeType::VIA) a.viaCount += 1.0;
                else a.hbtCount += 1.0;
                if (loc.type != GREdgeType::HBT && loc.layer >= 0) {
                    a.layerSum += double(loc.layer + (loc.die ? die0Layers : 0));
                }
            };
            add(cat[category]);
            if (loc.type != GREdgeType::HBT && loc.layer >= 0) {
                const int key = loc.die * 1000 + loc.layer;
                add(layerAgg[key]);
            }
        }
    }
    std::vector<std::vector<double>> out;
    out.reserve(5 + 8);
    for (int c = 0; c < 5; ++c)
        out.push_back(hyperAggVector(cat[c], double(totalLayers)));
    // Up to 8 layer hyperedges sorted by resource count (descending) then key.
    std::vector<std::pair<int, const HyperAgg*>> layers;
    for (const auto& kv : layerAgg) layers.emplace_back(kv.first, &kv.second);
    std::stable_sort(layers.begin(), layers.end(), [](const auto& a, const auto& b) {
        if (a.second->count != b.second->count) return a.second->count > b.second->count;
        return a.first < b.first;
    });
    if (layers.size() > 8) layers.resize(8);
    std::sort(layers.begin(), layers.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    for (const auto& kv : layers) out.push_back(hyperAggVector(*kv.second, double(totalLayers)));
    return out;
}

bool loadLearnedModel(const std::string& path, bool hypergraph, LearnedModel& model) {
    model = LearnedModel{};
    model.path = path;
    model.hypergraph = hypergraph;
    if (path.empty()) return false;
    model.loaded = hypergraph ? model.graph.load(path) : model.linear.load(path);
    return model.loaded;
}

double scoreWithModel(const LearnedModel& model, const std::vector<double>& features,
                      const std::vector<std::vector<double>>& hyperedges) {
    if (!model.loaded) return 0.0;
    if (model.hypergraph) return model.graph.predict(features, hyperedges);
    return model.linear.predict(features);
}

ResourceAnalysis analyzeResources(const RoutingGraph& graph) {
    ResourceAnalysis out;
    out.sites = graph.sites.size();
    for (const auto& item : graph.sites) {
        const auto& site = item.second;
        out.totalSiteTransitions += site.transitions.size();
        if (site.transitions.size() > 1) ++out.sitesWithMultipleAccess;
        std::set<int> dies;
        for (const auto& t : site.transitions) { dies.insert(t.a.dieIdx); dies.insert(t.b.dieIdx); }
        if (dies.size() > 1) ++out.sitesWithMultipleDieAccess;
        if (!site.transitions.empty() && graph.usage(graph.hbtResource(item.first)) <= 0.0)
            ++out.availableHbtSites;
    }
    for (const auto& item : graph.demand()) {
        if (item.second <= 1e-12) continue;
        const auto loc = graph.location(item.first);
        const double cap = graph.capacity(item.first);
        const double util = cap > 0 ? item.second / cap : 0.0;
        if (loc.type == GREdgeType::WIRE) {
            out.wireDemand += item.second;
            out.wireCapacityUsed += cap;
            ++out.occupiedWire;
            if (util >= 0.9) ++out.hotWire;
            out.layerDemand[loc.die * 100 + loc.layer] += item.second;
            out.layerCapacity[loc.die * 100 + loc.layer] += cap;
            if (loc.die == 0) { out.topWireDemand += item.second; out.topWireCapacity += cap; }
            else { out.bottomWireDemand += item.second; out.bottomWireCapacity += cap; }
        } else if (loc.type == GREdgeType::VIA) {
            out.viaDemand += item.second;
            out.viaCapacityUsed += cap;
            ++out.occupiedVia;
            if (util >= 0.9) ++out.hotVia;
            if (loc.die == 0) { out.topViaDemand += item.second; out.topViaCapacity += cap; }
            else { out.bottomViaDemand += item.second; out.bottomViaCapacity += cap; }
        } else {
            out.hbtDemand += item.second;
            out.hbtCapacityUsed += cap;
            ++out.usedHbtSites;
            if (util >= 0.9) ++out.hotHbt;
        }
    }
    double utilSum = 0.0, utilMin = std::numeric_limits<double>::infinity(), utilMax = 0.0;
    size_t layerCount = 0;
    for (const auto& item : out.layerDemand) {
        const auto capIt = out.layerCapacity.find(item.first);
        const double cap = capIt == out.layerCapacity.end() ? 0.0 : capIt->second;
        if (cap <= 0.0) continue;
        const double util = std::min(1.0, item.second / cap);
        utilSum += util;
        utilMin = std::min(utilMin, util);
        utilMax = std::max(utilMax, util);
        ++layerCount;
    }
    if (layerCount) {
        out.meanLayerUtilization = utilSum / double(layerCount);
        out.maxLayerUtilization = utilMax;
        out.layerCongestionGradient = utilMax - utilMin;
        out.minLayerRemainingRatio = std::max(0.0, 1.0 - utilMax);
    } else {
        out.minLayerRemainingRatio = 1.0;
    }
    return out;
}

double netOpportunityScore(const RoutingGraph& graph, int net,
                           const PreparedRoute& prepared,
                           const ResourceAnalysis& analysis,
                           double avgWireUtil, double avgViaUtil) {
    if (!prepared) return -1e18;
    const double wire = prepared->wirelength();
    const double vias = double(prepared->vias());
    const double hbt = double(prepared->hbtSites().size());
    const auto& terminals = graph.terminals(net);
    const int pins = int(terminals.size());
    // Congestion pressure near the net bounding box and length/via exposure.
    double topPins = 0, bottomPins = 0;
    XY lo = graph.center(terminals.front().front());
    XY hi = lo;
    for (const auto& group : terminals) {
        if (group.empty()) continue;
        if (group.front().dieIdx == 0) ++topPins; else ++bottomPins;
        const XY c = graph.center(group.front());
        for (int a : {0, 1}) { lo[a] = std::min(lo[a], c[a]); hi[a] = std::max(hi[a], c[a]); }
    }
    const double isCross = topPins > 0 && bottomPins > 0 ? 1.0 : 0.0;
    const double singleBorrow = (topPins > 0) != (bottomPins > 0) ? 1.0 : 0.0;
    const double utilTerm = (avgWireUtil + avgViaUtil) * 0.5;
    const double lengthTerm = wire;
    const double viaTerm = vias * 4.0;
    const double hbtTerm = hbt * 12.0;
    const double multiPin = std::max(0, pins - 2) * 40.0;
    const double hotPressure = (analysis.hotWire + analysis.hotVia + analysis.hotHbt) > 0
        ? std::min(1.0, double(analysis.hotWire + analysis.hotVia) / 1000.0) : 0.0;
    // Dual-die complementarity: a single-die net on a busier die gains more
    // from opposite-die borrow / access choice when the other die has more
    // wire+via slack.  This only affects deterministic search priority.
    double complementarity = 0.0;
    {
        const double topUtil = 0.5 * (
            (analysis.topWireCapacity > 0 ? std::min(1.0, analysis.topWireDemand / analysis.topWireCapacity) : 0.0) +
            (analysis.topViaCapacity > 0 ? std::min(1.0, analysis.topViaDemand / analysis.topViaCapacity) : 0.0));
        const double bottomUtil = 0.5 * (
            (analysis.bottomWireCapacity > 0 ? std::min(1.0, analysis.bottomWireDemand / analysis.bottomWireCapacity) : 0.0) +
            (analysis.bottomViaCapacity > 0 ? std::min(1.0, analysis.bottomViaDemand / analysis.bottomViaCapacity) : 0.0));
        if (singleBorrow > 0.5) complementarity = std::max(0.0, topPins > 0 ? topUtil - bottomUtil
                                                                             : bottomUtil - topUtil);
        else complementarity = std::abs(topUtil - bottomUtil);
    }
    return lengthTerm + viaTerm + hbtTerm + multiPin +
           isCross * 0.02 * lengthTerm + singleBorrow * 20.0 +
           singleBorrow * complementarity * 200.0 + complementarity * 25.0 +
           hotPressure * 0.05 * lengthTerm + utilTerm * 50.0;
}

void appendTrainingSample(const std::string& path, const TrainingSample& sample) {
    Json j;
    j["benchmark"] = sample.benchmark;
    j["net"] = sample.net;
    j["features"] = sample.features;
    j["hyperedge_features"] = sample.hyperedge_features;
    j["delta"] = sample.delta;
    j["base_cost"] = sample.base_cost;
    j["candidate_cost"] = sample.candidate_cost;
    const bool feasible = sample.feasible && !sample.timed_out;
    const double groupGain = sample.joint_gain > 0.0
        ? sample.joint_gain : std::max(0.0, sample.delta);
    double utility = sample.utility;
    if (feasible && sample.search_seconds > 0.0) {
        utility = groupGain / (sample.search_seconds + 1e-3);
    } else if (!feasible) {
        utility = 0.0;
    }
    j["search_seconds"] = sample.search_seconds;
    j["joint_gain"] = feasible ? groupGain : 0.0;
    j["utility"] = utility;
    j["feasible"] = sample.feasible;
    j["timed_out"] = sample.timed_out;
    j["source"] = sample.source;
    std::ofstream out(path, std::ios::app);
    if (out) out << j.dump() << '\n';
}

std::vector<TrainingSample> readTrainingSamples(const std::string& path) {
    std::vector<TrainingSample> out;
    std::ifstream in(path);
    if (!in) return out;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        try {
            const Json j = Json::parse(line);
            TrainingSample s;
            s.benchmark = j.value("benchmark", std::string());
            s.net = j.value("net", -1);
            s.features = j.value("features", std::vector<double>());
            if (j.count("hyperedge_features") && j["hyperedge_features"].is_array())
                s.hyperedge_features = j.value("hyperedge_features",
                    std::vector<std::vector<double>>());
            s.delta = j.value("delta", 0.0);
            s.base_cost = j.value("base_cost", 0.0);
            s.candidate_cost = j.value("candidate_cost", 0.0);
            s.search_seconds = j.value("search_seconds", 0.0);
            s.joint_gain = j.value("joint_gain", 0.0);
            s.utility = j.value("utility", 0.0);
            s.feasible = j.value("feasible", true);
            s.timed_out = j.value("timed_out", false);
            s.source = j.value("source", std::string());
            out.push_back(std::move(s));
        } catch (...) {}
    }
    return out;
}

}  // namespace coroute
}  // namespace native3d

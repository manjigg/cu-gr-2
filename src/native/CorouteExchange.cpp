#include "CorouteExchange.h"
#include "SparseMaze.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace native3d {
namespace coroute {
namespace {
using Clock = std::chrono::steady_clock;
using PriceMap = std::unordered_map<Resource, double>;

class PriceGuard {
public:
    PriceGuard(RoutingGraph& g, const Occupancy& next)
        : graph(g) {
        graph.setThreadSearchPrices(next);
    }
    ~PriceGuard() { graph.clearThreadSearchPrices(); }
    PriceGuard(const PriceGuard&) = delete;
    PriceGuard& operator=(const PriceGuard&) = delete;
private:
    RoutingGraph& graph;
};

struct ResourceOwnerIndex {
    std::vector<std::unordered_set<Resource>> byNet;
    explicit ResourceOwnerIndex(size_t n) : byNet(n) {}
    void add(size_t i, const PreparedRoute& p) {
        if (!p) return;
        for (const auto& item : p->resources()) byNet[i].insert(item.first);
    }
    bool intersects(size_t i, const PreparedRoute& p, std::vector<Resource>* out = nullptr) const {
        if (!p) return false;
        bool hit = false;
        for (const auto& item : p->resources()) {
            if (!byNet[i].count(item.first)) continue;
            hit = true;
            if (out) out->push_back(item.first);
        }
        return hit;
    }
};

double penalizedCost(const RoutingGraph& graph, const PreparedRoute& prepared,
                     const PriceMap& penalty) {
    double value = prepared->cost();
    if (penalty.empty()) return value;
    for (const auto& item : prepared->resources()) {
        auto it = penalty.find(item.first);
        if (it != penalty.end()) value += it->second * item.second;
    }
    return value;
}

bool usesAny(const PreparedRoute& prepared, const std::unordered_set<Resource>& banned) {
    if (banned.empty() || !prepared) return false;
    for (const auto& item : prepared->resources())
        if (banned.count(item.first)) return true;
    return false;
}

bool buildCandidate(RoutingGraph& graph, int net, const ResourceReadView& view,
                    const Deadline& parent, double netSeconds,
                    const CoRouteConfig& cfg, const DynamicPriceState& basePrices,
                    const PriceMap& penalty,
                    const std::unordered_set<Resource>& banned,
                    const std::vector<int>& currentSites,
                    bool allowDieBorrow, bool tryStage2,
                    ExchangeCandidate& best, ExchangeStats& stats) {
    const bool singleDie = ([&]() {
        const auto& gn = graph.model.nets[net];
        return (gn.localNet[0] >= 0) != (gn.localNet[1] >= 0);
    })();
    const int sparseStride = std::max(1, graph.model.config.value("sparse_stride", 4));
    auto consider = [&](const Route& route, const PreparedRoute& prepared,
                        const std::string& method) {
        if (!prepared) return;
        if (usesAny(prepared, banned)) return;
        ExchangeCandidate cand;
        cand.route = route;
        cand.prepared = prepared;
        cand.cost = prepared->cost();
        cand.pricedCost = penalizedCost(graph, prepared, penalty);
        cand.method = method;
        // Prefer avoiding penalized resources, then lower physical cost.
        if (!best.prepared || cand.pricedCost + 1e-9 < best.pricedCost ||
            (std::abs(cand.pricedCost - best.pricedCost) <= 1e-9 &&
             cand.cost + 1e-9 < best.cost)) {
            best = std::move(cand);
        }
    };
    // Prepare search prices = current dynamic prices + explicit penalty.
    Occupancy search = basePrices.price;
    for (const auto& item : penalty) {
        auto it = search.find(item.first);
        if (it == search.end()) search.emplace(item.first, item.second);
        else it->second += item.second;
    }
    PriceGuard guard(graph, search);
    // 1) Strict SparseMaze (handles layer change, detour, access selection and
    //    optional cross-die borrowing directly).
    if (!parent.expired()) {
        try {
            Deadline limit(parent, std::max(0.01, netSeconds));
            SparseMaze maze(graph, net, limit, &view, nullptr, nullptr, false);
            const bool borrow = allowDieBorrow && singleDie && cfg.die_borrowing;
            ++stats.candidateBuilds;
            Routes routes = maze.seed(sparseStride, borrow);
            for (auto& r : routes) {
                try {
                    graph.validate(net, r, &view);
                    PreparedRoute p = graph.prepareRoute(net, r, true);
                    graph.validatePrepared(net, r, p, &view);
                    consider(r, p, borrow ? "exchange_borrow" : "exchange_maze");
                    break;
                } catch (const std::exception&) {}
            }
        } catch (const SearchTimeout&) {
            ++stats.timeoutCount;
        } catch (const std::exception&) {}
    }
    // 2) Demand-driven call back into the Stage-2 dual-forest constructor for
    //    HBT add/remove/move/local topology alternatives.
    if (tryStage2 && cfg.dual_forest && !parent.expired()) {
        auto tryBuilder = [&](const std::vector<int>& sites, const std::string& label) {
            if (parent.expired()) return;
            try {
                Deadline limit(parent, std::max(0.01, netSeconds));
                DualForestBuilder builder(graph, net, &view, limit,
                    sparseStride,
                    cfg.rank_compression, std::min(2, std::max(1, cfg.dual_max_transition_combos)),
                    std::max(1, std::min(cfg.dual_state_budget, 32)));
                ++stats.candidateBuilds;
                DualForestBuildResult res;
                if (sites.empty()) res = builder.buildLocal(currentSites);
                else res = builder.buildSet(sites, currentSites);
                for (size_t ci = 0; ci < res.candidates.size() && ci < 2; ++ci) {
                    const auto& cand = res.candidates[ci];
                    consider(cand.route, cand.prepared, label);
                }
            } catch (const SearchTimeout&) {
                ++stats.timeoutCount;
            } catch (const std::exception&) {}
        };
        // Zero-HBT local topology (useful for single-die nets or HBT removal).
        if (singleDie) tryBuilder({}, "exchange_stage2_local");
        // Nearby physical site alternatives for exact current site count and
        // one-site remove/add/move operations.
        if (!currentSites.empty()) {
            XY low = graph.center(graph.terminals(net).front().front());
            XY high = low;
            for (const auto& group : graph.terminals(net))
                for (const auto& p : group) {
                    const XY c = graph.center(p);
                    for (int a : {0, 1}) { low[a] = std::min(low[a], c[a]); high[a] = std::max(high[a], c[a]); }
                }
            const int64_t margin = std::max<int64_t>(graph.model.units * 4,
                std::max(high[0] - low[0], high[1] - low[1]) / 2);
            const XY qlow{{low[0] - margin, low[1] - margin}};
            const XY qhigh{{high[0] + margin, high[1] + margin}};
            const auto nearby = graph.sitesNearRegion(qlow, qhigh, 4);
            std::vector<int> extra;
            for (const Site* s : nearby) {
                if (!std::binary_search(currentSites.begin(), currentSites.end(), s->id))
                    extra.push_back(s->id);
                if (extra.size() >= 2) break;
            }
            for (int s : extra) {
                // add
                if (int(currentSites.size()) < std::max(1, cfg.dual_max_order)) {
                    auto set = currentSites; set.push_back(s); std::sort(set.begin(), set.end());
                    tryBuilder(set, "exchange_stage2_add");
                }
                // move (replace one site)
                for (size_t si = 0; si < currentSites.size() && si < 2; ++si) {
                    auto set = currentSites; set[si] = s; std::sort(set.begin(), set.end());
                    set.erase(std::unique(set.begin(), set.end()), set.end());
                    if (set.size() == currentSites.size())
                        tryBuilder(set, "exchange_stage2_move");
                }
            }
            for (size_t si = 0; si < currentSites.size() && currentSites.size() > 1 && si < 2; ++si) {
                auto set = currentSites; set.erase(set.begin() + long(si));
                tryBuilder(set, "exchange_stage2_remove");
            }
        } else if (singleDie && cfg.die_borrowing) {
            // Single-die net currently without HBT: try a 2-HBT opposite-die
            // borrow topology around its bounding box.
            XY low = graph.center(graph.terminals(net).front().front());
            XY high = low;
            for (const auto& group : graph.terminals(net))
                for (const auto& p : group) {
                    const XY c = graph.center(p);
                    for (int a : {0, 1}) { low[a] = std::min(low[a], c[a]); high[a] = std::max(high[a], c[a]); }
                }
            const auto nearby = graph.sitesNearRegion(low, high, 2);
            if (nearby.size() >= 2) {
                std::vector<int> set{nearby[0]->id, nearby[1]->id};
                std::sort(set.begin(), set.end());
                tryBuilder(set, "exchange_stage2_borrow2");
            }
        }
    }
    return static_cast<bool>(best.prepared);
}
}  // namespace

void DynamicPriceState::reset() {
    price.clear();
    updates = 0;
    pricedResources = 0;
    maxPrice = 0.0;
    lastUpdateSeconds = 0.0;
}

double DynamicPriceState::update(
    const RoutingGraph& graph, double eta, double decay, double ceiling,
    double saturation, const std::unordered_map<Resource, double>& extraPressure) {
    const auto start = Clock::now();
    eta = std::max(0.0, eta);
    decay = std::min(1.0, std::max(0.0, decay));
    ceiling = std::max(0.0, ceiling);
    saturation = std::min(0.999, std::max(0.0, saturation));
    std::unordered_map<Resource, double> next;
    std::unordered_set<Resource> visited;
    double maxValue = 0.0;
    for (const auto& item : graph.demand()) {
        const Resource id = item.first;
        const double demand = item.second;
        if (demand <= 1e-12) continue;
        const ResourceLocation loc = graph.location(id);
        if (loc.type == GREdgeType::HBT) continue;
        const double cap = graph.capacity(id);
        if (cap <= 0.0) continue;
        const double util = demand / cap;
        const double old = get(id);
        double pressure = 0.0;
        if (util > saturation) pressure += (util - saturation) * cap;
        if (util > 1.0 + 1e-12) pressure += (util - 1.0) * cap;
        auto extra = extraPressure.find(id);
        if (extra != extraPressure.end()) pressure += extra->second;
        const double nextValue = std::min(ceiling, std::max(0.0, decay * old + eta * pressure));
        visited.insert(id);
        if (nextValue > 1e-9) {
            next[id] = nextValue;
            maxValue = std::max(maxValue, nextValue);
        }
    }
    for (const auto& item : price) {
        if (visited.count(item.first)) continue;
        const double nextValue = std::min(ceiling, decay * item.second);
        if (nextValue > 1e-9) {
            next[item.first] = nextValue;
            maxValue = std::max(maxValue, nextValue);
        }
    }
    price.swap(next);
    ++updates;
    pricedResources = price.size();
    maxPrice = maxValue;
    lastUpdateSeconds += std::chrono::duration<double>(Clock::now() - start).count();
    return maxValue;
}

void DynamicPriceState::apply(RoutingGraph& graph) const {
    graph.searchPrices(price);
}

void generateActiveExchangeCandidates(
    RoutingGraph& graph, const std::vector<int>& group,
    const std::vector<Route>& oldRoutes,
    const std::vector<PreparedRoute>& oldPrepared,
    const Deadline& parent, double netSeconds,
    const CoRouteConfig& cfg, const DynamicPriceState& basePrices,
    std::vector<std::vector<ExchangeCandidate>>& additions,
    ExchangeStats& stats,
    const std::unordered_map<int, double>* netTimeScales) {
    additions.assign(group.size(), {});
    auto scaledNetSeconds = [&](int net) {
        double scale = 1.0;
        if (netTimeScales) {
            auto it = netTimeScales->find(net);
            if (it != netTimeScales->end()) scale = it->second;
        }
        scale = std::min(1.5, std::max(0.5, scale));
        return std::max(0.01, netSeconds * scale);
    };
    if (!cfg.exchange_enabled || group.size() < 2) return;
    if (parent.expired()) return;
    ResourceOwnerIndex owners(group.size());
    for (size_t i = 0; i < group.size(); ++i) {
        if (!oldPrepared[i]) return;
        owners.add(i, oldPrepared[i]);
    }
    ++stats.groups;
    const int maxDesires = std::max(1, cfg.exchange_max_per_group);
    // Rank group members by current physical cost descending (blocked/high-cost
    // nets ask for resources first).
    std::vector<size_t> orderIdx(group.size());
    for (size_t i = 0; i < group.size(); ++i) orderIdx[i] = i;
    std::stable_sort(orderIdx.begin(), orderIdx.end(), [&](size_t a, size_t b) {
        if (oldPrepared[a]->cost() != oldPrepared[b]->cost())
            return oldPrepared[a]->cost() > oldPrepared[b]->cost();
        return group[a] < group[b];
    });
    int desiresDone = 0;
    for (size_t ai : orderIdx) {
        if (desiresDone >= maxDesires || parent.expired()) break;
        const int netA = group[ai];
        std::vector<int> sitesA = oldPrepared[ai]->hbtSites();
        std::sort(sitesA.begin(), sitesA.end());
        const ResourceReadView viewA = graph.groupView(netA, group);
        ExchangeCandidate desire;
        const bool singleDieA = ([&]() {
            const auto& gn = graph.model.nets[netA];
            return (gn.localNet[0] >= 0) != (gn.localNet[1] >= 0);
        })();
        PriceMap noPenalty;
        std::unordered_set<Resource> noBan;
        ExchangeStats localStats;
        if (!buildCandidate(graph, netA, viewA, parent, scaledNetSeconds(netA),
                            cfg, basePrices, noPenalty, noBan, sitesA,
                            singleDieA && cfg.die_borrowing, cfg.dual_forest,
                            desire, localStats))
            continue;
        stats.timeoutCount += localStats.timeoutCount;
        stats.candidateBuilds += localStats.candidateBuilds;
        // Determine resources of A's desire route not already used by A itself,
        // and which group member(s) currently own them.
        std::unordered_set<Resource> ownA;
        for (const auto& item : oldPrepared[ai]->resources()) ownA.insert(item.first);
        std::unordered_set<Resource> desiredSet;
        std::vector<Resource> contested;
        std::vector<size_t> blockers;
        for (const auto& item : desire.prepared->resources()) {
            const Resource r = item.first;
            desiredSet.insert(r);
            if (ownA.count(r)) continue;
            for (size_t bi = group.size(); bi-- > 0;) {
                if (bi == ai) continue;
                if (!owners.byNet[bi].count(r)) continue;
                contested.push_back(r);
                if (std::find(blockers.begin(), blockers.end(), bi) == blockers.end())
                    blockers.push_back(bi);
            }
        }
        if (blockers.empty()) continue;
        std::sort(contested.begin(), contested.end());
        contested.erase(std::unique(contested.begin(), contested.end()), contested.end());
        desire.desired = true;
        desire.reverse = false;
        desire.blockers.clear();
        for (size_t bi : blockers) desire.blockers.push_back(group[bi]);
        desire.contested = contested;
        // Do not add a pure duplicate of an existing route with no change.
        if (desire.prepared->resources() == oldPrepared[ai]->resources()) continue;
        additions[ai].push_back(desire);
        ++stats.desires;
        ++stats.desireCandidates;
        ++desiresDone;
        // Reverse-driven Stage-2 called for each blocker B: search for B
        // alternatives while heavily penalising and forbidding the contested
        // resources required by A's desire route.
        std::unordered_set<Resource> banned(contested.begin(), contested.end());
        PriceMap penalty;
        const double penaltyValue = std::max(0.1, cfg.exchange_penalty);
        for (Resource r : contested) penalty[r] = penaltyValue;
        std::vector<size_t> handled;
        std::vector<size_t> queue = blockers;
        size_t reverseBudget = 2;
        while (!queue.empty() && reverseBudget > 0 && !parent.expired()) {
            const size_t bi = queue.front();
            queue.erase(queue.begin());
            if (bi == ai || std::find(handled.begin(), handled.end(), bi) != handled.end())
                continue;
            handled.push_back(bi);
            --reverseBudget;
            ++stats.reverseCalls;
            const int netB = group[bi];
            std::vector<int> sitesB = oldPrepared[bi]->hbtSites();
            std::sort(sitesB.begin(), sitesB.end());
            const ResourceReadView viewB = graph.groupView(netB, group);
            ExchangeCandidate reverse;
            const bool singleDieB = ([&]() {
                const auto& gn = graph.model.nets[netB];
                return (gn.localNet[0] >= 0) != (gn.localNet[1] >= 0);
            })();
            ExchangeStats reverseStats;
            if (buildCandidate(graph, netB, viewB, parent, scaledNetSeconds(netB),
                               cfg, basePrices, penalty, banned, sitesB,
                               singleDieB && cfg.die_borrowing, cfg.dual_forest,
                               reverse, reverseStats)) {
                ++stats.reverseCandidates;
                reverse.reverse = true;
                reverse.desired = false;
                reverse.blockers.assign(1, netA);
                reverse.contested.assign(contested.begin(), contested.end());
                // If the reverse candidate itself now needs resources owned by
                // another group member C, add C to the controlled exchange
                // frontier (bounded by group size / reverseBudget).
                std::unordered_set<Resource> ownB;
                for (const auto& item : oldPrepared[bi]->resources()) ownB.insert(item.first);
                for (const auto& item : reverse.prepared->resources()) {
                    if (ownB.count(item.first) || banned.count(item.first)) continue;
                    for (size_t ci = 0; ci < group.size(); ++ci) {
                        if (ci == ai || ci == bi) continue;
                        if (!owners.byNet[ci].count(item.first)) continue;
                        if (std::find(handled.begin(), handled.end(), ci) == handled.end() &&
                            std::find(queue.begin(), queue.end(), ci) == queue.end())
                            queue.push_back(ci);
                    }
                }
                additions[bi].push_back(std::move(reverse));
            }
            stats.timeoutCount += reverseStats.timeoutCount;
            stats.candidateBuilds += reverseStats.candidateBuilds;
        }
    }
}

}  // namespace coroute
}  // namespace native3d

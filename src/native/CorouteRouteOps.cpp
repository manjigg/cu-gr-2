#include "CorouteRouteOps.h"
#include <boost/container/small_vector.hpp>
#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <vector>

namespace native3d {
namespace {
using TerminalAccess = std::vector<std::vector<GRPoint>>;
using TreeAdj = std::map<GRPoint, std::set<Edge>>;

// Refinement is deliberately a bounded local search, not another router.  The
// edge cap avoids turning normalization of a very large net into a second
// optimization pass; the other caps bound work even for access-point arrays.
constexpr size_t kMaxRefinementEdges = 4096;
constexpr size_t kMaxAccessOptionsPerTerminal = 8;
constexpr size_t kMaxRefinementRounds = 4;
constexpr size_t kMaxCandidateEvaluations = 32;
struct AccessRefineStats {
    size_t calls = 0, evaluations = 0, accepted = 0;
    double seconds = 0.0, costSaved = 0.0;
};
thread_local AccessRefineStats accessRefineStats;

// Build adjacency and prove that route is one connected tree.  If reached is
// non-null, it receives every vertex in that component (which is the whole
// tree on success).
bool treeAdjacency(const Route& route, TreeAdj& adj, std::set<GRPoint>* reached) {
    adj.clear();
    adj[route.root];
    for (const auto& edge : route.edges) {
        adj[edge.a].insert(edge);
        adj[edge.b].insert(edge);
    }
    if (adj.size() != route.edges.size() + 1) return false;
    std::set<GRPoint> seen{route.root};
    std::vector<GRPoint> todo{route.root};
    while (!todo.empty()) {
        const GRPoint p = todo.back();
        todo.pop_back();
        const auto at = adj.find(p);
        if (at == adj.end()) continue;
        for (const auto& edge : at->second) {
            const GRPoint q = edge.a == p ? edge.b : edge.a;
            if (seen.insert(q).second) todo.push_back(q);
        }
    }
    if (seen.size() != adj.size()) return false;
    if (reached) reached->swap(seen);
    return true;
}

// On a connected input tree, peeling every non-required leaf produces the
// unique minimal subtree spanning required.  The caller separately verifies
// the result before using it as a replacement candidate.
Route pruneTree(const Route& input, const std::set<GRPoint>& required) {
    Route result{input.root, input.edges};
    TreeAdj adj;
    adj[result.root];
    for (const auto& edge : result.edges) {
        adj[edge.a].insert(edge);
        adj[edge.b].insert(edge);
    }
    std::vector<GRPoint> leaves;
    for (const auto& entry : adj)
        if (entry.second.size() == 1 && !required.count(entry.first))
            leaves.push_back(entry.first);
    for (size_t i = 0; i < leaves.size(); ++i) {
        const GRPoint p = leaves[i];
        auto at = adj.find(p);
        if (at == adj.end() || at->second.size() != 1 || required.count(p)) continue;
        const Edge edge = *at->second.begin();
        const GRPoint other = edge.a == p ? edge.b : edge.a;
        result.edges.erase(edge);
        adj.erase(p);
        auto otherIt = adj.find(other);
        if (otherIt != adj.end()) {
            otherIt->second.erase(edge);
            if (otherIt->second.size() == 1 && !required.count(other))
                leaves.push_back(other);
        }
    }
    if (!required.empty()) result.root = *required.begin();
    return result;
}

// Conservative acceptance contract for every access-point alternative.  In
// particular, a lower scalar cost alone is never enough to replace a route.
bool validAccessCandidate(const Route& candidate, const Route& inputTree,
                          const TerminalAccess& terminals) {
    if (!std::includes(inputTree.edges.begin(), inputTree.edges.end(),
                       candidate.edges.begin(), candidate.edges.end())) return false;
    TreeAdj adj;
    std::set<GRPoint> seen;
    if (!treeAdjacency(candidate, adj, &seen)) return false;
    if (!seen.count(inputTree.root)) return false;
    for (const auto& terminal : terminals) {
        const auto hit = std::find_if(terminal.begin(), terminal.end(),
            [&](GRPoint p) { return seen.count(p) != 0; });
        if (hit == terminal.end()) return false;
    }
    return true;
}
}  // namespace

// Graph-independent core of normalizeRouteSlow, also used by the standalone
// topology regression test.  Cycle elimination follows input edge order.
bool normalizeRouteTopology(const TerminalAccess& terminals, Route& route) {
    std::map<GRPoint, GRPoint> parent;
    std::function<GRPoint(GRPoint)> find = [&](GRPoint p) {
        auto it = parent.emplace(p, p).first;
        if (it->second != p) it->second = find(it->second);
        return it->second;
    };
    std::vector<Edge> order(route.edges.begin(), route.edges.end());
    Edges tree;
    for (const auto& edge : order) {
        const GRPoint a = find(edge.a), b = find(edge.b);
        if (a == b) continue;
        // a and b are roots.  emplace(a, b) would be a no-op because find(a)
        // has already inserted a, leaving every vertex in its own set forever.
        parent.at(a) = b;
        tree.insert(edge);
    }
    TreeAdj adj;
    // The physical tree must be a single connected component containing one
    // access point of every original terminal.
    std::set<GRPoint> seen;
    if (!treeAdjacency(Route{route.root, tree}, adj, &seen)) return false;
    std::set<GRPoint> required{route.root};
    for (const auto& terminal : terminals) {
        auto hit = std::find_if(terminal.begin(), terminal.end(),
                                [&](GRPoint p) { return adj.count(p) != 0; });
        if (hit == terminal.end()) return false;
        required.insert(*hit);
    }
    route = pruneTree(Route{route.root, std::move(tree)}, required);
    return true;
}

// General path: cycle elimination in input edge order, then leaf pruning around
// the required access points.  Used only when the fast tree path cannot prove
// the route is an acyclic tree.
bool normalizeRouteSlow(const RoutingGraph& graph, int net, Route& route) {
    return normalizeRouteTopology(graph.terminals(net), route);
}

// Try deterministic one-terminal access substitutions from the current best
// tree.  Only strict improvements become the next incumbent, so this bounded
// coordinate descent cannot cycle.  The old first-access route is the initial
// incumbent and is returned unchanged if no candidate survives every check.
void refineRouteAccessPoints(const TerminalAccess& terminals, const Route& inputTree,
                             Route& route,
                             const std::function<double(const Edges&)>& edgeCost) {
    if (!edgeCost || inputTree.edges.size() > kMaxRefinementEdges) return;
    TreeAdj inputAdj;
    if (!treeAdjacency(inputTree, inputAdj, nullptr)) return;

    std::vector<std::vector<GRPoint>> options;
    std::vector<GRPoint> selected;
    options.reserve(terminals.size());
    selected.reserve(terminals.size());
    bool hasMultipleAccess = false;
    for (const auto& terminal : terminals) {
        std::vector<GRPoint> connected;
        for (const auto& p : terminal) {
            if (inputAdj.count(p) && connected.size() < kMaxAccessOptionsPerTerminal)
                connected.push_back(p);
        }
        if (connected.empty()) return;
        if (connected.size() > 1) hasMultipleAccess = true;
        selected.push_back(connected.front());
        options.push_back(std::move(connected));
    }
    if (!hasMultipleAccess || !validAccessCandidate(route, inputTree, terminals)) return;

    const double initialCost = edgeCost(route.edges);
    Route incumbent = route;
    double incumbentCost = initialCost;
    size_t evaluations = 0;
    for (size_t round = 0; round < kMaxRefinementRounds && evaluations < kMaxCandidateEvaluations;
         ++round) {
        Route best = incumbent;
        std::vector<GRPoint> bestSelection = selected;
        double bestCost = incumbentCost;
        bool improved = false;
        bool exhausted = false;
        for (size_t terminal = 0; terminal < options.size() && !exhausted; ++terminal) {
            for (const auto& access : options[terminal]) {
                if (access == selected[terminal]) continue;
                if (evaluations == kMaxCandidateEvaluations) {
                    exhausted = true;
                    break;
                }
                ++evaluations;
                ++accessRefineStats.evaluations;
                std::vector<GRPoint> trialSelection = selected;
                trialSelection[terminal] = access;
                std::set<GRPoint> required{inputTree.root};
                required.insert(trialSelection.begin(), trialSelection.end());
                Route candidate = pruneTree(inputTree, required);
                if (!validAccessCandidate(candidate, inputTree, terminals)) continue;
                const double candidateCost = edgeCost(candidate.edges);
                if (candidateCost < bestCost) {
                    bestCost = candidateCost;
                    best = std::move(candidate);
                    bestSelection = std::move(trialSelection);
                    improved = true;
                }
            }
        }
        if (!improved) break;
        incumbent = std::move(best);
        incumbentCost = bestCost;
        selected = std::move(bestSelection);
    }
    if (incumbentCost < initialCost) route = std::move(incumbent);
}

// Committed maze and pattern routes are acyclic trees.  For that common case
// the union-find cycle pass is unnecessary: connectivity is checked once, then
// every non-required leaf is peeled off.  Routes whose edge count cannot belong
// to a tree fall back to normalizeRouteSlow().  If several access points of a
// terminal occur in the input tree, a bounded subset-only refinement may then
// replace the legacy first-access result with a strictly cheaper tree.
bool normalizeRoute(const RoutingGraph& graph, int net, Route& route) {
    struct AdjEdge { Edge edge; int other; };
    using Adj = boost::container::small_vector<AdjEdge, 3>;
    const GRPoint inputRoot = route.root;
    const Resource rootId = graph.nodeId(route.root);
    std::vector<Resource> ids;
    ids.reserve(route.edges.size() * 2 + 1);
    ids.push_back(rootId);
    for (const auto& edge : route.edges) {
        ids.push_back(graph.nodeId(edge.a));
        ids.push_back(graph.nodeId(edge.b));
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    if (ids.size() != route.edges.size() + 1)
        return normalizeRouteSlow(graph, net, route);
    const int n = int(ids.size());
    std::vector<Adj> adj;
    adj.resize(size_t(n));
    std::vector<GRPoint> points;
    points.reserve(size_t(n));
    for (int i = 0; i < n; ++i) points.emplace_back(0, 0, 0, 0);
    auto indexOf = [&](Resource id) -> int {
        return int(std::lower_bound(ids.begin(), ids.end(), id) - ids.begin());
    };
    const int rootIndex = indexOf(rootId);
    points[rootIndex] = route.root;
    for (const auto& edge : route.edges) {
        const int ia = indexOf(graph.nodeId(edge.a));
        const int ib = indexOf(graph.nodeId(edge.b));
        if (ia == ib) return normalizeRouteSlow(graph, net, route);
        points[ia] = edge.a;
        points[ib] = edge.b;
        adj[ia].push_back({edge, ib});
        adj[ib].push_back({edge, ia});
    }
    std::vector<GRPoint> required;
    required.reserve(graph.terminals(net).size() + 1);
    required.push_back(route.root);
    std::vector<uint8_t> requiredIds(size_t(n), 0);
    requiredIds[rootIndex] = 1;
    Edges inputEdges;
    bool refineAccess = false;
    const bool enableAccessRefinement =
        graph.model.config.value("normalize_access_refine", false);
    for (const auto& terminal : graph.terminals(net)) {
        const auto inTree = [&](GRPoint p) {
            const Resource id = graph.nodeId(p);
            return std::binary_search(ids.begin(), ids.end(), id);
        };
        const auto hit = std::find_if(terminal.begin(), terminal.end(), inTree);
        if (hit == terminal.end()) return false;
        if (enableAccessRefinement && !refineAccess &&
            std::find_if(hit + 1, terminal.end(), inTree) != terminal.end()) {
            refineAccess = true;
            inputEdges = route.edges;
        }
        const int index = indexOf(graph.nodeId(*hit));
        required.push_back(*hit);
        requiredIds[index] = 1;
    }
    {
        std::vector<uint8_t> seen(size_t(n), 0);
        std::vector<int> todo;
        todo.reserve(size_t(n));
        todo.push_back(rootIndex);
        seen[rootIndex] = 1;
        size_t reached = 1;
        while (!todo.empty()) {
            const int p = todo.back();
            todo.pop_back();
            for (const auto& ae : adj[p]) {
                if (seen[ae.other]) continue;
                seen[ae.other] = 1;
                ++reached;
                todo.push_back(ae.other);
            }
        }
        if (reached != size_t(n)) return false;
    }
    std::vector<int> leaves;
    leaves.reserve(size_t(n));
    for (int i = 0; i < n; ++i)
        if (adj[i].size() == 1 && !requiredIds[i]) leaves.push_back(i);
    const auto sameEdge = [](const Edge& a, const Edge& b) {
        return a.type == b.type && a.site == b.site && a.a == b.a && a.b == b.b;
    };
    while (!leaves.empty()) {
        const int p = leaves.back();
        leaves.pop_back();
        if (adj[p].size() != 1 || requiredIds[p]) continue;
        const AdjEdge ae = adj[p].front();
        route.edges.erase(ae.edge);
        adj[p].clear();
        auto& other = adj[ae.other];
        const auto pos = std::find_if(other.begin(), other.end(),
            [&](const AdjEdge& x) { return x.other == p && sameEdge(x.edge, ae.edge); });
        if (pos != other.end()) other.erase(pos);
        if (other.size() == 1 && !requiredIds[ae.other]) leaves.push_back(ae.other);
    }
    if (!required.empty())
        route.root = *std::min_element(required.begin(), required.end());
    if (refineAccess) {
        const auto start = std::chrono::steady_clock::now();
        const Route inputTree{inputRoot, std::move(inputEdges)};
        const double before = graph.physicalQuality(route.edges).cost;
        refineRouteAccessPoints(graph.terminals(net), inputTree, route,
            [&](const Edges& edges) { return graph.physicalQuality(edges).cost; });
        const double after = graph.physicalQuality(route.edges).cost;
        ++accessRefineStats.calls;
        if (after + 1e-9 < before) {
            ++accessRefineStats.accepted;
            accessRefineStats.costSaved += before - after;
        }
        accessRefineStats.seconds += std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    }
    return true;
}

Json accessRefinementProfile() {
    Json out;
    out["calls"] = accessRefineStats.calls;
    out["evaluations"] = accessRefineStats.evaluations;
    out["accepted"] = accessRefineStats.accepted;
    out["seconds"] = accessRefineStats.seconds;
    out["cost_saved"] = accessRefineStats.costSaved;
    return out;
}

}  // namespace native3d

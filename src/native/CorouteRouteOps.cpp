#include "CorouteRouteOps.h"
#include <boost/container/small_vector.hpp>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <vector>

namespace native3d {
// General path: cycle elimination in input edge order, then leaf pruning around
// the required access points.  Used only when the fast tree path cannot prove
// the route is an acyclic tree.
bool normalizeRouteSlow(const RoutingGraph& graph, int net, Route& route) {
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
        parent.emplace(a, b);
        tree.insert(edge);
    }
    std::map<GRPoint, std::set<Edge>> adj;
    adj[route.root];
    for (const auto& edge : tree) {
        adj[edge.a].insert(edge);
        adj[edge.b].insert(edge);
    }
    // The physical tree must be a single connected component containing one
    // access point of every original terminal.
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
    std::set<GRPoint> required{route.root};
    for (const auto& terminal : graph.terminals(net)) {
        auto hit = std::find_if(terminal.begin(), terminal.end(),
                                [&](GRPoint p) { return adj.count(p) != 0; });
        if (hit == terminal.end()) return false;
        required.insert(*hit);
    }
    // Remove dangling non-terminal leaves left by alternative candidates.
    std::vector<GRPoint> leaves;
    for (const auto& entry : adj)
        if (entry.second.size() == 1) leaves.push_back(entry.first);
    for (size_t i = 0; i < leaves.size(); ++i) {
        const GRPoint p = leaves[i];
        if (required.count(p)) continue;
        auto at = adj.find(p);
        if (at == adj.end() || at->second.size() != 1) continue;
        const Edge edge = *at->second.begin();
        const GRPoint other = edge.a == p ? edge.b : edge.a;
        tree.erase(edge);
        adj.erase(p);
        auto otherIt = adj.find(other);
        if (otherIt != adj.end()) {
            otherIt->second.erase(edge);
            if (otherIt->second.size() == 1) leaves.push_back(other);
        }
    }
    route.edges.swap(tree);
    if (!required.empty()) route.root = *required.begin();
    return true;
}

// Committed maze and pattern routes are acyclic trees.  For that common case
// the union-find cycle pass is unnecessary: connectivity is checked once, then
// every non-required leaf is peeled off.  The resulting edge set is exactly the
// minimal subtree spanning the required access points, which is the same tree
// the general path produces.  Routes whose edge count cannot belong to a tree
// fall back to normalizeRouteSlow().
bool normalizeRoute(const RoutingGraph& graph, int net, Route& route) {
    struct AdjEdge { Edge edge; int other; };
    using Adj = boost::container::small_vector<AdjEdge, 3>;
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
    for (const auto& terminal : graph.terminals(net)) {
        const auto hit = std::find_if(terminal.begin(), terminal.end(),
            [&](GRPoint p) {
                const Resource id = graph.nodeId(p);
                return std::binary_search(ids.begin(), ids.end(), id);
            });
        if (hit == terminal.end()) return false;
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
    return true;
}

}  // namespace native3d

// Standalone regression tests for route-tree normalization.  These tests use
// the graph-independent topology cores; no LEF/DEF fixture or router is needed.
#include "native/CorouteRouteOps.h"
#include <algorithm>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace native3d {
// Link-only stub for the unused RoutingGraph entry points in CorouteRouteOps.cpp.
// The tests below inject their own cost lambda into refineRouteAccessPoints.
// Do not add RoutingGraph.cpp to this small test target (it defines the real
// production implementation of this method).
double RoutingGraph::cost(const Edges& edges) const {
    return static_cast<double>(edges.size());
}
}  // namespace native3d

// physicalQuality() is inline and may reference this method even though the
// graph-independent tests never evaluate a production RoutingGraph.
DBU GridGraph::getEdgeLength(unsigned, unsigned) const {
    return 0;
}

namespace {
using namespace native3d;
int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

bool isConnectedTree(const Route& route, const RouteTerminalAccess& terminals,
                     const GRPoint& originalRoot) {
    std::map<GRPoint, std::set<GRPoint>> adj;
    adj[route.root];
    adj[originalRoot];
    for (const auto& edge : route.edges) {
        if (edge.a == edge.b) return false;
        adj[edge.a].insert(edge.b);
        adj[edge.b].insert(edge.a);
    }
    if (adj.size() != route.edges.size() + 1) return false;
    std::set<GRPoint> seen{route.root};
    std::vector<GRPoint> todo{route.root};
    while (!todo.empty()) {
        const GRPoint p = todo.back();
        todo.pop_back();
        for (const auto& q : adj[p])
            if (seen.insert(q).second) todo.push_back(q);
    }
    if (seen.size() != adj.size() || !seen.count(originalRoot)) return false;
    for (const auto& terminal : terminals) {
        if (std::none_of(terminal.begin(), terminal.end(),
                         [&](const GRPoint& p) { return seen.count(p) != 0; })) return false;
    }
    return true;
}

double unitEdgeCost(const Edges& edges) {
    return static_cast<double>(edges.size());
}

bool sameEdges(const Edges& a, const Edges& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](const Edge& x, const Edge& y) { return !(x < y) && !(y < x); });
}
}  // namespace

int main() {
    const GRPoint root(0, 0, 0, 0);

    // A four-edge cycle must become a three-edge connected tree.  This fails
    // with the former parent.emplace(root, root) no-op union implementation.
    {
        const GRPoint a(0, 0, 1, 0), b(0, 0, 1, 1), c(0, 0, 0, 1);
        Route route{root, {Edge(root, a, GREdgeType::WIRE),
                           Edge(a, b, GREdgeType::WIRE),
                           Edge(b, c, GREdgeType::WIRE),
                           Edge(c, root, GREdgeType::WIRE)}};
        const RouteTerminalAccess terminals{{a}, {b}, {c}};
        check(normalizeRouteTopology(terminals, route), "cyclic route normalizes successfully");
        check(route.edges.size() == 3, "cycle elimination removes exactly one edge");
        check(isConnectedTree(route, terminals, root), "cycle normalization preserves a single tree");
    }

    // Entire dangling nonterminal chains must be peeled, not just their first
    // leaf, while the required root and terminal remain connected.
    {
        const GRPoint terminal(0, 0, 1, 0), d1(0, 0, 2, 0), d2(0, 0, 3, 0);
        const GRPoint side1(0, 0, 0, 1), side2(0, 0, 0, 2);
        Route route{root, {Edge(root, terminal, GREdgeType::WIRE),
                           Edge(terminal, d1, GREdgeType::WIRE),
                           Edge(d1, d2, GREdgeType::WIRE),
                           Edge(root, side1, GREdgeType::WIRE),
                           Edge(side1, side2, GREdgeType::WIRE)}};
        const RouteTerminalAccess terminals{{terminal}};
        check(normalizeRouteTopology(terminals, route), "leaf pruning normalizes successfully");
        check(sameEdges(route.edges, Edges{Edge(root, terminal, GREdgeType::WIRE)}),
              "all nonterminal leaf chains are pruned");
        check(isConnectedTree(route, terminals, root), "leaf pruning preserves required connectivity");
    }

    // Terminal 0 lists the remote access A first and the near via access B
    // second.  The legacy result keeps R-C-M-A (three wires).  Selecting B and
    // pruning the now-unneeded M/A branch keeps R-C plus R-B at lower cost.
    {
        const GRPoint c(0, 0, 1, 0), middle(0, 0, 2, 0), remote(0, 0, 3, 0);
        const GRPoint nearVia(0, 1, 0, 0);
        const Edge rc(root, c, GREdgeType::WIRE);
        const Edge cm(c, middle, GREdgeType::WIRE);
        const Edge ma(middle, remote, GREdgeType::WIRE);
        const Edge rb(root, nearVia, GREdgeType::VIA);
        const Route original{root, {rc, cm, ma, rb}};
        const RouteTerminalAccess terminals{{remote, nearVia}, {c}};

        Route legacy = original;
        check(normalizeRouteTopology(terminals, legacy), "legacy multi-access baseline succeeds");
        check(sameEdges(legacy.edges, Edges{rc, cm, ma}), "baseline preserves first-access behavior");

        Route refined = legacy;
        refineRouteAccessPoints(terminals, original, refined, unitEdgeCost);
        check(sameEdges(refined.edges, Edges{rc, rb}), "multi-access refinement removes redundant wire branch");
        check(unitEdgeCost(refined.edges) < unitEdgeCost(legacy.edges),
              "multi-access replacement strictly lowers cost");
        check(std::includes(original.edges.begin(), original.edges.end(),
                            refined.edges.begin(), refined.edges.end()),
              "refined route is a subset of the original input tree");
        check(isConnectedTree(refined, terminals, root),
              "refinement preserves root, single-tree connectivity, and every terminal");

        Route repeated = legacy;
        refineRouteAccessPoints(terminals, original, repeated, unitEdgeCost);
        check(sameEdges(repeated.edges, refined.edges) && repeated.root == refined.root,
              "multi-access refinement is deterministic");

        Route fallback = legacy;
        refineRouteAccessPoints(terminals, original, fallback, [](const Edges& edges) {
            double value = 0;
            for (const auto& edge : edges) value += edge.type == GREdgeType::WIRE ? 1.0 : 10.0;
            return value;
        });
        check(sameEdges(fallback.edges, legacy.edges) && fallback.root == legacy.root,
              "non-improving alternative leaves the legacy result unchanged");
    }

    std::cout << "{\"status\":\"" << (failures ? "FAILED" : "PASSED")
              << "\",\"failures\":" << failures << "}\n";
    return failures ? 1 : 0;
}

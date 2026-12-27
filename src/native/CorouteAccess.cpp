#include "CorouteAccess.h"
#include "FluteTopology.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <queue>
#include <set>
#include <stdexcept>

namespace native3d {
std::vector<std::vector<GRPoint>> jointPatternAccess(
    const RoutingGraph& graph, int die,
    const std::vector<std::vector<GRPoint>>& access,
    double wireWeight, double viaWeight) {
    const double units = double(graph.model.units);
    auto pairScore = [&](const GRPoint& a, const GRPoint& b) {
        const XY ca = graph.center(a), cb = graph.center(b);
        const double d = (std::abs(ca[0] - cb[0]) +
                          std::abs(ca[1] - cb[1])) / units;
        return wireWeight * d + viaWeight * std::abs(a.layerIdx - b.layerIdx);
    };
    std::vector<GRPoint> chosen(access.size(), GRPoint(die, 0, 0, 0));
    if (access.size() == 2 && !access[0].empty() && !access[1].empty()) {
        double best = std::numeric_limits<double>::infinity();
        for (const auto& a : access[0])
            for (const auto& b : access[1]) {
                const double score = pairScore(a, b);
                if (score < best) {
                    best = score;
                    chosen[0] = a;
                    chosen[1] = b;
                }
            }
    } else if (!access.empty()) {
        int64_t lx = INT64_MAX, hx = INT64_MIN;
        int64_t ly = INT64_MAX, hy = INT64_MIN;
        for (const auto& group : access) for (const auto& p : group) {
            const XY c = graph.center(p);
            lx = std::min(lx, c[0]); hx = std::max(hx, c[0]);
            ly = std::min(ly, c[1]); hy = std::max(hy, c[1]);
        }
        const XY center{{(lx + hx) / 2, (ly + hy) / 2}};
        for (size_t i = 0; i < access.size(); ++i) {
            if (access[i].empty()) continue;
            double best = std::numeric_limits<double>::infinity();
            for (const auto& p : access[i]) {
                const XY c = graph.center(p);
                const double score = std::abs(c[0] - center[0]) +
                                     std::abs(c[1] - center[1]);
                if (score < best) {
                    best = score;
                    chosen[i] = p;
                }
            }
        }
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t i = 0; i < access.size(); ++i) {
                if (access[i].empty()) continue;
                double best = std::numeric_limits<double>::infinity();
                for (const auto& p : access[i]) {
                    double score = 0.;
                    for (size_t j = 0; j < access.size(); ++j) {
                        if (j == i || access[j].empty()) continue;
                        score += pairScore(p, chosen[j]);
                    }
                    if (score < best) {
                        best = score;
                        chosen[i] = p;
                    }
                }
            }
        }
    }
    std::vector<std::vector<GRPoint>> filtered(access.size());
    for (size_t i = 0; i < access.size(); ++i) {
        if (access[i].empty()) continue;
        for (const auto& p : access[i])
            if (p.x == chosen[i].x && p.y == chosen[i].y)
                filtered[i].push_back(p);
        if (filtered[i].empty()) filtered[i].push_back(chosen[i]);
    }
    return filtered;
}

// Build terminal groups ordered by the projected FLUTE tree (root-to-leaf BFS),
// with every projected Steiner node represented by flexible all-layer points on
// the dies used by the net.  Original terminal groups remain authoritative.
std::vector<std::vector<GRPoint>> fluteOrderedTerminals(
    const RoutingGraph& graph, int net,
    const std::shared_ptr<const ProjectedTopology>& topoPtr) {
    const auto& original = graph.terminals(net);
    auto topo = topoPtr ? topoPtr : projectTopology(graph, net);
    if (topo->adjacent.empty()) return original;
    const auto& pinsAt = topo->projection;
    bool hasDie[2] = {false, false};
    for (const auto& group : original)
        for (const auto& p : group)
            if (p.dieIdx >= 0 && p.dieIdx < 2) hasDie[p.dieIdx] = true;
    XY root = topo->adjacent.begin()->first;
    for (const auto& item : pinsAt)
        if (topo->adjacent.count(item.first)) { root = item.first; break; }
    std::vector<XY> order;
    std::set<XY> seen;
    std::queue<XY> q;
    q.push(root);
    seen.insert(root);
    while (!q.empty()) {
        const XY u = q.front();
        q.pop();
        order.push_back(u);
        for (const XY& v : topo->adjacent.at(u))
            if (seen.insert(v).second) q.push(v);
    }
    std::vector<std::vector<GRPoint>> groups;
    std::vector<uint8_t> usedPin(original.size(), 0);
    for (const XY& xy : order) {
        auto pit = pinsAt.find(xy);
        if (pit != pinsAt.end()) {
            for (int pinIdx : pit->second) {
                if (pinIdx < 0 || pinIdx >= int(original.size())) continue;
                if (original[pinIdx].empty()) continue;
                groups.push_back(original[pinIdx]);
                usedPin[size_t(pinIdx)] = 1;
            }
        } else {
            std::vector<GRPoint> points;
            for (int d = 0; d < 2; ++d) {
                if (!hasDie[d]) continue;
                try {
                    const XY local = graph.model.dies[d]->transform.local(xy);
                    const int x = graph.cell(d, 0, local[0]);
                    const int y = graph.cell(d, 1, local[1]);
                    const int layers = int(graph.model.dies[d]->grid.getNumLayers());
                    for (int l = 0; l < layers; ++l) {
                        GRPoint p(d, l, x, y);
                        if (graph.validPoint(p)) points.push_back(p);
                    }
                } catch (const std::exception&) {}
            }
            if (!points.empty()) groups.push_back(std::move(points));
        }
    }
    for (size_t i = 0; i < original.size(); ++i)
        if (!usedPin[i] && !original[i].empty()) groups.push_back(original[i]);
    return groups.empty() ? original : groups;
}

}  // namespace native3d

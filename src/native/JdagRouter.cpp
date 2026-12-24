#include "JdagRouter.h"
#include "FluteTopology.h"
#include "GuideOutput.h"
#include <ctime>
#include "SparseMaze.h"
#include "MedianRegion.h"
#include "gr/PatternRoute.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <numeric>
#include <random>
#include <sys/resource.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <boost/filesystem.hpp>

namespace native3d {
namespace {

using Clock = std::chrono::steady_clock;
using Key = std::array<int, 6>;
struct KeyHash {
    size_t operator()(const Key& key) const {
        size_t hash = 1469598103934665603ull;
        for(int value : key) {
            hash ^= static_cast<uint32_t>(value);
            hash *= 1099511628211ull;
        }
        return hash;
    }
};

double secondsSince(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

struct Accumulator {
    double& target;
    Clock::time_point start = Clock::now();
    explicit Accumulator(double& value) : target(value) {}
    ~Accumulator() { target += secondsSince(start); }
};

double cpuSeconds() {
    timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) return 0.0;
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

struct CpuAccumulator {
    double& target;
    double start = cpuSeconds();
    explicit CpuAccumulator(double& value) : target(value) {}
    ~CpuAccumulator() { target += cpuSeconds() - start; }
};

double positive(const Json& cfg, const char* key, double fallback) {
    const double value = cfg.value(key, fallback);
    if (!std::isfinite(value) || value <= 0)
        throw std::invalid_argument(std::string("Invalid ") + key);
    return value;
}

struct Counters {
    size_t dagNodes = 0, dagEdges = 0, dagStreams = 0;
    size_t portalVisited = 0, portalIncluded = 0, portalTruncations = 0;
    size_t intervalNodes = 0, bsNodes = 0, naiveNodes = 0, singleStreamNodes = 0;
    size_t dpFallbacks = 0, dpIntervals = 0, dpMaskUpdates = 0;
    size_t dpCalls = 0, dpSuccess = 0, dpFailed = 0, dpTimeout = 0;
    size_t dagAttempts = 0, dagWorkLimit = 0;
    size_t stage2Attempts = 0, stage2Accepted = 0;
    size_t stage3Attempts = 0, stage3Accepted = 0;
    size_t mazeTimeouts = 0;
    size_t traceFailures = 0, validationFailures = 0, highFanoutAccepted = 0, highFanoutFailed = 0;
    double attachSeconds = 0, dpCoreSeconds = 0;
    size_t streamDistribution[65] = {0};
    std::map<std::string, size_t> fallbackReasons;
};

struct NetState {
    std::shared_ptr<Route> route;
    PreparedRoute prepared;
    std::shared_ptr<const ProjectedTopology> topology;
    std::string method = "unrouted";
    std::string reason;
    std::set<int> blockers;
    double proxy = jdag::infinity;
};

struct DagSolution {
    Route route{{0, 0, 0}, {}};
    double proxy = jdag::infinity;
    std::vector<int> hbtSites;
    bool solved = false;
};

// Per-batch evaluation result.  Workers only touch their own slot; all ledger
// mutation happens in the serial commit loop, so the batch barrier is the
// single synchronization point between candidate generation and bookkeeping.
struct JointCandidate {
    Route route{{0, 0, 0}, {}};
    PreparedRoute prepared;
    std::vector<int> hbtSites;
    std::set<int> blockers;
    std::string reason;
    std::string method;
    double proxy = jdag::infinity;
    double fluteSeconds = 0, dagSeconds = 0, dpSeconds = 0;
    double traceSeconds = 0, validationSeconds = 0;
    Counters counters;
    bool solved = false;
};

struct MazeCandidate {
    Route route{{0, 0, 0}, {}};
    PreparedRoute prepared;
    std::string reason;
    double mazeSeconds = 0, validationSeconds = 0;
    size_t attempts = 0;
    bool timeout = false;
    bool solved = false;
};

void mergeCounters(Counters& dst, const Counters& src) {
    dst.dagNodes += src.dagNodes;
    dst.dagEdges += src.dagEdges;
    dst.dagStreams += src.dagStreams;
    dst.portalVisited += src.portalVisited;
    dst.portalIncluded += src.portalIncluded;
    dst.portalTruncations += src.portalTruncations;
    dst.intervalNodes += src.intervalNodes;
    dst.bsNodes += src.bsNodes;
    dst.naiveNodes += src.naiveNodes;
    dst.singleStreamNodes += src.singleStreamNodes;
    dst.dpFallbacks += src.dpFallbacks;
    dst.dpIntervals += src.dpIntervals;
    dst.dpMaskUpdates += src.dpMaskUpdates;
    dst.dpCalls += src.dpCalls;
    dst.dpSuccess += src.dpSuccess;
    dst.dpFailed += src.dpFailed;
    dst.dpTimeout += src.dpTimeout;
    dst.dagAttempts += src.dagAttempts;
    dst.dagWorkLimit += src.dagWorkLimit;
    dst.mazeTimeouts += src.mazeTimeouts;
    dst.traceFailures += src.traceFailures;
    dst.validationFailures += src.validationFailures;
    dst.attachSeconds += src.attachSeconds;
    dst.dpCoreSeconds += src.dpCoreSeconds;
    for (int i = 0; i <= 64; ++i) dst.streamDistribution[i] += src.streamDistribution[i];
    for (const auto& item : src.fallbackReasons)
        dst.fallbackReasons[item.first] += item.second;
}

// Deterministic fork/join over a fixed candidate count.  The worker only fills
// its own result slot; no graph or state mutation is allowed inside `task`.
template <typename Task>
void parallelFor(int count, int threads, Task task) {
    if (count <= 0) return;
    const int workers = std::max(1, std::min(threads, count));
    if (workers == 1) {
        for (int i = 0; i < count; ++i) task(i);
        return;
    }
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    pool.reserve(workers);
    for (int t = 0; t < workers; ++t)
        pool.emplace_back([&]() {
            int index = 0;
            while ((index = next.fetch_add(1)) < count) task(index);
        });
    for (auto& worker : pool) worker.join();
}

// A single-net solver over one frozen resource snapshot.  Resource prices are
// read once through edgeCost() and remain fixed during the entire DAG DP.
class JdagSolver {
public:
    JdagSolver(const RoutingGraph& graph, int net, const ResourceReadView* view,
               const Deadline& deadline, const jdag::Options& options,
               Counters& counters)
        : graph(graph), net(net), view(view), deadline(deadline),
          options(options), counters(counters) {
        bottom = bottomLayerCount(graph);
        top = int(graph.model.dies[1]->grid.getNumLayers());
        layers = bottom + top;
        interface = bottom - 1;
    }

    DagSolution solve(const PortalDAG& dag) {
        this->dag = &dag;
        choices.assign(dag.nodes.size(), {});
        predecessor.assign(dag.nodes.size(), {});
        attachments.assign(dag.nodes.size(), {});
        for (size_t id = 0; id < dag.nodes.size(); ++id) {
            deadline.check();
            solveNode(int(id));
        }
        DagSolution result;
        int root = -1, rootLayer = -1;
        double best = jdag::infinity;
        for (int candidate : dag.roots) {
            for (int k = 0; k < layers; ++k) {
                const auto& choice = choices[candidate][k];
                if (choice.cost < best) {
                    best = choice.cost;
                    root = candidate;
                    rootLayer = k;
                }
            }
        }
        if (root < 0 || !std::isfinite(best)) return result;
        const int die = dieOfUnified(graph, rootLayer);
        GRPoint point = dag.nodes[root].point[die];
        point.layerIdx = localOfUnified(graph, rootLayer);
        result.route.root = point;
        result.proxy = best;
        std::set<int> sites;
        trace(root, rootLayer, result.route.edges, sites);
        result.hbtSites.assign(sites.begin(), sites.end());
        result.solved = true;
        return result;
    }

private:
    const RoutingGraph& graph;
    int net;
    const ResourceReadView* view;
    const Deadline& deadline;
    const jdag::Options& options;
    Counters& counters;
    int bottom = 0, top = 0, layers = 0, interface = -1;
    const PortalDAG* dag = nullptr;
    std::vector<std::vector<jdag::Choice>> choices;
    std::vector<std::vector<std::vector<int>>> predecessor;
    std::vector<std::vector<int>> attachments;
    std::unordered_map<Resource, double> edgeCache;
    std::unordered_map<Key, double, KeyHash> segmentCache;

    static double safeAdd(double a, double b) {
        if (!std::isfinite(a) || !std::isfinite(b)) return jdag::infinity;
        const double value = a + b;
        return std::isfinite(value) ? value : jdag::infinity;
    }

    double edgeCost(const Edge& edge) {
        const Resource id = graph.resourceId(edge);
        const auto found = edgeCache.find(id);
        if (found != edgeCache.end()) return found->second;
        const double value = graph.stepCost(net, edge, view);
        edgeCache.emplace(id, value);
        return value;
    }

    double lineCost(GRPoint from, GRPoint to, int die, int localLayer) {
        if (from.x == to.x && from.y == to.y) return 0.;
        if (localLayer < 1) return jdag::infinity;
        const Key key{{die, localLayer,
                       std::min(from.x, to.x), std::min(from.y, to.y),
                       std::max(from.x, to.x), std::max(from.y, to.y)}};
        const auto cached = segmentCache.find(key);
        if (cached != segmentCache.end()) return cached->second;
        const auto& grid = graph.model.dies[die]->grid;
        const int axis = int(grid.getLayerDirection(localLayer));
        if (from[1 - axis] != to[1 - axis]) {
            segmentCache.emplace(key, jdag::infinity);
            return jdag::infinity;
        }
        double cost = 0;
        GRPoint p = from;
        while (p != to) {
            deadline.check();
            GRPoint q = p;
            q[axis] += p[axis] < to[axis] ? 1 : -1;
            const double step = edgeCost(Edge(p, q, GREdgeType::WIRE));
            if (!std::isfinite(step)) {
                cost = jdag::infinity;
                break;
            }
            cost += step;
            p = q;
        }
        segmentCache.emplace(key, cost);
        return cost;
    }

    void lineEdges(GRPoint from, GRPoint to, int localLayer) {
        if (from.x == to.x && from.y == to.y) return;
        const int axis = int(graph.model.dies[from.dieIdx]->grid.getLayerDirection(localLayer));
        GRPoint p = from;
        while (p != to) {
            GRPoint q = p;
            q[axis] += p[axis] < to[axis] ? 1 : -1;
            lineBuffer->insert(Edge(p, q, GREdgeType::WIRE));
            p = q;
        }
    }

    double verticalCost(int nodeId, int k) {
        const auto& node = dag->nodes[nodeId];
        if (k == interface) {
            if (node.site < 0) return jdag::infinity;
            const auto& site = graph.sites.at(node.site);
            if (site.transitions.size() != 1) return jdag::infinity;
            return edgeCost(site.transitions.front());
        }
        const int die = k < interface ? 0 : 1;
        if (!node.valid[die]) return jdag::infinity;
        const int local0 = localOfUnified(graph, k);
        const int local1 = localOfUnified(graph, k + 1);
        GRPoint a = node.point[die], b = a;
        a.layerIdx = std::min(local0, local1);
        b.layerIdx = std::max(local0, local1);
        return edgeCost(Edge(a, b, GREdgeType::VIA));
    }

    void solveNode(int id) {
        const auto& node = dag->nodes[id];
        choices[id].assign(layers, jdag::Choice{});
        for (auto& choice : choices[id]) choice.layers.assign(node.streams.size(), -1);
        if (node.pin >= 0) {
            for (int die : {0, 1}) {
                if (!node.valid[die]) continue;
                const int k = unifiedOfLocal(graph, die, node.point[die].layerIdx);
                if (k >= 0 && k < layers) {
                    choices[id][k].cost = 0;
                    choices[id][k].low = choices[id][k].high = k;
                }
            }
            return;
        }
        const int streams = int(node.streams.size());
        if (streams < 0 || streams > 64) throw std::logic_error("Invalid stream count");
        counters.streamDistribution[streams]++;

        jdag::Problem problem;
        problem.bottomLayers = bottom;
        problem.topLayers = top;
        problem.vertical.assign(layers - 1, jdag::infinity);
        problem.layerValid.assign(layers, 0);
        for (int k = 0; k < layers; ++k)
            problem.layerValid[k] = node.valid[dieOfUnified(graph, k)];
        for (int k = 0; k + 1 < layers; ++k) problem.vertical[k] = verticalCost(id, k);

        problem.attach.assign(streams, std::vector<double>(layers, jdag::infinity));
        predecessor[id].assign(streams, std::vector<int>(layers, -1));
        const auto attachStart = Clock::now();
        for (int stream = 0; stream < streams; ++stream) {
            const auto& arcs = node.streams[stream];
            for (int k = 0; k < layers; ++k) {
                const int die = dieOfUnified(graph, k);
                if (!node.valid[die]) continue;
                const int local = localOfUnified(graph, k);
                double best = jdag::infinity;
                int bestArc = -1;
                for (int a = 0; a < int(arcs.size()); ++a) {
                    const DAGArc& arc = arcs[a];
                    if (arc.die >= 0 && arc.die != die) continue;
                    const auto& source = dag->nodes[arc.source];
                    if (!source.valid[die]) continue;
                    if (!std::isfinite(choices[arc.source][k].cost)) continue;
                    GRPoint from = source.point[die], to = node.point[die];
                    from.layerIdx = to.layerIdx = local;
                    const double wire = lineCost(from, to, die, local);
                    const double candidate = safeAdd(choices[arc.source][k].cost, wire);
                    if (candidate < best) {
                        best = candidate;
                        bestArc = a;
                    }
                }
                problem.attach[stream][k] = best;
                predecessor[id][stream][k] = bestArc;
            }
        }
        counters.attachSeconds += secondsSince(attachStart);
        deadline.check();
        ++counters.dpCalls;
        const auto coreStart = Clock::now();
        jdag::Result solved = jdag::solve(problem, options);
        counters.dpCoreSeconds += secondsSince(coreStart);
        counters.dpIntervals += solved.stats.intervals;
        counters.dpMaskUpdates += solved.stats.maskUpdates;
        if (solved.stats.used == jdag::Solver::BS) ++counters.bsNodes;
        else if (solved.stats.used == jdag::Solver::Naive) ++counters.naiveNodes;
        else ++counters.intervalNodes;
        if (solved.stats.singleStream) ++counters.singleStreamNodes;
        if (!solved.stats.fallback.empty()) {
            ++counters.dpFallbacks;
            ++counters.fallbackReasons[solved.stats.fallback];
        }
        choices[id] = std::move(solved.exposed);
        attachments[id] = std::move(solved.attachment);
        if (attachments[id].size() != size_t(layers) * size_t(streams))
            throw std::logic_error("Unified DP returned an invalid flat trace");
    }

    void trace(int id, int k, Edges& output, std::set<int>& sites) {
        deadline.check();
        const auto& node = dag->nodes[id];
        if (node.pin >= 0) return;
        const auto& choice = choices[id][k];
        if (!std::isfinite(choice.cost))
            throw std::logic_error("Backtrack reached an unreachable state");
        for (int q = choice.low; q < choice.high; ++q) {
            if (q == interface) {
                if (node.site < 0) throw std::logic_error("Vertical chain crosses the interface without a portal");
                const auto& site = graph.sites.at(node.site);
                if (site.transitions.size() != 1)
                    throw std::logic_error("Portal transition is not unique");
                output.insert(site.transitions.front());
                sites.insert(node.site);
                continue;
            }
            const int die = q < interface ? 0 : 1;
            const int local0 = localOfUnified(graph, q);
            const int local1 = localOfUnified(graph, q + 1);
            GRPoint a = node.point[die], b = a;
            a.layerIdx = std::min(local0, local1);
            b.layerIdx = std::max(local0, local1);
            output.insert(Edge(a, b, GREdgeType::VIA));
        }
        const int streamCount = int(node.streams.size());
        for (int stream = 0; stream < streamCount; ++stream) {
            const int q = attachments[id][size_t(k) * streamCount + stream];
            if (q < 0) throw std::logic_error("Missing flat stream attachment");
            const int arcIndex = predecessor[id][stream][q];
            if (arcIndex < 0) throw std::logic_error("Missing stream predecessor trace");
            const DAGArc& arc = node.streams[stream][arcIndex];
            const int die = dieOfUnified(graph, q);
            const auto& source = dag->nodes[arc.source];
            GRPoint from = source.point[die], to = node.point[die];
            from.layerIdx = to.layerIdx = localOfUnified(graph, q);
            lineBuffer = &output;
            lineEdges(from, to, localOfUnified(graph, q));
            trace(arc.source, q, output, sites);
        }
    }

    Edges* lineBuffer = nullptr;
};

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

bool pressured(const RoutingGraph& graph, const NetState& state) {
    if (!state.prepared) return true;
    // This scan runs for every net in every Stage 3 round.  The dense ledger
    // mirror turns each query into one array load instead of a std::map find;
    // the predicate itself is unchanged (total > capacity + epsilon).
    for (const auto& item : state.prepared->resources())
        if (graph.usage(item.first) > graph.capacity(item.first) + 1e-12)
            return true;
    return false;
}

struct RouteQuality {
    size_t unrouted = 0;
    double overflow = 0;
    double base = 0;
};

RouteQuality qualityOf(const RoutingGraph& graph, const std::vector<NetState>& states) {
    RouteQuality q;
    for (const auto& state : states) {
        if (!state.prepared) ++q.unrouted;
        else q.base += state.prepared->cost();
    }
    q.overflow = graph.overflowSquared();
    return q;
}

}  // namespace

int routeF2fJdag(MultiDieDesign& model, const std::string& output) {
    if (output.empty()) throw std::invalid_argument("Specify -output with a new directory");
    const auto& cfg = model.config;
    if (cfg.value("routing_mode", std::string("exact")) != "f2f_jdag")
        throw std::invalid_argument("routeF2fJdag requires routing_mode=f2f_jdag");
    if (model.parameters.threads < 1 || model.parameters.threads > 64)
        throw std::invalid_argument("Invalid F2F-JDAG thread count");
    if (cfg.value("prefer_hbt_nonincrease", false) || cfg.count("hbt_budget"))
        throw std::invalid_argument("F2F-JDAG excludes HBT quantity protection or budget");
    if (cfg.value("enable_hbt_footprint", false))
        throw std::invalid_argument("F2F-JDAG does not enable coupled landing footprints");
    boost::filesystem::create_directories(output);
    if (!boost::filesystem::is_empty(output))
        throw std::invalid_argument("Output directory already contains files: " + output);

    Json report;
    const auto wallStart = Clock::now();
    double initializationSeconds = 0, dagBuildSeconds = 0, dpSeconds = 0,
           fluteSeconds = 0, traceSeconds = 0, validationSeconds = 0,
           commitSeconds = 0, mazeSeconds = 0, outputSeconds = 0;
    // Profiling only: process CPU time and call counts per phase.  None of
    // these values are read by any routing decision.
    double initializationCpu = 0, stage1Cpu = 0, stage2Cpu = 0, stage3Cpu = 0,
           patternCpu = 0, mazeCpu = 0, validationCpu = 0, commitCpu = 0,
           outputCpu = 0, stage1Wall = 0, stage2Wall = 0, stage3Wall = 0,
           patternWall = 0;
    size_t attemptCalls = 0, stage1Attempts = 0, attemptMazeCalls = 0,
           mazeReroutes = 0, validateCalls = 0, prepareCalls = 0,
           commitCalls = 0, computeJointCalls = 0, patternAttempts = 0;
    double saveBestWall = 0, saveBestCpu = 0, publishWall = 0, publishCpu = 0,
           resultPrepWall = 0, resultPrepCpu = 0;
    size_t saveBestCalls = 0;
    size_t publishSkipped = 0;
    Counters counters;
    size_t mazeExpansions = 0;

    std::unique_ptr<RoutingGraph> graph;
    {
        Accumulator timer(initializationSeconds);
        CpuAccumulator cpu(initializationCpu);
        graph.reset(new RoutingGraph(model));
    }
    for (const auto& site : graph->sites) {
        if (site.second.transitions.empty()) continue;
        if (site.second.transitions.size() != 1)
            throw std::invalid_argument("F2F-JDAG requires one HBT landing layer pair");
        for (const auto& p : {site.second.transitions.front().a, site.second.transitions.front().b})
            if (p.layerIdx + 1 != int(graph->model.dies[p.dieIdx]->grid.getNumLayers()))
                throw std::invalid_argument("F2F-JDAG requires topmost-metal HBT landing on both dies");
    }
    initializeFlute();

    JdagConfig config;
    config.dp.solver = jdag::Solver::Adaptive;
    const std::string solverName = cfg.value("dp_solver", std::string("adaptive"));
    if (solverName == "interval") config.dp.solver = jdag::Solver::Interval;
    else if (solverName == "bs") config.dp.solver = jdag::Solver::BS;
    else if (solverName == "naive") config.dp.solver = jdag::Solver::Naive;
    else if (solverName != "adaptive") throw std::invalid_argument("Unknown dp_solver");
    config.dp.maxSubsetStates = static_cast<size_t>(
        cfg.value("dp_max_subset_states", Json(1048576)).get<uint64_t>());
    config.dp.maxStreamsForBS = cfg.value("dp_max_streams_bs", Json(12)).get<int>();
    config.dp.intervalConstant = cfg.value("dp_interval_constant", 1.0);
    config.dp.bsConstant = cfg.value("dp_bs_constant", 0.55);
    config.portalWidth = cfg.value("jdag_portal_width", Json(4)).get<uint64_t>();
    config.maxPortalWidth = cfg.value("jdag_max_portal_width", Json(32)).get<uint64_t>();
    config.stage2Rounds = cfg.value("jdag_stage2_rounds", Json(3)).get<unsigned>();
    config.stage3Rounds = cfg.value("jdag_stage3_rounds", Json(4)).get<unsigned>();
    config.sparseStride = cfg.value("sparse_stride", Json(4)).get<int>();
    config.netSeconds = positive(cfg, "jdag_net_seconds", 1.0);
    config.largeNetPins = cfg.value("jdag_large_net_pins", Json(128)).get<int>();
    config.largeNetSeconds = positive(cfg, "jdag_large_net_seconds", 10.0);
    config.mazeLargeNetSeconds = positive(cfg, "jdag_maze_large_net_seconds", 60.0);
    if (config.largeNetPins < 1) throw std::invalid_argument("Invalid large-net pin threshold");
    if (config.portalWidth < 1 || config.maxPortalWidth < config.portalWidth ||
        config.sparseStride < 1 || config.stage2Rounds > 100 || config.stage3Rounds > 100)
        throw std::invalid_argument("Invalid F2F-JDAG search dimensions");
    const double seedSeconds = positive(cfg, "seed_seconds", 1200);
    const double stageSeconds = positive(cfg, "stage_seconds", 120);
    const double stage2Seconds = positive(cfg, "jdag_stage2_seconds", stageSeconds);
    const double stage3Seconds = positive(cfg, "jdag_stage3_seconds", stageSeconds);
    const double mazeNetSeconds = positive(cfg, "jdag_maze_net_seconds", config.netSeconds);
    const double repairSeconds = cfg.value("jdag_repair_seconds", 30.0);
    config.hugeFallbackPins = cfg.value("jdag_huge_fallback_pins", Json(200)).get<int>();
    config.hugeFallbackMaxPins = cfg.value("jdag_fallback_max_pins", Json(1 << 30)).get<int>();
    if (config.hugeFallbackMaxPins < config.hugeFallbackPins)
        throw std::invalid_argument("Invalid fallback pin window");
    config.hugeFallbackSites = cfg.value("jdag_huge_fallback_sites", Json(8)).get<int>();
    config.hugeFallbackTrials = cfg.value("jdag_huge_fallback_trials", Json(8)).get<int>();
    config.hugeFallbackNetSeconds = positive(cfg, "jdag_huge_fallback_net_seconds", 60.0);
    const double hugeFallbackSeconds = cfg.value("jdag_huge_fallback_seconds", 0.0);
    if (!std::isfinite(hugeFallbackSeconds) || hugeFallbackSeconds < 0)
        throw std::invalid_argument("Invalid huge-net fallback budget");
    // Optional pre-Stage-3 pass of the same restricted candidate constructor.
    // Giant nets that the Stage 1 budget did not reach are cheap here, while
    // the strict maze would spend tens of milliseconds per net on them.
    const double fallbackBeforeSeconds = cfg.value("jdag_fallback_before_seconds", 0.0);
    if (!std::isfinite(fallbackBeforeSeconds) || fallbackBeforeSeconds < 0)
        throw std::invalid_argument("Invalid pre-Stage-3 fallback budget");
    // Single-die nets cannot cross the bond; route them with the baseline
    // per-die pattern candidate before the joint DP.  Cross-die nets keep the
    // portal-embedded DAG and joint DP unchanged.
    const double localPatternSeconds = cfg.value("jdag_local_pattern_seconds", 0.0);
    if (!std::isfinite(localPatternSeconds) || localPatternSeconds < 0)
        throw std::invalid_argument("Invalid local pattern budget");
    const int localPatternMinPins = std::max(1, cfg.value(
        "jdag_local_pattern_min_pins", Json(1)).get<int>());
    auto globalNetName = [&](int net) {
        return graph->model.nets[net].localNet[0] >= 0 ?
            graph->model.dies[0]->design->getAllNets().at(graph->model.nets[net].localNet[0]).getName() :
            std::string("NET_") + std::to_string(net);
    };
    if (!std::isfinite(repairSeconds) || repairSeconds < 0)
        throw std::invalid_argument("Invalid repair budget");
    const double wlRefineSeconds = cfg.value("jdag_wl_refine_seconds", 0.0);
    if (!std::isfinite(wlRefineSeconds) || wlRefineSeconds < 0)
        throw std::invalid_argument("Invalid WL refinement budget");
    const int wlRefineRounds = std::max(1, cfg.value(
        "jdag_wl_refine_rounds", Json(1)).get<int>());
    const int wlRefineMaxNets = std::max(0, cfg.value(
        "jdag_wl_refine_max_nets", Json(0)).get<int>());
    const bool wlRefineLocalFirst = cfg.value(
        "jdag_wl_refine_local_first", false);
    const double alphaO = cfg.value("jdag_overflow_weight", 1.0);
    if (!std::isfinite(alphaO) || alphaO < 0)
        throw std::invalid_argument("Invalid overflow weight");
    const int threadCount = model.parameters.threads;
    // Candidate evaluation is batched.  A batch of 4*threads nets keeps every
    // worker busy while bounding the number of candidates that become stale
    // between the snapshot barrier and the serial commit.
    const int batchSize = std::max(1, cfg.value("jdag_batch",
        Json(threadCount > 1 ? threadCount * 4 : 1)).get<int>());
    // Strict-capacity batches are kept smaller: stale HBT choices within one
    // batch are rejected by the serial commit and must be recomputed.
    const int stage3Batch = std::max(1, cfg.value("jdag_stage3_batch",
        Json(threadCount > 1 ? threadCount : 1)).get<int>());
    // Strict-capacity batches are much more sensitive to snapshot staleness
    // (an HBT site taken by an earlier commit invalidates the candidate), so
    // parallel Stage 3 is opt-in; Stage 1 uses the negotiable policy and is
    // safely batch-parallel by default.
    const bool parallelStage3 = cfg.value("jdag_parallel_stage3", false);
    // Spatial batching: only put nets whose expanded pin bounding boxes are
    // pairwise disjoint into the same speculative batch.  Disjoint boxes make
    // shared-track and HBT-site collisions between batch mates unlikely, so
    // the serial commit stops falling back and the parallel search survives.
    const bool spatialParallelStage3 =
        cfg.value("jdag_parallel_stage3_spatial", false);
    const int64_t parallelStage3Margin = std::max<int64_t>(0,
        cfg.value("jdag_parallel_stage3_margin", Json(4000)).get<int64_t>());

    report["inventory"] = model.inventory();
    report["algorithm"] = "F2F-JDAG";
    report["routing_mode"] = "f2f_jdag";
    report["thread_count"] = threadCount;
    report["batch_size"] = batchSize;
    report["parallel_stage3"] = parallelStage3;
    report["parallel_stage3_spatial"] = spatialParallelStage3;
    report["parallel_stage3_margin"] = parallelStage3Margin;
    report["dp_solver"] = solverName;
    report["capacity_policy"] = "wire/via negotiable in stages 1/2; strict in stage 3; HBT always exclusive";
    report["weights"] = cfg.at("weights");

    std::vector<NetState> state(model.nets.size());
    std::vector<int> order(model.nets.size());
    std::iota(order.begin(), order.end(), 0);
    std::vector<int64_t> hpwl(model.nets.size());
    std::vector<int64_t> netPins(model.nets.size());
    // Pin bounding boxes feed the spatially disjoint parallel Stage-3 batch
    // selector; they are only read, never mutated.
    std::vector<XY> netLow(model.nets.size()), netHigh(model.nets.size());
    // Pins per die: a cross-die net (both counts positive) must consume at
    // least one exclusive HBT site.  The hbt_first order routes those nets
    // before small local nets so the scarce sites are not taken first.
    std::vector<std::array<int, 2>> netDiePins(model.nets.size());
    for (int net : order) {
        const auto& pins = graph->terminals(net);
        netPins[net] = int64_t(pins.size());
        XY low = graph->center(pins.front().front());
        XY high = low;
        std::array<int, 2> byDie{0, 0};
        for (const auto& group : pins) {
            if (!group.empty() && group.front().dieIdx >= 0 &&
                group.front().dieIdx < 2)
                ++byDie[group.front().dieIdx];
            const XY xy = graph->center(group.front());
            for (int axis : {0, 1}) {
                low[axis] = std::min(low[axis], xy[axis]);
                high[axis] = std::max(high[axis], xy[axis]);
            }
        }
        netDiePins[net] = byDie;
        hpwl[net] = (high[0] - low[0]) + (high[1] - low[1]);
        netLow[net] = low;
        netHigh[net] = high;
    }
    const std::string netOrder = cfg.value("jdag_order", std::string("hpwl"));
    if (netOrder == "pin_hpwl") {
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return std::tie(netPins[a], hpwl[a], a) <
                   std::tie(netPins[b], hpwl[b], b);
        });
    } else if (netOrder == "hard_first") {
        // Hardest (largest fanout) nets first.  A time-limited Stage 1 must not
        // leave the nets that Stage 3 maze cannot recover at the tail.
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return std::tie(netPins[a], hpwl[a], a) >
                   std::tie(netPins[b], hpwl[b], b);
        });
    } else if (netOrder == "hbt_first") {
        // HBT-site contention order: cross-die nets first, highest HBT demand
        // first.  Sites are exclusive (capacity 1), so letting small local
        // nets take them before the multi-crossing giants only creates
        // fallback/retry pressure; this order is a sort, not extra routing.
        auto crossDie = [&](int n) {
            return netDiePins[n][0] > 0 && netDiePins[n][1] > 0;
        };
        auto demand = [&](int n) {
            return std::min(netDiePins[n][0], netDiePins[n][1]);
        };
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            const bool ca = crossDie(a), cb = crossDie(b);
            if (ca != cb) return ca;
            if (ca && demand(a) != demand(b)) return demand(a) > demand(b);
            return std::tie(netPins[a], hpwl[a], a) <
                   std::tie(netPins[b], hpwl[b], b);
        });
    } else if (netOrder == "random") {
        // Order-sensitivity probe for the global HBT-assignment study.
        std::mt19937 rng(cfg.value("jdag_order_seed", Json(1)).get<unsigned>());
        std::shuffle(order.begin(), order.end(), rng);
    } else {
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return std::tie(hpwl[a], a) < std::tie(hpwl[b], b);
        });
    }

    graph->capacityPolicy(CapacityPolicy::JDAGIntermediate);

    // Single-die candidate fast path.  A net with a local net on exactly one
    // die cannot use an HBT; the portal DAG degenerates to a per-die problem.
    // The baseline CUGR pattern candidate is much cheaper there and is still
    // submitted through the unified resource transaction and validation.
    // Cross-die nets continue to use the portal-embedded DAG and joint DP.
    if (localPatternSeconds > 0) {
        const auto start = Clock::now();
        const double patternCpuStart = cpuSeconds();
        Deadline deadline(localPatternSeconds);
        size_t committed = 0, failed = 0;
        for (int net : order) {
            if (deadline.expired()) break;
            if (state[net].prepared) continue;
            const auto& globalNet = graph->model.nets[net];
            const bool hasTop = globalNet.localNet[0] >= 0;
            const bool hasBtm = globalNet.localNet[1] >= 0;
            if (hasTop == hasBtm) continue;  // cross-die or unmapped
            const int die = hasTop ? 0 : 1;
            auto access = graph->terminals(net);
            if (int(access.size()) < localPatternMinPins) continue;
            if (access.empty()) { ++failed; continue; }
            try {
                GRNet local(net, globalNetName(net), access, nullptr);
                PatternRoute pattern(local, graph->model.dies[die]->grid, graph->parameters());
                pattern.constructSteinerTree();
                pattern.constructRoutingDAG();
                pattern.run();
                const auto tree = local.getRoutingTree();
                if (!tree) { ++failed; continue; }
                Edges edges;
                GRPoint root(die, tree->layerIdx, tree->x, tree->y);
                std::function<void(std::shared_ptr<GRTreeNode>)> collect =
                    [&](std::shared_ptr<GRTreeNode> node) {
                        for (const auto& child : node->children) {
                            if (node->layerIdx == child->layerIdx) {
                                const int axis = int(graph->model.dies[die]->grid.getLayerDirection(node->layerIdx));
                                int l = std::min((*node)[axis], (*child)[axis]);
                                int h = std::max((*node)[axis], (*child)[axis]);
                                int r = (*node)[1 - axis];
                                for (int c = l; c < h; ++c) {
                                    GRPoint a(die, node->layerIdx, axis == 0 ? c : r, axis == 0 ? r : c);
                                    GRPoint b(die, node->layerIdx, axis == 0 ? c + 1 : r, axis == 0 ? r : c + 1);
                                    edges.insert(Edge(a, b, GREdgeType::WIRE));
                                }
                            } else {
                                int l = std::min(node->layerIdx, child->layerIdx);
                                int h = std::max(node->layerIdx, child->layerIdx);
                                for (int layer = l; layer < h; ++layer) {
                                    GRPoint a(die, layer, node->x, node->y);
                                    GRPoint b(die, layer + 1, node->x, node->y);
                                    edges.insert(Edge(a, b, GREdgeType::VIA));
                                }
                            }
                            collect(child);
                        }
                    };
                collect(tree);
                Route route{root, edges};
                if (!normalizeRoute(*graph, net, route)) { ++failed; continue; }
                const auto view = graph->readView(net);
                PreparedRoute prepared = graph->prepareRoute(net, route, true);
                graph->validatePrepared(net, route, prepared, &view);
                graph->commitPrepared(net, prepared, true);
                state[net].route = std::make_shared<Route>(std::move(route));
                state[net].prepared = prepared;
                state[net].method = "local_pattern";
                state[net].reason.clear();
                state[net].proxy = jdag::infinity;
                ++committed;
            } catch (const std::exception&) {
                ++failed;
            }
        }
        report["local_pattern_seconds"] = secondsSince(start);
        report["local_pattern_committed"] = committed;
        report["local_pattern_failed"] = failed;
        patternWall = secondsSince(start);
        patternCpu += cpuSeconds() - patternCpuStart;
        patternAttempts = committed + failed;
    }

    // Attempt one net.  Stage 1 commits a new route; later stages use a
    // transaction and accept only a lexicographic quality improvement.
    auto attempt = [&](int net, unsigned expansion, size_t width, const Deadline& parent,
                       int stage, bool allowReplace) -> bool {
        ++attemptCalls;
        if (stage == 1) ++stage1Attempts;
        const int pinCount = int(graph->terminals(net).size());
        const double netLimit = pinCount >= config.largeNetPins
            ? config.largeNetSeconds : config.netSeconds;
        Deadline limit(parent, netLimit);
        auto& current = state[net];
        try {
            const auto view = graph->readView(net);
            if (!current.topology) {
                Accumulator timer(fluteSeconds);
                current.topology = projectTopology(*graph, net);
            }
            PortalDAG dag;
            {
                Accumulator timer(dagBuildSeconds);
                ++counters.dagAttempts;
                dag = buildPortalDAG(*graph, net, *current.topology, width, expansion, &view, limit);
            }
            counters.dagNodes += dag.nodes.size();
            counters.dagEdges += dag.edgeCount();
            counters.dagStreams += dag.streamCount();
            counters.portalVisited += dag.portalVisited;
            counters.portalIncluded += dag.portalIncluded;
            counters.portalTruncations += dag.portalTruncations;
            for (Resource resource : dag.blocked)
                for (int owner : graph->users(resource))
                    if (owner != net) current.blockers.insert(owner);

            DagSolution solution;
            {
                Accumulator timer(dpSeconds);
                JdagSolver solver(*graph, net, &view, limit, config.dp, counters);
                solution = solver.solve(dag);
            }
            if (!solution.solved) {
                ++counters.dpFailed;
                current.reason = "NO_DAG_ROUTE";
                return false;
            }
            ++counters.dpSuccess;
            {
                Accumulator timer(traceSeconds);
                if (!normalizeRoute(*graph, net, solution.route)) {
                    ++counters.traceFailures;
                    current.reason = "NORMALIZE_FAILED";
                    return false;
                }
            }
            PreparedRoute prepared;
            {
                Accumulator timer(validationSeconds);
                CpuAccumulator cpu(validationCpu);
                ++validateCalls;
                ++prepareCalls;
                graph->validate(net, solution.route, &view, true);
                prepared = graph->prepareRoute(net, solution.route, true);
            }
            if (current.prepared) {
                if (!allowReplace) return false;
                const double deltaOverflow = graph->overflowSquaredDelta(current.prepared, prepared);
                const double deltaCost = prepared->cost() - current.prepared->cost();
                const bool better = deltaOverflow < -1e-12 ||
                    (std::abs(deltaOverflow) <= 1e-12 && deltaCost < -1e-9);
                if (!better) return false;
            }
            {
                Accumulator timer(commitSeconds);
                CpuAccumulator cpu(commitCpu);
                ++commitCalls;
                bool committed = false;
                if (current.prepared) committed = graph->replacePrepared(net, prepared, true);
                else committed = (graph->commitPrepared(net, prepared, true), true);
                if (!committed) {
                    ++counters.validationFailures;
                    current.reason = "RESOURCE_COMMIT_REJECTED";
                    return false;
                }
            }
            current.route = std::make_shared<Route>(std::move(solution.route));
            current.prepared = prepared;
            current.proxy = solution.proxy;
            current.reason.clear();
            current.method = stage == 1 ? "joint_DP_stage1" :
                             stage == 2 ? "joint_DP_stage2" : "sparse_maze";
            current.topology.reset();
            if (stage == 2) ++counters.stage2Accepted;
            if (stage == 3) ++counters.stage3Accepted;
            return true;
        } catch (const SearchTimeout&) {
            if (stage == 3) ++counters.mazeTimeouts;
            else ++counters.dpTimeout;
            current.reason = "SEARCH_LIMIT";
            return false;
        } catch (const DAGWorkLimit&) {
            ++counters.dagWorkLimit;
            current.reason = "DAG_NODE_LIMIT";
            return false;
        } catch (const std::exception& error) {
            ++counters.dpFailed;
            current.reason = error.what();
            return false;
        }
    };

    auto mazeAttempt = [&](int net, const Deadline& parent) -> bool {
        ++attemptMazeCalls;
        const int pinCount = int(graph->terminals(net).size());
        const double netLimit = pinCount >= config.largeNetPins
            ? config.mazeLargeNetSeconds : mazeNetSeconds;
        Deadline limit(parent, netLimit);
        auto& current = state[net];
        if (current.prepared) ++mazeReroutes;
        try {
            const auto view = graph->readView(net);
            Routes routes;
            {
                Accumulator timer(mazeSeconds);
                CpuAccumulator cpu(mazeCpu);
                ++counters.stage3Attempts;
                MazeEffort effort;
                SparseMaze maze(*graph, net, limit, &view, &effort);
                routes = maze.seed(config.sparseStride, false);
                mazeExpansions += effort.expanded;
            }
            if (routes.empty()) {
                current.reason = "MAZE_FAILED";
                return false;
            }
            Route candidate = std::move(routes.front());
            if (!normalizeRoute(*graph, net, candidate)) return false;
            PreparedRoute prepared;
            {
                Accumulator timer(validationSeconds);
                CpuAccumulator cpu(validationCpu);
                ++validateCalls;
                ++prepareCalls;
                prepared = graph->prepareRoute(net, candidate, true);
                graph->validatePrepared(net, candidate, prepared, &view);
            }
            if (current.prepared) {
                const double deltaOverflow = graph->overflowSquaredDelta(current.prepared, prepared);
                const double deltaCost = prepared->cost() - current.prepared->cost();
                const bool better = deltaOverflow < -1e-12 ||
                    (std::abs(deltaOverflow) <= 1e-12 && deltaCost < -1e-9);
                if (!better) return false;
                Accumulator timer(commitSeconds);
                CpuAccumulator cpu(commitCpu);
                ++commitCalls;
                if (!graph->replacePrepared(net, prepared, true)) return false;
            } else {
                Accumulator timer(commitSeconds);
                CpuAccumulator cpu(commitCpu);
                ++commitCalls;
                graph->commitPrepared(net, prepared, true);
            }
            current.route = std::make_shared<Route>(std::move(candidate));
            current.prepared = prepared;
            current.method = "sparse_maze";
            current.reason.clear();
            current.proxy = jdag::infinity;
            ++counters.stage3Accepted;
            return true;
        } catch (const SearchTimeout&) {
            ++counters.mazeTimeouts;
            current.reason = "MAZE_LIMIT";
            return false;
        } catch (const std::exception& error) {
            current.reason = error.what();
            return false;
        }
    };

    // Snapshot-era joint candidate used by the batched Stage 1 path.  The
    // frozen view is read-only; ledger mutation happens in the commit loop.
    auto computeJoint = [&](int net, unsigned expansion, size_t width,
                            const Deadline& parent,
                            const std::set<int>* forcedSites = nullptr,
                            bool allowPrepared = false) -> JointCandidate {
        ++computeJointCalls;
        JointCandidate candidate;
        if (state[net].prepared && !allowPrepared) {
            candidate.reason = "ALREADY_ROUTED";
            return candidate;
        }
        const int pinCount = int(graph->terminals(net).size());
        const double netLimit = pinCount >= config.largeNetPins
            ? config.largeNetSeconds : config.netSeconds;
        Deadline limit(parent, netLimit);
        auto& local = candidate.counters;
        try {
            const auto view = graph->readView(net);
            std::shared_ptr<const ProjectedTopology> topology;
            {
                const auto start = Clock::now();
                topology = projectTopology(*graph, net);
                candidate.fluteSeconds = secondsSince(start);
            }
            PortalDAG dag;
            {
                const auto start = Clock::now();
                ++local.dagAttempts;
                dag = buildPortalDAG(*graph, net, *topology, width, expansion, &view, limit,
                                     forcedSites);
                candidate.dagSeconds = secondsSince(start);
            }
            local.dagNodes += dag.nodes.size();
            local.dagEdges += dag.edgeCount();
            local.dagStreams += dag.streamCount();
            local.portalVisited += dag.portalVisited;
            local.portalIncluded += dag.portalIncluded;
            local.portalTruncations += dag.portalTruncations;
            for (Resource resource : dag.blocked)
                for (int owner : graph->users(resource))
                    if (owner != net) candidate.blockers.insert(owner);

            DagSolution solution;
            {
                const auto start = Clock::now();
                JdagSolver solver(*graph, net, &view, limit, config.dp, local);
                solution = solver.solve(dag);
                candidate.dpSeconds = secondsSince(start);
            }
            if (!solution.solved) {
                ++local.dpFailed;
                candidate.reason = "NO_DAG_ROUTE";
                return candidate;
            }
            ++local.dpSuccess;
            {
                const auto start = Clock::now();
                if (!normalizeRoute(*graph, net, solution.route)) {
                    ++local.traceFailures;
                    candidate.reason = "NORMALIZE_FAILED";
                    return candidate;
                }
                candidate.traceSeconds = secondsSince(start);
            }
            {
                const auto start = Clock::now();
                graph->validate(net, solution.route, &view);
                candidate.prepared = graph->prepareRoute(net, solution.route);
                candidate.validationSeconds = secondsSince(start);
            }
            candidate.route = std::move(solution.route);
            candidate.proxy = solution.proxy;
            candidate.hbtSites = std::move(solution.hbtSites);
            candidate.method = "joint_DP_stage1";
            candidate.solved = true;
        } catch (const SearchTimeout&) {
            ++local.dpTimeout;
            candidate.reason = "SEARCH_LIMIT";
        } catch (const DAGWorkLimit&) {
            ++local.dagWorkLimit;
            candidate.reason = "DAG_NODE_LIMIT";
        } catch (const std::exception& error) {
            ++local.dpFailed;
            candidate.reason = error.what();
        }
        return candidate;
    };

    // Snapshot-era maze candidate used by the batched Stage 3 path.
    auto computeMaze = [&](int net, const Deadline& parent) -> MazeCandidate {
        MazeCandidate candidate;
        const int pinCount = int(graph->terminals(net).size());
        const double netLimit = pinCount >= config.largeNetPins
            ? config.mazeLargeNetSeconds : mazeNetSeconds;
        Deadline limit(parent, netLimit);
        try {
            const auto view = graph->readView(net);
            Routes routes;
            {
                const auto start = Clock::now();
                ++candidate.attempts;
                SparseMaze maze(*graph, net, limit, &view);
                routes = maze.seed(config.sparseStride, false);
                candidate.mazeSeconds = secondsSince(start);
            }
            if (routes.empty()) {
                candidate.reason = "MAZE_FAILED";
                return candidate;
            }
            Route route = std::move(routes.front());
            if (!normalizeRoute(*graph, net, route)) {
                candidate.reason = "NORMALIZE_FAILED";
                return candidate;
            }
            {
                const auto start = Clock::now();
                candidate.prepared = graph->prepareRoute(net, route, true);
                graph->validatePrepared(net, route, candidate.prepared, &view);
                candidate.validationSeconds = secondsSince(start);
            }
            candidate.route = std::move(route);
            candidate.solved = true;
        } catch (const SearchTimeout&) {
            candidate.timeout = true;
            candidate.reason = "MAZE_LIMIT";
        } catch (const std::exception& error) {
            candidate.reason = error.what();
        }
        return candidate;
    };

    // Stage 1: native joint initial routing on every net.
    report["stages"] = Json::array();
    {
        const auto start = Clock::now();
        const double stage1CpuStart = cpuSeconds();
        Deadline deadline(seedSeconds);
        size_t processed = 0;
        if (threadCount == 1) {
            for (int net : order) {
                if (deadline.expired()) break;
                if (state[net].prepared) continue;  // local-pattern fast path
                attempt(net, 0, config.portalWidth, deadline, 1, false);
                if (++processed % 1000 == 0)
                    std::cout << "JDAG_PROGRESS stage=1 nets=" << processed
                              << " seconds=" << secondsSince(start) << std::endl;
            }
        } else {
            for (size_t begin = 0; begin < order.size(); begin += batchSize) {
                if (deadline.expired()) break;
                const size_t end = std::min(order.size(), begin + batchSize);
                const int count = int(end - begin);
                std::vector<JointCandidate> batch(count);
                parallelFor(count, threadCount, [&](int i) {
                    batch[i] = computeJoint(order[begin + i], 0, config.portalWidth, deadline);
                });
                for (int i = 0; i < count; ++i) {
                    const int net = order[begin + i];
                    auto& candidate = batch[i];
                    if (state[net].prepared) continue;  // local-pattern fast path
                    Accumulator commitTimer(commitSeconds);
                    mergeCounters(counters, candidate.counters);
                    fluteSeconds += candidate.fluteSeconds;
                    dagBuildSeconds += candidate.dagSeconds;
                    dpSeconds += candidate.dpSeconds;
                    traceSeconds += candidate.traceSeconds;
                    validationSeconds += candidate.validationSeconds;
                    for (int owner : candidate.blockers)
                        state[net].blockers.insert(owner);
                    ++processed;
                    if (!candidate.solved) {
                        state[net].reason = candidate.reason;
                    } else if (!graph->available(*candidate.prepared)) {
                        // Another net earlier in this batch took the same HBT
                        // site (or a spacing neighbor).  Recompute this net
                        // against the live ledger, exactly as the serial path
                        // would have seen it.
                        attempt(net, 0, config.portalWidth, deadline, 1, false);
                    } else {
                        graph->commitPrepared(net, candidate.prepared);
                        state[net].route = std::make_shared<Route>(std::move(candidate.route));
                        state[net].prepared = candidate.prepared;
                        state[net].proxy = candidate.proxy;
                        state[net].method = candidate.method;
                        state[net].reason.clear();
                    }
                    if (processed % 1000 == 0)
                        std::cout << "JDAG_PROGRESS stage=1 nets=" << processed
                                  << " seconds=" << secondsSince(start) << std::endl;
                }
            }
        }
        stage1Wall = secondsSince(start);
        stage1Cpu += cpuSeconds() - stage1CpuStart;
        report["stages"].push_back({{"stage", 1}, {"seconds", secondsSince(start)},
            {"processed", processed}, {"stop_reason", deadline.expired() ? "SEARCH_LIMIT" : "TASKS_COMPLETE"}});
    }

    std::vector<NetState> best;
    auto saveBest = [&]() {
        Accumulator timer(saveBestWall);
        CpuAccumulator cpu(saveBestCpu);
        ++saveBestCalls;
        const auto q = qualityOf(*graph, state);
        if (q.unrouted || q.overflow > 1e-20) return;
        // Snapshot only the nets whose committed route changed since the last
        // snapshot.  A PreparedRoute is the immutable identity of one commit,
        // so an equal shared pointer pair means the stored route and metadata
        // are still the committed ones.  This avoids deep-copying every route
        // set once per Stage 3 round.
        if (best.size() != state.size()) {
            best = state;
            return;
        }
        for (size_t net = 0; net < state.size(); ++net)
            if (best[net].prepared != state[net].prepared)
                best[net] = state[net];
    };
    saveBest();

    // Stage 2: portal-aware DAG augmentation and transactional rerouting.
    {
        const auto start = Clock::now();
        const double stage2CpuStart = cpuSeconds();
        Deadline deadline(stage2Seconds);
        size_t processed = 0;
        for (unsigned round = 0; round < config.stage2Rounds && !deadline.expired(); ++round) {
            bool changed = false;
            const size_t width = std::min(config.maxPortalWidth,
                config.portalWidth * (size_t(1) << std::min<unsigned>(round + 1, 5)));
            std::vector<int> work = order;
            std::stable_sort(work.begin(), work.end(), [&](int a, int b) {
                return bool(state[a].prepared) < bool(state[b].prepared);
            });
            for (int net : work) {
                if (deadline.expired()) break;
                if (!pressured(*graph, state[net])) continue;
                ++counters.stage2Attempts;
                if (attempt(net, round + 1, width, deadline, 2, true)) changed = true;
                ++processed;
            }
            saveBest();
            if (!changed) break;
        }
        stage2Wall = secondsSince(start);
        stage2Cpu += cpuSeconds() - stage2CpuStart;
        report["stages"].push_back({{"stage", 2}, {"seconds", secondsSince(start)},
            {"processed", processed}, {"attempts", counters.stage2Attempts},
            {"stop_reason", deadline.expired() ? "SEARCH_LIMIT" : "TASKS_COMPLETE"}});
    }

    auto patternFallback = [&](int net, const Deadline& parent) -> bool {
        // Failure reasons are retained on the net for unrouted_nets.tsv.
        const int pinCount = int(graph->terminals(net).size());
        if (pinCount < config.hugeFallbackPins ||
            pinCount > config.hugeFallbackMaxPins) return false;
        const double netLimit = config.hugeFallbackNetSeconds;
        Deadline limit(parent, netLimit);
        const auto view = graph->readView(net);
        std::string failReason = "NO_AVAILABLE_PORTAL";
        const auto& globalNet = graph->model.nets[net];
        const bool mappedTop = globalNet.localNet[0] >= 0;
        const bool mappedBottom = globalNet.localNet[1] >= 0;
        // A single-die high-fanout net gets the baseline pattern candidate on
        // its own die (no HBT); it must never borrow the other die.
        if (mappedTop != mappedBottom) {
            const int die = mappedTop ? 0 : 1;
            try {
                auto access = graph->terminals(net);
                GRNet local(net, globalNetName(net), access, nullptr);
                PatternRoute pattern(local, graph->model.dies[die]->grid, graph->parameters());
                pattern.constructSteinerTree();
                pattern.constructRoutingDAG();
                pattern.run();
                const auto tree = local.getRoutingTree();
                if (!tree) {
                    state[net].reason = "PATTERN_EMPTY";
                    ++counters.highFanoutFailed;
                    return false;
                }
                Edges edges;
                GRPoint root(die, tree->layerIdx, tree->x, tree->y);
                std::function<void(std::shared_ptr<GRTreeNode>)> collect =
                    [&](std::shared_ptr<GRTreeNode> node) {
                        for (const auto& child : node->children) {
                            if (node->layerIdx == child->layerIdx) {
                                const int axis = int(graph->model.dies[die]->grid.getLayerDirection(node->layerIdx));
                                int l = std::min((*node)[axis], (*child)[axis]);
                                int h = std::max((*node)[axis], (*child)[axis]);
                                int r = (*node)[1 - axis];
                                for (int c = l; c < h; ++c) {
                                    GRPoint a(die, node->layerIdx, axis == 0 ? c : r, axis == 0 ? r : c);
                                    GRPoint b(die, node->layerIdx, axis == 0 ? c + 1 : r, axis == 0 ? r : c + 1);
                                    edges.insert(Edge(a, b, GREdgeType::WIRE));
                                }
                            } else {
                                int l = std::min(node->layerIdx, child->layerIdx);
                                int h = std::max(node->layerIdx, child->layerIdx);
                                for (int layer = l; layer < h; ++layer) {
                                    GRPoint a(die, layer, node->x, node->y);
                                    GRPoint b(die, layer + 1, node->x, node->y);
                                    edges.insert(Edge(a, b, GREdgeType::VIA));
                                }
                            }
                            collect(child);
                        }
                    };
                collect(tree);
                Route route{root, edges};
                if (!normalizeRoute(*graph, net, route)) {
                    state[net].reason = "NORMALIZE_FAILED";
                    ++counters.highFanoutFailed;
                    return false;
                }
                graph->validate(net, route, &view);
                PreparedRoute prepared = graph->prepareRoute(net, route, true);
                graph->commitPrepared(net, prepared, true);
                state[net].route = std::make_shared<Route>(std::move(route));
                state[net].prepared = prepared;
                state[net].method = "single_die_pattern_fallback";
                state[net].reason.clear();
                state[net].proxy = jdag::infinity;
                ++counters.highFanoutAccepted;
                return true;
            } catch (const std::exception& error) {
                state[net].reason = error.what();
                ++counters.highFanoutFailed;
                return false;
            }
        }
        // Cross-die nets need an explicitly mapped pair and a legal portal.
        if (!mappedTop || !mappedBottom) return false;
        std::vector<XY> centers;
        for (const auto& terminal : graph->terminals(net))
            centers.push_back(graph->center(terminal.front()));
        std::vector<unsigned> weights(centers.size(), 1);
        const MedianRegion region = weightedMedianRegion(centers, weights);
        const int width = std::max(8, config.hugeFallbackSites);
        auto sites = graph->sitesNearRegion(region.low, region.high, size_t(width));
        int inspected = 0, patternTrials = 0;
        for (const Site* site : sites) {
            if (++inspected > config.hugeFallbackSites || limit.expired()) break;
            if (site->transitions.size() != 1) continue;
            const Edge hbt = site->transitions.front();
            if (!graph->available(net, {hbt}, &view)) {
                failReason = "HBT_UNAVAILABLE";
                continue;
            }
            // A portal whose top-metal landing cell is completely blocked
            // cannot be reached by either die; do not spend a PatternRoute
            // attempt on it.
            bool landingAccessible = true;
            for (const GRPoint& landing : {hbt.a, hbt.b}) {
                bool reachable = false;
                for (const Edge& edge : graph->neighbors(landing, net)) {
                    if (edge.type == GREdgeType::HBT) continue;
                    if (std::isfinite(graph->stepCost(net, edge, &view))) {
                        reachable = true;
                        break;
                    }
                }
                if (!reachable) {
                    landingAccessible = false;
                    break;
                }
            }
            if (!landingAccessible) {
                failReason = "LANDING_BLOCKED";
                continue;
            }
            // Bound the expensive per-die PatternRoute work separately from the
            // cheap availability/accessibility scan.
            if (patternTrials >= config.hugeFallbackTrials) break;
            ++patternTrials;
            Edges edges;
            bool ok = true;
            GRPoint root(0, 0, 0, 0);
            bool haveRoot = false;
            for (int die = 0; die < 2 && ok; ++die) {
                std::vector<std::vector<GRPoint>> access;
                size_t ordinal = 0;
                for (int d = 0; d < 2; ++d)
                    for (const auto& pin : globalNet.pins) {
                        if (pin.die != d || pin.mappingPort) continue;
                        if (d == die) access.push_back(graph->terminals(net)[ordinal]);
                        ++ordinal;
                    }
                const GRPoint landing = die == 0 ? hbt.a : hbt.b;
                access.push_back({landing});
                if (access.size() == 1) {
                    if (!haveRoot) { root = landing; haveRoot = true; }
                    continue;
                }
                GRNet local(net, globalNet.localNet[die] >= 0 ?
                    graph->model.dies[die]->design->getAllNets().at(globalNet.localNet[die]).getName() :
                    globalNetName(net), access, nullptr);
                try {
                    PatternRoute pattern(local, graph->model.dies[die]->grid, graph->parameters());
                    pattern.constructSteinerTree();
                    pattern.constructRoutingDAG();
                    pattern.run();
                    const auto tree = local.getRoutingTree();
                    if (!tree) { ok = false; break; }
                    if (!haveRoot) {
                        root = GRPoint(die, tree->layerIdx, tree->x, tree->y);
                        haveRoot = true;
                    }
                    std::function<void(std::shared_ptr<GRTreeNode>)> collect =
                        [&](std::shared_ptr<GRTreeNode> node) {
                            for (const auto& child : node->children) {
                                if (node->layerIdx == child->layerIdx) {
                                    const int axis = int(graph->model.dies[die]->grid.getLayerDirection(node->layerIdx));
                                    int l = std::min((*node)[axis], (*child)[axis]);
                                    int h = std::max((*node)[axis], (*child)[axis]);
                                    int r = (*node)[1 - axis];
                                    for (int c = l; c < h; ++c) {
                                        GRPoint a(die, node->layerIdx, axis == 0 ? c : r, axis == 0 ? r : c);
                                        GRPoint b(die, node->layerIdx, axis == 0 ? c + 1 : r, axis == 0 ? r : c + 1);
                                        edges.insert(Edge(a, b, GREdgeType::WIRE));
                                    }
                                } else {
                                    int l = std::min(node->layerIdx, child->layerIdx);
                                    int h = std::max(node->layerIdx, child->layerIdx);
                                    for (int layer = l; layer < h; ++layer) {
                                        GRPoint a(die, layer, node->x, node->y);
                                        GRPoint b(die, layer + 1, node->x, node->y);
                                        edges.insert(Edge(a, b, GREdgeType::VIA));
                                    }
                                }
                                collect(child);
                            }
                        };
                    collect(tree);
                } catch (const std::exception& error) {
                    failReason = std::string("PATTERN: ") + error.what();
                    ok = false;
                }
            }
            if (!ok || !haveRoot) continue;
            edges.insert(hbt);
            Route route{root, edges};
            if (!normalizeRoute(*graph, net, route)) {
                failReason = "NORMALIZE_FAILED";
                continue;
            }
            PreparedRoute prepared;
            const auto policy = graph->capacityPolicy();
            // The fallback candidate may temporarily overflow wire/via
            // resources; the repair pass below restores the final strict
            // policy.  HBT ownership remains a hard constraint in every mode.
            graph->capacityPolicy(CapacityPolicy::JDAGIntermediate);
            bool committed = false;
            try {
                graph->validate(net, route, &view);
                prepared = graph->prepareRoute(net, route, true);
                graph->commitPrepared(net, prepared, true);
                committed = true;
            } catch (const std::exception& error) {
                failReason = std::string("COMMIT: ") + error.what();
                committed = false;
            }
            graph->capacityPolicy(policy);
            if (!committed) continue;
            state[net].route = std::make_shared<Route>(std::move(route));
            state[net].prepared = prepared;
            state[net].method = "high_fanout_pattern_fallback";
            state[net].reason.clear();
            state[net].proxy = jdag::infinity;
            ++counters.highFanoutAccepted;
            return true;
        }
        state[net].reason = failReason;
        ++counters.highFanoutFailed;
        return false;
    };

    // Multi-portal pattern candidate for high-fanout cross-die nets.  The
    // strict maze grows a 500-900-pin tree one pin at a time; this candidate
    // instead clusters the terminal centers, attaches one legal portal per
    // occupied cluster, and builds one pattern tree per die over the pins
    // plus all portal landings.  It is a restricted candidate constructor:
    // every committed route still goes through the normal resource
    // transaction, and Stage 3 repairs any overflow.
    auto multiportalFallback = [&](int net, const Deadline& parent) -> bool {
        const int pinCount = int(graph->terminals(net).size());
        const int minPins = std::max(1, cfg.value(
            "jdag_multiportal_pins", Json(128)).get<int>());
        const int maxPortals = std::max(1, cfg.value(
            "jdag_multiportal_max", Json(16)).get<int>());
        if (pinCount < minPins) return false;
        const auto& globalNet = graph->model.nets[net];
        const bool mappedTop = globalNet.localNet[0] >= 0;
        const bool mappedBottom = globalNet.localNet[1] >= 0;
        if (!mappedTop || !mappedBottom) {
            state[net].reason = "MULTIPORTAL_SINGLE_DIE";
            return false;
        }
        Deadline limit(parent, std::max(0.1, cfg.value(
            "jdag_multiportal_net_seconds", Json(5.0)).get<double>()));
        const auto view = graph->readView(net);
        const auto& terminals = graph->terminals(net);
        struct Center { XY xy; int die; int pin; };
        std::vector<Center> centers;
        centers.reserve(terminals.size());
        for (int i = 0; i < int(terminals.size()); ++i) {
            const XY xy = graph->center(terminals[i].front());
            centers.push_back({xy, terminals[i].front().dieIdx, i});
        }
        XY low = centers.front().xy, high = centers.front().xy;
        for (const auto& c : centers) for (int axis : {0, 1}) {
            low[axis] = std::min(low[axis], c.xy[axis]);
            high[axis] = std::max(high[axis], c.xy[axis]);
        }
        const int pinsPerPortal = std::max(1, cfg.value(
            "jdag_multiportal_pins_per_portal", Json(64)).get<int>());
        const int k = std::min(maxPortals, std::max(1, pinCount / pinsPerPortal));
        const int cols = std::max(1, int(std::ceil(std::sqrt(double(k)))));
        const int rows = std::max(1, (k + cols - 1) / cols);
        const int64_t width = std::max<int64_t>(1, high[0] - low[0]);
        const int64_t height = std::max<int64_t>(1, high[1] - low[1]);
        struct Cluster { XY low, high; size_t pins; bool mixed; XY centroid; };
        std::vector<Cluster> mixedCells, singleCells;
        mixedCells.reserve(size_t(cols * rows));
        singleCells.reserve(size_t(cols * rows));
        bool useTopology = cfg.value("jdag_multiportal_topology", false);
        if (useTopology) {
            // Portals at the die-crossing edges of the projected 2D Steiner
            // skeleton: the 3D tree must change dies exactly there.
            try {
            const auto topo = projectTopology(*graph, net);
            std::map<XY, std::set<int>> nodeDies;
            for (const auto& item : topo->projection)
                for (int pin : item.second)
                    if (pin >= 0 && pin < int(terminals.size()))
                        nodeDies[item.first].insert(terminals[pin].front().dieIdx);
            for (const auto& item : topo->adjacent) {
                const XY& u = item.first;
                for (const XY& v : item.second) {
                    if (!(u < v)) continue;
                    const auto iu = nodeDies.find(u), iv = nodeDies.find(v);
                    if (iu == nodeDies.end() || iv == nodeDies.end()) continue;
                    if (iu->second.size() != 1 || iv->second.size() != 1) continue;
                    if (*iu->second.begin() == *iv->second.begin()) continue;
                    const int64_t half = 2 * 6000;
                    const XY mid{(u[0] + v[0]) / 2, (u[1] + v[1]) / 2};
                    mixedCells.push_back({XY{mid[0] - half, mid[1] - half},
                                          XY{mid[0] + half, mid[1] + half},
                                          1, true, mid});
                }
            }
            } catch (const std::exception&) {
                // FLUTE rejects very large nets (length-bound guard); fall
                // back to the grid-cell portal selection.
                useTopology = false;
                mixedCells.clear();
            }
        }
        if (!useTopology) {
            for (int cy = 0; cy < rows; ++cy) for (int cx = 0; cx < cols; ++cx) {
                XY clo, chi;
                clo[0] = low[0] + width * cx / cols;
                chi[0] = low[0] + width * (cx + 1) / cols;
                clo[1] = low[1] + height * cy / rows;
                chi[1] = low[1] + height * (cy + 1) / rows;
                size_t c0 = 0, c1 = 0;
                int64_t sx = 0, sy = 0;
                for (const auto& c : centers)
                    if (c.xy[0] >= clo[0] && c.xy[0] <= chi[0] &&
                        c.xy[1] >= clo[1] && c.xy[1] <= chi[1]) {
                        (c.die == 0 ? c0 : c1)++;
                        sx += c.xy[0]; sy += c.xy[1];
                    }
                const size_t count = c0 + c1;
                if (!count) continue;
                Cluster cluster{clo, chi, count, c0 > 0 && c1 > 0,
                                XY{sx / int64_t(count), sy / int64_t(count)}};
                (cluster.mixed ? mixedCells : singleCells).push_back(cluster);
            }
        }
        // With the both-die full-tree construction a one-die cell forces the
        // other die's tree to reach across the bond for nothing.  The backbone
        // construction does not have that problem: each cell's pins connect
        // locally and the portal joins the backbone, so all cells are useful.
        std::vector<Cluster> allClustersStorage;
        std::vector<Cluster>* clusterList = nullptr;
        if (cfg.value("jdag_multiportal_all_cells", false)) {
            allClustersStorage = mixedCells;
            allClustersStorage.insert(allClustersStorage.end(),
                                      singleCells.begin(), singleCells.end());
            clusterList = &allClustersStorage;
        } else {
            clusterList = mixedCells.empty() ? &singleCells : &mixedCells;
        }
        std::vector<Cluster>& clusters = *clusterList;
        if (clusters.empty()) {
            state[net].reason = "MULTIPORTAL_NO_CLUSTERS";
            return false;
        }
        std::stable_sort(clusters.begin(), clusters.end(),
            [](const Cluster& a, const Cluster& b) { return a.pins > b.pins; });
        std::vector<const Site*> chosen;
        std::vector<std::vector<int>> chosenPins;
        std::set<int> used;
        for (const auto& cluster : clusters) {
            if (int(chosen.size()) >= k || limit.expired()) break;
            const int64_t half = 2 * 6000;
            XY qlo{cluster.centroid[0] - half, cluster.centroid[1] - half};
            XY qhi{cluster.centroid[0] + half, cluster.centroid[1] + half};
            const auto sites = graph->sitesNearRegion(qlo, qhi, 8);
            for (const Site* site : sites) {
                if (used.count(site->id)) continue;
                if (site->transitions.size() != 1) continue;
                bool farEnough = true;
                for (const Site* other : chosen) {
                    const int64_t dx = std::abs(site->bonded[0] - other->bonded[0]);
                    const int64_t dy = std::abs(site->bonded[1] - other->bonded[1]);
                    if (dx + dy <= 6000) { farEnough = false; break; }
                }
                if (!farEnough) continue;
                if (!graph->available(net, {site->transitions.front()}, &view)) continue;
                std::vector<int> cellPins;
                for (const auto& c : centers)
                    if (c.xy[0] >= cluster.low[0] && c.xy[0] <= cluster.high[0] &&
                        c.xy[1] >= cluster.low[1] && c.xy[1] <= cluster.high[1])
                        cellPins.push_back(c.pin);
                chosen.push_back(site);
                chosenPins.push_back(std::move(cellPins));
                used.insert(site->id);
                break;
            }
        }
        if (chosen.empty()) {
            state[net].reason = "MULTIPORTAL_NO_SITES";
            return false;
        }
        // Die-local maze: keep the maze's die-side routing quality but only
        // allow HBT transitions at the chosen portals.  This prunes the HBT
        // branching of the search without approximating the die-side tree.
        if (cfg.value("jdag_multiportal_localmaze", false)) {
            std::set<int> sites;
            for (const Site* site : chosen) sites.insert(site->id);
            graph->restrictHbt(net, std::move(sites));
            const bool okMaze = mazeAttempt(net, limit);
            graph->clearHbtRestriction(net);
            if (okMaze) return true;
        }
        // Optional: let the joint Die-Layer-HBT DP choose the die-side
        // routing over exactly these portals.  The DP is the strongest 3D
        // optimizer in this router but needs a small portal set on giant
        // nets; the per-net budget bounds it, and the pattern construction
        // below remains the fallback.
        if (cfg.value("jdag_multiportal_dp", false)) {
            const double dpSeconds = std::max(0.05, cfg.value(
                "jdag_multiportal_dp_seconds", Json(0.5)).get<double>());
            Deadline dpLimit(parent, dpSeconds);
            std::set<int> forcedSites;
            for (const Site* site : chosen) forcedSites.insert(site->id);
            JointCandidate candidate = computeJoint(
                net, 0, config.portalWidth, dpLimit, &forcedSites, true);
            if (candidate.solved && candidate.prepared) {
                try {
                    graph->validate(net, candidate.route, &view);
                    graph->commitPrepared(net, candidate.prepared);
                    state[net].route = std::make_shared<Route>(std::move(candidate.route));
                    state[net].prepared = candidate.prepared;
                    state[net].method = "multiportal_dp";
                    state[net].reason.clear();
                    state[net].proxy = candidate.proxy;
                    return true;
                } catch (const std::exception& error) {
                    state[net].reason = std::string("MULTIPORTAL_DP_COMMIT: ") + error.what();
                }
            }
        }
        // Correct two-layer structure: each portal serves the pins of its own
        // mixed cell on both dies, the portals are linked by one backbone tree
        // on die 0, and every portal is used as a real crossing.  The earlier
        // "one tree per die over all portals" collapsed to 1-4 crossings
        // because the MST dropped the redundant HBT edges.
        if (cfg.value("jdag_multiportal_backbone", false)) {
            Edges bedges;
            GRPoint broot(0, 0, 0, 0);
            bool bhaveRoot = false, bok = true;
            auto buildDie = [&](int die, const std::vector<std::vector<GRPoint>>& access) -> bool {
                GRNet local(net, globalNet.localNet[die] >= 0 ?
                    graph->model.dies[die]->design->getAllNets().at(globalNet.localNet[die]).getName() :
                    globalNetName(net), access, nullptr);
                try {
                    PatternRoute pattern(local, graph->model.dies[die]->grid, graph->parameters());
                    pattern.constructSteinerTree();
                    pattern.constructRoutingDAG();
                    pattern.run();
                    const auto tree = local.getRoutingTree();
                    if (!tree) return false;
                    if (!bhaveRoot) {
                        broot = GRPoint(die, tree->layerIdx, tree->x, tree->y);
                        bhaveRoot = true;
                    }
                    std::function<void(std::shared_ptr<GRTreeNode>)> collect =
                        [&](std::shared_ptr<GRTreeNode> node) {
                            for (const auto& child : node->children) {
                                if (node->layerIdx == child->layerIdx) {
                                    const int axis = int(graph->model.dies[die]->grid.getLayerDirection(node->layerIdx));
                                    int l = std::min((*node)[axis], (*child)[axis]);
                                    int h = std::max((*node)[axis], (*child)[axis]);
                                    int r = (*node)[1 - axis];
                                    for (int c = l; c < h; ++c) {
                                        GRPoint a(die, node->layerIdx, axis == 0 ? c : r, axis == 0 ? r : c);
                                        GRPoint b(die, node->layerIdx, axis == 0 ? c + 1 : r, axis == 0 ? r : c + 1);
                                        bedges.insert(Edge(a, b, GREdgeType::WIRE));
                                    }
                                } else {
                                    int l = std::min(node->layerIdx, child->layerIdx);
                                    int h = std::max(node->layerIdx, child->layerIdx);
                                    for (int layer = l; layer < h; ++layer) {
                                        GRPoint a(die, layer, node->x, node->y);
                                        GRPoint b(die, layer + 1, node->x, node->y);
                                        bedges.insert(Edge(a, b, GREdgeType::VIA));
                                    }
                                }
                                collect(child);
                            }
                        };
                    collect(tree);
                    return true;
                } catch (const std::exception&) {
                    return false;
                }
            };
            for (size_t ci = 0; ci < chosen.size() && bok; ++ci) {
                for (int die = 0; die < 2 && bok; ++die) {
                    std::vector<std::vector<GRPoint>> access;
                    for (int pin : chosenPins[ci])
                        if (pin >= 0 && pin < int(terminals.size()) &&
                            terminals[pin].front().dieIdx == die)
                            access.push_back(terminals[pin]);
                    const Edge& hbt = chosen[ci]->transitions.front();
                    const GRPoint landing = die == 0 ? hbt.a : hbt.b;
                    access.push_back({landing});
                    if (access.size() > 1) {
                        if (!buildDie(die, access)) bok = false;
                    } else if (!bhaveRoot) {
                        broot = landing;
                        bhaveRoot = true;
                    }
                }
            }
            std::vector<std::vector<GRPoint>> backbone;
            if (bok) for (const Site* site : chosen)
                backbone.push_back({site->transitions.front().a});
            if (bok && backbone.size() > 1) bok = buildDie(0, backbone);
            if (bok && bhaveRoot) {
                for (const Site* site : chosen) bedges.insert(site->transitions.front());
                Route route{broot, bedges};
                if (normalizeRoute(*graph, net, route)) {
                    try {
                        graph->validate(net, route, &view);
                        PreparedRoute prepared = graph->prepareRoute(net, route, true);
                        graph->commitPrepared(net, prepared, true);
                        state[net].route = std::make_shared<Route>(std::move(route));
                        state[net].prepared = prepared;
                        state[net].method = "multiportal_backbone";
                        state[net].reason.clear();
                        state[net].proxy = jdag::infinity;
                        return true;
                    } catch (const std::exception& error) {
                        state[net].reason = std::string("MULTIPORTAL_BACKBONE_COMMIT: ") + error.what();
                    }
                }
            }
            // Fall through to the pattern construction on failure.
        }
        Edges edges;
        bool ok = true;
        GRPoint root(0, 0, 0, 0);
        bool haveRoot = false;
        for (int die = 0; die < 2 && ok; ++die) {
            std::vector<std::vector<GRPoint>> access;
            size_t ordinal = 0;
            for (int d = 0; d < 2; ++d)
                for (const auto& pin : globalNet.pins) {
                    if (pin.die != d || pin.mappingPort) continue;
                    if (d == die) access.push_back(terminals[ordinal]);
                    ++ordinal;
                }
            for (const Site* site : chosen) {
                const Edge& hbt = site->transitions.front();
                access.push_back({die == 0 ? hbt.a : hbt.b});
            }
            GRNet local(net, globalNet.localNet[die] >= 0 ?
                graph->model.dies[die]->design->getAllNets().at(globalNet.localNet[die]).getName() :
                globalNetName(net), access, nullptr);
            try {
                PatternRoute pattern(local, graph->model.dies[die]->grid, graph->parameters());
                pattern.constructSteinerTree();
                pattern.constructRoutingDAG();
                pattern.run();
                const auto tree = local.getRoutingTree();
                if (!tree) { ok = false; break; }
                if (!haveRoot) {
                    root = GRPoint(die, tree->layerIdx, tree->x, tree->y);
                    haveRoot = true;
                }
                std::function<void(std::shared_ptr<GRTreeNode>)> collect =
                    [&](std::shared_ptr<GRTreeNode> node) {
                        for (const auto& child : node->children) {
                            if (node->layerIdx == child->layerIdx) {
                                const int axis = int(graph->model.dies[die]->grid.getLayerDirection(node->layerIdx));
                                int l = std::min((*node)[axis], (*child)[axis]);
                                int h = std::max((*node)[axis], (*child)[axis]);
                                int r = (*node)[1 - axis];
                                for (int c = l; c < h; ++c) {
                                    GRPoint a(die, node->layerIdx, axis == 0 ? c : r, axis == 0 ? r : c);
                                    GRPoint b(die, node->layerIdx, axis == 0 ? c + 1 : r, axis == 0 ? r : c + 1);
                                    edges.insert(Edge(a, b, GREdgeType::WIRE));
                                }
                            } else {
                                int l = std::min(node->layerIdx, child->layerIdx);
                                int h = std::max(node->layerIdx, child->layerIdx);
                                for (int layer = l; layer < h; ++layer) {
                                    GRPoint a(die, layer, node->x, node->y);
                                    GRPoint b(die, layer + 1, node->x, node->y);
                                    edges.insert(Edge(a, b, GREdgeType::VIA));
                                }
                            }
                            collect(child);
                        }
                    };
                collect(tree);
            } catch (const std::exception& error) {
                state[net].reason = std::string("MULTIPORTAL_PATTERN: ") + error.what();
                ok = false;
            }
        }
        if (!ok || !haveRoot) return false;
        for (const Site* site : chosen) edges.insert(site->transitions.front());
        // The two per-die trees plus the k HBT links form a connected graph
        // with cycles when k > 1; keep a spanning tree so the candidate is a
        // legal tree (cycle edges are redundant connections).
        {
            std::map<GRPoint, int> ids;
            std::vector<GRPoint> nodes;
            auto idOf = [&](GRPoint p) {
                auto it = ids.find(p);
                if (it != ids.end()) return it->second;
                const int id = int(nodes.size());
                ids.emplace(p, id);
                nodes.push_back(p);
                return id;
            };
            for (const auto& e : edges) { idOf(e.a); idOf(e.b); }
            std::vector<int> parent(nodes.size());
            for (size_t i = 0; i < parent.size(); ++i) parent[i] = int(i);
            std::function<int(int)> findRoot = [&](int x) {
                while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
                return x;
            };
            // Kruskal by wire cost: keep the minimum spanning tree of the
            // union graph so the removed cycle edges are the longest ones.
            std::vector<Edge> sorted(edges.begin(), edges.end());
            std::stable_sort(sorted.begin(), sorted.end(),
                [&](const Edge& a, const Edge& b) {
                    const double wa = graph->wireUm(a), wb = graph->wireUm(b);
                    if (wa != wb) return wa < wb;
                    return a < b;
                });
            Edges spanning;
            for (const auto& e : sorted) {
                const int ra = findRoot(ids[e.a]), rb = findRoot(ids[e.b]);
                if (ra == rb) continue;
                parent[ra] = rb;
                spanning.insert(e);
            }
            edges.swap(spanning);
        }
        Route route{root, edges};
        if (!normalizeRoute(*graph, net, route)) {
            state[net].reason = "MULTIPORTAL_NORMALIZE_FAILED";
            return false;
        }
        try {
            graph->validate(net, route, &view);
            PreparedRoute prepared = graph->prepareRoute(net, route, true);
            graph->commitPrepared(net, prepared, true);
            state[net].route = std::make_shared<Route>(std::move(route));
            state[net].prepared = prepared;
            state[net].method = "multiportal_pattern";
            state[net].reason.clear();
            state[net].proxy = jdag::infinity;
            return true;
        } catch (const std::exception& error) {
            state[net].reason = std::string("MULTIPORTAL_COMMIT: ") + error.what();
            return false;
        }
    };

    // Pre-Stage-3 high-fanout candidate pass.  Stage 1 is time-limited and on
    // the largest designs its deadline lands inside the giant-net tail; those
    // nets are exactly the ones the strict maze handles at 40-50 ms each.  The
    // restricted pattern candidate is much cheaper and still goes through the
    // same resource transaction; Stage 3 then repairs any overflow.
    if (fallbackBeforeSeconds > 0) {
        const auto start = Clock::now();
        Deadline deadline(fallbackBeforeSeconds);
        std::vector<std::pair<int, int>> work;
        for (int net = 0; net < int(state.size()); ++net) {
            if (state[net].prepared) continue;
            const int pins = int(graph->terminals(net).size());
            if (pins >= config.hugeFallbackPins && pins <= config.hugeFallbackMaxPins)
                work.emplace_back(pins, net);
        }
        std::stable_sort(work.begin(), work.end(), [](const auto& a, const auto& b) {
            return a.first > b.first || (a.first == b.first && a.second < b.second);
        });
        size_t attempted = 0;
        for (const auto& item : work) {
            if (deadline.expired()) break;
            ++attempted;
            patternFallback(item.second, deadline);
        }
        report["pre_stage3_fallback_seconds"] = secondsSince(start);
        report["pre_stage3_fallback_attempted"] = attempted;
        saveBest();
    }

    // Multi-portal pattern pass for high-fanout cross-die nets, before the
    // strict maze.  Budgeted separately; Stage 3 still routes everything the
    // pass leaves unprepared and repairs any overflow.
    const double multiportalSeconds = cfg.value("jdag_multiportal_seconds", 0.0);
    if (multiportalSeconds > 0) {
        const auto start = Clock::now();
        Deadline deadline(multiportalSeconds);
        const int threshold = std::max(1, cfg.value(
            "jdag_multiportal_pins", Json(128)).get<int>());
        std::vector<std::pair<int, int>> work;
        for (int net : order) {
            if (state[net].prepared) continue;
            const int pins = int(graph->terminals(net).size());
            if (pins >= threshold) work.emplace_back(pins, net);
        }
        std::stable_sort(work.begin(), work.end(), [](const auto& a, const auto& b) {
            return a.first > b.first || (a.first == b.first && a.second < b.second);
        });
        size_t attempted = 0, accepted = 0;
        std::map<std::string, size_t> failReasons;
        for (const auto& item : work) {
            if (deadline.expired()) break;
            ++attempted;
            if (multiportalFallback(item.second, deadline)) ++accepted;
            else ++failReasons[state[item.second].reason.empty()
                ? "MULTIPORTAL_UNKNOWN" : state[item.second].reason];
        }
        saveBest();
        report["multiportal_seconds"] = secondsSince(start);
        report["multiportal_attempted"] = attempted;
        report["multiportal_accepted"] = accepted;
        Json reasonJson = Json::object();
        for (const auto& entry : failReasons)
            reasonJson[entry.first] = entry.second;
        report["multiportal_fail_reasons"] = reasonJson;
    }

    // Stage 3: native three-dimensional sparse maze under strict capacity.
    {
        const auto start = Clock::now();
        const double stage3CpuStart = cpuSeconds();
        Deadline deadline(stage3Seconds);
        graph->capacityPolicy(CapacityPolicy::JDAGFinalStrict);
        graph->enableStage3CapacityCache();
        graph->setDeferGridDemand(true);
        const std::string stage3Order = cfg.value("jdag_stage3_order", std::string("default"));
        if (stage3Order != "default" && stage3Order != "hard_first")
            throw std::invalid_argument("Unknown jdag_stage3_order");
        std::vector<int> workPins(state.size());
        if (stage3Order == "hard_first")
            for (int net : order) workPins[net] = int(graph->terminals(net).size());
        size_t processed = 0;
        size_t stage3BatchConflicts = 0;
        size_t stage3Batches = 0, stage3BatchedNets = 0;
        struct SlowAttempt { double seconds; int net; int pins; };
        std::vector<SlowAttempt> slowest;
        // Stage-3 pressure flags: a committed route can only reduce ledger
        // usage (validation proves the post-replace total fits capacity), so
        // the set of over-capacity resources only shrinks during Stage 3.
        // Start from one exact scan and refresh only nets touched by a route
        // that released an over-capacity resource; the predicate is identical
        // to calling pressured() for every net in every round.
        const bool usePressureFlags = (threadCount == 1 || !parallelStage3);
        std::vector<uint8_t> pressuredNet;
        std::unordered_set<Resource> overCapacity;
        // Owners of resources that are currently over capacity.  Strict Stage-3
        // commits can only shrink this set, so a compact local map is enough;
        // the global reverse-owner index is not maintained for production JDAG.
        std::unordered_map<Resource, std::vector<int>> pressureOwners;
        if (usePressureFlags) {
            pressuredNet.resize(state.size());
            for (int net = 0; net < int(state.size()); ++net)
                pressuredNet[net] = pressured(*graph, state[net]) ? 1 : 0;
            for (const auto& item : graph->demand())
                if (item.second > graph->capacity(item.first) + 1e-12)
                    overCapacity.insert(item.first);
            if (!overCapacity.empty()) {
                for (int net = 0; net < int(state.size()); ++net) {
                    if (!state[net].prepared) continue;
                    for (const auto& r : state[net].prepared->resources())
                        if (overCapacity.count(r.first))
                            pressureOwners[r.first].push_back(net);
                }
            }
        }
        auto refreshPressure = [&](int net, const PreparedRoute& oldRoute) {
            if (!usePressureFlags) return;
            if (oldRoute) for (const auto& r : oldRoute->resources()) {
                const auto at = overCapacity.find(r.first);
                if (at == overCapacity.end()) continue;
                if (graph->usage(r.first) <= graph->capacity(r.first) + 1e-12) {
                    overCapacity.erase(at);
                    const auto owners = pressureOwners.find(r.first);
                    if (owners != pressureOwners.end()) {
                        for (int owner : owners->second)
                            pressuredNet[owner] = pressured(*graph, state[owner]) ? 1 : 0;
                        pressureOwners.erase(owners);
                    }
                }
            }
            auto adjustOwners = [&](const PreparedRoute& route, bool add) {
                if (!route) return;
                for (const auto& r : route->resources()) {
                    if (!overCapacity.count(r.first)) continue;
                    auto& owners = pressureOwners[r.first];
                    if (add) {
                        if (std::find(owners.begin(), owners.end(), net) == owners.end())
                            owners.push_back(net);
                    } else {
                        owners.erase(std::remove(owners.begin(), owners.end(), net),
                                     owners.end());
                    }
                }
            };
            adjustOwners(oldRoute, false);
            adjustOwners(state[net].prepared, true);
            pressuredNet[net] = pressured(*graph, state[net]) ? 1 : 0;
        };
        for (unsigned round = 0; round < config.stage3Rounds && !deadline.expired(); ++round) {
            bool changed = false;
            std::vector<int> work;
            work.reserve(order.size());
            // Alternate the priority between unrouted nets and committed routes
            // whose resources are over capacity, so neither class starves.
            const bool preparedFirst = (round % 2) == 1;
            if (stage3Order == "hard_first") {
                work = order;
                std::stable_sort(work.begin(), work.end(), [&](int a, int b) {
                    if (bool(state[a].prepared) != bool(state[b].prepared))
                        return preparedFirst ? bool(state[a].prepared) : !bool(state[a].prepared);
                    if (!state[a].prepared && !state[b].prepared && workPins[a] != workPins[b])
                        return workPins[a] > workPins[b];
                    return false;
                });
            } else {
                const bool wantPrepared = preparedFirst;
                for (int net : order)
                    if (!state[net].prepared != wantPrepared) work.push_back(net);
                for (int net : order)
                    if (!state[net].prepared == wantPrepared) work.push_back(net);
            }
            if (threadCount == 1 || !parallelStage3) {
                for (int net : work) {
                    if (deadline.expired()) break;
                    if (!pressuredNet[net]) continue;
                    ++processed;
                    const auto attemptStart = Clock::now();
                    const PreparedRoute oldRoute = state[net].prepared;
                    if (mazeAttempt(net, deadline)) {
                        changed = true;
                        refreshPressure(net, oldRoute);
                    }
                    slowest.push_back({secondsSince(attemptStart), net,
                                       int(graph->terminals(net).size())});
                }
            } else {
                std::vector<int> pending = work;
                while (!pending.empty() && !deadline.expired()) {
                    std::vector<int> nets;
                    std::vector<std::array<int64_t, 4>> boxes;
                    for (size_t k = 0; k < pending.size() &&
                                       int(nets.size()) < stage3Batch; ) {
                        const int net = pending[k];
                        if (!pressured(*graph, state[net])) {
                            pending.erase(pending.begin() + k);
                            continue;
                        }
                        if (spatialParallelStage3) {
                            const int64_t lx = netLow[net][0] - parallelStage3Margin;
                            const int64_t ly = netLow[net][1] - parallelStage3Margin;
                            const int64_t hx = netHigh[net][0] + parallelStage3Margin;
                            const int64_t hy = netHigh[net][1] + parallelStage3Margin;
                            bool overlap = false;
                            for (const auto& box : boxes) {
                                if (lx <= box[2] && box[0] <= hx &&
                                    ly <= box[3] && box[1] <= hy) {
                                    overlap = true;
                                    break;
                                }
                            }
                            if (overlap) { ++k; continue; }
                            boxes.push_back({lx, ly, hx, hy});
                        }
                        nets.push_back(net);
                        pending.erase(pending.begin() + k);
                    }
                    if (nets.empty()) break;
                    ++stage3Batches;
                    stage3BatchedNets += nets.size();
                    std::vector<MazeCandidate> batch(nets.size());
                    parallelFor(int(nets.size()), threadCount, [&](int i) {
                        batch[i] = computeMaze(nets[i], deadline);
                    });
                    for (size_t i = 0; i < nets.size(); ++i) {
                        const int net = nets[i];
                        auto& candidate = batch[i];
                        Accumulator commitTimer(commitSeconds);
                        mazeSeconds += candidate.mazeSeconds;
                        validationSeconds += candidate.validationSeconds;
                        slowest.push_back({candidate.mazeSeconds, net,
                                           int(graph->terminals(net).size())});
                        ++counters.stage3Attempts;
                        ++processed;
                        if (candidate.timeout) ++counters.mazeTimeouts;
                        if (!candidate.solved) {
                            state[net].reason = candidate.reason;
                            continue;
                        }
                        auto& current = state[net];
                        if (current.prepared) {
                            const double deltaOverflow =
                                graph->overflowSquaredDelta(current.prepared, candidate.prepared);
                            const double deltaCost =
                                candidate.prepared->cost() - current.prepared->cost();
                            const bool better = deltaOverflow < -1e-12 ||
                                (std::abs(deltaOverflow) <= 1e-12 && deltaCost < -1e-9);
                            if (!better) continue;
                            if (!graph->replacePrepared(net, candidate.prepared)) continue;
                        } else {
                            if (!graph->available(*candidate.prepared)) {
                                // The batch snapshot is stale for this net
                                // (typically an HBT site taken by an earlier
                                // commit).  Re-run the maze against the live
                                // ledger before giving up on the net.
                                ++stage3BatchConflicts;
                                if (mazeAttempt(net, deadline)) changed = true;
                                else if (!state[net].prepared)
                                    state[net].reason = "RESOURCE_CONFLICT";
                                continue;
                            }
                            graph->commitPrepared(net, candidate.prepared, true);
                        }
                        state[net].route = std::make_shared<Route>(std::move(candidate.route));
                        state[net].prepared = candidate.prepared;
                        state[net].method = "sparse_maze";
                        state[net].reason.clear();
                        state[net].proxy = jdag::infinity;
                        ++counters.stage3Accepted;
                        changed = true;
                    }
                }
            }
            saveBest();
            if (!changed) break;
        }
        std::sort(slowest.begin(), slowest.end(),
                  [](const SlowAttempt& a, const SlowAttempt& b) {
                      return a.seconds > b.seconds;
                  });
        Json slowestJson = Json::array();
        for (size_t i = 0; i < slowest.size() && i < 12; ++i) {
            slowestJson.push_back({{"net", globalNetName(slowest[i].net)},
                                   {"pins", slowest[i].pins},
                                   {"seconds", slowest[i].seconds}});
        }
        report["stage3_slowest_nets"] = slowestJson;
        // Pin-count breakdown of every Stage 3 attempt (the slowest list is
        // capped at 12).  This attributes the maze time to net classes so the
        // algorithmic work can target the dominant bucket.
        const int bucketBounds[] = {0, 16, 32, 64, 128, 256, 512, 1000000};
        constexpr size_t bucketCount = 7;
        size_t bucketAttempts[bucketCount] = {0};
        double bucketSeconds[bucketCount] = {0};
        for (const auto& item : slowest) {
            size_t b = 0;
            while (b + 1 < bucketCount && item.pins >= bucketBounds[b + 1]) ++b;
            ++bucketAttempts[b];
            bucketSeconds[b] += item.seconds;
        }
        Json pinBuckets = Json::array();
        for (size_t b = 0; b < bucketCount; ++b)
            pinBuckets.push_back({{"pins_low", bucketBounds[b]},
                                  {"pins_high", bucketBounds[b + 1] - 1},
                                  {"attempts", bucketAttempts[b]},
                                  {"seconds", bucketSeconds[b]}});
        report["stage3_pin_buckets"] = pinBuckets;
        report["stage3_batch_conflicts"] = stage3BatchConflicts;
        report["stage3_parallel_batches"] = stage3Batches;
        report["stage3_parallel_batched_nets"] = stage3BatchedNets;
        stage3Wall = secondsSince(start);
        stage3Cpu += cpuSeconds() - stage3CpuStart;
        report["stages"].push_back({{"stage", 3}, {"seconds", secondsSince(start)},
            {"processed", processed}, {"attempts", counters.stage3Attempts},
            {"stop_reason", deadline.expired() ? "SEARCH_LIMIT" : "TASKS_COMPLETE"}});
        graph->setDeferGridDemand(false);
        graph->synchronizeGridDemand();
    }

    // High-fanout candidate fallback.  A 540-pin cross-die net is too large
    // for the portal-embedded candidate DAG at the normal budget.  For such a
    // net we build one FLUTE/pattern tree per die, attach one legal portal at
    // the weighted median region, and submit the resulting candidate to the
    // same resource transaction.  This is a restricted candidate constructor;
    // the unified DP and strict validation remain authoritative.

    // Give high-fanout nets a dedicated candidate-construction budget.  Normal
    // nets never enter this path; the fallback is a restricted candidate set,
    // and every committed result still passes RoutingGraph validation.
    if (hugeFallbackSeconds > 0) {
        const auto start = Clock::now();
        Deadline deadline(hugeFallbackSeconds);
        std::vector<std::pair<int, int>> work;
        for (int net = 0; net < int(state.size()); ++net) {
            if (state[net].prepared) continue;
            const int pins = int(graph->terminals(net).size());
            if (pins >= config.hugeFallbackPins && pins <= config.hugeFallbackMaxPins)
                work.emplace_back(pins, net);
        }
        std::stable_sort(work.begin(), work.end(), [](const auto& a, const auto& b) {
            return a.first > b.first || (a.first == b.first && a.second < b.second);
        });
        size_t attempted = 0;
        for (const auto& item : work) {
            if (deadline.expired()) break;
            ++attempted;
            patternFallback(item.second, deadline);
        }
        report["high_fanout_fallback_seconds"] = secondsSince(start);
        report["high_fanout_fallback_attempted"] = attempted;
        saveBest();
    }

    // Stage 3 repair: strict-capacity rerouting of committed nets that still
    // overflow.  This is separate from the unrouted-first maze rounds above.
    if (repairSeconds > 0 && graph->overflowSquared() > 1e-20) {
        const auto start = Clock::now();
        Deadline deadline(repairSeconds);
        size_t processed = 0;
        for (unsigned round = 0; round < 4 && !deadline.expired(); ++round) {
            std::vector<std::pair<double, int>> work;
            const auto& demand = graph->demand();
            for (int net = 0; net < int(state.size()); ++net) {
                if (!state[net].prepared) continue;
                double over = 0;
                for (const auto& item : state[net].prepared->resources()) {
                    const auto at = demand.find(item.first);
                    if (at != demand.end())
                        over += std::max(0., at->second - graph->capacity(item.first));
                }
                if (over > 1e-12) work.emplace_back(over, net);
            }
            if (work.empty()) break;
            std::stable_sort(work.begin(), work.end(), [](const auto& a, const auto& b) {
                return a.first > b.first || (a.first == b.first && a.second < b.second);
            });
            bool changed = false;
            for (const auto& item : work) {
                if (deadline.expired()) break;
                ++processed;
                if (mazeAttempt(item.second, deadline)) changed = true;
            }
            saveBest();
            if (!changed) break;
        }
        report["repair_seconds"] = secondsSince(start);
        report["repair_processed"] = processed;
    }

    // Optional strict-capacity wirelength refinement pass.  The normal Stage 3
    // only revisits nets that are over capacity or unrouted; after a complete
    // zero-overflow route, earlier resource choices can leave later nets with
    // avoidable detours.  Re-evaluate the largest committed routes against the
    // live ledger (releasing each net's own old demand through ResourceReadView)
    // and accept only a strictly lower-cost lexicographic improvement.
    if (wlRefineSeconds > 0 && graph->overflowSquared() <= 1e-20) {
        const auto start = Clock::now();
        Deadline deadline(wlRefineSeconds);
        size_t processed = 0, accepted = 0;
        std::vector<std::pair<double, int>> work;
        work.reserve(state.size());
        for (int net = 0; net < int(state.size()); ++net)
            if (state[net].prepared)
                work.emplace_back(state[net].prepared->cost(), net);
        std::stable_sort(work.begin(), work.end(),
            [&](const auto& a, const auto& b) {
                if (wlRefineLocalFirst) {
                    const bool la = state[a.second].method == "local_pattern";
                    const bool lb = state[b.second].method == "local_pattern";
                    if (la != lb) return la;
                }
                return a.first > b.first || (a.first == b.first && a.second < b.second);
            });
        if (wlRefineMaxNets > 0 && int(work.size()) > wlRefineMaxNets)
            work.resize(size_t(wlRefineMaxNets));
        for (int round = 0; round < wlRefineRounds && !deadline.expired(); ++round) {
            bool changed = false;
            for (const auto& item : work) {
                if (deadline.expired()) break;
                ++processed;
                if (mazeAttempt(item.second, deadline)) {
                    ++accepted;
                    changed = true;
                }
            }
            if (changed) saveBest();
            if (!changed) break;
        }
        report["wl_refine_seconds"] = secondsSince(start);
        report["wl_refine_processed"] = processed;
        report["wl_refine_accepted"] = accepted;
    }

    // Optional HBT local reassignment after all nets are routed.  Every
    // nearby site is re-evaluated by the same joint DP with the portal layer
    // restricted to that physical site; a replacement is accepted only when
    // the router's own weighted route cost strictly decreases and the strict
    // resource transaction succeeds.  Capacity and spacing rules are enforced
    // by the normal availability checks.  Default off.
    if (graph->overflowSquared() <= 1e-20) {
        const int hbtLocalNets = cfg.value("jdag_hbt_local_nets", Json(0)).get<int>();
        if (hbtLocalNets > 0) {
            const auto start = Clock::now();
            const double budget = positive(cfg, "jdag_hbt_local_seconds", 30.0);
            const double windowUm = positive(cfg, "jdag_hbt_local_window_um", 30.0);
            const int candidates = std::max(1, cfg.value(
                "jdag_hbt_local_candidates", Json(8)).get<int>());
            const int maxSites = std::max(1, cfg.value(
                "jdag_hbt_local_max_hbt", Json(1)).get<int>());
            Deadline deadline(budget);
            std::vector<int> work;
            for (int net : order) {
                const auto& st = state[net];
                if (!st.prepared || int(st.prepared->hbtSites().size()) != maxSites)
                    continue;
                work.push_back(net);
            }
            std::stable_sort(work.begin(), work.end(), [&](int a, int b) {
                return state[a].prepared->wirelength() >
                       state[b].prepared->wirelength();
            });
            if (int(work.size()) > hbtLocalNets) work.resize(hbtLocalNets);
            const int64_t window = int64_t(windowUm * graph->model.units);
            size_t attempts = 0, accepted = 0;
            for (int net : work) {
                if (deadline.expired()) break;
                const auto& current = state[net];
                if (!current.prepared ||
                    int(current.prepared->hbtSites().size()) != maxSites)
                    continue;
                const int currentSite = current.prepared->hbtSites().front();
                const auto siteIt = graph->sites.find(currentSite);
                if (siteIt == graph->sites.end()) continue;
                XY low{siteIt->second.bonded[0] - window,
                       siteIt->second.bonded[1] - window};
                XY high{siteIt->second.bonded[0] + window,
                        siteIt->second.bonded[1] + window};
                const auto nearby = graph->sitesNearRegion(
                    low, high, size_t(candidates + 1));
                double bestCost = current.prepared->cost();
                JointCandidate bestCandidate;
                bool haveBest = false;
                for (const Site* site : nearby) {
                    if (site->id == currentSite) continue;
                    if (deadline.expired()) break;
                    ++attempts;
                    std::set<int> forced{site->id};
                    JointCandidate candidate = computeJoint(
                        net, 0, config.portalWidth, deadline, &forced, true);
                    if (!candidate.solved || !candidate.prepared) continue;
                    if (!(candidate.prepared->cost() + 1e-9 < bestCost)) continue;
                    bestCost = candidate.prepared->cost();
                    bestCandidate = std::move(candidate);
                    haveBest = true;
                }
                if (haveBest && graph->replacePrepared(net, bestCandidate.prepared)) {
                    state[net].route = std::make_shared<Route>(std::move(bestCandidate.route));
                    state[net].prepared = bestCandidate.prepared;
                    state[net].method = "joint_DP_hbt_local";
                    state[net].proxy = bestCandidate.proxy;
                    state[net].reason.clear();
                    ++accepted;
                }
            }
            report["hbt_local_seconds"] = secondsSince(start);
            report["hbt_local_nets_considered"] = work.size();
            report["hbt_local_attempts"] = attempts;
            report["hbt_local_accepted"] = accepted;
            saveBest();
        }
    }

    // HBT quantity-adaptive local search: for multi-HBT nets try removing,
    // adding or replacing one physical site.  Every candidate is re-routed by
    // the same joint DP with the forced site set and accepted only when the
    // complete weighted route cost strictly decreases and the strict resource
    // transaction succeeds.  The HBT weight is part of that cost, so k is not
    // fixed in advance.  Default off; the budget is a wall-clock safety cap.
    {
        const int netBudget = cfg.value("jdag_hbt_adaptive_nets", Json(0)).get<int>();
        if (graph->overflowSquared() <= 1e-20 && netBudget > 0) {
            const auto start = Clock::now();
            const double budget = positive(cfg, "jdag_hbt_adaptive_seconds", 30.0);
            const double windowUm = positive(cfg, "jdag_hbt_adaptive_window_um", 30.0);
            const int candidates = std::max(1, cfg.value(
                "jdag_hbt_adaptive_candidates", Json(6)).get<int>());
            const int maxSites = std::max(2, cfg.value(
                "jdag_hbt_adaptive_max_sites", Json(8)).get<int>());
            const bool doRemove = cfg.value("jdag_hbt_adaptive_remove", true);
            const bool doAdd = cfg.value("jdag_hbt_adaptive_add", true);
            const bool doMove = cfg.value("jdag_hbt_adaptive_move", true);
            // "cost" (default) keeps the weighted router objective; "wire_via"
            // lets the local search add/move HBT sites whenever the resulting
            // route has a smaller wirelength+via cost, i.e. it uses the dual-die
            // freedom to improve WL/vias even at more HBT crossings.
            const std::string adaptiveObjective = cfg.value(
                "jdag_hbt_adaptive_objective", std::string("cost"));
            const double adaptiveViaWeight = cfg.at("weights").value("via", 1.0);
            auto adaptiveValue = [&](const PreparedRoute& p) {
                if (adaptiveObjective == "wire_via")
                    return p->wirelength() + adaptiveViaWeight * double(p->vias());
                return p->cost();
            };
            Deadline deadline(budget);
            std::vector<int> work;
            for (int net : order) {
                const auto& st = state[net];
                if (!st.prepared) continue;
                const int count = int(st.prepared->hbtSites().size());
                if (count < 2 || count > maxSites) continue;
                work.push_back(net);
            }
            std::stable_sort(work.begin(), work.end(), [&](int a, int b) {
                return state[a].prepared->wirelength() >
                       state[b].prepared->wirelength();
            });
            if (int(work.size()) > netBudget) work.resize(netBudget);
            size_t attempts = 0, accepted = 0, removed = 0, added = 0, moved = 0;
            const int64_t window = int64_t(windowUm * graph->model.units);
            for (int net : work) {
                if (deadline.expired()) break;
                const auto& current = state[net];
                if (!current.prepared) continue;
                std::vector<int> sites = current.prepared->hbtSites();
                std::sort(sites.begin(), sites.end());
                XY low, high;
                bool first = true;
                for (const auto& group : graph->terminals(net))
                    for (const GRPoint& point : group) {
                        const XY xy = graph->center(point);
                        if (first) { low = high = xy; first = false; }
                        else for (int axis : {0, 1}) {
                            low[axis] = std::min(low[axis], xy[axis]);
                            high[axis] = std::max(high[axis], xy[axis]);
                        }
                    }
                if (first) continue;
                low[0] -= window; low[1] -= window;
                high[0] += window; high[1] += window;
                const auto nearby = graph->sitesNearRegion(
                    low, high, size_t(candidates + sites.size() + 1));
                std::vector<int> extra;
                for (const Site* site : nearby)
                    if (!std::binary_search(sites.begin(), sites.end(), site->id))
                        extra.push_back(site->id);
                // 3D crossing frontier: the closest die0/die1 pin pairs are the
                // natural places to cross.  Add the HBT sites around those
                // midpoints instead of relying on the net bounding box alone.
                const int crossPairs = cfg.value(
                    "jdag_hbt_adaptive_cross_pairs", Json(0)).get<int>();
                if (crossPairs > 0) {
                    std::vector<XY> diePins[2];
                    for (const auto& group : graph->terminals(net)) {
                        if (group.empty()) continue;
                        const GRPoint& point = group.front();
                        if (point.dieIdx >= 0 && point.dieIdx < 2)
                            diePins[point.dieIdx].push_back(graph->center(point));
                    }
                    std::vector<std::tuple<int64_t, int, int>> pairs;
                    pairs.reserve(diePins[0].size() * diePins[1].size());
                    for (size_t i = 0; i < diePins[0].size(); ++i) {
                        if (deadline.expired()) break;
                        for (size_t j = 0; j < diePins[1].size(); ++j) {
                            const int64_t distance =
                                std::abs(diePins[0][i][0] - diePins[1][j][0]) +
                                std::abs(diePins[0][i][1] - diePins[1][j][1]);
                            pairs.emplace_back(distance, int(i), int(j));
                        }
                    }
                    const size_t take = std::min<size_t>(size_t(crossPairs), pairs.size());
                    if (take) std::partial_sort(pairs.begin(), pairs.begin() + take, pairs.end());
                    const double crossWindowUm = positive(
                        cfg, "jdag_hbt_adaptive_cross_window_um", 20.0);
                    const int64_t crossWindow = int64_t(crossWindowUm * graph->model.units);
                    const int crossSites = std::max(1, cfg.value(
                        "jdag_hbt_adaptive_cross_sites", Json(3)).get<int>());
                    for (size_t k = 0; k < take && !deadline.expired(); ++k) {
                        const int i = std::get<1>(pairs[k]);
                        const int j = std::get<2>(pairs[k]);
                        const XY middle{{(diePins[0][i][0] + diePins[1][j][0]) / 2,
                                         (diePins[0][i][1] + diePins[1][j][1]) / 2}};
                        XY lo{middle[0] - crossWindow, middle[1] - crossWindow};
                        XY hi{middle[0] + crossWindow, middle[1] + crossWindow};
                        for (const Site* site : graph->sitesNearRegion(lo, hi, size_t(crossSites))) {
                            if (std::binary_search(sites.begin(), sites.end(), site->id))
                                continue;
                            if (std::find(extra.begin(), extra.end(), site->id) != extra.end())
                                continue;
                            extra.push_back(site->id);
                        }
                    }
                }
                double bestCost = adaptiveValue(current.prepared);
                JointCandidate bestCandidate;
                bool haveBest = false;
                auto evaluate = [&](std::set<int> forced) {
                    if (deadline.expired() || forced.empty()) return;
                    ++attempts;
                    JointCandidate candidate = computeJoint(
                        net, 0, config.portalWidth, deadline, &forced, true);
                    if (!candidate.solved || !candidate.prepared) return;
                    const double value = adaptiveValue(candidate.prepared);
                    if (!(value + 1e-9 < bestCost)) return;
                    bestCost = value;
                    bestCandidate = std::move(candidate);
                    haveBest = true;
                };
                if (doRemove) for (int site : sites) {
                    std::set<int> forced(sites.begin(), sites.end());
                    forced.erase(site);
                    evaluate(std::move(forced));
                }
                if (doAdd) for (int site : extra) {
                    std::set<int> forced(sites.begin(), sites.end());
                    forced.insert(site);
                    evaluate(std::move(forced));
                }
                if (doMove) for (int site : sites) for (int replacement : extra) {
                    std::set<int> forced(sites.begin(), sites.end());
                    forced.erase(site);
                    forced.insert(replacement);
                    evaluate(std::move(forced));
                }
                if (haveBest && graph->replacePrepared(net, bestCandidate.prepared)) {
                    const int delta = int(bestCandidate.prepared->hbtSites().size()) -
                                      int(sites.size());
                    state[net].route = std::make_shared<Route>(std::move(bestCandidate.route));
                    state[net].prepared = bestCandidate.prepared;
                    state[net].method = "joint_DP_hbt_adaptive";
                    state[net].proxy = bestCandidate.proxy;
                    state[net].reason.clear();
                    ++accepted;
                    if (delta < 0) ++removed;
                    else if (delta > 0) ++added;
                    else ++moved;
                }
            }
            report["hbt_adaptive_seconds"] = secondsSince(start);
            report["hbt_adaptive_objective"] = adaptiveObjective;
            report["hbt_adaptive_nets_considered"] = work.size();
            report["hbt_adaptive_attempts"] = attempts;
            report["hbt_adaptive_accepted"] = accepted;
            report["hbt_adaptive_removed"] = removed;
            report["hbt_adaptive_added"] = added;
            report["hbt_adaptive_moved"] = moved;
            saveBest();
        }
    }

    // H4/H5 candidate-space upper bound: ignore the HBT site occupancy of the
    // other nets and ask the same joint DP for each net's best candidate.  No
    // route is committed; the positive gain over the current route is an
    // optimistic bound on any cross-net assignment/swap improvement inside this
    // candidate space.  Wire/via congestion and final legality are unchanged.
    {
        const int probeNets = cfg.value("jdag_hbt_probe_nets", Json(0)).get<int>();
        if (graph->overflowSquared() <= 1e-20 && probeNets > 0) {
            const auto start = Clock::now();
            const double budget = positive(cfg, "jdag_hbt_probe_seconds", 30.0);
            Deadline deadline(budget);
            std::vector<int> work;
            for (int net : order) {
                const auto& st = state[net];
                if (st.prepared && !st.prepared->hbtSites().empty()) work.push_back(net);
            }
            std::stable_sort(work.begin(), work.end(), [&](int a, int b) {
                return state[a].prepared->wirelength() >
                       state[b].prepared->wirelength();
            });
            if (int(work.size()) > probeNets) work.resize(probeNets);
            graph->probeFreeSites(true);
            size_t solved = 0, improved = 0, failed = 0;
            double currentSum = 0, bestSum = 0, maxGain = 0;
            std::map<std::string, size_t> reasons;
            Json rows = Json::array();
            for (int net : work) {
                if (deadline.expired()) break;
                const double current = state[net].prepared->cost();
                // The Stage-3 maze candidate space is the router's own; the
                // joint-DP candidate space is empty under the final congestion
                // view (probed separately and recorded as unavailable).
                MazeCandidate candidate = computeMaze(net, deadline);
                if (!candidate.solved || !candidate.prepared) {
                    ++failed;
                    ++reasons[candidate.reason.empty() ? "UNSOLVED" : candidate.reason];
                    continue;
                }
                const double best = candidate.prepared->cost();
                const double gain = current - best;
                ++solved;
                currentSum += current;
                bestSum += std::min(current, best);
                if (gain > 1e-9) ++improved;
                maxGain = std::max(maxGain, gain);
                if (rows.size() < 20) {
                    std::vector<int> sites = candidate.prepared->hbtSites();
                    std::sort(sites.begin(), sites.end());
                    Json siteJson = Json::array();
                    for (int id : sites) siteJson.push_back(id);
                    rows.push_back(Json{{"net", net}, {"name", globalNetName(net)},
                                        {"current_cost", current},
                                        {"best_free_cost", best},
                                        {"gain", gain},
                                        {"free_sites", siteJson}});
                }
            }
            graph->probeFreeSites(false);
            Json reasonJson = Json::object();
            for (const auto& item : reasons) reasonJson[item.first] = item.second;
            report["hbt_probe"] = Json{
                {"nets_considered", work.size()}, {"solved", solved},
                {"failed", failed}, {"reasons", reasonJson},
                {"improved", improved}, {"current_cost_sum", currentSum},
                {"best_free_cost_sum", bestSum},
                {"upper_bound_gain", currentSum - bestSum},
                {"max_gain", maxGain}, {"seconds", secondsSince(start)},
                {"rows", rows}};
        }
    }

    if (!best.empty()) {
        // Publish the best complete zero-overflow snapshot as one transaction.
        // If every committed route is already the same shared PreparedRoute
        // object as the snapshot, the ledger already holds exactly that
        // solution and the release/re-commit is a pure no-op; skip it.  This
        // does not change the published routes or resource state.
        bool sameAsBest = best.size() == state.size();
        if (sameAsBest)
            for (size_t net = 0; net < state.size(); ++net)
                if (state[net].prepared != best[net].prepared) {
                    sameAsBest = false;
                    break;
                }
        if (sameAsBest) {
            ++publishSkipped;
        } else {
            Accumulator timer(publishWall);
            CpuAccumulator cpu(publishCpu);
            for (int net = 0; net < int(state.size()); ++net)
                if (state[net].prepared) graph->release(net);
            for (int net = 0; net < int(best.size()); ++net) {
                state[net] = best[net];
                if (state[net].prepared) graph->commitPrepared(net, state[net].prepared);
            }
        }
    }

    // Module timers accumulate worker time in parallel mode, so the routing
    // wall is captured separately.  Serial mode keeps the historical sum for
    // bit-compatible reporting with the frozen single-thread artifacts.
    const double routingWallSeconds = secondsSince(wallStart);
    const auto resultPrepWallStart = Clock::now();
    const double resultPrepCpuStart = cpuSeconds();
    const auto quality = qualityOf(*graph, state);
    Routes routes;
    routes.reserve(state.size());
    std::vector<bool> routed(state.size(), false);
    size_t unrouted = 0, usedHbt = 0, hbtAssignments = 0;
    double wireOverflow = 0, viaOverflow = 0, hbtOverflow = 0, maxOverflow = 0;
    std::set<int> usedSites;
    for (size_t net = 0; net < state.size(); ++net) {
        routes.push_back(state[net].route ? *state[net].route : Route{{0, 0, 0}, {}});
        routed[net] = bool(state[net].prepared);
        if (!state[net].prepared) {
            ++unrouted;
            continue;
        }
        for (int site : state[net].prepared->hbtSites()) {
            ++hbtAssignments;
            usedSites.insert(site);
        }
    }
    for (const auto& demand : graph->demand()) {
        const double over = std::max(0., demand.second - graph->capacity(demand.first));
        maxOverflow = std::max(maxOverflow, over);
        const auto location = graph->location(demand.first);
        if (location.type == GREdgeType::WIRE) wireOverflow += over;
        else if (location.type == GREdgeType::VIA) viaOverflow += over;
        else hbtOverflow += over;
    }
    usedHbt = usedSites.size();

    resultPrepWall = secondsSince(resultPrepWallStart);
    resultPrepCpu = cpuSeconds() - resultPrepCpuStart;
    Json metrics;
    {
        Accumulator timer(outputSeconds);
        graph->synchronizeGridDemand();
        CpuAccumulator cpu(outputCpu);
        metrics = writeSolution(*graph, routes, output, &routed);
        // Experiment-only paired guide control: render a second guide set with
        // a different gcell expansion from the identical route, so the
        // detailed A/B isolates guide shape from run-to-run variation.
        const int dualExpand = graph->model.config.value("guide_expand_dual_gcells", Json(0)).get<int>();
        if (graph->model.config.value("guide_expand_dual", false) && dualExpand > 0 &&
            dualExpand != graph->model.config.value("guide_expand_gcells", 0)) {
            const std::string dualDir = output + "/expand" + std::to_string(dualExpand);
            boost::filesystem::create_directories(dualDir);
            writeSolution(*graph, routes, dualDir, &routed, -1, dualExpand);
        }
        // Same-route control for the HBT landing patch: render the unpatched
        // guides from the identical route into output/nopatch, so the
        // detailed A/B isolates the guide shape from run-to-run variation.
        if (graph->model.config.value("guide_hbt_landing_dual", false) &&
            graph->model.config.value("guide_hbt_landing_patch_gcells", Json(0)).get<int>() > 0) {
            boost::filesystem::create_directories(output + "/nopatch");
            writeSolution(*graph, routes, output + "/nopatch", &routed, 0);
        }
    }
    const double processWall = secondsSince(wallStart);
    const auto status = unrouted ? "PARTIAL_ROUTE" :
                        maxOverflow > 1e-12 ? "ROUTED_WITH_OVERFLOW" : "SUCCESS";

    report["status"] = status;
    report["metrics"] = metrics;
    report["total_nets"] = state.size();
    report["routed_nets"] = state.size() - unrouted;
    report["unrouted_nets"] = unrouted;
    report["cross_die_nets"] = report["inventory"]["cross_die_nets"];
    report["wire_overflow"] = wireOverflow;
    report["via_capacity_overflow"] = viaOverflow;
    report["hbt_capacity_overflow"] = hbtOverflow;
    report["via_capacity_violations"] = viaOverflow > 1e-12 ? 1 : 0;
    report["hbt_violations"] = hbtOverflow > 1e-12 ? 1 : 0;
    report["hbt_conflict_count"] = 0;
    report["illegal_hbt_count"] = 0;
    report["max_overflow"] = maxOverflow;
    report["base_objective"] = quality.base;
    report["overflow_penalty"] = alphaO * quality.overflow;
    report["total_objective"] = quality.base + alphaO * quality.overflow;
    report["gr_wirelength_um"] = metrics.value("wirelength_um", Json(nullptr));
    report["gr_via_count"] = metrics.value("via_count", Json(nullptr));
    report["gr_hbt_count"] = usedHbt;
    report["hbt_assignments"] = hbtAssignments;
    report["legal_hbt_sites"] = graph->sites.size();
    report["used_hbt"] = usedHbt;
    report["hbt_utilization"] = graph->sites.empty() ? 0.0 : double(usedHbt) / graph->sites.size();
    // HBT candidate pressure (counts site checks and the two hard rejection
    // reasons; informational only, no routing decision reads them).
    report["hbt_stats"] = Json{{"site_checks", graph->hbtSiteChecks()},
                               {"reject_occupied", graph->hbtRejectOccupied()},
                               {"reject_spacing", graph->hbtRejectSpacing()}};
    report["dag_nodes"] = counters.dagNodes;
    report["dag_edges"] = counters.dagEdges;
    report["dag_streams"] = counters.dagStreams;
    report["portal_candidates_visited"] = counters.portalVisited;
    report["portal_candidates_included"] = counters.portalIncluded;
    report["portal_candidate_truncations"] = counters.portalTruncations;
    report["interval_dp_nodes"] = counters.intervalNodes;
    report["bs_jdp_nodes"] = counters.bsNodes;
    report["naive_dp_nodes"] = counters.naiveNodes;
    report["single_stream_dp_nodes"] = counters.singleStreamNodes;
    report["dp_calls"] = counters.dpCalls;
    report["dp_success"] = counters.dpSuccess;
    report["dp_failed"] = counters.dpFailed;
    report["dp_timeout"] = counters.dpTimeout;
    report["dp_fallbacks"] = counters.dpFallbacks;
    report["dp_interval_updates"] = counters.dpIntervals;
    report["dp_mask_updates"] = counters.dpMaskUpdates;
    report["dag_attempts"] = counters.dagAttempts;
    report["dag_work_limit"] = counters.dagWorkLimit;
    report["stage2_reroute_attempts"] = counters.stage2Attempts;
    report["stage2_accepted"] = counters.stage2Accepted;
    report["stage3_maze_attempts"] = counters.stage3Attempts;
    report["stage3_accepted"] = counters.stage3Accepted;
    report["maze_timeouts"] = counters.mazeTimeouts;
    report["trace_failures"] = counters.traceFailures;
    report["validation_failures"] = counters.validationFailures;
    report["high_fanout_fallback_accepted"] = counters.highFanoutAccepted;
    report["high_fanout_fallback_failed"] = counters.highFanoutFailed;
    {
        Json distribution = Json::object();
        for (int i = 0; i <= 64; ++i)
            if (counters.streamDistribution[i])
                distribution[std::to_string(i)] = counters.streamDistribution[i];
        report["stream_count_distribution"] = distribution;
        Json fallbacks = Json::object();
        for (const auto& item : counters.fallbackReasons)
            fallbacks[item.first] = item.second;
        report["dp_fallback_reasons"] = fallbacks;
    }
    report["initialization_seconds"] = initializationSeconds;
    report["flute_seconds"] = fluteSeconds;
    report["dag_build_seconds"] = dagBuildSeconds;
    report["joint_dp_seconds"] = dpSeconds;
    report["backtrace_seconds"] = traceSeconds;
    report["validation_seconds"] = validationSeconds;
    report["commit_seconds"] = commitSeconds;
    report["maze_seconds"] = mazeSeconds;
    report["maze_expansions"] = mazeExpansions;
    report["maze_sections"] = mazeSectionProfile();
    report["used_mirror_mismatches"] = graph->usedMirrorMismatches();
    // Resource diagnostics (test/debug only; disabled by default).  The ledger
    // snapshot plus the per-net prepared demand lets the correctness tests
    // check commit/release accounting and the Via landing-footprint model
    // directly, without re-implementing the resource formulas in Python.
    if (cfg.value("resource_probe", false)) {
        const auto probeStart = Clock::now();
        Json audit = Json::object();
        const char* names[3] = {"wire", "via", "hbt"};
        double allCapacity[3] = {0, 0, 0};
        size_t allResources[3] = {0, 0, 0};
        for (Resource id = 0; id < 2 * graph->nodeCount(); ++id) {
            const auto loc = graph->location(id);
            if (loc.type == GREdgeType::VIA) {
                const auto& die = *graph->model.dies[loc.die];
                if (!die.design->viaTypes().count({loc.layer, loc.layer + 1})) continue;
            }
            const int k = loc.type == GREdgeType::WIRE ? 0 : 1;
            allCapacity[k] += graph->capacity(id);
            ++allResources[k];
        }
        for (const auto& item : graph->sites) allCapacity[2] += item.second.capacity;
        allResources[2] = graph->sites.size();
        for (int k = 0; k < 3; ++k) {
            size_t usedCount = 0, ge90 = 0, ge75 = 0, ge50 = 0;
            double demand = 0, capacityUsed = 0, maxUtil = 0;
            for (const auto& item : graph->demand()) {
                const auto loc = graph->location(item.first);
                const int type = loc.type == GREdgeType::WIRE ? 0 :
                                 loc.type == GREdgeType::VIA ? 1 : 2;
                if (type != k) continue;
                const double cap = graph->capacity(item.first);
                const double util = cap > 0 ? item.second / cap : 0.;
                ++usedCount; demand += item.second; capacityUsed += cap;
                maxUtil = std::max(maxUtil, util);
                if (util >= 0.9) ++ge90;
                if (util >= 0.75) ++ge75;
                if (util >= 0.5) ++ge50;
            }
            audit[names[k]] = Json{{"used_resources", usedCount},
                                   {"demand", demand},
                                   {"capacity_used", capacityUsed},
                                   {"capacity_all", allCapacity[k]},
                                   {"resources_all", allResources[k]},
                                   {"utilization", allCapacity[k] > 0 ? demand / allCapacity[k] : 0.},
                                   {"max_utilization", maxUtil},
                                   {"util_ge_0_9", ge90}, {"util_ge_0_75", ge75},
                                   {"util_ge_0_5", ge50}};
        }
        // Invariant: the ledger must equal the sum of the committed prepared
        // demands.  A nonzero mismatch means a commit/release leak.
        std::map<Resource, double> netSum;
        for (const auto& st : state)
            if (st.prepared)
                for (const auto& r : st.prepared->resources()) netSum[r.first] += r.second;
        size_t mismatches = 0;
        double maxDelta = 0, absDelta = 0;
        std::set<Resource> keys;
        for (const auto& item : graph->demand()) keys.insert(item.first);
        for (const auto& item : netSum) keys.insert(item.first);
        for (Resource id : keys) {
            const auto at = graph->demand().find(id);
            const double ledger = at == graph->demand().end() ? 0. : at->second;
            const auto ns = netSum.find(id);
            const double sum = ns == netSum.end() ? 0. : ns->second;
            const double delta = std::abs(ledger - sum);
            if (delta > 1e-9) { ++mismatches; maxDelta = std::max(maxDelta, delta); absDelta += delta; }
        }
        audit["ledger_vs_net_sum"] = Json{{"mismatches", mismatches},
                                          {"max_abs_delta", maxDelta},
                                          {"sum_abs_delta", absDelta}};
        report["resource_audit"] = audit;
        {
            std::ofstream ledger(output + "/resource_ledger.tsv");
            ledger << "id\ttype\tdie\tlayer\tx\ty\tcapacity\tdemand\towners\n";
            ledger.precision(17);
            for (const auto& item : graph->demand()) {
                if (item.second <= 1e-12) continue;
                const auto loc = graph->location(item.first);
                ledger << item.first << '\t'
                       << (loc.type == GREdgeType::WIRE ? "WIRE" :
                           loc.type == GREdgeType::VIA ? "VIA" : "HBT") << '\t'
                       << loc.die << '\t' << loc.layer << '\t' << loc.x << '\t' << loc.y << '\t'
                       << graph->capacity(item.first) << '\t' << item.second << '\t';
                const auto& owners = graph->users(item.first);
                for (size_t i = 0; i < owners.size(); ++i) {
                    if (i) ledger << ',';
                    ledger << owners[i];
                }
                ledger << '\n';
            }
        }
        if (cfg.value("resource_probe_nets", false)) {
            std::ofstream nets(output + "/net_resources.jsonl");
            for (size_t net = 0; net < state.size(); ++net) {
                const auto& st = state[net];
                if (!st.prepared) continue;
                Json row = Json{{"net", net}, {"name", globalNetName(int(net))},
                                {"method", st.method},
                                {"base_cost", st.prepared->cost()},
                                {"wire_um", st.prepared->wirelength()},
                                {"vias", st.prepared->vias()},
                                {"hbt", st.prepared->hbtSites()}};
                Json resources = Json::array();
                for (const auto& r : st.prepared->resources())
                    resources.push_back(Json::array({r.first, r.second}));
                row["resources"] = resources;
                nets << row.dump() << '\n';
            }
        }
        report["resource_probe_seconds"] = secondsSince(probeStart);
    }
    report["dp_attach_seconds"] = counters.attachSeconds;
    report["dp_core_seconds"] = counters.dpCoreSeconds;
    report["guide_output_seconds"] = outputSeconds;
    const double moduleSeconds = initializationSeconds + fluteSeconds + dagBuildSeconds +
        dpSeconds + traceSeconds + validationSeconds + commitSeconds + mazeSeconds;
    report["module_worker_seconds"] = moduleSeconds;
    report["global_routing_seconds"] = threadCount > 1 ? routingWallSeconds : moduleSeconds;
    report["routing_total_seconds"] = routingWallSeconds;
    report["routing_wall_seconds"] = routingWallSeconds;
    report["process_wall_seconds"] = processWall;
    report["timing_scope"] = threadCount > 1
        ? "global_routing_seconds is wall time from router entry through the final commit; "
          "module_worker_seconds sums per-worker candidate time and may exceed wall time"
        : "global_routing_seconds sums flat module timers; walls of phases measured "
          "separately (local pattern pass, pre-Stage-3 fallback) and ordering overhead "
          "are not included; routing_total_seconds is wall time from router entry "
          "through the final commit, excluding guide output and input import";
    for (const auto& stage : report["stages"])
        report["stage" + std::to_string(stage["stage"].get<int>()) + "_seconds"] = stage["seconds"];
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    report["peak_rss_kb"] = usage.ru_maxrss;
    report["git_commit"] = CUGR_JDAG_COMMIT;
    report["dp_solver_selection"] =
        "adaptive estimate cI*K^2*(m+1) versus cB*K*(m+1)*2^m; explicit subset-state budget";

    {
        std::ofstream file(output + "/unrouted_nets.tsv");
        file << "net_id\tpins\thpwl_bonded_dbu\tmethod\treason\n";
        for (size_t net = 0; net < state.size(); ++net) {
            if (state[net].prepared) continue;
            const auto& pins = graph->terminals(int(net));
            XY low = graph->center(pins.front().front()), high = low;
            for (const auto& group : pins) {
                const XY xy = graph->center(group.front());
                for (int axis : {0, 1}) {
                    low[axis] = std::min(low[axis], xy[axis]);
                    high[axis] = std::max(high[axis], xy[axis]);
                }
            }
            file << net << '\t' << pins.size() << '\t'
                 << (high[0] - low[0] + high[1] - low[1]) << '\t'
                 << state[net].method << '\t' << state[net].reason << '\n';
        }
    }
    {
        std::ofstream file(output + "/net_methods.tsv");
        file << "net_id\tmethod\treason\tproxy\n";
        for (size_t net = 0; net < state.size(); ++net)
            file << net << '\t' << state[net].method << '\t' << state[net].reason
                 << '\t' << state[net].proxy << '\n';
    }
    report["profile"] = Json{
        {"initialization", {{"wall", initializationSeconds}, {"cpu", initializationCpu}}},
        {"stage1", {{"wall", stage1Wall}, {"cpu", stage1Cpu},
                    {"attempts", stage1Attempts}, {"calls", attemptCalls}}},
        {"stage2", {{"wall", stage2Wall}, {"cpu", stage2Cpu}}},
        {"stage3", {{"wall", stage3Wall}, {"cpu", stage3Cpu},
                    {"attempts", counters.stage3Attempts},
                    {"maze_calls", attemptMazeCalls}, {"reroutes", mazeReroutes}}},
        {"maze", {{"wall", mazeSeconds}, {"cpu", mazeCpu},
                  {"expansions", mazeExpansions}}},
        {"validation", {{"wall", validationSeconds}, {"cpu", validationCpu},
                        {"calls", validateCalls}}},
        {"commit", {{"wall", commitSeconds}, {"cpu", commitCpu}, {"calls", commitCalls}}},
        {"pattern", {{"wall", patternWall}, {"cpu", patternCpu},
                     {"attempts", patternAttempts}}},
        {"save_best", {{"wall", saveBestWall}, {"cpu", saveBestCpu},
                       {"calls", saveBestCalls}}},
        {"publish", {{"wall", publishWall}, {"cpu", publishCpu},
                     {"skipped", publishSkipped}}},
        {"result_prep", {{"wall", resultPrepWall}, {"cpu", resultPrepCpu}}},
        {"output", {{"wall", outputSeconds}, {"cpu", outputCpu}}},
        {"total", {{"wall", processWall}, {"cpu", cpuSeconds()},
                   {"routing_wall", routingWallSeconds}, {"threads", threadCount}}},
        {"calls", {{"attempt", attemptCalls}, {"computeJoint", computeJointCalls},
                   {"mazeAttempt", attemptMazeCalls}, {"validate", validateCalls},
                   {"prepare", prepareCalls}, {"commit", commitCalls}}}
    };
    {
        std::ofstream file(output + "/routing_statistics.json");
        file << report.dump(2) << '\n';
    }
    {
        std::ofstream file(output + "/config.json");
        file << model.config.dump(2) << '\n';
    }
    std::cout << "JDAG_RESULT " << Json({{"status", status}, {"unrouted", unrouted},
        {"wire_overflow", wireOverflow}, {"hbt", usedHbt},
        {"seconds", processWall}}).dump() << std::endl;
    return unrouted || maxOverflow > 1e-12 ? 2 : 0;
}

}  // namespace native3d

#include "JdagRouter.h"
#include "FluteTopology.h"
#include "GuideOutput.h"
#include <ctime>
#include "SparseMaze.h"
#include "CorouteOptimizer.h"
#include "DualForest.h"
#include "CorouteExchange.h"
#include "CorouteParallel.h"
#include "CorouteAccess.h"
#include "CorouteRouteOps.h"
#include "MedianRegion.h"
#include "gr/PatternRoute.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <cmath>
#include <fstream>
#include <numeric>
#include <queue>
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

// Joint access-cell selection for single-die pattern routing.  PatternRoute
// historically selected the access point closest to the net centre pin by pin,
// which can misalign a two-pin pair or pull multi-pin access cells apart.  For
// a two-pin net choose the legal cell pair minimizing wire+via potential; for
// multi-pin nets run coordinate descent on the pairwise potential.  Every legal
// layer at a chosen cell is retained for PatternRoute's layer DAG.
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

// Reusable fork/join runner for fine-grained batches.  Spawning fresh threads
// per batch reinitialises thread_local maze workspaces on every batch, which
// dominated Stage-4 completion; persistent workers keep those workspaces warm.
class ReusableParallelFor {
public:
    explicit ReusableParallelFor(int threads)
        : workerCount_(std::max(1, threads) - 1) {
        threads_.reserve(size_t(workerCount_));
        for (int t = 0; t < workerCount_; ++t)
            threads_.emplace_back([this]() { workerLoop(); });
    }
    ~ReusableParallelFor() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
            ++generation_;
        }
        cv_.notify_all();
        for (auto& thread : threads_) thread.join();
    }
    ReusableParallelFor(const ReusableParallelFor&) = delete;
    ReusableParallelFor& operator=(const ReusableParallelFor&) = delete;
    void run(int count, const std::function<void(int)>& task) {
        if (count <= 0) return;
        if (workerCount_ == 0 || count == 1) {
            for (int i = 0; i < count; ++i) task(i);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            task_ = &task;
            count_ = count;
            next_.store(0, std::memory_order_relaxed);
            remaining_ = workerCount_ + 1;
            ++generation_;
        }
        cv_.notify_all();
        work();
        std::unique_lock<std::mutex> lock(mutex_);
        doneCv_.wait(lock, [this]() { return remaining_ == 0; });
        task_ = nullptr;
    }
private:
    void work() {
        const auto* task = task_;
        const int count = count_;
        int index = 0;
        while ((index = next_.fetch_add(1, std::memory_order_relaxed)) < count)
            (*task)(index);
        std::lock_guard<std::mutex> lock(mutex_);
        if (--remaining_ == 0) doneCv_.notify_one();
    }
    void workerLoop() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [&]() { return stop_ || generation_ != seen; });
                if (stop_) return;
                seen = generation_;
            }
            work();
        }
    }
    int workerCount_ = 0;
    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable cv_, doneCv_;
    uint64_t generation_ = 0;
    bool stop_ = false;
    const std::function<void(int)>* task_ = nullptr;
    int count_ = 0;
    std::atomic<int> next_{0};
    int remaining_ = 0;
};

// A single-net solver over one frozen resource snapshot.  Resource prices are
// read once through edgeCost() and remain fixed during the entire DAG DP.
class JdagSolver {
public:
    JdagSolver(const RoutingGraph& graph, int net, const ResourceReadView* view,
               const Deadline& deadline, const jdag::Options& options,
               Counters& counters, bool reuseCostCache = true)
        : graph(graph), net(net), view(view), deadline(deadline),
          options(options), counters(counters), reuseCostCache(reuseCostCache) {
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
    bool reuseCostCache = true;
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
        if (reuseCostCache) {
            const auto found = edgeCache.find(id);
            if (found != edgeCache.end()) return found->second;
        }
        const bool fastStrict = graph.capacityPolicy() == CapacityPolicy::JDAGFinalStrict &&
                                graph.physicalEdge(net, edge);
        const double value = fastStrict
            ? graph.stepCostStage3Strict(net, edge, view)
            : graph.stepCost(net, edge, view);
        if (reuseCostCache) edgeCache.emplace(id, value);
        return value;
    }

    double lineCost(GRPoint from, GRPoint to, int die, int localLayer) {
        if (from.x == to.x && from.y == to.y) return 0.;
        if (localLayer < 1) return jdag::infinity;
        const Key key{{die, localLayer,
                       std::min(from.x, to.x), std::min(from.y, to.y),
                       std::max(from.x, to.x), std::max(from.y, to.y)}};
        if (reuseCostCache) {
            const auto cached = segmentCache.find(key);
            if (cached != segmentCache.end()) return cached->second;
        }
        const auto& grid = graph.model.dies[die]->grid;
        const int axis = int(grid.getLayerDirection(localLayer));
        if (from[1 - axis] != to[1 - axis]) {
            if (reuseCostCache) segmentCache.emplace(key, jdag::infinity);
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
        if (reuseCostCache) segmentCache.emplace(key, cost);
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

// Build a bounded DAG from an already legal realization.  VIA/HBT-connected
// vertices form logical nodes and the original WIRE edges form the only arcs.
// Unlike buildPortalDAG(), this does not enumerate new Steiner positions,
// portals, bends or die assignments.  The incumbent route is therefore always
// represented, while layer/via/access decisions remain jointly re-optimizable.
struct RealizationDagStats {
    size_t inputVertices = 0;
    size_t inputEdges = 0;
    size_t components = 0;
    size_t wireArcs = 0;
    size_t pinAccess = 0;
    size_t dagNodes = 0;
};

bool buildRealizationDag(const RoutingGraph& graph, int net, const Route& route,
                         PortalDAG& dag, RealizationDagStats& stats,
                         std::string& reason) {
    stats = RealizationDagStats{};
    dag = PortalDAG{};
    reason.clear();
    const auto& terminals = graph.terminals(net);
    if (terminals.empty()) {
        reason = "EMPTY_TERMINALS";
        return false;
    }

    std::map<GRPoint, int> vertexIds;
    std::vector<GRPoint> vertices;
    auto vertex = [&](GRPoint p) {
        const auto found = vertexIds.find(p);
        if (found != vertexIds.end()) return found->second;
        const int id = int(vertices.size());
        vertexIds.emplace(p, id);
        vertices.push_back(p);
        return id;
    };
    vertex(route.root);
    for (const auto& edge : route.edges) {
        vertex(edge.a);
        vertex(edge.b);
    }
    stats.inputVertices = vertices.size();
    stats.inputEdges = route.edges.size();

    struct Dsu {
        std::vector<int> parent;
        explicit Dsu(int n) : parent(n) { std::iota(parent.begin(), parent.end(), 0); }
        int find(int x) {
            int root = x;
            while (parent[root] != root) root = parent[root];
            while (parent[x] != x) {
                const int next = parent[x];
                parent[x] = root;
                x = next;
            }
            return root;
        }
        void join(int a, int b) {
            a = find(a);
            b = find(b);
            if (a != b) parent[std::max(a, b)] = std::min(a, b);
        }
    } dsu(int(vertices.size()));
    for (const auto& edge : route.edges)
        if (edge.type != GREdgeType::WIRE)
            dsu.join(vertexIds.at(edge.a), vertexIds.at(edge.b));

    std::map<int, int> componentRoots;
    std::vector<int> componentOf(vertices.size(), -1);
    for (int i = 0; i < int(vertices.size()); ++i) {
        const int root = dsu.find(i);
        auto found = componentRoots.find(root);
        if (found == componentRoots.end())
            found = componentRoots.emplace(root, int(componentRoots.size())).first;
        componentOf[i] = found->second;
    }
    const int componentCount = int(componentRoots.size());
    std::vector<DAGNode> prototypes(componentCount);
    for (int i = 0; i < int(vertices.size()); ++i) {
        const int component = componentOf[i];
        const GRPoint p = vertices[i];
        auto& node = prototypes[component];
        node.logical = component;
        const int die = p.dieIdx;
        if (node.valid[die] &&
            (node.point[die].x != p.x || node.point[die].y != p.y)) {
            reason = "NONLOCAL_VERTICAL_COMPONENT";
            return false;
        }
        node.valid[die] = true;
        node.point[die] = p;
        node.point[die].layerIdx = 0;
    }
    for (const auto& edge : route.edges) {
        if (edge.type != GREdgeType::HBT) continue;
        const int component = componentOf[vertexIds.at(edge.a)];
        auto& node = prototypes[component];
        if ((node.site >= 0 && node.site != edge.site) || graph.sites.count(edge.site) == 0) {
            reason = "AMBIGUOUS_PORTAL_COMPONENT";
            return false;
        }
        const auto& transitions = graph.sites.at(edge.site).transitions;
        if (transitions.size() != 1) {
            reason = "MULTI_TRANSITION_UNSUPPORTED";
            return false;
        }
        node.site = edge.site;
        const auto& transition = transitions.front();
        for (int die : {0, 1}) {
            const GRPoint p = die == 0 ? transition.a : transition.b;
            node.valid[die] = true;
            node.point[die] = p;
            node.point[die].layerIdx = 0;
        }
    }

    struct WireArc { int a, b, die; };
    std::vector<WireArc> arcs;
    std::vector<std::vector<std::pair<int, int>>> adjacent(componentCount);
    for (const auto& edge : route.edges) {
        if (edge.type != GREdgeType::WIRE) continue;
        if (edge.a.dieIdx != edge.b.dieIdx) {
            reason = "WIRE_DIE_MISMATCH";
            return false;
        }
        const int a = componentOf[vertexIds.at(edge.a)];
        const int b = componentOf[vertexIds.at(edge.b)];
        if (a == b) {
            reason = "CONTRACTED_CYCLE";
            return false;
        }
        const int id = int(arcs.size());
        arcs.push_back({a, b, edge.a.dieIdx});
        adjacent[a].push_back({id, b});
        adjacent[b].push_back({id, a});
    }
    if (arcs.size() + 1 != size_t(componentCount)) {
        reason = "REALIZATION_NOT_A_TREE";
        return false;
    }

    const int rootComponent = componentOf[vertexIds.at(route.root)];
    // Contract straight, non-decision runs.  Every original VIA/HBT, pin,
    // branch, bend and the root remains explicit, so the incumbent layer
    // assignment is still representable.  Only degree-two points with two
    // opposite collinear WIRE arcs and no incumbent vertical edge are removed.
    std::vector<char> essential(componentCount, 0);
    for (const auto& edge : route.edges) {
        if (edge.type == GREdgeType::WIRE) continue;
        essential[componentOf[vertexIds.at(edge.a)]] = 1;
    }
    for (const auto& terminal : terminals) for (const GRPoint ap : terminal) {
        const auto found = vertexIds.find(ap);
        if (found != vertexIds.end()) essential[componentOf[found->second]] = 1;
    }
    essential[rootComponent] = 1;
    auto arcAxis = [&](int u, const std::pair<int, int>& item) {
        const auto& arc = arcs[item.first];
        const int die = arc.die;
        const auto& a = prototypes[u].point[die];
        const auto& b = prototypes[item.second].point[die];
        if (a.x != b.x && a.y == b.y) return 0;
        if (a.y != b.y && a.x == b.x) return 1;
        return -1;
    };
    std::vector<char> keep(componentCount, 1);
    for (int u = 0; u < componentCount; ++u) {
        if (essential[u] || adjacent[u].size() != 2) continue;
        const auto& first = adjacent[u][0];
        const auto& second = adjacent[u][1];
        if (arcs[first.first].die != arcs[second.first].die) continue;
        const int axis0 = arcAxis(u, first), axis1 = arcAxis(u, second);
        if (axis0 < 0 || axis0 != axis1) continue;
        const int die = arcs[first.first].die;
        const auto& center = prototypes[u].point[die];
        const auto& a = prototypes[first.second].point[die];
        const auto& b = prototypes[second.second].point[die];
        const int delta0 = axis0 == 0 ? a.x - center.x : a.y - center.y;
        const int delta1 = axis0 == 0 ? b.x - center.x : b.y - center.y;
        if (delta0 == 0 || delta1 == 0 || (delta0 > 0) == (delta1 > 0)) continue;
        keep[u] = 0;
    }
    std::vector<WireArc> compressed;
    std::vector<std::vector<std::pair<int, int>>> compressedAdjacent(componentCount);
    std::set<std::pair<int, int>> emitted;
    for (int u = 0; u < componentCount; ++u) {
        if (!keep[u]) continue;
        for (const auto& start : adjacent[u]) {
            int previous = u, current = start.second;
            const int die = arcs[start.first].die;
            while (!keep[current]) {
                int next = -1;
                for (const auto& step : adjacent[current])
                    if (step.second != previous) { next = step.second; break; }
                if (next < 0) {
                    reason = "BROKEN_STRAIGHT_RUN";
                    return false;
                }
                previous = current;
                current = next;
            }
            const auto key = std::minmax(u, current);
            if (!emitted.insert(key).second) continue;
            const int id = int(compressed.size());
            compressed.push_back({u, current, die});
            compressedAdjacent[u].push_back({id, current});
            compressedAdjacent[current].push_back({id, u});
        }
    }
    arcs = std::move(compressed);
    adjacent = std::move(compressedAdjacent);
    const int activeCount = int(std::count(keep.begin(), keep.end(), char(1)));
    if (arcs.size() + 1 != size_t(activeCount)) {
        reason = "COMPRESSED_REALIZATION_NOT_A_TREE";
        return false;
    }
    stats.components = activeCount;
    stats.wireArcs = arcs.size();

    const size_t maxNodes = size_t(std::max(1,
        graph.model.config.value("realization_layer_dp_max_nodes", Json(250000)).get<int>()));
    auto push = [&](DAGNode node) {
        if (dag.nodes.size() >= maxNodes) throw DAGWorkLimit();
        node.logical = int(dag.nodes.size());
        dag.nodes.push_back(std::move(node));
        return int(dag.nodes.size() - 1);
    };

    // A terminal stays in the incumbent attachment component.  All of its
    // access points in that component become alternatives in one mandatory
    // stream; no terminal is duplicated into another realization component.
    std::vector<std::map<int, std::vector<DAGArc>>> pinStreams(componentCount);
    for (int pin = 0; pin < int(terminals.size()); ++pin) {
        int attachment = -1;
        for (const GRPoint ap : terminals[pin]) {
            const auto found = vertexIds.find(ap);
            if (found != vertexIds.end()) {
                attachment = componentOf[found->second];
                break;
            }
        }
        if (attachment < 0) {
            reason = "DETACHED_TERMINAL";
            return false;
        }
        const DAGTerminalSet coverage =
            std::make_shared<const std::vector<int>>(std::initializer_list<int>{pin});
        for (const GRPoint ap : terminals[pin]) {
            const auto found = vertexIds.find(ap);
            if (found == vertexIds.end() || componentOf[found->second] != attachment) continue;
            DAGNode leaf;
            leaf.pin = pin;
            leaf.valid[ap.dieIdx] = true;
            leaf.point[ap.dieIdx] = ap;
            leaf.terminals = coverage;
            const int leafId = push(std::move(leaf));
            DAGNode landing;
            landing.valid[ap.dieIdx] = true;
            landing.point[ap.dieIdx] = ap;
            landing.point[ap.dieIdx].layerIdx = 0;
            landing.terminals = coverage;
            landing.streams = {{{leafId, ap.dieIdx}}};
            const int landingId = push(std::move(landing));
            pinStreams[attachment][pin].push_back({landingId, ap.dieIdx});
            ++stats.pinAccess;
        }
        if (pinStreams[attachment][pin].empty()) {
            reason = "MISSING_ACCESS_STREAM";
            return false;
        }
    }

    std::vector<int> parent(componentCount, -2);
    std::vector<int> preorder;
    preorder.reserve(componentCount);
    parent[rootComponent] = rootComponent;
    std::vector<int> stack{rootComponent};
    while (!stack.empty()) {
        const int u = stack.back();
        stack.pop_back();
        preorder.push_back(u);
        for (const auto& item : adjacent[u]) {
            const int v = item.second;
            if (parent[v] == -2) {
                parent[v] = u;
                stack.push_back(v);
            } else if (parent[u] != v) {
                reason = "REALIZATION_NOT_A_TREE";
                return false;
            }
        }
    }
    if (int(preorder.size()) != activeCount) {
        reason = "DISCONNECTED_REALIZATION";
        return false;
    }

    std::vector<int> solvedNode(componentCount, -1);
    for (auto it = preorder.rbegin(); it != preorder.rend(); ++it) {
        const int u = *it;
        DAGNode node = prototypes[u];
        std::vector<int> coverage;
        for (const auto& item : adjacent[u]) {
            const int v = item.second;
            if (parent[v] != u) continue;
            const int child = solvedNode[v];
            if (child < 0) {
                reason = "INVALID_REALIZATION_ORDER";
                return false;
            }
            const auto& childCoverage = dag.nodes[child].terminals;
            coverage.insert(coverage.end(), childCoverage->begin(), childCoverage->end());
            node.streams.push_back({DAGArc{child, arcs[item.first].die}});
        }
        for (const auto& item : pinStreams[u]) {
            coverage.push_back(item.first);
            node.streams.push_back(item.second);
        }
        if (coverage.empty()) {
            reason = "EMPTY_REALIZATION_COVERAGE";
            return false;
        }
        std::sort(coverage.begin(), coverage.end());
        node.terminals = std::make_shared<const std::vector<int>>(std::move(coverage));
        solvedNode[u] = push(std::move(node));
    }
    dag.roots = {solvedNode[rootComponent]};
    dag.requiredTerminals = terminals.size();
    dag.validate(dag.requiredTerminals);
    stats.dagNodes = dag.nodes.size();
    return true;
}

struct DieComponent {
    int net = -1;
    int id = -1;
    int die = -1;
    Edges edges;
    std::vector<std::vector<GRPoint>> terminals;
    std::shared_ptr<const ProjectedTopology> topology;
    double wire = 0.0;
    double fluteWire = 0.0;
    double gap = 0.0;
};

std::vector<DieComponent> decomposeDieComponents(const RoutingGraph& graph, int net,
                                                 const Route& route) {
    std::map<GRPoint, int> ids;
    std::vector<GRPoint> points;
    auto vertex = [&](GRPoint p) {
        const auto found = ids.find(p);
        if (found != ids.end()) return found->second;
        const int id = int(points.size());
        ids.emplace(p, id);
        points.push_back(p);
        return id;
    };
    vertex(route.root);
    for (const auto& edge : route.edges) {
        vertex(edge.a);
        vertex(edge.b);
    }
    struct Dsu {
        std::vector<int> parent;
        explicit Dsu(int n) : parent(n) { std::iota(parent.begin(), parent.end(), 0); }
        int find(int x) {
            if (parent[x] != x) parent[x] = find(parent[x]);
            return parent[x];
        }
        void join(int a, int b) {
            a = find(a); b = find(b);
            if (a != b) parent[std::max(a, b)] = std::min(a, b);
        }
    } dsu(int(points.size()));
    for (const auto& edge : route.edges)
        if (edge.type != GREdgeType::HBT) dsu.join(ids.at(edge.a), ids.at(edge.b));
    std::map<int, int> roots;
    std::vector<int> componentOf(points.size(), -1);
    for (int i = 0; i < int(points.size()); ++i) {
        const int root = dsu.find(i);
        auto found = roots.find(root);
        if (found == roots.end()) found = roots.emplace(root, int(roots.size())).first;
        componentOf[i] = found->second;
    }
    std::vector<DieComponent> components(roots.size());
    for (int id = 0; id < int(components.size()); ++id) {
        components[id].net = net;
        components[id].id = id;
    }
    for (int i = 0; i < int(points.size()); ++i) {
        auto& component = components[componentOf[i]];
        const int die = points[i].dieIdx;
        if (component.die < 0) component.die = die;
        if (component.die != die) throw std::invalid_argument("HBT-cut component crosses a die");
    }
    for (const auto& edge : route.edges) {
        if (edge.type == GREdgeType::HBT) continue;
        components[componentOf[ids.at(edge.a)]].edges.insert(edge);
    }
    // Real terminals use the first incumbent attachment component, matching
    // normalizeRoute().  Other access points in that component stay optional.
    for (const auto& terminal : graph.terminals(net)) {
        int attachment = -1;
        for (const GRPoint p : terminal) {
            const auto found = ids.find(p);
            if (found != ids.end()) { attachment = componentOf[found->second]; break; }
        }
        if (attachment < 0) throw std::invalid_argument("Detached component terminal");
        std::vector<GRPoint> access;
        for (const GRPoint p : terminal) {
            const auto found = ids.find(p);
            if (found != ids.end() && componentOf[found->second] == attachment)
                access.push_back(p);
        }
        components[attachment].terminals.push_back(std::move(access));
    }
    // HBT landings are mandatory pseudo-terminals of their local component.
    // Their HBT edges remain outside the FLUTE subproblem and cannot move.
    for (const auto& edge : route.edges) {
        if (edge.type != GREdgeType::HBT) continue;
        for (const GRPoint p : {edge.a, edge.b}) {
            auto& component = components[componentOf[ids.at(p)]];
            component.terminals.push_back({p});
        }
    }
    for (auto& component : components) {
        const PathQuality quality = graph.physicalQuality(component.edges);
        component.wire = quality.wire;
    }
    return components;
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
    const coroute::CoRouteConfig coroute = coroute::parseCoRouteConfig(cfg);
    const bool corouteActive = coroute.enabled;
    // Unified search-guidance resource prices shared across stages; final
    // physical cost remains RoutingGraph baseCost.
    coroute::DynamicPriceState coroutePrices;
    double corouteInitialRouteSeconds = 0.0;
    double corouteStage1PrepSeconds = 0.0;
    double corouteStage4CompletionSeconds = 0.0;
    double corouteStage4FeedbackSeconds = 0.0;
    size_t corouteStage4CompletionAttempts = 0, corouteStage4CompletionAccepted = 0;
    std::unordered_set<int> corouteAcceptedNets;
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
        if (!corouteActive || !coroute.resource_analysis) {
            if (site.second.transitions.size() != 1)
                throw std::invalid_argument("F2F-JDAG requires one HBT landing layer pair");
            for (const auto& p : {site.second.transitions.front().a, site.second.transitions.front().b})
                if (p.layerIdx + 1 != int(graph->model.dies[p.dieIdx]->grid.getNumLayers()))
                    throw std::invalid_argument("F2F-JDAG requires topmost-metal HBT landing on both dies");
        } else {
            // F2F-CoRoute resource analysis keeps the physical HBT site as a
            // single capacity-1 resource and permits multiple legal access
            // layer pairs/positions on that same physical site.  No extra
            // capacity is created by multiple access modes.
            for (const auto& t : site.second.transitions)
                if (!graph->validPoint(t.a) || !graph->validPoint(t.b))
                    throw std::invalid_argument("Invalid HBT transition point");
        }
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
    if (corouteActive) {
        config.stage2Rounds = 0;
        config.stage3Rounds = 0;
    }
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
    const double repairSeconds = corouteActive ? 0.0 : cfg.value("jdag_repair_seconds", 30.0);
    config.hugeFallbackPins = cfg.value("jdag_huge_fallback_pins", Json(200)).get<int>();
    config.hugeFallbackMaxPins = cfg.value("jdag_fallback_max_pins", Json(1 << 30)).get<int>();
    if (config.hugeFallbackMaxPins < config.hugeFallbackPins)
        throw std::invalid_argument("Invalid fallback pin window");
    config.hugeFallbackSites = cfg.value("jdag_huge_fallback_sites", Json(8)).get<int>();
    config.hugeFallbackTrials = cfg.value("jdag_huge_fallback_trials", Json(8)).get<int>();
    config.hugeFallbackNetSeconds = positive(cfg, "jdag_huge_fallback_net_seconds", 60.0);
    const double hugeFallbackSeconds = corouteActive ? 0.0 : cfg.value("jdag_huge_fallback_seconds", 0.0);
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
    double localPatternSeconds = cfg.value("jdag_local_pattern_seconds", 0.0);
    if (corouteActive && coroute.local_pattern_all)
        localPatternSeconds = std::max(localPatternSeconds, coroute.local_pattern_seconds);
    if (!std::isfinite(localPatternSeconds) || localPatternSeconds < 0)
        throw std::invalid_argument("Invalid local pattern budget");
    const bool localPatternAccess = cfg.value("jdag_local_pattern_access", false) ||
        (corouteActive && coroute.landing_access);
    const int localPatternMinPins = std::max(1, cfg.value(
        "jdag_local_pattern_min_pins", Json(1)).get<int>());
    auto globalNetName = [&](int net) {
        return graph->model.nets[net].localNet[0] >= 0 ?
            graph->model.dies[0]->design->getAllNets().at(graph->model.nets[net].localNet[0]).getName() :
            std::string("NET_") + std::to_string(net);
    };
    if (!std::isfinite(repairSeconds) || repairSeconds < 0)
        throw std::invalid_argument("Invalid repair budget");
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
    report["algorithm"] = corouteActive ? "F2F-CoRoute" : "F2F-JDAG";
    report["routing_mode"] = "f2f_jdag";
    report["coroute_enabled"] = corouteActive;
    report["coroute_config"] = coroute.toJson();
    report["coroute_base_commit"] = CUGR_JDAG_COMMIT;
    report["thread_count"] = threadCount;
    report["batch_size"] = batchSize;
    report["parallel_stage3"] = parallelStage3;
    report["parallel_stage3_spatial"] = spatialParallelStage3;
    report["parallel_stage3_margin"] = parallelStage3Margin;
    report["dp_solver"] = solverName;
    report["capacity_policy"] = "wire/via negotiable in stages 1/2; strict in stage 3; HBT always exclusive";
    report["weights"] = cfg.at("weights");
    // Optional PatternRoute unit-cost override (default keeps the historical
    // CUGR 0.5-wire/4-via objective; explicit manifest overrides can sweep the
    // wire/via trade ratio without changing fixed final evaluation weights).
    if (cfg.count("jdag_pattern_wire_weight") || cfg.count("jdag_pattern_via_weight")) {
        const auto& g0 = graph->model.dies[0]->grid;
        const double legacyWirePerUm = 0.5 * double(g0.getLibDBU()) / double(g0.getM2Pitch());
        const double wireW = cfg.value("jdag_pattern_wire_weight", legacyWirePerUm);
        const double viaW = cfg.value("jdag_pattern_via_weight", 4.0);
        for (int die = 0; die < 2; ++die)
            graph->model.dies[die]->grid.setFixedUnitCosts(wireW, viaW);
    }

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
    const bool localPatternPortfolioActive =
        cfg.value("jdag_local_pattern_portfolio", false) &&
        !cfg.count("jdag_pattern_wire_weight") && !cfg.count("jdag_pattern_via_weight");
    const int localPatternThreads = std::max(1, std::min(64,
        cfg.value("jdag_local_pattern_threads", Json(1)).get<int>()));
    const int localPatternBatch = std::max(localPatternThreads, std::min(4096,
        cfg.value("jdag_local_pattern_batch", Json(512)).get<int>()));
    if (localPatternSeconds > 0) {
        const auto start = Clock::now();
        const double patternCpuStart = cpuSeconds();
        Deadline deadline(localPatternSeconds);
        size_t committed = 0, failed = 0, localPortfolioSwitches = 0;
        if (localPatternThreads > 1 && !localPatternPortfolioActive) {
            for (int die : {0, 1}) {
                auto& grid = graph->model.dies[die]->grid;
                grid.setFixedUnitCosts(grid.legacyWireWeightPerUm(), 4.0);
            }
            std::vector<int> localNets;
            localNets.reserve(order.size());
            for (int net : order) {
                if (state[net].prepared) continue;
                const auto& globalNet = graph->model.nets[net];
                const bool hasTop = globalNet.localNet[0] >= 0;
                const bool hasBtm = globalNet.localNet[1] >= 0;
                if (hasTop == hasBtm) continue;
                auto access = graph->terminals(net);
                if (access.empty()) { ++failed; continue; }
                if (int(access.size()) < localPatternMinPins) continue;
                localNets.push_back(net);
            }
            struct LocalPatternCandidate {
                bool ok = false, failed = false;
                int die = -1;
                Route route{{0, 0, 0, 0}, {}};
                PreparedRoute prepared;
            };
            ReusableParallelFor pool(localPatternThreads);
            bool stop = false;
            for (size_t begin = 0; begin < localNets.size() && !deadline.expired();
                 begin += size_t(localPatternBatch)) {
                const int count = int(std::min(size_t(localPatternBatch),
                                               localNets.size() - begin));
                std::vector<LocalPatternCandidate> batch(static_cast<size_t>(count));
                pool.run(count, [&](int index) {
                    const int net = localNets[begin + size_t(index)];
                    const auto& globalNet = graph->model.nets[net];
                    const int die = globalNet.localNet[0] >= 0 ? 0 : 1;
                    auto& result = batch[size_t(index)];
                    result.die = die;
                    try {
                        auto access = graph->terminals(net);
                        if (localPatternAccess)
                            access = jointPatternAccess(*graph, die, access,
                                cfg.at("weights").value("wire_um", 1.0),
                                cfg.at("weights").value("via", 1.0));
                        auto& grid = graph->model.dies[die]->grid;
                        GRNet local(net, globalNetName(net), access, nullptr);
                        PatternRoute pattern(local, grid, graph->parameters());
                        pattern.constructSteinerTree();
                        pattern.constructRoutingDAG();
                        pattern.run();
                        const auto tree = local.getRoutingTree();
                        if (!tree) { result.failed = true; return; }
                        Edges edges;
                        GRPoint root(die, tree->layerIdx, tree->x, tree->y);
                        std::function<void(std::shared_ptr<GRTreeNode>)> collect =
                            [&](std::shared_ptr<GRTreeNode> node) {
                                for (const auto& child : node->children) {
                                    if (node->layerIdx == child->layerIdx) {
                                        const int axis = int(grid.getLayerDirection(node->layerIdx));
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
                            result.failed = true;
                            return;
                        }
                        result.prepared = graph->prepareRoute(net, route, true);
                        result.route = std::move(route);
                        result.ok = true;
                    } catch (const std::exception&) {
                        result.failed = true;
                    }
                });
                for (int index = 0; index < count; ++index) {
                    if (deadline.expired()) { stop = true; break; }
                    const int net = localNets[begin + size_t(index)];
                    auto& result = batch[size_t(index)];
                    if (result.failed) { ++failed; continue; }
                    if (!result.ok) continue;
                    try {
                        const auto view = graph->readView(net);
                        graph->validatePrepared(net, result.route, result.prepared, &view);
                        graph->commitPrepared(net, result.prepared, true);
                    } catch (const std::exception&) {
                        ++failed;
                        continue;
                    }
                    state[net].route = std::make_shared<Route>(std::move(result.route));
                    state[net].prepared = result.prepared;
                    state[net].method = "local_pattern";
                    state[net].reason.clear();
                    state[net].proxy = jdag::infinity;
                    ++committed;
                }
                if (stop) break;
            }
        } else {
        for (int net : order) {
            if (deadline.expired()) break;
            if (state[net].prepared) continue;
            const auto& globalNet = graph->model.nets[net];
            const bool hasTop = globalNet.localNet[0] >= 0;
            const bool hasBtm = globalNet.localNet[1] >= 0;
            if (hasTop == hasBtm) continue;  // cross-die or unmapped
            const int die = hasTop ? 0 : 1;
            auto access = graph->terminals(net);
            if (access.empty()) { ++failed; continue; }
            if (int(access.size()) < localPatternMinPins) continue;
            if (localPatternAccess)
                access = jointPatternAccess(*graph, die, access,
                    cfg.at("weights").value("wire_um", 1.0),
                    cfg.at("weights").value("via", 1.0));
            try {
                auto& grid = graph->model.dies[die]->grid;
                const double legacyWire = grid.legacyWireWeightPerUm();
                // Fixed-cost objective portfolio: PatternRoute's legacy
                // heuristic and two alternative wire/via trade ratios explore
                // complementary local trees; every candidate is prepared and
                // validated under the unified ledger, and the lowest fixed
                // physical-cost candidate is committed.  Weight switching is
                // idempotent and restored after every net.
                std::vector<std::pair<double, double>> variants;
                variants.emplace_back(legacyWire, 4.0);
                const bool usePatternPortfolio = cfg.value("jdag_local_pattern_portfolio", false) &&
                    !cfg.count("jdag_pattern_wire_weight") && !cfg.count("jdag_pattern_via_weight");
                if (usePatternPortfolio) {
                    variants.emplace_back(legacyWire, 6.0);
                    variants.emplace_back(legacyWire, 1.0);
                }
                const auto view = graph->readView(net);
                Route bestRoute{GRPoint(die, 0, 0, 0), {}};
                PreparedRoute bestPrepared;
                size_t chosenVariant = 0;
                for (size_t vi = 0; vi < variants.size(); ++vi) {
                    if (vi > 0 && deadline.expired()) break;
                    grid.setFixedUnitCosts(variants[vi].first, variants[vi].second);
                    GRNet local(net, globalNetName(net), access, nullptr);
                    PatternRoute pattern(local, grid, graph->parameters());
                    pattern.constructSteinerTree();
                    pattern.constructRoutingDAG();
                    pattern.run();
                    const auto tree = local.getRoutingTree();
                    if (!tree) continue;
                    Edges edges;
                    GRPoint root(die, tree->layerIdx, tree->x, tree->y);
                    std::function<void(std::shared_ptr<GRTreeNode>)> collect =
                        [&](std::shared_ptr<GRTreeNode> node) {
                            for (const auto& child : node->children) {
                                if (node->layerIdx == child->layerIdx) {
                                    const int axis = int(grid.getLayerDirection(node->layerIdx));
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
                    if (!normalizeRoute(*graph, net, route)) continue;
                    PreparedRoute prepared = graph->prepareRoute(net, route, true);
                    graph->validatePrepared(net, route, prepared, &view);
                    if (!bestPrepared || prepared->cost() + 1e-9 < bestPrepared->cost()) {
                        bestPrepared = prepared;
                        bestRoute = std::move(route);
                        chosenVariant = vi;
                    }
                }
                grid.setFixedUnitCosts(legacyWire, 4.0);
                if (!bestPrepared) { ++failed; continue; }
                if (chosenVariant > 0) ++localPortfolioSwitches;
                graph->commitPrepared(net, bestPrepared, true);
                state[net].route = std::make_shared<Route>(std::move(bestRoute));
                state[net].prepared = bestPrepared;
                state[net].method = "local_pattern";
                state[net].reason.clear();
                state[net].proxy = jdag::infinity;
                ++committed;
            } catch (const std::exception&) {
                graph->model.dies[die]->grid.setFixedUnitCosts(
                    graph->model.dies[die]->grid.legacyWireWeightPerUm(), 4.0);
                ++failed;
            }
        }
        }
        report["local_pattern_seconds"] = secondsSince(start);
        report["local_pattern_committed"] = committed;
        report["local_pattern_failed"] = failed;
        report["local_pattern_portfolio_switches"] = localPortfolioSwitches;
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
                            bool allowPrepared = false,
                            const ResourceReadView* overrideView = nullptr) -> JointCandidate {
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
            std::unique_ptr<ResourceReadView> ownedView;
            const ResourceReadView* viewPtr = overrideView;
            if (!viewPtr) {
                ownedView.reset(new ResourceReadView(graph->readView(net)));
                viewPtr = ownedView.get();
            }
            const ResourceReadView& view = *viewPtr;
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
                MazeEffort effort;
                SparseMaze maze(*graph, net, limit, &view, &effort);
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

    if (corouteActive && coroute.dynamic_prices) {
        coroutePrices.update(*graph, coroute.price_eta, coroute.price_decay,
                             coroute.price_ceiling, coroute.price_saturation);
        coroutePrices.apply(*graph);
    }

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
                // Stage-1 joint DAG/DP first; if it fails quickly on a net
                // (e.g. multi-access portal geometry or work limit) and Stage-1
                // budget remains, fall back to the fast 3D maze inside the same
                // Stage-1 deadline.  No extra pre-CoRoute full strict-maze
                // phase is introduced; the deadline bounds this locally.
                if (!attempt(net, 0, config.portalWidth, deadline, 1, false) &&
                    !deadline.expired() && !state[net].prepared)
                    mazeAttempt(net, deadline);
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

    if (corouteActive && coroute.dynamic_prices) {
        coroutePrices.update(*graph, coroute.price_eta, coroute.price_decay,
                             coroute.price_ceiling, coroute.price_saturation);
        coroutePrices.apply(*graph);
    }

    std::vector<NetState> best;
    double bestBase = std::numeric_limits<double>::infinity();
    auto saveBest = [&]() {
        Accumulator timer(saveBestWall);
        CpuAccumulator cpu(saveBestCpu);
        ++saveBestCalls;
        const auto q = qualityOf(*graph, state);
        if (q.unrouted || q.overflow > 1e-20) return;
        // A feasible snapshot is only replaced by a strictly better physical
        // objective.  The old "latest complete" rule could discard a cheaper
        // solution after a costly overflow repair or an optional polish pass.
        if (!best.empty() && !(q.base + 1e-7 < bestBase)) return;
        bestBase = q.base;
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

    // Stage 3 (legacy full baseline pipeline): skipped for corouteActive so
    // the unified four-stage pipeline below owns initial completion, topology
    // optimization, exchange and feedback repair.
    if (!corouteActive) {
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


    // ================= F2F-CoRoute Stage 2 / Stage 3 =================
    // Stage 2: dual-Forest topology search (forced HBT sets, HBT add/remove/
    // move subsets, single-die die borrowing).  Stage 3: multi-network joint
    // resource assignment over conflict groups with dynamic pricing / safe
    // pruning and atomic replaceGroup transactions.
    double corouteStage1Seconds = 0.0;
    double corouteStage2Seconds = 0.0;
    double corouteStage3Seconds = 0.0;
    size_t fstMazeExpansions = 0;
    Json corouteStage2Stats = Json::object();
    Json corouteStage3Stats = Json::object();
    bool corouteModelLoaded = false;
    bool corouteModelHypergraph = false;
    size_t corouteModelCalls = 0;
    double corouteModelSeconds = 0.0;
    if (corouteActive) {
        report["coroute_stage1_analysis_enabled"] = coroute.resource_analysis;
        if (coroute.resource_analysis) {
            const auto initial = coroute::analyzeResources(*graph);
            Json j = Json::object();
            j["sites"] = initial.sites;
            j["sites_with_multiple_access"] = initial.sitesWithMultipleAccess;
            j["sites_with_multiple_die_access"] = initial.sitesWithMultipleDieAccess;
            j["total_site_transitions"] = initial.totalSiteTransitions;
            report["coroute_resource_analysis_initial"] = j;
        }
    }
    // Function-local learned model (kept outside the conditional so the
    // Stage 3/4 code can reference it safely).
    coroute::LearnedModel corouteModel;
    // Per-net compute budget scale predicted by the learned collaboration
    // model (or 1.0 fallback heuristic).  Only affects search time allocation;
    // final legality/commit/fixed physical cost are unchanged.
    std::unordered_map<int, double> corouteNetBudgetScale;
    Clock::time_point corouteTrainingStart = Clock::now();
    // Stage-4 repeat-state history: per-net resource-demand signatures already
    // evaluated/committed in FST, reconnect or feedback repair.
    std::unordered_map<int, std::set<std::vector<std::pair<Resource, double>>>>
        corouteStage4SeenStates;
    std::set<std::vector<std::pair<Resource, double>>> corouteFeedbackAllocSeen;
    size_t corouteFstRepeatedStates = 0, corouteFeedbackRepeatedStates = 0;
    auto corouteNetBudgetScaleOf = [&](int net) {
        auto it = corouteNetBudgetScale.find(net);
        if (it == corouteNetBudgetScale.end()) return 1.0;
        return std::min(1.5, std::max(0.5, it->second));
    };
    if (corouteActive && (coroute.learned_ranking || coroute.hgnn)) {
        const std::string modelPath = coroute.hgnn
            ? (coroute.hgnn_model.empty() ? coroute.learned_model : coroute.hgnn_model)
            : coroute.learned_model;
        corouteModelHypergraph = coroute.hgnn;
        corouteModelLoaded = !modelPath.empty() &&
            coroute::loadLearnedModel(modelPath, corouteModelHypergraph, corouteModel);
    }
    const bool corouteModelActive = corouteModelLoaded &&
        (coroute.learned_ranking || coroute.hgnn);
    // Stage-1 resource/feature snapshot kept outside the CoRoute block so the
    // Stage-4 ranking and training-sample feedback can reuse the same real
    // feature extraction without rescanning the ledger.
    coroute::ResourceAnalysis corouteStageAnalysis;
    bool corouteStageAnalysisReady = false;
    std::vector<std::pair<double, double>> corouteStageSlack;
    double corouteStageHbtWeight = 4.0;
    std::string corouteBenchmarkName;
    report["coroute_model_loaded"] = corouteModelLoaded;
    report["coroute_model_active"] = corouteModelActive;
    report["coroute_model_kind"] = corouteModelHypergraph ? "hgnn" : "linear";

    struct CoroutePoolCandidate {
        Route route{GRPoint(0, 0, 0, 0), {}};
        PreparedRoute prepared;
        std::string source;
        int hbtCount = 0;
        std::vector<int> hbtSites;
        double cost = 0.0;
        uint32_t typeBits = 0;
        int topBlocks = 0, bottomBlocks = 0;
        int topRelay = 0, bottomRelay = 0;
        std::vector<int> exchangeBlockers;
        std::vector<Resource> exchangeContested;
        bool exchangeDesire = false;
        bool exchangeReverse = false;
    };
    std::ofstream corouteExchangeOut;
    coroute::ExchangeStats corouteExchangeStats;
    size_t corouteExchangeCommittedGroups = 0;
    size_t corouteExchangeCommittedNetsChanged = 0;
    auto writeExchangeEvent = [&](const Json& event) {
        if (!corouteExchangeOut.is_open())
            corouteExchangeOut.open(output + "/coroute_exchange_instances.jsonl",
                                    std::ios::out | std::ios::trunc);
        if (corouteExchangeOut) corouteExchangeOut << event.dump() << '\n';
    };
    std::unordered_map<int, std::vector<CoroutePoolCandidate>> coroutePools;
    std::unordered_map<int, double> corouteOpportunity;
    std::vector<int> corouteRankedNets;
    // Stage-2 failure/timeout feedback consumed by later stages and logged.
    std::unordered_map<int, int> corouteFeedbackFailures;

    corouteInitialRouteSeconds = corouteActive ? secondsSince(wallStart) : 0.0;
    bool corouteAllRouted = corouteActive && graph->overflowSquared() <= 1e-20;
    if (corouteAllRouted)
        for (const auto& st : state)
            if (!st.prepared) { corouteAllRouted = false; break; }
    report["coroute_initial_all_routed_before_stage4"] = corouteAllRouted;

    if (corouteActive &&
        (coroute.resource_analysis || coroute.dual_forest || coroute.die_borrowing ||
         coroute.high_order_hbt || coroute.rank_compression || coroute.joint_assignment ||
         coroute.learned_ranking || coroute.hgnn || coroute.opportunity_cost)) {
        const auto stage2Start = Clock::now();
        const auto stage1PrepStart = Clock::now();
        const auto analysis = coroute::analyzeResources(*graph);
        const double avgWireUtil = analysis.wireCapacityUsed > 0
            ? std::min(1.0, analysis.wireDemand / analysis.wireCapacityUsed) : 0.0;
        const double avgViaUtil = analysis.viaCapacityUsed > 0
            ? std::min(1.0, analysis.viaDemand / analysis.viaCapacityUsed) : 0.0;
        const double hbtWeight = cfg.at("weights").value("hbt", 4.0);
        const std::vector<std::pair<double, double>> featureSlack = {{
            std::max(0.0, 1.0 - avgWireUtil),
            std::max(0.0, 1.0 - avgViaUtil)
        }};
        Json analysisJson = Json::object();
        analysisJson["sites"] = analysis.sites;
        analysisJson["sites_with_multiple_access"] = analysis.sitesWithMultipleAccess;
        analysisJson["sites_with_multiple_die_access"] = analysis.sitesWithMultipleDieAccess;
        analysisJson["total_site_transitions"] = analysis.totalSiteTransitions;
        analysisJson["used_hbt_sites"] = analysis.usedHbtSites;
        analysisJson["wire_demand"] = analysis.wireDemand;
        analysisJson["wire_capacity_used"] = analysis.wireCapacityUsed;
        analysisJson["via_demand"] = analysis.viaDemand;
        analysisJson["via_capacity_used"] = analysis.viaCapacityUsed;
        analysisJson["hbt_demand"] = analysis.hbtDemand;
        analysisJson["hbt_capacity_used"] = analysis.hbtCapacityUsed;
        analysisJson["occupied_wire_resources"] = analysis.occupiedWire;
        analysisJson["occupied_via_resources"] = analysis.occupiedVia;
        analysisJson["hot_wire_resources"] = analysis.hotWire;
        analysisJson["hot_via_resources"] = analysis.hotVia;
        analysisJson["hot_hbt_resources"] = analysis.hotHbt;
        analysisJson["avg_wire_utilization"] = avgWireUtil;
        analysisJson["avg_via_utilization"] = avgViaUtil;
        const double topWireUtil = analysis.topWireCapacity > 0
            ? std::min(1.0, analysis.topWireDemand / analysis.topWireCapacity) : 0.0;
        const double bottomWireUtil = analysis.bottomWireCapacity > 0
            ? std::min(1.0, analysis.bottomWireDemand / analysis.bottomWireCapacity) : 0.0;
        const double topViaUtil = analysis.topViaCapacity > 0
            ? std::min(1.0, analysis.topViaDemand / analysis.topViaCapacity) : 0.0;
        const double bottomViaUtil = analysis.bottomViaCapacity > 0
            ? std::min(1.0, analysis.bottomViaDemand / analysis.bottomViaCapacity) : 0.0;
        analysisJson["top_wire_utilization"] = topWireUtil;
        analysisJson["bottom_wire_utilization"] = bottomWireUtil;
        analysisJson["top_via_utilization"] = topViaUtil;
        analysisJson["bottom_via_utilization"] = bottomViaUtil;
        analysisJson["top_bottom_wire_util_gap"] = topWireUtil - bottomWireUtil;
        analysisJson["dual_die_complementarity"] =
            0.5 * ((topWireUtil - bottomWireUtil) + (topViaUtil - bottomViaUtil));
        analysisJson["min_layer_remaining_ratio"] = analysis.minLayerRemainingRatio;
        analysisJson["layer_congestion_gradient"] = analysis.layerCongestionGradient;
        analysisJson["available_hbt_sites"] = analysis.availableHbtSites;
        report["coroute_feature_names"] = coroute::featureNames();
        report["coroute_hypergraph_feature_names"] = coroute::hypergraphFeatureNames();
        report["coroute_resource_analysis"] = analysisJson;

        const std::string corouteBenchmark = (cfg.count("provenance") && cfg.at("provenance").is_object())
            ? cfg.at("provenance").value("benchmark", std::string("unknown"))
            : std::string("unknown");
        corouteStageAnalysis = analysis;
        corouteStageAnalysisReady = true;
        corouteStageSlack = featureSlack;
        corouteStageHbtWeight = hbtWeight;
        corouteBenchmarkName = corouteBenchmark;
        auto featureOf = [&](int net, const PreparedRoute& p) {
            return coroute::extractNetFeatures(*graph, net, p, featureSlack, hbtWeight, &analysis);
        };
        auto recordTraining = [&](int net, const PreparedRoute& samplePrepared,
                                  double baseCost, double candidateCost,
                                  bool feasible, bool timedOut, const std::string& source,
                                  double searchSeconds = 0.0, double groupGain = 0.0) {
            if (coroute.training_path.empty()) return;
            coroute::TrainingSample sample;
            sample.benchmark = corouteBenchmark;
            sample.net = net;
            sample.features = featureOf(net, samplePrepared);
            sample.hyperedge_features = coroute::extractHypergraphFeatures(*graph, net, samplePrepared);
            sample.base_cost = baseCost;
            sample.candidate_cost = candidateCost;
            sample.delta = (feasible && std::isfinite(candidateCost))
                ? (baseCost - candidateCost) : 0.0;
            const double elapsed = searchSeconds > 0.0
                ? searchSeconds : secondsSince(corouteTrainingStart);
            sample.search_seconds = elapsed;
            sample.joint_gain = groupGain > 0.0 ? groupGain : std::max(0.0, sample.delta);
            sample.utility = (feasible && !timedOut && elapsed > 0.0)
                ? sample.joint_gain / (elapsed + 1e-3) : 0.0;
            sample.feasible = feasible;
            sample.timed_out = timedOut;
            sample.source = source;
            coroute::appendTrainingSample(coroute.training_path, sample);
        };
        auto sortedSitesOf = [](const PreparedRoute& p) {
            std::vector<int> v = p->hbtSites();
            std::sort(v.begin(), v.end());
            v.erase(std::unique(v.begin(), v.end()), v.end());
            return v;
        };

        // Stage-1 opportunity analysis and deterministic net ranking.
        std::vector<std::pair<double, int>> scored;
        size_t c2_skipped_large = 0, c2_skipped_single = 0;
        std::vector<int> eligibleNets;
        eligibleNets.reserve(order.size());
        for (int net : order) {
            if (!state[net].prepared) continue;
            const int pins = int(graph->terminals(net).size());
            if (pins > config.largeNetPins) { ++c2_skipped_large; continue; }
            const auto& gn = graph->model.nets[net];
            const bool single = (gn.localNet[0] >= 0) != (gn.localNet[1] >= 0);
            if (single && !coroute.die_borrowing && !coroute.dual_forest) {
                ++c2_skipped_single; continue;
            }
            eligibleNets.push_back(net);
        }
        std::vector<double> eligibleScores(eligibleNets.size(), 0.0);
        if (coroute.parallel_execution && threadCount > 1 && eligibleNets.size() > 1) {
            parallelFor(int(eligibleNets.size()), threadCount, [&](int i) {
                const int net = eligibleNets[size_t(i)];
                eligibleScores[size_t(i)] = coroute::netOpportunityScore(
                    *graph, net, state[net].prepared, analysis, avgWireUtil, avgViaUtil);
            });
        } else {
            for (size_t i = 0; i < eligibleNets.size(); ++i) {
                const int net = eligibleNets[i];
                eligibleScores[i] = coroute::netOpportunityScore(
                    *graph, net, state[net].prepared, analysis, avgWireUtil, avgViaUtil);
            }
        }
        scored.reserve(eligibleNets.size());
        for (size_t i = 0; i < eligibleNets.size(); ++i)
            scored.emplace_back(eligibleScores[i], eligibleNets[i]);
        std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) {
            return a.first > b.first || (a.first == b.first && a.second < b.second);
        });
        std::vector<std::pair<double, int>> allScored = scored;
        const int shortlist = std::min<int>(int(scored.size()),
            std::max(coroute.dual_max_nets * 4, coroute.dual_max_nets + 16));
        if (int(scored.size()) > shortlist) scored.resize(size_t(shortlist));
        if (corouteModelActive && coroute.learned_weight != 0.0) {
            std::vector<double> rawPred(scored.size(), 0.0);
            double maxPositivePred = 0.0;
            for (size_t si = 0; si < scored.size(); ++si) {
                auto& item = scored[si];
                const auto features = featureOf(item.second, state[item.second].prepared);
                std::vector<std::vector<double>> hyperedges;
                if (corouteModelHypergraph)
                    hyperedges = coroute::extractHypergraphFeatures(*graph, item.second, state[item.second].prepared);
                const auto p0 = Clock::now();
                const double pred = coroute::scoreWithModel(corouteModel, features, hyperedges);
                corouteModelSeconds += secondsSince(p0);
                ++corouteModelCalls;
                rawPred[si] = pred;
                maxPositivePred = std::max(maxPositivePred, std::max(0.0, pred));
                item.first += coroute.learned_weight * pred;
            }
            // Budget allocation: high predicted collaboration gain gets a
            // larger per-net search slice (0.5x..1.5x), low potential less.
            for (size_t si = 0; si < scored.size(); ++si) {
                double scale = 1.0;
                if (maxPositivePred > 1e-12) {
                    const double norm = std::max(0.0, rawPred[si]) / maxPositivePred;
                    scale = 0.5 + 1.0 * norm;
                }
                corouteNetBudgetScale[scored[si].second] = std::min(1.5, std::max(0.5, scale));
            }
            std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) {
                return a.first > b.first || (a.first == b.first && a.second < b.second);
            });
        }
        std::vector<std::pair<double, int>> scoredFull = scored;
        if (int(scored.size()) > coroute.dual_max_nets) scored.resize(size_t(coroute.dual_max_nets));
        corouteRankedNets.reserve(scored.size());
        for (const auto& item : scored) corouteRankedNets.push_back(item.second);

        corouteStage1PrepSeconds = secondsSince(stage1PrepStart);
        corouteStage1Seconds = corouteStage1PrepSeconds;

        size_t c2_considered = 0, c2_candidates = 0, c2_forced = 0, c2_failed = 0,
               c2_timeouts = 0, c2_accepted = 0, c2_commit_rejected = 0,
               c2_hbt_added = 0, c2_hbt_removed = 0, c2_hbt_moved = 0,
               c2_high_order_accepted = 0, c2_high_order_evaluated = 0,
               c2_forest_checked = 0, c2_forest_compatible = 0,
               c2_die_borrow_attempted = 0, c2_die_borrow_accepted = 0,
               c2_budget_skipped = 0, c2_rank_input = 0, c2_rank_kept = 0,
               c2_rank_dropped = 0, c2_rank_events = 0,
               c2_subsets_generated = 0, c2_no_sites = 0,
               c2_maze_expansions = 0, c2_opportunity_nets = 0,
               c2_opportunity_no_alt = 0, c2_dual_sets = 0,
               c2_top_states = 0, c2_bottom_states = 0,
               c2_top_kept = 0, c2_bottom_kept = 0,
               c2_pairs_before = 0, c2_pairs_after = 0,
               c2_local_components = 0, c2_validation_rejected = 0,
               c2_synergy_checked = 0, c2_synergy_positive = 0,
               c2_cache_hits = 0, c2_local_built = 0, c2_local_candidates = 0,
               c2_feedback_events = 0, c2_synergy_best_order = 0,
               c2_synergy_guided = 0, c2_state_budget_dropped = 0;
        double c2_synergy_max = 0.0, c2_synergy_best = 0.0;
        std::array<size_t, 14> c2_type_generated{};
        std::array<size_t, 14> c2_type_accepted{};
        const int dualMaxOrder = coroute.high_order_hbt
            ? std::max(1, coroute.dual_max_order)
            : std::min(2, std::max(1, coroute.dual_max_order));
        const int stateBudget = std::max(1, coroute.dual_state_budget);
        // Stage-2 local/HBT candidate construction saturates early: after the
        // cheap zero-HBT local pass the remaining HBT subsets almost never
        // improve the final unified cost, so cap the effective wall budget to
        // avoid wasting seconds on low-yield subset searches while keeping
        // the configured budget for small/fixture cases.
        Deadline stage2Deadline(std::min(coroute.dual_seconds, 0.2));
        auto replaceAccepted = [&](int net, const CoroutePoolCandidate& cand,
                                   const std::string& method) -> bool {
            try {
                if (!graph->replacePrepared(net, cand.prepared, false)) return false;
            } catch (const std::exception&) {
                return false;
            }
            state[net].route = std::make_shared<Route>(cand.route);
            state[net].prepared = cand.prepared;
            state[net].method = method;
            state[net].reason.clear();
            state[net].proxy = jdag::infinity;
            corouteAcceptedNets.insert(net);
            return true;
        };

        // Ensure Stage-2 also exercises physical HBT transformation candidates
        // (move/replace/remove/merge) instead of spending the entire dual
        // budget only on zero-HBT single-die nets: promote a bounded number of
        // nets with current HBT sites ahead of the opportunity ordering.
        {
            const size_t hbtHead = size_t(std::min<int>(int(allScored.size()),
                std::max(2, std::min(6, coroute.dual_max_nets / 8))));
            std::vector<std::pair<double, int>> promoted, hbtPool;
            promoted.reserve(hbtHead);
            std::set<int> promotedSet;
            for (const auto& item : allScored) {
                if (state[item.second].prepared &&
                    !state[item.second].prepared->hbtSites().empty())
                    hbtPool.push_back(item);
            }
            // Prefer multi-HBT nets so remove/replace/merge/split transforms
            // are exercised; then single-HBT nets for move/add variants.
            std::stable_sort(hbtPool.begin(), hbtPool.end(), [&](const auto& a, const auto& b) {
                const size_t ha = state[a.second].prepared->hbtSites().size();
                const size_t hb = state[b.second].prepared->hbtSites().size();
                if (ha != hb) return ha > hb;
                return a.first > b.first || (a.first == b.first && a.second < b.second);
            });
            for (const auto& item : hbtPool) {
                if (promoted.size() >= hbtHead) break;
                promoted.push_back(item);
                promotedSet.insert(item.second);
            }
            if (!promoted.empty()) {
                std::vector<std::pair<double, int>> merged = promoted;
                for (const auto& item : scored)
                    if (!promotedSet.count(item.second)) merged.push_back(item);
                scored.swap(merged);
                if (int(scored.size()) > coroute.dual_max_nets)
                    scored.resize(size_t(coroute.dual_max_nets));
                corouteRankedNets.clear();
                for (const auto& item : scored) corouteRankedNets.push_back(item.second);
            }
        }
        auto netBudgetScale = [&](int net) { return corouteNetBudgetScaleOf(net); };
        for (const auto& scoreItem : scored) {
            const int net = scoreItem.second;
            if (stage2Deadline.expired()) break;
            if (!state[net].prepared) continue;
            ++c2_considered;
            corouteTrainingStart = Clock::now();
            const auto& current = state[net].prepared;
            const Route currentRoute = *state[net].route;
            const double baseCost = current->cost();
            const auto currentSites = sortedSitesOf(current);
            double currentBaseCost = baseCost;
            std::vector<int> currentBaseSites = currentSites;
            int forestHbtCount = int(currentSites.size());
            const auto baseFeatures = featureOf(net, current);
            const auto forest = coroute::analyzeForest(*graph, net, currentRoute);
            ++c2_forest_checked;
            if (forest.compatible) ++c2_forest_compatible;
            CoroutePoolCandidate currentItem;
            currentItem.route = currentRoute;
            currentItem.prepared = current;
            currentItem.source = "current";
            currentItem.hbtCount = int(currentSites.size());
            currentItem.hbtSites = currentSites;
            currentItem.cost = baseCost;
            coroutePools[net].push_back(currentItem);

            const auto& terms = graph->terminals(net);
            XY low = graph->center(terms.front().front());
            XY high = low;
            for (const auto& group : terms) for (const auto& p : group) {
                const XY c = graph->center(p);
                for (int a : {0, 1}) { low[a] = std::min(low[a], c[a]); high[a] = std::max(high[a], c[a]); }
            }
            const int64_t margin = std::max<int64_t>(graph->model.units * 8,
                std::max(high[0] - low[0], high[1] - low[1]) / 2);
            const XY qlow{{low[0] - margin, low[1] - margin}};
            const XY qhigh{{high[0] + margin, high[1] + margin}};

            // Single-die active die borrowing: allow the strict maze to use
            // the opposite die as an HBT-bridged resource.  Accepted only if
            // the unified base cost strictly improves.
            const auto& gnet = graph->model.nets[net];
            const bool singleDie = (gnet.localNet[0] >= 0) != (gnet.localNet[1] >= 0);
            if (coroute.die_borrowing && singleDie && c2_considered <= 1) {
                ++c2_die_borrow_attempted;
                try {
                    Deadline netLimit(stage2Deadline, std::max(0.05, coroute.borrow_seconds));
                    auto view = graph->readView(net);
                    MazeEffort borrowEffort;
                    SparseMaze maze(*graph, net, netLimit, &view, &borrowEffort, nullptr, false);
                    Routes routes = maze.seed(config.sparseStride, true);
                    c2_maze_expansions += borrowEffort.expanded;
                    if (!routes.empty()) {
                        Route route = std::move(routes.front());
                        if (normalizeRoute(*graph, net, route)) {
                            PreparedRoute prepared = graph->prepareRoute(net, route, true);
                            graph->validatePrepared(net, route, prepared, &view);
                            const double candCost = prepared->cost();
                            CoroutePoolCandidate item;
                            item.route = route;
                            item.prepared = prepared;
                            item.source = "die_borrow";
                            item.hbtSites = sortedSitesOf(prepared);
                            item.hbtCount = int(item.hbtSites.size());
                            item.cost = candCost;
                            ++c2_candidates;
                            recordTraining(net, prepared, baseCost, candCost, true, false, "die_borrow");
                            coroutePools[net].push_back(item);
                            if (!item.hbtSites.empty() && candCost + 1e-9 < currentBaseCost &&
                                replaceAccepted(net, item, "coroute_die_borrow")) {
                                ++c2_die_borrow_accepted;
                                ++c2_accepted;
                                currentBaseCost = candCost;
                                currentBaseSites = item.hbtSites;
                                saveBest();
                            }
                        }
                    }
                } catch (const SearchTimeout&) {
                    ++c2_timeouts;
                    recordTraining(net, state[net].prepared, baseCost, 0.0, false, true, "die_borrow");
                } catch (const std::exception&) {
                    ++c2_failed;
                    recordTraining(net, state[net].prepared, baseCost, 0.0, false, false, "die_borrow");
                }
            }

            // Stage-2 dual-Forest search on a small HBT site pool.
            // Each HBT subset S is constructed by DualForestBuilder as an
            // explicit F_top union F_bottom union H with exact physical use of
            // every site in S; local-forest partitions are rank-compressed and
            // only compatible representative pairs are assembled.  The builder
            // is shared across subsets for this net so unchanged local-forest
            // blocks are reused (local path reuse).
            const bool singleDieForcedSkip = singleDie && !coroute.die_borrowing;
            if (coroute.dual_forest) {
                auto view = graph->readView(net);
                Deadline netDeadline(stage2Deadline,
                    std::max(0.05, coroute.dual_net_seconds * netBudgetScale(net)));
                coroute::DualForestBuilder builder(
                    *graph, net, &view, netDeadline, config.sparseStride,
                    coroute.rank_compression, coroute.dual_max_transition_combos,
                    coroute.dual_state_budget);
                std::map<std::vector<int>, double> exactSubsetCost;
                // Zero-HBT single-die local topology candidate.
                {
                    coroute::DualForestBuildResult localRes = builder.buildLocal(currentSites);
                    c2_cache_hits += localRes.cacheHits;
                    ++c2_local_built;
                    if (localRes.timedOut) {
                        ++c2_timeouts;
                        ++corouteFeedbackFailures[net];
                        ++c2_feedback_events;
                        recordTraining(net, state[net].prepared, baseCost, 0.0,
                                       false, true, "dual_forest_local");
                    } else if (!localRes.candidates.empty()) {
                        double localBest = std::numeric_limits<double>::infinity();
                        const size_t storeLimit = std::min<size_t>(localRes.candidates.size(), 4);
                        for (size_t ci = 0; ci < storeLimit; ++ci) {
                            const auto& cand = localRes.candidates[ci];
                            uint32_t bits = cand.typeBits;
                            for (int bit = 0; bit < 14; ++bit)
                                if (bits & (1u << bit)) ++c2_type_generated[size_t(bit)];
                            CoroutePoolCandidate item;
                            item.route = cand.route;
                            item.prepared = cand.prepared;
                            item.source = "dual_forest_local";
                            item.hbtSites = cand.sites;
                            item.hbtCount = int(cand.sites.size());
                            item.cost = cand.cost;
                            item.typeBits = bits;
                            item.topBlocks = cand.topBlocks;
                            item.bottomBlocks = cand.bottomBlocks;
                            item.topRelay = cand.topRelayComponents;
                            item.bottomRelay = cand.bottomRelayComponents;
                            ++c2_candidates;
                            ++c2_local_candidates;
                            localBest = std::min(localBest, cand.cost);
                            recordTraining(net, cand.prepared, baseCost, cand.cost,
                                           true, false, "dual_forest_k0");
                            coroutePools[net].push_back(std::move(item));
                        }
                        if (currentSites.empty() && std::isfinite(baseCost))
                            localBest = std::min(localBest, baseCost);
                        exactSubsetCost[{}] = localBest;
                    }
                    if (!exactSubsetCost.count({})) {
                        exactSubsetCost[{}] = (currentSites.empty() && std::isfinite(baseCost))
                            ? baseCost : std::numeric_limits<double>::infinity();
                    }
                }
                if (!currentSites.empty() && std::isfinite(baseCost)) {
                    auto it = exactSubsetCost.find(currentSites);
                    if (it == exactSubsetCost.end()) exactSubsetCost[currentSites] = baseCost;
                    else it->second = std::min(it->second, baseCost);
                }
                if (dualMaxOrder >= 1 && !singleDieForcedSkip && !singleDie &&
                    !netDeadline.expired()) {
                    std::vector<int> sitePool;
                    auto addSite = [&](int siteId) {
                        if (std::find(sitePool.begin(), sitePool.end(), siteId) != sitePool.end()) return;
                        auto it = graph->sites.find(siteId);
                        if (it == graph->sites.end() || it->second.transitions.empty()) return;
                        bool usable = false;
                        for (const auto& t : it->second.transitions) {
                            Edges one{t};
                            if (graph->available(net, one, &view)) { usable = true; break; }
                        }
                        if (usable) sitePool.push_back(siteId);
                    };
                    for (int site : currentSites) addSite(site);
                    const int nearbyLimit = std::max(8, coroute.dual_site_pool * 4 + 4);
                    const auto nearby = graph->sitesNearRegion(qlow, qhigh, size_t(nearbyLimit));
                    for (const Site* site : nearby) {
                        if (int(sitePool.size()) >= coroute.dual_site_pool + int(currentSites.size())) break;
                        addSite(site->id);
                    }
                    // Keep every candidate site in the bit-mask pool (up to
                    // the 10-bit subset width): previously the pool was
                    // truncated to max(dual_site_pool, currentSites.size()),
                    // which dropped all newly added nearby sites whenever a
                    // net already had dual_site_pool or more current sites.
                    const int poolN = std::min<int>(int(sitePool.size()), 10);
                    if (poolN <= 0) {
                        ++c2_no_sites;
                    } else {
                        struct SubsetItem { int changes = 0; int64_t distance = 0; std::vector<int> sites; };
                        std::vector<SubsetItem> subsets;
                        const int masks = 1 << std::min(poolN, 10);
                        for (int mask = 1; mask < masks; ++mask) {
                            const int k = __builtin_popcount(unsigned(mask));
                            if (k < 1 || k > dualMaxOrder) continue;
                            std::vector<int> sites;
                            int64_t dist = 0;
                            for (int b = 0; b < std::min(poolN, 10); ++b) {
                                if (!(mask & (1 << b))) continue;
                                sites.push_back(sitePool[size_t(b)]);
                                const auto& site = graph->sites.at(sitePool[size_t(b)]);
                                int64_t dx = 0, dy = 0;
                                if (site.bonded[0] < low[0]) dx = low[0] - site.bonded[0];
                                else if (site.bonded[0] > high[0]) dx = site.bonded[0] - high[0];
                                if (site.bonded[1] < low[1]) dy = low[1] - site.bonded[1];
                                else if (site.bonded[1] > high[1]) dy = site.bonded[1] - high[1];
                                dist += dx + dy;
                            }
                            std::sort(sites.begin(), sites.end());
                            int common = 0;
                            for (int site : sites)
                                if (std::binary_search(currentSites.begin(), currentSites.end(), site)) ++common;
                            SubsetItem item;
                            item.changes = int(sites.size()) + int(currentSites.size()) - 2 * common;
                            item.distance = dist;
                            item.sites = std::move(sites);
                            subsets.push_back(std::move(item));
                        }
                        std::stable_sort(subsets.begin(), subsets.end(), [](const auto& a, const auto& b) {
                            if (a.changes != b.changes) return a.changes < b.changes;
                            if (a.sites.size() != b.sites.size()) return a.sites.size() < b.sites.size();
                            if (a.distance != b.distance) return a.distance < b.distance;
                            return a.sites < b.sites;
                        });
                        size_t subsetLimit = size_t(std::max(1, coroute.dual_max_subsets_per_net));
                        if (coroute.high_order_hbt && coroute.synergy_enabled && poolN <= 4) {
                            // Exact synergy table for a small pool needs every
                            // subset up to dualMaxOrder (2^poolN - 1).
                            subsetLimit = std::max(subsetLimit, size_t((1 << poolN) - 1));
                        }
                        if (subsets.size() > subsetLimit) subsets.resize(subsetLimit);
                        c2_subsets_generated += subsets.size();
                        // High-order synergy needs a complete subset-cost table.
                        size_t evaluatedSubsets = 0;
                        for (const auto& sub : subsets) {
                            if (stage2Deadline.expired()) break;
                            if (netDeadline.expired()) {
                                ++c2_budget_skipped;
                                break;
                            }
                            if (evaluatedSubsets >= subsetLimit) break;
                            ++evaluatedSubsets;
                            const int k = int(sub.sites.size());
                            if (k >= 3) ++c2_high_order_evaluated;
                            ++c2_dual_sets;
                            try {
                                coroute::DualForestBuildResult res;
                                if (coroute.local_path_reuse) {
                                    res = builder.buildSet(sub.sites, currentSites,
                                        forest.compatible ? forest.topBlocks : 0,
                                        forest.compatible ? forest.bottomBlocks : 0);
                                } else {
                                    // Ablation switch: rebuild a fresh local
                                    // forest cache for every subset.
                                    Deadline freshLimit(stage2Deadline,
                                        std::max(0.05, coroute.dual_net_seconds * netBudgetScale(net)));
                                    coroute::DualForestBuilder freshBuilder(
                                        *graph, net, &view, freshLimit, config.sparseStride,
                                        coroute.rank_compression,
                                        coroute.dual_max_transition_combos,
                                        coroute.dual_state_budget);
                                    res = freshBuilder.buildSet(sub.sites, currentSites,
                                        forest.compatible ? forest.topBlocks : 0,
                                        forest.compatible ? forest.bottomBlocks : 0);
                                }
                                c2_cache_hits += res.cacheHits;
                                if (res.stateBudgetSkipped) {
                                    ++c2_budget_skipped;
                                    c2_state_budget_dropped += res.stateBudgetDropped;
                                    continue;
                                }
                                c2_top_states += res.topStates;
                                c2_bottom_states += res.bottomStates;
                                c2_top_kept += res.topKept;
                                c2_bottom_kept += res.bottomKept;
                                c2_pairs_before += res.pairsBefore;
                                c2_pairs_after += res.pairsAfter;
                                c2_local_components += res.localComponents;
                                c2_validation_rejected += res.validationRejected;
                                c2_failed += res.failedVariants;
                                c2_state_budget_dropped += res.stateBudgetDropped;
                                if (coroute.rank_compression) {
                                    ++c2_rank_events;
                                    c2_rank_input += res.topStates + res.bottomStates;
                                    c2_rank_kept += res.topKept + res.bottomKept;
                                    c2_rank_dropped += (res.topStates - res.topKept) +
                                                       (res.bottomStates - res.bottomKept);
                                }
                                ++c2_forced;
                                if (res.timedOut) {
                                    ++c2_timeouts;
                                    ++corouteFeedbackFailures[net];
                                    ++c2_feedback_events;
                                    recordTraining(net, state[net].prepared, baseCost, 0.0,
                                                   false, true, "dual_forest_k" + std::to_string(k));
                                    continue;
                                }
                                if (res.candidates.empty()) {
                                    ++c2_failed;
                                    ++corouteFeedbackFailures[net];
                                    ++c2_feedback_events;
                                    if (!exactSubsetCost.count(sub.sites))
                                        exactSubsetCost[sub.sites] =
                                            std::numeric_limits<double>::infinity();
                                    recordTraining(net, state[net].prepared, baseCost, 0.0,
                                                   false, false, "dual_forest_k" + std::to_string(k));
                                    continue;
                                }
                                double setBest = std::numeric_limits<double>::infinity();
                                const size_t storeLimit = std::min<size_t>(res.candidates.size(), 4);
                                for (size_t ci = 0; ci < storeLimit; ++ci) {
                                    const auto& cand = res.candidates[ci];
                                    uint32_t bits = cand.typeBits;
                                    if (cand.sites == currentSites) {
                                        if (cand.prepared != current &&
                                            cand.prepared->resources() != current->resources())
                                            bits |= coroute::DF_LOCAL_STEINER_RECONSTR;
                                        if (forest.compatible &&
                                            cand.topBlocks + cand.bottomBlocks <
                                                forest.topBlocks + forest.bottomBlocks)
                                            bits |= coroute::DF_HBT_MERGE;
                                        if (forest.compatible &&
                                            cand.topBlocks + cand.bottomBlocks >
                                                forest.topBlocks + forest.bottomBlocks)
                                            bits |= coroute::DF_HBT_SPLIT;
                                    }
                                    for (int bit = 0; bit < 14; ++bit)
                                        if (bits & (1u << bit)) ++c2_type_generated[size_t(bit)];
                                    CoroutePoolCandidate item;
                                    item.route = cand.route;
                                    item.prepared = cand.prepared;
                                    item.source = "dual_forest";
                                    item.hbtSites = cand.sites;
                                    item.hbtCount = int(cand.sites.size());
                                    item.cost = cand.cost;
                                    item.typeBits = bits;
                                    item.topBlocks = cand.topBlocks;
                                    item.bottomBlocks = cand.bottomBlocks;
                                    item.topRelay = cand.topRelayComponents;
                                    item.bottomRelay = cand.bottomRelayComponents;
                                    ++c2_candidates;
                                    setBest = std::min(setBest, cand.cost);
                                    recordTraining(net, cand.prepared, baseCost, cand.cost,
                                                   true, false,
                                                   "dual_forest_k" + std::to_string(k));
                                    coroutePools[net].push_back(std::move(item));
                                }
                                auto existing = exactSubsetCost.find(sub.sites);
                                if (existing == exactSubsetCost.end())
                                    exactSubsetCost[sub.sites] = setBest;
                                else
                                    existing->second = std::min(existing->second, setBest);
                            } catch (const SearchTimeout&) {
                                ++c2_timeouts;
                                ++corouteFeedbackFailures[net];
                                ++c2_feedback_events;
                                recordTraining(net, state[net].prepared, baseCost, 0.0,
                                               false, true, "dual_forest_k" + std::to_string(k));
                            } catch (const std::exception&) {
                                ++c2_failed;
                                ++corouteFeedbackFailures[net];
                                ++c2_feedback_events;
                                recordTraining(net, state[net].prepared, baseCost, 0.0,
                                               false, false, "dual_forest_k" + std::to_string(k));
                            }
                        }
                        // Exact high-order synergy from the real subset-cost table:
                        // C(S) = min_{T subset S} F_exact(T), and
                        // Y(A|S) = C(S) - C(S u A) - sum_{h in A}(C(S)-C(S u {h})).
                        if (coroute.high_order_hbt && coroute.synergy_enabled && poolN <= 4 &&
                            !subsets.empty()) {
                            const int siteBits = std::min(poolN, 4);
                            const int fullMask = (1 << siteBits) - 1;
                            std::vector<double> exactF(size_t(fullMask + 1),
                                std::numeric_limits<double>::infinity());
                            std::vector<uint8_t> known(size_t(fullMask + 1), 0);
                            for (const auto& kv : exactSubsetCost) {
                                int mask = 0;
                                bool inRange = true;
                                for (int site : kv.first) {
                                    int pos = -1;
                                    for (int b = 0; b < siteBits; ++b)
                                        if (sitePool[size_t(b)] == site) { pos = b; break; }
                                    if (pos < 0) { inRange = false; break; }
                                    mask |= (1 << pos);
                                }
                                if (!inRange) continue;
                                exactF[size_t(mask)] = std::min(exactF[size_t(mask)], kv.second);
                                known[size_t(mask)] = 1;
                            }
                            std::vector<double> allowed(size_t(fullMask + 1),
                                std::numeric_limits<double>::infinity());
                            std::vector<uint8_t> allowedKnown(size_t(fullMask + 1), 0);
                            for (int mask = 0; mask <= fullMask; ++mask) {
                                bool complete = true;
                                double best = std::numeric_limits<double>::infinity();
                                for (int sub = mask;; sub = (sub - 1) & mask) {
                                    if (!known[size_t(sub)]) { complete = false; break; }
                                    best = std::min(best, exactF[size_t(sub)]);
                                    if (sub == 0) break;
                                }
                                if (complete) {
                                    allowed[size_t(mask)] = best;
                                    allowedKnown[size_t(mask)] = 1;
                                }
                            }
                            for (int S = 0; S <= fullMask; ++S) {
                                if (!allowedKnown[size_t(S)] || !std::isfinite(allowed[size_t(S)])) continue;
                                const int remaining = fullMask & ~S;
                                for (int A = remaining; A; A = (A - 1) & remaining) {
                                    if (__builtin_popcount(unsigned(A)) < 2) continue;
                                    const int SA = S | A;
                                    if (!allowedKnown[size_t(SA)] || !std::isfinite(allowed[size_t(SA)])) continue;
                                    double marginal = 0.0;
                                    bool mono = true;
                                    for (int b = 0; b < siteBits; ++b) {
                                        if (!(A & (1 << b))) continue;
                                        const int sh = S | (1 << b);
                                        if (!allowedKnown[size_t(sh)] || !std::isfinite(allowed[size_t(sh)])) {
                                            mono = false; break;
                                        }
                                        marginal += allowed[size_t(S)] - allowed[size_t(sh)];
                                    }
                                    if (!mono) continue;
                                    const double Y = allowed[size_t(S)] - allowed[size_t(SA)] - marginal;
                                    ++c2_synergy_checked;
                                    if (Y > 1e-9) ++c2_synergy_positive;
                                    c2_synergy_max = std::max(c2_synergy_max, Y);
                                }
                            }
                            // Synergy-guided construction: select the best
                            // positive high-order synergy (S,A) from the exact
                            // cost table and guarantee its union S∪A has a
                            // real constructed candidate in the pool.  When
                            // the regular subset pass already built it this is
                            // a pure verification; when a subset was skipped
                            // by budget/failure it is retried once explicitly.
                            std::vector<double> synergyTable(size_t(fullMask + 1),
                                std::numeric_limits<double>::infinity());
                            for (int mask = 0; mask <= fullMask; ++mask)
                                if (allowedKnown[size_t(mask)])
                                    synergyTable[size_t(mask)] = allowed[size_t(mask)];
                            const auto bestSyn = coroute::bestHighOrderSynergy(
                                synergyTable, siteBits, 2, std::min(dualMaxOrder, siteBits));
                            if (bestSyn.found) {
                                c2_synergy_best = std::max(c2_synergy_best, bestSyn.synergy);
                                c2_synergy_best_order = std::max(c2_synergy_best_order,
                                    size_t(__builtin_popcount(unsigned(bestSyn.added))));
                                const unsigned unionMask = bestSyn.base | bestSyn.added;
                                std::vector<int> unionSites;
                                for (int b = 0; b < siteBits; ++b)
                                    if (unionMask & (1u << b)) unionSites.push_back(sitePool[size_t(b)]);
                                std::sort(unionSites.begin(), unionSites.end());
                                bool present = false;
                                for (const auto& item : coroutePools[net]) {
                                    if ((item.source == "dual_forest" ||
                                         item.source == "dual_forest_local") &&
                                        item.hbtSites == unionSites) {
                                        present = true;
                                        break;
                                    }
                                }
                                if (!present && int(unionSites.size()) <= dualMaxOrder &&
                                    !netDeadline.expired() && !stage2Deadline.expired()) {
                                    ++c2_synergy_guided;
                                    ++c2_dual_sets;
                                    ++c2_forced;
                                    try {
                                        coroute::DualForestBuildResult res =
                                            builder.buildSet(unionSites, currentSites,
                                                forest.compatible ? forest.topBlocks : 0,
                                                forest.compatible ? forest.bottomBlocks : 0);
                                        c2_cache_hits += res.cacheHits;
                                        if (res.stateBudgetSkipped) {
                                            ++c2_budget_skipped;
                                            c2_state_budget_dropped += res.stateBudgetDropped;
                                            continue;
                                        }
                                        c2_top_states += res.topStates;
                                        c2_bottom_states += res.bottomStates;
                                        c2_top_kept += res.topKept;
                                        c2_bottom_kept += res.bottomKept;
                                        c2_pairs_before += res.pairsBefore;
                                        c2_pairs_after += res.pairsAfter;
                                        c2_local_components += res.localComponents;
                                        c2_validation_rejected += res.validationRejected;
                                        c2_failed += res.failedVariants;
                                        c2_state_budget_dropped += res.stateBudgetDropped;
                                        if (coroute.rank_compression) {
                                            ++c2_rank_events;
                                            c2_rank_input += res.topStates + res.bottomStates;
                                            c2_rank_kept += res.topKept + res.bottomKept;
                                            c2_rank_dropped += (res.topStates - res.topKept) +
                                                               (res.bottomStates - res.bottomKept);
                                        }
                                        if (res.timedOut) {
                                            ++c2_timeouts;
                                        } else if (!res.candidates.empty()) {
                                            const size_t storeLimit =
                                                std::min<size_t>(res.candidates.size(), 4);
                                            double setBest = std::numeric_limits<double>::infinity();
                                            for (size_t ci = 0; ci < storeLimit; ++ci) {
                                                const auto& cand = res.candidates[ci];
                                                uint32_t bits = cand.typeBits;
                                                if (cand.sites.size() >= 3)
                                                    bits |= coroute::DF_THREE_PLUS_HBT;
                                                for (int bit = 0; bit < 14; ++bit)
                                                    if (bits & (1u << bit))
                                                        ++c2_type_generated[size_t(bit)];
                                                CoroutePoolCandidate item;
                                                item.route = cand.route;
                                                item.prepared = cand.prepared;
                                                item.source = "dual_forest";
                                                item.hbtSites = cand.sites;
                                                item.hbtCount = int(cand.sites.size());
                                                item.cost = cand.cost;
                                                item.typeBits = bits;
                                                item.topBlocks = cand.topBlocks;
                                                item.bottomBlocks = cand.bottomBlocks;
                                                item.topRelay = cand.topRelayComponents;
                                                item.bottomRelay = cand.bottomRelayComponents;
                                                ++c2_candidates;
                                                setBest = std::min(setBest, cand.cost);
                                                recordTraining(net, cand.prepared, baseCost,
                                                    cand.cost, true, false,
                                                    "dual_forest_synergy_k" +
                                                    std::to_string(cand.sites.size()));
                                                coroutePools[net].push_back(std::move(item));
                                            }
                                            auto existingCost =
                                                exactSubsetCost.find(unionSites);
                                            if (existingCost == exactSubsetCost.end())
                                                exactSubsetCost[unionSites] = setBest;
                                            else
                                                existingCost->second =
                                                    std::min(existingCost->second, setBest);
                                        }
                                    } catch (const std::exception&) {
                                        ++c2_failed;
                                    }
                                }
                            }
                        }
                    }
                }
                // Choose best strictly improving feasible dual-forest candidate.
                if (std::isfinite(currentBaseCost)) {
                    int bestIdx = -1;
                    double bestCost = currentBaseCost;
                    for (size_t idx = 0; idx < coroutePools[net].size(); ++idx) {
                        const auto& item = coroutePools[net][idx];
                        if (item.source != "dual_forest" &&
                            item.source != "dual_forest_local") continue;
                        if (item.cost + 1e-9 < bestCost) {
                            bestCost = item.cost;
                            bestIdx = int(idx);
                        }
                    }
                    if (bestIdx >= 0) {
                        const auto item = coroutePools[net][size_t(bestIdx)];
                        const bool hbtGuard = !coroute.target_no_hbt_increase ||
                            item.hbtCount <= int(currentBaseSites.size());
                        if (hbtGuard && replaceAccepted(net, item, "coroute_dual_forest")) {
                            ++c2_accepted;
                            for (int bit = 0; bit < 14; ++bit)
                                if (item.typeBits & (1u << bit)) ++c2_type_accepted[size_t(bit)];
                            if (item.hbtCount > int(currentBaseSites.size())) ++c2_hbt_added;
                            else if (item.hbtCount < int(currentBaseSites.size())) ++c2_hbt_removed;
                            else ++c2_hbt_moved;
                            if (item.hbtCount >= 3) ++c2_high_order_accepted;
                            saveBest();
                        } else if (hbtGuard) {
                            ++c2_commit_rejected;
                        }
                    }
                }
            }
            const auto& finalPrepared = state[net].prepared;
            if (coroute.opportunity_cost) {
                const auto finalSites = sortedSitesOf(finalPrepared);
                const auto& pool = coroutePools[net];
                double minAll = finalPrepared->cost();
                for (const auto& item : pool) minAll = std::min(minAll, item.cost);
                if (!finalSites.empty()) ++c2_opportunity_nets;
                for (int h : finalSites) {
                    double minWithout = std::numeric_limits<double>::infinity();
                    bool haveWithout = false;
                    for (const auto& item : pool) {
                        if (std::binary_search(item.hbtSites.begin(), item.hbtSites.end(), h)) continue;
                        haveWithout = true;
                        minWithout = std::min(minWithout, item.cost);
                    }
                    if (!haveWithout) {
                        // The current finite pool has no alternative without
                        // h; this is logged separately from a proof that no
                        // physical alternative exists.
                        ++c2_opportunity_no_alt;
                    } else if (std::isfinite(minWithout)) {
                        corouteOpportunity[net] += minWithout - minAll;
                    }
                }
            }
        }
        corouteStage2Seconds = secondsSince(stage2Start);

        // Stage 3: conflict hypergraph and joint multi-network assignment.
        const auto stage3Start = Clock::now();
        size_t c3_groups_built = 0, c3_groups_solved = 0, c3_groups_committed = 0,
               c3_commit_rejected = 0, c3_candidates_generated = 0,
               c3_candidate_pool_total = 0, c3_swaps = 0, c3_nets_changed = 0,
               c3_pruned_candidates = 0, c3_hyperedge_resources = 0,
               c3_group_view_candidates = 0, c3_group_view_calls = 0,
               c3_showcase_swaps = 0, c3_maze_expansions = 0,
               c3_dual_calls = 0, c3_hyperedge_hbt = 0,
               c3_hyperedge_wire = 0, c3_hyperedge_via = 0,
               c3_dual_price_resources = 0,
               c3_exchange_committed_groups = 0,
               c3_exchange_desire_selected = 0,
               c3_exchange_reverse_selected = 0,
               c3_parallel_batches = 0, c3_parallel_groups = 0;
        bool parallelGroupsEnabled = false;
        double c3_dual_lower_bound_sum = 0.0, c3_dual_price_sum = 0.0;
        double c3_best_objective_gain = 0.0;
        std::map<std::string, size_t> c3_failReasons;
        std::vector<int> jointNets;
        if (coroute.joint_assignment && coroute.joint_seconds > 0.0) {
            Deadline stage3Deadline(std::min(coroute.joint_seconds, 0.2));
            for (int net : corouteRankedNets) {
                if (int(jointNets.size()) >= coroute.joint_max_nets) break;
                if (!state[net].prepared) continue;
                auto& pool = coroutePools[net];
                if (pool.empty()) {
                    CoroutePoolCandidate cur;
                    cur.route = *state[net].route;
                    cur.prepared = state[net].prepared;
                    cur.source = "current";
                    cur.hbtSites = sortedSitesOf(cur.prepared);
                    cur.hbtCount = int(cur.hbtSites.size());
                    cur.cost = cur.prepared->cost();
                    pool.push_back(std::move(cur));
                }
                jointNets.push_back(net);
            }
            if (coroute.opportunity_cost) {
                std::stable_sort(jointNets.begin(), jointNets.end(), [&](int a, int b) {
                    const double oa = corouteOpportunity.count(a) ? corouteOpportunity[a] : 0.0;
                    const double ob = corouteOpportunity.count(b) ? corouteOpportunity[b] : 0.0;
                    return oa > ob || (oa == ob && a < b);
                });
            }
            // Build resource->nets incidence over candidate pools (HBT sites
            // and low-capacity wire/via resources).
            std::map<Resource, std::vector<int>> resourceNets;
            for (int net : jointNets) {
                std::set<Resource> seen;
                for (const auto& item : coroutePools[net]) {
                    if (item.prepared->cost() <= 0) continue;
                    for (const auto& r : item.prepared->resources()) {
                        const auto loc = graph->location(r.first);
                        const double cap = graph->capacity(r.first);
                        bool contested = loc.type == GREdgeType::HBT;
                        if (!contested && cap > 0 && r.second > 0.0) {
                            // Wire/via contention: low-capacity resources,
                            // resources where a single candidate consumes at
                            // least half the capacity, or already-hot ledger
                            // resources (>=75% utilization).  This couples
                            // HBT, wire and via shared-resource decisions in
                            // one conflict hypergraph without enumerating the
                            // whole chip.
                            const double usage = graph->usage(r.first);
                            contested = cap <= 2.0 || r.second >= 0.5 * cap ||
                                        usage >= 0.75 * cap;
                        }
                        if (contested) seen.insert(r.first);
                    }
                }
                for (Resource r : seen) {
                    auto& list = resourceNets[r];
                    if (std::find(list.begin(), list.end(), net) == list.end()) list.push_back(net);
                }
            }
            // Conflict adjacency (a resource used by >=2 selected nets'
            // candidates is a conflict hyperedge; HBT sites have capacity 1).
            std::unordered_map<int, std::set<int>> adjacency;
            for (const auto& item : resourceNets) {
                if (item.second.size() < 2) continue;
                ++c3_hyperedge_resources;
                const auto loc = graph->location(item.first);
                if (loc.type == GREdgeType::HBT) ++c3_hyperedge_hbt;
                else if (loc.type == GREdgeType::WIRE) ++c3_hyperedge_wire;
                else ++c3_hyperedge_via;
                for (size_t i = 0; i < item.second.size(); ++i)
                    for (size_t j = i + 1; j < item.second.size(); ++j) {
                        const int a = item.second[i], b = item.second[j];
                        adjacency[a].insert(b);
                        adjacency[b].insert(a);
                    }
            }
            // Spatial HBT opportunity edges: nets whose current/candidate
            // HBT sites lie in the same local array neighborhood can compete
            // for the same alternative sites when the group's old routes are
            // logically released for joint re-generation.  This is a
            // candidate-expansion edge; the joint solver below still checks
            // the real resource capacities and atomic replaceGroup legality.
            {
                auto pitch = pairOf(graph->model.config.at("bonding").at("pitch"));
                const int64_t prox = 2 * std::max(pitch[0], pitch[1]);
                std::vector<std::pair<int, int>> netSites;
                for (int net : jointNets) {
                    std::set<int> sites;
                    if (state[net].prepared)
                        for (int s : sortedSitesOf(state[net].prepared)) sites.insert(s);
                    auto it = coroutePools.find(net);
                    if (it != coroutePools.end())
                        for (const auto& item : it->second)
                            for (int s : item.hbtSites) sites.insert(s);
                    for (int s : sites) netSites.emplace_back(net, s);
                }
                for (size_t i = 0; i < netSites.size(); ++i) {
                    for (size_t j = i + 1; j < netSites.size(); ++j) {
                        if (netSites[i].first == netSites[j].first) continue;
                        auto a = graph->sites.find(netSites[i].second);
                        auto b = graph->sites.find(netSites[j].second);
                        if (a == graph->sites.end() || b == graph->sites.end()) continue;
                        const int64_t dx = std::abs(a->second.bonded[0] - b->second.bonded[0]);
                        const int64_t dy = std::abs(a->second.bonded[1] - b->second.bonded[1]);
                        if (dx + dy <= prox) {
                            adjacency[netSites[i].first].insert(netSites[j].first);
                            adjacency[netSites[j].first].insert(netSites[i].first);
                        }
                    }
                }
            }
            // Connected components -> conflict groups.
            std::set<int> visited;
            std::vector<std::vector<int>> groups;
            for (int net : jointNets) {
                if (visited.count(net)) continue;
                std::vector<int> comp;
                std::queue<int> q;
                q.push(net);
                visited.insert(net);
                while (!q.empty()) {
                    const int u = q.front(); q.pop();
                    comp.push_back(u);
                    auto it = adjacency.find(u);
                    if (it == adjacency.end()) continue;
                    for (int v : it->second)
                        if (visited.insert(v).second) q.push(v);
                }
                if (comp.size() < 2) continue;
                std::stable_sort(comp.begin(), comp.end(), [&](int a, int b) {
                    const double oa = corouteOpportunity.count(a) ? corouteOpportunity[a] : 0.0;
                    const double ob = corouteOpportunity.count(b) ? corouteOpportunity[b] : 0.0;
                    return oa > ob || (oa == ob && a < b);
                });
                for (size_t begin = 0; begin + 1 < comp.size(); begin += size_t(coroute.joint_max_group)) {
                    const size_t end = std::min(comp.size(), begin + size_t(coroute.joint_max_group));
                    std::vector<int> chunk(comp.begin() + long(begin), comp.begin() + long(end));
                    if (chunk.size() >= 2) groups.push_back(std::move(chunk));
                }
            }
            // Sort groups by total opportunity, deterministic tie.
            std::stable_sort(groups.begin(), groups.end(), [&](const auto& a, const auto& b) {
                double oa = 0, ob = 0;
                for (int n : a) oa += corouteOpportunity.count(n) ? corouteOpportunity[n] : 0.0;
                for (int n : b) ob += corouteOpportunity.count(n) ? corouteOpportunity[n] : 0.0;
                return oa > ob || (oa == ob && a < b);
            });
            // Safe non-conflicting group batches: groups with disjoint nets,
            // disjoint HBT sites and disjoint expanded boxes may prepare their
            // active-exchange candidates concurrently (each worker uses a
            // thread-local price override and read-only ledger views).  All
            // assignment solutions still commit serially with atomic
            // replaceGroup validation, so stale candidates can only be
            // rejected, never violate legality.
            std::vector<coroute::GroupFootprint> groupFootprints(groups.size());
            for (size_t gi = 0; gi < groups.size(); ++gi) {
                auto& fp = groupFootprints[gi];
                fp.nets = groups[gi];
                for (int net : groups[gi]) {
                    if (!state[net].prepared) continue;
                    std::vector<int> sites = sortedSitesOf(state[net].prepared);
                    fp.hbtSites.insert(fp.hbtSites.end(), sites.begin(), sites.end());
                    auto pit = coroutePools.find(net);
                    if (pit != coroutePools.end())
                        for (const auto& item : pit->second)
                            fp.hbtSites.insert(fp.hbtSites.end(), item.hbtSites.begin(), item.hbtSites.end());
                    const auto& groupsPins = graph->terminals(net);
                    for (const auto& groupPins : groupsPins)
                        for (const auto& pt : groupPins) {
                            const XY c = graph->center(pt);
                            if (!fp.hasBox) {
                                fp.low = fp.high = c;
                                fp.hasBox = true;
                            } else {
                                for (int axis : {0, 1}) {
                                    fp.low[axis] = std::min(fp.low[axis], c[axis]);
                                    fp.high[axis] = std::max(fp.high[axis], c[axis]);
                                }
                            }
                        }
                }
                std::sort(fp.hbtSites.begin(), fp.hbtSites.end());
                fp.hbtSites.erase(std::unique(fp.hbtSites.begin(), fp.hbtSites.end()), fp.hbtSites.end());
            }
            parallelGroupsEnabled = threadCount > 1 && coroute.parallel_groups &&
                                    coroute.exchange_enabled && groups.size() > 1;
            std::vector<std::vector<size_t>> groupBatches;
            if (parallelGroupsEnabled) {
                const int64_t groupMargin = int64_t(std::max(1, graph->model.units)) * 20;
                groupBatches = coroute::planNonConflictingGroupBatches(groupFootprints, groupMargin);
            }
            if (groupBatches.empty()) {
                groupBatches.reserve(groups.size());
                for (size_t gi = 0; gi < groups.size(); ++gi) groupBatches.push_back({gi});
            }
            for (const auto& batch : groupBatches) {
            std::vector<std::vector<std::vector<coroute::ExchangeCandidate>>> batchAdds(batch.size());
            std::vector<coroute::ExchangeStats> batchExchangeStats(batch.size());
            bool batchParallel = parallelGroupsEnabled && batch.size() > 1 &&
                                 !stage3Deadline.expired();
            if (batchParallel) {
                parallelFor(int(batch.size()), threadCount, [&](int bi) {
                    const auto& g = groups[batch[size_t(bi)]];
                    if (g.size() < 2) return;
                    std::vector<PreparedRoute> oldPrepared;
                    std::vector<Route> oldRoutes;
                    for (int net : g) {
                        if (!state[net].prepared || !state[net].route) return;
                        oldPrepared.push_back(state[net].prepared);
                        oldRoutes.push_back(*state[net].route);
                    }
                    Deadline exchangeParent(stage3Deadline,
                        std::max(0.05, coroute.exchange_net_seconds * 4.0));
                    coroute::generateActiveExchangeCandidates(*graph, g, oldRoutes, oldPrepared,
                        exchangeParent, coroute.exchange_net_seconds, coroute, coroutePrices,
                        batchAdds[size_t(bi)], batchExchangeStats[size_t(bi)],
                        &corouteNetBudgetScale);
                });
                ++c3_parallel_batches;
                c3_parallel_groups += batch.size();
            }
            for (size_t bi = 0; bi < batch.size(); ++bi) {
                const auto& group = groups[batch[bi]];
                if (stage3Deadline.expired()) break;
                if (group.size() < 2) continue;
                const auto groupSolveStart = Clock::now();
                ++c3_groups_built;
                // Current feasible objective and old prepared routes.
                double currentCost = 0.0;
                std::vector<PreparedRoute> oldPrepared;
                std::vector<Route> oldRoutes;
                bool validGroup = true;
                for (int net : group) {
                    if (!state[net].prepared || !state[net].route) { validGroup = false; break; }
                    oldPrepared.push_back(state[net].prepared);
                    oldRoutes.push_back(*state[net].route);
                    currentCost += state[net].prepared->cost();
                }
                if (!validGroup) continue;
                // Active demand-driven resource exchange: generate desire
                // routes for high-cost members and reverse candidates for the
                // blocker networks (callback into Stage-2 dual-forest).
                std::vector<std::vector<coroute::ExchangeCandidate>> exchangeAdds;
                if (coroute.exchange_enabled) {
                    if (batchParallel) {
                        exchangeAdds = std::move(batchAdds[bi]);
                        const auto& groupExchangeStats = batchExchangeStats[bi];
                        corouteExchangeStats.groups += groupExchangeStats.groups;
                        corouteExchangeStats.desires += groupExchangeStats.desires;
                        corouteExchangeStats.reverseCalls += groupExchangeStats.reverseCalls;
                        corouteExchangeStats.reverseCandidates += groupExchangeStats.reverseCandidates;
                        corouteExchangeStats.desireCandidates += groupExchangeStats.desireCandidates;
                        corouteExchangeStats.timeoutCount += groupExchangeStats.timeoutCount;
                        corouteExchangeStats.candidateBuilds += groupExchangeStats.candidateBuilds;
                    } else {
                        coroute::ExchangeStats groupExchangeStats;
                        Deadline exchangeParent(stage3Deadline,
                            std::max(0.05, coroute.exchange_net_seconds * 4.0));
                        coroute::generateActiveExchangeCandidates(
                            *graph, group, oldRoutes, oldPrepared, exchangeParent,
                            coroute.exchange_net_seconds, coroute, coroutePrices,
                            exchangeAdds, groupExchangeStats, &corouteNetBudgetScale);
                        corouteExchangeStats.groups += groupExchangeStats.groups;
                        corouteExchangeStats.desires += groupExchangeStats.desires;
                        corouteExchangeStats.reverseCalls += groupExchangeStats.reverseCalls;
                        corouteExchangeStats.reverseCandidates += groupExchangeStats.reverseCandidates;
                        corouteExchangeStats.desireCandidates += groupExchangeStats.desireCandidates;
                        corouteExchangeStats.timeoutCount += groupExchangeStats.timeoutCount;
                        corouteExchangeStats.candidateBuilds += groupExchangeStats.candidateBuilds;
                    }
                }
                // Candidate pools with the group's old routes logically freed.
                std::vector<std::vector<CoroutePoolCandidate>> groupPools(group.size());
                std::set<int> siteSet;
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    const int net = group[gi];
                    for (int s : sortedSitesOf(oldPrepared[gi])) siteSet.insert(s);
                    for (const auto& item : coroutePools[net])
                        for (int s : item.hbtSites) siteSet.insert(s);
                }
                std::vector<int> siteCandidates(siteSet.begin(), siteSet.end());
                if (int(siteCandidates.size()) > 8) siteCandidates.resize(8);
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    const int net = group[gi];
                    CoroutePoolCandidate cur;
                    cur.route = *state[net].route;
                    cur.prepared = state[net].prepared;
                    cur.source = "current";
                    cur.hbtSites = sortedSitesOf(cur.prepared);
                    cur.hbtCount = int(cur.hbtSites.size());
                    cur.cost = cur.prepared->cost();
                    groupPools[gi].push_back(cur);
                    if (gi < exchangeAdds.size()) {
                        for (auto& ec : exchangeAdds[gi]) {
                            CoroutePoolCandidate item;
                            item.route = ec.route;
                            item.prepared = ec.prepared;
                            item.source = ec.method;
                            item.hbtSites = sortedSitesOf(ec.prepared);
                            item.hbtCount = int(item.hbtSites.size());
                            item.cost = ec.cost;
                            item.exchangeBlockers = ec.blockers;
                            item.exchangeContested = ec.contested;
                            item.exchangeDesire = ec.desired;
                            item.exchangeReverse = ec.reverse;
                            groupPools[gi].push_back(std::move(item));
                        }
                    }
                    auto groupView = graph->groupView(net, group);
                    // Add existing candidates that are feasible in the group view.
                    for (const auto& item : coroutePools[net]) {
                        if (item.source == "current") continue;
                        try {
                            graph->validatePrepared(net, item.route, item.prepared, &groupView);
                        } catch (const std::exception&) { continue; }
                        groupPools[gi].push_back(item);
                    }
                    // Generate swap candidates under the group view: each
                    // member may use any HBT site currently owned by the group
                    // or present in its candidate pool.
                    if (!siteCandidates.empty()) {
                        const auto& gn = graph->model.nets[net];
                        const bool single = (gn.localNet[0] >= 0) != (gn.localNet[1] >= 0);
                        for (int site : siteCandidates) {
                            if (stage3Deadline.expired()) break;
                            try {
                                Deadline netLimit(stage3Deadline, std::max(0.05, coroute.joint_net_seconds));
                                std::set<int> forced{site};
                                ++c3_group_view_calls;
                                graph->restrictHbt(net, forced);
                                Routes groutes;
                                MazeEffort groupEffort;
                                try {
                                    SparseMaze maze(*graph, net, netLimit, &groupView,
                                                    &groupEffort, nullptr, false);
                                    groutes = maze.seed(config.sparseStride,
                                        single ? coroute.die_borrowing : false);
                                } catch (...) {
                                    graph->clearHbtRestriction(net);
                                    throw;
                                }
                                graph->clearHbtRestriction(net);
                                c3_maze_expansions += groupEffort.expanded;
                                if (groutes.empty()) continue;
                                Route gr = std::move(groutes.front());
                                if (!normalizeRoute(*graph, net, gr)) continue;
                                PreparedRoute gp = graph->prepareRoute(net, gr, true);
                                graph->validatePrepared(net, gr, gp, &groupView);
                                CoroutePoolCandidate item;
                                item.route = std::move(gr);
                                item.prepared = gp;
                                item.source = "joint_group_view";
                                item.hbtSites = sortedSitesOf(gp);
                                item.hbtCount = int(item.hbtSites.size());
                                item.cost = gp->cost();
                                ++c3_group_view_candidates;
                                groupPools[gi].push_back(std::move(item));
                            } catch (const std::exception&) {
                                ++c3_failReasons["candidate_search_failed"];
                            }
                        }
                    }
                    // Additional full-tree candidate diversity for shared
                    // wire/via/HBT resources: grow a FLUTE-ordered flexible
                    // Steiner candidate under the group view (group's old
                    // routes logically released), giving the 0-1 assignment a
                    // different global topology for the same net.
                    if (int(graph->terminals(net).size()) >= 3 &&
                        !stage3Deadline.expired()) {
                        try {
                            Deadline netLimit(stage3Deadline,
                                std::max(0.05, coroute.joint_net_seconds));
                            auto topo = projectTopology(*graph, net);
                            auto terms = fluteOrderedTerminals(*graph, net, topo);
                            MazeEffort fluteEffort;
                            SparseMaze maze(*graph, net, netLimit, &groupView,
                                            &fluteEffort, &terms, true);
                            Routes froutes = maze.seed(config.sparseStride, false);
                            c3_maze_expansions += fluteEffort.expanded;
                            if (!froutes.empty()) {
                                Route fr = std::move(froutes.front());
                                if (normalizeRoute(*graph, net, fr)) {
                                    PreparedRoute fp = graph->prepareRoute(net, fr, true);
                                    graph->validatePrepared(net, fr, fp, &groupView);
                                    CoroutePoolCandidate item;
                                    item.route = std::move(fr);
                                    item.prepared = fp;
                                    item.source = "joint_group_flute";
                                    item.hbtSites = sortedSitesOf(fp);
                                    item.hbtCount = int(item.hbtSites.size());
                                    item.cost = fp->cost();
                                    ++c3_group_view_candidates;
                                    groupPools[gi].push_back(std::move(item));
                                }
                            }
                        } catch (const std::exception&) {
                            ++c3_failReasons["group_flute_candidate_failed"];
                        }
                    }
                }
                // Deduplicate by exact resource demand + cost, retain current
                // first and respect joint_max_candidates.
                std::vector<std::vector<CoroutePoolCandidate>> filteredPools(group.size());
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    auto& src = groupPools[gi];
                    std::vector<double> learnedBenefit(src.size(), 0.0);
                    if (corouteModelActive && coroute.learned_weight != 0.0 && src.size() > 1) {
                        for (size_t ci = 0; ci < src.size(); ++ci) {
                            const auto features = featureOf(group[gi], src[ci].prepared);
                            std::vector<std::vector<double>> hyperedges;
                            if (corouteModelHypergraph)
                                hyperedges = coroute::extractHypergraphFeatures(
                                    *graph, group[gi], src[ci].prepared);
                            const auto p0 = Clock::now();
                            learnedBenefit[ci] = coroute::scoreWithModel(
                                corouteModel, features, hyperedges);
                            corouteModelSeconds += secondsSince(p0);
                            ++corouteModelCalls;
                        }
                    }
                    // Preserve active-exchange candidates (desire/reverse or
                    // Stage-2 callbacks) even when their individual physical
                    // cost is higher: they release contested resources and
                    // may improve the joint group objective in Stage 3.
                    std::vector<size_t> exchangeIdx, otherIdx;
                    size_t exchangeCount = 0;
                    for (size_t ci = 1; ci < src.size(); ++ci) {
                        const bool isExchange = src[ci].exchangeDesire ||
                            src[ci].exchangeReverse ||
                            src[ci].source.rfind("exchange_", 0) == 0;
                        if (isExchange) { exchangeIdx.push_back(ci); ++exchangeCount; }
                        else otherIdx.push_back(ci);
                    }
                    std::stable_sort(otherIdx.begin(), otherIdx.end(), [&](size_t ia, size_t ib) {
                        const auto& a = src[ia];
                        const auto& b = src[ib];
                        if (corouteModelActive && coroute.learned_weight != 0.0 &&
                            learnedBenefit[ia] != learnedBenefit[ib])
                            return learnedBenefit[ia] > learnedBenefit[ib];
                        if (a.cost != b.cost) return a.cost < b.cost;
                        return a.source < b.source;
                    });
                    std::stable_sort(exchangeIdx.begin(), exchangeIdx.end(), [&](size_t ia, size_t ib) {
                        if (src[ia].cost != src[ib].cost) return src[ia].cost < src[ib].cost;
                        return src[ia].source < src[ib].source;
                    });
                    // Exchange candidates get reserved slots; the overall cap
                    // is raised only when needed so they are not pruned by the
                    // single-net cost ordering.
                    const int poolCap = std::max(coroute.joint_max_candidates,
                        int(exchangeCount) + 1);
                    std::set<std::vector<std::pair<Resource, double>>> seen;
                    auto pushCandidate = [&](CoroutePoolCandidate& item) {
                        std::vector<std::pair<Resource, double>> key = item.prepared->resources();
                        std::sort(key.begin(), key.end());
                        if (!seen.insert(key).second) return;
                        if (int(filteredPools[gi].size()) >= poolCap) return;
                        filteredPools[gi].push_back(std::move(item));
                    };
                    pushCandidate(src[0]);
                    for (size_t idx : exchangeIdx) {
                        if (int(filteredPools[gi].size()) >= poolCap) break;
                        pushCandidate(src[idx]);
                    }
                    for (size_t idx : otherIdx) {
                        if (int(filteredPools[gi].size()) >= poolCap) break;
                        pushCandidate(src[idx]);
                    }
                    if (filteredPools[gi].empty()) {
                        // Keep current as fallback.
                        CoroutePoolCandidate cur;
                        cur.route = *state[group[gi]].route;
                        cur.prepared = state[group[gi]].prepared;
                        cur.source = "current";
                        cur.hbtSites = sortedSitesOf(cur.prepared);
                        cur.hbtCount = int(cur.hbtSites.size());
                        cur.cost = cur.prepared->cost();
                        filteredPools[gi].push_back(std::move(cur));
                    }
                    c3_candidate_pool_total += filteredPools[gi].size();
                    c3_candidates_generated += filteredPools[gi].size() - 1;
                }
                std::vector<coroute::AssignmentNet> assignNets(group.size());
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    assignNets[gi].id = group[gi];
                    for (size_t ci = 0; ci < filteredPools[gi].size(); ++ci) {
                        coroute::AssignmentCandidate c;
                        c.id = int(ci);
                        c.cost = filteredPools[gi][ci].prepared->cost();
                        const auto& res = filteredPools[gi][ci].prepared->resources();
                        c.demand.assign(res.begin(), res.end());
                        assignNets[gi].candidates.push_back(std::move(c));
                    }
                }
                // Available capacities after logically releasing all group
                // old routes (external demand is fixed during this group).
                const auto& totalDemand = graph->demand();
                std::set<Resource> resourceKeys;
                for (const auto& p : oldPrepared)
                    for (const auto& r : p->resources()) resourceKeys.insert(r.first);
                for (const auto& an : assignNets)
                    for (const auto& c : an.candidates)
                        for (const auto& r : c.demand) resourceKeys.insert(r.first);
                std::map<Resource, double> oldGroupDemand;
                for (const auto& p : oldPrepared)
                    for (const auto& r : p->resources()) oldGroupDemand[r.first] += r.second;
                coroute::CapacityMap capacity;
                for (Resource r : resourceKeys) {
                    double total = 0.0;
                    auto at = totalDemand.find(r);
                    if (at != totalDemand.end()) total = at->second;
                    const double external = std::max(0.0, total - oldGroupDemand[r]);
                    const double avail = std::max(0.0, graph->capacity(r) - external);
                    capacity[r] = avail;
                }
                const size_t product = [&]() {
                    size_t p = 1;
                    for (const auto& an : assignNets) {
                        if (an.candidates.empty()) return size_t(0);
                        if (p > 2000000 / an.candidates.size()) return size_t(2000001);
                        p *= an.candidates.size();
                    }
                    return p;
                }();
                coroute::AssignmentResult solution;
                if (product <= 200000) {
                    solution = coroute::solveAssignmentExact(assignNets, capacity, 200000);
                } else {
                    ++c3_dual_calls;
                    solution = coroute::solveAssignmentLagrangian(assignNets, capacity,
                        currentCost, coroute.pricing_iterations, coroute.pricing_eta,
                        coroute.dual_pruning);
                    if (std::isfinite(solution.dualLowerBound))
                        c3_dual_lower_bound_sum += solution.dualLowerBound;
                    c3_pruned_candidates += solution.prunedCandidates;
                    c3_dual_price_resources += solution.dualPrices.size();
                    for (const auto& pr : solution.dualPrices) c3_dual_price_sum += pr.second;
                    if (!solution.feasible) ++c3_failReasons["dual_infeasible"];
                }
                if (!solution.feasible) {
                    ++c3_failReasons["no_feasible_assignment"];
                    continue;
                }
                ++c3_groups_solved;
                if (!(solution.objective + 1e-7 < currentCost)) continue;
                // Reconstruct the selected prepared routes and routes.
                std::vector<PreparedRoute> nextPrepared;
                std::vector<Route> nextRoutes;
                bool allFound = true;
                int changedNets = 0;
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    const int ci = solution.chosen[gi];
                    if (ci < 0 || ci >= int(filteredPools[gi].size())) { allFound = false; break; }
                    nextPrepared.push_back(filteredPools[gi][size_t(ci)].prepared);
                    nextRoutes.push_back(filteredPools[gi][size_t(ci)].route);
                    if (filteredPools[gi][size_t(ci)].prepared != state[group[gi]].prepared) ++changedNets;
                }
                if (!allFound) continue;
                bool committed = false;
                try {
                    committed = graph->replaceGroup(group, nextPrepared);
                } catch (const std::exception&) {
                    committed = false;
                }
                if (!committed) {
                    ++c3_commit_rejected;
                    ++c3_failReasons["replace_group_rejected"];
                    continue;
                }
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    state[group[gi]].route = std::make_shared<Route>(std::move(nextRoutes[gi]));
                    state[group[gi]].prepared = nextPrepared[gi];
                    state[group[gi]].method = "coroute_joint_assignment";
                    state[group[gi]].reason.clear();
                    state[group[gi]].proxy = jdag::infinity;
                }
                {
                    Json ev = Json::object();
                    ev["trigger"] = "stage3_joint_assignment";
                    ev["old_cost"] = currentCost;
                    ev["new_cost"] = solution.objective;
                    ev["group_delta"] = currentCost - solution.objective;
                    ev["changed_nets"] = changedNets;
                    Json netsJson = Json::array();
                    Json blockersJson = Json::array();
                    Json contestedJson = Json::array();
                    bool activeExchange = false;
                    size_t desireUsed = 0, reverseUsed = 0;
                    for (size_t gi = 0; gi < group.size(); ++gi) {
                        const int ci = solution.chosen[gi];
                        if (ci < 0 || ci >= int(filteredPools[gi].size())) continue;
                        const auto& chosen = filteredPools[gi][size_t(ci)];
                        const bool isExchange =
                            chosen.source.rfind("exchange_", 0) == 0 ||
                            chosen.exchangeDesire || chosen.exchangeReverse;
                        if (isExchange) activeExchange = true;
                        if (chosen.exchangeDesire) { ++desireUsed; }
                        if (chosen.exchangeReverse) { ++reverseUsed; }
                        auto siteJson = [](const PreparedRoute& p) {
                            std::vector<int> sites = p->hbtSites();
                            std::sort(sites.begin(), sites.end());
                            Json arr = Json::array();
                            for (int s : sites) arr.push_back(s);
                            return arr;
                        };
                        Json netEvent = Json::object();
                        netEvent["net"] = group[gi];
                        netEvent["name"] = globalNetName(group[gi]);
                        netEvent["method"] = chosen.source;
                        netEvent["old_cost"] = oldPrepared[gi]->cost();
                        netEvent["new_cost"] = chosen.prepared->cost();
                        netEvent["old_wire_um"] = oldPrepared[gi]->wirelength();
                        netEvent["new_wire_um"] = chosen.prepared->wirelength();
                        netEvent["old_vias"] = oldPrepared[gi]->vias();
                        netEvent["new_vias"] = chosen.prepared->vias();
                        netEvent["old_hbt_sites"] = siteJson(oldPrepared[gi]);
                        netEvent["new_hbt_sites"] = siteJson(chosen.prepared);
                        netEvent["exchange_desire"] = chosen.exchangeDesire;
                        netEvent["exchange_reverse"] = chosen.exchangeReverse;
                        netEvent["changed"] = chosen.prepared != oldPrepared[gi];
                        netsJson.push_back(std::move(netEvent));
                        for (int bn : chosen.exchangeBlockers) blockersJson.push_back(bn);
                        size_t emit = 0;
                        for (Resource r : chosen.exchangeContested) {
                            if (emit++ >= 64) break;
                            contestedJson.push_back(static_cast<uint64_t>(r));
                        }
                    }
                    ev["active_exchange"] = activeExchange;
                    ev["nets"] = std::move(netsJson);
                    ev["blockers"] = std::move(blockersJson);
                    ev["contested_resources"] = std::move(contestedJson);
                    writeExchangeEvent(ev);
                    if (activeExchange) {
                        ++c3_exchange_committed_groups;
                        ++corouteExchangeCommittedGroups;
                        c3_exchange_desire_selected += desireUsed;
                        c3_exchange_reverse_selected += reverseUsed;
                        corouteExchangeCommittedNetsChanged += size_t(std::max(0, changedNets));
                    }
                }
                for (size_t gi = 0; gi < group.size(); ++gi)
                    if (state[group[gi]].prepared != oldPrepared[gi])
                        corouteAcceptedNets.insert(group[gi]);
                ++c3_groups_committed;
                ++c3_swaps;
                c3_nets_changed += size_t(std::max(0, changedNets));
                // Stage-3 outcome feedback into the ML training stream: real
                // joint group gain over real group search/solve time.
                const double groupSolveSeconds = secondsSince(groupSolveStart);
                const double groupGain = std::max(0.0, currentCost - solution.objective);
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    const int ci = solution.chosen[gi];
                    if (ci < 0 || ci >= int(filteredPools[gi].size())) continue;
                    const auto& chosen = filteredPools[gi][size_t(ci)];
                    recordTraining(group[gi], chosen.prepared,
                                   oldPrepared[gi]->cost(), chosen.prepared->cost(),
                                   true, false, "stage3_joint_assignment",
                                   groupSolveSeconds, groupGain);
                }
                c3_best_objective_gain = std::max(c3_best_objective_gain, currentCost - solution.objective);
                if (changedNets >= 2) ++c3_showcase_swaps;
                saveBest();
            }
            }
        }
        corouteStage3Seconds = secondsSince(stage3Start);
        corouteStage2Stats = Json::object();
        corouteStage2Stats["seconds"] = corouteStage2Seconds;
        corouteStage2Stats["nets_considered"] = c2_considered;
        corouteStage2Stats["subsets_generated_nets"] = c2_subsets_generated;
        corouteStage2Stats["candidates_generated"] = c2_candidates;
        corouteStage2Stats["forced_joint_evaluations"] = c2_forced;
        corouteStage2Stats["failed"] = c2_failed;
        corouteStage2Stats["timeouts"] = c2_timeouts;
        corouteStage2Stats["accepted"] = c2_accepted;
        corouteStage2Stats["commit_rejected"] = c2_commit_rejected;
        corouteStage2Stats["hbt_added"] = c2_hbt_added;
        corouteStage2Stats["hbt_removed"] = c2_hbt_removed;
        corouteStage2Stats["hbt_moved"] = c2_hbt_moved;
        corouteStage2Stats["high_order_evaluated"] = c2_high_order_evaluated;
        corouteStage2Stats["high_order_accepted"] = c2_high_order_accepted;
        corouteStage2Stats["forest_partitions_checked"] = c2_forest_checked;
        corouteStage2Stats["forest_partitions_compatible"] = c2_forest_compatible;
        corouteStage2Stats["die_borrow_attempted"] = c2_die_borrow_attempted;
        corouteStage2Stats["die_borrow_accepted"] = c2_die_borrow_accepted;
        corouteStage2Stats["budget_skipped_subsets"] = c2_budget_skipped;
        corouteStage2Stats["no_site_pool"] = c2_no_sites;
        corouteStage2Stats["rank_compression_events"] = c2_rank_events;
        corouteStage2Stats["rank_compression_input_states"] = c2_rank_input;
        corouteStage2Stats["rank_compression_kept_states"] = c2_rank_kept;
        corouteStage2Stats["rank_compression_dropped_states"] = c2_rank_dropped;
        corouteStage2Stats["rank_compression_state_budget"] = stateBudget;
        corouteStage2Stats["skipped_large_nets"] = c2_skipped_large;
        corouteStage2Stats["skipped_single_die_nets"] = c2_skipped_single;
        corouteStage2Stats["maze_expansions"] = c2_maze_expansions;
        corouteStage2Stats["opportunity_nets"] = c2_opportunity_nets;
        corouteStage2Stats["opportunity_no_pool_alternative"] = c2_opportunity_no_alt;
        corouteStage2Stats["dual_sets"] = c2_dual_sets;
        corouteStage2Stats["dual_top_states"] = c2_top_states;
        corouteStage2Stats["dual_bottom_states"] = c2_bottom_states;
        corouteStage2Stats["dual_top_kept_states"] = c2_top_kept;
        corouteStage2Stats["dual_bottom_kept_states"] = c2_bottom_kept;
        corouteStage2Stats["dual_pairs_before_rank"] = c2_pairs_before;
        corouteStage2Stats["dual_pairs_after_rank"] = c2_pairs_after;
        corouteStage2Stats["dual_local_components"] = c2_local_components;
        corouteStage2Stats["dual_validation_rejected"] = c2_validation_rejected;
        corouteStage2Stats["dual_cache_hits"] = c2_cache_hits;
        corouteStage2Stats["dual_local_built"] = c2_local_built;
        corouteStage2Stats["dual_local_candidates"] = c2_local_candidates;
        corouteStage2Stats["feedback_failure_events"] = c2_feedback_events;
        corouteStage2Stats["feedback_failed_nets"] = corouteFeedbackFailures.size();
        corouteStage2Stats["high_order_synergy_checked"] = c2_synergy_checked;
        corouteStage2Stats["high_order_synergy_positive"] = c2_synergy_positive;
        corouteStage2Stats["high_order_synergy_max"] = c2_synergy_max;
        corouteStage2Stats["high_order_synergy_best"] = c2_synergy_best;
        corouteStage2Stats["high_order_synergy_best_order"] = c2_synergy_best_order;
        corouteStage2Stats["high_order_synergy_guided_evaluations"] = c2_synergy_guided;
        corouteStage2Stats["state_budget_dropped_states"] = c2_state_budget_dropped;
        {
            Json gen = Json::object();
            Json acc = Json::object();
            for (int bit = 0; bit < 14; ++bit) {
                if (c2_type_generated[size_t(bit)])
                    gen[coroute::dualForestTypeName(bit)] = c2_type_generated[size_t(bit)];
                if (c2_type_accepted[size_t(bit)])
                    acc[coroute::dualForestTypeName(bit)] = c2_type_accepted[size_t(bit)];
            }
            corouteStage2Stats["candidate_types_generated"] = gen;
            corouteStage2Stats["candidate_types_accepted"] = acc;
        }
        double opportunityTotal = 0.0, opportunityMax = 0.0;
        size_t opportunityPositive = 0;
        for (const auto& item : corouteOpportunity) {
            if (item.second > 1e-12) ++opportunityPositive;
            opportunityTotal += item.second;
            opportunityMax = std::max(opportunityMax, item.second);
        }
        corouteStage3Stats = Json::object();
        corouteStage3Stats["seconds"] = corouteStage3Seconds;
        corouteStage3Stats["joint_nets"] = jointNets.size();
        corouteStage3Stats["opportunity_cost_nets"] = opportunityPositive;
        corouteStage3Stats["opportunity_cost_total"] = opportunityTotal;
        corouteStage3Stats["opportunity_cost_max"] = opportunityMax;
        corouteStage3Stats["conflict_hyperedge_resources"] = c3_hyperedge_resources;
        corouteStage3Stats["conflict_hyperedge_hbt"] = c3_hyperedge_hbt;
        corouteStage3Stats["conflict_hyperedge_wire"] = c3_hyperedge_wire;
        corouteStage3Stats["conflict_hyperedge_via"] = c3_hyperedge_via;
        corouteStage3Stats["groups_built"] = c3_groups_built;
        corouteStage3Stats["groups_solved"] = c3_groups_solved;
        corouteStage3Stats["groups_committed"] = c3_groups_committed;
        corouteStage3Stats["commit_rejected_rollback"] = c3_commit_rejected;
        corouteStage3Stats["candidate_pool_total"] = c3_candidate_pool_total;
        corouteStage3Stats["candidates_generated"] = c3_candidates_generated;
        corouteStage3Stats["group_view_search_calls"] = c3_group_view_calls;
        corouteStage3Stats["group_view_candidates"] = c3_group_view_candidates;
        corouteStage3Stats["multi_net_exchanges"] = c3_swaps;
        corouteStage3Stats["nets_changed"] = c3_nets_changed;
        corouteStage3Stats["showcase_swaps"] = c3_showcase_swaps;
        corouteStage3Stats["pruned_candidates"] = c3_pruned_candidates;
        corouteStage3Stats["best_objective_gain"] = c3_best_objective_gain;
        corouteStage3Stats["maze_expansions"] = c3_maze_expansions;
        corouteStage3Stats["dual_calls"] = c3_dual_calls;
        corouteStage3Stats["dual_lower_bound_sum"] = c3_dual_lower_bound_sum;
        corouteStage3Stats["dual_price_resources"] = c3_dual_price_resources;
        corouteStage3Stats["dual_price_sum"] = c3_dual_price_sum;
        corouteStage3Stats["exchange_groups_attempted"] = corouteExchangeStats.groups;
        corouteStage3Stats["exchange_desires"] = corouteExchangeStats.desires;
        corouteStage3Stats["exchange_desire_candidates"] = corouteExchangeStats.desireCandidates;
        corouteStage3Stats["exchange_reverse_calls"] = corouteExchangeStats.reverseCalls;
        corouteStage3Stats["exchange_reverse_candidates"] = corouteExchangeStats.reverseCandidates;
        corouteStage3Stats["exchange_candidate_builds"] = corouteExchangeStats.candidateBuilds;
        corouteStage3Stats["exchange_timeouts"] = corouteExchangeStats.timeoutCount;
        corouteStage3Stats["exchange_committed_groups"] = c3_exchange_committed_groups;
        corouteStage3Stats["exchange_desire_selected"] = c3_exchange_desire_selected;
        corouteStage3Stats["exchange_reverse_selected"] = c3_exchange_reverse_selected;
        corouteStage3Stats["parallel_group_batches"] = c3_parallel_batches;
        corouteStage3Stats["parallel_groups"] = c3_parallel_groups;
        corouteStage3Stats["parallel_groups_enabled"] = parallelGroupsEnabled;
    } else if (corouteActive) {
        report["coroute_skipped_incomplete"] = true;
    }
    report["coroute_model_calls"] = corouteModelCalls;
    report["coroute_model_seconds"] = corouteModelSeconds;
    report["coroute_initial_route_seconds"] = corouteInitialRouteSeconds;
    report["coroute_stage1_prep_seconds"] = corouteStage1PrepSeconds;
    report["coroute_stage1_seconds"] = corouteStage1PrepSeconds;
    report["coroute_stage2_seconds"] = corouteStage2Seconds;
    report["coroute_stage3_seconds"] = corouteStage3Seconds;
    report["coroute_stage2"] = corouteStage2Stats;
    report["coroute_stage3"] = corouteStage3Stats;

    // Stage 4a: complete the initial solution for nets not covered by the
    // Stage-1 fast pattern/JointDP paths and repair wire/via overflow under
    // strict capacity.  This replaces the legacy full-baseline strict-maze
    // pipeline before CoRoute: Stages 2/3 have already run on the prepared
    // subset, and Stage 4 now feeds back into local topology/exchange below.
    if (corouteActive) {
        report["maze_sections_pre_stage4"] = mazeSectionProfile();
        resetMazeSectionProfile();
        const auto completionStart = Clock::now();
        double completionStartPrice = 0.0, completionStartSync = 0.0;
        if (coroute.dynamic_prices) {
            const auto t0 = Clock::now();
            coroutePrices.update(*graph, coroute.price_eta, coroute.price_decay,
                                 coroute.price_ceiling, coroute.price_saturation);
            coroutePrices.apply(*graph);
            completionStartPrice = secondsSince(t0);
        }
        graph->capacityPolicy(CapacityPolicy::JDAGFinalStrict);
        graph->enableStage3CapacityCache();
        graph->setDeferGridDemand(true);
        Deadline completionDeadline(std::max(0.5, stage3Seconds));
        {
            const auto t0 = Clock::now();
            graph->synchronizeGridDemand();
            completionStartSync = secondsSince(t0);
        }
        // Experimental relaxed initial completion: route unprepared nets with
        // negotiable wire/via capacity first (HBT remains exclusive), then
        // strict-repair only pressured routes.  Disabled by default.
        if (cfg.value("jdag_relaxed_completion", false)) {
            graph->capacityPolicy(CapacityPolicy::JDAGIntermediate);
            for (int net : order) {
                if (completionDeadline.expired()) break;
                if (!state[net].prepared) mazeAttempt(net, completionDeadline);
            }
            graph->capacityPolicy(CapacityPolicy::JDAGFinalStrict);
            graph->enableStage3CapacityCache();
        }
        // Completion is a physical feasibility/quality finish; dynamic prices
        // remain active in Stages 1-3 and in Stage-4 feedback/FST/reconnect
        // repair, but are temporarily overridden to zero on this thread so
        // they do not inflate A* effort/via choices while finishing routes.
        graph->setThreadSearchPrices(Occupancy{});
        size_t patternPolishAttempts = 0, patternPolishAccepted = 0;
        double patternPolishWireSaved = 0.0, patternPolishCostSaved = 0.0;
        double patternPolishSeconds = 0.0;
        double patternPolishScanSeconds = 0.0, patternPolishComputeSeconds = 0.0,
               patternPolishCommitSeconds = 0.0;
        long long patternPolishViaSaved = 0, patternPolishHbtSaved = 0;
        const int completionThreads = std::max(1, std::min(64,
            cfg.value("completion_threads", Json(1)).get<int>()));
        const int completionBatch = std::max(completionThreads, std::min(4096,
            cfg.value("completion_batch", Json(completionThreads * 4)).get<int>()));
        size_t completionBatchConflicts = 0, completionParallelBatches = 0,
               completionPasses = 0;
        std::vector<long long> completionPassWork, completionPassLarge;
        double completionComputeWall = 0.0, completionCommitWall = 0.0,
               completionWorkBuildWall = 0.0;
        double completionMazeThreadSeconds = 0.0,
               completionValidationThreadSeconds = 0.0;
        uint64_t completionRejectHbt = 0, completionRejectLanding = 0,
                 completionRejectWireVia = 0, completionRejectOther = 0;
        double completionClassifySeconds = 0.0;
        std::unordered_map<int, std::vector<int>> completionHbtConflictSites;
        size_t completionHbtSpreadReordered = 0;
        std::unique_ptr<ReusableParallelFor> completionPool;
        if (completionThreads > 1)
            completionPool.reset(new ReusableParallelFor(completionThreads));
        const int completionPassLimit = std::max(1, std::min(16,
            cfg.value("completion_passes", Json(3)).get<int>()));
        for (int pass = 0; pass < completionPassLimit && !completionDeadline.expired(); ++pass) {
            ++completionPasses;
            const auto workBuildStart = Clock::now();
            std::vector<int> work;
            work.reserve(order.size());
            for (int net : order)
                if (!state[net].prepared) work.push_back(net);
            if (work.size() < order.size()) {
                for (int net : order) {
                    if (!state[net].prepared) continue;
                    if (pressured(*graph, state[net])) work.push_back(net);
                }
            }
            if (cfg.value("completion_spread_large", false)) {
                const int largePins = std::max(1,
                    config.largeNetPins);
                std::vector<int> large, small;
                large.reserve(work.size()); small.reserve(work.size());
                for (int net : work) {
                    if (int(graph->terminals(net).size()) >= largePins)
                        large.push_back(net);
                    else
                        small.push_back(net);
                }
                completionPassLarge.push_back(static_cast<long long>(large.size()));
                const int spreadMinLarge = std::max(0,
                    cfg.value("completion_spread_large_min", Json(0)).get<int>());
                if (int(large.size()) >= spreadMinLarge &&
                    !large.empty() && !small.empty()) {
                    const size_t N = work.size();
                    const size_t B = size_t(std::max(1, completionBatch));
                    const size_t G = (N + B - 1) / B;
                    std::vector<std::vector<int>> groups(G);
                    const int largeGroup = std::max(0,
                        cfg.value("completion_large_group", Json(0)).get<int>());
                    for (size_t i = 0; i < large.size(); ++i) {
                        if (largeGroup > 0)
                            groups[std::min<size_t>(i / size_t(largeGroup), G - 1)]
                                .push_back(large[i]);
                        else
                            groups[i % G].push_back(large[i]);
                    }
                    std::vector<int> mixed;
                    mixed.reserve(N);
                    size_t si = 0;
                    for (size_t g = 0; g < G; ++g) {
                        for (int net : groups[g]) mixed.push_back(net);
                        const size_t limit = std::min(N, (g + 1) * B);
                        while (mixed.size() < limit && si < small.size())
                            mixed.push_back(small[si++]);
                    }
                    while (si < small.size()) mixed.push_back(small[si++]);
                    work.swap(mixed);
                }
            }
            if (cfg.value("completion_spread_hbt_conflict", true) &&
                !completionHbtConflictSites.empty() && completionThreads > 1 &&
                work.size() > size_t(completionBatch)) {
                const size_t N = work.size();
                const size_t B = size_t(std::max(1, completionBatch));
                const size_t G = (N + B - 1) / B;
                std::vector<std::vector<int>> batches(G);
                std::vector<std::vector<int>> batchSites(G);
                std::vector<size_t> capacity(G, B);
                if (N > (G - 1) * B) capacity[G - 1] = N - (G - 1) * B;
                std::vector<int> ordered;
                ordered.reserve(N);
                std::vector<int> conflicted, regular;
                for (int net : work) {
                    auto at = completionHbtConflictSites.find(net);
                    if (at != completionHbtConflictSites.end() && !at->second.empty())
                        conflicted.push_back(net);
                    else
                        regular.push_back(net);
                }
                std::stable_sort(conflicted.begin(), conflicted.end(),
                    [&](int a, int b) {
                        const auto& sa = completionHbtConflictSites.at(a);
                        const auto& sb = completionHbtConflictSites.at(b);
                        return sa.size() > sb.size() ||
                               (sa.size() == sb.size() && a < b);
                    });
                ordered.insert(ordered.end(), conflicted.begin(), conflicted.end());
                ordered.insert(ordered.end(), regular.begin(), regular.end());
                auto overlapCount = [&](const std::vector<int>& hot,
                                        const std::vector<int>& used) {
                    size_t hits = 0;
                    for (int site : hot)
                        if (std::binary_search(used.begin(), used.end(), site)) ++hits;
                    return hits;
                };
                for (int net : ordered) {
                    std::vector<int> empty;
                    const auto at = completionHbtConflictSites.find(net);
                    const std::vector<int>& hot =
                        at == completionHbtConflictSites.end() ? empty : at->second;
                    size_t best = G;
                    size_t bestOverlap = std::numeric_limits<size_t>::max();
                    size_t bestSize = std::numeric_limits<size_t>::max();
                    for (size_t g = 0; g < G; ++g) {
                        if (batches[g].size() >= capacity[g]) continue;
                        const size_t ov = overlapCount(hot, batchSites[g]);
                        if (ov < bestOverlap ||
                            (ov == bestOverlap && batches[g].size() < bestSize)) {
                            best = g;
                            bestOverlap = ov;
                            bestSize = batches[g].size();
                            if (ov == 0 && bestSize == 0) break;
                        }
                    }
                    if (best == G) {
                        // Capacity fallback (should not happen because sizes sum
                        // to N); keep the net in the least loaded batch.
                        for (size_t g = 0; g < G; ++g)
                            if (best == G || batches[g].size() < batches[best].size()) best = g;
                    }
                    batches[best].push_back(net);
                    for (int site : hot) {
                        auto it = std::lower_bound(batchSites[best].begin(),
                                                   batchSites[best].end(), site);
                        if (it == batchSites[best].end() || *it != site)
                            batchSites[best].insert(it, site);
                    }
                }
                std::vector<int> mixed;
                mixed.reserve(N);
                for (const auto& batch : batches)
                    mixed.insert(mixed.end(), batch.begin(), batch.end());
                size_t moved = 0;
                for (size_t i = 0; i < N; ++i)
                    if (mixed[i] != work[i]) ++moved;
                if (moved) {
                    work.swap(mixed);
                    ++completionHbtSpreadReordered;
                }
            }
            completionWorkBuildWall += secondsSince(workBuildStart);
            completionPassWork.push_back(static_cast<long long>(work.size()));
            if (work.empty()) break;
            bool changed = false;
            bool deferredConflict = false;
            if (completionThreads == 1) {
                for (int net : work) {
                    if (completionDeadline.expired()) break;
                    ++corouteStage4CompletionAttempts;
                    if (mazeAttempt(net, completionDeadline)) {
                        ++corouteStage4CompletionAccepted;
                        changed = true;
                    }
                }
            } else {
                for (size_t begin = 0; begin < work.size() &&
                       !completionDeadline.expired(); begin += size_t(completionBatch)) {
                    const int count = int(std::min(size_t(completionBatch),
                                                   work.size() - begin));
                    std::vector<MazeCandidate> batch(static_cast<size_t>(count));
                    const auto computeStart = Clock::now();
                    completionPool->run(count, [&](int i) {
                        graph->setThreadSearchPrices(Occupancy{});
                        batch[size_t(i)] = computeMaze(work[begin + size_t(i)],
                                                       completionDeadline);
                        graph->clearThreadSearchPrices();
                    });
                    completionComputeWall += secondsSince(computeStart);
                    ++completionParallelBatches;
                    const auto commitStart = Clock::now();
                    for (int i = 0; i < count; ++i) {
                        const int net = work[begin + size_t(i)];
                        auto& candidate = batch[size_t(i)];
                        ++corouteStage4CompletionAttempts;
                        ++attemptMazeCalls;
                        ++counters.stage3Attempts;
                        mazeSeconds += candidate.mazeSeconds;
                        validationSeconds += candidate.validationSeconds;
                        completionMazeThreadSeconds += candidate.mazeSeconds;
                        completionValidationThreadSeconds += candidate.validationSeconds;
                        if (candidate.timeout) ++counters.mazeTimeouts;
                        if (!candidate.solved) {
                            state[net].reason = candidate.reason;
                            continue;
                        }
                        auto& current = state[net];
                        int commitOutcome = 0;
                        if (current.prepared) {
                            const double deltaOverflow =
                                graph->overflowSquaredDelta(current.prepared,
                                                             candidate.prepared);
                            const double deltaCost =
                                candidate.prepared->cost() - current.prepared->cost();
                            const bool better = deltaOverflow < -1e-12 ||
                                (std::abs(deltaOverflow) <= 1e-12 &&
                                 deltaCost < -1e-9);
                            if (better) {
                                if (graph->replacePrepared(net, candidate.prepared))
                                    commitOutcome = 1;
                                else
                                    commitOutcome = -1;
                            }
                        } else {
                            if (graph->available(*candidate.prepared)) {
                                graph->commitPrepared(net, candidate.prepared, true);
                                commitOutcome = 1;
                            } else {
                                commitOutcome = -1;
                            }
                        }
                        if (commitOutcome > 0) {
                            current.route = std::make_shared<Route>(std::move(candidate.route));
                            current.prepared = candidate.prepared;
                            current.method = "sparse_maze";
                            current.reason.clear();
                            current.proxy = jdag::infinity;
                            ++counters.stage3Accepted;
                            ++corouteStage4CompletionAccepted;
                            changed = true;
                            continue;
                        }
                        if (commitOutcome == 0) continue;
                        // The batch snapshot is stale after an earlier commit
                        // in the same batch.  Attribute the rejection from the
                        // live ledger before deferring it to the next pass.
                        {
                            const auto classifyStart = Clock::now();
                            auto liveView = graph->readView(net);
                            std::vector<int> conflictSites;
                            uint64_t landingHits = 0, wireViaHits = 0;
                            const auto kind = graph->diagnoseCommitConflict(
                                net, candidate.route, candidate.prepared, &liveView,
                                &conflictSites, &landingHits, &wireViaHits);
                            switch (kind) {
                                case RoutingGraph::CommitConflictKind::HbtExclusive:
                                    ++completionRejectHbt; break;
                                case RoutingGraph::CommitConflictKind::LandingResource:
                                    ++completionRejectLanding; break;
                                case RoutingGraph::CommitConflictKind::WireViaCapacity:
                                    ++completionRejectWireVia; break;
                                case RoutingGraph::CommitConflictKind::Other:
                                    ++completionRejectOther; break;
                                case RoutingGraph::CommitConflictKind::None:
                                default:
                                    // Commit can still fail on a stale batch
                                    // snapshot without a single dominant
                                    // resource category; keep it separate.
                                    ++completionRejectOther; break;
                            }
                            if (!conflictSites.empty()) {
                                auto& hot = completionHbtConflictSites[net];
                                hot.insert(hot.end(), conflictSites.begin(), conflictSites.end());
                                std::sort(hot.begin(), hot.end());
                                hot.erase(std::unique(hot.begin(), hot.end()), hot.end());
                            }
                            completionClassifySeconds += secondsSince(classifyStart);
                        }
                        ++completionBatchConflicts;
                        if (!state[net].prepared)
                            state[net].reason = "RESOURCE_CONFLICT";
                        deferredConflict = true;
                    }
                    completionCommitWall += secondsSince(commitStart);
                }
            }
            if (!changed && !deferredConflict) break;
            saveBest();
        }
        // A deferred conflict can leave a net unprepared after the pass cap.
        // Finish any such survivors serially on the live ledger so feasibility
        // is identical to the serial completion path.
        double completionCleanupWall = 0.0;
        size_t completionCleanupAttempts = 0;
        size_t cleanupCrossDie = 0, cleanupLarge = 0, cleanupHbt = 0,
               cleanupPinsSum = 0, cleanupMaxPins = 0;
        if (completionThreads > 1) {
            const auto cleanupStart = Clock::now();
            for (int net : order) {
                if (completionDeadline.expired()) break;
                if (state[net].prepared) continue;
                const auto& terminals = graph->terminals(net);
                ++completionCleanupAttempts;
                cleanupPinsSum += terminals.size();
                cleanupMaxPins = std::max(cleanupMaxPins, terminals.size());
                if (int(terminals.size()) >= config.largeNetPins) ++cleanupLarge;
                bool dies[2] = {false, false};
                for (const auto& group : terminals)
                    if (!group.empty() && group.front().dieIdx >= 0 && group.front().dieIdx < 2)
                        dies[group.front().dieIdx] = true;
                if (dies[0] && dies[1]) ++cleanupCrossDie;
                ++corouteStage4CompletionAttempts;
                if (mazeAttempt(net, completionDeadline)) {
                    ++corouteStage4CompletionAccepted;
                    if (!state[net].prepared->hbtSites().empty()) ++cleanupHbt;
                    state[net].reason.clear();
                }
            }
            completionCleanupWall = secondsSince(cleanupStart);
        }
        // Selective unified-cost polish of fast PatternRoute candidates:
        // prioritize pattern routes with the most vias (the main quality gap
        // versus SparseMaze) under a dedicated small budget; a maze replacement
        // is accepted only when the fixed physical cost decreases.  Prices are
        // temporarily zeroed so this physical cleanup is not distorted.
        const auto polishWallStart = Clock::now();
        if (coroute.local_pattern_all && coroute.pattern_polish_seconds > 0.0 &&
            coroute.pattern_polish_max_nets > 0 && !completionDeadline.expired()) {
            std::vector<std::pair<long long, int>> polishWork;
            for (int net : order) {
                if (!state[net].prepared) continue;
                const bool polishable = state[net].method == "local_pattern" ||
                    (state[net].method == "coroute_dual_forest" &&
                     state[net].prepared->hbtSites().empty());
                if (!polishable) continue;
                const long long vias = (long long)state[net].prepared->vias();
                if (vias <= 0) continue;
                polishWork.emplace_back(vias, net);
            }
            std::stable_sort(polishWork.begin(), polishWork.end(),
                [](const auto& a, const auto& b) {
                    return a.first > b.first || (a.first == b.first && a.second < b.second);
                });
            if (int(polishWork.size()) > coroute.pattern_polish_max_nets)
                polishWork.resize(size_t(coroute.pattern_polish_max_nets));
            patternPolishScanSeconds = secondsSince(polishWallStart);
            Deadline polishDeadline(std::max(0.01, coroute.pattern_polish_seconds));
            const int polishThreads = std::max(1, std::min(64,
                cfg.value("pattern_polish_threads", Json(1)).get<int>()));
            const int polishBatch = std::max(polishThreads, std::min(4096,
                cfg.value("pattern_polish_batch", Json(polishThreads * 32)).get<int>()));
            if (polishThreads == 1) {
                for (const auto& item : polishWork) {
                    if (polishDeadline.expired() || completionDeadline.expired()) break;
                    const int net = item.second;
                    if (!state[net].prepared) continue;
                    const bool stillPolishable = state[net].method == "local_pattern" ||
                        (state[net].method == "coroute_dual_forest" &&
                         state[net].prepared->hbtSites().empty());
                    if (!stillPolishable) continue;
                    ++patternPolishAttempts;
                    const auto oldPrepared = state[net].prepared;
                    if (mazeAttempt(net, polishDeadline)) {
                        ++patternPolishAccepted;
                        const auto& nextPrepared = state[net].prepared;
                        patternPolishWireSaved += oldPrepared->wirelength() - nextPrepared->wirelength();
                        patternPolishViaSaved += static_cast<long long>(oldPrepared->vias()) -
                                                 static_cast<long long>(nextPrepared->vias());
                        patternPolishHbtSaved += static_cast<long long>(oldPrepared->hbtSites().size()) -
                                                 static_cast<long long>(nextPrepared->hbtSites().size());
                        patternPolishCostSaved += oldPrepared->cost() - nextPrepared->cost();
                    }
                }
            } else {
                ReusableParallelFor polishPool(polishThreads);
                for (size_t begin = 0; begin < polishWork.size() &&
                       !polishDeadline.expired() && !completionDeadline.expired();
                     begin += size_t(polishBatch)) {
                    const int count = int(std::min(size_t(polishBatch),
                                                   polishWork.size() - begin));
                    std::vector<MazeCandidate> batch(static_cast<size_t>(count));
                    const auto polishComputeStart = Clock::now();
                    polishPool.run(count, [&](int index) {
                        graph->setThreadSearchPrices(Occupancy{});
                        batch[size_t(index)] = computeMaze(
                            polishWork[begin + size_t(index)].second, polishDeadline);
                        graph->clearThreadSearchPrices();
                    });
                    patternPolishComputeSeconds += secondsSince(polishComputeStart);
                    const auto polishCommitStart = Clock::now();
                    for (int index = 0; index < count; ++index) {
                        if (completionDeadline.expired()) break;
                        const int net = polishWork[begin + size_t(index)].second;
                        if (!state[net].prepared) continue;
                        const bool stillPolishable = state[net].method == "local_pattern" ||
                            (state[net].method == "coroute_dual_forest" &&
                             state[net].prepared->hbtSites().empty());
                        if (!stillPolishable) continue;
                        auto& candidate = batch[size_t(index)];
                        ++patternPolishAttempts;
                        ++attemptMazeCalls;
                        ++counters.stage3Attempts;
                        mazeSeconds += candidate.mazeSeconds;
                        validationSeconds += candidate.validationSeconds;
                        completionMazeThreadSeconds += candidate.mazeSeconds;
                        completionValidationThreadSeconds += candidate.validationSeconds;
                        if (candidate.timeout) ++counters.mazeTimeouts;
                        if (!candidate.solved) continue;
                        const auto oldPrepared = state[net].prepared;
                        const auto& nextPrepared = candidate.prepared;
                        const double deltaOverflow =
                            graph->overflowSquaredDelta(oldPrepared, nextPrepared);
                        const double deltaCost =
                            nextPrepared->cost() - oldPrepared->cost();
                        const bool better = deltaOverflow < -1e-12 ||
                            (std::abs(deltaOverflow) <= 1e-12 && deltaCost < -1e-9);
                        if (!better) continue;
                        if (!graph->replacePrepared(net, nextPrepared)) continue;
                        state[net].route = std::make_shared<Route>(std::move(candidate.route));
                        state[net].prepared = nextPrepared;
                        state[net].method = "sparse_maze";
                        state[net].reason.clear();
                        state[net].proxy = jdag::infinity;
                        ++counters.stage3Accepted;
                        ++patternPolishAccepted;
                        patternPolishWireSaved +=
                            oldPrepared->wirelength() - nextPrepared->wirelength();
                        patternPolishViaSaved += static_cast<long long>(oldPrepared->vias()) -
                                                 static_cast<long long>(nextPrepared->vias());
                        patternPolishHbtSaved += static_cast<long long>(oldPrepared->hbtSites().size()) -
                                                 static_cast<long long>(nextPrepared->hbtSites().size());
                        patternPolishCostSaved += oldPrepared->cost() - nextPrepared->cost();
                    }
                    patternPolishCommitSeconds += secondsSince(polishCommitStart);
                }
            }
        }
        patternPolishSeconds = secondsSince(polishWallStart);
        // Polish happens after the last completion pass.  Preserve its gains
        // even when every later optional refinement stage is disabled.
        const auto savePolishStart = Clock::now();
        saveBest();
        const double polishSaveSeconds = secondsSince(savePolishStart);
        graph->clearThreadSearchPrices();
        const auto syncStart = Clock::now();
        graph->setDeferGridDemand(false);
        graph->synchronizeGridDemand();
        const double endSyncSeconds = secondsSince(syncStart);
        double endPriceSeconds = 0.0;
        if (coroute.dynamic_prices) {
            const auto t0 = Clock::now();
            coroutePrices.update(*graph, coroute.price_eta, coroute.price_decay,
                                 coroute.price_ceiling, coroute.price_saturation);
            coroutePrices.apply(*graph);
            endPriceSeconds = secondsSince(t0);
        }
        corouteStage4CompletionSeconds = secondsSince(completionStart);
        report["coroute_stage4_completion_seconds"] = corouteStage4CompletionSeconds;
        report["coroute_stage4_strict_completion_seconds"] =
            std::max(0.0, corouteStage4CompletionSeconds - patternPolishSeconds);
        report["coroute_stage4_completion_threads"] = completionThreads;
        report["coroute_stage4_completion_batches"] = completionParallelBatches;
        report["coroute_stage4_completion_batch_conflicts"] = completionBatchConflicts;
        report["coroute_stage4_commit_reject_hbt_exclusive"] = completionRejectHbt;
        report["coroute_stage4_commit_reject_landing_resource"] = completionRejectLanding;
        report["coroute_stage4_commit_reject_wire_via_capacity"] = completionRejectWireVia;
        report["coroute_stage4_commit_reject_other"] = completionRejectOther;
        report["coroute_stage4_commit_reject_diagnose_seconds"] = completionClassifySeconds;
        report["coroute_stage4_commit_conflict_hbt_nets"] = completionHbtConflictSites.size();
        report["coroute_stage4_spread_hbt_conflict"] =
            cfg.value("completion_spread_hbt_conflict", true);
        report["coroute_stage4_spread_hbt_conflict_reordered_passes"] =
            completionHbtSpreadReordered;
        report["coroute_stage4_completion_compute_wall_seconds"] = completionComputeWall;
        report["coroute_stage4_completion_commit_wall_seconds"] = completionCommitWall;
        report["coroute_stage4_completion_maze_thread_seconds"] = completionMazeThreadSeconds;
        report["coroute_stage4_completion_validation_thread_seconds"] =
            completionValidationThreadSeconds;
        report["maze_sections_scope"] = "stage4_strict_completion_and_later_stage4";
        report["coroute_stage4_completion_start_price_seconds"] = completionStartPrice;
        report["coroute_stage4_completion_start_sync_seconds"] = completionStartSync;
        report["coroute_stage4_completion_end_save_seconds"] = polishSaveSeconds;
        report["coroute_stage4_completion_end_sync_seconds"] = endSyncSeconds;
        report["coroute_stage4_completion_end_price_seconds"] = endPriceSeconds;
        report["coroute_stage4_completion_passes"] = completionPasses;
        report["coroute_stage4_completion_work_build_seconds"] = completionWorkBuildWall;
        report["coroute_stage4_completion_pass_work"] = completionPassWork;
        report["coroute_stage4_completion_pass_large"] = completionPassLarge;
        report["coroute_stage4_completion_cleanup_seconds"] = completionCleanupWall;
        report["coroute_stage4_completion_cleanup_attempts"] = completionCleanupAttempts;
        report["coroute_stage4_completion_cleanup_cross_die"] = cleanupCrossDie;
        report["coroute_stage4_completion_cleanup_large"] = cleanupLarge;
        report["coroute_stage4_completion_cleanup_hbt"] = cleanupHbt;
        report["coroute_stage4_completion_cleanup_pins_sum"] = cleanupPinsSum;
        report["coroute_stage4_completion_cleanup_pins_max"] = cleanupMaxPins;
        report["coroute_stage4_completion_attempts"] = corouteStage4CompletionAttempts;
        report["coroute_stage4_completion_accepted"] = corouteStage4CompletionAccepted;
        report["coroute_pattern_polish_seconds"] = patternPolishSeconds;
        report["coroute_pattern_polish_scan_seconds"] = patternPolishScanSeconds;
        report["coroute_pattern_polish_compute_seconds"] = patternPolishComputeSeconds;
        report["coroute_pattern_polish_commit_seconds"] = patternPolishCommitSeconds;
        report["coroute_pattern_polish_attempts"] = patternPolishAttempts;
        report["coroute_pattern_polish_accepted"] = patternPolishAccepted;
        report["coroute_pattern_polish_wire_saved"] = patternPolishWireSaved;
        report["coroute_pattern_polish_via_saved"] = patternPolishViaSaved;
        report["coroute_pattern_polish_hbt_saved"] = patternPolishHbtSaved;
        report["coroute_pattern_polish_cost_saved"] = patternPolishCostSaved;
        size_t remainingUnrouted = 0;
        for (const auto& st : state) if (!st.prepared) ++remainingUnrouted;
        report["coroute_stage4_unrouted"] = remainingUnrouted;
        report["coroute_stage4_overflow_squared"] = graph->overflowSquared();
    }

    // Record Stage-4 outcomes into the same real training JSONL stream as
    // Stage-2 evaluations (features + real hyperedges + observed delta).
    auto corouteRecordStage4Sample = [&](int net, const PreparedRoute& samplePrepared,
                                         double baseCost, double candidateCost,
                                         bool feasible, bool timedOut,
                                         const std::string& source,
                                         double searchSeconds = 0.0,
                                         double groupGain = 0.0) {
        if (!corouteActive || coroute.training_path.empty() || !samplePrepared) return;
        coroute::TrainingSample sample;
        sample.benchmark = corouteBenchmarkName.empty()
            ? std::string("unknown") : corouteBenchmarkName;
        sample.net = net;
        sample.features = coroute::extractNetFeatures(*graph, net, samplePrepared,
            corouteStageSlack, corouteStageHbtWeight,
            corouteStageAnalysisReady ? &corouteStageAnalysis : nullptr);
        sample.hyperedge_features = coroute::extractHypergraphFeatures(*graph, net, samplePrepared);
        sample.base_cost = baseCost;
        sample.candidate_cost = candidateCost;
        sample.delta = (feasible && std::isfinite(candidateCost))
            ? (baseCost - candidateCost) : 0.0;
        const double elapsed = searchSeconds > 0.0
            ? searchSeconds : secondsSince(corouteTrainingStart);
        sample.search_seconds = elapsed;
        sample.joint_gain = groupGain > 0.0 ? groupGain : std::max(0.0, sample.delta);
        sample.utility = (feasible && !timedOut && elapsed > 0.0)
            ? sample.joint_gain / (elapsed + 1e-3) : 0.0;
        sample.feasible = feasible;
        sample.timed_out = timedOut;
        sample.source = source;
        coroute::appendTrainingSample(coroute.training_path, sample);
    };

    // FLUTE-guided flexible 3D Steiner refinement (gated, Pareto-preserving).
    // For multi-pin nets whose current route has meaningful FLUTE-gap exposure,
    // grow a strict-ledger 3D tree guided by the projected FLUTE skeleton:
    // Steiner branch points are flexible targets on any layer/die of the net's
    // dies, original terminals stay authoritative, and the candidate replaces
    // the committed route only if wire, vias, HBT and weighted cost all do not
    // worsen (wire/vias/HBT nonincrease, at least wire strictly improves).
    {
        const double legacyFstSeconds = cfg.value("jdag_fst_seconds", 0.0);
        const double fstSeconds = corouteActive
            ? (coroute.subtree_refinement ? std::min(coroute.subtree_seconds, 1.0) : 0.0)
            : legacyFstSeconds;
        if (!std::isfinite(fstSeconds) || fstSeconds < 0)
            throw std::invalid_argument("Invalid FLUTE-guided refinement budget");
        if (fstSeconds > 0 && graph->overflowSquared() <= 1e-20) {
            const auto start = Clock::now();
            const int minPins = std::max(3, corouteActive ? coroute.subtree_min_pins :
                cfg.value("jdag_fst_min_pins", Json(3)).get<int>());
            const int maxPins = std::max(minPins, corouteActive ? coroute.subtree_max_pins :
                cfg.value("jdag_fst_max_pins", Json(63)).get<int>());
            const int maxNets = std::max(1, corouteActive ? coroute.subtree_max_nets :
                cfg.value("jdag_fst_max_nets", Json(1000)).get<int>());
            const double minLbRatio = std::max(0., corouteActive ? coroute.subtree_min_lb_ratio :
                cfg.value<double>("jdag_fst_min_lb_ratio", 1.02));
            const double netSeconds = corouteActive ? coroute.subtree_net_seconds :
                positive(cfg, "jdag_fst_net_seconds", 2.0);
            const bool requireVia = corouteActive ? coroute.subtree_require_via :
                cfg.value("jdag_fst_require_via", true);
            const bool requireHbt = corouteActive ? coroute.subtree_require_hbt :
                cfg.value("jdag_fst_require_hbt", true);
            const bool doReconnect = corouteActive && coroute.incremental_reconnect &&
                                     coroute.local_path_reuse && fstSeconds > 0.0;
            const double fstBudget = doReconnect ? fstSeconds * 0.7 : fstSeconds;
            Deadline deadline(fstBudget);
            graph->capacityPolicy(CapacityPolicy::JDAGFinalStrict);
            std::vector<std::pair<double,int>> work;
            for (int net : order) {
                if (!state[net].prepared) continue;
                const int pins = int(graph->terminals(net).size());
                if (pins < minPins || pins > maxPins) continue;
                work.emplace_back(state[net].prepared->wirelength(), net);
            }
            // Learned ranking for Stage-4 budget allocation: when a model is
            // loaded, predict each net's candidate benefit from the real
            // feature/hyperedge snapshot and prioritize the work list.  This
            // only reorders work under the existing time budget and never
            // changes physical legality or acceptance rules.
            std::unordered_map<int, double> stage4LearnedScore;
            if (corouteModelActive && coroute.learned_weight != 0.0 &&
                corouteStageAnalysisReady && !work.empty()) {
                for (const auto& item : work) {
                    const int net = item.second;
                    if (!state[net].prepared) continue;
                    const auto features = coroute::extractNetFeatures(*graph, net,
                        state[net].prepared, corouteStageSlack, corouteStageHbtWeight,
                        &corouteStageAnalysis);
                    std::vector<std::vector<double>> hyperedges;
                    if (corouteModelHypergraph)
                        hyperedges = coroute::extractHypergraphFeatures(
                            *graph, net, state[net].prepared);
                    const auto p0 = Clock::now();
                    const double pred = coroute::scoreWithModel(
                        corouteModel, features, hyperedges);
                    corouteModelSeconds += secondsSince(p0);
                    ++corouteModelCalls;
                    stage4LearnedScore[net] = coroute.learned_weight * pred;
                }
            }
            const bool useStage4Learned = corouteModelActive &&
                coroute.learned_weight != 0.0 && !stage4LearnedScore.empty();
            const bool useStage4Feedback = corouteActive && coroute.feedback_loop;
            auto stage2Failures = [&](int net) {
                if (!useStage4Feedback) return 0;
                auto it = corouteFeedbackFailures.find(net);
                return it == corouteFeedbackFailures.end() ? 0 : it->second;
            };
            std::stable_sort(work.begin(), work.end(),
                [&](const auto& a, const auto& b) {
                    const int fa = stage2Failures(a.second);
                    const int fb = stage2Failures(b.second);
                    if (fa != fb) return fa > fb;
                    if (useStage4Learned) {
                        const double sa = stage4LearnedScore.count(a.second)
                            ? stage4LearnedScore[a.second] : 0.0;
                        const double sb = stage4LearnedScore.count(b.second)
                            ? stage4LearnedScore[b.second] : 0.0;
                        if (sa != sb) return sa > sb;
                    }
                    return a.first > b.first || (a.first == b.first && a.second < b.second);
                });
            if (int(work.size()) > maxNets) work.resize(size_t(maxNets));
            size_t attempted = 0, accepted = 0, gated = 0, failed = 0;
            double wireSaved = 0., costSaved = 0.;
            long long viaSaved = 0, hbtSaved = 0;
            uint64_t fstWindowExpansions = 0, fstUnboundedFallbacks = 0;
            uint64_t reconnWindowExpansions = 0, reconnUnboundedFallbacks = 0;
            uint64_t fstFailureBoundsUsed = 0, reconnFailureBoundsUsed = 0;
            std::unordered_set<int> fstFailedNets;
            for (const auto& item : work) {
                if (deadline.expired()) break;
                const int net = item.second;
                if (!state[net].prepared) continue;
                const double oldCost = state[net].prepared->cost();
                const double oldWire = state[net].prepared->wirelength();
                const long long oldVia = (long long)state[net].prepared->vias();
                const long long oldHbt = (long long)state[net].prepared->hbtSites().size();
                corouteTrainingStart = Clock::now();
                try {
                    std::shared_ptr<const ProjectedTopology> topo;
                    double fluteLb = 0.;
                    try {
                        topo = projectTopology(*graph, net);
                        double len = 0.;
                        for (const auto& adj : topo->adjacent)
                            for (const auto& other : adj.second)
                                len += std::abs(double(adj.first[0]) - double(other[0])) +
                                       std::abs(double(adj.first[1]) - double(other[1]));
                        fluteLb = 0.5 * len / double(graph->model.units);
                    } catch (const std::exception&) {
                        ++failed;
                        fstFailedNets.insert(net);
                        continue;
                    }
                    if (fluteLb > 0. && oldWire + 1e-9 < fluteLb * minLbRatio) {
                        ++gated; continue;
                    }
                    ++attempted;
                    std::vector<std::vector<GRPoint>> terminals =
                        fluteOrderedTerminals(*graph, net, topo);
                    Deadline limit(deadline, netSeconds);
                    auto view = graph->readView(net);
                    MazeEffort fstEffort;
                    SparseMaze maze(*graph, net, limit, &view, &fstEffort,
                                    &terminals, true);
                    Routes routes = maze.seed(config.sparseStride, false);
                    fstMazeExpansions += fstEffort.expanded;
                    fstWindowExpansions += fstEffort.windowExpansions;
                    fstUnboundedFallbacks += fstEffort.unboundedFallbacks;
                    fstFailureBoundsUsed += fstEffort.failureBoundsUsed;
                    if (routes.empty()) {
                        ++failed;
                        fstFailedNets.insert(net);
                        corouteRecordStage4Sample(net, state[net].prepared, oldCost,
                            oldCost, false, false, "fst_failed");
                        continue;
                    }
                    Route route = std::move(routes.front());
                    if (!normalizeRoute(*graph, net, route)) {
                        ++failed;
                        fstFailedNets.insert(net);
                        corouteRecordStage4Sample(net, state[net].prepared, oldCost,
                            oldCost, false, false, "fst_failed");
                        continue;
                    }
                    PreparedRoute prepared = graph->prepareRoute(net, route, true);
                    graph->validatePrepared(net, route, prepared, &view);
                    {
                        auto sig = prepared->resources();
                        std::sort(sig.begin(), sig.end());
                        if (!corouteStage4SeenStates[net].insert(std::move(sig)).second) {
                            ++corouteFstRepeatedStates;
                            continue;
                        }
                    }
                    const double newWire = prepared->wirelength();
                    const long long newVia = (long long)prepared->vias();
                    const long long newHbt = (long long)prepared->hbtSites().size();
                    const double newCost = prepared->cost();
                    corouteRecordStage4Sample(net, prepared, oldCost, newCost,
                        true, false, "fst");
                    if (!(newCost + 1e-9 < oldCost) ||
                        (requireVia && newVia > oldVia) ||
                        (requireHbt && newHbt > oldHbt)) {
                        continue;
                    }
                    if (!graph->replacePrepared(net, prepared, false)) continue;
                    wireSaved += oldWire - newWire;
                    costSaved += oldCost - newCost;
                    viaSaved += oldVia - newVia;
                    hbtSaved += oldHbt - newHbt;
                    state[net].route = std::make_shared<Route>(std::move(route));
                    state[net].prepared = prepared;
                    state[net].method = "flute_steiner_refine";
                    state[net].reason.clear();
                    state[net].proxy = jdag::infinity;
                    corouteAcceptedNets.insert(net);
                    ++accepted;
                } catch (const SearchTimeout&) {
                    ++failed;
                    fstFailedNets.insert(net);
                    corouteRecordStage4Sample(net, state[net].prepared, oldCost,
                        oldCost, false, true, "fst_timeout");
                } catch (const std::exception&) {
                    ++failed;
                    fstFailedNets.insert(net);
                    corouteRecordStage4Sample(net, state[net].prepared, oldCost,
                        oldCost, false, false, "fst_failed");
                }
            }
            const double fstWall = secondsSince(start);
            // Stage 4b: incremental subtree reconnect with local path reuse.
            // Remove one leaf terminal branch of the current route, keep the
            // rest as a fixed base tree (all base edges are reused as zero-cost
            // multi-source seeds), and reconnect only the removed terminal
            // group under the strict ledger.  Failed/no-improvement attempts
            // feed back to the next leaf branch when feedback_loop is enabled.
            size_t reconnAttempted = 0, reconnAccepted = 0, reconnFailed = 0,
                   reconnReusedEdges = 0, reconnExpansions = 0,
                   reconnFeedbackRetries = 0, reconnFeedbackNets = 0,
                   reconnRepeatedStates = 0;
            double reconnWireSaved = 0., reconnCostSaved = 0.;
            if (doReconnect) {
                const double reconnBudget = std::max(0.0, fstSeconds - fstBudget);
                Deadline reconnectDeadline(std::max(0.001, reconnBudget));
                std::vector<std::pair<double, int>> reconnWork;
                for (int net : order) {
                    if (!state[net].prepared || !state[net].route) continue;
                    const int pins = int(graph->terminals(net).size());
                    if (pins < minPins || pins > maxPins) continue;
                    int failureCount = 0;
                    if (corouteActive && coroute.feedback_loop) {
                        auto fb = corouteFeedbackFailures.find(net);
                        if (fb != corouteFeedbackFailures.end())
                            failureCount += std::min(fb->second, 8);
                        if (fstFailedNets.count(net)) failureCount += 4;
                    }
                    const double failureBonus = double(failureCount) * 1e9;
                    reconnWork.emplace_back(failureBonus + state[net].prepared->wirelength(), net);
                }
                std::stable_sort(reconnWork.begin(), reconnWork.end(),
                    [](const auto& a, const auto& b) {
                        return a.first > b.first || (a.first == b.first && a.second < b.second);
                    });
                if (int(reconnWork.size()) > maxNets) reconnWork.resize(size_t(maxNets));
                for (const auto& item : reconnWork) {
                    if (reconnectDeadline.expired()) break;
                    const int net = item.second;
                    if (!state[net].prepared || !state[net].route) continue;
                    const Route route = *state[net].route;
                    if (route.edges.empty()) continue;
                    const std::vector<Edge> edgeList(route.edges.begin(), route.edges.end());
                    std::map<GRPoint, std::vector<int>> adj;
                    for (size_t ei = 0; ei < edgeList.size(); ++ei) {
                        adj[edgeList[ei].a].push_back(int(ei));
                        adj[edgeList[ei].b].push_back(int(ei));
                    }
                    const auto& groups = graph->terminals(net);
                    std::set<GRPoint> termPoints;
                    for (const auto& group : groups)
                        for (const auto& p : group) termPoints.insert(p);
                    std::vector<std::pair<int, GRPoint>> leaves;
                    for (size_t gi = 0; gi < groups.size(); ++gi) {
                        for (const auto& p : groups[gi]) {
                            auto at = adj.find(p);
                            if (at != adj.end() && at->second.size() == 1) {
                                leaves.emplace_back(int(gi), p);
                                break;
                            }
                        }
                    }
                    if (leaves.empty()) continue;
                    const size_t maxBranches = std::min<size_t>(leaves.size(),
                        size_t(1 + (coroute.feedback_loop ? std::max(0, coroute.feedback_retries) : 0)));
                    std::set<std::vector<std::pair<Resource, double>>> triedStates;
                    {
                        auto curSig = state[net].prepared->resources();
                        std::sort(curSig.begin(), curSig.end());
                        triedStates.insert(std::move(curSig));
                    }
                    for (size_t bi = 0; bi < maxBranches; ++bi) {
                        if (reconnectDeadline.expired()) break;
                        if (bi > 0) { ++reconnFeedbackRetries; ++reconnFeedbackNets; }
                        ++reconnAttempted;
                        const int leafGroup = leaves[bi].first;
                        const GRPoint leafPoint = leaves[bi].second;
                        try {
                            // Walk the leaf branch until the first junction or
                            // another terminal point; those edges are removed.
                            std::set<int> removed;
                            GRPoint cur = leafPoint;
                            int prevEdge = -1;
                            while (true) {
                                if (cur != leafPoint && termPoints.count(cur)) break;
                                auto at = adj.find(cur);
                                if (at == adj.end()) break;
                                if (cur != leafPoint && at->second.size() != 2) break;
                                int nextEdge = -1;
                                for (int ei : at->second)
                                    if (ei != prevEdge && !removed.count(ei)) { nextEdge = ei; break; }
                                if (nextEdge < 0) break;
                                const Edge& e = edgeList[size_t(nextEdge)];
                                const GRPoint nxt = (e.a == cur ? e.b : e.a);
                                if (termPoints.count(nxt)) break;
                                removed.insert(nextEdge);
                                prevEdge = nextEdge;
                                cur = nxt;
                                if (adj[cur].size() < 2) break;
                            }
                            if (removed.empty()) { ++reconnFailed; continue; }
                            Edges baseEdges;
                            GRPoint baseRoot{0, 0, 0, 0};
                            bool haveRoot = false;
                            for (size_t ei = 0; ei < edgeList.size(); ++ei) {
                                if (removed.count(int(ei))) continue;
                                baseEdges.insert(edgeList[ei]);
                                if (!haveRoot) { baseRoot = edgeList[ei].a; haveRoot = true; }
                            }
                            if (baseEdges.empty() || !haveRoot) { ++reconnFailed; continue; }
                            // Verify the base subgraph is connected and still
                            // contains at least one access point of every other
                            // terminal group before invoking the maze.
                            std::map<GRPoint, std::vector<GRPoint>> baseAdj;
                            for (const auto& e : baseEdges) {
                                baseAdj[e.a].push_back(e.b);
                                baseAdj[e.b].push_back(e.a);
                            }
                            std::set<GRPoint> visited;
                            std::vector<GRPoint> stack{baseRoot};
                            visited.insert(baseRoot);
                            while (!stack.empty()) {
                                GRPoint p = stack.back(); stack.pop_back();
                                for (const GRPoint& q : baseAdj[p])
                                    if (visited.insert(q).second) stack.push_back(q);
                            }
                            if (visited.size() != baseAdj.size()) { ++reconnFailed; continue; }
                            bool coversOthers = true;
                            for (size_t gi = 0; gi < groups.size(); ++gi) {
                                if (int(gi) == leafGroup) continue;
                                bool hit = false;
                                for (const auto& p : groups[gi])
                                    if (visited.count(p)) { hit = true; break; }
                                if (!hit) { coversOthers = false; break; }
                            }
                            if (!coversOthers) { ++reconnFailed; continue; }
                            std::vector<std::vector<GRPoint>> custom{groups[size_t(leafGroup)]};
                            Deadline limit(reconnectDeadline, netSeconds);
                            auto view = graph->readView(net);
                            MazeEffort reconnectEffort;
                            corouteTrainingStart = Clock::now();
                            SparseMaze maze(*graph, net, limit, &view,
                                            &reconnectEffort, &custom, false);
                            Route baseRoute{baseRoot, baseEdges};
                            maze.setBaseTree(&baseRoute);
                            const auto& gnet = graph->model.nets[net];
                            const bool singleDie = (gnet.localNet[0] >= 0) != (gnet.localNet[1] >= 0);
                            Routes routes = maze.seed(config.sparseStride,
                                                      singleDie && coroute.die_borrowing);
                            reconnExpansions += reconnectEffort.expanded;
                            reconnReusedEdges += reconnectEffort.reusedBaseEdges;
                            reconnWindowExpansions += reconnectEffort.windowExpansions;
                            reconnUnboundedFallbacks += reconnectEffort.unboundedFallbacks;
                            reconnFailureBoundsUsed += reconnectEffort.failureBoundsUsed;
                            if (routes.empty()) { ++reconnFailed; continue; }
                            Route candRoute = std::move(routes.front());
                            if (!normalizeRoute(*graph, net, candRoute)) {
                                ++reconnFailed; continue;
                            }
                            PreparedRoute prepared = graph->prepareRoute(net, candRoute, true);
                            graph->validatePrepared(net, candRoute, prepared, &view);
                            // Repeat-state guard: do not reconsider a resource
                            // state already evaluated/tried for this net in the
                            // same Stage-4 reconnect loop.
                            {
                                auto sig = prepared->resources();
                                std::sort(sig.begin(), sig.end());
                                if (!triedStates.insert(std::move(sig)).second) {
                                    ++reconnFailed;
                                    ++reconnRepeatedStates;
                                    continue;
                                }
                            }
                            const double oldCost = state[net].prepared->cost();
                            const double oldWire = state[net].prepared->wirelength();
                            const long long oldVia = (long long)state[net].prepared->vias();
                            const long long oldHbt = (long long)state[net].prepared->hbtSites().size();
                            const double newCost = prepared->cost();
                            const double newWire = prepared->wirelength();
                            const long long newVia = (long long)prepared->vias();
                            const long long newHbt = (long long)prepared->hbtSites().size();
                            corouteRecordStage4Sample(net, prepared, oldCost, newCost,
                                true, false, "reconnect");
                            if (!(newCost + 1e-9 < oldCost) ||
                                (requireVia && newVia > oldVia) ||
                                (requireHbt && newHbt > oldHbt)) {
                                ++reconnFailed; continue;
                            }
                            if (!graph->replacePrepared(net, prepared, false)) {
                                ++reconnFailed; continue;
                            }
                            reconnWireSaved += oldWire - newWire;
                            reconnCostSaved += oldCost - newCost;
                            state[net].route = std::make_shared<Route>(std::move(candRoute));
                            state[net].prepared = prepared;
                            state[net].method = "coroute_incremental_reconnect";
                            state[net].reason.clear();
                            state[net].proxy = jdag::infinity;
                            corouteAcceptedNets.insert(net);
                            ++reconnAccepted;
                            saveBest();
                            break;
                        } catch (const SearchTimeout&) {
                            ++reconnFailed;
                            if (state[net].prepared)
                                corouteRecordStage4Sample(net, state[net].prepared,
                                    state[net].prepared->cost(),
                                    state[net].prepared->cost(),
                                    false, true, "reconnect_timeout");
                        } catch (const std::exception&) {
                            ++reconnFailed;
                            if (state[net].prepared)
                                corouteRecordStage4Sample(net, state[net].prepared,
                                    state[net].prepared->cost(),
                                    state[net].prepared->cost(),
                                    false, false, "reconnect_failed");
                        }
                    }
                }
            }
            report["reconnect_seconds"] = doReconnect ? secondsSince(start) - fstWall : 0.0;
            report["reconnect_attempted"] = reconnAttempted;
            report["reconnect_accepted"] = reconnAccepted;
            report["reconnect_failed"] = reconnFailed;
            report["reconnect_reused_base_edges"] = reconnReusedEdges;
            report["reconnect_maze_expansions"] = reconnExpansions;
            report["reconnect_feedback_retries"] = reconnFeedbackRetries;
            report["reconnect_feedback_nets"] = reconnFeedbackNets;
            report["reconnect_wire_saved"] = reconnWireSaved;
            report["reconnect_cost_saved"] = reconnCostSaved;
            report["fst_seconds"] = fstWall;
            report["fst_attempted"] = attempted;
            report["fst_gated"] = gated;
            report["fst_accepted"] = accepted;
            report["fst_failed"] = failed;
            report["fst_wire_saved"] = wireSaved;
            report["fst_cost_saved"] = costSaved;
            report["fst_via_saved"] = viaSaved;
            report["fst_hbt_saved"] = hbtSaved;
            report["fst_repeat_states_skipped"] = corouteFstRepeatedStates;
            report["coroute_stage4_repeat_states_skipped"] =
                corouteFstRepeatedStates + corouteFeedbackRepeatedStates +
                report.value("reconnect_repeat_states_skipped", size_t(0));
            report["coroute_stage4_subtree_seconds"] = secondsSince(start);
            report["fst_maze_expansions"] = fstMazeExpansions;
            report["fst_window_expansions"] = fstWindowExpansions;
            report["fst_unbounded_fallbacks"] = fstUnboundedFallbacks;
            report["fst_failure_bounds_used"] = fstFailureBoundsUsed;
            report["reconnect_window_expansions"] = reconnWindowExpansions;
            report["reconnect_unbounded_fallbacks"] = reconnUnboundedFallbacks;
            report["reconnect_failure_bounds_used"] = reconnFailureBoundsUsed;
            report["reconnect_repeat_states_skipped"] = reconnRepeatedStates;
            saveBest();
        }
    }

    // Stage 4c: feedback-driven local topology regeneration and multi-network
    // exchange.  Maze/refinement feedback selects high-cost / pressured nets,
    // groups them with nearby networks, invokes Stage-2/active-exchange
    // candidate construction, solves a joint 0-1 assignment and atomically
    // commits improving groups, followed by incremental strict maze repair on
    // changed nets.  Only selected local groups are touched.
    size_t fbExchangeGroupsCommitted = 0, fbExchangeNetsChanged = 0,
           fbExchangeRepairAttempts = 0, fbExchangeRepairAccepted = 0,
           fbExchangeActiveGroups = 0;
    if (corouteActive && coroute.exchange_enabled &&
        coroute.feedback_exchange_seconds > 0.0 && coroute.feedback_max_groups > 0 &&
        graph->overflowSquared() <= 1e-20) {
        const auto fbStart = Clock::now();
        Deadline fbDeadline(coroute.feedback_exchange_seconds);
        if (coroute.dynamic_prices) {
            coroutePrices.update(*graph, coroute.price_eta, coroute.price_decay,
                                 coroute.price_ceiling, coroute.price_saturation);
            coroutePrices.apply(*graph);
        }
        struct RankedNet { double score; int net; XY cx; XY cy; };
        std::vector<RankedNet> ranked;
        for (int net : order) {
            if (!state[net].prepared) continue;
            const auto& p = state[net].prepared;
            double score = p->cost() + 2.0 * double(p->vias()) +
                           10.0 * double(p->hbtSites().size());
            auto fbi = corouteFeedbackFailures.find(net);
            if (fbi != corouteFeedbackFailures.end())
                score += 50.0 * double(fbi->second);
            if (corouteModelActive && coroute.learned_weight != 0.0 &&
                corouteStageAnalysisReady) {
                const auto features = coroute::extractNetFeatures(*graph, net, p,
                    corouteStageSlack, corouteStageHbtWeight, &corouteStageAnalysis);
                std::vector<std::vector<double>> hyperedges;
                if (corouteModelHypergraph)
                    hyperedges = coroute::extractHypergraphFeatures(*graph, net, p);
                const auto p0 = Clock::now();
                const double pred = coroute::scoreWithModel(corouteModel, features, hyperedges);
                corouteModelSeconds += secondsSince(p0);
                ++corouteModelCalls;
                score += coroute.learned_weight * pred;
            }
            XY lo = graph->center(graph->terminals(net).front().front());
            XY hi = lo;
            for (const auto& group : graph->terminals(net))
                for (const auto& pt : group) {
                    const XY c = graph->center(pt);
                    for (int a : {0, 1}) { lo[a] = std::min(lo[a], c[a]); hi[a] = std::max(hi[a], c[a]); }
                }
            ranked.push_back({score, net, lo, hi});
        }
        std::stable_sort(ranked.begin(), ranked.end(),
            [](const RankedNet& a, const RankedNet& b) {
                return a.score > b.score || (a.score == b.score && a.net < b.net);
            });
        const size_t poolLimit = std::min<size_t>(ranked.size(),
            size_t(std::max(8, coroute.feedback_max_groups * 3)));
        if (ranked.size() > poolLimit) ranked.resize(poolLimit);
        auto boxDist = [](const RankedNet& a, const RankedNet& b) {
            int64_t d = 0;
            for (int axis = 0; axis < 2; ++axis) {
                const int64_t alo = axis == 0 ? a.cx[0] : a.cx[1];
                const int64_t ahi = axis == 0 ? a.cy[0] : a.cy[1];
                const int64_t blo = axis == 0 ? b.cx[0] : b.cx[1];
                const int64_t bhi = axis == 0 ? b.cy[0] : b.cy[1];
                d += std::max<int64_t>({0, alo - bhi, blo - ahi});
            }
            return d;
        };
        std::vector<uint8_t> used(ranked.size(), 0);
        std::vector<std::vector<int>> groups;
        for (size_t i = 0; i < ranked.size() && groups.size() < size_t(coroute.feedback_max_groups); ++i) {
            if (used[i]) continue;
            std::vector<size_t> members{i};
            used[i] = 1;
            const size_t targetSize = std::min<size_t>(size_t(std::max(2, coroute.joint_max_group)),
                                                       ranked.size());
            while (members.size() < targetSize) {
                size_t bestJ = ranked.size();
                int64_t bestD = std::numeric_limits<int64_t>::max();
                for (size_t j = 0; j < ranked.size(); ++j) {
                    if (used[j]) continue;
                    const int64_t d = boxDist(ranked[i], ranked[j]);
                    if (d < bestD || (d == bestD && ranked[j].net < (bestJ < ranked.size() ? ranked[bestJ].net : INT_MAX))) {
                        bestD = d;
                        bestJ = j;
                    }
                }
                if (bestJ >= ranked.size()) break;
                // avoid forcing far-away unrelated nets into one group
                if (!members.empty() && bestD > int64_t(graph->model.units) * 500) break;
                used[bestJ] = 1;
                members.push_back(bestJ);
            }
            if (members.size() < 2) continue;
            std::vector<int> group;
            for (size_t idx : members) group.push_back(ranked[idx].net);
            groups.push_back(std::move(group));
        }
        for (const auto& group : groups) {
            if (fbDeadline.expired()) break;
            const auto fbGroupStart = Clock::now();
            double currentCost = 0.0;
            std::vector<PreparedRoute> oldPrepared;
            std::vector<Route> oldRoutes;
            bool valid = true;
            for (int net : group) {
                if (!state[net].prepared || !state[net].route) { valid = false; break; }
                oldPrepared.push_back(state[net].prepared);
                oldRoutes.push_back(*state[net].route);
                currentCost += state[net].prepared->cost();
            }
            if (!valid) continue;
            std::vector<std::vector<coroute::ExchangeCandidate>> adds;
            coroute::ExchangeStats groupStats;
            double groupScale = 1.0;
            for (int gn : group) groupScale = std::max(groupScale, corouteNetBudgetScaleOf(gn));
            Deadline groupLimit(fbDeadline, std::max(0.05,
                coroute.exchange_net_seconds * 4.0 * groupScale));
            coroute::generateActiveExchangeCandidates(*graph, group, oldRoutes, oldPrepared,
                groupLimit, coroute.exchange_net_seconds, coroute, coroutePrices,
                adds, groupStats, &corouteNetBudgetScale);
            corouteExchangeStats.groups += groupStats.groups;
            corouteExchangeStats.desires += groupStats.desires;
            corouteExchangeStats.reverseCalls += groupStats.reverseCalls;
            corouteExchangeStats.reverseCandidates += groupStats.reverseCandidates;
            corouteExchangeStats.desireCandidates += groupStats.desireCandidates;
            corouteExchangeStats.timeoutCount += groupStats.timeoutCount;
            corouteExchangeStats.candidateBuilds += groupStats.candidateBuilds;
            bool hasAdd = false;
            for (const auto& list : adds) if (!list.empty()) hasAdd = true;
            if (!hasAdd) continue;
            std::vector<std::vector<PreparedRoute>> pools(group.size());
            std::vector<std::vector<Route>> poolRoutes(group.size());
            std::vector<std::vector<std::string>> poolSources(group.size());
            std::vector<std::vector<bool>> poolDesire(group.size()), poolReverse(group.size());
            std::vector<std::vector<std::vector<int>>> poolBlockers(group.size());
            std::vector<std::vector<std::vector<Resource>>> poolContested(group.size());
            for (size_t gi = 0; gi < group.size(); ++gi) {
                pools[gi].push_back(oldPrepared[gi]);
                poolRoutes[gi].push_back(oldRoutes[gi]);
                poolSources[gi].push_back("current");
                poolDesire[gi].push_back(false);
                poolReverse[gi].push_back(false);
                poolBlockers[gi].push_back({});
                poolContested[gi].push_back({});
                for (const auto& ec : adds[gi]) {
                    // dedup exact resource demand
                    bool dup = false;
                    for (const auto& existing : pools[gi])
                        if (existing->resources() == ec.prepared->resources()) { dup = true; break; }
                    if (dup) continue;
                    pools[gi].push_back(ec.prepared);
                    poolRoutes[gi].push_back(ec.route);
                    poolSources[gi].push_back(ec.method.empty() ? "exchange" : ec.method);
                    poolDesire[gi].push_back(ec.desired);
                    poolReverse[gi].push_back(ec.reverse);
                    poolBlockers[gi].push_back(ec.blockers);
                    poolContested[gi].push_back(ec.contested);
                }
            }
            std::vector<coroute::AssignmentNet> assignNets(group.size());
            for (size_t gi = 0; gi < group.size(); ++gi) {
                assignNets[gi].id = group[gi];
                for (size_t ci = 0; ci < pools[gi].size(); ++ci) {
                    coroute::AssignmentCandidate c;
                    c.id = int(ci);
                    c.cost = pools[gi][ci]->cost();
                    const auto& res = pools[gi][ci]->resources();
                    c.demand.assign(res.begin(), res.end());
                    assignNets[gi].candidates.push_back(std::move(c));
                }
            }
            const auto& totalDemand = graph->demand();
            std::set<Resource> resourceKeys;
            std::map<Resource, double> oldGroupDemand;
            for (const auto& p : oldPrepared) {
                for (const auto& r : p->resources()) {
                    resourceKeys.insert(r.first);
                    oldGroupDemand[r.first] += r.second;
                }
            }
            for (const auto& an : assignNets)
                for (const auto& c : an.candidates)
                    for (const auto& r : c.demand) resourceKeys.insert(r.first);
            coroute::CapacityMap capacity;
            for (Resource r : resourceKeys) {
                double total = 0.0;
                auto at = totalDemand.find(r);
                if (at != totalDemand.end()) total = at->second;
                const double external = std::max(0.0, total - oldGroupDemand[r]);
                capacity[r] = std::max(0.0, graph->capacity(r) - external);
            }
            const auto solution = coroute::solveAssignmentExact(assignNets, capacity, 200000);
            if (!solution.feasible || !(solution.objective + 1e-7 < currentCost)) continue;
            std::vector<PreparedRoute> nextPrepared;
            std::vector<Route> nextRoutes;
            bool allFound = true;
            int changed = 0;
            for (size_t gi = 0; gi < group.size(); ++gi) {
                const int ci = solution.chosen[gi];
                if (ci < 0 || ci >= int(pools[gi].size())) { allFound = false; break; }
                nextPrepared.push_back(pools[gi][size_t(ci)]);
                nextRoutes.push_back(poolRoutes[gi][size_t(ci)]);
                if (pools[gi][size_t(ci)] != oldPrepared[gi]) ++changed;
            }
            if (!allFound) continue;
            {
                // Repeat-state guard for feedback allocation: identical group
                // resource allocation does not need another atomic commit.
                std::vector<std::pair<Resource, double>> allocSig;
                for (const auto& p : nextPrepared)
                    for (const auto& r : p->resources()) allocSig.push_back(r);
                std::sort(allocSig.begin(), allocSig.end());
                std::vector<std::pair<Resource, double>> merged;
                for (const auto& r : allocSig) {
                    if (!merged.empty() && merged.back().first == r.first)
                        merged.back().second += r.second;
                    else merged.push_back(r);
                }
                if (!corouteFeedbackAllocSeen.insert(std::move(merged)).second) {
                    ++corouteFeedbackRepeatedStates;
                    continue;
                }
            }
            bool committed = false;
            try { committed = graph->replaceGroup(group, nextPrepared); }
            catch (const std::exception&) { committed = false; }
            if (!committed) continue;
            for (size_t gi = 0; gi < group.size(); ++gi) {
                const bool changedNet = nextPrepared[gi] != oldPrepared[gi];
                state[group[gi]].route = std::make_shared<Route>(std::move(nextRoutes[gi]));
                state[group[gi]].prepared = nextPrepared[gi];
                if (changedNet) {
                    state[group[gi]].method = "coroute_feedback_exchange";
                    corouteAcceptedNets.insert(group[gi]);
                }
                state[group[gi]].reason.clear();
                state[group[gi]].proxy = jdag::infinity;
            }
            ++fbExchangeGroupsCommitted;
            ++corouteExchangeCommittedGroups;
            fbExchangeNetsChanged += size_t(std::max(0, changed));
            corouteExchangeCommittedNetsChanged += size_t(std::max(0, changed));
            {
                Json ev = Json::object();
                ev["trigger"] = "stage4_feedback_exchange";
                ev["old_cost"] = currentCost;
                ev["new_cost"] = solution.objective;
                ev["group_delta"] = currentCost - solution.objective;
                ev["changed_nets"] = changed;
                Json netsJson = Json::array();
                Json blockersJson = Json::array();
                Json contestedJson = Json::array();
                bool activeExchange = false;
                size_t desireUsed = 0, reverseUsed = 0;
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    const int ci = solution.chosen[gi];
                    if (ci < 0 || ci >= int(pools[gi].size())) continue;
                    auto siteJson = [](const PreparedRoute& p) {
                        std::vector<int> sites = p->hbtSites();
                        std::sort(sites.begin(), sites.end());
                        Json arr = Json::array();
                        for (int s : sites) arr.push_back(s);
                        return arr;
                    };
                    const auto& chosen = pools[gi][size_t(ci)];
                    const bool isExchange = poolSources[gi][size_t(ci)] != "current";
                    if (isExchange) activeExchange = true;
                    if (poolDesire[gi][size_t(ci)]) ++desireUsed;
                    if (poolReverse[gi][size_t(ci)]) ++reverseUsed;
                    Json netEvent = Json::object();
                    netEvent["net"] = group[gi];
                    netEvent["name"] = globalNetName(group[gi]);
                    netEvent["method"] = poolSources[gi][size_t(ci)];
                    netEvent["exchange_desire"] = bool(poolDesire[gi][size_t(ci)]);
                    netEvent["exchange_reverse"] = bool(poolReverse[gi][size_t(ci)]);
                    netEvent["old_cost"] = oldPrepared[gi]->cost();
                    netEvent["new_cost"] = chosen->cost();
                    netEvent["old_wire_um"] = oldPrepared[gi]->wirelength();
                    netEvent["new_wire_um"] = chosen->wirelength();
                    netEvent["old_vias"] = oldPrepared[gi]->vias();
                    netEvent["new_vias"] = chosen->vias();
                    netEvent["old_hbt_sites"] = siteJson(oldPrepared[gi]);
                    netEvent["new_hbt_sites"] = siteJson(chosen);
                    netEvent["changed"] = chosen != oldPrepared[gi];
                    netsJson.push_back(std::move(netEvent));
                    for (int bn : poolBlockers[gi][size_t(ci)]) blockersJson.push_back(bn);
                    size_t emit = 0;
                    for (Resource r : poolContested[gi][size_t(ci)]) {
                        if (emit++ >= 64) break;
                        contestedJson.push_back(static_cast<uint64_t>(r));
                    }
                }
                ev["active_exchange"] = activeExchange;
                ev["exchange_desire_selected"] = desireUsed;
                ev["exchange_reverse_selected"] = reverseUsed;
                ev["nets"] = std::move(netsJson);
                ev["blockers"] = std::move(blockersJson);
                ev["contested_resources"] = std::move(contestedJson);
                writeExchangeEvent(ev);
                if (activeExchange) ++fbExchangeActiveGroups;
                const double fbGroupSeconds = secondsSince(fbGroupStart);
                const double fbGroupGain = std::max(0.0, currentCost - solution.objective);
                for (size_t gi = 0; gi < group.size(); ++gi) {
                    const int ci = solution.chosen[gi];
                    if (ci < 0 || ci >= int(pools[gi].size())) continue;
                    const auto& chosen = pools[gi][size_t(ci)];
                    corouteRecordStage4Sample(group[gi], chosen, oldPrepared[gi]->cost(),
                        chosen->cost(), true, false, "stage4_feedback_exchange",
                        fbGroupSeconds, fbGroupGain);
                }
            }
            // Incremental repair feedback on changed group nets: retry strict
            // maze with updated dynamic prices; only improvements are accepted.
            for (size_t gi = 0; gi < group.size(); ++gi) {
                if (fbDeadline.expired()) break;
                const int net = group[gi];
                if (!state[net].prepared) continue;
                if (nextPrepared[gi] == oldPrepared[gi]) continue;
                ++fbExchangeRepairAttempts;
                if (mazeAttempt(net, fbDeadline)) ++fbExchangeRepairAccepted;
            }
            saveBest();
        }
        corouteStage4FeedbackSeconds = secondsSince(fbStart);
        report["coroute_stage4_feedback_seconds"] = corouteStage4FeedbackSeconds;
        report["coroute_feedback_exchange_groups_committed"] = fbExchangeGroupsCommitted;
        report["coroute_feedback_exchange_nets_changed"] = fbExchangeNetsChanged;
        report["coroute_feedback_exchange_repair_attempts"] = fbExchangeRepairAttempts;
        report["coroute_feedback_exchange_repair_accepted"] = fbExchangeRepairAccepted;
        report["coroute_feedback_exchange_active_groups"] = fbExchangeActiveGroups;
        report["coroute_feedback_repeat_states_skipped"] = corouteFeedbackRepeatedStates;
        report["coroute_stage4_repeat_states_skipped"] =
            corouteFstRepeatedStates + corouteFeedbackRepeatedStates +
            report.value("reconnect_repeat_states_skipped", size_t(0));
    }

    // Portal-cut FLUTE realization: optimize XY topology inside each die-local
    // component, then realize its layers with the same joint DP.  HBT edges and
    // sites are fixed outside every subproblem, so accepted candidates cannot
    // create a new HBT conflict or a die-blind FLUTE ordering problem.
    if (corouteActive && cfg.value("component_flute_dp", false)) {
        const auto componentStart = Clock::now();
        size_t considered = 0, attempted = 0, solved = 0, candidateComponents = 0;
        size_t buildFailed = 0, qualityRejected = 0, commitRejected = 0;
        size_t acceptedNets = 0, acceptedComponents = 0, dagNodes = 0, hpwlSkipped = 0;
        size_t recoveredNets = 0, recoveredComponents = 0, recoveryAttempts = 0;
        double wireSaved = 0.0, costSaved = 0.0;
        long long viaSaved = 0, hbtSaved = 0;
        std::string stopReason = "COMPLETED";
        double componentPrepWall = 0.0, componentSolveWall = 0.0,
               componentCommitWall = 0.0, componentSaveWall = 0.0;
        bool incomplete = graph->overflowSquared() > 1e-20;
        for (const auto& st : state) if (!st.prepared) { incomplete = true; break; }
        if (incomplete) {
            stopReason = "INCOMPLETE_INPUT";
        } else {
            graph->capacityPolicy(CapacityPolicy::JDAGFinalStrict);
            graph->setThreadSearchPrices(Occupancy{});
            const auto componentPrepStart = Clock::now();
            const int componentThreads = std::max(1, std::min(64,
                cfg.value("component_flute_dp_threads", Json(1)).get<int>()));
            const int componentPrepThreads = std::max(1, std::min(componentThreads,
                cfg.value("component_flute_dp_prep_threads",
                          Json(componentThreads)).get<int>()));
            const int maxComponents = std::max(1,
                cfg.value("component_flute_dp_max_components", Json(500)).get<int>());
            const int minPins = std::max(2,
                cfg.value("component_flute_dp_min_pins", Json(3)).get<int>());
            const int maxPins = std::max(minPins,
                cfg.value("component_flute_dp_max_pins", Json(64)).get<int>());
            const double minGap = std::max(0.0,
                cfg.value("component_flute_dp_min_gap", Json(0.05)).get<double>());
            auto worse = [](const DieComponent& a, const DieComponent& b) {
                return a.gap > b.gap;
            };
            std::priority_queue<DieComponent, std::vector<DieComponent>, decltype(worse)> pool(worse);
            std::vector<int> prepNets;
            prepNets.reserve(order.size());
            for (int net : order)
                if (state[net].prepared && state[net].route) prepNets.push_back(net);
            std::unique_ptr<ReusableParallelFor> prepPool;
            if (componentPrepThreads > 1)
                prepPool.reset(new ReusableParallelFor(componentPrepThreads));
            const int prepBlock = std::max(1,
                cfg.value("component_flute_dp_prep_block", Json(4096)).get<int>());
            for (size_t blockBegin = 0; blockBegin < prepNets.size();
                 blockBegin += size_t(prepBlock)) {
                const int count = int(std::min(size_t(prepBlock),
                                               prepNets.size() - blockBegin));
                struct ScreenPart {
                    std::vector<DieComponent> passed;
                    long long considered = 0, hpwlSkipped = 0, buildFailed = 0;
                };
                std::vector<ScreenPart> parts(static_cast<size_t>(count));
                auto screenTask = [&](int i) {
                    const int net = prepNets[blockBegin + size_t(i)];
                    auto& part = parts[size_t(i)];
                    std::vector<DieComponent> components;
                    try {
                        components = decomposeDieComponents(
                            *graph, net, *state[net].route);
                    } catch (const std::exception&) {
                        ++part.buildFailed;
                        return;
                    }
                    for (auto& component : components) {
                        const int pins = int(component.terminals.size());
                        if (pins < minPins || pins > maxPins || component.edges.empty()) continue;
                        ++part.considered;
                        try {
                            // FLUTE's projected tree length is bounded below by the
                            // half-perimeter of its terminal bounding box.  When the
                            // incumbent already beats that bound by less than the
                            // requested gap, no FLUTE call can enter the pool.
                            int64_t loX = INT64_MAX, loY = INT64_MAX;
                            int64_t hiX = INT64_MIN, hiY = INT64_MIN;
                            for (const auto& terminal : component.terminals) {
                                const XY xy = graph->center(terminal.front());
                                loX = std::min(loX, xy[0]); hiX = std::max(hiX, xy[0]);
                                loY = std::min(loY, xy[1]); hiY = std::max(hiY, xy[1]);
                            }
                            const int64_t rangeSum = (hiX - loX) + (hiY - loY);
                            const bool unquantized = rangeSum >= 0 &&
                                (rangeSum + 2) * int64_t(pins) <= INT64_C(2000000000);
                            const double hpwl = double(rangeSum) / (2.0 * graph->model.units);
                            if (unquantized && component.wire - hpwl <= minGap) {
                                ++part.hpwlSkipped;
                                continue;
                            }
                            component.fluteWire =
                                fluteWireLengthForTerminals(*graph, component.terminals);
                            component.gap = component.wire - component.fluteWire;
                            if (!(component.gap > minGap)) continue;
                            part.passed.push_back(std::move(component));
                        } catch (const std::exception&) {
                            ++part.buildFailed;
                        }
                    }
                };
                if (prepPool) prepPool->run(count, screenTask);
                else for (int i = 0; i < count; ++i) screenTask(i);
                for (int i = 0; i < count; ++i) {
                    auto& part = parts[size_t(i)];
                    considered += part.considered;
                    hpwlSkipped += part.hpwlSkipped;
                    buildFailed += part.buildFailed;
                    for (auto& component : part.passed) {
                        if (int(pool.size()) < maxComponents) {
                            pool.push(std::move(component));
                        } else if (component.gap > pool.top().gap) {
                            pool.pop();
                            pool.push(std::move(component));
                        }
                    }
                }
            }
            std::vector<DieComponent> work;
            work.reserve(pool.size());
            while (!pool.empty()) {
                work.push_back(pool.top());
                pool.pop();
            }
            std::stable_sort(work.begin(), work.end(), [](const DieComponent& a,
                                                           const DieComponent& b) {
                return a.gap > b.gap || (a.gap == b.gap && a.net < b.net) ||
                       (a.gap == b.gap && a.net == b.net && a.id < b.id);
            });
            // Only the selected top components need a full projected FLUTE
            // topology (tree + adjacency) for the portal DAG.
            for (auto& component : work)
                component.topology = projectTopologyForTerminals(*graph,
                                                                 component.terminals);
            componentPrepWall = secondsSince(componentPrepStart);
            const double seconds = positive(cfg, "component_flute_dp_seconds", 20.0);
            Deadline deadline(seconds);
            const uint64_t maxChecks = std::max<uint64_t>(1,
                cfg.value("component_flute_dp_max_checks", Json(2000000)).get<uint64_t>());
            if (componentThreads == 1) deadline.limitChecks(maxChecks);
            struct BuiltComponent {
                Edges oldEdges, newEdges;
                double oldWire = 0.0, oldCost = 0.0, newWire = 0.0, newCost = 0.0;
            };
            struct BuildResult {
                bool started = false, solved = false, failed = false;
                bool rejected = false, timeout = false, hasCandidate = false;
                size_t dagNodes = 0;
                int net = -1;
                Counters counters;
                BuiltComponent built;
            };
            std::vector<BuildResult> results(work.size());
            const auto componentSolveStart = Clock::now();
            parallelFor(int(work.size()), componentThreads, [&](int index) {
                const auto& component = work[index];
                auto& result = results[index];
                result.net = component.net;
                if (deadline.expired() ||
                    (componentThreads == 1 && deadline.checks() >= maxChecks)) {
                    result.timeout = true;
                    return;
                }
                result.started = true;
                graph->setThreadSearchPrices(Occupancy{});
                try {
                    const auto view = graph->readView(component.net);
                    PortalDAG dag = buildPortalDAG(*graph, component.net, *component.topology,
                        0, 0, &view, deadline, nullptr, &component.terminals,
                        size_t(std::max(1, cfg.value("component_flute_dp_max_nodes", Json(50000)).get<int>())));
                    result.dagNodes = dag.nodes.size();
                    JdagSolver solver(*graph, component.net, &view, deadline, config.dp,
                                      result.counters);
                    DagSolution solution = solver.solve(dag);
                    if (!solution.solved) { result.failed = true; }
                    else {
                        result.solved = true;
                        const PathQuality oldQuality = graph->physicalQuality(component.edges);
                        const PathQuality nextQuality = graph->physicalQuality(solution.route.edges);
                        if (!(nextQuality.wire + 1e-7 < oldQuality.wire &&
                              nextQuality.cost + 1e-7 < oldQuality.cost)) {
                            result.rejected = true;
                        } else {
                            result.built.oldEdges = component.edges;
                            result.built.newEdges = std::move(solution.route.edges);
                            result.built.oldWire = oldQuality.wire;
                            result.built.oldCost = oldQuality.cost;
                            result.built.newWire = nextQuality.wire;
                            result.built.newCost = nextQuality.cost;
                            result.hasCandidate = true;
                        }
                    }
                } catch (const DAGWorkLimit&) {
                    result.failed = true;
                } catch (const SearchTimeout&) {
                    result.timeout = true;
                } catch (const std::exception&) {
                    result.failed = true;
                }
                graph->clearThreadSearchPrices();
            });
            componentSolveWall = secondsSince(componentSolveStart);
            const auto componentCommitStart = Clock::now();
            std::map<int, std::vector<BuiltComponent>> candidates;
            bool sawTimeout = false;
            for (auto& result : results) {
                if (result.started) ++attempted;
                mergeCounters(counters, result.counters);
                dagNodes += result.dagNodes;
                if (result.solved) ++solved;
                if (result.failed) ++buildFailed;
                if (result.rejected) ++qualityRejected;
                if (result.timeout) sawTimeout = true;
                if (result.hasCandidate) {
                    candidates[result.net].push_back(std::move(result.built));
                    ++candidateComponents;
                }
            }
            if (sawTimeout)
                stopReason = componentThreads == 1 && deadline.checks() >= maxChecks
                    ? "WORK_LIMIT" : "TIME_LIMIT";
            if (stopReason == "COMPLETED" && int(work.size()) == maxComponents)
                stopReason = "COMPONENT_LIMIT";
            report["component_dp_threads"] = componentThreads;
            const size_t maxViaGrowth = size_t(std::max(0,
                cfg.value("component_flute_dp_max_via_growth", Json(1000000)).get<int>()));
            const size_t maxRecovery = size_t(std::max(0,
                cfg.value("component_flute_dp_recovery_max", Json(4)).get<int>()));
            auto commitComponents = [&](int net,
                    const std::vector<const BuiltComponent*>& selection) -> bool {
                Route combined = *state[net].route;
                for (const BuiltComponent* candidate : selection) {
                    for (const auto& edge : candidate->oldEdges) combined.edges.erase(edge);
                    combined.edges.insert(candidate->newEdges.begin(), candidate->newEdges.end());
                }
                if (!normalizeRoute(*graph, net, combined)) return false;
                const auto& incumbent = state[net].prepared;
                const PathQuality quality = graph->physicalQuality(combined.edges);
                if (!(quality.wire + 1e-7 < incumbent->wirelength() &&
                      quality.cost + 1e-7 < incumbent->cost() &&
                      quality.hbt.size() <= incumbent->hbtSites().size() &&
                      quality.vias <= incumbent->vias() + maxViaGrowth)) return false;
                try {
                    const auto view = graph->readView(net);
                    PreparedRoute prepared = graph->prepareRoute(net, combined);
                    graph->validatePrepared(net, combined, prepared, &view);
                    if (!graph->replacePrepared(net, prepared)) return false;
                    wireSaved += incumbent->wirelength() - prepared->wirelength();
                    viaSaved += static_cast<long long>(incumbent->vias()) -
                                static_cast<long long>(prepared->vias());
                    hbtSaved += static_cast<long long>(incumbent->hbtSites().size()) -
                                static_cast<long long>(prepared->hbtSites().size());
                    costSaved += incumbent->cost() - prepared->cost();
                    state[net].route = std::make_shared<Route>(std::move(combined));
                    state[net].prepared = prepared;
                    state[net].method = "portal_cut_flute_dp";
                    state[net].reason.clear();
                    acceptedComponents += selection.size();
                    return true;
                } catch (const std::exception&) {
                    return false;
                }
            };
            std::vector<int> candidateNets;
            candidateNets.reserve(candidates.size());
            for (int net : order) {
                const auto found = candidates.find(net);
                if (found != candidates.end() && !found->second.empty())
                    candidateNets.push_back(net);
            }
            const int commitBatch = std::max(1,
                cfg.value("component_flute_dp_commit_batch",
                          Json(componentThreads == 1 ? 1 : 32)).get<int>());
            std::unique_ptr<ReusableParallelFor> componentCommitPool;
            if (componentThreads > 1)
                componentCommitPool.reset(new ReusableParallelFor(componentThreads));
            struct BuiltSelection {
                bool built = false;
                Route route{{0, 0, 0}, {}};
                PreparedRoute prepared;
            };
            auto tryCommitBatch = [&](size_t batchBegin, int batchCount) {
                std::vector<BuiltSelection> builds(static_cast<size_t>(batchCount));
                auto buildTask = [&](int index) {
                    const int net = candidateNets[batchBegin + size_t(index)];
                    const auto& found = candidates.find(net)->second;
                    auto& build = builds[size_t(index)];
                    Route combined = *state[net].route;
                    for (const auto& candidate : found) {
                        for (const auto& edge : candidate.oldEdges) combined.edges.erase(edge);
                        combined.edges.insert(candidate.newEdges.begin(), candidate.newEdges.end());
                    }
                    if (!normalizeRoute(*graph, net, combined)) return;
                    const auto& incumbent = state[net].prepared;
                    const PathQuality quality = graph->physicalQuality(combined.edges);
                    if (!(quality.wire + 1e-7 < incumbent->wirelength() &&
                          quality.cost + 1e-7 < incumbent->cost() &&
                          quality.hbt.size() <= incumbent->hbtSites().size() &&
                          quality.vias <= incumbent->vias() + maxViaGrowth)) return;
                    try {
                        const auto view = graph->readView(net);
                        PreparedRoute prepared = graph->prepareRoute(net, combined);
                        graph->validatePrepared(net, combined, prepared, &view);
                        build.route = std::move(combined);
                        build.prepared = std::move(prepared);
                        build.built = true;
                    } catch (const std::exception&) {
                    }
                };
                if (componentCommitPool) componentCommitPool->run(batchCount, buildTask);
                else for (int i = 0; i < batchCount; ++i) buildTask(i);
                for (int index = 0; index < batchCount; ++index) {
                    const int net = candidateNets[batchBegin + size_t(index)];
                    const auto& found = candidates.find(net)->second;
                    auto& build = builds[size_t(index)];
                    bool anyAccepted = false;
                    if (build.built && graph->replacePrepared(net, build.prepared)) {
                        const auto& incumbent = state[net].prepared;
                        wireSaved += incumbent->wirelength() - build.prepared->wirelength();
                        viaSaved += static_cast<long long>(incumbent->vias()) -
                                    static_cast<long long>(build.prepared->vias());
                        hbtSaved += static_cast<long long>(incumbent->hbtSites().size()) -
                                    static_cast<long long>(build.prepared->hbtSites().size());
                        costSaved += incumbent->cost() - build.prepared->cost();
                        state[net].route = std::make_shared<Route>(std::move(build.route));
                        state[net].prepared = build.prepared;
                        state[net].method = "portal_cut_flute_dp";
                        state[net].reason.clear();
                        acceptedComponents += found.size();
                        anyAccepted = true;
                    }
                    if (!anyAccepted) {
                        ++commitRejected;
                        if (found.size() > 1) {
                            std::vector<const BuiltComponent*> selection;
                            selection.reserve(found.size());
                            for (const auto& candidate : found) selection.push_back(&candidate);
                            std::stable_sort(selection.begin(), selection.end(),
                                [](const BuiltComponent* a, const BuiltComponent* b) {
                                    return a->oldWire - a->newWire > b->oldWire - b->newWire;
                                });
                            size_t recovered = 0, attempts = 0;
                            for (const BuiltComponent* candidate : selection) {
                                if (attempts >= maxRecovery) break;
                                ++attempts;
                                ++recoveryAttempts;
                                if (commitComponents(net, {candidate})) ++recovered;
                            }
                            if (recovered) {
                                ++recoveredNets;
                                recoveredComponents += recovered;
                                anyAccepted = true;
                            }
                        }
                    }
                    if (anyAccepted) ++acceptedNets;
                }
            };
            for (size_t batchBegin = 0; batchBegin < candidateNets.size();
                 batchBegin += size_t(commitBatch)) {
                const int batchCount = int(std::min(size_t(commitBatch),
                                                    candidateNets.size() - batchBegin));
                tryCommitBatch(batchBegin, batchCount);
            }
            componentCommitWall = secondsSince(componentCommitStart);
            graph->clearThreadSearchPrices();
            const auto componentSaveStart = Clock::now();
            saveBest();
            componentSaveWall = secondsSince(componentSaveStart);
        }
        report["component_dp_seconds"] = secondsSince(componentStart);
        report["component_dp_considered"] = considered;
        report["component_dp_attempted"] = attempted;
        report["component_dp_solved"] = solved;
        report["component_dp_candidate_components"] = candidateComponents;
        report["component_dp_accepted_nets"] = acceptedNets;
        report["component_dp_accepted_components"] = acceptedComponents;
        report["component_dp_recovered_nets"] = recoveredNets;
        report["component_dp_recovered_components"] = recoveredComponents;
        report["component_dp_recovery_attempts"] = recoveryAttempts;
        report["component_dp_build_failed"] = buildFailed;
        report["component_dp_quality_rejected"] = qualityRejected;
        report["component_dp_commit_rejected"] = commitRejected;
        report["component_dp_dag_nodes"] = dagNodes;
        report["component_dp_hpwl_skipped"] = hpwlSkipped;
        report["component_dp_wire_saved"] = wireSaved;
        report["component_dp_via_saved"] = viaSaved;
        report["component_dp_hbt_saved"] = hbtSaved;
        report["component_dp_cost_saved"] = costSaved;
        report["component_dp_stop_reason"] = stopReason;
        report["component_dp_prep_wall_seconds"] = componentPrepWall;
        report["component_dp_solve_wall_seconds"] = componentSolveWall;
        report["component_dp_commit_wall_seconds"] = componentCommitWall;
        report["component_dp_save_wall_seconds"] = componentSaveWall;
    }

    // Realization-space layer/access refinement.  This is deliberately after
    // completion and the legacy refinements: the DP sees a complete, stable
    // owner/resource graph instead of optimizing against a partial ledger.
    if (corouteActive && cfg.value("realization_layer_dp", false)) {
        const auto realizationStart = Clock::now();
        size_t attempted = 0, solved = 0, accepted = 0;
        size_t buildFailed = 0, solveFailed = 0, validationRejected = 0;
        size_t qualityRejected = 0, commitRejected = 0;
        size_t dagNodes = 0, wireArcs = 0, pinAccess = 0;
        double wireSaved = 0.0, costSaved = 0.0;
        long long viaSaved = 0, hbtSaved = 0;
        std::string stopReason = "COMPLETED";
        double realizationPrepWall = 0.0, realizationComputeWall = 0.0,
               realizationCommitWall = 0.0, realizationSaveWall = 0.0;
        size_t realizationBatches = 0;
        bool incomplete = graph->overflowSquared() > 1e-20;
        for (const auto& st : state) if (!st.prepared) { incomplete = true; break; }
        if (incomplete) {
            stopReason = "INCOMPLETE_INPUT";
        } else {
            const auto realizationPrepStart = Clock::now();
            graph->capacityPolicy(CapacityPolicy::JDAGFinalStrict);
            // Optimize the physical realization rather than the current search
            // prices.  Group/resource exchanges remain separate later stages.
            graph->setThreadSearchPrices(Occupancy{});
            std::vector<std::pair<size_t, int>> work;
            for (int net : order) {
                if (!state[net].prepared || !state[net].route) continue;
                if (state[net].prepared->vias() == 0) continue;
                work.emplace_back(state[net].prepared->vias(), net);
            }
            std::stable_sort(work.begin(), work.end(), [](const auto& a, const auto& b) {
                return a.first > b.first || (a.first == b.first && a.second < b.second);
            });
            const int maxNets = std::max(1,
                cfg.value("realization_layer_dp_max_nets", Json(2000)).get<int>());
            const bool netLimited = int(work.size()) > maxNets;
            if (netLimited) work.resize(size_t(maxNets));
            const double seconds = positive(cfg, "realization_layer_dp_seconds", 20.0);
            Deadline deadline(seconds);
            realizationPrepWall = secondsSince(realizationPrepStart);
            const uint64_t maxChecks = std::max<uint64_t>(1,
                cfg.value("realization_layer_dp_max_checks", Json(4000000)).get<uint64_t>());
            const int realizationThreads = std::max(1, std::min(64,
                cfg.value("realization_layer_dp_threads", Json(1)).get<int>()));
            if (realizationThreads == 1) deadline.limitChecks(maxChecks);
            std::unique_ptr<ReusableParallelFor> realizationPool;
            if (realizationThreads > 1)
                realizationPool.reset(new ReusableParallelFor(realizationThreads));
            struct RealizationResult {
                bool started = false, solved = false, buildFailed = false, solveFailed = false;
                bool validationRejected = false, qualityRejected = false, timeout = false;
                bool hasCandidate = false;
                size_t dagNodes = 0, wireArcs = 0, pinAccess = 0;
                Counters counters;
                Route route{{0, 0, 0}, {}};
                PreparedRoute prepared;
                double proxy = jdag::infinity;
            };
            for (size_t batchBegin = 0; batchBegin < work.size() && stopReason == "COMPLETED";
                 batchBegin += size_t(realizationThreads)) {
                if (deadline.expired()) { stopReason = "TIME_LIMIT"; break; }
                const int batchSize = int(std::min(size_t(realizationThreads),
                                                   work.size() - batchBegin));
                ++realizationBatches;
                std::vector<RealizationResult> results(static_cast<size_t>(batchSize));
                const auto realizationComputeStart = Clock::now();
                realizationPool->run(batchSize, [&](int index) {
                    const int net = work[batchBegin + size_t(index)].second;
                    auto& result = results[index];
                    if (deadline.expired() ||
                        (realizationThreads == 1 && deadline.checks() >= maxChecks)) {
                        result.timeout = true;
                        return;
                    }
                    result.started = true;
                    graph->setThreadSearchPrices(Occupancy{});
                    try {
                        const auto view = graph->readView(net);
                        PortalDAG dag;
                        RealizationDagStats dagStats;
                        std::string reason;
                        if (!buildRealizationDag(*graph, net, *state[net].route,
                                                 dag, dagStats, reason)) {
                            result.buildFailed = true;
                        } else {
                            result.dagNodes = dagStats.dagNodes;
                            result.wireArcs = dagStats.wireArcs;
                            result.pinAccess = dagStats.pinAccess;
                            JdagSolver solver(*graph, net, &view, deadline, config.dp,
                                              result.counters, false);
                            DagSolution solution = solver.solve(dag);
                            if (!solution.solved) {
                                result.solveFailed = true;
                            } else {
                                result.solved = true;
                                if (!normalizeRoute(*graph, net, solution.route)) {
                                    result.solveFailed = true;
                                } else {
                                    const auto& incumbent = state[net].prepared;
                                    const PathQuality compact =
                                        graph->physicalQuality(solution.route.edges);
                                    const bool physicalImprovement =
                                        compact.wire + 1e-9 < incumbent->wirelength() ||
                                        compact.vias < incumbent->vias() ||
                                        compact.hbt.size() < incumbent->hbtSites().size();
                                    const bool pareto =
                                        compact.wire <= incumbent->wirelength() + 1e-9 &&
                                        compact.vias <= incumbent->vias() &&
                                        compact.hbt.size() <= incumbent->hbtSites().size() &&
                                        compact.cost + 1e-7 < incumbent->cost() &&
                                        physicalImprovement;
                                    if (!pareto) {
                                        result.qualityRejected = true;
                                    } else {
                                        try {
                                            result.prepared = graph->prepareRoute(net, solution.route);
                                            graph->validatePrepared(net, solution.route,
                                                                    result.prepared, &view);
                                            result.route = std::move(solution.route);
                                            result.proxy = solution.proxy;
                                            result.hasCandidate = true;
                                        } catch (const std::exception&) {
                                            result.validationRejected = true;
                                        }
                                    }
                                }
                            }
                        }
                    } catch (const DAGWorkLimit&) {
                        result.buildFailed = true;
                    } catch (const SearchTimeout&) {
                        result.timeout = true;
                    } catch (const std::exception&) {
                        result.solveFailed = true;
                    }
                    graph->clearThreadSearchPrices();
                });
                realizationComputeWall += secondsSince(realizationComputeStart);
                const auto realizationCommitStart = Clock::now();
                bool sawTimeout = false;
                for (auto& result : results) {
                    if (result.started) ++attempted;
                    mergeCounters(counters, result.counters);
                    dagNodes += result.dagNodes;
                    wireArcs += result.wireArcs;
                    pinAccess += result.pinAccess;
                    if (result.solved) ++solved;
                    if (result.buildFailed) ++buildFailed;
                    if (result.solveFailed) ++solveFailed;
                    if (result.validationRejected) ++validationRejected;
                    if (result.qualityRejected) ++qualityRejected;
                    if (result.timeout) sawTimeout = true;
                    if (!result.hasCandidate) continue;
                }
                // Commit in deterministic work order.  A batch shares a read
                // snapshot, but every replacement is checked against the live
                // ledger, so earlier commits in the same batch cannot be violated.
                for (size_t index = 0; index < results.size(); ++index) {
                    auto& result = results[index];
                    if (!result.hasCandidate) continue;
                    const int net = work[batchBegin + index].second;
                    const auto& incumbent = state[net].prepared;
                    if (!graph->replacePrepared(net, result.prepared)) {
                        ++commitRejected;
                        continue;
                    }
                    wireSaved += incumbent->wirelength() - result.prepared->wirelength();
                    viaSaved += static_cast<long long>(incumbent->vias()) -
                                static_cast<long long>(result.prepared->vias());
                    hbtSaved += static_cast<long long>(incumbent->hbtSites().size()) -
                                static_cast<long long>(result.prepared->hbtSites().size());
                    costSaved += incumbent->cost() - result.prepared->cost();
                    state[net].route = std::make_shared<Route>(std::move(result.route));
                    state[net].prepared = result.prepared;
                    state[net].method = "realization_layer_dp";
                    state[net].proxy = result.proxy;
                    state[net].reason.clear();
                    ++accepted;
                }
                realizationCommitWall += secondsSince(realizationCommitStart);
                if (sawTimeout) {
                    stopReason = realizationThreads == 1 && deadline.checks() >= maxChecks
                        ? "WORK_LIMIT" : "TIME_LIMIT";
                }
            }
            if (stopReason == "COMPLETED" && netLimited) stopReason = "NET_LIMIT";
            report["realization_dp_threads"] = realizationThreads;
            graph->clearThreadSearchPrices();
            const auto realizationSaveStart = Clock::now();
            saveBest();
            realizationSaveWall = secondsSince(realizationSaveStart);
        }
        report["realization_dp_seconds"] = secondsSince(realizationStart);
        report["realization_dp_attempted"] = attempted;
        report["realization_dp_solved"] = solved;
        report["realization_dp_accepted"] = accepted;
        report["realization_dp_build_failed"] = buildFailed;
        report["realization_dp_solve_failed"] = solveFailed;
        report["realization_dp_validation_rejected"] = validationRejected;
        report["realization_dp_quality_rejected"] = qualityRejected;
        report["realization_dp_commit_rejected"] = commitRejected;
        report["realization_dp_dag_nodes"] = dagNodes;
        report["realization_dp_wire_arcs"] = wireArcs;
        report["realization_dp_pin_access"] = pinAccess;
        report["realization_dp_wire_saved"] = wireSaved;
        report["realization_dp_via_saved"] = viaSaved;
        report["realization_dp_hbt_saved"] = hbtSaved;
        report["realization_dp_cost_saved"] = costSaved;
        report["realization_dp_stop_reason"] = stopReason;
        report["realization_dp_prep_wall_seconds"] = realizationPrepWall;
        report["realization_dp_compute_wall_seconds"] = realizationComputeWall;
        report["realization_dp_commit_wall_seconds"] = realizationCommitWall;
        report["realization_dp_save_wall_seconds"] = realizationSaveWall;
        report["realization_dp_batches"] = realizationBatches;
    }

    // Final safety fallback: only runs if any net is still unrouted or any
    // resource is still over capacity (normally zero work after Stage4).
    if (corouteActive) {
        bool incomplete = graph->overflowSquared() > 1e-20;
        for (const auto& st : state) if (!st.prepared) { incomplete = true; break; }
        if (incomplete) {
            const auto finalStart = Clock::now();
            graph->capacityPolicy(CapacityPolicy::JDAGFinalStrict);
            graph->enableStage3CapacityCache();
            graph->setDeferGridDemand(true);
            const double legacyBudget = std::max(0.5,
                cfg.value("jdag_repair_seconds", Json(30.0)).get<double>());
            Deadline finalDeadline(legacyBudget);
            for (int pass = 0; pass < 8 && !finalDeadline.expired(); ++pass) {
                std::vector<int> work;
                for (int net : order) if (!state[net].prepared) work.push_back(net);
                for (int net : order)
                    if (state[net].prepared && pressured(*graph, state[net]))
                        work.push_back(net);
                if (work.empty()) break;
                bool changed = false;
                for (int net : work) {
                    if (finalDeadline.expired()) break;
                    if (mazeAttempt(net, finalDeadline)) changed = true;
                }
                if (!changed) break;
            }
            graph->setDeferGridDemand(false);
            graph->synchronizeGridDemand();
            report["coroute_final_repair_seconds"] = secondsSince(finalStart);
            saveBest();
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
    size_t hbtConflictCount = 0, illegalHbtCount = 0;
    {
        std::map<int, std::set<int>> siteUsers;
        for (int net = 0; net < int(state.size()); ++net) {
            if (!state[net].route) continue;
            std::set<int> userSites;
            for (const auto& e : state[net].route->edges) {
                if (e.type != GREdgeType::HBT) continue;
                if (!graph->physicalEdge(net, e)) ++illegalHbtCount;
                const auto siteIt = graph->sites.find(e.site);
                if (siteIt == graph->sites.end() ||
                    (siteIt->second.owner >= 0 && siteIt->second.owner != net))
                    ++illegalHbtCount;
                userSites.insert(e.site);
            }
            for (int site : userSites) siteUsers[site].insert(net);
        }
        for (const auto& item : siteUsers)
            if (item.second.size() > 1) ++hbtConflictCount;
    }
    report["hbt_conflict_count"] = hbtConflictCount;
    report["illegal_hbt_count"] = illegalHbtCount;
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
    report["normalize_access_refinement"] = accessRefinementProfile();
    report["dp_attach_seconds"] = counters.attachSeconds;
    report["dp_core_seconds"] = counters.dpCoreSeconds;
    report["guide_output_seconds"] = outputSeconds;
    const double moduleSeconds = initializationSeconds + fluteSeconds + dagBuildSeconds +
        dpSeconds + traceSeconds + validationSeconds + commitSeconds + mazeSeconds;
    report["module_worker_seconds"] = moduleSeconds;
    if (corouteActive) {
        const double subtreeSeconds = report.count("coroute_stage4_subtree_seconds")
            ? report["coroute_stage4_subtree_seconds"].get<double>() : 0.0;
        const double finalRepairSeconds = report.count("coroute_final_repair_seconds")
            ? report["coroute_final_repair_seconds"].get<double>() : 0.0;
        const double realizationSeconds = report.count("realization_dp_seconds")
            ? report["realization_dp_seconds"].get<double>() : 0.0;
        const double componentSeconds = report.count("component_dp_seconds")
            ? report["component_dp_seconds"].get<double>() : 0.0;
        const double stage4Total = subtreeSeconds + corouteStage4CompletionSeconds +
                                   corouteStage4FeedbackSeconds + componentSeconds +
                                   realizationSeconds + finalRepairSeconds;
        report["coroute_stage4_seconds"] = stage4Total;
        report["coroute_stage4_feedback_seconds"] = corouteStage4FeedbackSeconds;
        if (!report.count("coroute_final_repair_seconds"))
            report["coroute_final_repair_seconds"] = 0.0;
        if (!report.count("coroute_feedback_exchange_groups_committed")) {
            report["coroute_feedback_exchange_groups_committed"] = 0;
            report["coroute_feedback_exchange_nets_changed"] = 0;
            report["coroute_feedback_exchange_repair_attempts"] = 0;
            report["coroute_feedback_exchange_repair_accepted"] = 0;
            report["coroute_feedback_exchange_active_groups"] = 0;
        }
        report["global_routing_seconds"] = routingWallSeconds;
        report["coroute_total_seconds"] = corouteInitialRouteSeconds +
            corouteStage1PrepSeconds + corouteStage2Seconds + corouteStage3Seconds +
            stage4Total;
        report["coroute_dynamic_price_updates"] = coroutePrices.updates;
        report["coroute_dynamic_priced_resources"] = coroutePrices.pricedResources;
        report["coroute_dynamic_price_max"] = coroutePrices.maxPrice;
        report["coroute_dynamic_scan_seconds"] = coroutePrices.lastUpdateSeconds;
        report["coroute_exchange_committed_groups"] = corouteExchangeCommittedGroups;
        report["coroute_exchange_committed_nets_changed"] =
            corouteExchangeCommittedNetsChanged;
        report["coroute_exchange_desires_total"] = corouteExchangeStats.desires;
        report["coroute_exchange_reverse_calls_total"] = corouteExchangeStats.reverseCalls;
        report["coroute_exchange_reverse_candidates_total"] = corouteExchangeStats.reverseCandidates;
        report["coroute_exchange_candidate_builds_total"] = corouteExchangeStats.candidateBuilds;
        report["timing_scope"] =
            "F2F-CoRoute collaborative router: routing_total_seconds/routing_wall_seconds "
            "and global_routing_seconds are the same wall time from router entry through "
            "the final commit, excluding guide output and input import; coroute_total_seconds "
            "sums the explicit initial-route, Stage-1 prep, Stage-2, Stage-3 and Stage-4 "
            "(completion/polish, subtree/reconnect, feedback exchange, component FLUTE-DP, realization DP and final repair) walls";
    } else {
        report["global_routing_seconds"] = threadCount > 1 ? routingWallSeconds : moduleSeconds;
        report["timing_scope"] = threadCount > 1
            ? "global_routing_seconds is wall time from router entry through the final commit; "
              "module_worker_seconds sums per-worker candidate time and may exceed wall time"
            : "global_routing_seconds sums flat module timers; walls of phases measured "
              "separately (local pattern pass, pre-Stage-3 fallback) and ordering overhead "
              "are not included; routing_total_seconds is wall time from router entry "
              "through the final commit, excluding guide output and input import";
    }
    report["routing_total_seconds"] = routingWallSeconds;
    report["routing_wall_seconds"] = routingWallSeconds;
    report["process_wall_seconds"] = processWall;
    if (!report.count("coroute_stage4_subtree_seconds")) report["coroute_stage4_subtree_seconds"] = 0.0;
    {
        size_t finalDual = 0, finalBorrow = 0, finalJoint = 0, finalFst = 0, finalReconnect = 0;
        size_t finalFeedbackExchange = 0, finalRealization = 0, finalComponent = 0;
        size_t finalLocalPattern = 0, finalJointDp = 0, finalMaze = 0, finalFallback = 0;
        for (const auto& st : state) {
            if (st.method == "coroute_dual_forest") ++finalDual;
            else if (st.method == "coroute_die_borrow") ++finalBorrow;
            else if (st.method == "coroute_joint_assignment") ++finalJoint;
            else if (st.method == "coroute_incremental_reconnect") ++finalReconnect;
            else if (st.method == "coroute_feedback_exchange") ++finalFeedbackExchange;
            else if (st.method == "flute_steiner_refine") ++finalFst;
            else if (st.method == "portal_cut_flute_dp") ++finalComponent;
            else if (st.method == "realization_layer_dp") ++finalRealization;
            else if (st.method == "local_pattern") ++finalLocalPattern;
            else if (st.method == "joint_DP_stage1" || st.method == "joint_DP_stage2" ||
                     st.method == "joint_DP_hbt_local" || st.method == "joint_DP_hbt_adaptive" ||
                     st.method == "joint_DP_hbt_probe") ++finalJointDp;
            else if (st.method == "sparse_maze") ++finalMaze;
            else if (!st.method.empty()) ++finalFallback;
        }
        Json methods = Json::object();
        methods["local_pattern"] = finalLocalPattern;
        methods["joint_DP"] = finalJointDp;
        methods["sparse_maze"] = finalMaze;
        methods["coroute_dual_forest"] = finalDual;
        methods["coroute_die_borrow"] = finalBorrow;
        methods["coroute_joint_assignment"] = finalJoint;
        methods["flute_steiner_refine"] = finalFst;
        methods["portal_cut_flute_dp"] = finalComponent;
        methods["realization_layer_dp"] = finalRealization;
        methods["coroute_incremental_reconnect"] = finalReconnect;
        methods["coroute_feedback_exchange"] = finalFeedbackExchange;
        methods["fallback_or_other"] = finalFallback;
        report["coroute_final_methods"] = methods;
        auto statSize = [](const Json& j, const char* key) -> size_t {
            if (!j.count(key)) return 0;
            const auto& v = j[key];
            if (v.is_number_unsigned()) return v.get<size_t>();
            if (v.is_number_integer()) return size_t(std::max<long long>(0, v.get<long long>()));
            if (v.is_number_float()) return size_t(std::max(0.0, v.get<double>()));
            return 0;
        };
        const size_t finalCoroute = finalDual + finalBorrow + finalJoint;
        size_t retainedTracked = 0;
        for (int net : corouteAcceptedNets) {
            if (net < 0 || net >= int(state.size())) continue;
            const std::string& m = state[size_t(net)].method;
            if (m == "coroute_dual_forest" || m == "coroute_die_borrow" ||
                m == "coroute_joint_assignment" || m == "coroute_incremental_reconnect" ||
                m == "coroute_feedback_exchange" || m == "flute_steiner_refine")
                ++retainedTracked;
        }
        report["coroute_accepted_unique_nets"] = corouteAcceptedNets.size();
        report["coroute_retained_unique_nets"] = retainedTracked;
        report["final_topology_retention_rate"] = corouteAcceptedNets.empty() ? 0.0
            : std::min(1.0, double(retainedTracked) / double(corouteAcceptedNets.size()));
        report["final_coroute_method_share"] = state.empty() ? 0.0
            : double(finalCoroute + finalFst + finalReconnect + finalFeedbackExchange) /
              double(state.size());
        report["fst_final_net_count"] = finalFst;
        report["die_borrow_net_count"] = finalBorrow;
        report["die_borrow_accepted_count"] = statSize(corouteStage2Stats, "die_borrow_accepted");
        report["high_order_hbt_migration_count"] = statSize(corouteStage2Stats, "high_order_accepted");
        report["multi_net_exchange_count"] = statSize(report["coroute_stage3"], "multi_net_exchanges");
        report["topology_candidates_generated"] =
            statSize(corouteStage2Stats, "candidates_generated") +
            statSize(corouteStage3Stats, "group_view_candidates");
        report["rank_compression_input_states"] = statSize(corouteStage2Stats, "rank_compression_input_states");
        report["rank_compression_kept_states"] = statSize(corouteStage2Stats, "rank_compression_kept_states");
        report["rank_compression_dropped_states"] = statSize(corouteStage2Stats, "rank_compression_dropped_states");
        report["safe_pruning_count"] = statSize(corouteStage3Stats, "pruned_candidates");
        report["dual_pricing_calls"] = statSize(corouteStage3Stats, "dual_calls");
        report["fst_maze_expansions"] = report.count("fst_maze_expansions")
            ? report["fst_maze_expansions"].get<size_t>() : 0;
        report["cold_start_maze_expansions"] = mazeExpansions;
        report["total_maze_expansions"] = mazeExpansions +
            statSize(corouteStage2Stats, "maze_expansions") +
            statSize(corouteStage3Stats, "maze_expansions") +
            report["fst_maze_expansions"].get<size_t>() +
            report.value("reconnect_maze_expansions", size_t(0));
        report["coroute_feedback_events"] =
            statSize(corouteStage2Stats, "feedback_failure_events") +
            report.value("reconnect_feedback_retries", size_t(0));
        report["ml_inference_calls"] = corouteModelCalls;
        report["ml_inference_seconds"] = corouteModelSeconds;
        if (corouteStage2Stats.count("candidates_generated")) {
            const size_t cands = corouteStage2Stats["candidates_generated"].get<size_t>();
            const size_t accepted = corouteStage2Stats["accepted"].get<size_t>();
            report["candidate_accept_rate"] = cands ? double(accepted) / double(cands) : 0.0;
        } else {
            report["candidate_accept_rate"] = 0.0;
        }
    }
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

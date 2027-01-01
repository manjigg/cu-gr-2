#pragma once
#include "RoutingGraph.h"
#include <atomic>
#include <chrono>
#include <memory>

namespace native3d {

// Cooperative search deadline used by every per-net and per-stage search.
struct SearchTimeout : std::runtime_error {
    SearchTimeout(): std::runtime_error("Search time limit reached") {}
};

class Deadline {
    std::chrono::steady_clock::time_point end;
    uint64_t workLimit = 0;
    mutable uint64_t consumed = 0;
    const std::atomic<bool>* cancelled = nullptr;
public:
    explicit Deadline(double seconds) {
        if (!std::isfinite(seconds) || seconds <= 0 || seconds > 31536000)
            throw std::invalid_argument("Invalid solver time limit");
        end = std::chrono::steady_clock::now() +
              std::chrono::milliseconds(static_cast<int64_t>(seconds * 1000));
    }
    Deadline(const Deadline& stage, double seconds, const std::atomic<bool>* cancel = nullptr)
        : Deadline(seconds) {
        end = std::min(end, stage.end);
        cancelled = cancel ? cancel : stage.cancelled;
    }
    bool expired() const {
        return (cancelled && cancelled->load(std::memory_order_relaxed)) ||
               std::chrono::steady_clock::now() >= end;
    }
    double overrun() const {
        return std::max(0., std::chrono::duration<double>(
            std::chrono::steady_clock::now() - end).count());
    }
    double remainingSeconds() const {
        if(cancelled && cancelled->load(std::memory_order_relaxed)) return 0.0;
        const auto now=std::chrono::steady_clock::now();
        if(now>=end) return 0.0;
        return std::chrono::duration<double>(end-now).count();
    }
    // Reproducible experiments can cap cooperative checks as well as wall time.
    void limitChecks(uint64_t count) { workLimit = count; consumed = 0; }
    uint64_t checks() const { return consumed; }
    void check() const {
        if (expired() || (workLimit && consumed >= workLimit)) throw SearchTimeout();
        if (workLimit) ++consumed;
    }
};

using Routes = std::vector<Route>;

// Projected two-dimensional FLUTE skeleton.  Every distinct bonded XY keeps the
// complete set of original pin indices; dies and layers are never merged here.
struct ProjectedTopology {
    std::map<XY, std::vector<int>> projection;
    std::map<XY, std::set<XY>> adjacent;
};

std::shared_ptr<const ProjectedTopology> projectTopology(const RoutingGraph&, int net);
std::shared_ptr<const ProjectedTopology> projectTopologyForTerminals(
    const RoutingGraph&, const std::vector<std::vector<GRPoint>>& pins);

inline int unifiedLayerCount(const RoutingGraph& graph) {
    return int(graph.model.dies[0]->grid.getNumLayers()) +
           int(graph.model.dies[1]->grid.getNumLayers());
}
inline int bottomLayerCount(const RoutingGraph& graph) {
    return int(graph.model.dies[0]->grid.getNumLayers());
}
// Unified layer chain (zero based):
//   bottom local layer l      -> k = l
//   top local layer l         -> k = LB + (LT-1-l)
// The bonding interface is therefore the transition between k=LB-1 and k=LB.
inline int unifiedOfLocal(const RoutingGraph& graph, int die, int local) {
    const int lb = bottomLayerCount(graph);
    return die == 0 ? local : lb + (int(graph.model.dies[1]->grid.getNumLayers()) - 1 - local);
}
inline int localOfUnified(const RoutingGraph& graph, int k) {
    const int lb = bottomLayerCount(graph);
    return k < lb ? k : int(graph.model.dies[1]->grid.getNumLayers()) - 1 - (k - lb);
}
inline int dieOfUnified(const RoutingGraph& graph, int k) {
    return k < bottomLayerCount(graph) ? 0 : 1;
}
inline int interfaceLayer(const RoutingGraph& graph) {
    return bottomLayerCount(graph) - 1;
}

// Small deterministic helpers shared by the DAG builder and solver.
inline double squaredOverflow(double demand, double capacity) {
    const double over = std::max(0., demand - capacity);
    return over * over;
}

}  // namespace native3d

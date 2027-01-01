#pragma once
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace native3d {

// Self-contained, dual-die maze search task used by the v3 exporter,
// offline replay tests, the CPU reference solvers and the CUDA sweep/scan
// solvers.  Grid coordinates in the task are cropped to the real search
// window of each die; costs are the exact online stepCostStage3(Strict)
// values observed by the production SparseMaze search.
struct MazeTaskNode {
    int die = 0;
    int layer = 0;
    int x = 0;
    int y = 0; // absolute (full-grid) local coordinates
};

struct MazeTaskPathEdge {
    MazeTaskNode a, b;
    int type = 0; // 0 WIRE, 1 VIA, 2 HBT
    int site = -1;
    double cost = 0.0;
};

struct MazeTaskDie {
    int fullW = 0, fullH = 0, layers = 0;
    int x0 = 0, y0 = 0, w = 0, h = 0;
    int offset = 0; // global node offset in the task
    std::vector<int> layerDir;
    // Indexed by (layer*h + y)*w + x, local x/y.
    // wireCost: cost of the +layer-dir wire edge starting at this cell.
    // viaCost:  cost of the via edge from this layer to layer+1 at this cell.
    std::vector<double> wireCost, viaCost;
    std::vector<uint8_t> lineX, lineY;
    // Bonded center for local cell (x,y), indexed y*w+x.
    std::vector<int64_t> centerX, centerY;
    int nodeCount() const { return layers * w * h; }
    int localIndex(int layer, int lx, int ly) const {
        return (layer * h + ly) * w + lx;
    }
    int globalNode(int layer, int lx, int ly) const {
        return offset + localIndex(layer, lx, ly);
    }
};

struct MazeTaskHbtEdge {
    int a = -1, b = -1;
    int site = -1;
    double cost = 0.0;
};

struct MazeTaskExcluded {
    int type = 0;
    int a = -1, b = -1;
    int site = -1;
};

struct MazeSearchTask {
    int version = 3;
    int net = 0;
    int pins = 0;
    int stride = 4;
    int expansionLevel = 0;
    bool strictStage3 = true;
    bool hbtEnabled = true;
    bool bounded = true;
    MazeTaskDie dies[2];
    int totalNodes = 0;
    int nGlobalLayers = 0;
    int layerOffset[2] = {0, 0};
    // Bonded-coordinate boxes (same meaning as SparseMaze's lo/hi/tree box).
    int64_t insideLow[2] = {0, 0}, insideHigh[2] = {0, 0};
    int64_t lo[2] = {0, 0}, hi[2] = {0, 0};
    int64_t treeLow[2] = {0, 0}, treeHigh[2] = {0, 0};
    int64_t nearestL1 = 0;
    double distancePrice = 0.0;
    double wireWeight = 0.0, viaWeight = 0.0, hbtWeight = 0.0;
    std::vector<double> layerDistance; // nGlobalLayers*nGlobalLayers
    std::vector<int> sources, targets; // global node ids
    std::vector<MazeTaskHbtEdge> hbtEdges;
    std::vector<MazeTaskExcluded> excluded;

    bool nodeToPoint(int node, MazeTaskNode& out) const;
    int pointToNode(int die, int layer, int fullX, int fullY) const;
    void pointCenter(int node, int64_t& bx, int64_t& by) const;
    int globalLayer(int node) const;
};

// Apply task.excluded records to the task's cost arrays/HBT list.  Idempotent.
bool applyMazeTaskExclusions(MazeSearchTask& task);

// Binary v3 task file I/O.  Returns false and fills error on failure.
bool saveMazeTask(const std::string& path, const MazeSearchTask& task,
                  std::string* error = nullptr);
bool loadMazeTask(const std::string& path, MazeSearchTask& task,
                  std::string* error = nullptr);

struct MazeTaskSolveStats {
    bool reachable = false;
    double cost = std::numeric_limits<double>::infinity();
    uint64_t expanded = 0;
    uint64_t relaxed = 0;
    double seconds = 0.0;
    double prepareSeconds = 0.0;
    double searchSeconds = 0.0;
    double backtrackSeconds = 0.0;
    std::vector<MazeTaskPathEdge> path;
};

// Exact multi-source Dijkstra on the task graph.  When `reverseTargets` is
// true the graph is traversed from targets to compute the exact remaining
// distance of every node (for lower-bound admissibility checks).
bool solveMazeTaskDijkstra(const MazeSearchTask& task,
                           MazeTaskSolveStats& stats,
                           std::vector<double>* nodeDistances = nullptr,
                           bool reverseTargets = false);

// Admissible coarse-graph lower bound:
// nodes = (die, layer, spatial block); wire/via/HBT coarse edge costs are the
// minimum fine-edge cost crossing between the two coarse nodes.  A reverse
// Dijkstra from all target blocks gives a lower bound for every fine node.
class MazeCoarseLowerBound {
public:
    MazeCoarseLowerBound() = default;
    bool build(const MazeSearchTask& task, int blockSize = 16);
    bool ready() const { return ready_; }
    int blockSize() const { return blockSize_; }
    int coarseCount() const { return coarseCount_; }
    double lowerBoundNode(int node) const;
    double buildSeconds() const { return buildSeconds_; }
    size_t coarseEdges() const { return coarseEdges_; }
    const std::vector<double>& distances() const { return dist_; }
    int coarseOfNode(int node) const;
    static int coarseIndex(int die, int layer, int bx, int by, int blockSize,
                           int layers, int nbx, int nby,
                           const int coarseOffset[2]);

private:
    bool ready_ = false;
    int blockSize_ = 16;
    int coarseCount_ = 0;
    int dims_[2][3] = {{0, 0, 0}, {0, 0, 0}}; // layers, nbx, nby
    int coarseOffset_[2] = {0, 0};
    int dieOffset_[2] = {0, 0};
    int dieW_[2] = {0, 0}, dieH_[2] = {0, 0}, dieLayers_[2] = {0, 0};
    size_t coarseEdges_ = 0;
    double buildSeconds_ = 0.0;
    std::vector<double> dist_;
};

struct MazeTaskAStarOptions {
    bool useHbtLowerBound = false;
    int blockSize = 16;
    MazeCoarseLowerBound* lowerBound = nullptr; // optional prebuilt LB
};

bool solveMazeTaskAStar(const MazeSearchTask& task,
                        const MazeTaskAStarOptions& options,
                        MazeTaskSolveStats& stats);

// Reconstruct a path from converged source distances (exact or GPU) using
// the task's edge costs.  Returns false if no target is reachable or the
// distance labels are inconsistent.
bool reconstructMazeTaskPath(const MazeSearchTask& task,
                             const std::vector<double>& dist,
                             MazeTaskSolveStats& stats);

} // namespace native3d

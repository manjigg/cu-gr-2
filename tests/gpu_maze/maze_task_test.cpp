#include "GpuMaze.h"
#include "MazeTask.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace native3d;

namespace {
constexpr double INF = std::numeric_limits<double>::infinity();
int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++failures;
    } else {
        std::cout << "PASS: " << msg << "\n";
    }
}
bool near(double a, double b, double tol = 1e-7) {
    if (!std::isfinite(a) || !std::isfinite(b)) return a == b;
    return std::abs(a - b) <= tol * std::max(1.0, std::max(std::abs(a), std::abs(b)));
}

MazeSearchTask makeSynthetic(bool enableHbt, bool excludeEdge, bool sparseLines = false) {
    MazeSearchTask task;
    task.net = 7;
    task.pins = 2;
    task.stride = 1;
    task.strictStage3 = true;
    task.hbtEnabled = enableHbt;
    task.bounded = true;
    task.distancePrice = 0.001;
    task.wireWeight = 1.0;
    task.viaWeight = 5.0;
    task.hbtWeight = 10.0;
    const int L = 3;
    task.nGlobalLayers = 2 * L;
    task.layerOffset[0] = 0;
    task.layerOffset[1] = L;
    task.layerDistance.assign(size_t(task.nGlobalLayers) * task.nGlobalLayers, 0.0);
    for (int d = 0; d < 2; ++d) {
        auto& die = task.dies[d];
        die.fullW = 5; die.fullH = 5; die.layers = L;
        die.x0 = 0; die.y0 = 0; die.w = 5; die.h = 5;
        die.offset = d == 0 ? 0 : 5 * 5 * L;
        die.layerDir = {0, 0, 1};
        die.lineX.assign(5, 1);
        die.lineY.assign(5, 1);
        if (sparseLines) {
            // Allowed lines: x in {1,3}, y in {1,2}; all path cells must sit
            // on these lines, exactly like the production sparse-line maze.
            die.lineX = {0, 1, 0, 1, 0};
            die.lineY = {0, 1, 1, 0, 0};
        }
        die.centerX.resize(25); die.centerY.resize(25);
        for (int y = 0; y < 5; ++y) for (int x = 0; x < 5; ++x) {
            die.centerX[size_t(y) * 5 + x] = x * 1000;
            die.centerY[size_t(y) * 5 + x] = y * 1000;
        }
        die.wireCost.assign(size_t(L * 25), INF);
        die.viaCost.assign(size_t(L * 25), INF);
        for (int l = 1; l < L; ++l) {
            const int dir = die.layerDir[size_t(l)];
            for (int y = 0; y < 5; ++y) for (int x = 0; x < 5; ++x) {
                const int li = die.localIndex(l, x, y);
                if (dir == 0 && x + 1 < 5) {
                    const bool lineOK = !sparseLines || die.lineY[size_t(y)] != 0;
                    if (lineOK) die.wireCost[size_t(li)] = 1.0 + 0.1 * y + (d ? 0.2 : 0.0);
                }
                if (dir == 1 && y + 1 < 5) {
                    const bool lineOK = !sparseLines || die.lineX[size_t(x)] != 0;
                    if (lineOK) die.wireCost[size_t(li)] = 1.3 + 0.1 * x + (d ? 0.2 : 0.0);
                }
            }
        }
        for (int l = 0; l + 1 < L; ++l)
            for (int y = 0; y < 5; ++y) for (int x = 0; x < 5; ++x) {
                const bool lineOK = !sparseLines ||
                    (die.lineX[size_t(x)] && die.lineY[size_t(y)]);
                if (lineOK)
                    die.viaCost[size_t(die.localIndex(l, x, y))] = 4.0 + 0.25 * (l + d);
            }
    }
    task.totalNodes = task.dies[1].offset + task.dies[1].nodeCount();
    task.lo[0] = 2000; task.lo[1] = 2000;
    task.hi[0] = 2000; task.hi[1] = 2000;
    for (int a = 0; a < 2; ++a) {
        task.insideLow[a] = -1000;
        task.insideHigh[a] = 10000;
    }
    const int src = task.dies[0].globalNode(1, 1, 1);
    const int tgt = task.dies[1].globalNode(1, 2, 2);
    if (sparseLines) {
        // Use target on a line intersection: x=3, y=2, layer1 on die1.
        task.targets = {task.dies[1].globalNode(1, 3, 2)};
    } else {
        task.targets = {tgt};
    }
    task.sources = {src};
    if (enableHbt) {
        const int a = task.dies[0].globalNode(2, 3, 1);
        const int b = task.dies[1].globalNode(2, 1, 2);
        if (!sparseLines || (a >= 0 && b >= 0))
            task.hbtEdges.push_back({a, b, 42, 10.0});
    }
    if (excludeEdge) {
        task.excluded.push_back({0, src, src + 1, -1}); // +x wire from source
        applyMazeTaskExclusions(task);
    }
    return task;
}

void verifyCoarseBoundAdmissible(const MazeSearchTask& task, const std::string& label) {
    MazeCoarseLowerBound lb;
    check(lb.build(task, 2), label + ": coarse LB build");
    std::vector<double> exact;
    MazeTaskSolveStats rev;
    solveMazeTaskDijkstra(task, rev, &exact, true);
    bool admissible = true;
    int checked = 0;
    for (int node = 0; node < task.totalNodes; ++node) {
        const double d = exact[size_t(node)];
        if (!std::isfinite(d)) continue;
        ++checked;
        const double b = lb.lowerBoundNode(node);
        if (!(b <= d + 1e-6 * std::max(1.0, std::abs(d)))) {
            admissible = false;
            std::cerr << "  overestimate " << label << " node=" << node
                      << " lb=" << b << " exact=" << d << "\n";
            break;
        }
    }
    check(checked > 0 && admissible,
          label + ": coarse LB admissible on all finite-distance nodes (" +
              std::to_string(checked) + " nodes, edges=" +
              std::to_string(lb.coarseEdges()) + ")");
}

void verifyTaskSolvers(const MazeSearchTask& task, const std::string& label,
                       bool expectReachable) {
    MazeTaskSolveStats dj, astar, astarLb;
    solveMazeTaskDijkstra(task, dj);
    MazeTaskAStarOptions aopt;
    aopt.useHbtLowerBound = false;
    solveMazeTaskAStar(task, aopt, astar);
    aopt.useHbtLowerBound = true;
    aopt.blockSize = 2;
    solveMazeTaskAStar(task, aopt, astarLb);
    check(dj.reachable == expectReachable, label + ": Dijkstra reachable=" +
              std::to_string(expectReachable) + " cost=" + std::to_string(dj.cost));
    check(astar.reachable == dj.reachable && near(astar.cost, dj.cost),
          label + ": CPU A* matches Dijkstra");
    check(astarLb.reachable == dj.reachable && near(astarLb.cost, dj.cost),
          label + ": CPU A* + HBT LB matches Dijkstra (expanded " +
              std::to_string(astar.expanded) + " -> " + std::to_string(astarLb.expanded) + ")");
    verifyCoarseBoundAdmissible(task, label);
    if (!gpuMazeAvailable()) {
        std::cout << "SKIP: " << label << ": CUDA device unavailable\n";
        return;
    }
    for (bool local : {false, true}) {
        GpuMazeOptions options;
        options.useLocalScan = local;
        options.tileSize = 2;
        const GpuMazeResult r = solveMazeTaskGpu(task, options, nullptr);
        const std::string mode = local ? "GPU local" : "GPU full";
        check(r.ok && r.converged && !r.fallback,
              label + ": " + mode + " converged ok (" + r.error + ")");
        check(r.reachable == dj.reachable && near(r.solve.cost, dj.cost),
              label + ": " + mode + " matches Dijkstra cost=" +
                  std::to_string(r.solve.cost) + " rounds=" + std::to_string(r.rounds));
        if (r.reachable) {
            double sum = 0.0;
            for (const auto& e : r.solve.path) sum += e.cost;
            check(near(sum, r.solve.cost), label + ": " + mode + " path sum matches cost");
        }
    }
}
} // namespace

int main() {
    std::cout << "== gpu_maze_test ==\n";
    const auto task = makeSynthetic(true, false);
    verifyTaskSolvers(task, "hbt", true);

    const auto noHbt = makeSynthetic(false, false);
    verifyTaskSolvers(noHbt, "no-hbt", false);

    const auto excluded = makeSynthetic(true, true);
    verifyTaskSolvers(excluded, "excluded", true);
    check(!near(excluded.dies[0].wireCost[size_t(0)], 0.0), "excluded task populated");
    const auto base = makeSynthetic(true, false);
    MazeTaskSolveStats baseStats, excludedStats;
    solveMazeTaskDijkstra(base, baseStats);
    solveMazeTaskDijkstra(excluded, excludedStats);
    check(baseStats.cost < excludedStats.cost,
          "excluded edge increases shortest-path cost (" +
              std::to_string(baseStats.cost) + " < " + std::to_string(excludedStats.cost) + ")");

    const auto sparse = makeSynthetic(true, false, true);
    verifyTaskSolvers(sparse, "sparse-lines", true);

    // Multi-source / multi-target.
    auto multi = makeSynthetic(true, false);
    multi.sources.push_back(multi.dies[0].globalNode(1, 3, 3));
    multi.targets.push_back(multi.dies[1].globalNode(1, 1, 2));
    verifyTaskSolvers(multi, "multi-source-target", true);

    // Save/load roundtrip.
    const std::string path = "/tmp/gpu_maze_test_task.bin";
    std::string error;
    check(saveMazeTask(path, task, &error), "save v3 task: " + error);
    MazeSearchTask loaded;
    check(loadMazeTask(path, loaded, &error), "load v3 task: " + error);
    check(loaded.totalNodes == task.totalNodes && loaded.hbtEdges.size() == task.hbtEdges.size() &&
              loaded.sources == task.sources && loaded.targets == task.targets,
          "loaded task matches header/lists");
    MazeTaskSolveStats loadedStats;
    solveMazeTaskDijkstra(loaded, loadedStats);
    MazeTaskSolveStats originalStats;
    solveMazeTaskDijkstra(task, originalStats);
    check(loadedStats.reachable == originalStats.reachable &&
              near(loadedStats.cost, originalStats.cost),
          "loaded task solves to same shortest cost");
    if (failures) {
        std::cerr << failures << " checks FAILED\n";
        return 1;
    }
    std::cout << "ALL PASS\n";
    return 0;
}

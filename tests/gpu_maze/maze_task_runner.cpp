#include "GpuMaze.h"
#include "MazeTask.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace native3d;
namespace {
constexpr double INF = std::numeric_limits<double>::infinity();
double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
std::string jsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        if (c == '\n') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}
void printCsvHeader(std::ostream& out) {
    out << "task,mode,reachable,cost,expanded,seconds,prepare_seconds,transfer_seconds,"
           "compute_seconds,backtrack_seconds,rounds,fallback,converged,lb_build_seconds,"
           "lb_edges,error\n";
}
void printCsvRow(std::ostream& out, const std::string& task, const std::string& mode,
                 bool reachable, double cost, uint64_t expanded, double seconds,
                 double prepare, double transfer, double compute, double backtrack,
                 uint64_t rounds, bool fallback, bool converged, double lbBuild,
                 size_t lbEdges, const std::string& error) {
    out << task << ',' << mode << ',' << (reachable ? 1 : 0) << ','
        << std::setprecision(12) << (std::isfinite(cost) ? cost : -1.0) << ','
        << expanded << ',' << seconds << ',' << prepare << ',' << transfer << ','
        << compute << ',' << backtrack << ',' << rounds << ','
        << (fallback ? 1 : 0) << ',' << (converged ? 1 : 0) << ','
        << lbBuild << ',' << lbEdges << ",\"" << jsonEscape(error) << "\"\n";
}
bool verifyCoarseBound(const MazeSearchTask& task, int blockSize,
                       double& buildSeconds, size_t& edges, std::string& info) {
    const double t0 = nowSeconds();
    MazeCoarseLowerBound lb;
    if (!lb.build(task, blockSize)) return false;
    buildSeconds = lb.buildSeconds();
    edges = lb.coarseEdges();
    std::vector<double> exact;
    MazeTaskSolveStats rev;
    const double t1 = nowSeconds();
    solveMazeTaskDijkstra(task, rev, &exact, true);
    const double dijkstraSeconds = nowSeconds() - t1;
    size_t checked = 0;
    for (int node = 0; node < task.totalNodes; ++node) {
        const double d = exact[size_t(node)];
        if (!std::isfinite(d)) continue;
        ++checked;
        const double b = lb.lowerBoundNode(node);
        if (!(b <= d + 1e-6 * std::max(1.0, std::abs(d)))) {
            info = "overestimate node=" + std::to_string(node) +
                   " lb=" + std::to_string(b) + " exact=" + std::to_string(d);
            return false;
        }
    }
    info = "checked=" + std::to_string(checked) +
           " reverse_dijkstra_seconds=" + std::to_string(dijkstraSeconds) +
           " build_seconds=" + std::to_string(buildSeconds) +
           " lb_nodes=" + std::to_string(lb.coarseCount());
    (void)t0;
    return true;
}
} // namespace

int main(int argc, char** argv) {
    std::string dir;
    std::vector<std::string> files;
    std::string modes = "cpu_astar,cpu_astar_lb,gpu_full,gpu_local";
    std::string outputCsv;
    int blockSize = 16;
    int tileSize = 16;
    int maxTasks = 0;
    int maxRounds = 0;
    double maxSeconds = 0.0;
    bool verifyLb = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; std::exit(2); }
            return argv[++i];
        };
        if (a == "--dir") dir = next();
        else if (a == "--modes") modes = next();
        else if (a == "--out") outputCsv = next();
        else if (a == "--block") blockSize = std::atoi(next().c_str());
        else if (a == "--tile") tileSize = std::atoi(next().c_str());
        else if (a == "--max-tasks") maxTasks = std::atoi(next().c_str());
        else if (a == "--max-rounds") maxRounds = std::atoi(next().c_str());
        else if (a == "--max-seconds") maxSeconds = std::atof(next().c_str());
        else if (a == "--verify-lb") verifyLb = true;
        else if (a.rfind("--", 0) == 0) {
            std::cerr << "unknown option " << a << "\n";
            return 2;
        } else files.push_back(a);
    }
    if (!dir.empty()) {
        std::vector<std::string> all;
        DIR* d = opendir(dir.c_str());
        if (!d) { std::cerr << "cannot open directory " << dir << "\n"; return 2; }
        while (dirent* ent = readdir(d)) {
            const std::string name = ent->d_name;
            if (name.size() >= 4 && name.substr(name.size() - 4) == ".bin")
                all.push_back(dir + "/" + name);
        }
        closedir(d);
        std::sort(all.begin(), all.end());
        files.insert(files.end(), all.begin(), all.end());
    }
    if (maxTasks > 0 && int(files.size()) > maxTasks) files.resize(size_t(maxTasks));
    std::vector<std::string> modeList;
    {
        std::stringstream ss(modes);
        std::string m;
        while (std::getline(ss, m, ',')) if (!m.empty()) modeList.push_back(m);
    }
    std::ofstream csvFile;
    std::ostream* out = &std::cout;
    if (!outputCsv.empty()) {
        csvFile.open(outputCsv);
        if (!csvFile) { std::cerr << "cannot open " << outputCsv << "\n"; return 2; }
        out = &csvFile;
    }
    printCsvHeader(*out);
    for (const auto& path : files) {
        MazeSearchTask task;
        std::string error;
        if (!loadMazeTask(path, task, &error)) {
            std::cerr << "load failed " << path << ": " << error << "\n";
            printCsvRow(*out, path, "load", false, INF, 0, 0, 0, 0, 0, 0, 0, true, false,
                        0, 0, error);
            continue;
        }
        std::cout << "TASK " << path << " net=" << task.net << " pins=" << task.pins
                  << " nodes=" << task.totalNodes << " sources=" << task.sources.size()
                  << " targets=" << task.targets.size() << " hbt=" << task.hbtEdges.size()
                  << " strict=" << task.strictStage3 << "\n";
        if (verifyLb) {
            double buildSeconds = 0.0;
            size_t edges = 0;
            std::string info;
            const bool ok = verifyCoarseBound(task, blockSize, buildSeconds, edges, info);
            std::cout << (ok ? "LB_OK " : "LB_FAIL ") << path << " " << info << "\n";
        }
        for (const auto& mode : modeList) {
            const double t0 = nowSeconds();
            if (mode == "dijkstra") {
                MazeTaskSolveStats s;
                solveMazeTaskDijkstra(task, s);
                printCsvRow(*out, path, mode, s.reachable, s.cost, s.expanded,
                            nowSeconds() - t0, 0, 0, 0, s.backtrackSeconds, 0, false, true,
                            0, 0, "");
            } else if (mode == "cpu_astar" || mode == "cpu_astar_lb") {
                MazeTaskAStarOptions opt;
                opt.useHbtLowerBound = mode == "cpu_astar_lb";
                opt.blockSize = blockSize;
                MazeTaskSolveStats s;
                solveMazeTaskAStar(task, opt, s);
                printCsvRow(*out, path, mode, s.reachable, s.cost, s.expanded,
                            nowSeconds() - t0, s.prepareSeconds, 0, s.searchSeconds,
                            s.backtrackSeconds, 0, false, true, 0, 0, "");
            } else if (mode == "gpu_full" || mode == "gpu_local" || mode == "gpu_batch") {
                GpuMazeOptions opt;
                opt.useLocalScan = mode == "gpu_local" || mode == "gpu_batch";
                opt.tileSize = tileSize;
                opt.maxRounds = maxRounds;
                opt.maxSeconds = maxSeconds;
                GpuMazeResult r = solveMazeTaskGpu(task, opt, nullptr);
                printCsvRow(*out, path, mode, r.reachable,
                            r.solve.cost, 0, nowSeconds() - t0, 0,
                            r.transferSeconds, r.computeSeconds, r.backtrackSeconds,
                            r.rounds, r.fallback, r.converged, 0, 0, r.error);
            } else {
                std::cerr << "unknown mode " << mode << "\n";
            }
        }
    }
    return 0;
}

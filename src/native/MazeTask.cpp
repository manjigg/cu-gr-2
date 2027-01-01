#include "MazeTask.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <queue>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace native3d {
namespace {
using Clock = std::chrono::steady_clock;
constexpr double INF = std::numeric_limits<double>::infinity();

double secondsSince(Clock::time_point a) {
    return std::chrono::duration<double>(Clock::now() - a).count();
}

struct NodeLoc {
    int d = 0, layer = 0, lx = 0, ly = 0, local = 0;
};

bool decodeNode(const MazeSearchTask& task, int node, NodeLoc& out) {
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        const int count = die.nodeCount();
        if (node >= die.offset && node < die.offset + count) {
            const int local = node - die.offset;
            const int plane = die.w * die.h;
            if (plane <= 0) return false;
            out.d = d;
            out.local = local;
            out.layer = local / plane;
            const int rem = local % plane;
            out.ly = rem / die.w;
            out.lx = rem % die.w;
            return true;
        }
    }
    return false;
}

struct TaskNeighbor {
    int node = -1;
    double cost = INF;
    int type = 0;
    int site = -1;
};

struct TaskAdj {
    std::vector<int> head;
    std::vector<int> next;
    std::vector<int> to;
    std::vector<int> site;
    std::vector<double> cost;

    explicit TaskAdj(const MazeSearchTask& task) {
        head.assign(size_t(std::max(0, task.totalNodes)), -1);
        next.reserve(task.hbtEdges.size() * 2);
        to.reserve(task.hbtEdges.size() * 2);
        site.reserve(task.hbtEdges.size() * 2);
        cost.reserve(task.hbtEdges.size() * 2);
        for (const auto& e : task.hbtEdges) {
            if (e.a < 0 || e.b < 0 || e.a >= task.totalNodes || e.b >= task.totalNodes) continue;
            if (!std::isfinite(e.cost)) continue;
            add(e.a, e.b, e.cost, e.site);
            add(e.b, e.a, e.cost, e.site);
        }
    }
    void add(int a, int b, double c, int s) {
        const int idx = int(to.size());
        to.push_back(b);
        cost.push_back(c);
        site.push_back(s);
        next.push_back(head[size_t(a)]);
        head[size_t(a)] = idx;
    }
};

// Enumerates exactly the same grid edges as SparseMaze::grow:
// layer-0 has no wire edges, wire edges only run along the layer direction,
// via edges connect adjacent layers, and HBT edges come only from the
// explicit transition table.  Task costs are already the online strict/
// non-strict stepCost values.
template <class Fn>
void forEachNeighbor(const MazeSearchTask& task, const TaskAdj& adj, int node, Fn&& fn) {
    NodeLoc loc;
    if (!decodeNode(task, node, loc)) return;
    const auto& die = task.dies[loc.d];
    const int plane = die.w * die.h;
    const int li = die.localIndex(loc.layer, loc.lx, loc.ly);
    const int dir = die.layerDir[size_t(loc.layer)];
    if (loc.layer >= 1) {
        if (dir == 0) {
            if (loc.lx + 1 < die.w) {
                const double c = die.wireCost[size_t(li)];
                if (std::isfinite(c)) fn(TaskNeighbor{node + 1, c, 0, -1});
            }
            if (loc.lx > 0) {
                const double c = die.wireCost[size_t(li - 1)];
                if (std::isfinite(c)) fn(TaskNeighbor{node - 1, c, 0, -1});
            }
        } else {
            if (loc.ly + 1 < die.h) {
                const double c = die.wireCost[size_t(li)];
                if (std::isfinite(c)) fn(TaskNeighbor{node + die.w, c, 0, -1});
            }
            if (loc.ly > 0) {
                const double c = die.wireCost[size_t(li - die.w)];
                if (std::isfinite(c)) fn(TaskNeighbor{node - die.w, c, 0, -1});
            }
        }
    }
    if (loc.layer + 1 < die.layers) {
        const double c = die.viaCost[size_t(li)];
        if (std::isfinite(c)) fn(TaskNeighbor{node + plane, c, 1, -1});
    }
    if (loc.layer > 0) {
        const double c = die.viaCost[size_t(li - plane)];
        if (std::isfinite(c)) fn(TaskNeighbor{node - plane, c, 1, -1});
    }
    for (int e = adj.head[size_t(node)]; e >= 0; e = adj.next[size_t(e)])
        fn(TaskNeighbor{adj.to[size_t(e)], adj.cost[size_t(e)], 2, adj.site[size_t(e)]});
}

double baseHeuristic(const MazeSearchTask& task, int node,
                     const int64_t targetLo[2], const int64_t targetHi[2],
                     const std::vector<double>& layerBound) {
    if (task.distancePrice <= 0 && layerBound.empty()) return 0.0;
    int64_t bx = 0, by = 0;
    task.pointCenter(node, bx, by);
    int64_t dist = 0;
    if (bx < targetLo[0]) dist += targetLo[0] - bx;
    else if (bx > targetHi[0]) dist += bx - targetHi[0];
    if (by < targetLo[1]) dist += targetLo[1] - by;
    else if (by > targetHi[1]) dist += by - targetHi[1];
    double layer = 0.0;
    const int gl = task.globalLayer(node);
    if (gl >= 0 && gl < int(layerBound.size())) layer = layerBound[size_t(gl)];
    return double(dist) * task.distancePrice + layer;
}

bool writeRaw(FILE* f, const void* data, size_t bytes) {
    if (bytes == 0) return true;
    return std::fwrite(data, 1, bytes, f) == bytes;
}
bool readRaw(FILE* f, void* data, size_t bytes) {
    if (bytes == 0) return true;
    return std::fread(data, 1, bytes, f) == bytes;
}
template <class T>
bool writeVec(FILE* f, const std::vector<T>& v) {
    return writeRaw(f, v.data(), v.size() * sizeof(T));
}
template <class T>
bool readVec(FILE* f, std::vector<T>& v, size_t count) {
    v.resize(count);
    return readRaw(f, v.data(), count * sizeof(T));
}
bool writeI32(FILE* f, int32_t v) { return writeRaw(f, &v, sizeof(v)); }
bool readI32(FILE* f, int32_t& v) { return readRaw(f, &v, sizeof(v)); }
bool writeI64(FILE* f, int64_t v) { return writeRaw(f, &v, sizeof(v)); }
bool readI64(FILE* f, int64_t& v) { return readRaw(f, &v, sizeof(v)); }
bool writeDouble(FILE* f, double v) { return writeRaw(f, &v, sizeof(v)); }
bool readDouble(FILE* f, double& v) { return readRaw(f, &v, sizeof(v)); }

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}
} // namespace

bool MazeSearchTask::nodeToPoint(int node, MazeTaskNode& out) const {
    NodeLoc loc;
    if (!decodeNode(*this, node, loc)) return false;
    out.die = loc.d;
    out.layer = loc.layer;
    out.x = dies[loc.d].x0 + loc.lx;
    out.y = dies[loc.d].y0 + loc.ly;
    return true;
}

int MazeSearchTask::pointToNode(int die, int layer, int fullX, int fullY) const {
    if (die < 0 || die > 1) return -1;
    const auto& d = dies[die];
    if (layer < 0 || layer >= d.layers || fullX < d.x0 || fullX >= d.x0 + d.w ||
        fullY < d.y0 || fullY >= d.y0 + d.h) return -1;
    return d.globalNode(layer, fullX - d.x0, fullY - d.y0);
}

void MazeSearchTask::pointCenter(int node, int64_t& bx, int64_t& by) const {
    NodeLoc loc;
    if (!decodeNode(*this, node, loc)) { bx = 0; by = 0; return; }
    const auto& d = dies[loc.d];
    const size_t idx = size_t(loc.ly) * size_t(d.w) + size_t(loc.lx);
    if (idx < d.centerX.size()) bx = d.centerX[idx]; else bx = 0;
    if (idx < d.centerY.size()) by = d.centerY[idx]; else by = 0;
}

int MazeSearchTask::globalLayer(int node) const {
    NodeLoc loc;
    if (!decodeNode(*this, node, loc)) return -1;
    return loc.layer + layerOffset[loc.d];
}

bool applyMazeTaskExclusions(MazeSearchTask& task) {
    // Required records can use -1 for endpoints when the excluded edge lies
    // outside the cropped window; such records are ignored for wire/via and
    // matched by site for HBT when possible.
    for (const auto& ex : task.excluded) {
        if (ex.type == 2) {
            std::vector<MazeTaskHbtEdge> kept;
            kept.reserve(task.hbtEdges.size());
            for (const auto& e : task.hbtEdges) {
                bool match = false;
                if (ex.a >= 0 && ex.b >= 0) {
                    match = (e.a == ex.a && e.b == ex.b) ||
                            (e.a == ex.b && e.b == ex.a);
                } else if (ex.site >= 0) {
                    match = (e.site == ex.site);
                }
                if (!match) kept.push_back(e);
            }
            task.hbtEdges.swap(kept);
            continue;
        }
        if (ex.a < 0 || ex.b < 0) continue;
        MazeTaskNode pa, pb;
        if (!task.nodeToPoint(ex.a, pa) || !task.nodeToPoint(ex.b, pb)) continue;
        if (pa.die != pb.die || pa.layer != pb.layer) continue;
        auto& die = task.dies[pa.die];
        if (ex.type == 0) {
            const int lx0 = pa.x - die.x0, lx1 = pb.x - die.x0;
            const int ly0 = pa.y - die.y0, ly1 = pb.y - die.y0;
            const int dir = die.layerDir[size_t(pa.layer)];
            if (dir == 0 && ly0 == ly1 && std::abs(lx0 - lx1) == 1) {
                const int lx = std::min(lx0, lx1);
                if (lx >= 0 && lx < die.w && ly0 >= 0 && ly0 < die.h)
                    die.wireCost[size_t(die.localIndex(pa.layer, lx, ly0))] = INF;
            } else if (dir == 1 && lx0 == lx1 && std::abs(ly0 - ly1) == 1) {
                const int ly = std::min(ly0, ly1);
                if (ly >= 0 && ly < die.h && lx0 >= 0 && lx0 < die.w)
                    die.wireCost[size_t(die.localIndex(pa.layer, lx0, ly))] = INF;
            }
        } else if (ex.type == 1) {
            if (pa.x == pb.x && pa.y == pb.y && std::abs(pa.layer - pb.layer) == 1) {
                const int lowLayer = std::min(pa.layer, pb.layer);
                const int lx = pa.x - die.x0, ly = pa.y - die.y0;
                if (lowLayer >= 0 && lowLayer < die.layers - 1 &&
                    lx >= 0 && lx < die.w && ly >= 0 && ly < die.h)
                    die.viaCost[size_t(die.localIndex(lowLayer, lx, ly))] = INF;
            }
        }
    }
    return true;
}

bool saveMazeTask(const std::string& path, const MazeSearchTask& task, std::string* error) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return fail(error, "cannot open task file for writing: " + path);
    const char magic[8] = {'M', 'Z', 'D', 'U', 'A', 'L', '3', '\0'};
    bool ok = writeRaw(f, magic, sizeof(magic));
    int32_t version = task.version;
    int32_t flags = (task.strictStage3 ? 1 : 0) | (task.hbtEnabled ? 2 : 0) |
                    (task.bounded ? 4 : 0);
    ok = ok && writeI32(f, version) && writeI32(f, task.net) && writeI32(f, task.pins) &&
         writeI32(f, task.stride) && writeI32(f, task.expansionLevel) &&
         writeI32(f, flags) && writeI32(f, task.totalNodes) &&
         writeI32(f, task.nGlobalLayers) &&
         writeI32(f, task.layerOffset[0]) && writeI32(f, task.layerOffset[1]) &&
         writeI64(f, task.nearestL1) &&
         writeDouble(f, task.distancePrice) && writeDouble(f, task.wireWeight) &&
         writeDouble(f, task.viaWeight) && writeDouble(f, task.hbtWeight);
    for (int i = 0; i < 2; ++i) {
        ok = ok && writeI64(f, task.insideLow[i]) && writeI64(f, task.insideHigh[i]) &&
             writeI64(f, task.lo[i]) && writeI64(f, task.hi[i]) &&
             writeI64(f, task.treeLow[i]) && writeI64(f, task.treeHigh[i]);
    }
    ok = ok && writeVec(f, task.layerDistance);
    int32_t nSources = int32_t(task.sources.size());
    int32_t nTargets = int32_t(task.targets.size());
    int32_t nHbt = int32_t(task.hbtEdges.size());
    int32_t nExcluded = int32_t(task.excluded.size());
    ok = ok && writeI32(f, nSources) && writeI32(f, nTargets) &&
         writeI32(f, nHbt) && writeI32(f, nExcluded);
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        int32_t base[8] = {die.fullW, die.fullH, die.layers, die.x0, die.y0,
                           die.w, die.h, die.offset};
        ok = ok && writeRaw(f, base, sizeof(base));
        ok = ok && writeI32(f, int32_t(die.layerDir.size()));
        if (ok) {
            for (int v : die.layerDir) ok = ok && writeI32(f, v);
        }
        ok = ok && writeVec(f, die.lineX) && writeVec(f, die.lineY) &&
             writeVec(f, die.wireCost) && writeVec(f, die.viaCost) &&
             writeVec(f, die.centerX) && writeVec(f, die.centerY);
    }
    ok = ok && writeVec(f, task.sources) && writeVec(f, task.targets);
    for (const auto& e : task.hbtEdges) {
        int32_t base[3] = {e.a, e.b, e.site};
        ok = ok && writeRaw(f, base, sizeof(base)) && writeDouble(f, e.cost);
    }
    for (const auto& e : task.excluded) {
        int32_t base[4] = {e.type, e.a, e.b, e.site};
        ok = ok && writeRaw(f, base, sizeof(base));
    }
    if (std::fclose(f) != 0) ok = false;
    if (!ok) return fail(error, "failed writing task file: " + path);
    return true;
}

bool loadMazeTask(const std::string& path, MazeSearchTask& task, std::string* error) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return fail(error, "cannot open task file: " + path);
    auto bad = [&](const std::string& message) {
        std::fclose(f);
        return fail(error, message);
    };
    char magic[8];
    if (!readRaw(f, magic, sizeof(magic)) ||
        std::memcmp(magic, "MZDUAL3", 7) != 0)
        return bad("bad/old task magic (expected MZDUAL3): " + path);
    int32_t version = 0, flags = 0;
    int32_t nSources = 0, nTargets = 0, nHbt = 0, nExcluded = 0;
    if (!readI32(f, version) || version != 3) return bad("unsupported task version");
    task = MazeSearchTask();
    task.version = version;
    if (!readI32(f, task.net) || !readI32(f, task.pins) ||
        !readI32(f, task.stride) || !readI32(f, task.expansionLevel) ||
        !readI32(f, flags) || !readI32(f, task.totalNodes) ||
        !readI32(f, task.nGlobalLayers) ||
        !readI32(f, task.layerOffset[0]) || !readI32(f, task.layerOffset[1]) ||
        !readI64(f, task.nearestL1) ||
        !readDouble(f, task.distancePrice) || !readDouble(f, task.wireWeight) ||
        !readDouble(f, task.viaWeight) || !readDouble(f, task.hbtWeight))
        return bad("truncated task header");
    task.strictStage3 = (flags & 1) != 0;
    task.hbtEnabled = (flags & 2) != 0;
    task.bounded = (flags & 4) != 0;
    for (int i = 0; i < 2; ++i) {
        if (!readI64(f, task.insideLow[i]) || !readI64(f, task.insideHigh[i]) ||
            !readI64(f, task.lo[i]) || !readI64(f, task.hi[i]) ||
            !readI64(f, task.treeLow[i]) || !readI64(f, task.treeHigh[i]))
            return bad("truncated task boxes");
    }
    const int64_t layerCount = int64_t(std::max(0, task.nGlobalLayers));
    if (layerCount > 1024 || layerCount * layerCount > 1 << 20)
        return bad("invalid global layer count");
    if (!readVec(f, task.layerDistance, size_t(layerCount * layerCount)))
        return bad("truncated layer distance table");
    if (!readI32(f, nSources) || !readI32(f, nTargets) ||
        !readI32(f, nHbt) || !readI32(f, nExcluded))
        return bad("truncated task counts");
    if (nSources < 0 || nTargets < 0 || nHbt < 0 || nExcluded < 0 ||
        nSources > (1 << 26) || nTargets > (1 << 26) || nHbt > (1 << 26) ||
        nExcluded > (1 << 26))
        return bad("invalid task counts");
    if (task.totalNodes < 0 || task.totalNodes > (1 << 28))
        return bad("invalid total node count");
    for (int d = 0; d < 2; ++d) {
        auto& die = task.dies[d];
        int32_t base[8];
        if (!readRaw(f, base, sizeof(base))) return bad("truncated die header");
        die.fullW = base[0]; die.fullH = base[1]; die.layers = base[2];
        die.x0 = base[3]; die.y0 = base[4]; die.w = base[5]; die.h = base[6];
        die.offset = base[7];
        int32_t nDirs = 0;
        if (!readI32(f, nDirs) || nDirs != die.layers) return bad("invalid layer direction count");
        die.layerDir.resize(size_t(nDirs));
        for (int i = 0; i < nDirs; ++i) {
            int32_t v = 0;
            if (!readI32(f, v)) return bad("truncated layer directions");
            die.layerDir[size_t(i)] = v;
        }
        if (die.w < 0 || die.h < 0 || die.layers < 0 ||
            die.w > (1 << 20) || die.h > (1 << 20) || die.layers > 1024)
            return bad("invalid die dimensions");
        const int64_t cells = int64_t(die.w) * die.h;
        const int64_t nodes = cells * die.layers;
        if (nodes > (1 << 28)) return bad("die too large");
        if (!readVec(f, die.lineX, size_t(die.w)) ||
            !readVec(f, die.lineY, size_t(die.h)) ||
            !readVec(f, die.wireCost, size_t(nodes)) ||
            !readVec(f, die.viaCost, size_t(nodes)) ||
            !readVec(f, die.centerX, size_t(cells)) ||
            !readVec(f, die.centerY, size_t(cells)))
            return bad("truncated die arrays");
    }
    if (!readVec(f, task.sources, size_t(nSources)) ||
        !readVec(f, task.targets, size_t(nTargets)))
        return bad("truncated source/target lists");
    task.hbtEdges.resize(size_t(nHbt));
    for (int i = 0; i < nHbt; ++i) {
        int32_t base[3] = {0, 0, 0};
        if (!readRaw(f, base, sizeof(base)) || !readDouble(f, task.hbtEdges[size_t(i)].cost))
            return bad("truncated HBT edge list");
        task.hbtEdges[size_t(i)].a = base[0];
        task.hbtEdges[size_t(i)].b = base[1];
        task.hbtEdges[size_t(i)].site = base[2];
    }
    task.excluded.resize(size_t(nExcluded));
    for (int i = 0; i < nExcluded; ++i) {
        int32_t base[4] = {0, 0, 0, 0};
        if (!readRaw(f, base, sizeof(base))) return bad("truncated excluded edge list");
        task.excluded[size_t(i)].type = base[0];
        task.excluded[size_t(i)].a = base[1];
        task.excluded[size_t(i)].b = base[2];
        task.excluded[size_t(i)].site = base[3];
    }
    std::fclose(f);
    return true;
}

bool solveMazeTaskDijkstra(const MazeSearchTask& task, MazeTaskSolveStats& stats,
                           std::vector<double>* nodeDistances, bool reverseTargets) {
    const auto start = Clock::now();
    stats = MazeTaskSolveStats();
    TaskAdj adj(task);
    std::vector<double> dist(size_t(task.totalNodes), INF);
    using Item = std::pair<double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    const auto& starts = reverseTargets ? task.targets : task.sources;
    for (int s : starts) {
        if (s < 0 || s >= task.totalNodes) continue;
        if (dist[size_t(s)] > 0.0) {
            dist[size_t(s)] = 0.0;
            pq.emplace(0.0, s);
        }
    }
    const auto searchStart = Clock::now();
    while (!pq.empty()) {
        const auto item = pq.top(); pq.pop();
        const double g = item.first;
        const int u = item.second;
        if (g != dist[size_t(u)]) continue;
        ++stats.expanded;
        forEachNeighbor(task, adj, u, [&](const TaskNeighbor& nb) {
            const double ng = g + nb.cost;
            if (ng < dist[size_t(nb.node)]) {
                dist[size_t(nb.node)] = ng;
                pq.emplace(ng, nb.node);
                ++stats.relaxed;
            }
        });
    }
    stats.searchSeconds = secondsSince(searchStart);
    if (nodeDistances) *nodeDistances = dist;
    if (!reverseTargets) {
        double best = INF;
        for (int t : task.targets) {
            if (t >= 0 && t < task.totalNodes) best = std::min(best, dist[size_t(t)]);
        }
        if (std::isfinite(best)) {
            stats.reachable = true;
            const auto bt = Clock::now();
            reconstructMazeTaskPath(task, dist, stats);
            stats.backtrackSeconds = secondsSince(bt);
        }
    }
    stats.seconds = secondsSince(start);
    return true;
}

int MazeCoarseLowerBound::coarseIndex(int die, int layer, int bx, int by,
                                      int blockSize, int layers, int nbx, int nby,
                                      const int coarseOffset[2]) {
    (void)layers;
    if (die < 0 || die > 1 || bx < 0 || by < 0 || bx >= nbx || by >= nby || blockSize <= 0)
        return -1;
    return coarseOffset[die] + (layer * nby + by) * nbx + bx;
}

bool MazeCoarseLowerBound::build(const MazeSearchTask& task, int blockSize) {
    const auto start = Clock::now();
    ready_ = false;
    blockSize_ = std::max(1, blockSize);
    coarseCount_ = 0;
    coarseEdges_ = 0;
    dist_.clear();
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        dieOffset_[d] = die.offset;
        dieW_[d] = die.w;
        dieH_[d] = die.h;
        dieLayers_[d] = die.layers;
        const int nbx = die.w > 0 ? (die.w + blockSize_ - 1) / blockSize_ : 0;
        const int nby = die.h > 0 ? (die.h + blockSize_ - 1) / blockSize_ : 0;
        dims_[d][0] = die.layers;
        dims_[d][1] = nbx;
        dims_[d][2] = nby;
        coarseOffset_[d] = coarseCount_;
        coarseCount_ += die.layers * nbx * nby;
    }
    if (coarseCount_ <= 0) { ready_ = true; buildSeconds_ = secondsSince(start); return true; }
    auto coarseOf = [&](int d, int layer, int lx, int ly) {
        const auto& die = task.dies[d];
        (void)die;
        return coarseIndex(d, layer, lx / blockSize_, ly / blockSize_,
                           blockSize_, dims_[d][0], dims_[d][1], dims_[d][2],
                           coarseOffset_);
    };
    auto coarseOfNode = [&](int node) {
        NodeLoc loc;
        if (!decodeNode(task, node, loc)) return -1;
        return coarseOf(loc.d, loc.layer, loc.lx, loc.ly);
    };
    std::unordered_map<uint64_t, double> edgeMin;
    edgeMin.reserve(size_t(coarseCount_) * 8);
    auto addEdge = [&](int a, int b, double cost) {
        if (a < 0 || b < 0 || a == b || !std::isfinite(cost)) return;
        const int lo = std::min(a, b), hi = std::max(a, b);
        const uint64_t key = (uint64_t(uint32_t(lo)) << 32) | uint32_t(hi);
        auto it = edgeMin.find(key);
        if (it == edgeMin.end()) edgeMin.emplace(key, cost);
        else if (cost < it->second) it->second = cost;
    };
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        const int plane = die.w * die.h;
        if (plane <= 0) continue;
        for (int l = 0; l < die.layers; ++l) {
            const int dir = die.layerDir[size_t(l)];
            for (int ly = 0; ly < die.h; ++ly) {
                for (int lx = 0; lx < die.w; ++lx) {
                    const int li = die.localIndex(l, lx, ly);
                    if (l >= 1) {
                        const double wc = die.wireCost[size_t(li)];
                        if (std::isfinite(wc)) {
                            int nx = lx, ny = ly;
                            if (dir == 0) ++nx; else ++ny;
                            if (nx < die.w && ny < die.h) {
                                addEdge(coarseOf(d, l, lx, ly),
                                        coarseOf(d, l, nx, ny), wc);
                            }
                        }
                    }
                    if (l + 1 < die.layers) {
                        const double vc = die.viaCost[size_t(li)];
                        if (std::isfinite(vc))
                            addEdge(coarseOf(d, l, lx, ly),
                                    coarseOf(d, l + 1, lx, ly), vc);
                    }
                }
            }
        }
        (void)plane;
    }
    for (const auto& e : task.hbtEdges) {
        if (!std::isfinite(e.cost)) continue;
        const int ca = coarseOfNode(e.a), cb = coarseOfNode(e.b);
        addEdge(ca, cb, e.cost);
    }
    coarseEdges_ = edgeMin.size();
    std::vector<std::vector<std::pair<int, double>>> adj(static_cast<size_t>(coarseCount_));
    for (const auto& item : edgeMin) {
        const int a = int(item.first >> 32);
        const int b = int(item.first & 0xffffffffu);
        adj[size_t(a)].emplace_back(b, item.second);
        adj[size_t(b)].emplace_back(a, item.second);
    }
    dist_.assign(size_t(coarseCount_), INF);
    using Item = std::pair<double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    for (int t : task.targets) {
        const int c = coarseOfNode(t);
        if (c >= 0 && dist_[size_t(c)] > 0.0) {
            dist_[size_t(c)] = 0.0;
            pq.emplace(0.0, c);
        }
    }
    while (!pq.empty()) {
        const auto item = pq.top(); pq.pop();
        if (item.first != dist_[size_t(item.second)]) continue;
        for (const auto& e : adj[size_t(item.second)]) {
            const double ng = item.first + e.second;
            if (ng < dist_[size_t(e.first)]) {
                dist_[size_t(e.first)] = ng;
                pq.emplace(ng, e.first);
            }
        }
    }
    ready_ = true;
    buildSeconds_ = secondsSince(start);
    return true;
}

int MazeCoarseLowerBound::coarseOfNode(int node) const {
    if (!ready_) return -1;
    for (int d = 0; d < 2; ++d) {
        const auto& dieCount = dieOffset_[d] + dieLayers_[d] * dieW_[d] * dieH_[d];
        if (node < dieOffset_[d] || node >= dieCount) continue;
        const int local = node - dieOffset_[d];
        const int plane = dieW_[d] * dieH_[d];
        if (plane <= 0) return -1;
        const int layer = local / plane;
        const int rem = local % plane;
        const int ly = rem / dieW_[d];
        const int lx = rem % dieW_[d];
        return coarseIndex(d, layer, lx / blockSize_, ly / blockSize_,
                           blockSize_, dims_[d][0], dims_[d][1], dims_[d][2],
                           coarseOffset_);
    }
    return -1;
}

double MazeCoarseLowerBound::lowerBoundNode(int node) const {
    const int c = coarseOfNode(node);
    if (c < 0 || c >= int(dist_.size())) return INF;
    return dist_[size_t(c)];
}

bool solveMazeTaskAStar(const MazeSearchTask& task,
                        const MazeTaskAStarOptions& options,
                        MazeTaskSolveStats& stats) {
    const auto start = Clock::now();
    stats = MazeTaskSolveStats();
    TaskAdj adj(task);
    std::vector<uint8_t> targetFlag(size_t(task.totalNodes), 0);
    int64_t tlo[2] = {INT64_MAX, INT64_MAX};
    int64_t thi[2] = {INT64_MIN, INT64_MIN};
    bool haveTargets = false;
    for (int t : task.targets) {
        if (t < 0 || t >= task.totalNodes) continue;
        targetFlag[size_t(t)] = 1;
        int64_t bx = 0, by = 0;
        task.pointCenter(t, bx, by);
        tlo[0] = std::min(tlo[0], bx); tlo[1] = std::min(tlo[1], by);
        thi[0] = std::max(thi[0], bx); thi[1] = std::max(thi[1], by);
        haveTargets = true;
    }
    if (!haveTargets) { stats.seconds = secondsSince(start); return true; }
    // SparseMaze's remainingXY heuristic uses the exact target bounding box
    // (lo/hi in the online search are built from the target access points),
    // which is the tlo/thi computed above from the task's target centers.
    std::vector<double> layerBound(size_t(std::max(0, task.nGlobalLayers)), 0.0);
    if (task.nGlobalLayers > 0 &&
        task.layerDistance.size() >= size_t(task.nGlobalLayers * task.nGlobalLayers)) {
        for (int from = 0; from < task.nGlobalLayers; ++from) {
            double best = INF;
            for (int t : task.targets) {
                const int gl = task.globalLayer(t);
                if (gl >= 0 && gl < task.nGlobalLayers) {
                    const double v = task.layerDistance[size_t(from) * task.nGlobalLayers + gl];
                    if (std::isfinite(v)) best = std::min(best, v);
                }
            }
            layerBound[size_t(from)] = std::isfinite(best) ? best : 0.0;
        }
    }
    std::unique_ptr<MazeCoarseLowerBound> ownedLb;
    const MazeCoarseLowerBound* lb = options.lowerBound;
    if (!lb && options.useHbtLowerBound) {
        ownedLb.reset(new MazeCoarseLowerBound());
        ownedLb->build(task, options.blockSize);
        lb = ownedLb.get();
    }
    const auto prepDone = Clock::now();
    std::vector<double> dist(size_t(task.totalNodes), INF);
    using Item = std::tuple<double, double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    auto heuristic = [&](int node) {
        double h = baseHeuristic(task, node, tlo, thi, layerBound);
        if (lb && lb->ready()) {
            const double c = lb->lowerBoundNode(node);
            if (std::isfinite(c)) h = std::max(h, c);
        }
        return h;
    };
    for (int s : task.sources) {
        if (s < 0 || s >= task.totalNodes) continue;
        if (dist[size_t(s)] > 0.0) {
            dist[size_t(s)] = 0.0;
            const double h = heuristic(s);
            pq.emplace(h, 0.0, s);
        }
    }
    const auto searchStart = Clock::now();
    bool found = false;
    while (!pq.empty()) {
        const auto item = pq.top(); pq.pop();
        const double negG = std::get<1>(item);
        const double g = -negG;
        const int u = std::get<2>(item);
        if (std::abs(g - dist[size_t(u)]) > 1e-12 * std::max(1.0, std::abs(g))) continue;
        if (targetFlag[size_t(u)]) { found = true; break; }
        ++stats.expanded;
        forEachNeighbor(task, adj, u, [&](const TaskNeighbor& nb) {
            const double ng = g + nb.cost;
            if (!(ng < dist[size_t(nb.node)])) return;
            dist[size_t(nb.node)] = ng;
            const double h = heuristic(nb.node);
            pq.emplace(ng + h, -ng, nb.node);
            ++stats.relaxed;
        });
    }
    stats.searchSeconds = secondsSince(searchStart);
    stats.prepareSeconds = std::chrono::duration<double>(prepDone - start).count();
    if (found) {
        const auto bt = Clock::now();
        if (reconstructMazeTaskPath(task, dist, stats))
            stats.reachable = true;
        stats.backtrackSeconds = secondsSince(bt);
    }
    stats.seconds = secondsSince(start);
    return true;
}

bool reconstructMazeTaskPath(const MazeSearchTask& task,
                             const std::vector<double>& dist,
                             MazeTaskSolveStats& stats) {
    if (task.totalNodes <= 0 || dist.size() < size_t(task.totalNodes)) return false;
    TaskAdj adj(task);
    std::vector<uint8_t> sourceFlag(size_t(task.totalNodes), 0);
    for (int s : task.sources)
        if (s >= 0 && s < task.totalNodes) sourceFlag[size_t(s)] = 1;
    int bestTarget = -1;
    double bestDist = INF;
    for (int t : task.targets) {
        if (t < 0 || t >= task.totalNodes) continue;
        const double d = dist[size_t(t)];
        if (d < bestDist) { bestDist = d; bestTarget = t; }
    }
    if (bestTarget < 0 || !std::isfinite(bestDist)) {
        stats.reachable = false;
        return false;
    }
    stats.path.clear();
    int current = bestTarget;
    const int maxSteps = task.totalNodes + 8;
    int steps = 0;
    double accumulated = 0.0;
    while (!sourceFlag[size_t(current)]) {
        if (++steps > maxSteps) return false;
        const double curDist = dist[size_t(current)];
        int bestPrev = -1;
        double bestPrevDist = INF;
        double bestPrevCost = 0.0;
        int bestType = 0, bestSite = -1;
        double bestError = INF;
        auto consider = [&](const TaskNeighbor& nb) {
            const int u = nb.node;
            if (u < 0 || u >= task.totalNodes) return;
            const double du = dist[size_t(u)];
            if (!std::isfinite(du)) return;
            // Prefer a strict decrease; zero-cost edges are not produced by
            // the physical cost model, but guard against loops regardless.
            if (!(du < curDist + 1e-12)) return;
            const double sum = du + nb.cost;
            const double tol = 1e-7 * std::max(1.0, std::max(std::abs(sum), std::abs(curDist)));
            const double err = std::abs(sum - curDist);
            if (err > tol) return;
            if (du < bestPrevDist - 1e-12 ||
                (std::abs(du - bestPrevDist) <= 1e-12 && err < bestError)) {
                bestPrev = u;
                bestPrevDist = du;
                bestPrevCost = nb.cost;
                bestType = nb.type;
                bestSite = nb.site;
                bestError = err;
            }
        };
        forEachNeighbor(task, adj, current, consider);
        if (bestPrev < 0) return false;
        MazeTaskNode pa, pb;
        if (!task.nodeToPoint(bestPrev, pa) || !task.nodeToPoint(current, pb))
            return false;
        MazeTaskPathEdge edge;
        edge.a = pa;
        edge.b = pb;
        edge.type = bestType;
        edge.site = bestSite;
        edge.cost = bestPrevCost;
        stats.path.push_back(edge);
        accumulated += bestPrevCost;
        current = bestPrev;
    }
    std::reverse(stats.path.begin(), stats.path.end());
    const double tol = 1e-6 * std::max(1.0, std::abs(bestDist));
    if (std::abs(accumulated - bestDist) > tol) return false;
    stats.reachable = true;
    stats.cost = accumulated;
    return true;
}

} // namespace native3d

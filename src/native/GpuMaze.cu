#include "GpuMaze.h"
#include <cuda_runtime.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>

namespace native3d {
namespace {
constexpr double INF = std::numeric_limits<double>::infinity();
using Clock = std::chrono::steady_clock;
double secondsSince(Clock::time_point a) {
    return std::chrono::duration<double>(Clock::now() - a).count();
}

struct DevGrid {
    int totalNodes = 0;
    int offset[2] = {0, 0};
    int w[2] = {0, 0};
    int h[2] = {0, 0};
    int layers[2] = {0, 0};
    int plane[2] = {0, 0};
    int layerBase[2] = {0, 0};
    int layerDir[64] = {};
};

struct DevTileGrid {
    int T = 16;
    int totalTiles = 0;
    int tileOffset[2] = {0, 0};
    int tileW[2] = {0, 0};
    int tileH[2] = {0, 0};
};

template <class T>
struct DBuf {
    T* ptr = nullptr;
    bool alloc(size_t n) {
        if (n == 0) return true;
        cudaError_t err = cudaMalloc(&ptr, n * sizeof(T));
        if (err != cudaSuccess) {
            ptr = nullptr;
            return false;
        }
        return true;
    }
    ~DBuf() {
        if (ptr) cudaFree(ptr);
    }
};

__device__ inline int dieOfNode(const DevGrid& g, int node) {
    if (g.plane[1] > 0 && node >= g.offset[1] &&
        node < g.offset[1] + g.plane[1] * g.layers[1]) return 1;
    if (g.plane[0] > 0 && node >= g.offset[0] &&
        node < g.offset[0] + g.plane[0] * g.layers[0]) return 0;
    return -1;
}

__device__ inline int tileOfNode(const DevGrid& g, const DevTileGrid& tg, int node) {
    const int d = dieOfNode(g, node);
    if (d < 0 || tg.tileW[d] <= 0 || tg.tileH[d] <= 0) return 0;
    const int local = node - g.offset[d];
    const int plane = g.plane[d];
    if (plane <= 0) return 0;
    const int layer = local / plane;
    const int rem = local % plane;
    const int y = rem / g.w[d];
    const int x = rem % g.w[d];
    const int tx = x / tg.T;
    const int ty = y / tg.T;
    int tile = tg.tileOffset[d] + (layer * tg.tileH[d] + ty) * tg.tileW[d] + tx;
    if (tile < 0 || tile >= tg.totalTiles) tile = 0;
    return tile;
}

__device__ inline bool atomicMinDouble(double* addr, double value) {
    unsigned long long* bits = reinterpret_cast<unsigned long long*>(addr);
    unsigned long long old = *bits;
    while (true) {
        const double oldVal = __longlong_as_double(static_cast<long long>(old));
        if (!isnan(oldVal) && oldVal <= value) return false;
        const unsigned long long assumed = old;
        const unsigned long long desired =
            static_cast<unsigned long long>(__double_as_longlong(value));
        old = atomicCAS(bits, assumed, desired);
        if (old == assumed) return true;
    }
}

__device__ inline void markChanged(int* changed) {
    if (changed) atomicExch(changed, 1);
}

__global__ void fillDistKernel(double* dist, int n, double value) {
    for (int i = blockIdx.x * blockDim.x + threadIdx.x; i < n;
         i += blockDim.x * gridDim.x)
        dist[i] = value;
}

__global__ void sweepWireKernel(DevGrid g, const double* wireCost, double* dist,
                                int* changed) {
    int tid = blockIdx.x * blockDim.x + threadIdx.x;
    for (int d = 0; d < 2; ++d) {
        if (g.plane[d] <= 0) continue;
        for (int l = 0; l < g.layers[d]; ++l) {
            if (l < 1) continue; // SparseMaze has no wire moves on layer 0.
            const int dir = g.layerDir[g.layerBase[d] + l];
            const int lines = dir == 0 ? g.h[d] : g.w[d];
            if (tid >= lines) {
                tid -= lines;
                continue;
            }
            const int line = tid;
            const int plane = g.plane[d];
            const int base = g.offset[d] + l * plane;
            const int w = g.w[d];
            const int h = g.h[d];
            if (dir == 0) {
                const int row = base + line * w;
                for (int x = 0; x + 1 < w; ++x) {
                    const double c = wireCost[row + x];
                    if (!isfinite(c)) continue;
                    const double du = dist[row + x];
                    if (isfinite(du) && du + c < dist[row + x + 1]) {
                        dist[row + x + 1] = du + c;
                        markChanged(changed);
                    }
                }
                for (int x = w - 1; x >= 1; --x) {
                    const double c = wireCost[row + x - 1];
                    if (!isfinite(c)) continue;
                    const double du = dist[row + x];
                    if (isfinite(du) && du + c < dist[row + x - 1]) {
                        dist[row + x - 1] = du + c;
                        markChanged(changed);
                    }
                }
            } else {
                const int col = base + line;
                for (int y = 0; y + 1 < h; ++y) {
                    const int u = col + y * w;
                    const double c = wireCost[u];
                    if (!isfinite(c)) continue;
                    const double du = dist[u];
                    if (isfinite(du) && du + c < dist[u + w]) {
                        dist[u + w] = du + c;
                        markChanged(changed);
                    }
                }
                for (int y = h - 1; y >= 1; --y) {
                    const int u = col + (y - 1) * w;
                    const double c = wireCost[u];
                    if (!isfinite(c)) continue;
                    const double du = dist[u + w];
                    if (isfinite(du) && du + c < dist[u]) {
                        dist[u] = du + c;
                        markChanged(changed);
                    }
                }
            }
            tid -= lines;
            break;
        }
    }
}

__global__ void sweepViaKernel(DevGrid g, const double* viaCost, double* dist,
                               int* changed) {
    int tid = blockIdx.x * blockDim.x + threadIdx.x;
    int totalPlane = g.plane[0] + g.plane[1];
    if (tid >= totalPlane) return;
    int d = 0;
    int cell = tid;
    if (cell >= g.plane[0]) {
        cell -= g.plane[0];
        d = 1;
    }
    if (g.plane[d] <= 0) return;
    const int plane = g.plane[d];
    const int base = g.offset[d] + cell;
    const int layers = g.layers[d];
    for (int l = 0; l + 1 < layers; ++l) {
        const int u = base + l * plane;
        const double c = viaCost[u];
        if (!isfinite(c)) continue;
        const double du = dist[u];
        if (isfinite(du) && du + c < dist[u + plane]) {
            dist[u + plane] = du + c;
            markChanged(changed);
        }
    }
    for (int l = layers - 1; l >= 1; --l) {
        const int u = base + (l - 1) * plane;
        const double c = viaCost[u];
        if (!isfinite(c)) continue;
        const double du = dist[u + plane];
        if (isfinite(du) && du + c < dist[u]) {
            dist[u] = du + c;
            markChanged(changed);
        }
    }
}

__global__ void relaxHbtKernel(int edgeCount, const int* hbtA, const int* hbtB,
                               const double* hbtCost, double* dist, int* changed) {
    for (int i = blockIdx.x * blockDim.x + threadIdx.x; i < edgeCount;
         i += blockDim.x * gridDim.x) {
        const double c = hbtCost[i];
        if (!isfinite(c)) continue;
        const int a = hbtA[i], b = hbtB[i];
        double da = dist[a];
        if (isfinite(da)) {
            if (atomicMinDouble(&dist[b], da + c)) markChanged(changed);
        }
        double db = dist[b];
        if (isfinite(db)) {
            if (atomicMinDouble(&dist[a], db + c)) markChanged(changed);
        }
    }
}

__device__ inline void localRelax(const DevGrid& g, const DevTileGrid& tg,
                                  double* dist, const unsigned char* curActive,
                                  unsigned char* nextActive, int* changed,
                                  int curTile, int from, int to, double cost) {
    if (!isfinite(cost)) return;
    const int fromTile = tileOfNode(g, tg, from);
    if (curTile >= 0 && fromTile != curTile && curActive && fromTile < tg.totalTiles &&
        !curActive[fromTile]) {
        // The source cell itself was only reached if its tile is active; for
        // safety do not relax from an inactive tile in local mode.
    }
    const double du = dist[from];
    if (!isfinite(du)) return;
    const double cand = du + cost;
    if (atomicMinDouble(&dist[to], cand)) {
        markChanged(changed);
        if (nextActive) {
            const int tt = tileOfNode(g, tg, to);
            if (tt >= 0 && tt < tg.totalTiles) nextActive[tt] = 1;
            if (curTile >= 0 && curTile < tg.totalTiles) nextActive[curTile] = 1;
        }
    }
}

__global__ void localTileKernel(DevGrid g, DevTileGrid tg, const double* wireCost,
                                const double* viaCost, double* dist,
                                const unsigned char* curActive,
                                unsigned char* nextActive, int* changed) {
    const int tile = blockIdx.x;
    if (tile >= tg.totalTiles || !curActive || !curActive[tile]) return;
    int d = tile >= tg.tileOffset[1] ? 1 : 0;
    if (tile < tg.tileOffset[0]) return;
    if (d == 1 && (tg.tileW[1] == 0 || tg.tileH[1] == 0)) d = 0;
    const int local = tile - tg.tileOffset[d];
    const int perLayer = tg.tileW[d] * tg.tileH[d];
    if (perLayer <= 0) return;
    const int layer = local / perLayer;
    if (layer >= g.layers[d]) return;
    const int rem = local % perLayer;
    const int ty = rem / tg.tileW[d];
    const int tx = rem % tg.tileW[d];
    const int T = tg.T;
    const int area = T * T;
    const int w = g.w[d], h = g.h[d], plane = g.plane[d];
    const int offset = g.offset[d];
    for (int idx = threadIdx.x; idx < area; idx += blockDim.x) {
        const int ix = idx % T, iy = idx / T;
        const int lx = tx * T + ix, ly = ty * T + iy;
        if (lx >= w || ly >= h) continue;
        const int node = offset + (layer * plane) + ly * w + lx;
        const double du = dist[node];
        if (!isfinite(du)) continue;
        if (layer >= 1) {
            const int dir = g.layerDir[g.layerBase[d] + layer];
            if (dir == 0) {
                if (lx + 1 < w)
                    localRelax(g, tg, dist, curActive, nextActive, changed, tile,
                               node, node + 1, wireCost[node]);
                if (lx > 0)
                    localRelax(g, tg, dist, curActive, nextActive, changed, tile,
                               node, node - 1, wireCost[node - 1]);
            } else {
                if (ly + 1 < h)
                    localRelax(g, tg, dist, curActive, nextActive, changed, tile,
                               node, node + w, wireCost[node]);
                if (ly > 0)
                    localRelax(g, tg, dist, curActive, nextActive, changed, tile,
                               node, node - w, wireCost[node - w]);
            }
        }
        if (layer + 1 < g.layers[d])
            localRelax(g, tg, dist, curActive, nextActive, changed, tile,
                       node, node + plane, viaCost[node]);
        if (layer > 0)
            localRelax(g, tg, dist, curActive, nextActive, changed, tile,
                       node, node - plane, viaCost[node - plane]);
    }
}

__global__ void localHbtKernel(DevGrid g, DevTileGrid tg, int edgeCount,
                               const int* hbtA, const int* hbtB,
                               const double* hbtCost, double* dist,
                               unsigned char* nextActive, int* changed) {
    for (int i = blockIdx.x * blockDim.x + threadIdx.x; i < edgeCount;
         i += blockDim.x * gridDim.x) {
        const double c = hbtCost[i];
        if (!isfinite(c)) continue;
        const int a = hbtA[i], b = hbtB[i];
        const double da = dist[a];
        if (isfinite(da) && atomicMinDouble(&dist[b], da + c)) {
            markChanged(changed);
            if (nextActive) {
                const int tt = tileOfNode(g, tg, b);
                if (tt >= 0 && tt < tg.totalTiles) nextActive[tt] = 1;
            }
        }
        const double db = dist[b];
        if (isfinite(db) && atomicMinDouble(&dist[a], db + c)) {
            markChanged(changed);
            if (nextActive) {
                const int tt = tileOfNode(g, tg, a);
                if (tt >= 0 && tt < tg.totalTiles) nextActive[tt] = 1;
            }
        }
    }
}

bool buildDeviceGrid(const MazeSearchTask& task, DevGrid& g, int& totalLayers) {
    std::memset(&g, 0, sizeof(g));
    g.totalNodes = task.totalNodes;
    totalLayers = 0;
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        g.offset[d] = die.offset;
        g.w[d] = die.w;
        g.h[d] = die.h;
        g.layers[d] = die.layers;
        g.plane[d] = die.w * die.h;
        g.layerBase[d] = totalLayers;
        if (totalLayers + die.layers > 64) return false;
        for (int l = 0; l < die.layers; ++l) {
            if (l < int(die.layerDir.size()))
                g.layerDir[totalLayers + l] = die.layerDir[size_t(l)];
            else
                g.layerDir[totalLayers + l] = 0;
        }
        totalLayers += die.layers;
    }
    return true;
}

bool buildTileGrid(const MazeSearchTask& task, int tileSize, DevTileGrid& tg) {
    std::memset(&tg, 0, sizeof(tg));
    tg.T = std::max(1, tileSize);
    int total = 0;
    tg.tileOffset[0] = 0;
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        if (d > 0) tg.tileOffset[d] = total;
        tg.tileW[d] = die.w > 0 ? (die.w + tg.T - 1) / tg.T : 0;
        tg.tileH[d] = die.h > 0 ? (die.h + tg.T - 1) / tg.T : 0;
        total += die.layers * tg.tileW[d] * tg.tileH[d];
    }
    tg.totalTiles = total;
    return true;
}

bool checkCuda(GpuMazeResult& result, const char* where, bool& oom) {
    const cudaError_t err = cudaGetLastError();
    if (err == cudaSuccess) return true;
    result.error = std::string(where) + ": " + cudaGetErrorString(err);
    if (err == cudaErrorMemoryAllocation) result.outOfMemory = true;
    result.fallback = true;
    return false;
}

int hostTileOfNode(const MazeSearchTask& task, const DevTileGrid& tg, int node) {
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        const int count = die.nodeCount();
        if (node < die.offset || node >= die.offset + count) continue;
        const int local = node - die.offset;
        const int plane = die.w * die.h;
        if (plane <= 0) return 0;
        const int layer = local / plane;
        const int rem = local % plane;
        const int y = rem / die.w;
        const int x = rem % die.w;
        return tg.tileOffset[d] + (layer * tg.tileH[d] + y / tg.T) * tg.tileW[d] +
               x / tg.T;
    }
    return 0;
}

} // namespace

bool gpuMazeAvailable() {
    static std::atomic<int> cached{-1};
    int value = cached.load(std::memory_order_relaxed);
    if (value >= 0) return value != 0;
    int count = 0;
    cudaError_t err = cudaGetDeviceCount(&count);
    value = (err == cudaSuccess && count > 0) ? 1 : 0;
    cached.store(value, std::memory_order_relaxed);
    return value != 0;
}

GpuMazeResult solveMazeTaskGpu(const MazeSearchTask& task,
                              const GpuMazeOptions& options,
                              const Deadline* deadline) {
    const auto start = Clock::now();
    GpuMazeResult result;
    result.cudaAvailable = gpuMazeAvailable();
    if (!result.cudaAvailable) {
        result.fallback = true;
        result.error = "CUDA device unavailable";
        result.totalSeconds = secondsSince(start);
        return result;
    }
    int deviceCount = 0;
    if (cudaGetDeviceCount(&deviceCount) != cudaSuccess || options.device < 0 ||
        options.device >= deviceCount) {
        result.fallback = true;
        result.error = "requested CUDA device unavailable";
        result.totalSeconds = secondsSince(start);
        return result;
    }
    if (cudaSetDevice(options.device) != cudaSuccess) {
        result.fallback = true;
        result.error = "cudaSetDevice failed";
        result.totalSeconds = secondsSince(start);
        return result;
    }
    if (task.totalNodes <= 0) {
        result.converged = true;
        result.ok = true;
        result.reachable = false;
        result.totalSeconds = secondsSince(start);
        return result;
    }
    if (task.sources.empty() || task.targets.empty()) {
        result.converged = true;
        result.ok = true;
        result.reachable = false;
        result.totalSeconds = secondsSince(start);
        return result;
    }
    DevGrid g;
    int totalLayers = 0;
    if (!buildDeviceGrid(task, g, totalLayers)) {
        result.fallback = true;
        result.error = "too many layers for GPU grid metadata";
        result.totalSeconds = secondsSince(start);
        return result;
    }
    DevTileGrid tg;
    buildTileGrid(task, options.tileSize, tg);

    const auto transferStart = Clock::now();
    const size_t n = size_t(task.totalNodes);
    std::vector<double> hostWire(n, INF), hostVia(n, INF), hostDist(n, INF);
    for (int d = 0; d < 2; ++d) {
        const auto& die = task.dies[d];
        const size_t count = size_t(die.nodeCount());
        if (count == 0) continue;
        if (die.wireCost.size() != count || die.viaCost.size() != count) {
            result.fallback = true;
            result.error = "task cost array size mismatch";
            result.totalSeconds = secondsSince(start);
            return result;
        }
        std::copy(die.wireCost.begin(), die.wireCost.end(),
                  hostWire.begin() + die.offset);
        std::copy(die.viaCost.begin(), die.viaCost.end(),
                  hostVia.begin() + die.offset);
    }
    for (int s : task.sources)
        if (s >= 0 && s < task.totalNodes) hostDist[size_t(s)] = 0.0;

    const int edgeCount = int(task.hbtEdges.size());
    std::vector<int> hostA(size_t(edgeCount), -1), hostB(size_t(edgeCount), -1);
    std::vector<double> hostCost(size_t(edgeCount), INF);
    for (int i = 0; i < edgeCount; ++i) {
        const auto& e = task.hbtEdges[size_t(i)];
        hostA[size_t(i)] = e.a;
        hostB[size_t(i)] = e.b;
        hostCost[size_t(i)] = e.cost;
    }
    std::vector<unsigned char> hostActive;
    if (options.useLocalScan && tg.totalTiles > 0) {
        hostActive.assign(size_t(tg.totalTiles), 0);
        for (int s : task.sources) {
            if (s < 0 || s >= task.totalNodes) continue;
            const int t = hostTileOfNode(task, tg, s);
            if (t >= 0 && t < tg.totalTiles) hostActive[size_t(t)] = 1;
        }
    }

    DBuf<double> dWire, dVia, dDist, dHbtCost;
    DBuf<int> dHbtA, dHbtB, dChanged;
    DBuf<unsigned char> dActiveCur, dActiveNext;
    bool oom = false;
    auto allocFail = [&](const char* what) {
        result.fallback = true;
        result.outOfMemory = true;
        result.error = std::string("cudaMalloc failed: ") + what;
    };
    if (!dWire.alloc(n) || !dVia.alloc(n) || !dDist.alloc(n)) allocFail("cost/dist");
    if (!oom && !result.fallback && edgeCount > 0 &&
        (!dHbtA.alloc(size_t(edgeCount)) || !dHbtB.alloc(size_t(edgeCount)) ||
         !dHbtCost.alloc(size_t(edgeCount)))) allocFail("hbt");
    if (!result.fallback && !dChanged.alloc(1)) allocFail("changed");
    if (!result.fallback && options.useLocalScan && tg.totalTiles > 0 &&
        (!dActiveCur.alloc(size_t(tg.totalTiles)) ||
         !dActiveNext.alloc(size_t(tg.totalTiles)))) allocFail("active");
    if (result.fallback) {
        result.transferSeconds = secondsSince(transferStart);
        result.totalSeconds = secondsSince(start);
        return result;
    }
    auto copyIn = [&]() -> bool {
        if (cudaMemcpy(dWire.ptr, hostWire.data(), n * sizeof(double),
                       cudaMemcpyHostToDevice) != cudaSuccess) return false;
        if (cudaMemcpy(dVia.ptr, hostVia.data(), n * sizeof(double),
                       cudaMemcpyHostToDevice) != cudaSuccess) return false;
        if (cudaMemcpy(dDist.ptr, hostDist.data(), n * sizeof(double),
                       cudaMemcpyHostToDevice) != cudaSuccess) return false;
        if (edgeCount > 0) {
            if (cudaMemcpy(dHbtA.ptr, hostA.data(), size_t(edgeCount) * sizeof(int),
                           cudaMemcpyHostToDevice) != cudaSuccess) return false;
            if (cudaMemcpy(dHbtB.ptr, hostB.data(), size_t(edgeCount) * sizeof(int),
                           cudaMemcpyHostToDevice) != cudaSuccess) return false;
            if (cudaMemcpy(dHbtCost.ptr, hostCost.data(), size_t(edgeCount) * sizeof(double),
                           cudaMemcpyHostToDevice) != cudaSuccess) return false;
        }
        if (options.useLocalScan && tg.totalTiles > 0) {
            if (cudaMemcpy(dActiveCur.ptr, hostActive.data(), size_t(tg.totalTiles),
                           cudaMemcpyHostToDevice) != cudaSuccess) return false;
            if (cudaMemset(dActiveNext.ptr, 0, size_t(tg.totalTiles)) != cudaSuccess)
                return false;
        }
        int zero = 0;
        if (cudaMemcpy(dChanged.ptr, &zero, sizeof(int), cudaMemcpyHostToDevice) != cudaSuccess)
            return false;
        return true;
    };
    if (!copyIn()) {
        checkCuda(result, "host-to-device transfer", oom);
        result.transferSeconds = secondsSince(transferStart);
        result.totalSeconds = secondsSince(start);
        return result;
    }
    result.transferSeconds = secondsSince(transferStart);

    const auto computeStart = Clock::now();
    const uint64_t maxRounds = options.maxRounds > 0
        ? uint64_t(options.maxRounds)
        : uint64_t(std::max(1, task.totalNodes)) + 16;
    int hostChanged = 0;
    bool converged = false;
    uint64_t rounds = 0;
    bool timedOut = false;
    auto deadlineExpired = [&]() {
        if (deadline && gpuDeadlineExpired(deadline)) return true;
        if (options.maxSeconds > 0 &&
            std::chrono::duration<double>(Clock::now() - start).count() > options.maxSeconds)
            return true;
        return false;
    };
    while (rounds < maxRounds) {
        ++rounds;
        if (cudaMemset(dChanged.ptr, 0, sizeof(int)) != cudaSuccess) {
            checkCuda(result, "reset changed", oom);
            break;
        }
        if (!options.useLocalScan) {
            const int lines = [&]() {
                int total = 0;
                for (int d = 0; d < 2; ++d) {
                    const auto& die = task.dies[d];
                    for (int l = 1; l < die.layers; ++l) {
                        const int dir = l < int(die.layerDir.size())
                            ? die.layerDir[size_t(l)] : 0;
                        total += dir == 0 ? die.h : die.w;
                    }
                }
                return total;
            }();
            if (lines > 0)
                sweepWireKernel<<<(lines + 127) / 128, 128>>>(
                    g, dWire.ptr, dDist.ptr, dChanged.ptr);
            const int columns = [&]() {
                int total = 0;
                for (int d = 0; d < 2; ++d)
                    total += task.dies[d].w * task.dies[d].h;
                return total;
            }();
            if (columns > 0)
                sweepViaKernel<<<(columns + 255) / 256, 256>>>(
                    g, dVia.ptr, dDist.ptr, dChanged.ptr);
            if (edgeCount > 0) {
                int blocks = std::min(1024, (edgeCount + 255) / 256);
                relaxHbtKernel<<<blocks, 256>>>(
                    edgeCount, dHbtA.ptr, dHbtB.ptr, dHbtCost.ptr,
                    dDist.ptr, dChanged.ptr);
            }
        } else {
            if (tg.totalTiles > 0)
                localTileKernel<<<tg.totalTiles, 256>>>(
                    g, tg, dWire.ptr, dVia.ptr, dDist.ptr,
                    dActiveCur.ptr, dActiveNext.ptr, dChanged.ptr);
            if (edgeCount > 0) {
                int blocks = std::min(1024, (edgeCount + 255) / 256);
                localHbtKernel<<<blocks, 256>>>(
                    g, tg, edgeCount, dHbtA.ptr, dHbtB.ptr, dHbtCost.ptr,
                    dDist.ptr, dActiveNext.ptr, dChanged.ptr);
            }
        }
        if (cudaGetLastError() != cudaSuccess) {
            checkCuda(result, "maze kernel launch", oom);
            break;
        }
        if (cudaMemcpy(&hostChanged, dChanged.ptr, sizeof(int),
                       cudaMemcpyDeviceToHost) != cudaSuccess) {
            checkCuda(result, "changed readback", oom);
            break;
        }
        if (options.useLocalScan && tg.totalTiles > 0) {
            std::swap(dActiveCur.ptr, dActiveNext.ptr);
            if (cudaMemset(dActiveNext.ptr, 0, size_t(tg.totalTiles)) != cudaSuccess) {
                checkCuda(result, "clear active tiles", oom);
                break;
            }
        }
        if (hostChanged == 0) {
            converged = true;
            break;
        }
        if (deadlineExpired()) { timedOut = true; break; }
    }
    result.rounds = rounds;
    result.computeSeconds = secondsSince(computeStart);
    result.converged = converged;
    if (!converged) {
        result.fallback = true;
        result.ok = false;
        if (timedOut) result.timeout = true;
        if (result.error.empty()) {
            result.error = timedOut ? "GPU maze search timeout"
                                    : "GPU maze sweep did not converge";
        }
        result.totalSeconds = secondsSince(start);
        return result;
    }

    const auto transferBackStart = Clock::now();
    if (cudaMemcpy(hostDist.data(), dDist.ptr, n * sizeof(double),
                   cudaMemcpyDeviceToHost) != cudaSuccess) {
        checkCuda(result, "device-to-host distance readback", oom);
        result.totalSeconds = secondsSince(start);
        return result;
    }
    result.transferSeconds += secondsSince(transferBackStart);
    const auto backtrackStart = Clock::now();
    MazeTaskSolveStats solve;
    const bool reconstructed = reconstructMazeTaskPath(task, hostDist, solve);
    solve.seconds = secondsSince(backtrackStart);
    result.backtrackSeconds = solve.seconds;
    if (!reconstructed) {
        // Distinguish exact unreachability from an inconsistent path backtrace:
        // if no target distance is finite, the converged labels prove no path.
        bool finiteTarget = false;
        for (int t : task.targets)
            if (t >= 0 && t < task.totalNodes && std::isfinite(hostDist[size_t(t)]))
                finiteTarget = true;
        if (finiteTarget) {
            result.fallback = true;
            result.ok = false;
            result.error = "GPU distance labels converged but path reconstruction failed";
            result.totalSeconds = secondsSince(start);
            return result;
        }
        solve.reachable = false;
        solve.cost = INF;
        solve.path.clear();
    } else {
        solve.reachable = true;
    }
    solve.expanded = 0;
    solve.relaxed = rounds; // keep round count visible in solver stats too
    result.solve = solve;
    result.reachable = solve.reachable;
    result.ok = true;
    result.fallback = false;
    result.totalSeconds = secondsSince(start);
    return result;
}

std::vector<GpuMazeResult> solveMazeTaskBatchGpu(
    const std::vector<MazeSearchTask>& tasks,
    const GpuMazeOptions& options,
    const Deadline* deadline,
    int batchSize) {
    std::vector<GpuMazeResult> results;
    results.reserve(tasks.size());
    (void)batchSize;
    for (const auto& task : tasks) {
        if (deadline && gpuDeadlineExpired(deadline)) {
            GpuMazeResult r;
            r.fallback = true;
            r.timeout = true;
            r.error = "batch deadline expired";
            results.push_back(std::move(r));
            continue;
        }
        results.push_back(solveMazeTaskGpu(task, options, deadline));
    }
    return results;
}

struct GpuMazeBatchExecutor::Impl {
    struct Job {
        MazeSearchTask task;
        GpuMazeOptions options;
        const Deadline* deadline = nullptr;
        int batchSize = 1;
        GpuMazeResult result;
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::shared_ptr<Job>> queue;
    std::thread worker;
    bool stop = false;

    Impl() : worker([this]() { run(); }) {}

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
        }
        cv.notify_all();
        if (worker.joinable()) worker.join();
    }

    void run() {
        while (true) {
            std::vector<std::shared_ptr<Job>> batch;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&]() { return stop || !queue.empty(); });
                if (stop && queue.empty()) return;
                // Coalesce requests that are already pending, or wait briefly
                // for other completion workers to arrive.  Batch size is
                // encoded by the first request up to the queue length.
                const size_t wanted = size_t(std::max(1, queue.front()->batchSize));
                // A small grace window lets independent worker threads submit
                // their per-pass tasks together without delaying lone calls.
                auto until = std::chrono::steady_clock::now() +
                             std::chrono::microseconds(200);
                while (queue.size() < wanted && !stop) {
                    if (cv.wait_until(lock, until) == std::cv_status::timeout) break;
                }
                while (!queue.empty() && batch.size() < wanted) {
                    batch.push_back(queue.front());
                    queue.pop_front();
                }
            }
            // Serve the collected tasks on the single GPU thread, in chunks.
            for (auto& job : batch) {
                GpuMazeResult r;
                if (job->deadline && gpuDeadlineExpired(job->deadline)) {
                    r.fallback = true;
                    r.timeout = true;
                    r.error = "scheduled GPU task deadline expired";
                } else {
                    r = solveMazeTaskGpu(job->task, job->options, job->deadline);
                }
                {
                    std::lock_guard<std::mutex> lock(job->mutex);
                    job->result = std::move(r);
                    job->done = true;
                }
                job->cv.notify_one();
            }
        }
    }

    GpuMazeResult submit(MazeSearchTask task, const GpuMazeOptions& options,
                         const Deadline* deadline, int batchSize) {
        auto job = std::make_shared<Job>();
        job->task = std::move(task);
        job->options = options;
        job->deadline = deadline;
        job->batchSize = std::max(1, batchSize);
        {
            std::lock_guard<std::mutex> lock(mutex);
            queue.push_back(job);
        }
        cv.notify_one();
        std::unique_lock<std::mutex> lock(job->mutex);
        job->cv.wait(lock, [&]() { return job->done; });
        return std::move(job->result);
    }
};

GpuMazeBatchExecutor::GpuMazeBatchExecutor() : impl(new Impl()) {}
GpuMazeBatchExecutor::~GpuMazeBatchExecutor() { delete impl; }
GpuMazeBatchExecutor& GpuMazeBatchExecutor::instance() {
    static GpuMazeBatchExecutor executor;
    return executor;
}
GpuMazeResult GpuMazeBatchExecutor::submit(MazeSearchTask task,
                                           const GpuMazeOptions& options,
                                           const Deadline* deadline,
                                           int batchSize) {
    return impl->submit(std::move(task), options, deadline, batchSize);
}

} // namespace native3d

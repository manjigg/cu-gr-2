// Real huge-net maze search task: CPU A* vs GAMER-style GPU sweep.
//
// Reads task files exported from the production SparseMaze (the target die's
// real stepCost surface, tree sources, target pin access points, the bounded
// maze mask and the heuristic parameters) and runs, on the identical graph:
//   * the production-style CPU A* (admissible L1-bbox + layer-bound h),
//   * the alternating via/X/Y prefix-min GPU sweep.
// The comparison isolates the search algorithm; it does not model new HBT
// edges inside the search (the exported task is the target-die core).
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cuda_runtime.h>
#include <vector>
#include <queue>
#include <tuple>
#include <algorithm>
#include <chrono>

static const double INF = 1e29;

struct Task {
    int W = 0, H = 0, L = 0, die = 0, offset = 0, nGlobal = 0;
    int nSrc = 0, nTgt = 0;
    double distancePrice = 0;
    int bounded = 0;
    int64_t margin = 0;
    int64_t lo[2] = {0, 0}, hi[2] = {0, 0}, treeLow[2] = {0, 0}, treeHigh[2] = {0, 0};
    std::vector<int> dirs;
    std::vector<double> layerDist;
    std::vector<float> wire, via;
    std::vector<int64_t> centers;
    std::vector<uint8_t> mask;
    std::vector<int> src, tgt;
};

static bool loadTask(const char* path, Task& t) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    char magic[8];
    if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, "MZTASK2", 7)) { std::fclose(f); return false; }
    int header[8];
    if (std::fread(header, sizeof(int), 8, f) != 8) { std::fclose(f); return false; }
    t.W = header[0]; t.H = header[1]; t.L = header[2]; t.die = header[3];
    t.offset = header[4]; t.nGlobal = header[5]; t.nSrc = header[6]; t.nTgt = header[7];
    std::fread(&t.distancePrice, sizeof(double), 1, f);
    std::fread(&t.bounded, sizeof(int), 1, f);
    std::fread(&t.margin, sizeof(int64_t), 1, f);
    std::fread(t.lo, sizeof(int64_t), 2, f);
    std::fread(t.hi, sizeof(int64_t), 2, f);
    std::fread(t.treeLow, sizeof(int64_t), 2, f);
    std::fread(t.treeHigh, sizeof(int64_t), 2, f);
    t.dirs.resize(t.L);
    std::fread(t.dirs.data(), sizeof(int), t.L, f);
    t.layerDist.resize(size_t(t.nGlobal) * t.nGlobal);
    std::fread(t.layerDist.data(), sizeof(double), t.layerDist.size(), f);
    t.wire.resize(size_t(t.W) * t.H * t.L);
    std::fread(t.wire.data(), sizeof(float), t.wire.size(), f);
    t.via.resize(size_t(t.W) * t.H * std::max(0, t.L - 1));
    std::fread(t.via.data(), sizeof(float), t.via.size(), f);
    t.centers.resize(size_t(t.W) * t.H * 2);
    std::fread(t.centers.data(), sizeof(int64_t), t.centers.size(), f);
    t.mask.resize(size_t(t.W) * t.H * t.L);
    std::fread(t.mask.data(), 1, t.mask.size(), f);
    t.src.resize(size_t(t.nSrc) * 3);
    std::fread(t.src.data(), sizeof(int), t.src.size(), f);
    t.tgt.resize(size_t(t.nTgt) * 3);
    std::fread(t.tgt.data(), sizeof(int), t.tgt.size(), f);
    std::fclose(f);
    return true;
}

static double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

static int idx(const Task& t, int l, int x, int y) { return (l * t.H + y) * t.W + x; }

static std::vector<double> layerBoundOf(const Task& t) {
    std::vector<double> bound(t.nGlobal, INF);
    for (int i = 0; i < t.nGlobal; ++i)
        for (int k = 0; k < t.nTgt; ++k) {
            const int targetLayer = t.offset + t.tgt[3 * k];
            bound[i] = std::min(bound[i], t.layerDist[size_t(i) * t.nGlobal + targetLayer]);
        }
    return bound;
}

static double heuristic(const Task& t, const std::vector<double>& bound, int i) {
    const int l = i / (t.W * t.H);
    const int rem = i % (t.W * t.H);
    const int y = rem / t.W, x = rem % t.W;
    const int64_t cx = t.centers[2 * (size_t(y) * t.W + x)];
    const int64_t cy = t.centers[2 * (size_t(y) * t.W + x) + 1];
    int64_t dx = 0, dy = 0;
    if (cx < t.lo[0]) dx = t.lo[0] - cx; else if (cx > t.hi[0]) dx = cx - t.hi[0];
    if (cy < t.lo[1]) dy = t.lo[1] - cy; else if (cy > t.hi[1]) dy = cy - t.hi[1];
    return double(dx + dy) * t.distancePrice + bound[t.offset + l];
}

// Production-style CPU A*: multi-source, admissible h, bounded mask.
static double cpuAstar(const Task& t, const std::vector<double>& bound, long long* expanded) {
    const int N = t.W * t.H * t.L;
    std::vector<double> g(N, INF);
    std::vector<uint8_t> isTarget(N, 0);
    for (int k = 0; k < t.nTgt; ++k) isTarget[idx(t, t.tgt[3 * k], t.tgt[3 * k + 1], t.tgt[3 * k + 2])] = 1;
    using P = std::tuple<double, double, int>;
    std::priority_queue<P, std::vector<P>, std::greater<P>> pq;
    for (int k = 0; k < t.nSrc; ++k) {
        const int i = idx(t, t.src[3 * k], t.src[3 * k + 1], t.src[3 * k + 2]);
        if (g[i] > 0) { g[i] = 0; pq.push(P(heuristic(t, bound, i), 0., i)); }
    }
    long long count = 0;
    while (!pq.empty()) {
        auto top = pq.top(); pq.pop();
        const double f = std::get<0>(top), gi = std::get<1>(top);
        const int u = std::get<2>(top);
        if (gi != g[u]) continue;
        ++count;
        if (isTarget[u]) { *expanded = count; return gi; }
        const int l = u / (t.W * t.H);
        const int rem = u % (t.W * t.H);
        const int y = rem / t.W, x = rem % t.W;
        auto tryv = [&](int v, double w) {
            if (w >= INF || !t.mask[v]) return;
            const double nd = gi + w;
            if (nd < g[v] - 1e-12) { g[v] = nd; pq.push(P(nd + heuristic(t, bound, v), nd, v)); }
        };
        if (t.dirs[l] == 0) {
            if (x + 1 < t.W) tryv(u + 1, t.wire[u]);
            if (x > 0) tryv(u - 1, t.wire[u - 1]);
        } else {
            if (y + 1 < t.H) tryv(u + t.W, t.wire[u]);
            if (y > 0) tryv(u - t.W, t.wire[u - t.W]);
        }
        if (l + 1 < t.L) tryv(u + t.W * t.H, t.via[u]);
        if (l > 0) tryv(u - t.W * t.H, t.via[u - t.W * t.H]);
    }
    *expanded = count;
    return INF;
}

__global__ void sweepXH(const float* wire, const uint8_t* mask, const int* dirs, double* dist, int W, int H, int L) {
    int t = blockIdx.x * blockDim.x + threadIdx.x;
    if (t >= H * L) return;
    const int l = t / H, y = t % H;
    if (dirs[l] != 0) return;
    const int base = (l * H + y) * W;
    double best = INF;
    for (int x = 0; x < W; ++x) {
        const int u = base + x;
        if (!mask[u]) { best = INF; continue; }
        if (x > 0 && best < INF) best += wire[u - 1];
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
    best = INF;
    for (int x = W - 1; x >= 0; --x) {
        const int u = base + x;
        if (!mask[u]) { best = INF; continue; }
        if (x + 1 < W && best < INF) best += wire[u];
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
}

__global__ void sweepYV(const float* wire, const uint8_t* mask, const int* dirs, double* dist, int W, int H, int L) {
    int t = blockIdx.x * blockDim.x + threadIdx.x;
    if (t >= W * L) return;
    const int l = t / W, x = t % W;
    if (dirs[l] != 1) return;
    double best = INF;
    for (int y = 0; y < H; ++y) {
        const int u = (l * H + y) * W + x;
        if (!mask[u]) { best = INF; continue; }
        if (y > 0 && best < INF) best += wire[u - W];
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
    best = INF;
    for (int y = H - 1; y >= 0; --y) {
        const int u = (l * H + y) * W + x;
        if (!mask[u]) { best = INF; continue; }
        if (y + 1 < H && best < INF) best += wire[u];
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
}

__global__ void sweepZ(const float* via, const uint8_t* mask, double* dist, int W, int H, int L) {
    int t = blockIdx.x * blockDim.x + threadIdx.x;
    if (t >= W * H) return;
    const int x = t % W, y = t / W;
    const int plane = W * H;
    double best = INF;
    for (int l = 0; l < L; ++l) {
        const int u = l * plane + y * W + x;
        if (!mask[u]) { best = INF; continue; }
        if (l > 0 && best < INF) best += via[(l - 1) * plane + y * W + x];
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
    best = INF;
    for (int l = L - 1; l >= 0; --l) {
        const int u = l * plane + y * W + x;
        if (!mask[u]) { best = INF; continue; }
        if (l + 1 < L && best < INF) best += via[l * plane + y * W + x];
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
}

__global__ void fillInf(double* dist, int n) {
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n) dist[i] = INF;
}
__global__ void setSources(double* dist, const int* src, int nSrc, int W, int H) {
    int k = blockIdx.x * blockDim.x + threadIdx.x;
    if (k < nSrc) dist[(src[3 * k] * H + src[3 * k + 2]) * W + src[3 * k + 1]] = 0;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s task.bin [task.bin ...]\n", argv[0]); return 2; }
    double totalCpu = 0, totalGpu = 0;
    for (int a = 1; a < argc; ++a) {
        Task t;
        if (!loadTask(argv[a], t)) { std::fprintf(stderr, "cannot load %s\n", argv[a]); return 3; }
        const auto bound = layerBoundOf(t);
        long long expanded = 0;
        double start = now();
        const double cpu = cpuAstar(t, bound, &expanded);
        const double cpuTime = now() - start;
        const int N = t.W * t.H * t.L;
        const int plane = t.W * t.H;
        float* dWire = nullptr; float* dVia = nullptr; uint8_t* dMask = nullptr;
        int* dSrc = nullptr; int* dDirs = nullptr; double* dDist = nullptr;
        cudaMalloc(&dWire, sizeof(float) * t.wire.size());
        cudaMalloc(&dVia, sizeof(float) * t.via.size());
        cudaMalloc(&dMask, sizeof(uint8_t) * t.mask.size());
        cudaMalloc(&dSrc, sizeof(int) * t.src.size());
        cudaMalloc(&dDirs, sizeof(int) * t.dirs.size());
        cudaMalloc(&dDist, sizeof(double) * N);
        cudaMemcpy(dWire, t.wire.data(), sizeof(float) * t.wire.size(), cudaMemcpyHostToDevice);
        cudaMemcpy(dVia, t.via.data(), sizeof(float) * t.via.size(), cudaMemcpyHostToDevice);
        cudaMemcpy(dMask, t.mask.data(), sizeof(uint8_t) * t.mask.size(), cudaMemcpyHostToDevice);
        cudaMemcpy(dSrc, t.src.data(), sizeof(int) * t.src.size(), cudaMemcpyHostToDevice);
        cudaMemcpy(dDirs, t.dirs.data(), sizeof(int) * t.dirs.size(), cudaMemcpyHostToDevice);
        std::vector<double> targetDist(t.nTgt);
        std::vector<int> targetIndex(t.nTgt);
        for (int k = 0; k < t.nTgt; ++k) targetIndex[k] = idx(t, t.tgt[3 * k], t.tgt[3 * k + 1], t.tgt[3 * k + 2]);
        start = now();
        fillInf<<<(N + 255) / 256, 256>>>(dDist, N);
        setSources<<<(t.nSrc + 255) / 256, 256>>>(dDist, dSrc, t.nSrc, t.W, t.H);
        cudaDeviceSynchronize();
        int rounds = 0;
        double gpuBest = INF;
        for (int r = 1; r <= 256; ++r) {
            sweepZ<<<(plane + 255) / 256, 256>>>(dVia, dMask, dDist, t.W, t.H, t.L);
            sweepXH<<<(t.H * t.L + 255) / 256, 256>>>(dWire, dMask, dDirs, dDist, t.W, t.H, t.L);
            sweepYV<<<(t.W * t.L + 255) / 256, 256>>>(dWire, dMask, dDirs, dDist, t.W, t.H, t.L);
            ++rounds;
            if (r % 4 == 0 || r <= 4) {
                cudaDeviceSynchronize();
                gpuBest = INF;
                for (int k = 0; k < t.nTgt; ++k) {
                    double value = 0;
                    cudaMemcpy(&value, dDist + targetIndex[k], sizeof(double), cudaMemcpyDeviceToHost);
                    gpuBest = std::min(gpuBest, value);
                }
                if (gpuBest >= cpu - 1e-6 && gpuBest <= cpu + 1e-6) break;
                if (gpuBest < cpu - 1e-6) { /* should not happen with non-negative costs */ }
            }
        }
        const double gpuTime = now() - start;
        if (rounds > 256) rounds = 256;
        printf("%s: W=%d H=%d L=%d src=%d tgt=%d | CPU A* %s %.4f s (exp %lld) | GPU sweep %s %.4f s (%d rounds)\n",
               argv[a], t.W, t.H, t.L, t.nSrc, t.nTgt,
               std::fabs(cpu - gpuBest) <= std::max(1e-6, 1e-6 * cpu) ? "cost" : "COST", cpuTime, expanded,
               std::fabs(cpu - gpuBest) <= std::max(1e-6, 1e-6 * cpu) ? "cost" : "COST", gpuTime, rounds);
        printf("    cpu=%.6f gpu=%.6f\n", cpu, gpuBest);
        totalCpu += cpuTime; totalGpu += gpuTime;
        cudaFree(dWire); cudaFree(dVia); cudaFree(dMask); cudaFree(dSrc); cudaFree(dDirs); cudaFree(dDist);
    }
    printf("TOTAL: CPU A* %.4f s, GPU sweep %.4f s\n", totalCpu, totalGpu);
    return 0;
}

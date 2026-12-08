// Standalone probe: GPU nearest-tree-vertex selection for the maze's next-pin
// scan.  The production scan issues one boost R-tree nearest query per
// unconnected pin per growth pass (~318 us/pass on bp).  This kernel instead
// computes, for every pin, the nearest tree vertex by Euclidean distance with
// one CUDA block per pin, and returns the winning vertex index.
//
// Build:
//   nvcc -O3 -std=c++17 -arch=sm_80 gpu_select_bench.cu -o gpu_select_bench
// Run:
//   ./gpu_select_bench
//
// The numbers to compare with: bp profile select_seconds=45.2 s over 142,345
// passes = 318 us/pass.  A pass scans n unconnected pins against m tree
// vertices (bp average m~2,400 from 341M seeds / 142k passes; giant-net tail
// is larger).
#include <cuda_runtime.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

struct Point { int x; int y; int state; };

__global__ void nearestKernel(const Point* __restrict__ pins, int n,
                              const Point* __restrict__ tree, int m,
                              unsigned long long* __restrict__ bestDist,
                              int* __restrict__ bestIdx,
                              float price, const float* __restrict__ layer,
                              float* __restrict__ bestScore) {
    const int pin = blockIdx.x;
    if (pin >= n) return;
    const Point p = pins[pin];
    unsigned long long localBest = ~0ull;
    int localIdx = -1;
    for (int i = threadIdx.x; i < m; i += blockDim.x) {
        const long long dx = (long long)tree[i].x - p.x;
        const long long dy = (long long)tree[i].y - p.y;
        const unsigned long long d = (unsigned long long)(dx * dx + dy * dy);
        // Tie-break by index exactly like a deterministic scan.
        if (d < localBest || (d == localBest && i < localIdx)) { localBest = d; localIdx = i; }
    }
    __shared__ unsigned long long sDist[256];
    __shared__ int sIdx[256];
    sDist[threadIdx.x] = localBest;
    sIdx[threadIdx.x] = localIdx;
    __syncthreads();
    for (int stride = blockDim.x / 2; stride > 0; stride >>= 1) {
        if (threadIdx.x < stride) {
            const unsigned long long other = sDist[threadIdx.x + stride];
            const int oi = sIdx[threadIdx.x + stride];
            if (other < sDist[threadIdx.x] || (other == sDist[threadIdx.x] && oi < sIdx[threadIdx.x])) {
                sDist[threadIdx.x] = other;
                sIdx[threadIdx.x] = oi;
            }
        }
        __syncthreads();
    }
    if (threadIdx.x == 0) {
        bestDist[pin] = sDist[0];
        bestIdx[pin] = sIdx[0];
        const Point t = tree[sIdx[0]];
        const long long dx = (long long)t.x - p.x;
        const long long dy = (long long)t.y - p.y;
        const long long l1 = llabs(dx) + llabs(dy);
        bestScore[pin] = (float)l1 * price + layer[p.state * 14 + t.state];
    }
}

static void runCase(int n, int m, int reps) {
    std::mt19937 rng(12345);
    std::uniform_int_distribution<int> coord(0, 2000000);
    std::uniform_int_distribution<int> state(0, 13);
    std::vector<Point> hpins(n), htree(m);
    for (auto& p : hpins) { p.x = coord(rng); p.y = coord(rng); p.state = state(rng); }
    for (auto& p : htree) { p.x = coord(rng); p.y = coord(rng); p.state = state(rng); }
    float layer[14 * 14];
    for (int i = 0; i < 14; ++i) for (int j = 0; j < 14; ++j) layer[i * 14 + j] = (float)abs(i - j);
    const float price = 0.0005f;

    Point *dpins, *dtree;
    unsigned long long* dbest;
    int* didx;
    float* dscore;
    float* dlayer;
    cudaMalloc(&dpins, sizeof(Point) * n);
    cudaMalloc(&dtree, sizeof(Point) * m);
    cudaMalloc(&dbest, sizeof(unsigned long long) * n);
    cudaMalloc(&didx, sizeof(int) * n);
    cudaMalloc(&dscore, sizeof(float) * n);
    cudaMalloc(&dlayer, sizeof(float) * 14 * 14);
    cudaMemcpy(dpins, hpins.data(), sizeof(Point) * n, cudaMemcpyHostToDevice);
    cudaMemcpy(dlayer, layer, sizeof(float) * 14 * 14, cudaMemcpyHostToDevice);

    std::vector<unsigned long long> best(n);
    std::vector<int> idx(n);
    std::vector<float> score(n);
    cudaEvent_t start, stop;
    cudaEventCreate(&start);
    cudaEventCreate(&stop);

    // Warm up (includes the tree upload pattern of one pass).
    for (int r = 0; r < 10; ++r) {
        cudaMemcpyAsync(dtree, htree.data(), sizeof(Point) * m, cudaMemcpyHostToDevice);
        nearestKernel<<<n, 256>>>(dpins, n, dtree, m, dbest, didx, price, dlayer, dscore);
        cudaMemcpyAsync(idx.data(), didx, sizeof(int) * n, cudaMemcpyDeviceToHost);
    }
    cudaDeviceSynchronize();
    if (cudaError_t err = cudaGetLastError(); err != cudaSuccess) {
        printf("CUDA error after warmup: %s\n", cudaGetErrorString(err));
        exit(1);
    }

    cudaEventRecord(start);
    for (int r = 0; r < reps; ++r) {
        // Per-pass host->device upload of the tree and device->host download
        // of the per-pin results; pins stay resident across passes.
        cudaMemcpyAsync(dtree, htree.data(), sizeof(Point) * m, cudaMemcpyHostToDevice);
        nearestKernel<<<n, 256>>>(dpins, n, dtree, m, dbest, didx, price, dlayer, dscore);
        cudaMemcpyAsync(idx.data(), didx, sizeof(int) * n, cudaMemcpyDeviceToHost);
    }
    cudaEventRecord(stop);
    cudaEventSynchronize(stop);
    float ms = 0;
    cudaEventElapsedTime(&ms, start, stop);
    cudaMemcpy(best.data(), dbest, sizeof(unsigned long long) * n, cudaMemcpyDeviceToHost);
    cudaMemcpy(score.data(), dscore, sizeof(float) * n, cudaMemcpyDeviceToHost);

    // CPU reference: brute-force nearest with the same tie-break.
    unsigned long long check = 0;
    for (int pi = 0; pi < n; ++pi) {
        unsigned long long bd = ~0ull;
        int bi = -1;
        for (int i = 0; i < m; ++i) {
            const long long dx = (long long)htree[i].x - hpins[pi].x;
            const long long dy = (long long)htree[i].y - hpins[pi].y;
            const unsigned long long d = (unsigned long long)(dx * dx + dy * dy);
            if (d < bd || (d == bd && i < bi)) { bd = d; bi = i; }
        }
        if (bd != best[pi]) ++check;
    }
    printf("n=%4d m=%6d reps=%5d  per-pass %.2f us  mismatches %llu\n",
           n, m, reps, ms * 1000.0 / reps, check);
    cudaFree(dpins); cudaFree(dtree); cudaFree(dbest); cudaFree(didx); cudaFree(dscore); cudaFree(dlayer);
    cudaEventDestroy(start); cudaEventDestroy(stop);
}

int main() {
    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, 0);
    printf("GPU: %s sm_%d%d\n", prop.name, prop.major, prop.minor);
    runCase(450, 2400, 2000);   // bp average pass
    runCase(900, 6000, 1000);   // giant-net late pass
    runCase(100, 20000, 1000);  // few pins, large tree
    runCase(450, 2400, 2000);   // repeat for stability
    return 0;
}

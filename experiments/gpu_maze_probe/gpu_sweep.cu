// GAMER-style sweep maze prototype for the F2F-JDAG maze study.
//
// GAMER (Lin et al., ICCAD'21 / TCAD'23) does not port A*; it reformulates the
// multi-source nearest-target shortest path as alternating vertical/horizontal
// sweeps plus a per-(x,y) via sweep.  Each sweep is a 1D prefix-min along the
// line (parallel over lines), and enough alternations reproduce the exact
// rectilinear shortest path.  This prototype implements that scheme on the
// same synthetic 3D grid/cost models as gpu_astar.cu and compares it with the
// CPU A* and CPU Dijkstra.
#include <cstdio>
#include <cstdlib>
#include <cuda_runtime.h>
#include <vector>
#include <queue>
#include <chrono>
#include <algorithm>
#include <climits>
#include <utility>
#include <tuple>

static int W = 256, H = 256, L = 7, N = 0;
static const int INF = 1000000000;

__device__ __host__ __forceinline__ bool blocked(int idx) {
    return ((unsigned)(idx * 2654435761u) >> 4) % 10u == 0u;
}
__device__ __host__ __forceinline__ int edge_weight(int a, int b) {
#ifdef UNIFORM_WEIGHTS
    (void)a; (void)b; return 1;
#else
    return 1 + int(((unsigned)(a * 2654435761u) ^ (unsigned)(b * 2246822519u)) % 16u);
#endif
}

static double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// One thread per line; forward then backward prefix-min.  The in-place sweep
// is the same 1D relaxation a swap-free sweep does in GAMER.
__global__ void sweepX(int* dist, int W, int H, int L) {
    int t = blockIdx.x * blockDim.x + threadIdx.x;
    if (t >= H * L) return;
    const int z = t / H, y = t % H;
    const int base = (z * H + y) * W;
    int best = INF;
    for (int x = 0; x < W; ++x) {
        const int u = base + x;
        if (blocked(u)) { best = INF; continue; }
        if (x > 0 && best < INF) best += edge_weight(u - 1, u);
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
    best = INF;
    for (int x = W - 1; x >= 0; --x) {
        const int u = base + x;
        if (blocked(u)) { best = INF; continue; }
        if (x + 1 < W && best < INF) best += edge_weight(u, u + 1);
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
}

__global__ void sweepY(int* dist, int W, int H, int L) {
    int t = blockIdx.x * blockDim.x + threadIdx.x;
    if (t >= W * L) return;
    const int z = t / W, x = t % W;
    int best = INF;
    for (int y = 0; y < H; ++y) {
        const int u = (z * H + y) * W + x;
        if (blocked(u)) { best = INF; continue; }
        if (y > 0 && best < INF) best += edge_weight(u - W, u);
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
    best = INF;
    for (int y = H - 1; y >= 0; --y) {
        const int u = (z * H + y) * W + x;
        if (blocked(u)) { best = INF; continue; }
        if (y + 1 < H && best < INF) best += edge_weight(u, u + W);
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
}

__global__ void sweepZ(int* dist, int W, int H, int L) {
    int t = blockIdx.x * blockDim.x + threadIdx.x;
    if (t >= W * H) return;
    const int x = t % W, y = t / W;
    const int plane = W * H;
    int best = INF;
    for (int z = 0; z < L; ++z) {
        const int u = z * plane + y * W + x;
        if (blocked(u)) { best = INF; continue; }
        if (z > 0 && best < INF) best += edge_weight(u - plane, u);
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
    best = INF;
    for (int z = L - 1; z >= 0; --z) {
        const int u = z * plane + y * W + x;
        if (blocked(u)) { best = INF; continue; }
        if (z + 1 < L && best < INF) best += edge_weight(u, u + plane);
        if (dist[u] < best) best = dist[u];
        if (best < dist[u]) dist[u] = best;
    }
}

__global__ void initDist(int* d, int n, int src) {
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n) d[i] = (i == src) ? 0 : INF;
}

static int cpu_dijkstra(int source, int target) {
    std::vector<int> dist(N, INF);
    using P = std::pair<int, int>;
    std::priority_queue<P, std::vector<P>, std::greater<P>> pq;
    dist[source] = 0; pq.push({0, source});
    while (!pq.empty()) {
        auto top = pq.top(); pq.pop();
        int d = top.first, u = top.second;
        if (d != dist[u]) continue;
        int x = u % W, y = (u / W) % H, z = u / (W * H);
        auto tryv = [&](int v) {
            if (blocked(v)) return;
            int nd = d + edge_weight(u, v);
            if (nd < dist[v]) { dist[v] = nd; pq.push({nd, v}); }
        };
        if (x > 0) tryv(u - 1);
        if (x + 1 < W) tryv(u + 1);
        if (y > 0) tryv(u - W);
        if (y + 1 < H) tryv(u + W);
        if (z > 0) tryv(u - W * H);
        if (z + 1 < L) tryv(u + W * H);
    }
    return dist[target];
}

static void cpu_astar(int source, int target, long long* expanded, int* out) {
    std::vector<int> g(N, INF);
    using P = std::tuple<int, int, int>;  // f, -g, node (larger g first)
    std::priority_queue<P, std::vector<P>, std::greater<P>> pq;
    auto h = [&](int u) {
        int x = u % W, y = (u / W) % H, z = u / (W * H);
        int tx = target % W, ty = (target / W) % H, tz = target / (W * H);
        return std::abs(x - tx) + std::abs(y - ty) + std::abs(z - tz);
    };
    g[source] = 0; pq.push(P(h(source), 0, source));
    long long count = 0; *out = INF;
    while (!pq.empty()) {
        auto top = pq.top(); pq.pop();
        int f = std::get<0>(top), ng = -std::get<1>(top), u = std::get<2>(top);
        if (ng != g[u]) continue;
        ++count;
        if (u == target) { *out = ng; break; }
        int x = u % W, y = (u / W) % H, z = u / (W * H);
        auto tryv = [&](int v) {
            if (blocked(v)) return;
            int nd = ng + edge_weight(u, v);
            if (nd < g[v]) { g[v] = nd; pq.push(P(nd + h(v), -nd, v)); }
        };
        if (x > 0) tryv(u - 1);
        if (x + 1 < W) tryv(u + 1);
        if (y > 0) tryv(u - W);
        if (y + 1 < H) tryv(u + W);
        if (z > 0) tryv(u - W * H);
        if (z + 1 < L) tryv(u + W * H);
    }
    *expanded = count;
}

int main(int argc, char** argv) {
    if (argc >= 3) { W = atoi(argv[1]); H = atoi(argv[2]); }
    if (argc >= 4) L = atoi(argv[3]);
    N = W * H * L;
    int source = 0;
    while (source < N && blocked(source)) ++source;
    int target = N - 1;
    while (target >= 0 && blocked(target)) --target;

    double t0 = now();
    int dij = cpu_dijkstra(source, target);
    double tdij = now() - t0;
    long long expanded = 0; int astar = INF;
    t0 = now();
    cpu_astar(source, target, &expanded, &astar);
    double tastar = now() - t0;

    int* dist = nullptr;
    cudaMalloc(&dist, sizeof(int) * N);
    const int threads = 256;
    struct Row { int rounds; int value; double seconds; };
    std::vector<Row> rows;
    for (int rounds = 1; rounds <= 128; ++rounds) {
        // reset distances (fill kernel, no host copy)
        initDist<<<(N + threads - 1) / threads, threads>>>(dist, N, source);
        double start = now();
        if (rounds == 1) {
            cudaError_t e0 = cudaGetLastError();
            int probe[3] = {0, 0, 0};
            cudaMemcpy(probe, dist + source, sizeof(int), cudaMemcpyDeviceToHost);
            int probe2[3] = {0, 0, 0};
            cudaMemcpy(probe2, dist + source + 1, sizeof(int), cudaMemcpyDeviceToHost);
            printf("debug init: srcDist=%d srcPlus1=%d err=%s\n", probe[0], probe2[0], cudaGetErrorString(e0));
        }
        for (int r = 0; r < rounds; ++r) {
            sweepZ<<<(W * H + threads - 1) / threads, threads>>>(dist, W, H, L);
            sweepX<<<(H * L + threads - 1) / threads, threads>>>(dist, W, H, L);
            sweepY<<<(W * L + threads - 1) / threads, threads>>>(dist, W, H, L);
        }
        if (rounds <= 2) {
            cudaError_t e = cudaGetLastError();
            int probe[4] = {0, 0, 0, 0};
            cudaMemcpy(probe, dist + source, sizeof(int), cudaMemcpyDeviceToHost);
            cudaMemcpy(probe + 1, dist + source + 1, sizeof(int), cudaMemcpyDeviceToHost);
            cudaMemcpy(probe + 2, dist + source + W, sizeof(int), cudaMemcpyDeviceToHost);
            cudaMemcpy(probe + 3, dist + target, sizeof(int), cudaMemcpyDeviceToHost);
            printf("debug rounds=%d: src=%d +1=%d +W=%d target=%d err=%s\n", rounds,
                   probe[0], probe[1], probe[2], probe[3], cudaGetErrorString(e));
        }
        std::vector<int> result(1);
        cudaMemcpy(result.data(), dist + target, sizeof(int), cudaMemcpyDeviceToHost);
        rows.push_back({rounds, result[0], now() - start});
        if (result[0] == dij) break;
    }
    printf("grid %dx%dx%d source=%d target=%d\n", W, H, L, source, target);
    printf("CPU Dijkstra: %d  %.4f s\n", dij, tdij);
    printf("CPU A*      : %d  %.4f s  expansions=%lld\n", astar, tastar, expanded);
    for (const auto& row : rows)
        printf("GPU sweep rounds=%2d: dist=%d  %s  %.4f s\n", row.rounds, row.value,
               row.value == dij ? "EXACT" : "approx", row.seconds);
    cudaFree(dist);
    return 0;
}

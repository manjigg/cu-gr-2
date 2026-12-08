// Deterministic equivalence test for GpuSelect::queryIncremental.
//
// For several random tree-growth sequences (and a shrinking active pin set)
// compare, at every pass:
//   * the incremental query against the full GPU scan,
//   * both against a CPU brute force with the same tie rule (smallest index).
// Exit code 0 iff every pass matches exactly.
#include "GpuSelect.h"
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <vector>

using native3d::GpuSelect;
using native3d::GpuSelectPoint;

namespace {
uint64_t state = 0x123456789abcdefULL;
int64_t rnd() {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return int64_t(state >> 33) - (int64_t(1) << 30);
}

int64_t nearestCpu(const std::vector<GpuSelectPoint>& pins, int activeCount,
                   const std::vector<GpuSelectPoint>& tree) {
    // Unused: per-pin CPU check is performed inline below.
    (void)pins; (void)activeCount; (void)tree;
    return -1;
}

int cpuNearest(const GpuSelectPoint& p, const std::vector<GpuSelectPoint>& tree) {
    unsigned long long best = ~0ull;
    int bestIndex = -1;
    for (size_t i = 0; i < tree.size(); ++i) {
        const long long dx = tree[i].x - p.x;
        const long long dy = tree[i].y - p.y;
        const unsigned long long d = (unsigned long long)(dx * dx + dy * dy);
        if (d < best || (d == best && int(i) < bestIndex)) {
            best = d;
            bestIndex = int(i);
        }
    }
    return bestIndex;
}
}

int main() {
    GpuSelect gpu;
    if (!gpu.ok()) {
        std::fprintf(stderr, "no CUDA device\n");
        return 2;
    }
    const int pinCount = 96;
    const int passes = 240;
    const int initialTree = 1;
    const int growth = 37;
    std::vector<GpuSelectPoint> pins(pinCount);
    std::vector<int> ids(pinCount);
    for (int i = 0; i < pinCount; ++i) {
        pins[i] = {rnd(), rnd()};
        ids[i] = i;
    }
    std::vector<GpuSelectPoint> tree;
    for (int i = 0; i < initialTree; ++i) tree.push_back({rnd(), rnd()});
    gpu.resetTree();
    int mismatches = 0;
    int active = pinCount;
    for (int pass = 0; pass < passes; ++pass) {
        if (pass > 0) {
            for (int i = 0; i < growth; ++i) tree.push_back({rnd(), rnd()});
            if (pass % 7 == 0 && active > pinCount / 2) --active;  // shrink active set
        }
        std::vector<GpuSelectPoint> activePoints(pins.begin(), pins.begin() + active);
        std::vector<int> activeIds(ids.begin(), ids.begin() + active);
        std::vector<int> full(active), inc(active);
        if (!gpu.setPins(activePoints.data(), activeIds.data(), active) ||
            !gpu.query(tree.data(), int(tree.size()), full.data()) ||
            !gpu.queryIncremental(tree.data(), int(tree.size()), inc.data())) {
            std::fprintf(stderr, "GPU call failed at pass %d\n", pass);
            return 3;
        }
        for (int i = 0; i < active; ++i) {
            const int cpu = cpuNearest(activePoints[i], tree);
            if (full[i] != inc[i] || full[i] != cpu) {
                std::fprintf(stderr,
                             "pass %d pin %d: full=%d inc=%d cpu=%d (tree=%zu)\n",
                             pass, i, full[i], inc[i], cpu, tree.size());
                ++mismatches;
                if (mismatches > 8) return 1;
            }
        }
    }
    if (mismatches) {
        std::fprintf(stderr, "FAILED: %d mismatches\n", mismatches);
        return 1;
    }
    std::printf("PASS: %d passes, %zu tree points, %d pins\n", passes, tree.size(), pinCount);
    return 0;
}

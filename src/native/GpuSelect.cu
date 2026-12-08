// Optional CUDA nearest-tree-vertex scan for the maze's next-pin selection.
// One block per active pin; 256 threads cooperatively scan all tree points by
// squared Euclidean distance and reduce to the nearest index (smallest index
// on ties).  The tree buffer is uploaded incrementally: grow() appends points
// to the host vector, and only the new tail crosses PCIe per growth pass.
#include "GpuSelect.h"
#include <cuda_runtime.h>
#include <cstdio>
#include <vector>

namespace native3d {
namespace {
struct DevPoint { long long x, y; };

__global__ void nearestKernel(const DevPoint* __restrict__ pins, int n,
                              const DevPoint* __restrict__ tree, int m,
                              int* __restrict__ nearest) {
    const int pin = blockIdx.x;
    if (pin >= n) return;
    const DevPoint p = pins[pin];
    unsigned long long best = ~0ull;
    int bestIndex = -1;
    for (int i = threadIdx.x; i < m; i += blockDim.x) {
        const long long dx = tree[i].x - p.x;
        const long long dy = tree[i].y - p.y;
        const unsigned long long d = (unsigned long long)(dx * dx + dy * dy);
        if (d < best || (d == best && i < bestIndex)) { best = d; bestIndex = i; }
    }
    __shared__ unsigned long long sDist[256];
    __shared__ int sIndex[256];
    sDist[threadIdx.x] = best;
    sIndex[threadIdx.x] = bestIndex;
    __syncthreads();
    for (int stride = blockDim.x / 2; stride > 0; stride >>= 1) {
        if (threadIdx.x < stride) {
            const unsigned long long other = sDist[threadIdx.x + stride];
            const int oi = sIndex[threadIdx.x + stride];
            if (other < sDist[threadIdx.x] || (other == sDist[threadIdx.x] && oi < sIndex[threadIdx.x])) {
                sDist[threadIdx.x] = other;
                sIndex[threadIdx.x] = oi;
            }
        }
        __syncthreads();
    }
    if (threadIdx.x == 0) nearest[pin] = sIndex[0];
}
}

struct GpuSelect::Impl {
    bool ok = false;
    int count = 0;
    DevPoint* dPins = nullptr;
    int pinCapacity = 0;
    DevPoint* dTree = nullptr;
    int treeCapacity = 0;
    int treeUploaded = 0;
    int* dNearest = nullptr;
    int nearestCapacity = 0;
};

GpuSelect::GpuSelect(): impl(new Impl) {
    int devices = 0;
    if (cudaGetDeviceCount(&devices) != cudaSuccess || devices <= 0) return;
    if (cudaSetDevice(0) != cudaSuccess) return;
    impl->ok = true;
}

GpuSelect::~GpuSelect() {
    if (!impl) return;
    if (impl->dPins) cudaFree(impl->dPins);
    if (impl->dTree) cudaFree(impl->dTree);
    if (impl->dNearest) cudaFree(impl->dNearest);
    delete impl;
}

bool GpuSelect::ok() const { return impl && impl->ok; }

void GpuSelect::resetTree() {
    if (impl) impl->treeUploaded = 0;
}

bool GpuSelect::setPins(const GpuSelectPoint* pins, int n) {
    if (!ok()) return false;
    impl->count = n;
    if (n > impl->pinCapacity) {
        if (impl->dPins) cudaFree(impl->dPins);
        int capacity = 1;
        while (capacity < n) capacity <<= 1;
        if (cudaMalloc(&impl->dPins, sizeof(DevPoint) * capacity) != cudaSuccess) {
            impl->dPins = nullptr; impl->pinCapacity = 0; impl->ok = false; return false;
        }
        impl->pinCapacity = capacity;
    }
    static_assert(sizeof(GpuSelectPoint) == sizeof(DevPoint), "GpuSelectPoint layout");
    if (n > 0 && cudaMemcpy(impl->dPins, pins, sizeof(DevPoint) * n, cudaMemcpyHostToDevice) != cudaSuccess) {
        impl->ok = false; return false;
    }
    if (n > impl->nearestCapacity) {
        if (impl->dNearest) cudaFree(impl->dNearest);
        int capacity = 1;
        while (capacity < n) capacity <<= 1;
        if (cudaMalloc(&impl->dNearest, sizeof(int) * capacity) != cudaSuccess) {
            impl->dNearest = nullptr; impl->nearestCapacity = 0; impl->ok = false; return false;
        }
        impl->nearestCapacity = capacity;
    }
    return true;
}

bool GpuSelect::query(const GpuSelectPoint* tree, int treeCount, int* nearest) {
    if (!ok()) return false;
    if (treeCount < impl->treeUploaded) impl->treeUploaded = 0;
    if (treeCount > impl->treeCapacity) {
        if (impl->dTree) cudaFree(impl->dTree);
        int capacity = 1;
        while (capacity < treeCount) capacity <<= 1;
        if (cudaMalloc(&impl->dTree, sizeof(DevPoint) * capacity) != cudaSuccess) {
            impl->dTree = nullptr; impl->treeCapacity = 0; impl->ok = false; return false;
        }
        impl->treeCapacity = capacity;
        impl->treeUploaded = 0;
    }
    if (treeCount > impl->treeUploaded) {
        const int begin = impl->treeUploaded;
        if (cudaMemcpy(impl->dTree + begin, tree + begin,
                       sizeof(DevPoint) * (treeCount - begin), cudaMemcpyHostToDevice) != cudaSuccess) {
            impl->ok = false; return false;
        }
        impl->treeUploaded = treeCount;
    }
    if (impl->count <= 0 || treeCount <= 0) return true;
    nearestKernel<<<impl->count, 256>>>(impl->dPins, impl->count, impl->dTree, treeCount, impl->dNearest);
    if (cudaGetLastError() != cudaSuccess) { impl->ok = false; return false; }
    if (cudaMemcpy(nearest, impl->dNearest, sizeof(int) * impl->count, cudaMemcpyDeviceToHost) != cudaSuccess) {
        impl->ok = false; return false;
    }
    return true;
}
}

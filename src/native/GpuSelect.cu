// Optional CUDA nearest-tree-vertex scan for the maze's next-pin selection.
// One block per active pin; 256 threads cooperatively scan tree points by
// squared Euclidean distance and reduce to the nearest index (smallest index
// on ties).  The tree buffer is uploaded incrementally: grow() appends points
// to the host vector, and only the new tail crosses PCIe per growth pass.
//
// The incremental variant keeps, per stable access-point id, the best
// (distance, tree index) seen so far and only scans tree points appended since
// the previous incremental query.  Because the tree grows monotonically and a
// new node always has a larger index, an equal-distance new node never replaces
// the stored one; the returned index equals the full scan exactly.
#include "GpuSelect.h"
#include <cuda_runtime.h>
#include <algorithm>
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

__global__ void nearestIncrementalKernel(
        const DevPoint* __restrict__ pins, const int* __restrict__ ids, int n,
        const DevPoint* __restrict__ tree, int begin, int end,
        unsigned long long* __restrict__ cacheDist, int* __restrict__ cacheIndex,
        int* __restrict__ nearest) {
    const int pin = blockIdx.x;
    if (pin >= n) return;
    const DevPoint p = pins[pin];
    unsigned long long best = ~0ull;
    int bestIndex = -1;
    for (int i = begin + threadIdx.x; i < end; i += blockDim.x) {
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
    if (threadIdx.x == 0) {
        const int id = ids[pin];
        unsigned long long stored = cacheDist[id];
        int storedIndex = cacheIndex[id];
        if (sDist[0] < stored || (sDist[0] == stored && sIndex[0] < storedIndex)) {
            stored = sDist[0];
            storedIndex = sIndex[0];
            cacheDist[id] = stored;
            cacheIndex[id] = storedIndex;
        }
        nearest[pin] = storedIndex;
    }
}
}

struct GpuSelect::Impl {
    bool ok = false;
    int count = 0;
    DevPoint* dPins = nullptr;
    int* dPinIds = nullptr;
    int pinCapacity = 0;
    DevPoint* dTree = nullptr;
    int treeCapacity = 0;
    int treeUploaded = 0;
    int treeScanned = 0;
    unsigned long long* dBestDist = nullptr;
    int* dBestIndex = nullptr;
    int bestCapacity = 0;
    bool cacheInit = false;
    bool idsSet = false;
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
    if (impl->dPinIds) cudaFree(impl->dPinIds);
    if (impl->dTree) cudaFree(impl->dTree);
    if (impl->dBestDist) cudaFree(impl->dBestDist);
    if (impl->dBestIndex) cudaFree(impl->dBestIndex);
    if (impl->dNearest) cudaFree(impl->dNearest);
    delete impl;
}

bool GpuSelect::ok() const { return impl && impl->ok; }

void GpuSelect::resetTree() {
    if (!impl) return;
    impl->treeUploaded = 0;
    impl->treeScanned = 0;
    impl->cacheInit = false;
}

bool GpuSelect::setPins(const GpuSelectPoint* pins, int n) {
    return setPins(pins, nullptr, n);
}

bool GpuSelect::setPins(const GpuSelectPoint* pins, const int* ids, int n) {
    if (!ok()) return false;
    impl->count = n;
    if (n > impl->pinCapacity) {
        if (impl->dPins) cudaFree(impl->dPins);
        if (impl->dPinIds) cudaFree(impl->dPinIds);
        int capacity = 1;
        while (capacity < n) capacity <<= 1;
        if (cudaMalloc(&impl->dPins, sizeof(DevPoint) * capacity) != cudaSuccess ||
            cudaMalloc(&impl->dPinIds, sizeof(int) * capacity) != cudaSuccess) {
            impl->dPins = nullptr; impl->dPinIds = nullptr;
            impl->pinCapacity = 0; impl->ok = false; return false;
        }
        impl->pinCapacity = capacity;
    }
    static_assert(sizeof(GpuSelectPoint) == sizeof(DevPoint), "GpuSelectPoint layout");
    if (n > 0 && cudaMemcpy(impl->dPins, pins, sizeof(DevPoint) * n, cudaMemcpyHostToDevice) != cudaSuccess) {
        impl->ok = false; return false;
    }
    if (ids) {
        impl->idsSet = true;
        if (n > 0 && cudaMemcpy(impl->dPinIds, ids, sizeof(int) * n, cudaMemcpyHostToDevice) != cudaSuccess) {
            impl->ok = false; return false;
        }
        int maxId = -1;
        for (int i = 0; i < n; ++i) maxId = std::max(maxId, ids[i]);
        if (maxId + 1 > impl->bestCapacity) {
            const int oldCapacity = impl->bestCapacity;
            unsigned long long* oldDist = impl->dBestDist;
            int* oldIndex = impl->dBestIndex;
            int capacity = 1;
            while (capacity < maxId + 1) capacity <<= 1;
            if (cudaMalloc(&impl->dBestDist, sizeof(unsigned long long) * capacity) != cudaSuccess ||
                cudaMalloc(&impl->dBestIndex, sizeof(int) * capacity) != cudaSuccess) {
                impl->dBestDist = oldDist; impl->dBestIndex = oldIndex;
                impl->ok = false; return false;
            }
            if (oldCapacity > 0) {
                cudaMemcpy(impl->dBestDist, oldDist, sizeof(unsigned long long) * oldCapacity,
                           cudaMemcpyDeviceToDevice);
                cudaMemcpy(impl->dBestIndex, oldIndex, sizeof(int) * oldCapacity,
                           cudaMemcpyDeviceToDevice);
            }
            if (oldDist) cudaFree(oldDist);
            if (oldIndex) cudaFree(oldIndex);
            impl->bestCapacity = capacity;
            cudaMemset(impl->dBestDist + oldCapacity, 0xFF,
                       sizeof(unsigned long long) * (capacity - oldCapacity));
            cudaMemset(impl->dBestIndex + oldCapacity, 0xFF,
                       sizeof(int) * (capacity - oldCapacity));
            impl->cacheInit = true;
        }
        if (!impl->cacheInit) {
            cudaMemset(impl->dBestDist, 0xFF, sizeof(unsigned long long) * impl->bestCapacity);
            cudaMemset(impl->dBestIndex, 0xFF, sizeof(int) * impl->bestCapacity);
            impl->cacheInit = true;
        }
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

bool GpuSelect::queryIncremental(const GpuSelectPoint* tree, int treeCount, int* nearest) {
    if (!ok() || !impl->idsSet) return false;
    if (treeCount < impl->treeUploaded) {
        impl->treeUploaded = 0;
        impl->treeScanned = 0;
    }
    if (treeCount > impl->treeCapacity) {
        if (impl->dTree) cudaFree(impl->dTree);
        int capacity = 1;
        while (capacity < treeCount) capacity <<= 1;
        if (cudaMalloc(&impl->dTree, sizeof(DevPoint) * capacity) != cudaSuccess) {
            impl->dTree = nullptr; impl->treeCapacity = 0; impl->ok = false; return false;
        }
        impl->treeCapacity = capacity;
        impl->treeUploaded = 0;
        impl->treeScanned = 0;
    }
    if (treeCount > impl->treeUploaded) {
        const int begin = impl->treeUploaded;
        if (cudaMemcpy(impl->dTree + begin, tree + begin,
                       sizeof(DevPoint) * (treeCount - begin), cudaMemcpyHostToDevice) != cudaSuccess) {
            impl->ok = false; return false;
        }
        impl->treeUploaded = treeCount;
    }
    if (impl->count <= 0 || treeCount <= 0) {
        impl->treeScanned = treeCount;
        return true;
    }
    if (impl->treeScanned > treeCount) impl->treeScanned = 0;
    const int begin = impl->treeScanned;
    nearestIncrementalKernel<<<impl->count, 256>>>(
        impl->dPins, impl->dPinIds, impl->count, impl->dTree, begin, treeCount,
        impl->dBestDist, impl->dBestIndex, impl->dNearest);
    if (cudaGetLastError() != cudaSuccess) { impl->ok = false; return false; }
    impl->treeScanned = treeCount;
    if (cudaMemcpy(nearest, impl->dNearest, sizeof(int) * impl->count, cudaMemcpyDeviceToHost) != cudaSuccess) {
        impl->ok = false; return false;
    }
    return true;
}
}

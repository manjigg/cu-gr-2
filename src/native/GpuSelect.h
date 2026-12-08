#pragma once
#include <cstdint>

namespace native3d {
// Optional CUDA acceleration for the maze's nearest-pin scan.  The interface
// uses plain PODs so the CUDA translation unit and the router share no ABI
// objects.  Compiled only when CUGR_GPU_SELECT is on; callers must also keep
// the config gate off unless a device is present.
struct GpuSelectPoint { int64_t x, y; };

class GpuSelect {
public:
    GpuSelect();
    ~GpuSelect();
    GpuSelect(const GpuSelect&) = delete;
    GpuSelect& operator=(const GpuSelect&) = delete;

    // False when no CUDA device/context is available or a call failed.  Once
    // false, every later query also returns false and the CPU path is used.
    bool ok() const;

    // Start a new tree (called once per grow attempt).  Also resets the
    // incremental per-access-point cache.
    void resetTree();

    // Replace the active pin access points (bonded centers).
    bool setPins(const GpuSelectPoint* pins, int count);
    // Incremental variant: `ids` are stable access-point identifiers (dense,
    // fixed for the net).  The per-id nearest cache is updated across passes.
    bool setPins(const GpuSelectPoint* pins, const int* ids, int count);

    // treeCount grows monotonically after resetTree; only the new tail is
    // transferred.  nearest[i] receives the index of the Euclidean-nearest
    // tree point for active pin i (smallest index on ties).
    bool query(const GpuSelectPoint* tree, int treeCount, int* nearest);

    // Exact incremental variant: scans only the tree points appended since
    // the previous incremental query, combines them with the per-id best and
    // returns the same nearest index as query().  Requires setPins(ids).
    bool queryIncremental(const GpuSelectPoint* tree, int treeCount, int* nearest);

private:
    struct Impl;
    Impl* impl;
};
}

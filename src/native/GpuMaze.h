#pragma once
#include "MazeTask.h"
#include <string>
#include <vector>

namespace native3d {
class Deadline;
bool gpuDeadlineExpired(const Deadline* deadline);

// CUDA maze-search acceleration for Stage 4.  This is deliberately separate
// from CUDA_GpuSelect (nearest-pin query): the GPU solves the actual
// multi-source/multi-target search on the dual-die cost graph.
struct GpuMazeOptions {
    // false: full-window GAMER-style line/via/HBT sweeps.
    // true:  active-tile local relaxation + independent HBT edge activation.
    bool useLocalScan = true;
    int tileSize = 16;
    int maxRounds = 0; // 0: converge without a software round cap
    int device = 0;
    double maxSeconds = 0.0; // optional local wall bound (0 = deadline only)
};

struct GpuMazeResult {
    bool cudaAvailable = false;
    bool ok = false;          // converged exactly; result is safe to use
    bool converged = false;
    bool reachable = false;
    bool fallback = false;    // caller must use CPU A*
    bool outOfMemory = false;
    bool timeout = false;
    std::string error;
    double totalSeconds = 0.0;
    double transferSeconds = 0.0;
    double computeSeconds = 0.0;
    double backtrackSeconds = 0.0;
    uint64_t rounds = 0;
    uint64_t relaxUpdates = 0;
    MazeTaskSolveStats solve;
};

bool gpuMazeAvailable();
GpuMazeResult solveMazeTaskGpu(const MazeSearchTask& task,
                              const GpuMazeOptions& options,
                              const Deadline* deadline = nullptr);
std::vector<GpuMazeResult> solveMazeTaskBatchGpu(
    const std::vector<MazeSearchTask>& tasks,
    const GpuMazeOptions& options,
    const Deadline* deadline = nullptr,
    int batchSize = 8);

// Centralized GPU task scheduler used by Stage 4 when batching is enabled.
// Independent net searches (from different worker threads) are collected into
// small batches on one dedicated GPU thread; the same tree still waits for its
// previous path acceptance before its next pass can be submitted.
class GpuMazeBatchExecutor {
public:
    static GpuMazeBatchExecutor& instance();
    GpuMazeResult submit(MazeSearchTask task, const GpuMazeOptions& options,
                         const Deadline* deadline, int batchSize);
    ~GpuMazeBatchExecutor();
    GpuMazeBatchExecutor(const GpuMazeBatchExecutor&) = delete;
    GpuMazeBatchExecutor& operator=(const GpuMazeBatchExecutor&) = delete;
private:
    GpuMazeBatchExecutor();
    struct Impl;
    Impl* impl;
};

} // namespace native3d

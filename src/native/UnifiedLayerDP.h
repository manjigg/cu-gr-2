#pragma once
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace native3d {
namespace jdag {

constexpr double infinity = std::numeric_limits<double>::infinity();

enum class Solver { Naive, Interval, BS, Adaptive };

// A local node in the portal-embedded DAG.
//
// F(v,k) is the minimum additive proxy cost that connects every required
// Stream of v and exposes the node on unified layer k.  Streams may attach at
// arbitrary layers q_i; the local vertical chain spans
// [min(k,q...), max(k,q...)] and is paid exactly once.  This is the joint
// Die-Layer-HBT recurrence of the paper.
struct Problem {
    int bottomLayers = 0;                 // LB
    int topLayers = 0;                    // LT
    std::vector<std::vector<double>> attach;  // [stream][K] = A_i(v,k)
    std::vector<double> vertical;             // [K-1] = g_v(k)
    std::vector<char> layerValid;             // [K], node exists on that die/layer
    int streams() const { return int(attach.size()); }
    int layers() const { return bottomLayers + topLayers; }
};

struct Choice {
    double cost = infinity;
    int low = -1, high = -1;       // unified vertical interval
    std::vector<int> layers;       // one attachment layer per stream
    int splitMask = 0;             // BS-JDP complementary subset for this output layer
};

struct Options {
    Solver solver = Solver::Adaptive;
    // Safety budget for the exponential subset tables.  Exceeding it is an
    // explicit, recorded fallback to Interval-DP, never a silent size change.
    size_t maxSubsetStates = size_t(1) << 20;
    int maxStreamsForBS = 12;
    // Coefficients determined by the independent microbenchmark.  The default
    // estimate is cB*K*(m+1)*2^m versus cI*K^2*(m+1).
    double intervalConstant = 1.0;
    double bsConstant = 0.55;
};

struct Stats {
    Solver used = Solver::Interval;
    std::string fallback;
    bool singleStream = false;
    size_t intervals = 0;
    size_t maskUpdates = 0;
    size_t subsetStates = 0;
    long double estimatedInterval = 0;
    long double estimatedBS = 0;
};

struct Result {
    int layers = 0;
    int streams = 0;
    std::vector<Choice> exposed;   // [K]
    // Flattened [K][stream] attachment layers.  The router uses this compact
    // representation to avoid one heap allocation per output layer.
    std::vector<int> attachment;
    Stats stats;
};

// All three solvers solve the same finite additive proxy problem.  Adaptive
// selects between the two polynomial/exponential recurrences using the
// microbenchmark-calibrated estimate and the hard subset-state budget.
Result solve(const Problem&, const Options&);
Result solveNaive(const Problem&);
Result solveInterval(const Problem&);
Result solveBS(const Problem&);

// Recomputes a choice's additive cost from the problem.  Used by correctness
// tests and by the router's defensive backtrack consistency check.
double evaluateChoice(const Problem&, int outputLayer, const Choice&);

// Deterministic ordering used for equal-cost solutions: lower cost, shorter
// vertical span, then lexicographically smaller attachment-layer vector.
bool betterChoice(const Choice& lhs, const Choice& rhs, int fallbackRankL = 0,
                  int fallbackRankR = 0);

}  // namespace jdag
}  // namespace native3d

#pragma once
// F2F-CoRoute mathematical and learning components.
//
// This file is intentionally independent of the routing graph so the
// correctness tests can exercise the partition compatibility, GF(2)
// representative-set reduction, high-order HBT synergy and Lagrangian
// candidate pruning code in isolation.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace native3d {
namespace coroute {

// ---------------------------------------------------------------------------
// Set partitions and dual-forest compatibility
// ---------------------------------------------------------------------------
using Partition = std::vector<int>;  // canonical restricted-growth string

std::vector<Partition> allPartitions(int k);
Partition canonicalPartition(const std::vector<int>& labels, int k);
int partitionBlocks(const Partition& p);
bool compatible(const Partition& top, const Partition& bottom, int k);

// Compatibility matrix over all set partitions of [0,k).  The row/column
// order is allPartitions(k).  Uses an independent union-find oracle.
std::vector<std::vector<uint8_t>> compatibilityMatrix(int k);

// GF(2) rank of a bit-packed matrix.
using BitVector = std::vector<uint64_t>;
void bitSet(BitVector& bits, size_t index);
bool bitGet(const BitVector& bits, size_t index);
size_t gf2Rank(std::vector<BitVector> rows);

// Representative encoding R[P,A]: for root site 0 and A subset of
// {1,...,k-1}, R[P,A] = 1 iff every block of P contains exactly one element
// of A union {0}.  The columns are indexed by the bitmask of A; the returned
// bit vector has length 2^(k-1).
static constexpr size_t kMaxRankK = 8;
BitVector representativeVector(int k, const Partition& p);

// Weighted rank-based representative-set reduction.  Callers must only group
// states sharing the same interface / resource-compatibility class; the
// helper intentionally keeps the physical payload indexed by `ids` so the
// caller never loses the original candidate/backtracking information.
struct RankCompressResult {
    std::vector<int> kept;       // indices into the input arrays
    size_t dropped = 0;
    size_t input = 0;
    size_t rank = 0;
};
RankCompressResult compressByRank(int k,
                                  const std::vector<Partition>& partitions,
                                  const std::vector<double>& costs,
                                  const std::vector<int>& ids);

// Exact minimum cost over compatible (top, bottom) pairs, used for tests and
// for small fixed-HBT-set subproblems.
double compatibilityMinCost(int k,
                            const std::vector<Partition>& top,
                            const std::vector<double>& topCost,
                            const std::vector<Partition>& bottom,
                            const std::vector<double>& bottomCost);

// ---------------------------------------------------------------------------
// High-order HBT synergy
// ---------------------------------------------------------------------------
// C[mask] is C(S) for subset S of m HBT candidates.  Returns
// Y(A|S) = C(S) - C(S union A) - sum_{h in A} (C(S) - C(S union {h})).
double highOrderSynergy(const std::vector<double>& C, int m,
                        unsigned S, unsigned A);
double subsetCost(const std::vector<double>& C, unsigned mask);
// Enumerates all subsets up to `maxOrder` and returns the best nonzero
// high-order synergy candidate if one exists.  Exact for m <= 10.
struct SynergySearchResult {
    bool found = false;
    unsigned base = 0;
    unsigned added = 0;
    double synergy = 0;
    double baseCost = 0;
    double addedCost = 0;
};
SynergySearchResult bestHighOrderSynergy(const std::vector<double>& C, int m,
                                         int minOrder = 2, int maxOrder = 4);

// ---------------------------------------------------------------------------
// Multi-network joint assignment, Lagrangian dual and safe pruning
// ---------------------------------------------------------------------------
struct AssignmentCandidate {
    int id = 0;
    double cost = 0;
    // Sparse resource demand vector: (resource id, amount).
    std::vector<std::pair<uint64_t, double>> demand;
};
struct AssignmentNet {
    int id = 0;
    std::vector<AssignmentCandidate> candidates;
};
using CapacityMap = std::map<uint64_t, double>;

struct AssignmentResult {
    bool feasible = false;
    bool exact = false;
    double objective = std::numeric_limits<double>::infinity();
    std::vector<int> chosen;  // candidate index per net
    double dualLowerBound = -std::numeric_limits<double>::infinity();
    // Final nonnegative Lagrangian resource prices from the best dual
    // iterate (dynamic pricing output; key = resource id).
    std::map<uint64_t, double> dualPrices;
    size_t enumerated = 0;
    size_t prunedCandidates = 0;
    size_t capacityRejects = 0;
};

// Exact enumeration for small groups (3 nets x 4 candidates etc.).
AssignmentResult solveAssignmentExact(const std::vector<AssignmentNet>& nets,
                                      const CapacityMap& capacity,
                                      size_t maxEnumerations = 2000000);

struct DualState {
    std::vector<double> lambda;
    std::vector<double> phi;
    std::vector<int> argmin;
    std::map<uint64_t, double> demand;
    double lowerBound = -std::numeric_limits<double>::infinity();
};
DualState evaluateDual(const std::vector<AssignmentNet>& nets,
                       const CapacityMap& capacity,
                       const std::vector<double>& lambda);

struct PruneReport {
    size_t candidatesPruned = 0;
    size_t subsetsChecked = 0;
    // active[i][t] == 1 if candidate t of net i survives pruning.
    std::vector<std::vector<uint8_t>> active;
};
PruneReport safePrune(const std::vector<AssignmentNet>& nets,
                      const CapacityMap& capacity,
                      const std::vector<double>& lambda,
                      double knownUpperBound,
                      double epsilon = 1e-9);

// Lagrangian subgradient search with safe candidate pruning.  `upperBound`
// is a known feasible objective (same problem/candidate pool); when it is
// not finite, pruning is disabled.  Returns the best feasible solution
// found by exact solve or by the pricing oracle.
AssignmentResult solveAssignmentLagrangian(const std::vector<AssignmentNet>& nets,
                                           const CapacityMap& capacity,
                                           double knownUpperBound,
                                           int iterations = 60,
                                           double eta = 0.25,
                                           bool useSafePruning = true);

// ---------------------------------------------------------------------------
// Lightweight learned ranker (batch inference in C++, JSON model file)
// ---------------------------------------------------------------------------
struct LinearRanker {
    double bias = 0;
    std::vector<double> weights;

    double predict(const std::vector<double>& features) const;
    bool save(const std::string& path) const;
    bool load(const std::string& path);
    // Ridge-regularized least squares on (features, target).  Returns training
    // residual RMSE.
    double fit(const std::vector<std::vector<double>>& features,
               const std::vector<double>& target, double ridge = 1e-4);
};

// Two-layer hypergraph message-passing scorer trained in pure C++ (A9).
// Node features x encode a net/candidate; hyperedge features h_e encode the
// real resources touched by its route (wires/vias/HBT sites and layers).
// Forward pass:
//   z      = tanh(W_n x + b_n)
//   m_e    = tanh(W_e h_e + b_e + g_e z)
//   alpha  = softmax(W_a h_e)
//   u      = tanh(z + sum_e alpha_e m_e)
//   y      = W_o u + b_o
// Input standardization (mean/scale for node and edge features) is stored in
// the model and applied inside predict; fit() performs deterministic Adam
// gradient descent on the MSE objective plus L2 regularization.
struct HypergraphRanker {
    std::vector<double> nodeWeights;
    std::vector<double> edgeWeights;
    std::vector<double> attentionWeights;
    std::vector<double> nodeMean, nodeScale;
    std::vector<double> edgeMean, edgeScale;
    double edgeBias = 0;
    double nodeBias = 0;
    double edgeMix = 0.25;
    double outWeight = 1;
    double outBias = 0;
    double predict(const std::vector<double>& nodeFeatures,
                   const std::vector<std::vector<double>>& hyperedgeFeatures) const;
    bool save(const std::string& path) const;
    bool load(const std::string& path);
    // Fit on raw node/hyperedge feature vectors.  Returns training RMSE.
    double fit(const std::vector<std::vector<double>>& nodeFeatures,
               const std::vector<std::vector<std::vector<double>>>& hyperedgeFeatures,
               const std::vector<double>& targets,
               int epochs = 160, double learningRate = 0.02,
               double l2 = 1e-4, int batchSize = 64,
               unsigned seed = 20261226u);
    // Compute analytic gradient for one sample (used by gradient checks).
    void predictWithGradients(const std::vector<double>& nodeFeatures,
                              const std::vector<std::vector<double>>& hyperedgeFeatures,
                              double target,
                              std::vector<double>& gradNodeWeights,
                              std::vector<double>& gradEdgeWeights,
                              std::vector<double>& gradAttentionWeights,
                              double& gradEdgeBias, double& gradNodeBias,
                              double& gradEdgeMix, double& gradOutWeight,
                              double& gradOutBias, double& prediction) const;
};

}  // namespace coroute
}  // namespace native3d

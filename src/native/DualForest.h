#pragma once
// Real dual-die Steiner forest construction (F2F-CoRoute Stage 2).
//
// A route with a fixed exact HBT site set S is decomposed as
//     T = F_top union F_bottom union H
// where F_top/F_bottom are explicit local forests built on their own die and
// H contains exactly one legal physical transition per site in S.  Compatible
// forest partitions (|P|+|Q|=k+1, P join Q connected) are combined into a
// complete acyclic 3D route.  Per-side local-forest costs are additive because
// the two local forests use disjoint die resources for the fixed site set S;
// GF(2) representative-set compression is therefore applied in production to
// the actual top/bottom partition state lists while preserving the optimal
// compatible total cost.
#include "CorouteMath.h"
#include "JdagTypes.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace native3d {
namespace coroute {

enum DualForestTypeBits : uint32_t {
    DF_LOCAL_SINGLE_DIE        = 1u << 0,
    DF_SINGLE_HBT              = 1u << 1,
    DF_MULTI_HBT               = 1u << 2,
    DF_TWO_HBT_OPPOSITE_BORROW = 1u << 3,
    DF_THREE_PLUS_HBT          = 1u << 4,
    DF_OPPOSITE_TRUNK_SHARED   = 1u << 5,
    DF_CROSS_DIE_SUBTREE       = 1u << 6,
    DF_HBT_ADD                 = 1u << 7,
    DF_HBT_REMOVE              = 1u << 8,
    DF_HBT_MOVE                = 1u << 9,
    DF_HBT_MERGE               = 1u << 10,
    DF_HBT_SPLIT               = 1u << 11,
    DF_LOCAL_STEINER_RECONSTR  = 1u << 12,
    DF_NEW_TOPOLOGY            = 1u << 13
};

const char* dualForestTypeName(int bitIndex);
std::vector<std::string> dualForestTypeNames(uint32_t bits);

struct DualForestCandidate {
    Route route{GRPoint(0, 0, 0, 0), {}};
    PreparedRoute prepared;
    double cost = 0.0;
    double topLocalCost = 0.0;
    double bottomLocalCost = 0.0;
    std::vector<int> sites;          // exact sorted physical HBT site ids used
    Partition topPartition;
    Partition bottomPartition;
    int topBlocks = 0;
    int bottomBlocks = 0;
    int topRelayComponents = 0;
    int bottomRelayComponents = 0;
    uint32_t typeBits = 0;
};

struct DualForestBuildResult {
    std::vector<int> sites;
    std::vector<DualForestCandidate> candidates; // sorted by cost ascending
    size_t topStates = 0, bottomStates = 0;
    size_t topKept = 0, bottomKept = 0;
    size_t pairsBefore = 0, pairsAfter = 0;
    size_t localComponents = 0;
    size_t validationRejected = 0;
    size_t failedVariants = 0;
    size_t cacheHits = 0;
    size_t stateBudgetDropped = 0;
    bool stateBudgetSkipped = false;
    bool timedOut = false;
    uint32_t structuralTypeBits = 0;
};

class DualForestBuilder {
public:
    DualForestBuilder(const RoutingGraph& graph, int net,
                      const ResourceReadView* view, const Deadline& deadline,
                      int stride, bool useRankCompression = true,
                      int maxTransitionCombos = 8, int stateBudget = 0);
    void setRankCompression(bool enabled);
    void setMaxTransitionCombos(int combos);
    void setStateBudget(int budget);
    ~DualForestBuilder();
    DualForestBuilder(const DualForestBuilder&) = delete;
    DualForestBuilder& operator=(const DualForestBuilder&) = delete;

    // Build all rank-compressed compatible dual-forest candidates for the
    // exact HBT site set `siteIds` (all sites in S are physically used).
    // `currentSites` is only used for candidate-type classification.
    DualForestBuildResult buildSet(const std::vector<int>& siteIds,
                                   const std::vector<int>& currentSites = {},
                                   int currentTopBlocks = 0,
                                   int currentBottomBlocks = 0);
    // Build the best zero-HBT single-die local topology for a net whose
    // terminals live on one die.  Used as the DF_LOCAL_SINGLE_DIE candidate
    // and as the exact forced cost F(empty) for high-order synergy.
    DualForestBuildResult buildLocal(const std::vector<int>& currentSites = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// Utility used by tests: count compatible partition pairs for k (Bell-based).
size_t countCompatiblePartitionPairs(int k);

}  // namespace coroute
}  // namespace native3d

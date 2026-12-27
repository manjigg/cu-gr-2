#include "DualForest.h"
#include "SparseMaze.h"
#include <algorithm>
#include <climits>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace native3d {
namespace coroute {
namespace {
struct LocalBlock {
    bool ok = false;
    Edges edges;
    GRPoint root{0, 0, 0, 0};
    double cost = 0.0;
    bool relay = false;
};
struct SideState {
    bool ok = false;
    Partition partition;
    Edges edges;
    GRPoint root{0, 0, 0, 0};
    double cost = 0.0;
    int blocks = 0;
    int relayComponents = 0;
    bool sharedTrunk = false;
};
struct TransitionChoice {
    Edge edge{GRPoint(0, 0, 0, 0), GRPoint(0, 0, 0, 0), GREdgeType::WIRE};
    GRPoint top{0, 0, 0, 0};
    GRPoint bottom{0, 0, 0, 0};
};
std::vector<std::vector<GRPoint>> terminalGroupsOnDie(const RoutingGraph& graph, int net, int die) {
    std::vector<std::vector<GRPoint>> out;
    for (const auto& group : graph.terminals(net)) {
        std::vector<GRPoint> filtered;
        for (const GRPoint& p : group)
            if (p.dieIdx == die) filtered.push_back(p);
        if (!filtered.empty()) out.push_back(std::move(filtered));
    }
    return out;
}
int blockOfSite(const Partition& p, int siteIndex) {
    return siteIndex < int(p.size()) ? p[size_t(siteIndex)] : -1;
}
std::string blockCacheKey(int die,
                          const std::vector<std::pair<int, GRPoint>>& siteLandings,
                          const std::vector<int>& termIndices) {
    std::string key = "d" + std::to_string(die) + "|s";
    for (const auto& item : siteLandings) {
        key += std::to_string(item.first) + ":";
        key += std::to_string(item.second.layerIdx) + ",";
        key += std::to_string(item.second.x) + ",";
        key += std::to_string(item.second.y) + ";";
    }
    key += "|t";
    for (int t : termIndices) key += std::to_string(t) + ",";
    return key;
}
}  // namespace

const char* dualForestTypeName(int bitIndex) {
    switch (bitIndex) {
        case 0: return "local_single_die";
        case 1: return "single_hbt";
        case 2: return "multi_hbt";
        case 3: return "two_hbt_opposite_die_borrow";
        case 4: return "three_plus_hbt_joint";
        case 5: return "opposite_die_common_trunk_shared";
        case 6: return "cross_die_subtree_migration";
        case 7: return "hbt_add";
        case 8: return "hbt_remove";
        case 9: return "hbt_move";
        case 10: return "hbt_merge";
        case 11: return "hbt_split";
        case 12: return "local_steiner_topology_rebuild";
        case 13: return "new_topology_connection";
        default: return "unknown";
    }
}
std::vector<std::string> dualForestTypeNames(uint32_t bits) {
    std::vector<std::string> out;
    for (int i = 0; i < 14; ++i)
        if (bits & (1u << i)) out.push_back(dualForestTypeName(i));
    return out;
}

struct DualForestBuilder::Impl {
    const RoutingGraph& graph;
    int net;
    const ResourceReadView* view;
    const Deadline& deadline;
    int stride;
    bool useRankCompression = true;
    int maxTransitionCombos = 8;
    int stateBudget = 0;
    // Local-forest block cache.  The builder is reused across subsets for the
    // same net/view in Stage 2, so a local block (same die, same HBT site
    // routes, same original terminal groups) is routed once and reused: this
    // is the local-path-reuse optimization of the Stage 4 maze.
    std::map<std::string, LocalBlock> blockCache;
    Impl(const RoutingGraph& g, int n, const ResourceReadView* v,
         const Deadline& d, int s, bool rc, int tc, int sb)
        : graph(g), net(n), view(v), deadline(d), stride(s),
          useRankCompression(rc), maxTransitionCombos(std::max(1, tc)),
          stateBudget(std::max(0, sb)) {}
};

DualForestBuilder::DualForestBuilder(const RoutingGraph& graph, int net,
                                     const ResourceReadView* view, const Deadline& deadline,
                                     int stride, bool useRankCompression,
                                     int maxTransitionCombos, int stateBudget)
    : impl(new Impl(graph, net, view, deadline, stride, useRankCompression,
                    maxTransitionCombos, stateBudget)) {}
DualForestBuilder::~DualForestBuilder() = default;
void DualForestBuilder::setRankCompression(bool enabled) {
    impl->useRankCompression = enabled;
}
void DualForestBuilder::setMaxTransitionCombos(int combos) {
    impl->maxTransitionCombos = std::max(1, combos);
}
void DualForestBuilder::setStateBudget(int budget) {
    impl->stateBudget = std::max(0, budget);
}

DualForestBuildResult DualForestBuilder::buildSet(const std::vector<int>& requestedSites,
                                                   const std::vector<int>& currentSites,
                                                   int currentTopBlocks,
                                                   int currentBottomBlocks) {
    DualForestBuildResult result;
    if (!impl->view) throw std::invalid_argument("DualForestBuilder requires a resource view");
    // Sort unique site IDs; exact physical site usage is indexed by this order.
    std::vector<int> sites = requestedSites;
    std::sort(sites.begin(), sites.end());
    sites.erase(std::unique(sites.begin(), sites.end()), sites.end());
    result.sites = sites;
    const int k = int(sites.size());
    if (k <= 0) {
        // k=0 local topology is handled separately by the caller/current route.
        return result;
    }
    if (impl->stateBudget > 0 && impl->useRankCompression) {
        const uint64_t rankBound = k <= 20 ? (uint64_t(1) << (k - 1)) : UINT64_MAX;
        if (rankBound > uint64_t(impl->stateBudget)) {
            result.stateBudgetDropped = size_t(std::min<uint64_t>(
                rankBound, uint64_t(1) << 32));
            result.stateBudgetSkipped = true;
            return result;
        }
    }
    try {
        // 1. Collect all legal physical transitions per exact site.  A
        // physical HBT site remains one capacity-1 resource, but its different
        // landing layer pairs are different access choices.  Enumerate
        // deterministic transition combinations (base first, then single-site
        // deviations, then higher deviations) up to maxTransitionCombos.
        std::vector<std::vector<TransitionChoice>> options(static_cast<size_t>(k));
        for (int i = 0; i < k; ++i) {
            const int siteId = sites[size_t(i)];
            auto siteIt = impl->graph.sites.find(siteId);
            if (siteIt == impl->graph.sites.end()) return result;
            for (const Edge& t : siteIt->second.transitions) {
                if (!impl->graph.validPoint(t.a) || !impl->graph.validPoint(t.b) ||
                    t.a.dieIdx == t.b.dieIdx) continue;
                Edges one{t};
                if (!impl->graph.available(impl->net, one, impl->view)) continue;
                TransitionChoice tc;
                tc.edge = t;
                tc.top = t.a.dieIdx == 0 ? t.a : t.b;
                tc.bottom = t.a.dieIdx == 1 ? t.a : t.b;
                if (tc.top.dieIdx != 0 || tc.bottom.dieIdx != 1) continue;
                options[size_t(i)].push_back(tc);
                if (options[size_t(i)].size() >= 4) break;
            }
            if (options[size_t(i)].empty()) return result;
        }
        std::vector<std::vector<TransitionChoice>> combos;
        std::vector<int> choice(size_t(k), 0);
        std::function<void(int, int, int)> enumerateCombos =
            [&](int pos, int deviations, int limit) {
                if (int(combos.size()) >= impl->maxTransitionCombos) return;
                if (pos == k) {
                    std::vector<TransitionChoice> combo;
                    combo.reserve(size_t(k));
                    for (int i = 0; i < k; ++i)
                        combo.push_back(options[size_t(i)][size_t(choice[size_t(i)])]);
                    combos.push_back(std::move(combo));
                    return;
                }
                for (int c = 0; c < int(options[size_t(pos)].size()); ++c) {
                    const int nextDev = deviations + (c != 0 ? 1 : 0);
                    if (nextDev > limit) continue;
                    choice[size_t(pos)] = c;
                    enumerateCombos(pos + 1, nextDev, limit);
                    if (int(combos.size()) >= impl->maxTransitionCombos) return;
                }
            };
        for (int limit = 0; limit <= k && int(combos.size()) < impl->maxTransitionCombos; ++limit)
            enumerateCombos(0, 0, limit);
        if (combos.empty()) return result;

        auto buildForTransitions = [&](const std::vector<TransitionChoice>& transitions)
            -> DualForestBuildResult {
        DualForestBuildResult result;
        result.sites = sites;
        // Global original terminals per die and die-bbox for candidate types.
        auto topTerms = terminalGroupsOnDie(impl->graph, impl->net, 0);
        auto bottomTerms = terminalGroupsOnDie(impl->graph, impl->net, 1);
        const bool pinsTop = !topTerms.empty();
        const bool pinsBottom = !bottomTerms.empty();
        const bool singleDieNet = (pinsTop != pinsBottom);
        std::vector<GRPoint> topLandings, bottomLandings;
        topLandings.reserve(size_t(k));
        bottomLandings.reserve(size_t(k));
        for (const auto& tr : transitions) {
            topLandings.push_back(tr.top);
            bottomLandings.push_back(tr.bottom);
        }
        std::vector<Partition> parts = allPartitions(k);
        auto& cache = impl->blockCache;

        auto localBlock = [&](int die,
                              const std::vector<int>& blockSites,
                              const std::vector<int>& termIndices,
                              const std::vector<std::vector<GRPoint>>& dieTerms,
                              const std::vector<GRPoint>& landings) -> LocalBlock {
            std::vector<std::pair<int, GRPoint>> siteLandings;
            siteLandings.reserve(blockSites.size());
            for (int index : blockSites)
                siteLandings.emplace_back(sites[size_t(index)], landings[size_t(index)]);
            std::sort(siteLandings.begin(), siteLandings.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
            const std::string key = blockCacheKey(die, siteLandings, termIndices);
            auto at = cache.find(key);
            if (at != cache.end()) {
                ++result.cacheHits;
                return at->second;
            }
            LocalBlock resultBlock;
            std::vector<std::vector<GRPoint>> groups;
            for (int ti : termIndices) groups.push_back(dieTerms[size_t(ti)]);
            for (int siteIndex : blockSites) groups.push_back({landings[size_t(siteIndex)]});
            if (groups.empty()) {
                cache.emplace(key, resultBlock);
                return resultBlock;
            }
            // A single HBT landing with no terminals is a zero-edge relay
            // component; SparseMaze handles a single target group by returning
            // an empty tree.  For multiple points in one group the maze must
            // connect all access points as targets.
            try {
                SparseMaze maze(impl->graph, impl->net, impl->deadline,
                                impl->view, nullptr, &groups, false);
                Routes routes = maze.seed(impl->stride, false);
                if (!routes.empty()) {
                    Route route = std::move(routes.front());
                    bool valid = true;
                    for (const Edge& e : route.edges) {
                        if (e.type == GREdgeType::HBT ||
                            e.a.dieIdx != die || e.b.dieIdx != die) {
                            valid = false; break;
                        }
                    }
                    if (valid) {
                        resultBlock.ok = true;
                        resultBlock.edges = std::move(route.edges);
                        resultBlock.root = route.root;
                        resultBlock.cost = impl->graph.cost(resultBlock.edges);
                        resultBlock.relay = termIndices.empty();
                    }
                }
            } catch (const SearchTimeout&) {
                throw;
            } catch (const std::exception&) {
                resultBlock.ok = false;
            }
            cache.emplace(key, resultBlock);
            return resultBlock;
        };

        auto buildSide = [&](int die, const Partition& part,
                             const std::vector<std::vector<GRPoint>>& dieTerms,
                             const std::vector<GRPoint>& landings) -> std::vector<SideState> {
            std::vector<SideState> keptStates;
            const int blocks = partitionBlocks(part);
            if (blocks <= 0) return keptStates;
            std::vector<std::vector<int>> blockSites(static_cast<size_t>(blocks));
            for (int i = 0; i < k; ++i) {
                const int b = blockOfSite(part, i);
                if (b < 0 || b >= blocks) return keptStates;
                blockSites[size_t(b)].push_back(i);
            }
            // Deterministic terminal-to-block assignment candidates:
            //  (a) each terminal to the block with nearest centroid (Manhattan),
            //  (b) each terminal to the block owning its nearest HBT landing
            //      site (captures elongated/non-convex blocks where centroid
            //      distance is misleading),
            //  (c) all terminals on block b for every block b (covers whole
            //      die-local components assigned to any individual block).
            // Duplicate assignments are removed before local-block routing;
            // the local-block cache prevents repeated tree construction.
            std::vector<std::vector<int>> assignments;
            auto addAssignment = [&](std::vector<int> assignment) {
                if (std::find(assignments.begin(), assignments.end(), assignment) ==
                    assignments.end())
                    assignments.push_back(std::move(assignment));
            };
            if (!dieTerms.empty()) {
                std::vector<XY> centroid(size_t(blocks), XY{{0, 0}});
                for (int b = 0; b < blocks; ++b) {
                    int64_t sx = 0, sy = 0;
                    for (int siteIndex : blockSites[size_t(b)]) {
                        const XY c = impl->graph.center(landings[size_t(siteIndex)]);
                        sx += c[0]; sy += c[1];
                    }
                    const int n = std::max(1, int(blockSites[size_t(b)].size()));
                    centroid[size_t(b)] = XY{{sx / n, sy / n}};
                }
                std::vector<int> byCentroid(dieTerms.size(), 0);
                for (size_t ti = 0; ti < dieTerms.size(); ++ti) {
                    const XY c = impl->graph.center(dieTerms[ti].front());
                    int bestBlock = 0;
                    int64_t bestDist = INT64_MAX;
                    for (int b = 0; b < blocks; ++b) {
                        const int64_t d = std::abs(c[0] - centroid[size_t(b)][0]) +
                                          std::abs(c[1] - centroid[size_t(b)][1]);
                        if (d < bestDist) { bestDist = d; bestBlock = b; }
                    }
                    byCentroid[ti] = bestBlock;
                }
                addAssignment(byCentroid);
                std::vector<int> bySite(dieTerms.size(), 0);
                for (size_t ti = 0; ti < dieTerms.size(); ++ti) {
                    const XY c = impl->graph.center(dieTerms[ti].front());
                    int bestBlock = 0;
                    int64_t bestDist = INT64_MAX;
                    for (int siteIndex = 0; siteIndex < k; ++siteIndex) {
                        const int b = blockOfSite(part, siteIndex);
                        if (b < 0 || b >= blocks) continue;
                        const XY lc = impl->graph.center(landings[size_t(siteIndex)]);
                        const int64_t d = std::abs(c[0] - lc[0]) + std::abs(c[1] - lc[1]);
                        if (d < bestDist) { bestDist = d; bestBlock = b; }
                    }
                    bySite[ti] = bestBlock;
                }
                addAssignment(bySite);
            }
            for (int b = 0; b < blocks && b < 6; ++b)
                addAssignment(std::vector<int>(dieTerms.size(), b));
            for (const auto& assignment : assignments) {
                SideState state;
                state.partition = part;
                state.blocks = blocks;
                state.ok = true;
                state.cost = 0.0;
                std::set<GRPoint> usedVertices;
                bool haveRoot = false;
                for (int b = 0; b < blocks && state.ok; ++b) {
                    std::vector<int> termIndices;
                    for (size_t ti = 0; ti < dieTerms.size(); ++ti)
                        if (assignment[ti] == b) termIndices.push_back(int(ti));
                    std::vector<int> blockIdx = blockSites[size_t(b)];
                    std::sort(blockIdx.begin(), blockIdx.end());
                    LocalBlock block = localBlock(die, blockIdx, termIndices,
                                                  dieTerms, landings);
                    if (!block.ok) { state.ok = false; break; }
                    ++result.localComponents;
                    if (block.relay) ++state.relayComponents;
                    if (blockIdx.size() >= 2) state.sharedTrunk = true;
                    // Components on one die must be vertex-disjoint so the
                    // induced partition stays exact; otherwise the union would
                    // merge blocks and invalidate the compatibility proof.
                    std::set<GRPoint> compVertices;
                    compVertices.insert(block.root);
                    for (const Edge& e : block.edges) {
                        compVertices.insert(e.a);
                        compVertices.insert(e.b);
                    }
                    for (const GRPoint& p : compVertices) {
                        if (!usedVertices.insert(p).second) { state.ok = false; break; }
                    }
                    if (!state.ok) break;
                    if (!haveRoot) { state.root = block.root; haveRoot = true; }
                    state.cost += block.cost;
                    state.edges.insert(block.edges.begin(), block.edges.end());
                }
                if (state.ok && haveRoot) {
                    // Retain multiple resource-distinct forest states under the
                    // same block partition (e.g. different terminal-to-block
                    // assignments/shared trunks).  The cheapest state preserves
                    // the rank-compression optimum; alternates expose different
                    // resource usage to later exchange/assignment decisions.
                    bool duplicate = false;
                    for (const auto& existing : keptStates) {
                        if (existing.edges.size() != state.edges.size()) continue;
                        auto ia = existing.edges.begin();
                        auto ib = state.edges.begin();
                        bool same = true;
                        for (; ia != existing.edges.end(); ++ia, ++ib) {
                            if (ia->a != ib->a || ia->b != ib->b ||
                                ia->type != ib->type || ia->site != ib->site) {
                                same = false; break;
                            }
                        }
                        if (same) { duplicate = true; break; }
                    }
                    if (!duplicate) keptStates.push_back(std::move(state));
                } else {
                    ++result.failedVariants;
                }
            }
            std::stable_sort(keptStates.begin(), keptStates.end(),
                [](const SideState& a, const SideState& b) {
                    if (a.cost != b.cost) return a.cost < b.cost;
                    if (a.blocks != b.blocks) return a.blocks < b.blocks;
                    return a.relayComponents < b.relayComponents;
                });
            constexpr size_t kStatesPerPartition = 2;
            if (keptStates.size() > kStatesPerPartition)
                keptStates.resize(kStatesPerPartition);
            return keptStates;
        };

        std::vector<SideState> topStates, bottomStates;
        for (const Partition& p : parts) {
            auto states = buildSide(0, p, topTerms, topLandings);
            for (auto& s : states) topStates.push_back(std::move(s));
        }
        for (const Partition& p : parts) {
            auto states = buildSide(1, p, bottomTerms, bottomLandings);
            for (auto& s : states) bottomStates.push_back(std::move(s));
        }
        result.topStates = topStates.size();
        result.bottomStates = bottomStates.size();
        if (topStates.empty() || bottomStates.empty()) return result;

        // Count all compatible pairs before compression.
        for (const auto& ts : topStates)
            for (const auto& bs : bottomStates)
                if (compatible(ts.partition, bs.partition, k)) ++result.pairsBefore;

        // 2. Production GF(2) rank-based representative-set compression over
        // the real local-forest states.  For fixed S the top/bottom die
        // resources are disjoint, so the side costs are additive and the
        // compatibility of a pair depends only on (P,Q); the weighted
        // compressor therefore preserves the minimum compatible total cost.
        // Rank compression acts on unique partitions (representative vectors);
        // for each kept partition we then retain all resource-distinct forest
        // states collected for it.  The cheapest state per partition is always
        // the representative weighted by compressByRank, so optimality of the
        // preserved minimum compatible total cost is unchanged.
        auto compressSides = [&](const std::vector<SideState>& states,
                                 std::vector<SideState>& keptStates,
                                 size_t& keptUniqueOut) {
            std::map<Partition, std::vector<size_t>> byPart;
            for (size_t i = 0; i < states.size(); ++i) byPart[states[i].partition].push_back(i);
            std::vector<Partition> partsU;
            std::vector<double> costsU;
            std::vector<int> idsU;
            std::vector<std::vector<size_t>> membersU;
            for (auto& item : byPart) {
                auto ids = std::move(item.second);
                std::stable_sort(ids.begin(), ids.end(), [&](size_t a, size_t b) {
                    if (states[a].cost != states[b].cost) return states[a].cost < states[b].cost;
                    return a < b;
                });
                partsU.push_back(item.first);
                costsU.push_back(states[ids.front()].cost);
                idsU.push_back(int(ids.front()));
                membersU.push_back(std::move(ids));
            }
            std::vector<int> keptU;
            if (impl->useRankCompression) {
                RankCompressResult red = compressByRank(k, partsU, costsU, idsU);
                keptU = red.kept;
            } else {
                for (size_t i = 0; i < partsU.size(); ++i) keptU.push_back(int(i));
            }
            keptUniqueOut = keptU.size();
            for (int ui : keptU) {
                for (size_t idx : membersU[size_t(ui)]) keptStates.push_back(states[idx]);
            }
        };
        size_t topKeptUnique = 0, bottomKeptUnique = 0;
        std::vector<SideState> topKeptStates, bottomKeptStates;
        compressSides(topStates, topKeptStates, topKeptUnique);
        compressSides(bottomStates, bottomKeptStates, bottomKeptUnique);
        result.topKept = topKeptStates.size();
        result.bottomKept = bottomKeptStates.size();
        (void)topKeptUnique; (void)bottomKeptUnique;

        // Structural candidate-type flags (per pair below, union logged for
        // diagnostics).  Relation to the current topology uses exact site ids
        // plus the current candidate's forest block counts when available.
        std::vector<int> curSites = currentSites;
        std::sort(curSites.begin(), curSites.end());
        curSites.erase(std::unique(curSites.begin(), curSites.end()), curSites.end());
        bool relationChanged = (!currentSites.empty() && sites != curSites);
        if (currentSites.empty() && !sites.empty()) relationChanged = true;
        bool hasAdd = false, hasRemove = false, hasMove = false;
        if (relationChanged) {
            const bool add = std::includes(sites.begin(), sites.end(), curSites.begin(), curSites.end()) &&
                             sites.size() > curSites.size();
            const bool remove = std::includes(curSites.begin(), curSites.end(), sites.begin(), sites.end()) &&
                                curSites.size() > sites.size();
            hasAdd = add || (sites.size() > curSites.size() && !remove);
            hasRemove = remove || (sites.size() < curSites.size() && !add);
            hasMove = !add && !remove && sites.size() == curSites.size();
        }
        uint32_t unionBits = 0;

        // 3. Combine only compatible representative partition pairs.
        for (const auto& ts : topKeptStates) {
            for (const auto& bs : bottomKeptStates) {
                if (!compatible(ts.partition, bs.partition, k)) continue;
                ++result.pairsAfter;
                Edges allEdges = ts.edges;
                allEdges.insert(bs.edges.begin(), bs.edges.end());
                for (const auto& tr : transitions) allEdges.insert(tr.edge);
                Route route{GRPoint(0, 0, 0, 0), {}};
                route.edges = std::move(allEdges);
                if (!route.edges.empty()) route.root = route.edges.begin()->a;
                else route.root = ts.root;
                try {
                    PreparedRoute prepared = impl->graph.prepareRoute(impl->net, route, false);
                    // Exact site check after prepare: every requested HBT site
                    // must remain present and no extra site may appear.
                    std::vector<int> used = prepared->hbtSites();
                    std::sort(used.begin(), used.end());
                    used.erase(std::unique(used.begin(), used.end()), used.end());
                    if (used != sites) { ++result.validationRejected; continue; }
                    impl->graph.validatePrepared(impl->net, route, prepared, impl->view);
                    uint32_t pairBits = 0;
                    if (k == 0) pairBits |= DF_LOCAL_SINGLE_DIE;
                    if (k == 1) pairBits |= DF_SINGLE_HBT;
                    if (k >= 2) pairBits |= DF_MULTI_HBT;
                    if (k >= 3) pairBits |= DF_THREE_PLUS_HBT;
                    if (ts.sharedTrunk || bs.sharedTrunk) {
                        pairBits |= DF_OPPOSITE_TRUNK_SHARED;
                        pairBits |= DF_LOCAL_STEINER_RECONSTR;
                    }
                    if (singleDieNet && k >= 2 &&
                        (ts.relayComponents > 0 || bs.relayComponents > 0))
                        pairBits |= DF_TWO_HBT_OPPOSITE_BORROW;
                    if (k >= 2 && (ts.blocks > 1 || bs.blocks > 1))
                        pairBits |= DF_LOCAL_STEINER_RECONSTR;
                    if (relationChanged) {
                        if (hasAdd) pairBits |= DF_HBT_ADD;
                        if (hasRemove) pairBits |= DF_HBT_REMOVE;
                        if (hasMove) pairBits |= DF_HBT_MOVE;
                        pairBits |= DF_CROSS_DIE_SUBTREE;
                    } else if (!currentSites.empty()) {
                        // Same exact site set: compare per-die block counts
                        // against the current route's forest.  A decrease on a
                        // die merges HBT landings into a shared local
                        // component; an increase splits them into separate
                        // components.
                        if (currentTopBlocks > 0 || currentBottomBlocks > 0) {
                            if (ts.blocks < currentTopBlocks || bs.blocks < currentBottomBlocks)
                                pairBits |= DF_HBT_MERGE;
                            if (ts.blocks > currentTopBlocks || bs.blocks > currentBottomBlocks)
                                pairBits |= DF_HBT_SPLIT;
                        } else {
                            if (ts.sharedTrunk) pairBits |= DF_HBT_MERGE;
                            if (ts.blocks > 1 && bs.blocks > 1) pairBits |= DF_HBT_SPLIT;
                        }
                        pairBits |= DF_LOCAL_STEINER_RECONSTR;
                    }
                    if (int(sites.size()) > int(curSites.size())) pairBits |= DF_HBT_SPLIT;
                    if (int(sites.size()) < int(curSites.size())) pairBits |= DF_HBT_MERGE;
                    if (topKeptStates.size() > 1 || bottomKeptStates.size() > 1)
                        pairBits |= DF_LOCAL_STEINER_RECONSTR;
                    pairBits |= DF_NEW_TOPOLOGY;
                    unionBits |= pairBits;
                    DualForestCandidate cand;
                    cand.route = std::move(route);
                    cand.prepared = prepared;
                    cand.cost = prepared->cost();
                    cand.topLocalCost = ts.cost;
                    cand.bottomLocalCost = bs.cost;
                    cand.sites = sites;
                    cand.topPartition = ts.partition;
                    cand.bottomPartition = bs.partition;
                    cand.topBlocks = ts.blocks;
                    cand.bottomBlocks = bs.blocks;
                    cand.topRelayComponents = ts.relayComponents;
                    cand.bottomRelayComponents = bs.relayComponents;
                    cand.typeBits = pairBits;
                    result.candidates.push_back(std::move(cand));
                } catch (const SearchTimeout&) {
                    throw;
                } catch (const std::exception&) {
                    ++result.validationRejected;
                }
            }
        }
        result.structuralTypeBits = unionBits;
        return result;
        };
        for (const auto& combo : combos) {
            if (impl->deadline.expired()) { result.timedOut = true; break; }
            DualForestBuildResult part = buildForTransitions(combo);
            result.topStates += part.topStates;
            result.bottomStates += part.bottomStates;
            result.topKept += part.topKept;
            result.bottomKept += part.bottomKept;
            result.pairsBefore += part.pairsBefore;
            result.pairsAfter += part.pairsAfter;
            result.localComponents += part.localComponents;
            result.validationRejected += part.validationRejected;
            result.failedVariants += part.failedVariants;
            result.cacheHits += part.cacheHits;
            result.stateBudgetDropped += part.stateBudgetDropped;
            result.stateBudgetSkipped = result.stateBudgetSkipped || part.stateBudgetSkipped;
            result.structuralTypeBits |= part.structuralTypeBits;
            for (auto& cand : part.candidates) result.candidates.push_back(std::move(cand));
            if (part.timedOut) { result.timedOut = true; break; }
        }
        std::stable_sort(result.candidates.begin(), result.candidates.end(),
            [](const DualForestCandidate& a, const DualForestCandidate& b) {
                if (a.cost != b.cost) return a.cost < b.cost;
                if (a.topBlocks != b.topBlocks) return a.topBlocks < b.topBlocks;
                return a.sites < b.sites;
            });
        return result;
    } catch (const SearchTimeout&) {
        result.timedOut = true;
        result.candidates.clear();
        return result;
    }
}

DualForestBuildResult DualForestBuilder::buildLocal(const std::vector<int>& currentSites) {
    DualForestBuildResult result;
    if (!impl->view) throw std::invalid_argument("DualForestBuilder requires a resource view");
    try {
        auto topTerms = terminalGroupsOnDie(impl->graph, impl->net, 0);
        auto bottomTerms = terminalGroupsOnDie(impl->graph, impl->net, 1);
        if (!topTerms.empty() && !bottomTerms.empty()) return result;  // cross-die net
        const int die = topTerms.empty() ? 1 : 0;
        auto groups = topTerms.empty() ? bottomTerms : topTerms;
        if (groups.empty()) return result;
        SparseMaze maze(impl->graph, impl->net, impl->deadline, impl->view,
                        nullptr, &groups, false);
        Routes routes = maze.seed(impl->stride, false);
        if (routes.empty()) { ++result.failedVariants; return result; }
        Route route = std::move(routes.front());
        for (const Edge& e : route.edges) {
            if (e.type == GREdgeType::HBT || e.a.dieIdx != die || e.b.dieIdx != die) {
                ++result.validationRejected;
                return result;
            }
        }
        PreparedRoute prepared = impl->graph.prepareRoute(impl->net, route, false);
        if (!prepared->hbtSites().empty()) { ++result.validationRejected; return result; }
        impl->graph.validatePrepared(impl->net, route, prepared, impl->view);
        DualForestCandidate cand;
        cand.route = std::move(route);
        cand.prepared = prepared;
        cand.cost = prepared->cost();
        cand.topLocalCost = die == 0 ? cand.cost : 0.0;
        cand.bottomLocalCost = die == 1 ? cand.cost : 0.0;
        cand.sites.clear();
        cand.topBlocks = 0;
        cand.bottomBlocks = 0;
        cand.typeBits = DF_LOCAL_SINGLE_DIE | DF_NEW_TOPOLOGY;
        if (!currentSites.empty()) {
            cand.typeBits |= DF_HBT_REMOVE | DF_LOCAL_STEINER_RECONSTR;
        }
        result.structuralTypeBits = cand.typeBits;
        result.candidates.push_back(std::move(cand));
        return result;
    } catch (const SearchTimeout&) {
        result.timedOut = true;
        result.candidates.clear();
        return result;
    } catch (const std::exception&) {
        ++result.validationRejected;
        return result;
    }
}

size_t countCompatiblePartitionPairs(int k) {
    const auto parts = allPartitions(k);
    size_t n = 0;
    for (const auto& p : parts)
        for (const auto& q : parts)
            if (compatible(p, q, k)) ++n;
    return n;
}

}  // namespace coroute
}  // namespace native3d

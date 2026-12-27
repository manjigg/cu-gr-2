#include "CorouteMath.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <sstream>
#include <stdexcept>

namespace native3d {
namespace coroute {
namespace {
constexpr double kEps = 1e-9;

struct DsuSmall {
    int p[kMaxRankK];
    explicit DsuSmall(int k) { for (int i = 0; i < k; ++i) p[i] = i; }
    int find(int x) {
        while (p[x] != x) { p[x] = p[p[x]]; x = p[x]; }
        return x;
    }
    void unite(int a, int b) {
        a = find(a); b = find(b);
        if (a != b) p[b] = a;
    }
};

bool compatibleFast(const Partition& a, const Partition& b, int k) {
    if (int(a.size()) != k || int(b.size()) != k) return false;
    if (k == 0) return a.empty() && b.empty();
    if (k > kMaxRankK) {
        // Generic fallback for larger k (not used by the production
        // representative reduction, which is bounded by kMaxRankK).
        std::vector<int> p(k);
        std::iota(p.begin(), p.end(), 0);
        std::function<int(int)> find = [&](int x) { return p[x] == x ? x : p[x] = find(p[x]); };
        auto unite = [&](int x, int y) { x = find(x); y = find(y); if (x != y) p[y] = x; };
        for (int i = 0; i < k; ++i)
            for (int j = i + 1; j < k; ++j) {
                if (a[i] == a[j] && a[j] != -1) unite(i, j);
                if (b[i] == b[j] && b[j] != -1) unite(i, j);
            }
        int root = find(0);
        for (int i = 1; i < k; ++i) if (find(i) != root) return false;
        return true;
    }
    DsuSmall dsu(k);
    int topBlocks = 0, bottomBlocks = 0;
    for (int i = 0; i < k; ++i) {
        if (a[i] == i) ++topBlocks;
        if (b[i] == i) ++bottomBlocks;
    }
    // The canonical form uses the first occurrence as the block label; the
    // block count is simply the number of distinct labels.
    std::vector<int> seenA(k, 0), seenB(k, 0);
    topBlocks = 0; bottomBlocks = 0;
    for (int i = 0; i < k; ++i) {
        int x = a[i];
        if (x < 0 || x >= k) return false;
        if (!seenA[x]) { seenA[x] = 1; ++topBlocks; }
        int y = b[i];
        if (y < 0 || y >= k) return false;
        if (!seenB[y]) { seenB[y] = 1; ++bottomBlocks; }
    }
    if (topBlocks + bottomBlocks != k + 1) return false;
    for (int i = 0; i < k; ++i)
        for (int j = i + 1; j < k; ++j) {
            if (a[i] == a[j]) dsu.unite(i, j);
            if (b[i] == b[j]) dsu.unite(i, j);
        }
    int root = dsu.find(0);
    for (int i = 1; i < k; ++i)
        if (dsu.find(i) != root) return false;
    return true;
}

void generatePartitionsRec(int k, int pos, int maxLabel, Partition& cur,
                           std::vector<Partition>& out) {
    if (pos == k) {
        out.push_back(cur);
        return;
    }
    for (int label = 0; label <= std::min(pos, maxLabel + 1); ++label) {
        cur[pos] = label;
        generatePartitionsRec(k, pos + 1, std::max(maxLabel, label), cur, out);
    }
}

double candidatePricedCost(const AssignmentCandidate& cand,
                           const std::map<uint64_t, int>& index,
                           const std::vector<double>& lambda) {
    double value = cand.cost;
    for (const auto& d : cand.demand) {
        auto it = index.find(d.first);
        if (it != index.end() && it->second < int(lambda.size()))
            value += lambda[size_t(it->second)] * d.second;
    }
    return value;
}

}  // namespace

Partition canonicalPartition(const std::vector<int>& labels, int k) {
    Partition out(size_t(k), -1);
    std::map<int, int> mapLabel;
    int next = 0;
    for (int i = 0; i < k; ++i) {
        int old = i < int(labels.size()) ? labels[size_t(i)] : -1;
        auto it = mapLabel.find(old);
        if (it == mapLabel.end()) {
            mapLabel.emplace(old, next);
            it = mapLabel.find(old);
            out[size_t(i)] = next++;
        } else {
            out[size_t(i)] = it->second;
        }
    }
    return out;
}

int partitionBlocks(const Partition& p) {
    if (p.empty()) return 0;
    int mx = -1;
    for (int x : p) mx = std::max(mx, x);
    return mx + 1;
}

std::vector<Partition> allPartitions(int k) {
    std::vector<Partition> out;
    if (k < 0) return out;
    if (k == 0) { out.push_back({}); return out; }
    Partition cur(size_t(k), 0);
    generatePartitionsRec(k, 0, -1, cur, out);
    return out;
}

bool compatible(const Partition& top, const Partition& bottom, int k) {
    return compatibleFast(top, bottom, k);
}

std::vector<std::vector<uint8_t>> compatibilityMatrix(int k) {
    const auto parts = allPartitions(k);
    const size_t n = parts.size();
    std::vector<std::vector<uint8_t>> matrix(n, std::vector<uint8_t>(n, 0));
    // Independent union-find check for every compatible pair.
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < n; ++j)
            matrix[i][j] = compatibleFast(parts[i], parts[j], k) ? 1 : 0;
    }
    return matrix;
}

void bitSet(BitVector& bits, size_t index) {
    const size_t word = index >> 6;
    if (bits.size() <= word) bits.resize(word + 1, 0);
    bits[word] |= (uint64_t(1) << (index & 63));
}
bool bitGet(const BitVector& bits, size_t index) {
    const size_t word = index >> 6;
    if (word >= bits.size()) return false;
    return ((bits[word] >> (index & 63)) & 1ull) != 0;
}

size_t gf2Rank(std::vector<BitVector> rows) {
    if (rows.empty()) return 0;
    size_t nbits = 0;
    for (const auto& r : rows) nbits = std::max(nbits, r.size() * 64);
    std::vector<BitVector> basis(nbits);
    std::vector<uint8_t> hasBasis(nbits, 0);
    size_t rank = 0;
    for (auto& row : rows) {
        if (row.size() * 64 < nbits) row.resize((nbits + 63) / 64, 0);
        for (size_t bit = nbits; bit-- > 0;) {
            if (!bitGet(row, bit)) continue;
            if (!hasBasis[bit]) {
                basis[bit] = std::move(row);
                hasBasis[bit] = 1;
                ++rank;
                break;
            }
            const auto& b = basis[bit];
            const size_t words = std::min(row.size(), b.size());
            for (size_t w = 0; w < words; ++w) row[w] ^= b[w];
        }
    }
    return rank;
}

BitVector representativeVector(int k, const Partition& p) {
    if (k <= 0) return BitVector(1, 0);
    const int rest = k - 1;
    const size_t columns = size_t(1) << rest;
    BitVector out((columns + 63) / 64, 0);
    if (int(p.size()) != k) return out;
    const int blocks = partitionBlocks(p);
    for (size_t mask = 0; mask < columns; ++mask) {
        // B contains the fixed root site 0 and the selected subset A of
        // sites 1..k-1.  A partition is a representative for mask iff every
        // block contains exactly one element of B.
        uint32_t bMask = 1u | (uint32_t(mask) << 1);
        bool ok = true;
        for (int block = 0; block < blocks && ok; ++block) {
            int count = 0;
            for (int site = 0; site < k; ++site)
                if (p[size_t(site)] == block && ((bMask >> site) & 1u))
                    ++count;
            if (count != 1) ok = false;
        }
        if (ok) bitSet(out, mask);
    }
    return out;
}

RankCompressResult compressByRank(int k,
                                  const std::vector<Partition>& partitions,
                                  const std::vector<double>& costs,
                                  const std::vector<int>& ids) {
    RankCompressResult result;
    result.input = partitions.size();
    if (partitions.size() != costs.size() || partitions.size() != ids.size())
        throw std::invalid_argument("Rank compression input size mismatch");
    std::vector<int> order(partitions.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        if (costs[size_t(a)] != costs[size_t(b)])
            return costs[size_t(a)] < costs[size_t(b)];
        return ids[size_t(a)] < ids[size_t(b)];
    });
    const size_t columns = k > 0 ? (size_t(1) << (k - 1)) : 1;
    const size_t words = (columns + 63) / 64;
    std::vector<BitVector> basis(columns);
    std::vector<uint8_t> hasBasis(columns, 0);
    for (int index : order) {
        BitVector v = representativeVector(k, partitions[size_t(index)]);
        if (v.size() < words) v.resize(words, 0);
        bool inserted = false;
        for (size_t bit = columns; bit-- > 0;) {
            if (!bitGet(v, bit)) continue;
            if (!hasBasis[bit]) {
                basis[bit] = v;
                hasBasis[bit] = 1;
                ++result.rank;
                result.kept.push_back(index);
                inserted = true;
                break;
            }
            const auto& b = basis[bit];
            for (size_t w = 0; w < words; ++w) v[w] ^= b[w];
        }
        if (!inserted) ++result.dropped;
    }
    return result;
}

double compatibilityMinCost(int k,
                            const std::vector<Partition>& top,
                            const std::vector<double>& topCost,
                            const std::vector<Partition>& bottom,
                            const std::vector<double>& bottomCost) {
    if (top.size() != topCost.size() || bottom.size() != bottomCost.size())
        throw std::invalid_argument("Compatibility min-cost input mismatch");
    double best = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < top.size(); ++i)
        for (size_t j = 0; j < bottom.size(); ++j)
            if (compatible(top[i], bottom[j], k))
                best = std::min(best, topCost[i] + bottomCost[j]);
    return best;
}

double subsetCost(const std::vector<double>& C, unsigned mask) {
    if (mask >= C.size()) return std::numeric_limits<double>::infinity();
    return C[mask];
}

double highOrderSynergy(const std::vector<double>& C, int m,
                        unsigned S, unsigned A) {
    if (m <= 0 || m > 20) return 0;
    const unsigned full = (1u << m) - 1;
    if ((S | A) & ~full || (S & A)) return 0;
    const double base = subsetCost(C, S);
    const double together = subsetCost(C, S | A);
    if (!std::isfinite(base) || !std::isfinite(together)) return 0;
    double marginalSum = 0;
    for (int bit = 0; bit < m; ++bit) {
        if (!(A & (1u << bit))) continue;
        const double one = subsetCost(C, S | (1u << bit));
        if (!std::isfinite(one)) return 0;
        marginalSum += base - one;
    }
    return base - together - marginalSum;
}

SynergySearchResult bestHighOrderSynergy(const std::vector<double>& C, int m,
                                         int minOrder, int maxOrder) {
    SynergySearchResult out;
    if (m <= 0 || m > 20 || int((size_t(1) << m)) != int(C.size())) return out;
    minOrder = std::max(2, minOrder);
    maxOrder = std::max(minOrder, maxOrder);
    const unsigned full = (1u << m) - 1;
    for (unsigned S = 0; S <= full; ++S) {
        if (!std::isfinite(subsetCost(C, S))) continue;
        const unsigned remaining = full & ~S;
        for (unsigned A = remaining; A; A = (A - 1) & remaining) {
            const int order = __builtin_popcount(A);
            if (order < minOrder || order > maxOrder) continue;
            const double Y = highOrderSynergy(C, m, S, A);
            if (!std::isfinite(Y)) continue;
            // Prefer a strictly positive synergy; deterministic tie-break.
            if (Y > out.synergy + 1e-12 &&
                (out.found == false || Y > out.synergy)) {
                out.found = Y > 1e-12;
                out.base = S;
                out.added = A;
                out.synergy = Y;
                out.baseCost = subsetCost(C, S);
                out.addedCost = subsetCost(C, S | A);
            }
        }
    }
    return out;
}

namespace {
bool checkCapacity(const AssignmentNet& net, const AssignmentCandidate& cand,
                   const CapacityMap& capacity,
                   const std::map<uint64_t, double>& used,
                   std::map<uint64_t, double>& next, bool commit) {
    bool ok = true;
    for (const auto& d : cand.demand) {
        auto capIt = capacity.find(d.first);
        double cap = capIt == capacity.end() ? std::numeric_limits<double>::infinity() : capIt->second;
        double prev = 0;
        auto it = used.find(d.first);
        if (it != used.end()) prev = it->second;
        double cur = prev + d.second;
        if (cur > cap + kEps) ok = false;
        if (commit && ok) next[d.first] = cur;
    }
    return ok;
}
}  // namespace

AssignmentResult solveAssignmentExact(const std::vector<AssignmentNet>& nets,
                                      const CapacityMap& capacity,
                                      size_t maxEnumerations) {
    AssignmentResult result;
    if (nets.empty()) { result.feasible = true; result.exact = true; result.objective = 0; return result; }
    for (const auto& n : nets)
        if (n.candidates.empty()) return result;
    std::vector<int> chosen(nets.size(), 0);
    std::map<uint64_t, double> used;
    bool overflowEnum = false;
    double best = std::numeric_limits<double>::infinity();
    std::vector<int> bestChosen;
    std::function<void(size_t, double)> dfs = [&](size_t i, double cost) {
        if (overflowEnum) return;
        if (cost >= best) { ++result.prunedCandidates; return; }
        if (i == nets.size()) {
            ++result.enumerated;
            if (cost + kEps < best) {
                best = cost;
                bestChosen = chosen;
            }
            return;
        }
        for (size_t t = 0; t < nets[i].candidates.size(); ++t) {
            if (result.enumerated >= maxEnumerations) { overflowEnum = true; return; }
            std::map<uint64_t, double> next;
            if (!checkCapacity(nets[i], nets[i].candidates[t], capacity, used, next, true)) {
                ++result.capacityRejects;
                continue;
            }
            // Commit increments to used.
            std::vector<std::pair<uint64_t, double>> previous;
            for (const auto& d : nets[i].candidates[t].demand) {
                auto it = used.find(d.first);
                if (it == used.end()) { used[d.first] = d.second; previous.emplace_back(d.first, 0.0); }
                else { previous.emplace_back(d.first, it->second); it->second += d.second; }
            }
            chosen[i] = int(t);
            dfs(i + 1, cost + nets[i].candidates[t].cost);
            for (const auto& p : previous) {
                if (p.second == 0.0) used.erase(p.first);
                else used[p.first] = p.second;
            }
            if (overflowEnum) return;
        }
    };
    dfs(0, 0.0);
    result.exact = !overflowEnum;
    if (!bestChosen.empty()) {
        result.feasible = true;
        result.objective = best;
        result.chosen = bestChosen;
    }
    return result;
}

DualState evaluateDual(const std::vector<AssignmentNet>& nets,
                       const CapacityMap& capacity,
                       const std::vector<double>& lambda) {
    DualState state;
    std::map<uint64_t, int> index;
    int idx = 0;
    for (const auto& item : capacity) index[item.first] = idx++;
    state.lambda.assign(capacity.size(), 0);
    for (size_t i = 0; i < std::min(lambda.size(), state.lambda.size()); ++i)
        state.lambda[i] = std::max(0.0, lambda[i]);
    state.phi.assign(nets.size(), std::numeric_limits<double>::infinity());
    state.argmin.assign(nets.size(), -1);
    for (size_t ni = 0; ni < nets.size(); ++ni) {
        const auto& net = nets[ni];
        double best = std::numeric_limits<double>::infinity();
        int bestT = -1;
        for (size_t t = 0; t < net.candidates.size(); ++t) {
            const double priced = candidatePricedCost(net.candidates[t], index, state.lambda);
            if (priced + kEps < best || (std::abs(priced - best) <= kEps && int(t) < bestT)) {
                best = priced;
                bestT = int(t);
            }
        }
        state.phi[ni] = best;
        state.argmin[ni] = bestT;
        if (bestT >= 0) {
            for (const auto& d : net.candidates[size_t(bestT)].demand)
                state.demand[d.first] += d.second;
        }
    }
    double L = 0;
    for (double v : state.phi) L += v;
    idx = 0;
    for (const auto& item : capacity) {
        L -= state.lambda[size_t(idx)] * item.second;
        ++idx;
    }
    state.lowerBound = L;
    return state;
}

PruneReport safePrune(const std::vector<AssignmentNet>& nets,
                      const CapacityMap& capacity,
                      const std::vector<double>& lambda,
                      double knownUpperBound,
                      double epsilon) {
    PruneReport report;
    report.active.resize(nets.size());
    for (size_t i = 0; i < nets.size(); ++i)
        report.active[i].assign(nets[i].candidates.size(), 1);
    if (!std::isfinite(knownUpperBound)) return report;
    const DualState dual = evaluateDual(nets, capacity, lambda);
    std::map<uint64_t, int> index;
    int idx = 0;
    for (const auto& item : capacity) index[item.first] = idx++;
    for (size_t ni = 0; ni < nets.size(); ++ni) {
        const auto& net = nets[ni];
        const size_t c = net.candidates.size();
        if (c == 0 || c > 16) continue;
        if (!std::isfinite(dual.phi[ni])) continue;
        // Enumerate all nonempty subsets of the candidate set.  A subset A
        // whose priced lower bound exceeds U+eps cannot contain a candidate
        // of any solution with objective <= U; every candidate in A is safe
        // to remove individually.
        std::vector<int> pricedT(c);
        for (size_t t = 0; t < c; ++t)
            pricedT[t] = 0;
        std::vector<double> priced(c);
        for (size_t t = 0; t < c; ++t)
            priced[t] = candidatePricedCost(net.candidates[t], index, dual.lambda);
        const unsigned full = (1u << c) - 1;
        for (unsigned mask = 1; mask <= full; ++mask) {
            ++report.subsetsChecked;
            double bestSub = std::numeric_limits<double>::infinity();
            for (size_t t = 0; t < c; ++t)
                if (mask & (1u << t)) bestSub = std::min(bestSub, priced[t]);
            if (!std::isfinite(bestSub)) continue;
            const double bound = dual.lowerBound + bestSub - dual.phi[ni];
            if (bound > knownUpperBound + epsilon) {
                for (size_t t = 0; t < c; ++t) {
                    if (!(mask & (1u << t))) continue;
                    if (report.active[ni][t]) {
                        report.active[ni][t] = 0;
                        ++report.candidatesPruned;
                    }
                }
            }
        }
    }
    return report;
}

AssignmentResult solveAssignmentLagrangian(const std::vector<AssignmentNet>& nets,
                                           const CapacityMap& capacity,
                                           double knownUpperBound,
                                           int iterations,
                                           double eta,
                                           bool useSafePruning) {
    AssignmentResult result;
    if (nets.empty()) { result.feasible = true; result.exact = true; result.objective = 0; return result; }
    std::vector<std::vector<uint8_t>> active(nets.size());
    for (size_t i = 0; i < nets.size(); ++i)
        active[i].assign(nets[i].candidates.size(), 1);
    std::vector<double> lambda(capacity.size(), 0.0);
    std::vector<double> bestLambda(capacity.size(), 0.0);
    double bestLower = -std::numeric_limits<double>::infinity();
    double upper = knownUpperBound;
    AssignmentResult bestFeasible;
    if (std::isfinite(upper)) {
        // Caller supplied a feasible bound; still try exact on the initial
        // pool to obtain a concrete candidate vector when small.
        const AssignmentResult initial = solveAssignmentExact(nets, capacity, 200000);
        if (initial.feasible) {
            bestFeasible = initial;
            if (initial.objective + kEps < upper) upper = initial.objective;
        }
    }
    for (int it = 0; it < iterations; ++it) {
        std::vector<AssignmentNet> filtered;
        filtered.reserve(nets.size());
        for (size_t i = 0; i < nets.size(); ++i) {
            AssignmentNet n;
            n.id = nets[i].id;
            for (size_t t = 0; t < nets[i].candidates.size(); ++t)
                if (t >= active[i].size() || active[i][t]) n.candidates.push_back(nets[i].candidates[t]);
            if (n.candidates.empty()) return result;
            filtered.push_back(std::move(n));
        }
        const DualState dual = evaluateDual(filtered, capacity, lambda);
        if (dual.lowerBound > bestLower) {
            bestLower = dual.lowerBound;
            bestLambda = lambda;
        }
        // Check whether the Lagrangian minimizer is feasible; if so it gives
        // an upper bound too.
        bool feasible = true;
        std::map<uint64_t, double> demand = dual.demand;
        for (const auto& item : capacity) {
            auto at = demand.find(item.first);
            double used = at == demand.end() ? 0.0 : at->second;
            if (used > item.second + kEps) { feasible = false; break; }
        }
        if (feasible) {
            double objective = 0;
            std::vector<int> chosenFull(nets.size(), -1);
            for (size_t i = 0; i < filtered.size(); ++i)
                if (dual.argmin[i] >= 0) {
                    objective += filtered[i].candidates[size_t(dual.argmin[i])].cost;
                    // Map back to original candidate index by id.
                    const int cid = filtered[i].candidates[size_t(dual.argmin[i])].id;
                    for (size_t t = 0; t < nets[i].candidates.size(); ++t)
                        if (nets[i].candidates[t].id == cid) { chosenFull[i] = int(t); break; }
                }
            if (objective + kEps < upper) {
                upper = objective;
                bestFeasible.feasible = true;
                bestFeasible.objective = objective;
                bestFeasible.chosen = chosenFull;
            }
        }
        if (useSafePruning && std::isfinite(upper)) {
            // Safe pruning is evaluated against the original candidate pool
            // with the current lambda; filter already-inactive candidates to
            // avoid recounting.
            std::vector<AssignmentNet> prunable = nets;
            for (size_t i = 0; i < nets.size(); ++i) {
                prunable[i].candidates.clear();
                for (size_t t = 0; t < nets[i].candidates.size(); ++t)
                    if (t >= active[i].size() || active[i][t])
                        prunable[i].candidates.push_back(nets[i].candidates[t]);
            }
            const PruneReport pr = safePrune(prunable, capacity, lambda, upper);
            size_t newly = 0;
            for (size_t i = 0; i < prunable.size(); ++i) {
                size_t k = 0;
                for (size_t t = 0; t < nets[i].candidates.size(); ++t) {
                    if (t >= active[i].size() || active[i][t]) {
                        if (!pr.active[i][k]) {
                            active[i][t] = 0;
                            ++newly;
                        }
                        ++k;
                    }
                }
            }
            result.prunedCandidates += newly;
            if (newly) {
                // Re-evaluate dual after pruning for the next subgradient step.
                // (The loop continues; best lower bound is only taken from
                // lower bounds valid for the surviving optimal solution.)
            }
        }
        bool allSingle = true;
        for (size_t i = 0; i < nets.size(); ++i) {
            size_t cnt = 0;
            for (auto a : active[i]) cnt += a;
            if (cnt > 1) { allSingle = false; break; }
        }
        if (allSingle) break;
        // Subgradient update: lambda_r <- max(0, lambda_r + eta*(D_r-u_r)).
        int idx = 0;
        for (const auto& item : capacity) {
            auto at = dual.demand.find(item.first);
            const double used = at == dual.demand.end() ? 0.0 : at->second;
            const double next = std::max(0.0, lambda[size_t(idx)] + eta * (used - item.second));
            lambda[size_t(idx)] = next;
            ++idx;
        }
        // Diminishing step size keeps the dual stable on small groups.
        eta *= 0.97;
    }
    // Exact solve on surviving pool (if small enough), otherwise keep the
    // best feasible solution found above.
    std::vector<AssignmentNet> surviving;
    surviving.reserve(nets.size());
    for (size_t i = 0; i < nets.size(); ++i) {
        AssignmentNet n; n.id = nets[i].id;
        for (size_t t = 0; t < nets[i].candidates.size(); ++t)
            if (t >= active[i].size() || active[i][t]) n.candidates.push_back(nets[i].candidates[t]);
        if (n.candidates.empty()) return result;
        surviving.push_back(std::move(n));
    }
    const AssignmentResult exact = solveAssignmentExact(surviving, capacity, 200000);
    if (exact.feasible) {
        bestFeasible = exact;
        bestFeasible.exact = true;
        // Map candidate ids back to original indices.
        for (size_t i = 0; i < surviving.size(); ++i) {
            const int cid = surviving[i].candidates[size_t(exact.chosen[i])].id;
            for (size_t t = 0; t < nets[i].candidates.size(); ++t)
                if (nets[i].candidates[t].id == cid) { bestFeasible.chosen[i] = int(t); break; }
        }
    }
    bestFeasible.dualLowerBound = bestLower;
    {
        int idx = 0;
        for (const auto& item : capacity) {
            const double price = idx < int(bestLambda.size()) ? bestLambda[size_t(idx)] : 0.0;
            if (price > 0.0) bestFeasible.dualPrices[item.first] = price;
            ++idx;
        }
    }
    bestFeasible.prunedCandidates += result.prunedCandidates;
    if (bestFeasible.feasible) {
        // Do not claim exactness if the solver only returned a heuristic
        // feasible solution and the pool was not exhaustively solved.
        if (!exact.feasible) bestFeasible.exact = false;
    }
    return bestFeasible;
}

double LinearRanker::predict(const std::vector<double>& features) const {
    double value = bias;
    const size_t n = std::min(features.size(), weights.size());
    for (size_t i = 0; i < n; ++i) value += weights[i] * features[i];
    return value;
}

bool LinearRanker::save(const std::string& path) const {
    std::ofstream out(path);
    if (!out) return false;
    out << std::setprecision(17);
    out << "bias " << bias << "\n";
    out << "weights " << weights.size();
    for (double w : weights) out << ' ' << w;
    out << "\n";
    return true;
}
bool LinearRanker::load(const std::string& path) {
    std::ifstream in(path);
    if (!in) return false;
    std::string key;
    if (!(in >> key) || key != "bias") return false;
    if (!(in >> bias)) return false;
    size_t n = 0;
    if (!(in >> key) || key != "weights" || !(in >> n)) return false;
    weights.assign(n, 0.0);
    for (size_t i = 0; i < n; ++i) if (!(in >> weights[i])) return false;
    return true;
}

double LinearRanker::fit(const std::vector<std::vector<double>>& features,
                         const std::vector<double>& target, double ridge) {
    if (features.empty() || features.size() != target.size()) return 0.0;
    const size_t dim = features.front().size();
    const size_t d = dim + 1;
    std::vector<std::vector<long double>> a(d, std::vector<long double>(d, 0.0L));
    std::vector<long double> b(d, 0.0L);
    for (size_t i = 0; i < features.size(); ++i) {
        std::vector<long double> x(d, 0.0L);
        for (size_t j = 0; j < std::min(dim, features[i].size()); ++j)
            x[j] = features[i][j];
        x[dim] = 1.0L;
        for (size_t r = 0; r < d; ++r) {
            b[r] += x[r] * target[i];
            for (size_t c = 0; c < d; ++c) a[r][c] += x[r] * x[c];
        }
    }
    for (size_t j = 0; j < dim; ++j) a[j][j] += ridge;
    // Gaussian elimination with partial pivoting.
    for (size_t col = 0; col < d; ++col) {
        size_t pivot = col;
        for (size_t r = col + 1; r < d; ++r)
            if (std::abs(a[r][col]) > std::abs(a[pivot][col])) pivot = r;
        if (std::abs(a[pivot][col]) < 1e-18L) continue;
        std::swap(a[pivot], a[col]);
        std::swap(b[pivot], b[col]);
        const long double div = a[col][col];
        for (size_t c = col; c < d; ++c) a[col][c] /= div;
        b[col] /= div;
        for (size_t r = 0; r < d; ++r) {
            if (r == col) continue;
            const long double factor = a[r][col];
            if (std::abs(factor) < 1e-24L) continue;
            for (size_t c = col; c < d; ++c) a[r][c] -= factor * a[col][c];
            b[r] -= factor * b[col];
        }
    }
    weights.assign(dim, 0.0);
    for (size_t j = 0; j < dim; ++j) weights[j] = double(b[j]);
    bias = double(b[dim]);
    double sq = 0;
    for (size_t i = 0; i < features.size(); ++i) {
        const double err = predict(features[i]) - target[i];
        sq += err * err;
    }
    return std::sqrt(sq / double(features.size()));
}

namespace {
std::vector<double> normalizedVector(const std::vector<double>& raw,
                                     const std::vector<double>& mean,
                                     const std::vector<double>& scale) {
    std::vector<double> out = raw;
    const size_t n = out.size();
    if (!mean.empty() && mean.size() == n) {
        for (size_t i = 0; i < n; ++i) {
            const double s = (i < scale.size() && std::abs(scale[i]) > 1e-12) ? scale[i] : 1.0;
            out[i] = (out[i] - mean[i]) / s;
        }
    }
    return out;
}
double dotLimited(const std::vector<double>& a, const std::vector<double>& b, size_t n) {
    double sum = 0.0;
    const size_t m = std::min(n, std::min(a.size(), b.size()));
    for (size_t i = 0; i < m; ++i) sum += a[i] * b[i];
    return sum;
}
}  // namespace

void HypergraphRanker::predictWithGradients(
    const std::vector<double>& nodeFeatures,
    const std::vector<std::vector<double>>& hyperedgeFeatures,
    double target,
    std::vector<double>& gradNodeWeights,
    std::vector<double>& gradEdgeWeights,
    std::vector<double>& gradAttentionWeights,
    double& gradEdgeBias, double& gradNodeBias,
    double& gradEdgeMix, double& gradOutWeight,
    double& gradOutBias, double& prediction) const {
    const size_t Dn = nodeWeights.size();
    const size_t De = edgeWeights.size();
    gradNodeWeights.assign(Dn, 0.0);
    gradEdgeWeights.assign(De, 0.0);
    gradAttentionWeights.assign(De, 0.0);
    gradEdgeBias = gradNodeBias = gradEdgeMix = gradOutWeight = gradOutBias = 0.0;
    const std::vector<double> x = normalizedVector(nodeFeatures, nodeMean, nodeScale);
    double zp = nodeBias;
    for (size_t i = 0; i < std::min(Dn, x.size()); ++i) zp += nodeWeights[i] * x[i];
    const double z = std::tanh(zp);
    const size_t m = hyperedgeFeatures.size();
    std::vector<std::vector<double>> edgesNorm;
    std::vector<double> alpha(m, m ? 1.0 / double(m) : 0.0);
    std::vector<double> msg(m, 0.0);
    std::vector<double> s(m, 0.0);
    if (m) {
        edgesNorm.reserve(m);
        std::vector<double> logits(m, 0.0);
        double maxLogit = -std::numeric_limits<double>::infinity();
        for (size_t e = 0; e < m; ++e) {
            edgesNorm.push_back(normalizedVector(hyperedgeFeatures[e], edgeMean, edgeScale));
            s[e] = edgeBias + edgeMix * z + dotLimited(edgeWeights, edgesNorm.back(), De);
            msg[e] = std::tanh(s[e]);
            logits[e] = dotLimited(attentionWeights, edgesNorm.back(), De);
            maxLogit = std::max(maxLogit, logits[e]);
        }
        double total = 0.0;
        for (size_t e = 0; e < m; ++e) {
            alpha[e] = std::exp(logits[e] - maxLogit);
            total += alpha[e];
        }
        for (double& a : alpha) a /= std::max(1e-30, total);
    }
    double agg = 0.0;
    for (size_t e = 0; e < m; ++e) agg += alpha[e] * msg[e];
    const double p = z + agg;
    const double u = std::tanh(p);
    const double y = outBias + outWeight * u;
    prediction = y;
    // MSE loss = 0.5 * (y - target)^2.
    const double err = y - target;
    gradOutWeight = err * u;
    gradOutBias = err;
    const double du = err * outWeight;
    const double dp = du * (1.0 - u * u);
    double dzp = dp;
    if (m) {
        double weighted = 0.0;
        for (size_t e = 0; e < m; ++e) weighted += alpha[e] * (dp * msg[e]);
        for (size_t e = 0; e < m; ++e) {
            const double dmsg = dp * alpha[e];
            const double ds = dmsg * (1.0 - msg[e] * msg[e]);
            for (size_t j = 0; j < std::min(De, edgesNorm[e].size()); ++j)
                gradEdgeWeights[j] += ds * edgesNorm[e][j];
            gradEdgeBias += ds;
            gradEdgeMix += ds * z;
            dzp += ds * edgeMix;
            const double dalpha = dp * msg[e];
            const double dlogit = alpha[e] * (dalpha - weighted);
            for (size_t j = 0; j < std::min(De, edgesNorm[e].size()); ++j)
                gradAttentionWeights[j] += dlogit * edgesNorm[e][j];
        }
    }
    const double dz = dzp * (1.0 - z * z);
    for (size_t i = 0; i < std::min(Dn, x.size()); ++i)
        gradNodeWeights[i] += dz * x[i];
    gradNodeBias += dz;
}

double HypergraphRanker::predict(const std::vector<double>& nodeFeatures,
                                 const std::vector<std::vector<double>>& hyperedgeFeatures) const {
    const size_t Dn = nodeWeights.size();
    const size_t De = edgeWeights.size();
    const std::vector<double> x = normalizedVector(nodeFeatures, nodeMean, nodeScale);
    double zp = nodeBias;
    for (size_t i = 0; i < std::min(Dn, x.size()); ++i) zp += nodeWeights[i] * x[i];
    const double z = std::tanh(zp);
    double agg = 0.0;
    if (!hyperedgeFeatures.empty()) {
        const size_t m = hyperedgeFeatures.size();
        std::vector<double> logits(m, 0.0);
        std::vector<double> msg(m, 0.0);
        double maxLogit = -std::numeric_limits<double>::infinity();
        for (size_t e = 0; e < m; ++e) {
            const std::vector<double> en = normalizedVector(hyperedgeFeatures[e], edgeMean, edgeScale);
            const double s = edgeBias + edgeMix * z + dotLimited(edgeWeights, en, De);
            msg[e] = std::tanh(s);
            logits[e] = dotLimited(attentionWeights, en, De);
            maxLogit = std::max(maxLogit, logits[e]);
        }
        double total = 0.0;
        for (double& l : logits) { l = std::exp(l - maxLogit); total += l; }
        for (size_t e = 0; e < m; ++e)
            agg += (logits[e] / std::max(1e-30, total)) * msg[e];
    }
    const double u = std::tanh(z + agg);
    return outBias + outWeight * u;
}

bool HypergraphRanker::save(const std::string& path) const {
    std::ofstream out(path);
    if (!out) return false;
    out << std::setprecision(17);
    out << "hgnn 2\n";
    out << "node " << nodeWeights.size();
    for (double w : nodeWeights) out << ' ' << w;
    out << "\nnode_mean " << nodeMean.size();
    for (double w : nodeMean) out << ' ' << w;
    out << "\nnode_scale " << nodeScale.size();
    for (double w : nodeScale) out << ' ' << w;
    out << "\nedge " << edgeWeights.size();
    for (double w : edgeWeights) out << ' ' << w;
    out << "\nedge_mean " << edgeMean.size();
    for (double w : edgeMean) out << ' ' << w;
    out << "\nedge_scale " << edgeScale.size();
    for (double w : edgeScale) out << ' ' << w;
    out << "\natt " << attentionWeights.size();
    for (double w : attentionWeights) out << ' ' << w;
    out << "\nbias " << edgeBias << ' ' << nodeBias << ' ' << edgeMix;
    out << "\nout " << outWeight << ' ' << outBias << "\n";
    return true;
}

bool HypergraphRanker::load(const std::string& path) {
    std::ifstream in(path);
    if (!in) return false;
    std::string key;
    if (!(in >> key)) return false;
    auto readVec = [&](const char* expected, std::vector<double>& v) -> bool {
        if (!(in >> key) || key != expected) return false;
        size_t n = 0;
        if (!(in >> n)) return false;
        v.assign(n, 0.0);
        for (double& w : v) if (!(in >> w)) return false;
        return true;
    };
    if (key == "hgnn") {
        int version = 0;
        if (!(in >> version) || version < 1) return false;
        if (!readVec("node", nodeWeights)) return false;
        if (!readVec("node_mean", nodeMean)) return false;
        if (!readVec("node_scale", nodeScale)) return false;
        if (!readVec("edge", edgeWeights)) return false;
        if (!readVec("edge_mean", edgeMean)) return false;
        if (!readVec("edge_scale", edgeScale)) return false;
        if (!readVec("att", attentionWeights)) return false;
        if (!(in >> key) || key != "bias") return false;
        if (!(in >> edgeBias >> nodeBias >> edgeMix)) return false;
        if (!(in >> key) || key != "out" || !(in >> outWeight >> outBias)) return false;
        if (attentionWeights.size() != edgeWeights.size())
            attentionWeights.resize(edgeWeights.size(), 0.0);
        return true;
    }
    // Legacy v1 format: node ... edge ... bias ... out ...
    // Re-read the first key as a weight vector line without a leading type.
    auto readVecAfterKey = [&](const char* expected, std::vector<double>& v) -> bool {
        // For the first key we have already consumed it; for subsequent keys
        // read a new token.
        if (key != expected) {
            if (!(in >> key) || key != expected) return false;
        }
        size_t n = 0;
        if (!(in >> n)) return false;
        v.assign(n, 0.0);
        for (double& w : v) if (!(in >> w)) return false;
        return true;
    };
    if (!readVecAfterKey("node", nodeWeights)) return false;
    if (!readVecAfterKey("edge", edgeWeights)) return false;
    if (!(in >> key) || key != "bias" || !(in >> edgeBias)) return false;
    if (!(in >> key) || key != "out" || !(in >> outWeight >> outBias)) return false;
    nodeBias = 0.0;
    edgeMix = 0.0;
    attentionWeights.assign(edgeWeights.size(), 0.0);
    nodeMean.clear(); nodeScale.clear(); edgeMean.clear(); edgeScale.clear();
    return true;
}

double HypergraphRanker::fit(
    const std::vector<std::vector<double>>& nodeFeatures,
    const std::vector<std::vector<std::vector<double>>>& hyperedgeFeatures,
    const std::vector<double>& targets,
    int epochs, double learningRate, double l2, int batchSize, unsigned seed) {
    const size_t N = nodeFeatures.size();
    if (N == 0 || N != targets.size() || N != hyperedgeFeatures.size()) return 0.0;
    size_t Dn = 0, De = 0;
    for (const auto& x : nodeFeatures) Dn = std::max(Dn, x.size());
    for (const auto& es : hyperedgeFeatures)
        for (const auto& e : es) De = std::max(De, e.size());
    if (Dn == 0) return 0.0;
    if (De == 0) De = 1;
    // Standardization statistics from training data only.
    nodeMean.assign(Dn, 0.0);
    nodeScale.assign(Dn, 1.0);
    edgeMean.assign(De, 0.0);
    edgeScale.assign(De, 1.0);
    for (const auto& x : nodeFeatures)
        for (size_t j = 0; j < std::min(Dn, x.size()); ++j) nodeMean[j] += x[j];
    for (double& m : nodeMean) m /= double(N);
    for (const auto& x : nodeFeatures)
        for (size_t j = 0; j < std::min(Dn, x.size()); ++j) {
            const double d = x[j] - nodeMean[j];
            nodeScale[j] += d * d;
        }
    for (double& s : nodeScale) s = std::sqrt(std::max(1e-12, s / double(N)));
    size_t edgeCount = 0;
    for (const auto& es : hyperedgeFeatures) {
        for (const auto& e : es) {
            ++edgeCount;
            for (size_t j = 0; j < std::min(De, e.size()); ++j) edgeMean[j] += e[j];
        }
    }
    if (edgeCount) {
        for (double& m : edgeMean) m /= double(edgeCount);
        for (const auto& es : hyperedgeFeatures)
            for (const auto& e : es)
                for (size_t j = 0; j < std::min(De, e.size()); ++j) {
                    const double d = e[j] - edgeMean[j];
                    edgeScale[j] += d * d;
                }
        for (double& s : edgeScale) s = std::sqrt(std::max(1e-12, s / double(edgeCount)));
    } else {
        edgeMean.assign(De, 0.0);
        edgeScale.assign(De, 1.0);
    }
    nodeWeights.assign(Dn, 0.0);
    edgeWeights.assign(De, 0.0);
    attentionWeights.assign(De, 0.0);
    nodeBias = 0.0;
    edgeBias = 0.0;
    edgeMix = 0.0;
    // Small deterministic initialization breaks symmetry without randomness
    // depending on platform RNG implementations.
    uint64_t state = uint64_t(seed ? seed : 1u);
    auto nextRand = [&]() {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        return double((state >> 11) & 0xFFFFFF) / double(0x1000000) - 0.5;
    };
    for (double& w : nodeWeights) w = 0.02 * nextRand();
    for (double& w : edgeWeights) w = 0.02 * nextRand();
    for (double& w : attentionWeights) w = 0.01 * nextRand();
    outWeight = 1.0;
    outBias = 0.0;
    // Adam state.
    auto makeZero = [](const std::vector<double>& v) { return std::vector<double>(v.size(), 0.0); };
    std::vector<double> mNodeW = makeZero(nodeWeights), vNodeW = makeZero(nodeWeights);
    std::vector<double> mEdgeW = makeZero(edgeWeights), vEdgeW = makeZero(edgeWeights);
    std::vector<double> mAttW = makeZero(attentionWeights), vAttW = makeZero(attentionWeights);
    double mEdgeB = 0, vEdgeB = 0, mNodeB = 0, vNodeB = 0, mEdgeMix = 0, vEdgeMix = 0;
    double mOutW = 0, vOutW = 0, mOutB = 0, vOutB = 0;
    const double beta1 = 0.9, beta2 = 0.999, epsAdam = 1e-8;
    uint64_t adamStep = 0;
    auto adam = [&](double grad, double& param, double& m, double& v, double lr,
                    size_t index, bool decay) {
        if (decay) grad += l2 * param;
        m = beta1 * m + (1.0 - beta1) * grad;
        v = beta2 * v + (1.0 - beta2) * grad * grad;
        const double mHat = m / (1.0 - std::pow(beta1, double(adamStep)));
        const double vHat = v / (1.0 - std::pow(beta2, double(adamStep)));
        param -= lr * mHat / (std::sqrt(vHat) + epsAdam);
        (void)index;
    };
    std::vector<size_t> order(N);
    for (size_t i = 0; i < N; ++i) order[i] = i;
    const int bs = std::max(1, batchSize);
    for (int epoch = 0; epoch < epochs; ++epoch) {
        // Fisher-Yates deterministic shuffle.
        for (size_t i = N; i > 1; --i) {
            state ^= state << 13; state ^= state >> 7; state ^= state << 17;
            const size_t j = size_t(state % i);
            std::swap(order[i - 1], order[j]);
        }
        for (size_t begin = 0; begin < N; begin += size_t(bs)) {
            const size_t end = std::min(N, begin + size_t(bs));
            const double invBatch = 1.0 / double(end - begin);
            std::vector<double> gNodeW(Dn, 0.0), gEdgeW(De, 0.0), gAttW(De, 0.0);
            double gEdgeB = 0, gNodeB = 0, gEdgeMix = 0, gOutW = 0, gOutB = 0;
            for (size_t k = begin; k < end; ++k) {
                const size_t idx = order[k];
                std::vector<double> oneNodeW, oneEdgeW, oneAttW;
                double oneEdgeB = 0, oneNodeB = 0, oneEdgeMix = 0, oneOutW = 0, oneOutB = 0, pred = 0;
                predictWithGradients(nodeFeatures[idx], hyperedgeFeatures[idx],
                                     targets[idx], oneNodeW, oneEdgeW, oneAttW,
                                     oneEdgeB, oneNodeB, oneEdgeMix, oneOutW, oneOutB, pred);
                for (size_t j = 0; j < Dn; ++j) gNodeW[j] += oneNodeW[j] * invBatch;
                for (size_t j = 0; j < De; ++j) { gEdgeW[j] += oneEdgeW[j] * invBatch; gAttW[j] += oneAttW[j] * invBatch; }
                gEdgeB += oneEdgeB * invBatch; gNodeB += oneNodeB * invBatch;
                gEdgeMix += oneEdgeMix * invBatch;
                gOutW += oneOutW * invBatch; gOutB += oneOutB * invBatch;
            }
            ++adamStep;
            for (size_t j = 0; j < Dn; ++j)
                adam(gNodeW[j], nodeWeights[j], mNodeW[j], vNodeW[j], learningRate, j, true);
            for (size_t j = 0; j < De; ++j) {
                adam(gEdgeW[j], edgeWeights[j], mEdgeW[j], vEdgeW[j], learningRate, j, true);
                adam(gAttW[j], attentionWeights[j], mAttW[j], vAttW[j], learningRate, j, true);
            }
            adam(gEdgeB, edgeBias, mEdgeB, vEdgeB, learningRate, 0, false);
            adam(gNodeB, nodeBias, mNodeB, vNodeB, learningRate, 0, false);
            adam(gEdgeMix, edgeMix, mEdgeMix, vEdgeMix, learningRate, 0, false);
            adam(gOutW, outWeight, mOutW, vOutW, learningRate, 0, false);
            adam(gOutB, outBias, mOutB, vOutB, learningRate, 0, false);
        }
        // Mild decay of the learning rate across epochs keeps late steps stable.
        learningRate *= 0.995;
    }
    double sq = 0.0;
    for (size_t i = 0; i < N; ++i) {
        const double err = predict(nodeFeatures[i], hyperedgeFeatures[i]) - targets[i];
        sq += err * err;
    }
    return std::sqrt(sq / double(N));
}

}  // namespace coroute
}  // namespace native3d

// F2F-CoRoute mathematical correctness tests:
//  - high-order HBT synergy instance (section 8.2)
//  - GF(2) compatibility rank and representative-set compression (8.3)
//  - multi-network joint assignment and atomic swap examples (8.4)
//  - Lagrangian dual bound and safe candidate pruning on random pools (8.5)
#include "native/CorouteMath.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <random>
#include <vector>

using namespace native3d::coroute;

namespace {
int failures = 0;
void check(bool ok, const std::string& message) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << message << std::endl;
    }
}
double elapsedSeconds(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
}  // namespace

int main() {
    const auto started = std::chrono::steady_clock::now();

    // ------------------------------------------------------------------
    // 8.2 High-order HBT synergy: A,B,C on top; bottom hub X; segments 4,
    // HBT cost 1.  Forced-S costs: k=0 -> 18, k=1 -> 23, k=2 -> 19,
    // k=3 -> 15.
    // ------------------------------------------------------------------
    std::vector<double> C(8, 0.0);
    for (unsigned mask = 0; mask < 8; ++mask) {
        const int k = __builtin_popcount(mask);
        if (k == 0) C[mask] = 18.0;
        else if (k == 1) C[mask] = 23.0;
        else if (k == 2) C[mask] = 19.0;
        else C[mask] = 15.0;
    }
    const double Y3 = highOrderSynergy(C, 3, 0, 7);
    check(std::abs(Y3 - 18.0) < 1e-9, "high-order Y({A,B,C}|empty) = 18");
    const auto found = bestHighOrderSynergy(C, 3, 2, 4);
    check(found.found && found.base == 0 && found.added == 7 &&
          std::abs(found.addedCost - 15.0) < 1e-9,
          "three-HBT joint move found despite non-improving singles/pairs");
    // Uniform HBT weight scan: cost(0)=18, cost(2)=9+2*(4+w), cost(3)=12+3*(4+w).
    bool pairEverOptimal = false;
    for (int i = 0; i <= 2000; ++i) {
        const double w = i * 0.01;
        const double c0 = 18.0;
        const double c2 = 9.0 + 2.0 * (4.0 + w);
        const double c3 = 3.0 * (4.0 + w);
        if (c2 < c0 - 1e-9 && c2 < c3 - 1e-9) pairEverOptimal = true;
    }
    check(!pairEverOptimal, "uniform HBT weight scan cannot make two-HBT optimal");
    const double w0pair = 9.0 + 2.0 * 4.0;
    check(w0pair < 18.0, "with third site restricted and HBT price 0, two-HBT is optimal");

    // ------------------------------------------------------------------
    // 8.3 GF(2) compatibility matrix rank and compression correctness.
    // ------------------------------------------------------------------
    std::mt19937 rng(20261226u);
    std::uniform_real_distribution<double> udist(0.0, 10.0);
    for (int k = 1; k <= 8; ++k) {
        const auto parts = allPartitions(k);
        const auto matrix = compatibilityMatrix(k);
        const size_t n = parts.size();
        check(matrix.size() == n && (!n || matrix[0].size() == n), "matrix dimensions k=" + std::to_string(k));
        std::vector<BitVector> rows;
        rows.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            BitVector row((n + 63) / 64, 0);
            for (size_t j = 0; j < n; ++j) if (matrix[i][j]) bitSet(row, j);
            rows.push_back(std::move(row));
        }
        const size_t rank = gf2Rank(rows);
        const size_t expectedRank = size_t(1) << (k - 1);
        check(rank == expectedRank, "GF(2) compatibility rank k=" + std::to_string(k) +
              " got=" + std::to_string(rank) + " expected=" + std::to_string(expectedRank));
        if (k <= 6) {
            for (int trial = 0; trial < 6; ++trial) {
                std::vector<double> topCost(n), bottomCost(n);
                for (size_t i = 0; i < n; ++i) { topCost[i] = udist(rng); bottomCost[i] = udist(rng); }
                std::vector<int> ids(n);
                for (size_t i = 0; i < n; ++i) ids[i] = int(i);
                const auto topRed = compressByRank(k, parts, topCost, ids);
                const auto bottomRed = compressByRank(k, parts, bottomCost, ids);
                std::vector<Partition> topP, bottomP;
                std::vector<double> topC, bottomC;
                for (int idx : topRed.kept) { topP.push_back(parts[size_t(idx)]); topC.push_back(topCost[size_t(idx)]); }
                for (int idx : bottomRed.kept) { bottomP.push_back(parts[size_t(idx)]); bottomC.push_back(bottomCost[size_t(idx)]); }
                const double exact = compatibilityMinCost(k, parts, topCost, parts, bottomCost);
                const double reduced = compatibilityMinCost(k, topP, topC, bottomP, bottomC);
                check(std::abs(exact - reduced) < 1e-9, "rank compression preserves min compatible cost k=" + std::to_string(k));
                check(int(topRed.kept.size()) <= int(expectedRank), "top representative count <= rank");
                check(int(bottomRed.kept.size()) <= int(expectedRank), "bottom representative count <= rank");
            }
        } else {
            // Verify the representative encoding rank equals the matrix rank
            // without a full O(Bell(k)^2) min-cost scan, and run compression
            // on random weighted states.
            std::vector<BitVector> rrows;
            rrows.reserve(n);
            for (const auto& p : parts) rrows.push_back(representativeVector(k, p));
            // Add artificial identity rows to rank R itself (R has 2^(k-1)
            // columns and full column rank).
            const size_t rrank = gf2Rank(rrows);
            check(rrank == expectedRank, "R encoding rank k=" + std::to_string(k));
            std::vector<double> costs(n);
            for (size_t i = 0; i < n; ++i) costs[i] = udist(rng);
            std::vector<int> ids(n);
            for (size_t i = 0; i < n; ++i) ids[i] = int(i);
            const auto reduced = compressByRank(k, parts, costs, ids);
            check(int(reduced.kept.size()) == int(expectedRank),
                  "compressed state count == rank k=" + std::to_string(k));
            check(reduced.dropped + reduced.kept.size() == parts.size(), "compression bookkeeping");
            // Minimum compatible cost preservation on the full partition set
            // for k=7/8, using the precomputed compatibility matrix (avoids
            // re-running the union-find oracle on Bell(k)^2 pairs).
            if (k >= 7) {
                std::vector<double> topCost(n), bottomCost(n);
                for (size_t i = 0; i < n; ++i) {
                    topCost[i] = udist(rng);
                    bottomCost[i] = udist(rng);
                }
                const auto topRed = compressByRank(k, parts, topCost, ids);
                const auto bottomRed = compressByRank(k, parts, bottomCost, ids);
                std::vector<Partition> topP, bottomP;
                std::vector<double> topC, bottomC;
                for (int idx : topRed.kept) { topP.push_back(parts[size_t(idx)]); topC.push_back(topCost[size_t(idx)]); }
                for (int idx : bottomRed.kept) { bottomP.push_back(parts[size_t(idx)]); bottomC.push_back(bottomCost[size_t(idx)]); }
                double exactMin = std::numeric_limits<double>::infinity();
                for (size_t i = 0; i < n; ++i)
                    for (size_t j = 0; j < n; ++j)
                        if (matrix[i][j]) exactMin = std::min(exactMin, topCost[i] + bottomCost[j]);
                const double reducedMin = compatibilityMinCost(k, topP, topC, bottomP, bottomC);
                check(std::isfinite(exactMin) && std::abs(exactMin - reducedMin) < 1e-9,
                      "rank compression preserves full min compatible cost k=" + std::to_string(k) +
                      " exact=" + std::to_string(exactMin) + " reduced=" + std::to_string(reducedMin));
            }
        }
    }

    // ------------------------------------------------------------------
    // 8.4 Multi-network joint assignment:
    // net1 local 18 / B 15; net2 B 5 / D 9 -> optimal 23 with B for net2.
    // ------------------------------------------------------------------
    auto makeCand = [](int id, double cost, std::initializer_list<std::pair<uint64_t,double>> d) {
        AssignmentCandidate c; c.id = id; c.cost = cost;
        for (const auto& item : d) c.demand.push_back(item);
        return c;
    };
    AssignmentNet n1; n1.id = 1;
    n1.candidates.push_back(makeCand(0, 18.0, {}));
    n1.candidates.push_back(makeCand(1, 15.0, {{1, 1.0}}));  // resource 1 = site B
    AssignmentNet n2; n2.id = 2;
    n2.candidates.push_back(makeCand(0, 5.0, {{1, 1.0}}));
    n2.candidates.push_back(makeCand(1, 9.0, {{2, 1.0}}));   // resource 2 = site D
    CapacityMap cap{{1, 1.0}, {2, 1.0}};
    auto r = solveAssignmentExact({n1, n2}, cap, 1000);
    check(r.feasible && std::abs(r.objective - 23.0) < 1e-9 &&
          r.chosen[0] == 0 && r.chosen[1] == 0, "assignment optimum 23, B to net2");
    n2.candidates[1].cost = 7.0;
    r = solveAssignmentExact({n1, n2}, cap, 1000);
    check(r.feasible && std::abs(r.objective - 22.0) < 1e-9 &&
          r.chosen[0] == 1 && r.chosen[1] == 1, "assignment optimum 22, B to net1");

    // Two occupied HBT sites require a simultaneous exchange: net1 initially
    // owns B (20) and prefers A (18); net2 owns A (20) and prefers B (18).
    AssignmentNet s1; s1.id = 3;
    s1.candidates.push_back(makeCand(0, 20.0, {{1, 1.0}}));  // B
    s1.candidates.push_back(makeCand(1, 18.0, {{2, 1.0}}));  // A
    AssignmentNet s2; s2.id = 4;
    s2.candidates.push_back(makeCand(0, 20.0, {{2, 1.0}}));  // A
    s2.candidates.push_back(makeCand(1, 18.0, {{1, 1.0}}));  // B
    r = solveAssignmentExact({s1, s2}, cap, 1000);
    check(r.feasible && std::abs(r.objective - 36.0) < 1e-9 &&
          r.chosen[0] == 1 && r.chosen[1] == 1, "two-site simultaneous exchange optimum 36");
    // Lagrangian with a feasible upper bound of 40 must keep the swap and
    // never prune a candidate of the optimal solution.
    const auto lag = solveAssignmentLagrangian({s1, s2}, cap, 40.0, 40, 0.25, true);
    check(lag.feasible && std::abs(lag.objective - 36.0) < 1e-9 &&
          lag.dualLowerBound <= 36.0 + 1e-6, "Lagrangian preserves swap optimum and valid bound");

    // Near-equal floating boundary: costs differ by ~1e-9 and a demand sum
    // sits exactly at capacity + 1e-7 (outside the solver's 1e-9 slack); the
    // capacity-feasible candidate must win and safe pruning must not drop it.
    {
        AssignmentNet f1; f1.id = 10;
        f1.candidates.push_back(makeCand(0, 10.000000001, {{5, 1.0}}));
        f1.candidates.push_back(makeCand(1, 10.000000000, {{5, 1.0 + 1e-7}}));
        AssignmentNet f2; f2.id = 11;
        f2.candidates.push_back(makeCand(0, 5.0, {{6, 0.5}}));
        CapacityMap nearCap{{5, 1.0}, {6, 0.5 + 1e-7}};
        const auto nearR = solveAssignmentExact({f1, f2}, nearCap, 1000);
        check(nearR.feasible && nearR.chosen[0] == 0 && nearR.chosen[1] == 0 &&
              std::abs(nearR.objective - 15.000000001) < 1e-7,
              "near-equal cost/capacity boundary picks feasible exact candidate");
        std::vector<double> lamNear(2, 0.0);
        const auto prNear = safePrune({f1, f2}, nearCap, lamNear,
                                      nearR.objective + 0.0, 1e-9);
        check(prNear.active[0][0] == 1 && prNear.active[1][0] == 1,
              "near-equal floating boundary pruning keeps exact optimum");
        const auto dualNear = evaluateDual({f1, f2}, nearCap, lamNear);
        check(dualNear.lowerBound <= nearR.objective + 1e-7,
              "near-equal boundary dual lower bound valid");
    }

    // ------------------------------------------------------------------
    // 8.5 Safe pruning: 250 random candidate pools, 3 nets x 4 candidates;
    // exact enumeration of 64 combinations vs Lagrangian/safe pruning.
    // ------------------------------------------------------------------
    size_t pools = 260, roundedPruned = 0, noUpperPruned = 0;
    for (size_t caseNo = 0; caseNo < pools; ++caseNo) {
        const int nets = 3, cands = 4, resources = 3;
        std::vector<AssignmentNet> netsVec;
        // Pick a random "current" feasible combination and derive capacities
        // that admit it with a random slack, so every instance is feasible.
        std::vector<int> baseChoice(nets, 0);
        std::vector<std::vector<std::vector<double>>> demand(
            nets, std::vector<std::vector<double>>(cands, std::vector<double>(resources, 0.0)));
        std::vector<AssignmentNet> tmp;
        for (int i = 0; i < nets; ++i) {
            AssignmentNet net; net.id = i;
            baseChoice[i] = int(rng() % cands);
            for (int t = 0; t < cands; ++t) {
                AssignmentCandidate cand; cand.id = t; cand.cost = udist(rng);
                for (int r = 0; r < resources; ++r) {
                    const double d = (rng() % 3 == 0) ? 0.0 : double(rng() % 3);
                    demand[size_t(i)][size_t(t)][size_t(r)] = d;
                    if (d > 0) cand.demand.emplace_back(uint64_t(r + 1), d);
                }
                net.candidates.push_back(std::move(cand));
            }
            tmp.push_back(std::move(net));
        }
        CapacityMap capacity;
        for (int r = 0; r < resources; ++r) {
            double sum = 0;
            for (int i = 0; i < nets; ++i) sum += demand[size_t(i)][size_t(baseChoice[i])][size_t(r)];
            capacity[uint64_t(r + 1)] = sum + double(rng() % 2);
        }
        const auto exact = solveAssignmentExact(tmp, capacity, 1000);
        check(exact.feasible, "random pool feasible");
        if (!exact.feasible) continue;
        // Random nonnegative dual prices; every dual value is a lower bound.
        std::vector<double> lambda(static_cast<size_t>(resources), 0.0);
        for (double& x : lambda) x = udist(rng) * 0.5;
        const auto dual = evaluateDual(tmp, capacity, lambda);
        check(dual.lowerBound <= exact.objective + 1e-7, "Lagrangian lower bound <= exact optimum");
        // Safe pruning with the exact optimum as a known feasible upper bound.
        const auto pr = safePrune(tmp, capacity, lambda, exact.objective, 1e-7);
        for (int i = 0; i < nets; ++i) {
            const int chosen = exact.chosen[size_t(i)];
            check(chosen >= 0 && pr.active[size_t(i)][size_t(chosen)] == 1,
                  "safe pruning keeps an exact optimal candidate");
        }
        roundedPruned += pr.candidatesPruned;
        // No feasible upper bound => must not prune anything.
        const auto prNone = safePrune(tmp, capacity, lambda,
                                      std::numeric_limits<double>::infinity(), 1e-7);
        for (const auto& row : prNone.active)
            for (auto a : row) if (!a) ++noUpperPruned;
        // Dynamic prices: change lambda sign pattern slightly and verify the
        // optimum remains protected by a valid bound.
        std::vector<double> lambda2 = lambda;
        for (double& x : lambda2) x = std::max(0.0, x + 0.25 * (udist(rng) - 5.0));
        const auto pr2 = safePrune(tmp, capacity, lambda2, exact.objective, 1e-7);
        for (int i = 0; i < nets; ++i) {
            const int chosen = exact.chosen[size_t(i)];
            check(chosen >= 0 && pr2.active[size_t(i)][size_t(chosen)] == 1,
                  "pruning safe after dynamic price change");
        }
        // Candidate pool update: append a low-cost candidate for net 0; the
        // old optimum is no longer necessarily optimal, but pruning must not
        // throw away the new candidate either.
        AssignmentNet updated = tmp[0];
        AssignmentCandidate extra; extra.id = 99; extra.cost = -1.0;
        extra.demand.push_back({uint64_t(1), 0.0});
        updated.candidates.push_back(extra);
        std::vector<AssignmentNet> updatedNets{updated, tmp[1], tmp[2]};
        const auto exact2 = solveAssignmentExact(updatedNets, capacity, 1000);
        if (exact2.feasible) {
            const auto pr3 = safePrune(updatedNets, capacity, lambda, exact2.objective, 1e-7);
            check(pr3.active[0][size_t(exact2.chosen[0])] == 1,
                  "pruning safe after candidate pool update");
        }
    }
    check(noUpperPruned == 0, "safe pruning disabled when no finite upper bound");
    check(roundedPruned > 0, "safe pruning actually prunes on random pools");

    // Exercise the Lagrangian solver on random pools with known upper bounds.
    for (int trial = 0; trial < 60; ++trial) {
        const int nets = 3, cands = 4, resources = 2;
        std::vector<AssignmentNet> netsVec;
        for (int i = 0; i < nets; ++i) {
            AssignmentNet net; net.id = i;
            for (int t = 0; t < cands; ++t) {
                AssignmentCandidate cand; cand.id = t; cand.cost = udist(rng);
                for (int r = 0; r < resources; ++r)
                    if (rng() % 2) cand.demand.emplace_back(uint64_t(r + 1), 1.0);
                net.candidates.push_back(std::move(cand));
            }
            netsVec.push_back(std::move(net));
        }
        CapacityMap capacity{{1, 2.0}, {2, 2.0}};
        const auto exact = solveAssignmentExact(netsVec, capacity, 1000);
        if (!exact.feasible) continue;
        // Supply a loose feasible upper bound (max candidate sum) and verify
        // the Lagrangian solver returns a feasible solution no worse and a
        // valid dual lower bound.
        double loose = 0;
        for (const auto& net : netsVec) {
            double mx = 0;
            for (const auto& c : net.candidates) mx = std::max(mx, c.cost);
            loose += mx;
        }
        const auto lag = solveAssignmentLagrangian(netsVec, capacity, loose, 40, 0.25, true);
        check(lag.feasible && lag.objective <= loose + 1e-7,
              "Lagrangian solver returns feasible solution under known upper bound");
        if (lag.feasible) {
            check(lag.objective >= exact.objective - 1e-7,
                  "Lagrangian feasible objective >= exact optimum");
            check(lag.dualLowerBound <= exact.objective + 1e-6,
                  "reported Lagrangian lower bound <= exact optimum");
        }
    }

    // ------------------------------------------------------------------
    // HGNN: analytic gradient sanity, training convergence, save/load.
    // ------------------------------------------------------------------
    {
        HypergraphRanker m;
        m.nodeWeights = {0.11, -0.23, 0.07, 0.31};
        m.edgeWeights = {0.17, -0.09, 0.25};
        m.attentionWeights = {0.05, 0.13, -0.07};
        m.nodeMean.clear(); m.nodeScale.clear();
        m.edgeMean.clear(); m.edgeScale.clear();
        m.nodeBias = -0.04; m.edgeBias = 0.06; m.edgeMix = 0.37;
        m.outWeight = 0.83; m.outBias = 0.12;
        const std::vector<double> x{0.4, -0.5, 0.2, 0.8};
        const std::vector<std::vector<double>> es{{0.3, -0.2, 0.7}, {-0.4, 0.6, 0.1}, {0.2, 0.5, -0.3}};
        const double target = 0.25;
        std::vector<double> gNode, gEdge, gAtt;
        double gEdgeB = 0, gNodeB = 0, gEdgeMix = 0, gOutW = 0, gOutB = 0, pred = 0;
        m.predictWithGradients(x, es, target, gNode, gEdge, gAtt,
                               gEdgeB, gNodeB, gEdgeMix, gOutW, gOutB, pred);
        const double eps = 1e-6;
        auto lossOf = [&](const HypergraphRanker& r) {
            const double d = r.predict(x, es) - target;
            return 0.5 * d * d;
        };
        auto numericGrad = [&](HypergraphRanker r, double HypergraphRanker::*member, size_t idx) {
            const double old = r.*member;  // placeholder, handled below via switch
            (void)old; (void)idx;
            return 0.0;
        };
        (void)numericGrad;
        double maxRelErr = 0.0;
        auto checkParam = [&](double analytic, HypergraphRanker plus, HypergraphRanker minus) {
            const double numeric = (lossOf(plus) - lossOf(minus)) / (2.0 * eps);
            const double denom = std::max(1.0, std::max(std::abs(analytic), std::abs(numeric)));
            const double rel = std::abs(analytic - numeric) / denom;
            maxRelErr = std::max(maxRelErr, rel);
            check(rel < 2e-5, "HGNN analytic gradient matches finite difference");
        };
        for (size_t i = 0; i < m.nodeWeights.size(); ++i) {
            auto plus = m; auto minus = m;
            plus.nodeWeights[i] += eps; minus.nodeWeights[i] -= eps;
            checkParam(gNode[i], plus, minus);
        }
        for (size_t i = 0; i < m.edgeWeights.size(); ++i) {
            auto plus = m; auto minus = m;
            plus.edgeWeights[i] += eps; minus.edgeWeights[i] -= eps;
            checkParam(gEdge[i], plus, minus);
            plus = m; minus = m;
            plus.attentionWeights[i] += eps; minus.attentionWeights[i] -= eps;
            checkParam(gAtt[i], plus, minus);
        }
        {
            auto plus = m; auto minus = m;
            plus.edgeBias += eps; minus.edgeBias -= eps;
            checkParam(gEdgeB, plus, minus);
            plus = m; minus = m;
            plus.nodeBias += eps; minus.nodeBias -= eps;
            checkParam(gNodeB, plus, minus);
            plus = m; minus = m;
            plus.edgeMix += eps; minus.edgeMix -= eps;
            checkParam(gEdgeMix, plus, minus);
            plus = m; minus = m;
            plus.outWeight += eps; minus.outWeight -= eps;
            checkParam(gOutW, plus, minus);
            plus = m; minus = m;
            plus.outBias += eps; minus.outBias -= eps;
            checkParam(gOutB, plus, minus);
        }
        // Train a fresh HGNN on a deterministic nonlinear dataset.
        std::vector<std::vector<double>> trainX;
        std::vector<std::vector<std::vector<double>>> trainH;
        std::vector<double> trainY;
        for (int i = 0; i < 48; ++i) {
            const double a = std::sin(0.37 * i + 0.2);
            const double b = std::cos(0.51 * i - 0.4);
            const double c = std::sin(0.19 * i + 1.1);
            const double d = std::cos(0.23 * i + 0.7);
            trainX.push_back({a, b, c, d});
            const double e0 = 0.5 * std::sin(0.29 * i);
            const double e1 = 0.4 * std::cos(0.43 * i);
            const double e2 = 0.3 * std::sin(0.61 * i + 0.5);
            trainH.push_back({{e0, b, 0.2}, {e1, c, -0.1}, {e2, a, 0.4}});
            trainY.push_back(2.0 * a - 1.5 * b + 0.8 * e0 + 0.5 * c * d);
        }
        HypergraphRanker trained;
        const double trainRmse = trained.fit(trainX, trainH, trainY, 180, 0.03, 1e-4, 16);
        check(trainRmse < 0.35, "HGNN fit reduces training RMSE on nonlinear data (got " +
              std::to_string(trainRmse) + ")");
        const std::string path = "/tmp/coroute_math_hgnn_model.txt";
        check(trained.save(path), "HGNN save model");
        HypergraphRanker loaded;
        check(loaded.load(path), "HGNN load model");
        double maxDiff = 0.0;
        for (size_t i = 0; i < trainX.size(); ++i)
            maxDiff = std::max(maxDiff, std::abs(trained.predict(trainX[i], trainH[i]) -
                                                  loaded.predict(trainX[i], trainH[i])));
        check(maxDiff < 1e-10, "HGNN save/load predictions identical");
        std::remove(path.c_str());
        (void)maxRelErr;
    }

    std::cout << "{\"status\":\"" << (failures ? "FAILED" : "PASSED")
              << "\",\"failures\":" << failures
              << ",\"seconds\":" << elapsedSeconds(started)
              << ",\"pruned_random_candidates\":" << roundedPruned
              << ",\"pools\":" << pools << "}" << std::endl;
    return failures ? 1 : 0;
}

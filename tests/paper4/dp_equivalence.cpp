// Independent numerical equivalence and backtracking tests for the unified
// Die-Layer-HBT recurrence: Naive-DP, Interval-DP and BS-JDP must solve the
// same finite additive proxy problem.
#include "native/UnifiedLayerDP.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using native3d::jdag::Choice;
using native3d::jdag::Problem;
using native3d::jdag::Result;
using native3d::jdag::Solver;
using native3d::jdag::infinity;

namespace {

constexpr double EPS = 1e-9;

bool close(double a, double b) {
    if (!std::isfinite(a) || !std::isfinite(b)) return a == b;
    return std::abs(a - b) <= EPS * std::max({1.0, std::abs(a), std::abs(b)});
}

std::string keyOf(const Choice& choice) {
    std::string text = std::to_string(choice.cost);
    for (int layer : choice.layers) text += "," + std::to_string(layer);
    return text;
}

std::vector<int> layersOf(const Result& result, int k) {
    const int m = result.streams;
    if (result.attachment.size() == size_t(result.layers) * size_t(m)) {
        std::vector<int> layers(m);
        for (int i = 0; i < m; ++i)
            layers[i] = result.attachment[size_t(k) * m + i];
        return layers;
    }
    return result.exposed[k].layers;
}

bool compareResults(const Problem& problem, const Result& reference,
                    const Result& candidate, const std::string& name,
                    std::string& failure) {
    for (int k = 0; k < problem.layers(); ++k) {
        const auto& a = reference.exposed[k];
        const auto& b = candidate.exposed[k];
        if (!close(a.cost, b.cost)) {
            failure = name + " cost mismatch at k=" + std::to_string(k) +
                      " reference=" + std::to_string(a.cost) +
                      " candidate=" + std::to_string(b.cost);
            return false;
        }
        if (std::isfinite(b.cost)) {
            Choice traced = b;
            traced.layers = layersOf(candidate, k);
            const double check = native3d::jdag::evaluateChoice(problem, k, traced);
            if (!close(check, b.cost)) {
                failure = name + " backtrack mismatch at k=" + std::to_string(k) +
                          " traced=" + std::to_string(check) +
                          " stored=" + std::to_string(b.cost);
                return false;
            }
            for (int q : traced.layers) {
                if (q < 0 || q >= problem.layers()) {
                    failure = name + " invalid attachment layer";
                    return false;
                }
            }
        }
    }
    return true;
}

Problem randomProblem(std::mt19937& rng, int K, int m, double infProbability,
                      bool allowInfiniteVertical, bool forcePortalLayer) {
    std::uniform_int_distribution<int> bottomDist(1, K - 1);
    std::uniform_real_distribution<double> value(0.0, 8.0);
    std::uniform_real_distribution<double> probability(0.0, 1.0);
    Problem p;
    p.bottomLayers = K > 1 ? bottomDist(rng) : 0;
    p.topLayers = K - p.bottomLayers;
    p.layerValid.assign(K, 1);
    for (int k = 0; k < K; ++k)
        if (probability(rng) < 0.08) p.layerValid[k] = 0;
    p.vertical.assign(K - 1, infinity);
    for (int k = 0; k < K - 1; ++k) {
        if (probability(rng) >= infProbability)
            p.vertical[k] = value(rng);
        if (allowInfiniteVertical && probability(rng) < 0.12) p.vertical[k] = infinity;
    }
    if (forcePortalLayer && p.bottomLayers > 0) p.vertical[p.bottomLayers - 1] = value(rng);
    p.attach.assign(m, std::vector<double>(K, infinity));
    for (int i = 0; i < m; ++i) {
        bool any = false;
        for (int k = 0; k < K; ++k) {
            if (!p.layerValid[k]) continue;
            if (probability(rng) >= infProbability) {
                p.attach[i][k] = value(rng);
                any = true;
            }
        }
        if (!any && K > 0) p.attach[i][0] = 0;
    }
    return p;
}

void manualCase(int K, int bottom, int m, bool portal, Problem& p) {
    p.bottomLayers = bottom;
    p.topLayers = K - bottom;
    p.layerValid.assign(K, 1);
    p.vertical.assign(K - 1, 1.0);
    if (!portal) p.vertical[bottom - 1] = infinity;
    p.attach.assign(m, std::vector<double>(K, 1.0));
    for (int i = 0; i < m; ++i)
        for (int k = 0; k < K; ++k)
            p.attach[i][k] = std::abs(k - (i % K)) * 0.5;
}

}  // namespace

int main() {
    std::mt19937 rng(20261204u);
    std::uint64_t intervalCases = 0, naiveCases = 0, failures = 0;
    std::string failure;

    // 5000 randomized Interval-DP vs BS-JDP cases, including legal and illegal
    // bonding interfaces, zero costs, INF states, and multiple output layers.
    for (int iteration = 0; iteration < 5000; ++iteration) {
        const int K = 1 + int(rng() % 14);
        const int m = int(rng() % 7);
        const bool portal = (rng() % 2) != 0;
        Problem p = randomProblem(rng, K, m, 0.25, true, portal);
        if (portal && p.bottomLayers > 0 && (rng() % 2)) p.vertical[p.bottomLayers - 1] = 0.0;
        const Result interval = native3d::jdag::solveInterval(p);
        const Result bs = native3d::jdag::solveBS(p);
        native3d::jdag::Options adaptive;
        adaptive.solver = Solver::Adaptive;
        const Result adaptiveResult = native3d::jdag::solve(p, adaptive);
        ++intervalCases;
        if (!compareResults(p, interval, adaptiveResult, "interval-vs-adaptive", failure) ||
            !compareResults(p, interval, bs, "interval-vs-bs", failure)) {
            ++failures;
            std::cerr << "FAIL interval seed iteration=" << iteration << " K=" << K
                      << " m=" << m << " " << failure << std::endl;
            if (failures > 10) return 1;
        }
        // The BS result must remain valid even when the interface is illegal.
        for (int k = 0; k < K && failures <= 10; ++k) {
            const auto& choice = bs.exposed[k];
            if (std::isfinite(choice.cost) && !close(native3d::jdag::evaluateChoice(p, k, choice), choice.cost)) {
                ++failures;
                std::cerr << "FAIL bs backtrack iteration=" << iteration << " k=" << k << std::endl;
            }
        }
    }

    // 400 direct Naive-DP comparisons on small problems (K^m enumeration).
    for (int iteration = 0; iteration < 400; ++iteration) {
        const int K = 1 + int(rng() % 6);
        const int m = int(rng() % 4);
        Problem p = randomProblem(rng, K, m, 0.3, true, (rng() % 2) != 0);
        if (m > 0) {
            long double combinations = 1;
            for (int i = 0; i < m; ++i) combinations *= K;
            if (combinations > 2000000.0L) continue;
        }
        const Result naive = native3d::jdag::solveNaive(p);
        const Result interval = native3d::jdag::solveInterval(p);
        const Result bs = native3d::jdag::solveBS(p);
        ++naiveCases;
        if (!compareResults(p, naive, interval, "naive-vs-interval", failure) ||
            !compareResults(p, naive, bs, "naive-vs-bs", failure)) {
            ++failures;
            std::cerr << "FAIL naive iteration=" << iteration << " K=" << K
                      << " m=" << m << " " << failure << std::endl;
            if (failures > 10) return 1;
        }
    }

    // Deterministic boundary cases: K=12 (6+6) with and without a portal,
    // a 14-layer 7+7 case, zero vertical costs, and an invalid interface.
    for (int K : {12, 14}) {
        for (bool portal : {false, true}) {
            for (int m : {0, 1, 2, 5}) {
                Problem p;
                manualCase(K, K / 2, m, portal, p);
                const auto interval = native3d::jdag::solveInterval(p);
                const auto bs = native3d::jdag::solveBS(p);
                if (!compareResults(p, interval, bs, "manual", failure)) {
                    ++failures;
                    std::cerr << "FAIL manual K=" << K << " portal=" << portal
                              << " m=" << m << " " << failure << std::endl;
                }
                if (m <= 4) {
                    const auto naive = native3d::jdag::solveNaive(p);
                    if (!compareResults(p, naive, interval, "manual-naive", failure)) {
                        ++failures;
                        std::cerr << "FAIL manual naive K=" << K << " m=" << m << " "
                                  << failure << std::endl;
                    }
                }
            }
        }
    }

    std::cout << "{\"status\":\"" << (failures ? "FAILED" : "PASSED")
              << "\",\"interval_bs_cases\":" << intervalCases
              << ",\"naive_cases\":" << naiveCases
              << ",\"failures\":" << failures
              << ",\"seed\":20261204}" << std::endl;
    return failures ? 1 : 0;
}

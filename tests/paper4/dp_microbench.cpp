// Independent microbenchmark used to calibrate Adaptive Joint DP.  It measures
// exact numerical updates plus backtracking for the same finite proxy problem.
#include "native/UnifiedLayerDP.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using native3d::jdag::Problem;
using native3d::jdag::Result;
using native3d::jdag::Solver;

namespace {
using Clock = std::chrono::steady_clock;

Problem makeProblem(int K, int m, std::mt19937& rng) {
    std::uniform_real_distribution<double> value(0.01, 4.0);
    Problem p;
    p.bottomLayers = K / 2;
    p.topLayers = K - p.bottomLayers;
    p.layerValid.assign(K, 1);
    p.vertical.assign(K - 1, 0.0);
    for (int k = 0; k < K - 1; ++k) p.vertical[k] = value(rng);
    p.attach.assign(m, std::vector<double>(K, 0.0));
    for (int i = 0; i < m; ++i)
        for (int k = 0; k < K; ++k) p.attach[i][k] = value(rng) + 0.01 * i;
    return p;
}

double milliseconds(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

template <class Function>
double medianMilliseconds(Function function, int repetitions) {
    std::vector<double> samples;
    for (int i = 0; i < repetitions; ++i) {
        const auto start = Clock::now();
        function();
        samples.push_back(milliseconds(Clock::now() - start));
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

}  // namespace

int main(int argc, char** argv) {
    const std::string output = argc > 1 ? argv[1] : "paper4_dp_microbench.csv";
    std::mt19937 rng(20261204u);
    std::ofstream csv(output);
    csv << "K,m,interval_ms,bs_ms,adaptive_ms,naive_ms,bs_states,status\n";
    const std::vector<int> Ks{6, 12, 18, 24, 36, 48, 64};
    const std::vector<int> ms{1, 2, 3, 4, 5};
    int failures = 0;
    for (int K : Ks) {
        for (int m : ms) {
            Problem p = makeProblem(K, m, rng);
            const int repetitions = std::max(3, 3000 / (K * m));
            const double intervalMs = medianMilliseconds([&] { native3d::jdag::solveInterval(p); }, repetitions);
            const double bsMs = medianMilliseconds([&] { native3d::jdag::solveBS(p); }, repetitions);
            native3d::jdag::Options adaptive;
            adaptive.solver = Solver::Adaptive;
            const double adaptiveMs = medianMilliseconds([&] { native3d::jdag::solve(p, adaptive); }, repetitions);
            double naiveMs = -1;
            long double combinations = 1;
            for (int i = 0; i < m; ++i) combinations *= K;
            if (combinations <= 2000000.0L) {
                naiveMs = medianMilliseconds([&] { native3d::jdag::solveNaive(p); }, std::max(3, repetitions / 4));
            }
            const auto interval = native3d::jdag::solveInterval(p);
            const auto bs = native3d::jdag::solveBS(p);
            const auto adaptiveResult = native3d::jdag::solve(p, adaptive);
            bool ok = true;
            for (int k = 0; k < K; ++k) {
                const double a = interval.exposed[k].cost, b = bs.exposed[k].cost,
                             c = adaptiveResult.exposed[k].cost;
                if (!((std::isinf(a) && std::isinf(b) && std::isinf(c)) ||
                      (std::abs(a - b) <= 1e-9 * std::max(1., std::abs(a)) &&
                       std::abs(a - c) <= 1e-9 * std::max(1., std::abs(a)))))
                    ok = false;
            }
            if (!ok) ++failures;
            const size_t states = size_t(K) * (size_t(1) << m);
            csv << K << ',' << m << ',' << intervalMs << ',' << bsMs << ',' << adaptiveMs
                << ',' << naiveMs << ',' << states << ',' << (ok ? "OK" : "MISMATCH") << '\n';
            std::cout << "K=" << K << " m=" << m << " interval=" << intervalMs
                      << "ms bs=" << bsMs << "ms adaptive=" << adaptiveMs
                      << "ms naive=" << naiveMs << "ms states=" << states << '\n';
        }
    }
    csv.close();
    std::cout << "{\"status\":\"" << (failures ? "FAILED" : "PASSED")
              << "\",\"failures\":" << failures << ",\"output\":\"" << output << "\"}" << std::endl;
    return failures ? 1 : 0;
}

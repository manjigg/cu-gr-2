#include "UnifiedLayerDP.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numeric>
#include <stdexcept>
#include <tuple>

namespace native3d {
namespace jdag {
namespace {

double safeAdd(double a, double b) {
    if (!std::isfinite(a) || !std::isfinite(b)) return infinity;
    const double value = a + b;
    return std::isfinite(value) ? value : infinity;
}

void validateProblem(const Problem& p) {
    if (p.bottomLayers < 0 || p.topLayers < 0 || p.layers() < 1)
        throw std::invalid_argument("Invalid unified layer count");
    const int K = p.layers();
    if (int(p.vertical.size()) != K - 1)
        throw std::invalid_argument("Invalid vertical chain size");
    if (!p.layerValid.empty() && int(p.layerValid.size()) != K)
        throw std::invalid_argument("Invalid layer validity mask");
    for (double value : p.vertical)
        if (std::isnan(value) || value < 0) throw std::invalid_argument("Invalid vertical cost");
    for (const auto& stream : p.attach) {
        if (int(stream.size()) != K) throw std::invalid_argument("Invalid stream size");
        for (double value : stream)
            if (std::isnan(value) || value < 0) throw std::invalid_argument("Invalid stream cost");
    }
    for (size_t i = 1; i < p.attach.size(); ++i)
        if (p.attach[i].size() != p.attach[0].size())
            throw std::invalid_argument("Inconsistent stream sizes");
}

bool validLayer(const Problem& p, int k) {
    return k >= 0 && k < p.layers() && (p.layerValid.empty() || p.layerValid[k]);
}

Choice makeChoice(const Problem& p, int k, double cost, const std::vector<int>& layers,
                  int splitMask = 0) {
    Choice c;
    c.cost = cost;
    c.layers = layers;
    c.splitMask = splitMask;
    c.low = k;
    c.high = k;
    for (int q : layers) {
        if (q < 0 || q >= p.layers()) {
            c.cost = infinity;
            c.low = c.high = -1;
            return c;
        }
        c.low = std::min(c.low, q);
        c.high = std::max(c.high, q);
    }
    return c;
}

}  // namespace

bool betterChoice(const Choice& lhs, const Choice& rhs, int fallbackRankL, int fallbackRankR) {
    if (lhs.cost < rhs.cost) return true;
    if (lhs.cost > rhs.cost) return false;
    if (lhs.low < 0 || lhs.high < 0) return rhs.low >= 0 && rhs.high >= 0;
    if (rhs.low < 0 || rhs.high < 0) return true;
    const int lhsSpan = lhs.high - lhs.low;
    const int rhsSpan = rhs.high - rhs.low;
    if (lhsSpan != rhsSpan) return lhsSpan < rhsSpan;
    if (fallbackRankL != fallbackRankR) return fallbackRankL < fallbackRankR;
    return lhs.layers < rhs.layers;
}

double evaluateChoice(const Problem& p, int outputLayer, const Choice& choice) {
    if (!std::isfinite(choice.cost)) return infinity;
    if (choice.layers.size() != p.attach.size()) return infinity;
    if (!validLayer(p, outputLayer)) return infinity;
    int low = outputLayer, high = outputLayer;
    double cost = 0;
    for (size_t i = 0; i < choice.layers.size(); ++i) {
        const int q = choice.layers[i];
        if (q < 0 || q >= p.layers()) return infinity;
        low = std::min(low, q);
        high = std::max(high, q);
        cost = safeAdd(cost, p.attach[i][q]);
        if (!std::isfinite(cost)) return infinity;
    }
    for (int k = low; k < high; ++k) {
        cost = safeAdd(cost, p.vertical[k]);
        if (!std::isfinite(cost)) return infinity;
    }
    return cost;
}

Result solveNaive(const Problem& p) {
    validateProblem(p);
    const int K = p.layers();
    const int m = p.streams();
    Result result;
    result.layers = K;
    result.streams = m;
    result.exposed.assign(K, Choice{});
    for (auto& c : result.exposed) c.layers.assign(m, -1);
    if (m == 0) {
        for (int k = 0; k < K; ++k)
            if (validLayer(p, k)) result.exposed[k] = makeChoice(p, k, 0, {});
        return result;
    }
    long double combinations = 1;
    for (int i = 0; i < m; ++i) combinations *= K;
    if (combinations > 20000000.0L)
        throw std::invalid_argument("Naive DP problem too large");

    std::vector<int> q(m, 0);
    std::function<void(int)> rec = [&](int index) {
        if (index == m) {
            int qLow = q[0], qHigh = q[0];
            double attachCost = 0;
            for (int i = 0; i < m; ++i) {
                qLow = std::min(qLow, q[i]);
                qHigh = std::max(qHigh, q[i]);
                attachCost = safeAdd(attachCost, p.attach[i][q[i]]);
            }
            if (!std::isfinite(attachCost)) return;
            result.stats.intervals++;
            // The exposed layer k extends the local vertical chain beyond the
            // attachment interval whenever k lies outside [qLow, qHigh].
            for (int k = 0; k < K; ++k) {
                if (!validLayer(p, k)) continue;
                const int low = std::min(k, qLow), high = std::max(k, qHigh);
                double cost = attachCost;
                for (int layer = low; layer < high; ++layer)
                    cost = safeAdd(cost, p.vertical[layer]);
                if (!std::isfinite(cost)) continue;
                Choice candidate = makeChoice(p, k, cost, q);
                if (betterChoice(candidate, result.exposed[k])) result.exposed[k] = std::move(candidate);
            }
            return;
        }
        for (int k = 0; k < K; ++k) {
            q[index] = k;
            rec(index + 1);
        }
    };
    rec(0);
    result.stats.used = Solver::Naive;
    return result;
}

Result solveInterval(const Problem& p) {
    validateProblem(p);
    const int K = p.layers();
    const int m = p.streams();
    Result result;
    result.layers = K;
    result.streams = m;
    result.exposed.assign(K, Choice{});
    for (auto& c : result.exposed) c.layers.assign(m, -1);
    result.stats.used = Solver::Interval;
    if (m == 0) {
        for (int k = 0; k < K; ++k)
            if (validLayer(p, k)) result.exposed[k] = makeChoice(p, k, 0, {});
        return result;
    }
    for (int a = 0; a < K; ++a) {
        std::vector<double> minimum(m, infinity);
        std::vector<int> argmin(m, -1);
        double vertical = 0;
        bool verticalOK = true;
        std::vector<double> cost(K, infinity);
        std::vector<std::vector<int>> chosen(K);
        for (int b = a; b < K; ++b) {
            if (b > a) {
                if (!std::isfinite(p.vertical[b - 1])) verticalOK = false;
                else if (verticalOK) vertical = safeAdd(vertical, p.vertical[b - 1]);
            }
            for (int i = 0; i < m; ++i) {
                if (p.attach[i][b] < minimum[i]) {
                    minimum[i] = p.attach[i][b];
                    argmin[i] = b;
                }
            }
            if (!verticalOK) continue;
            double total = vertical;
            bool feasible = std::isfinite(total);
            for (int i = 0; i < m && feasible; ++i) {
                if (!std::isfinite(minimum[i])) feasible = false;
                else total = safeAdd(total, minimum[i]);
                feasible = feasible && std::isfinite(total);
            }
            if (!feasible) continue;
            cost[b] = total;
            chosen[b] = argmin;
            result.stats.intervals++;
        }
        // Suffix minima over b >= k: every retained interval covers its suffix.
        double best = infinity;
        int bestEnd = -1;
        std::vector<int> bestLayers;
        for (int k = K - 1; k >= a; --k) {
            if (cost[k] < best) {
                best = cost[k];
                bestEnd = k;
                bestLayers = chosen[k];
            }
            if (!std::isfinite(best) || !validLayer(p, k)) continue;
            Choice candidate = makeChoice(p, k, best, bestLayers);
            if (betterChoice(candidate, result.exposed[k], a, bestEnd))
                result.exposed[k] = std::move(candidate);
        }
    }
    return result;
}

Result solveBS(const Problem& p) {
    validateProblem(p);
    const int K = p.layers();
    const int m = p.streams();
    if (m > 20) throw std::invalid_argument("BS-JDP stream count exceeds mask range");
    Result result;
    result.layers = K;
    result.streams = m;
    result.exposed.assign(K, Choice{});
    for (auto& c : result.exposed) c.layers.assign(m, -1);
    result.stats.used = Solver::BS;
    if (m == 0) {
        for (int k = 0; k < K; ++k)
            if (validLayer(p, k)) result.exposed[k] = makeChoice(p, k, 0, {});
        return result;
    }
    const size_t subsets = size_t(1) << m;
    const int ALL = int(subsets) - 1;
    result.stats.subsetStates = size_t(K) * subsets;

    std::vector<std::vector<double>> minus(K, std::vector<double>(subsets, infinity));
    std::vector<std::vector<double>> plus(K, std::vector<double>(subsets, infinity));
    std::vector<std::vector<int8_t>> minusChoice(K, std::vector<int8_t>(subsets, -2));
    std::vector<std::vector<int8_t>> plusChoice(K, std::vector<int8_t>(subsets, -2));

    // Forward scan: D_minus(k,S), using only layers <= k and exposing at k.
    std::vector<double> current(subsets, infinity);
    std::vector<int8_t> choice(subsets, -2);
    for (int k = 0; k < K; ++k) {
        if (k == 0) {
            std::fill(current.begin(), current.end(), infinity);
            std::fill(choice.begin(), choice.end(), int8_t(-2));
            current[0] = 0;
            choice[0] = -1;
        } else {
            current[0] = 0;
            choice[0] = -1;
            for (size_t S = 1; S < subsets; ++S) {
                current[S] = safeAdd(minus[k - 1][S], p.vertical[k - 1]);
                choice[S] = -1;
                ++result.stats.maskUpdates;
            }
        }
        for (int i = 0; i < m; ++i) {
            const size_t bit = size_t(1) << i;
            const double attach = p.attach[i][k];
            if (!std::isfinite(attach)) continue;
            for (size_t S = 0; S < subsets; ++S) {
                if (!(S & bit)) continue;
                const double base = current[S ^ bit];
                if (!std::isfinite(base)) continue;
                const double candidate = safeAdd(base, attach);
                ++result.stats.maskUpdates;
                if (candidate < current[S]) {
                    current[S] = candidate;
                    choice[S] = int8_t(i);
                }
            }
        }
        minus[k] = current;
        minusChoice[k] = choice;
    }

    // Backward scan: D_plus(k,S), using only layers >= k and exposing at k.
    for (int k = K - 1; k >= 0; --k) {
        if (k == K - 1) {
            std::fill(current.begin(), current.end(), infinity);
            std::fill(choice.begin(), choice.end(), int8_t(-2));
            current[0] = 0;
            choice[0] = -1;
        } else {
            current[0] = 0;
            choice[0] = -1;
            for (size_t S = 1; S < subsets; ++S) {
                current[S] = safeAdd(plus[k + 1][S], p.vertical[k]);
                choice[S] = -1;
                ++result.stats.maskUpdates;
            }
        }
        for (int i = 0; i < m; ++i) {
            const size_t bit = size_t(1) << i;
            const double attach = p.attach[i][k];
            if (!std::isfinite(attach)) continue;
            for (size_t S = 0; S < subsets; ++S) {
                if (!(S & bit)) continue;
                const double base = current[S ^ bit];
                if (!std::isfinite(base)) continue;
                const double candidate = safeAdd(base, attach);
                ++result.stats.maskUpdates;
                if (candidate < current[S]) {
                    current[S] = candidate;
                    choice[S] = int8_t(i);
                }
            }
        }
        plus[k] = current;
        plusChoice[k] = choice;
    }

    // Complementary-subset merge.  The split at exposure layer k recovers the
    // single local vertical interval of the original joint recurrence.
    for (int k = 0; k < K; ++k) {
        if (!validLayer(p, k)) continue;
        double best = infinity;
        int bestMask = -1;
        for (int S = 0; S <= ALL; ++S) {
            const double left = minus[k][S];
            const double right = plus[k][ALL ^ S];
            if (!std::isfinite(left) || !std::isfinite(right)) continue;
            const double candidate = safeAdd(left, right);
            if (candidate < best) {
                best = candidate;
                bestMask = S;
            }
        }
        if (bestMask < 0) continue;
        std::vector<int> layers(m, -1);
        int S = bestMask;
        int layer = k;
        while (S) {
            const int8_t c = minusChoice[layer][S];
            if (c == -1) {
                if (layer <= 0) throw std::logic_error("BS-JDP forward trace underflow");
                --layer;
            } else if (c >= 0) {
                const int i = c;
                if (layers[i] != -1) throw std::logic_error("BS-JDP duplicate stream trace");
                layers[i] = layer;
                S ^= (1 << i);
            } else {
                throw std::logic_error("BS-JDP missing forward trace");
            }
        }
        int T = ALL ^ bestMask;
        layer = k;
        while (T) {
            const int8_t c = plusChoice[layer][T];
            if (c == -1) {
                if (layer + 1 >= K) throw std::logic_error("BS-JDP backward trace overflow");
                ++layer;
            } else if (c >= 0) {
                const int i = c;
                if (layers[i] != -1) throw std::logic_error("BS-JDP duplicate stream trace");
                layers[i] = layer;
                T ^= (1 << i);
            } else {
                throw std::logic_error("BS-JDP missing backward trace");
            }
        }
        for (int q : layers)
            if (q < 0) throw std::logic_error("BS-JDP incomplete stream trace");
        Choice chosen = makeChoice(p, k, best, layers, bestMask);
        const double check = evaluateChoice(p, k, chosen);
        if (!std::isfinite(check) || std::abs(check - best) > 1e-9 * std::max(1., best))
            throw std::logic_error("BS-JDP trace cost mismatch");
        result.exposed[k] = std::move(chosen);
    }
    return result;
}

namespace {

// Closed form of the same joint interval recurrence for one mandatory Stream.
// F(k)=min_q A(q)+J(min(k,q),max(k,q)); left/right sweeps break at every INF
// vertical transition.  This is an algebraic specialization, not a different
// objective, and is used only by the formal Adaptive default.
Result solveOneStream(const Problem& p) {
    const int K = p.layers();
    const auto& a = p.attach.front();
    Result result;
    result.layers = K;
    result.streams = 1;
    result.exposed.assign(K, Choice{});
    result.attachment.assign(K, -1);
    std::vector<double> prefix(K, 0.);
    for (int k = 0; k + 1 < K; ++k)
        prefix[k + 1] = prefix[k] + (std::isfinite(p.vertical[k]) ? p.vertical[k] : 0.);

    std::vector<double> leftCost(K, infinity), rightCost(K, infinity);
    std::vector<int> leftQ(K, -1), rightQ(K, -1);
    double best = infinity;
    int arg = -1;
    for (int k = 0; k < K; ++k) {
        if (k > 0 && !std::isfinite(p.vertical[k - 1])) {
            best = infinity;
            arg = -1;
        }
        if (std::isfinite(a[k])) {
            const double candidate = a[k] - prefix[k];
            if (candidate < best) {
                best = candidate;
                arg = k;
            }
        }
        if (arg >= 0) {
            leftCost[k] = best + prefix[k];
            leftQ[k] = arg;
        }
        ++result.stats.intervals;
    }
    best = infinity;
    arg = -1;
    for (int k = K - 1; k >= 0; --k) {
        if (k + 1 < K && !std::isfinite(p.vertical[k])) {
            best = infinity;
            arg = -1;
        }
        if (std::isfinite(a[k])) {
            const double candidate = a[k] + prefix[k];
            if (candidate < best) {
                best = candidate;
                arg = k;
            }
        }
        if (arg >= 0) {
            rightCost[k] = best - prefix[k];
            rightQ[k] = arg;
        }
        ++result.stats.intervals;
    }
    for (int k = 0; k < K; ++k) {
        if (!validLayer(p, k)) continue;
        double chosenCost = infinity;
        int chosenQ = -1;
        for (int side = 0; side < 2; ++side) {
            const double cost = side ? rightCost[k] : leftCost[k];
            const int q = side ? rightQ[k] : leftQ[k];
            if (q < 0 || !std::isfinite(cost)) continue;
            const int span = std::abs(k - q);
            const int bestSpan = chosenQ < 0 ? std::numeric_limits<int>::max() : std::abs(k - chosenQ);
            if (cost < chosenCost || (cost == chosenCost &&
                (span < bestSpan || (span == bestSpan && q < chosenQ)))) {
                chosenCost = cost;
                chosenQ = q;
            }
        }
        if (chosenQ < 0 || !std::isfinite(chosenCost)) continue;
        auto& choice = result.exposed[k];
        choice.cost = chosenCost;
        choice.low = std::min(k, chosenQ);
        choice.high = std::max(k, chosenQ);
        result.attachment[k] = chosenQ;
        // Defensive consistency check without allocating a per-layer vector.
        double check = a[chosenQ];
        for (int layer = choice.low; layer < choice.high && std::isfinite(check); ++layer)
            check = std::isfinite(p.vertical[layer]) ? check + p.vertical[layer] : infinity;
        if (!std::isfinite(check) ||
            std::abs(check - chosenCost) > 1e-9 * std::max(1., std::abs(check)))
            throw std::logic_error("Single-stream closed-form trace mismatch");
    }
    result.stats.used = Solver::Interval;
    result.stats.singleStream = true;
    return result;
}

}  // namespace

Result solve(const Problem& p, const Options& options) {
    validateProblem(p);
    const int K = p.layers();
    const int m = p.streams();
    Result result;
    result.layers = K;
    result.streams = m;
    result.exposed.assign(K, Choice{});
    for (auto& c : result.exposed) c.layers.assign(m, -1);
    if (m == 0) {
        for (int k = 0; k < K; ++k)
            if (validLayer(p, k)) result.exposed[k] = makeChoice(p, k, 0, {});
        return result;
    }
    if (m == 1 && options.solver == Solver::Adaptive) {
        result = solveOneStream(p);
        const long double intervalEstimate = options.intervalConstant * K * K * (m + 1);
        const long double bsEstimate = options.bsConstant * K * (m + 1) * 2;
        result.stats.estimatedInterval = intervalEstimate;
        result.stats.estimatedBS = bsEstimate;
        return result;
    }

    const long double intervalEstimate =
        (long double)options.intervalConstant * K * K * (m + 1);
    const long double bsEstimate =
        m < 63 ? (long double)options.bsConstant * K * (m + 1) * (long double)(size_t(1) << m)
               : std::numeric_limits<long double>::infinity();
    const size_t subsetStates = size_t(K) * (size_t(1) << std::min(m, 20));
    const bool budgetOK =
        m <= options.maxStreamsForBS && subsetStates <= options.maxSubsetStates;

    Solver selected = options.solver;
    std::string fallback;
    if (selected == Solver::Adaptive) {
        selected = (budgetOK && bsEstimate <= intervalEstimate) ? Solver::BS : Solver::Interval;
        if (selected == Solver::Interval && options.solver != Solver::Interval) {
            if (!budgetOK) fallback = "SUBSET_BUDGET_OR_STREAM_LIMIT";
            else fallback = "INTERVAL_ESTIMATE_SMALLER";
        }
    }
    if (selected == Solver::BS && !budgetOK) {
        // Forced BS is allowed only inside the explicit safety budget.  The
        // fallback is always recorded rather than silently changing solvers.
        selected = Solver::Interval;
        fallback = "FORCED_BS_SUBSET_BUDGET_EXCEEDED";
    }
    if (selected == Solver::Naive) {
        result = solveNaive(p);
        result.stats.estimatedInterval = intervalEstimate;
        result.stats.estimatedBS = bsEstimate;
        return result;
    }
    if (selected == Solver::BS) result = solveBS(p);
    else result = solveInterval(p);
    result.attachment.assign(size_t(K) * size_t(m), -1);
    for (int k = 0; k < K; ++k)
        for (int i = 0; i < m; ++i)
            result.attachment[size_t(k) * m + i] = result.exposed[k].layers[i];
    result.stats.used = selected;
    result.stats.fallback = fallback;
    result.stats.estimatedInterval = intervalEstimate;
    result.stats.estimatedBS = bsEstimate;
    result.stats.subsetStates = selected == Solver::BS ? subsetStates : 0;
    return result;
}

}  // namespace jdag
}  // namespace native3d

// Offline pure-C++ trainer for F2F-CoRoute ranking models.
// Supports the ridge-regularized linear ranker and the two-layer hypergraph
// neural network (HGNN) with Adam, optional leave-one-benchmark-out (LOOCV)
// folds, held-out evaluation metrics and JSON report output.  No Python ML
// framework is used; samples come from real router evaluations (JSONL).
#include "native/CorouteMath.h"
#include "rsyn/3rdparty/json/json.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;
using native3d::coroute::HypergraphRanker;
using native3d::coroute::LinearRanker;

namespace {
struct Sample {
    std::string benchmark;
    std::vector<double> features;
    std::vector<std::vector<double>> hyperedges;
    double target = 0.0;
    bool feasible = true;
    bool timedOut = false;
    double delta = 0.0;
};

struct Metrics {
    size_t samples = 0;
    double rmse = 0.0;
    double mae = 0.0;
    double pearson = 0.0;
    double signAccuracy = 0.0;
    double pairwiseAccuracy = 0.0;
    size_t pairwiseComparable = 0;
};

template <class Predictor>
Metrics evaluate(const std::vector<Sample>& samples, Predictor predict) {
    Metrics m;
    if (samples.empty()) return m;
    std::vector<double> pred, actual;
    pred.reserve(samples.size());
    actual.reserve(samples.size());
    double sq = 0.0, absSum = 0.0;
    size_t signHits = 0, signTotal = 0;
    for (const auto& s : samples) {
        const double p = predict(s);
        pred.push_back(p);
        actual.push_back(s.target);
        const double err = p - s.target;
        sq += err * err;
        absSum += std::abs(err);
        if (std::abs(s.target) > 1e-9) {
            ++signTotal;
            if ((p > 0) == (s.target > 0)) ++signHits;
        }
    }
    m.samples = samples.size();
    m.rmse = std::sqrt(sq / double(samples.size()));
    m.mae = absSum / double(samples.size());
    double mp = 0, ma = 0;
    for (size_t i = 0; i < pred.size(); ++i) { mp += pred[i]; ma += actual[i]; }
    mp /= double(pred.size());
    ma /= double(actual.size());
    double cov = 0, vp = 0, va = 0;
    for (size_t i = 0; i < pred.size(); ++i) {
        cov += (pred[i] - mp) * (actual[i] - ma);
        vp += (pred[i] - mp) * (pred[i] - mp);
        va += (actual[i] - ma) * (actual[i] - ma);
    }
    m.pearson = (vp > 1e-18 && va > 1e-18) ? cov / std::sqrt(vp * va) : 0.0;
    m.signAccuracy = signTotal ? double(signHits) / double(signTotal) : 0.0;
    size_t hits = 0, total = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        for (size_t j = i + 1; j < samples.size(); ++j) {
            const double da = actual[i] - actual[j];
            if (std::abs(da) <= 1e-9) continue;
            ++total;
            const double dp = pred[i] - pred[j];
            if ((da > 0 && dp > 0) || (da < 0 && dp < 0)) ++hits;
        }
    }
    m.pairwiseComparable = total;
    m.pairwiseAccuracy = total ? double(hits) / double(total) : 0.0;
    return m;
}
}

int main(int argc, char** argv) {
    std::string output;
    std::string exclude;
    std::string modelType = "linear";
    std::string loocvDir;
    std::string reportPath;
    double ridge = 1e-3;
    double lr = 0.02;
    double l2 = 1e-4;
    int epochs = 160;
    int batchSize = 64;
    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--output" && i + 1 < argc) output = argv[++i];
        else if (arg == "--exclude-benchmark" && i + 1 < argc) exclude = argv[++i];
        else if (arg == "--model-type" && i + 1 < argc) modelType = argv[++i];
        else if (arg == "--ridge" && i + 1 < argc) ridge = std::stod(argv[++i]);
        else if (arg == "--epochs" && i + 1 < argc) epochs = std::stoi(argv[++i]);
        else if (arg == "--lr" && i + 1 < argc) lr = std::stod(argv[++i]);
        else if (arg == "--l2" && i + 1 < argc) l2 = std::stod(argv[++i]);
        else if (arg == "--batch-size" && i + 1 < argc) batchSize = std::stoi(argv[++i]);
        else if (arg == "--loocv-output-dir" && i + 1 < argc) loocvDir = argv[++i];
        else if (arg == "--report" && i + 1 < argc) reportPath = argv[++i];
        else paths.push_back(arg);
    }
    if ((output.empty() && loocvDir.empty()) || paths.empty()) {
        std::cerr << "usage: coroute_train --output model.txt [--model-type linear|hgnn] "
                     "[--exclude-benchmark NAME] [--epochs N --lr R --l2 R] "
                     "[--loocv-output-dir DIR --report report.json] sample.jsonl...\n";
        return 2;
    }
    if (modelType != "linear" && modelType != "hgnn") {
        std::cerr << "invalid --model-type " << modelType << "\n";
        return 2;
    }
    std::vector<Sample> all;
    size_t total = 0, failed = 0, timedOut = 0, lowGain = 0, negative = 0;
    std::map<std::string, size_t> byBenchmark;
    std::set<std::string> benchmarkSet;
    for (const auto& path : paths) {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            json j;
            try { j = json::parse(line); } catch (...) { continue; }
            ++total;
            const std::string benchmark = j.value("benchmark", std::string("unknown"));
            const bool feasible = j.value("feasible", true);
            const bool timed = j.value("timed_out", false);
            const double delta = j.value("delta", 0.0);
            // Budget-allocation utility label from real joint gain and search
            // time, when present; legacy samples fall back to raw delta.
            const double searchSeconds = j.value("search_seconds", 0.0);
            const double utility = j.value("utility", 0.0);
            const double label = (searchSeconds > 0.0 &&
                j.count("utility") && j["utility"].is_number())
                ? utility : delta;
            if (!feasible) ++failed;
            if (timed) ++timedOut;
            if (feasible && delta <= 1e-9) ++lowGain;
            if (feasible && delta < -1e-9) ++negative;
            const auto features = j.value("features", std::vector<double>());
            if (features.empty()) continue;
            Sample s;
            s.benchmark = benchmark;
            s.features = features;
            if (j.count("hyperedge_features") && j["hyperedge_features"].is_array())
                s.hyperedges = j.value("hyperedge_features",
                                       std::vector<std::vector<double>>());
            s.delta = label;
            s.target = (feasible && !timed) ? label : 0.0;
            s.feasible = feasible;
            s.timedOut = timed;
            benchmarkSet.insert(benchmark);
            all.push_back(std::move(s));
            if (exclude.empty() || benchmark != exclude) ++byBenchmark[benchmark];
        }
    }
    std::vector<Sample> trainSamples;
    for (const auto& s : all)
        if (exclude.empty() || s.benchmark != exclude) trainSamples.push_back(s);
    if (trainSamples.empty()) {
        std::cerr << "no samples\n";
        return 1;
    }
    const size_t dim = trainSamples.front().features.size();
    auto trainLinear = [&](const std::vector<Sample>& train, std::vector<double>& weights,
                           double& bias) -> double {
        std::vector<std::vector<double>> raw;
        std::vector<double> targets;
        raw.reserve(train.size());
        targets.reserve(train.size());
        for (const auto& s : train) {
            raw.push_back(s.features);
            targets.push_back(s.target);
        }
        std::vector<double> mean(dim, 0.0), scale(dim, 1.0);
        for (const auto& f : raw)
            for (size_t j = 0; j < std::min(dim, f.size()); ++j) mean[j] += f[j];
        for (double& m : mean) m /= double(raw.size());
        for (const auto& f : raw)
            for (size_t j = 0; j < std::min(dim, f.size()); ++j) {
                const double d = f[j] - mean[j];
                scale[j] += d * d;
            }
        for (double& s : scale) s = std::sqrt(std::max(1e-12, s / double(raw.size())));
        std::vector<std::vector<double>> normalized = raw;
        for (auto& f : normalized)
            for (size_t j = 0; j < std::min(dim, f.size()); ++j)
                f[j] = (f[j] - mean[j]) / scale[j];
        LinearRanker model;
        const double rmse = model.fit(normalized, targets, ridge);
        weights.assign(dim, 0.0);
        for (size_t j = 0; j < dim; ++j) weights[j] = model.weights[j] / scale[j];
        bias = model.bias;
        for (size_t j = 0; j < dim; ++j) bias -= weights[j] * mean[j];
        return rmse;
    };
    auto predictLinear = [&](const std::vector<double>& weights, double bias) {
        return [weights, bias](const Sample& s) {
            double v = bias;
            for (size_t j = 0; j < std::min(weights.size(), s.features.size()); ++j)
                v += weights[j] * s.features[j];
            return v;
        };
    };
    auto trainHgnn = [&](const std::vector<Sample>& train, HypergraphRanker& model) -> double {
        std::vector<std::vector<double>> X;
        std::vector<std::vector<std::vector<double>>> H;
        std::vector<double> Y;
        X.reserve(train.size()); H.reserve(train.size()); Y.reserve(train.size());
        for (const auto& s : train) {
            X.push_back(s.features);
            H.push_back(s.hyperedges);
            Y.push_back(s.target);
        }
        return model.fit(X, H, Y, epochs, lr, l2, batchSize);
    };
    json report = json::object();
    report["model_type"] = modelType;
    report["samples_total"] = total;
    report["samples_used"] = all.size();
    report["failed"] = failed;
    report["timed_out"] = timedOut;
    report["low_gain"] = lowGain;
    report["negative_gain"] = negative;
    report["features"] = dim;
    report["epochs"] = epochs;
    report["learning_rate"] = lr;
    report["l2"] = l2;
    report["ridge"] = ridge;
    report["by_benchmark"] = byBenchmark;

    if (!loocvDir.empty()) {
        json folds = json::array();
        double sumRmse = 0.0, sumPair = 0.0, sumPearson = 0.0;
        size_t foldCount = 0;
        for (const auto& bench : benchmarkSet) {
            std::vector<Sample> train, held;
            for (const auto& s : all) {
                if (s.benchmark == bench) held.push_back(s);
                else train.push_back(s);
            }
            if (train.empty() || held.empty()) continue;
            foldCount++;
            std::string modelFile = loocvDir + "/fold_" + bench +
                (modelType == "hgnn" ? ".hgnn" : ".txt");
            double trainRmse = 0.0;
            Metrics m;
            if (modelType == "linear") {
                std::vector<double> w; double b = 0.0;
                trainRmse = trainLinear(train, w, b);
                LinearRanker saver; saver.weights = w; saver.bias = b;
                if (!saver.save(modelFile)) {
                    std::cerr << "failed to save " << modelFile << "\n";
                    return 1;
                }
                m = evaluate(held, predictLinear(w, b));
            } else {
                HypergraphRanker model;
                trainRmse = trainHgnn(train, model);
                if (!model.save(modelFile)) {
                    std::cerr << "failed to save " << modelFile << "\n";
                    return 1;
                }
                m = evaluate(held, [&](const Sample& s) {
                    return model.predict(s.features, s.hyperedges);
                });
            }
            json fj{{"benchmark", bench}, {"train_samples", train.size()},
                    {"heldout_samples", held.size()}, {"train_rmse", trainRmse},
                    {"heldout_rmse", m.rmse}, {"heldout_mae", m.mae},
                    {"heldout_pearson", m.pearson},
                    {"heldout_sign_accuracy", m.signAccuracy},
                    {"heldout_pairwise_accuracy", m.pairwiseAccuracy},
                    {"heldout_pairwise_comparable", m.pairwiseComparable},
                    {"model", modelFile}};
            folds.push_back(fj);
            sumRmse += m.rmse; sumPair += m.pairwiseAccuracy; sumPearson += m.pearson;
            std::cout << "FOLD " << fj.dump() << std::endl;
        }
        report["loocv"] = folds;
        report["loocv_folds"] = foldCount;
        report["loocv_mean_rmse"] = foldCount ? sumRmse / double(foldCount) : 0.0;
        report["loocv_mean_pairwise_accuracy"] = foldCount ? sumPair / double(foldCount) : 0.0;
        report["loocv_mean_pearson"] = foldCount ? sumPearson / double(foldCount) : 0.0;
    }
    if (!output.empty()) {
        double trainRmse = 0.0;
        Metrics m;
        if (modelType == "linear") {
            std::vector<double> w; double b = 0.0;
            trainRmse = trainLinear(trainSamples, w, b);
            LinearRanker model; model.weights = w; model.bias = b;
            if (!model.save(output)) {
                std::cerr << "failed to save " << output << "\n";
                return 1;
            }
            m = evaluate(trainSamples, predictLinear(w, b));
        } else {
            HypergraphRanker model;
            trainRmse = trainHgnn(trainSamples, model);
            if (!model.save(output)) {
                std::cerr << "failed to save " << output << "\n";
                return 1;
            }
            m = evaluate(trainSamples, [&](const Sample& s) {
                return model.predict(s.features, s.hyperedges);
            });
        }
        report["excluded_benchmark"] = exclude;
        report["output"] = output;
        report["normalized_rmse"] = trainRmse;
        report["train_fit_metrics"] = json{{"rmse", m.rmse}, {"mae", m.mae},
            {"pearson", m.pearson}, {"sign_accuracy", m.signAccuracy},
            {"pairwise_accuracy", m.pairwiseAccuracy}};
    }
    if (!reportPath.empty()) {
        std::ofstream out(reportPath);
        if (out) out << report.dump(2) << '\n';
    }
    std::cout << report.dump() << std::endl;
    return 0;
}

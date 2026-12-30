#include "FluteTopology.h"
extern "C" {
#include "flute.h"
}

extern "C" {
void readLUT();
Tree flute(int d, DTYPE x[], DTYPE y[], int acc);
}

namespace native3d {
namespace {
std::mutex& fluteMutex() {
    static std::mutex lock;
    return lock;
}
bool initialized = false;
}

void initializeFlute() {
    std::lock_guard<std::mutex> lock(fluteMutex());
    if (initialized) return;
    readLUT();
    initialized = true;
}

// Original two-dimensional FLUTE tree over distinct bonded XY positions.
// Pin identity, die and access layer are preserved in graph.terminals() and are
// attached later by the portal-embedded DAG.  This function never deduplicates
// two real pins beyond the geometric projection required by FLUTE.
std::shared_ptr<const ProjectedTopology> projectTopologyForTerminals(
    const RoutingGraph& graph, const std::vector<std::vector<GRPoint>>& pins) {
    if (pins.empty()) throw std::invalid_argument("Cannot route an empty physical terminal set");
    auto output = std::make_shared<ProjectedTopology>();
    auto& projection = output->projection;
    std::vector<XY> centers(pins.size());
    int64_t minX = INT64_MAX, maxX = INT64_MIN;
    int64_t minY = INT64_MAX, maxY = INT64_MIN;
    for (int i = 0; i < int(pins.size()); ++i) {
        centers[i] = graph.center(pins[i].front());
        for (int axis : {0, 1})
            if (centers[i][axis] < INT_MIN || centers[i][axis] > INT_MAX)
                throw std::out_of_range("FLUTE coordinate");
        minX = std::min(minX, centers[i][0]); maxX = std::max(maxX, centers[i][0]);
        minY = std::min(minY, centers[i][1]); maxY = std::max(maxY, centers[i][1]);
    }
    // FLUTE's DTYPE grid requires (x-range + y-range) * degree to fit an int.
    // The 500-900-pin giant nets exceed it, which previously threw and kept
    // them out of the joint DP entirely.  Quantize the coordinates by a power
    // of two so the bound fits and restore the tree nodes afterwards; the
    // induced position error is at most `scale` DBU.
    const int64_t degreeEst = int64_t(pins.size());
    const int64_t rangeSum = (maxX - minX) + (maxY - minY);
    // Coordinate quantization is opt-in: the validated candidate keeps the
    // historical throw for oversized nets so its behavior is unchanged.
    const bool allowScale = graph.model.config.value("jdag_flute_scale", false);
    if (!allowScale && degreeEst > 1 &&
        (rangeSum + 2) * degreeEst > INT64_C(2000000000))
        throw std::out_of_range("FLUTE length bound exceeds DTYPE");
    int64_t scale = 1;
    if (allowScale)
        while (degreeEst > 1 && scale < (int64_t(1) << 20) &&
               (rangeSum / scale + 2) * degreeEst > INT64_C(2000000000))
            scale *= 2;
    for (int i = 0; i < int(centers.size()); ++i) {
        const XY key{{(centers[i][0] / scale) * scale,
                      (centers[i][1] / scale) * scale}};
        projection[key].push_back(i);
    }
    std::vector<DTYPE> xs, ys;
    for (const auto& item : projection) {
        xs.push_back(static_cast<DTYPE>(item.first[0] / scale));
        ys.push_back(static_cast<DTYPE>(item.first[1] / scale));
    }

    auto& adj = output->adjacent;
    const int degree = int(xs.size());
    if (degree > 1) {
        Tree t;
        {
            std::lock_guard<std::mutex> lock(fluteMutex());
            t = flute(degree, xs.data(), ys.data(), ACCURACY);
        }
        std::unique_ptr<Branch, decltype(&free)> memory(t.branch, free);
        for (int i = 0; i < 2 * degree - 2; ++i) {
            const auto& u = t.branch[i];
            const auto& v = t.branch[u.n];
            XY a{{int(int64_t(u.x) * scale), int(int64_t(u.y) * scale)}};
            XY b{{int(int64_t(v.x) * scale), int(int64_t(v.y) * scale)}};
            if (a != b) {
                adj[a].insert(b);
                adj[b].insert(a);
            }
        }
    }
    return output;
}

double fluteWireLengthForTerminals(
    const RoutingGraph& graph,
    const std::vector<std::vector<GRPoint>>& pins) {
    if (pins.empty()) throw std::invalid_argument("Cannot route an empty physical terminal set");
    std::vector<XY> centers(pins.size());
    int64_t minX = INT64_MAX, maxX = INT64_MIN;
    int64_t minY = INT64_MAX, maxY = INT64_MIN;
    for (int i = 0; i < int(pins.size()); ++i) {
        centers[i] = graph.center(pins[i].front());
        for (int axis : {0, 1})
            if (centers[i][axis] < INT_MIN || centers[i][axis] > INT_MAX)
                throw std::out_of_range("FLUTE coordinate");
        minX = std::min(minX, centers[i][0]); maxX = std::max(maxX, centers[i][0]);
        minY = std::min(minY, centers[i][1]); maxY = std::max(maxY, centers[i][1]);
    }
    const int64_t degreeEst = int64_t(pins.size());
    const int64_t rangeSum = (maxX - minX) + (maxY - minY);
    const bool allowScale = graph.model.config.value("jdag_flute_scale", false);
    if (!allowScale && degreeEst > 1 &&
        (rangeSum + 2) * degreeEst > INT64_C(2000000000))
        throw std::out_of_range("FLUTE length bound exceeds DTYPE");
    int64_t scale = 1;
    if (allowScale)
        while (degreeEst > 1 && scale < (int64_t(1) << 20) &&
               (rangeSum / scale + 2) * degreeEst > INT64_C(2000000000))
            scale *= 2;
    std::map<XY, bool> unique;
    for (int i = 0; i < int(centers.size()); ++i) {
        XY key{{(centers[i][0] / scale) * scale,
                (centers[i][1] / scale) * scale}};
        unique[key] = true;
    }
    const int degree = int(unique.size());
    if (degree <= 1) return 0.0;
    // flutes_HD (used by flute() above D1(ACCURACY)=38) is not equivalent to
    // the length-only flutes_wl_MD path, so keep the exact tree-length estimate
    // for high-degree components; they are rare.
    if (degree > 38) {
        auto topology = projectTopologyForTerminals(graph, pins);
        double length = 0.0;
        for (const auto& item : topology->adjacent)
            for (const XY& next : item.second) if (item.first < next)
                length += double(std::abs(item.first[0] - next[0]) +
                                 std::abs(item.first[1] - next[1])) /
                          double(graph.model.units);
        return length;
    }
    std::vector<DTYPE> xs, ys;
    xs.reserve(unique.size()); ys.reserve(unique.size());
    for (const auto& item : unique) {
        xs.push_back(static_cast<DTYPE>(item.first[0] / scale));
        ys.push_back(static_cast<DTYPE>(item.first[1] / scale));
    }
    // flutes_wl_LD/MD for degree <= 38 only read the initialized LUT and use
    // stack/local storage, so workers can screen FLUTE gaps concurrently.
    DTYPE length = flute_wl(degree, xs.data(), ys.data(), ACCURACY);
    return double(int64_t(length) * scale) / double(graph.model.units);
}

std::shared_ptr<const ProjectedTopology> projectTopology(const RoutingGraph& graph, int net) {
    return projectTopologyForTerminals(graph, graph.terminals(net));
}

}  // namespace native3d

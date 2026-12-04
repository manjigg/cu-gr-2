#include "FluteTopology.h"
#include "flute.h"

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
std::shared_ptr<const ProjectedTopology> projectTopology(const RoutingGraph& graph, int net) {
    const auto& pins = graph.terminals(net);
    if (pins.empty()) throw std::invalid_argument("Cannot route an empty physical terminal set");
    auto output = std::make_shared<ProjectedTopology>();
    auto& projection = output->projection;
    for (int i = 0; i < int(pins.size()); ++i)
        projection[graph.center(pins[i].front())].push_back(i);

    std::vector<DTYPE> xs, ys;
    for (const auto& item : projection) {
        for (auto coord : item.first)
            if (coord < INT_MIN || coord > INT_MAX)
                throw std::out_of_range("FLUTE coordinate");
        xs.push_back(static_cast<DTYPE>(item.first[0]));
        ys.push_back(static_cast<DTYPE>(item.first[1]));
    }

    auto& adj = output->adjacent;
    const int degree = int(xs.size());
    if (degree > 1) {
        auto range = [](const std::vector<DTYPE>& v) {
            auto p = std::minmax_element(v.begin(), v.end());
            return int64_t(*p.second) - int64_t(*p.first);
        };
        if ((range(xs) + range(ys)) * degree > INT_MAX)
            throw std::out_of_range("FLUTE length bound exceeds DTYPE");
        Tree t;
        {
            std::lock_guard<std::mutex> lock(fluteMutex());
            t = flute(degree, xs.data(), ys.data(), ACCURACY);
        }
        std::unique_ptr<Branch, decltype(&free)> memory(t.branch, free);
        for (int i = 0; i < 2 * degree - 2; ++i) {
            const auto& u = t.branch[i];
            const auto& v = t.branch[u.n];
            XY a{{int(u.x), int(u.y)}}, b{{int(v.x), int(v.y)}};
            if (a != b) {
                adj[a].insert(b);
                adj[b].insert(a);
            }
        }
    }
    return output;
}

}  // namespace native3d

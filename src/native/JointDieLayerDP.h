#pragma once
#include <array>
#include <limits>
#include <vector>

namespace native3d {
namespace jdag {
constexpr double infinity=std::numeric_limits<double>::infinity();
struct StreamState {
    double cost=infinity;
    int predecessor=-1;
};
struct LocalProblem {
    std::array<int,2> layers;
    // One row per mandatory stream, flattened as top layers followed by bottom layers.
    std::vector<std::vector<StreamState>> streams;
    std::array<std::vector<double>,2> vias;
    double hbt=infinity;
};
struct LocalChoice {
    double cost=infinity;
    std::array<int,2> low{{-1,-1}},high{{-1,-1}};
    std::vector<int> states;
    unsigned mask=0;
    int span=0;
};
struct LocalResult {
    std::vector<LocalChoice> exposed;
    size_t intervals=0,maskUpdates=0;
};
// Reference repeats mask computation for each exposed layer. Optimized shares that work.
LocalResult solveIntervals(const LocalProblem&,bool optimized);
}
}

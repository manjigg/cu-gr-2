#pragma once
#include "JdagTypes.h"

namespace native3d {
// Loads the FLUTE lookup tables exactly once before routing starts.
void initializeFlute();

// Lightweight projected FLUTE wirelength used only for candidate ranking.
// It matches projectTopologyForTerminals() length without allocating a tree or
// adjacency map, so component screening stays cheap.
double fluteWireLengthForTerminals(
    const RoutingGraph& graph,
    const std::vector<std::vector<GRPoint>>& pins);
}

#pragma once
#include "JdagTypes.h"
#include "PortalDAG.h"
#include "UnifiedLayerDP.h"

namespace native3d {

struct JdagConfig {
    jdag::Options dp;
    size_t portalWidth = 4;
    size_t maxPortalWidth = 32;
    unsigned stage2Rounds = 3;
    unsigned stage3Rounds = 4;
    int sparseStride = 4;
    int maxDagNodes = 250000;
    double netSeconds = 1.0;
    int largeNetPins = 128;
    double largeNetSeconds = 10.0;
    double mazeLargeNetSeconds = 60.0;
    int hugeFallbackPins = 200;
    int hugeFallbackMaxPins = 1 << 30;
    int hugeFallbackSites = 8;
    int hugeFallbackTrials = 8;
    double hugeFallbackNetSeconds = 60.0;
};

// Native three-dimensional joint global router entry.  It owns the unified
// resource graph and runs Stage 1 / Stage 2 / Stage 3 on one bonded design.
int routeF2fJdag(MultiDieDesign& model, const std::string& output);

}  // namespace native3d

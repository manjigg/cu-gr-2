#pragma once
#include "HBTCandidate.h"
#include <memory>

namespace native3d {

// Exact terminal identities shared only by logical alternatives that cover the
// same subtree.  Physical states and mandatory Stream identities are never
// merged merely because two nodes share an XY position.
using DAGTerminalSet = std::shared_ptr<const std::vector<int>>;

struct DAGWorkLimit : std::runtime_error {
    DAGWorkLimit() : std::runtime_error("DAG_NODE_LIMIT") {}
};

struct DAGArc {
    int source;
    // -1 means the arc is usable on either die; 0/1 pins a die-specific elbow.
    int die = -1;
};

struct DAGNode {
    int logical = -1;
    int pin = -1;      // >=0 for a real pin access leaf
    int site = -1;     // >=0 for an HBT portal node
    std::array<GRPoint, 2> point{{GRPoint(0, 0, 0, 0), GRPoint(1, 0, 0, 0)}};
    std::array<bool, 2> valid{{false, false}};
    // Each mandatory Stream is a set of alternative predecessor arcs.  All
    // arcs of one Stream cover the same terminal set; different Streams are
    // disjoint and all must be connected.
    std::vector<std::vector<DAGArc>> streams;
    DAGTerminalSet terminals;
};

struct PortalDAG {
    std::vector<DAGNode> nodes;
    std::vector<int> roots;
    size_t portalVisited = 0, portalIncluded = 0, portalTruncations = 0;
    size_t requiredTerminals = 0;
    unsigned expansion = 0;
    std::set<Resource> blocked;
    size_t edgeCount() const {
        size_t count = 0;
        for (const auto& node : nodes)
            for (const auto& stream : node.streams) count += stream.size();
        return count;
    }
    size_t streamCount() const {
        size_t count = 0;
        for (const auto& node : nodes) count += node.streams.size();
        return count;
    }
    void validate(size_t terminals) const;
};

PortalDAG buildPortalDAG(const RoutingGraph&, int net, const ProjectedTopology&,
                         size_t portalWidth, unsigned expansion,
                         const ResourceReadView*, const Deadline&,
                         const std::set<int>* forcedSites = nullptr,
                         const std::vector<std::vector<GRPoint>>* terminalOverride = nullptr,
                         size_t maxNodesOverride = 0);

}  // namespace native3d

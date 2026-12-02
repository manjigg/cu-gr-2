#pragma once
#include "HBTCandidate.h"
#include "JointDieLayerDP.h"
#include <memory>
namespace native3d {
// Immutable exact terminal identities, shared only by logical alternatives
// covering the same subtree. Physical states and stream identities stay separate.
using DAGTerminalSet = std::shared_ptr<const std::vector<int>>;
struct DAGWorkLimit : std::runtime_error {
    DAGWorkLimit():std::runtime_error("DAG_NODE_LIMIT") {}
};
struct DAGArc {
    int source;
    // -1 allows both dies. Elbows can be die-specific on heterogeneous grids.
    int die=-1;
};
struct DAGNode {
    int logical=-1,pin=-1,site=-1;
    std::array<GRPoint,2> point{{GRPoint(0,0,0,0),GRPoint(1,0,0,0)}};
    std::array<bool,2> valid{{false,false}};
    std::vector<std::vector<DAGArc>> streams;
    DAGTerminalSet terminals;
};
struct CrossDieDAG {
    std::vector<DAGNode> nodes;
    std::vector<int> roots;
    size_t portalVisited=0,portalIncluded=0,portalTruncations=0;
    size_t requiredTerminals=0;
    unsigned expansion=0;
    std::set<Resource> blocked;
    void validate(size_t terminals) const;
};
CrossDieDAG buildCrossDieDAG(const RoutingGraph&,int net,const ProjectedTopology&,size_t portalWidth,
                            unsigned expansion,const ResourceReadView*,const Deadline&);
struct JointNodeControl {
    int die;
    unsigned mask;
    std::vector<int> arcs,dies;
};
struct JointRestrictions {
    int root=-1;
    std::map<int,JointNodeControl> nodes;
};
struct JointDAGResult {
    Route route{{0,0,0},{}};
    double proxy=jdag::infinity;
    size_t states=0,intervals=0,maskUpdates=0;
    size_t edgeCacheHits=0,edgeCacheMisses=0;
    std::string status="NO_DAG_ROUTE";
    std::vector<std::pair<int,int>> hbtChoices;
    JointRestrictions restrictions;
};
JointDAGResult solveJointDAG(const RoutingGraph&,int,const CrossDieDAG&,const Deadline&,
                            const ResourceReadView*,bool optimized,const std::set<std::pair<int,int>>& excluded={},
                            bool geometric=false,const JointRestrictions* restrictions=nullptr);
bool normalizeJointRoute(const RoutingGraph&,int,Route&,const ResourceReadView*);
}

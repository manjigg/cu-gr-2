#pragma once
#include "JdagTypes.h"

namespace native3d {
// 逐终端连接生成候选拓扑。金属层、Die 与 HBT 站点在回溯中保留。
struct MazeEffort {
    uint64_t expanded=0;
    // Adaptive-window and local-reuse diagnostics (informational only; no
    // routing decision reads these counters).
    uint64_t windowAttempts=0, windowExpansions=0, unboundedFallbacks=0;
    uint64_t baseTreeCalls=0, reusedBaseEdges=0, failureBoundsUsed=0;
    // Bounding box (bonded DBU) of the region explored by the last failed
    // bounded A* attempt; the next expansion level grows its window from this
    // failure region as well as the target/tree bounding box.
    int64_t failLow[2]={0,0}, failHigh[2]={0,0};
    bool haveFailBounds=false;
    bool refineTimeout=false,recordBlockers=false;
    std::map<Resource,unsigned> blocked;
    void observe(const std::vector<Resource>& resources);
};
// Temporary, low-overhead section accounting for the maze inner loop.  Only
// the calling thread's counters are reported; single-thread runs see all of
// it.  No routing decision depends on these values.
Json mazeSectionProfile();
void resetMazeSectionProfile();
class SparseMaze {
public:
    SparseMaze(const RoutingGraph& graph,int netId,const Deadline& deadline,const ResourceReadView* snapshot=nullptr,MazeEffort* counters=nullptr,
               const std::vector<std::vector<GRPoint>>* customTerminals=nullptr,bool orderedTerminals=false):
        graph(graph),net(netId),time(deadline),view(snapshot),effort(counters),
        terminalsOverride(customTerminals),prescribedOrder(orderedTerminals) {}
    Routes candidates(int stride,bool allowDieDetour) const;
    Routes seed(int stride,bool allowDieDetour) const;
    // Incremental subtree reconnect: start A* from an already connected local
    // tree (its edges are counted once in treeDemand and all its vertices are
    // zero-cost multi-source seeds).  Terminals to attach are supplied through
    // customTerminals (the constructor override); reused edges are counted in
    // MazeEffort::reusedBaseEdges.
    void setBaseTree(const Route* base);
private:
    const RoutingGraph& graph;
    int net;
    const Deadline& time;
    const ResourceReadView* view;
    MazeEffort* effort;
    const std::vector<std::vector<GRPoint>>* terminalsOverride;
    bool prescribedOrder=false;
    const Route* baseTree=nullptr;
    bool grow(Route& tree,int stride,bool allowDieDetour,bool bounded,int expansionLevel=0) const;
};
}

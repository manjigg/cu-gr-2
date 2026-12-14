#include "SparseMaze.h"
#include "Profile.h"
#include "JdagTypes.h"
#include <algorithm>
#include <queue>
#ifdef HAVE_CUDA_SELECT
#include "GpuSelect.h"
#endif

namespace native3d {
// Per-net tree-vertex index.  The maze only inserts points and runs point/box
// queries; the quadratic R-tree avoids the R* insertion cost (overlap-diff
// search plus forced reinsertion) that dominates index maintenance in the
// A* inner loop.
using MazeRTree = bgi::rtree<std::pair<boostBox,int>, bgi::quadratic<16>>;
namespace {
// Debug-only export of one real maze search task (the target die's cost
// surface, tree sources, target pin access points and heuristic parameters).
// The production routing decision never reads the exported file.
struct ExportState {
    bool init=false;
    std::string dir;
    int remaining=0,minPins=512,counter=0,skip=0;
    int64_t minL1=0;
};
bool exportMazeTask(const RoutingGraph& graph,int net,const ResourceReadView* view,
                    const std::vector<GRPoint>& sources,const std::vector<GRPoint>& targets,
                    XY lo,XY hi,XY treeLow,XY treeHigh,bool bounded,int64_t nearestL1);
}
void MazeEffort::observe(const std::vector<Resource>& resources) {
    // Misra–Gries 有界热点计数仅用于选择相关线网，不能证明不可布通。
    for(auto id:resources) {
        if(blocked.count(id) || blocked.size()<16) {++blocked[id];continue;}
        for(auto it=blocked.begin();it!=blocked.end();) {
            if(--it->second==0) it=blocked.erase(it);else ++it;
        }
    }
}
namespace {
struct MazeSections {
    double select=0,setup=0,seed=0,search=0,validate=0;
    uint64_t passes=0,seeds=0;
};
thread_local MazeSections mazeSections;
double elapsed(std::chrono::steady_clock::time_point a,std::chrono::steady_clock::time_point b) {
    return std::chrono::duration<double>(b-a).count();
}
// Compact A* label (16 bytes vs 40): predecessor is encoded as a unit move
// direction for WIRE/VIA, or (site, transition index) for HBT, and recovered
// during path backtrace.  Layout of Label::meta:
//   bits 0..23  generation (24-bit stamp; dense is cleared on wrap)
//   bits 24..25 edge type (0 WIRE, 1 VIA, 2 HBT)
//   bits 26..28 move code (0..5 unit deltas, 6 seed/self)
//   bits 29..33 HBT transition index
//   bits 34..63 HBT site id
class MazeWorkspace {
    struct Label {
        double price=0;
        uint64_t meta=0;
    };
    static constexpr uint64_t GEN_MASK=(1ull<<24)-1;
    static uint64_t encode(GREdgeType type,int dir,int transition=0,int site=0) {
        return (uint64_t(type)<<24) | (uint64_t(dir)<<26) |
               (uint64_t(transition)<<29) | (uint64_t(uint32_t(site))<<34);
    }
    std::vector<Label> dense;
    std::unordered_map<Resource,Label> sparse;
    uint64_t generation=0;
    uint32_t currentGen=0;
    bool direct=false;
    Label& slot(Resource id) {return direct?dense[id]:sparse[id];}
public:
    void next(Resource gridSize,bool useDense) {
        direct=useDense;
        ++generation;
        currentGen=uint32_t(generation & GEN_MASK);
        if(!currentGen) {
            ++generation;
            currentGen=uint32_t(generation & GEN_MASK);
            dense.clear();
        }
        if(direct && dense.size()<gridSize) dense.resize(gridSize);
        if(!direct) sparse.clear();
    }
    double distance(Resource id) const {
        if(direct) {
            const auto& label=dense[id];
            if((label.meta & GEN_MASK)==currentGen) return label.price;
        } else {
            const auto at=sparse.find(id);
            if(at!=sparse.end() && (at->second.meta & GEN_MASK)==currentGen)
                return at->second.price;
        }
        return std::numeric_limits<double>::infinity();
    }
    void writeSeed(Resource id,double price) {
        Label& label=slot(id);
        label.price=price;
        label.meta=uint64_t(currentGen) | encode(GREdgeType::WIRE,6);
    }
    void writeEdge(Resource id,double price,GRPoint child,GRPoint parent,
                   const Edge& edge,const RoutingGraph& graph) {
        int dir=0,transition=0,site=0;
        GREdgeType type=edge.type;
        if(type==GREdgeType::HBT) {
            site=edge.site;
            const auto at=graph.sites.find(site);
            if(at!=graph.sites.end()) {
                const auto& transitions=at->second.transitions;
                for(size_t k=0;k<transitions.size() && k<32;++k) {
                    const auto& t=transitions[k];
                    if(t.type==edge.type && t.site==edge.site &&
                       t.a==edge.a && t.b==edge.b) {transition=int(k);break;}
                }
            }
            dir=0;
        } else {
            const int dx=parent.x-child.x,dy=parent.y-child.y;
            const int dl=parent.layerIdx-child.layerIdx;
            if(dx==1) dir=0; else if(dx==-1) dir=1;
            else if(dy==1) dir=2; else if(dy==-1) dir=3;
            else if(dl==1) dir=4; else if(dl==-1) dir=5;
        }
        Label& label=slot(id);
        label.price=price;
        label.meta=uint64_t(currentGen) | encode(type,dir,transition,site);
    }
    Edge back(Resource id,GRPoint point,const RoutingGraph& graph) const {
        const auto& label=direct?dense[id]:sparse.at(id);
        if((label.meta & GEN_MASK)!=currentGen) throw std::logic_error("Stale maze predecessor");
        const auto type=GREdgeType((label.meta>>24)&3);
        const int dir=int((label.meta>>26)&7);
        if(type==GREdgeType::HBT) {
            const int transition=int((label.meta>>29)&31);
            const int site=int(label.meta>>34);
            const auto& transitions=graph.sites.at(site).transitions;
            if(transition>=int(transitions.size()))
                throw std::logic_error("Invalid HBT predecessor");
            const Edge& edge=transitions[transition];
            GRPoint parent(0,0,0,0);
            if(edge.a==point) parent=edge.b;
            else if(edge.b==point) parent=edge.a;
            else throw std::logic_error("Stale HBT predecessor");
            return Edge(point,parent,GREdgeType::HBT,site);
        }
        GRPoint parent=point;
        if(dir==0) parent.x+=1; else if(dir==1) parent.x-=1;
        else if(dir==2) parent.y+=1; else if(dir==3) parent.y-=1;
        else if(dir==4) parent.layerIdx+=1; else if(dir==5) parent.layerIdx-=1;
        else if(dir!=6) throw std::logic_error("Invalid maze predecessor direction");
        return Edge(point,parent,type,-1);
    }
};
// Pack a grid point into 64 bits preserving the exact GRPoint order
// (dieIdx, layerIdx, x, y) used by the old tuple heap tie-breaker.
inline uint64_t packPoint(GRPoint p) {
    return (uint64_t(p.dieIdx)<<62) |
           (uint64_t(p.layerIdx)<<54) |
           (uint64_t(uint32_t(p.x)&((1u<<27)-1))<<27) |
           uint64_t(uint32_t(p.y)&((1u<<27)-1));
}
inline GRPoint unpackPoint(uint64_t key) {
    return GRPoint(int(key>>62),int((key>>54)&0xFF),
                   int((key>>27)&((1ull<<27)-1)),int(key&((1ull<<27)-1)));
}
struct MazeItem {
    double f;
    double negG;
    uint64_t point;
};
// 4-ary min-heap on (f, -g, point).  All queue keys are unique (a point is
// only rewritten for a strictly smaller g), so the pop sequence is exactly the
// sorted key order of std::priority_queue regardless of heap branching factor.
class MazeHeap {
    std::vector<MazeItem> data;
    static bool before(const MazeItem& a,const MazeItem& b) {
        if(a.f!=b.f) return a.f<b.f;
        if(a.negG!=b.negG) return a.negG<b.negG;
        return a.point<b.point;
    }
    void up(size_t i) {
        while(i>0) {
            const size_t parent=(i-1)/4;
            if(!before(data[i],data[parent])) break;
            std::swap(data[i],data[parent]);
            i=parent;
        }
    }
    void down(size_t i) {
        const size_t n=data.size();
        while(true) {
            const size_t first=4*i+1;
            if(first>=n) break;
            size_t best=first;
            const size_t last=std::min(first+4,n);
            for(size_t c=first+1;c<last;++c)
                if(before(data[c],data[best])) best=c;
            if(!before(data[best],data[i])) break;
            std::swap(data[i],data[best]);
            i=best;
        }
    }
public:
    bool empty() const {return data.empty();}
    const MazeItem& top() const {return data.front();}
    void push(const MazeItem& item) {
        data.push_back(item);
        up(data.size()-1);
    }
    void pop() {
        if(data.size()==1) {data.pop_back();return;}
        data.front()=data.back();
        data.pop_back();
        down(0);
    }
};
}
bool SparseMaze::grow(Route& tree,int stride,bool allowDieDetour,bool bounded) const {
    // Line membership and the connected set are sorted vectors / generation
    // flags rather than node-allocating std::sets.  Only membership is used,
    // so the search result is unchanged.
    std::vector<int> lines[2][2];
    auto mark=[&](GRPoint p) {
        lines[p.dieIdx][0].push_back(p.x);
        lines[p.dieIdx][1].push_back(p.y);
    };
    const auto& pins=graph.terminals(net);
    bool cross=false;
    for(const auto& pin:pins) for(auto p:pin) {
        mark(p);
        cross|=p.dieIdx!=tree.root.dieIdx;
    }
    for(int d=0;d<2;++d) for(int a=0;a<2;++a) {
        int size=graph.model.dies[d]->grid.getSize(a);
        for(int i=0;i<size;i+=stride) lines[d][a].push_back(i);
        lines[d][a].push_back(size-1);
        std::sort(lines[d][a].begin(),lines[d][a].end());
        lines[d][a].erase(std::unique(lines[d][a].begin(),lines[d][a].end()),
                          lines[d][a].end());
    }
    // Dense membership for the static stride/pin lines of this grow call.
    // The line sets are fixed before the search, so a byte lookup replaces a
    // binary search per neighbor without changing membership.
    std::vector<uint8_t> lineFlags[2][2];
    for(int d=0;d<2;++d) for(int a=0;a<2;++a) {
        const int size=graph.model.dies[d]->grid.getSize(a);
        lineFlags[d][a].assign(size_t(std::max(0,size)),0);
        for(int position:lines[d][a])
            if(position>=0 && position<size) lineFlags[d][a][size_t(position)]=1;
    }
    auto onLine=[&](int die,int axis,int position) {
        const auto& flags=lineFlags[die][axis];
        if(position>=0 && size_t(position)<flags.size() && flags[size_t(position)]) return true;
        return (cross||allowDieDetour) && graph.landingLine(die,axis,position);
    };
    thread_local std::vector<uint32_t> connectedFlags;
    thread_local uint32_t connectedGeneration=0;
    thread_local std::vector<uint32_t> targetFlags;
    thread_local uint32_t targetGeneration=0;
    const Resource nodeCount=graph.nodeCount();
    if(connectedFlags.size()<nodeCount) connectedFlags.resize(nodeCount,0);
    if(targetFlags.size()<nodeCount) targetFlags.resize(nodeCount,0);
    if(++connectedGeneration==0) {
        std::fill(connectedFlags.begin(),connectedFlags.end(),0);
        ++connectedGeneration;
    }
    std::vector<GRPoint> connected;
    connected.reserve(1024);
    auto isConnectedId=[&](Resource id) {
        return id<connectedFlags.size() && connectedFlags[id]==connectedGeneration;
    };
    auto isConnected=[&](GRPoint p) { return isConnectedId(graph.nodeId(p)); };
    auto addConnected=[&](GRPoint p) {
        const Resource id=graph.nodeId(p);
        if(id>=connectedFlags.size()) return false;
        if(connectedFlags[id]==connectedGeneration) return false;
        connectedFlags[id]=connectedGeneration;
        connected.push_back(p);
        return true;
    };
    addConnected(tree.root);
#ifdef HAVE_CUDA_SELECT
    // Optional GPU nearest-vertex scan.  The choice matches the CPU scan's
    // Euclidean-nearest metric; the exact double score is still computed on
    // the CPU from the returned vertex index.  Off by default and only for
    // high-fanout nets; the CPU scan below remains the fallback.
    thread_local GpuSelect gpuSelect;
    const int gpuMinPins=std::max<int>(3,graph.model.config.value(
        "jdag_maze_gpu_select_min_pins",Json(128)).get<int>());
    const bool gpuOn=graph.model.config.value("jdag_maze_gpu_select",false) && gpuSelect.ok();
    if(gpuOn) gpuSelect.resetTree();
    std::vector<GpuSelectPoint> gpuTree;
#endif
    // 同一轮接树遭遇组合占用冲突时，重新搜索另一条回溯分支。
    Edges excluded;
    MazeRTree vertexIndex;
    std::vector<GRPoint> indexPoints;
    std::vector<XY> indexCenters;
    indexPoints.reserve(1024);
    indexCenters.reserve(1024);
    auto indexVertex=[&](GRPoint p) {
        auto xy=graph.center(p);boostPoint q(xy[0],xy[1]);
        vertexIndex.insert({boostBox(q,q),int(indexPoints.size())});indexPoints.push_back(p);
        indexCenters.push_back(xy);
#ifdef HAVE_CUDA_SELECT
        if(gpuOn) gpuTree.push_back({int64_t(xy[0]),int64_t(xy[1])});
#endif
    };
    indexVertex(tree.root);
    const bool cached=(graph.jdagMode() || graph.model.config.value("routing_mode",std::string("exact"))=="fast") &&
                      graph.model.config.value("enable_maze_workspace",true);
    // Dense generation-stamped labels avoid a hash lookup per relaxation.  The
    // label array costs sizeof(Label) bytes per unified node, so the limit is
    // configurable; the historical default keeps the sparse map for very large
    // grids unless a run opts in.
    const Resource denseLimit = graph.model.config.value(
        "jdag_maze_dense_nodes", Json(400000)).get<uint64_t>();
    const bool denseWorkspace = cached && graph.nodeCount() <= denseLimit;
    // Lazy seeding: deliver tree sources only as close to the target as the
    // A* priority frontier currently requires.  Unseeded tree points have
    // L1 distance > seededRadius, hence f > radius*distancePrice; seeding is
    // extended exactly when the heap minimum exceeds that bound, so the pop
    // order (and therefore the route) is identical to seeding the tree at
    // once, including tie-breaking.
    const bool lazySeed = graph.model.config.value("jdag_maze_lazy_seed", false);
    // Pin-batch selection: one nearest-pin scan serves K connections instead
    // of one.  Per-pin search, lazy seeding and validation are unchanged;
    // only the growth order is frozen for the batch.  K=1 is the historical
    // greedy scan.
    const int pinBatch=std::max<int>(1,graph.model.config.value("jdag_maze_pin_batch",Json(1)).get<int>());
    // Only high-fanout nets amortise the scan; small nets keep the exact
    // per-pin greedy order (batching them cost up to 1.9% WL on aes).
    const int pinBatchMinPins=std::max<int>(3,graph.model.config.value("jdag_maze_pin_batch_min_pins",Json(128)).get<int>());
    // Multi-target tree growth: one A* phase connects up to K nearest pins,
    // continuing from the newly grown tree instead of re-selecting, re-seeding
    // and re-running the search for every pin.
    const int multiTarget=std::max<int>(1,graph.model.config.value(
        "jdag_maze_multi_target",Json(1)).get<int>());
    // A queued pin keeps an exact score against the tree: the scan covers
    // the tree at scan time and every later connection only adds its path,
    // so comparing the new path vertices is sufficient.  Pins outside the
    // queue that become nearer mid-batch are picked up by the next scan;
    // this approximation is why the batch is off by default.
    struct PendingPin {int pin; double score; int64_t l1;};
    std::vector<PendingPin> pendingPins;
    thread_local MazeWorkspace workspace;
    thread_local std::vector<Edge> neighborBuffer;
    Demand treeDemand;
    std::vector<int> chosenSites;
    XY treeLow=graph.center(tree.root),treeHigh=treeLow;
    const bool astarActive=!(graph.jdagMode() &&
        !graph.model.config.value("jdag_maze_astar",false));
    const double bondDistancePrice=graph.minimumCostPerBondDbu();
    const int die0Layers=int(graph.model.dies[0]->grid.getNumLayers());
    const int64_t mazeMargin=int64_t(graph.model.units)*12;
    while(true) {
        time.check();
        const auto sectionStart=std::chrono::steady_clock::now();
        std::vector<GRPoint> targets;
        // Pins selected for this multi-target phase; the A* keeps growing the
        // tree until all of them are connected.
        std::vector<int> multiTargetPins;
        auto isTarget=[&](GRPoint p) {
            const Resource id=graph.nodeId(p);
            return id<targetFlags.size() && targetFlags[id]==targetGeneration;
        };
        const std::vector<GRPoint>* nextPin=nullptr;
        double nearest=std::numeric_limits<double>::infinity();
        // L1 part of the winning score; the lazy-seed shell starts from the
        // nearest tree vertex of the chosen pin.
        int64_t nearestL1=0;
        const bool queued=pinBatch>1 && int(pins.size())>=pinBatchMinPins;
        bool usedGpu=false;
#ifdef HAVE_CUDA_SELECT
        if(gpuOn && !queued && pins.size()>2 && int(pins.size())>=gpuMinPins) {
            static thread_local std::vector<GpuSelectPoint> activePoints;
            static thread_local std::vector<int> activePin;
            static thread_local std::vector<GRPoint> activeAccess;
            static thread_local std::vector<int> activeIds;
            static thread_local std::vector<int> nearestTree;
            const bool incremental=graph.model.config.value(
                "jdag_maze_gpu_select_incremental",false);
            activePoints.clear();activePin.clear();activeAccess.clear();activeIds.clear();
            int stableId=0;
            for(int pi=0;pi<int(pins.size());++pi) {
                const auto& pin=pins[pi];
                const bool connected=std::any_of(pin.begin(),pin.end(),isConnected);
                for(auto p:pin) {
                    if(connected) {++stableId;continue;}
                    auto xy=graph.center(p);
                    activePoints.push_back({int64_t(xy[0]),int64_t(xy[1])});
                    activePin.push_back(pi);
                    activeAccess.push_back(p);
                    if(incremental) activeIds.push_back(stableId);
                    ++stableId;
                }
            }
            const bool pinSet=!activePoints.empty() &&
                (incremental?gpuSelect.setPins(activePoints.data(),activeIds.data(),
                                               int(activePoints.size()))
                            :gpuSelect.setPins(activePoints.data(),int(activePoints.size())));
            if(pinSet) {
                nearestTree.resize(activePoints.size());
                if(incremental?gpuSelect.queryIncremental(gpuTree.data(),int(gpuTree.size()),
                                                          nearestTree.data())
                              :gpuSelect.query(gpuTree.data(),int(gpuTree.size()),
                                               nearestTree.data())) {
                    if(incremental && graph.model.config.value(
                           "jdag_maze_gpu_select_check",false)) {
                        // Test hook: the incremental cache must reproduce the
                        // full scan exactly at every pass.
                        static thread_local std::vector<int> checkNearest;
                        checkNearest.resize(activePoints.size());
                        if(!gpuSelect.query(gpuTree.data(),int(gpuTree.size()),
                                            checkNearest.data()))
                            throw std::runtime_error("GPU select check failed");
                        for(size_t k=0;k<nearestTree.size();++k)
                            if(nearestTree[k]!=checkNearest[k])
                                throw std::runtime_error(
                                    "GPU incremental nearest mismatch");
                    }
                    int bestPin=-1;
                    double bestScore=std::numeric_limits<double>::infinity();
                    int64_t bestL1=0;
                    size_t i=0;
                    while(i<activePoints.size()) {
                        const int pi=activePin[i];
                        double pinScore=std::numeric_limits<double>::infinity();
                        int64_t pinL1=0;
                        for(;i<activePoints.size() && activePin[i]==pi;++i) {
                            const int idx=nearestTree[i];
                            if(idx<0) continue;
                            const auto q=indexPoints[idx];
                            const auto& loc=indexCenters[idx];
                            const int64_t l1=std::abs(loc[0]-activePoints[i].x)+
                                std::abs(loc[1]-activePoints[i].y);
                            const double score=l1*graph.minimumCostPerBondDbu()+
                                graph.layerDistance(graph.stateIndex(q),graph.stateIndex(activeAccess[i]));
                            if(score<pinScore) {pinScore=score;pinL1=l1;}
                        }
                        if(pinScore<bestScore) {bestScore=pinScore;bestPin=pi;bestL1=pinL1;}
                    }
                    if(bestPin>=0) {nextPin=&pins[bestPin];nearestL1=bestL1;usedGpu=true;}
                }
            }
            // If the GPU failed, usedGpu stays false and the CPU R-tree scan
            // below recomputes the same selection.
        }
#endif
        if(usedGpu) {
            targets.insert(targets.end(),nextPin->begin(),nextPin->end());
        } else if(queued) {
            while(!pendingPins.empty() &&
                  std::any_of(pins[pendingPins.front().pin].begin(),
                              pins[pendingPins.front().pin].end(),isConnected))
                pendingPins.erase(pendingPins.begin());
            if(pendingPins.empty()) {
                // One scan ranks every unconnected pin; the K nearest are
                // consumed in that order before the tree is re-ranked.
                std::vector<std::tuple<double,int,int64_t>> order;
                for(int pi=0;pi<int(pins.size());++pi) {
                    const auto& pin=pins[pi];
                    if(std::any_of(pin.begin(),pin.end(),isConnected)) continue;
                    double score=std::numeric_limits<double>::infinity();
                    int64_t l1=0;
                    for(auto p:pin) {
                        auto xy=graph.center(p);
                        auto it=vertexIndex.qbegin(bgi::nearest(boostPoint(xy[0],xy[1]),1));
                        auto q=indexPoints[it->second];const auto& loc=indexCenters[it->second];
                        const int64_t d=std::abs(loc[0]-xy[0])+std::abs(loc[1]-xy[1]);
                        const double s=d*graph.minimumCostPerBondDbu()+
                            graph.layerDistance(graph.stateIndex(q),graph.stateIndex(p));
                        if(s<score) {score=s;l1=d;}
                    }
                    order.emplace_back(score,pi,l1);
                }
                const int take=std::min<int>(pinBatch,int(order.size()));
                std::partial_sort(order.begin(),order.begin()+take,order.end());
                for(int i=0;i<take;++i)
                    pendingPins.push_back({std::get<1>(order[i]),std::get<0>(order[i]),std::get<2>(order[i])});
            }
            if(!pendingPins.empty()) {
                const auto chosen=pendingPins.front();
                pendingPins.erase(pendingPins.begin());
                targets.insert(targets.end(),pins[chosen.pin].begin(),pins[chosen.pin].end());
                nearestL1=chosen.l1;
            }
        } else if(multiTarget>1 && pins.size()>2) {
            // Rank every unconnected pin by its exact nearest-tree score and
            // take the K nearest.  The A* below grows the tree to all of them
            // in one phase, so the select/seed/setup cost is paid once per K
            // connections rather than once per pin.
            std::vector<std::tuple<double,int,int64_t>> ranked;
            for(int pi=0;pi<int(pins.size());++pi) {
                const auto& pin=pins[pi];
                if(std::any_of(pin.begin(),pin.end(),isConnected)) continue;
                double score=std::numeric_limits<double>::infinity();
                int64_t l1best=0;
                for(auto p:pin) {
                    auto xy=graph.center(p);
                    auto it=vertexIndex.qbegin(bgi::nearest(boostPoint(xy[0],xy[1]),1));
                    auto q=indexPoints[it->second];const auto& loc=indexCenters[it->second];
                    const int64_t l1=std::abs(loc[0]-xy[0])+std::abs(loc[1]-xy[1]);
                    const double s=l1*graph.minimumCostPerBondDbu()+
                        graph.layerDistance(graph.stateIndex(q),graph.stateIndex(p));
                    if(s<score) {score=s;l1best=l1;}
                }
                ranked.emplace_back(score,pi,l1best);
            }
            const int take=std::min<int>(multiTarget,int(ranked.size()));
            if(take>0) std::partial_sort(ranked.begin(),ranked.begin()+take,ranked.end());
            for(int i=0;i<take;++i) {
                const int pi=std::get<1>(ranked[i]);
                multiTargetPins.push_back(pi);
                targets.insert(targets.end(),pins[pi].begin(),pins[pi].end());
                if(i==0 || std::get<2>(ranked[i])<nearestL1)
                    nearestL1=std::get<2>(ranked[i]);
            }
        } else {
            auto treeBoxL1=[&](const XY& xy) {
                int64_t d=0;
                for(int a:{0,1}) d+=std::max<int64_t>({0,treeLow[a]-xy[a],xy[a]-treeHigh[a]});
                return d;
            };
            for(const auto& pin:pins) {
                if(std::any_of(pin.begin(),pin.end(),isConnected)) continue;
                if(pins.size()<=2) {targets.insert(targets.end(),pin.begin(),pin.end());continue;}
                // 按到现有树的距离挑选下一个真实终端，再从树的所有节点共同出发。
                // 避免高扇出网的巨大目标包围盒将 A* 退化为全芯片洪泛。
                for(auto p:pin) {
                    auto xy=graph.center(p);
                    // Exact lower bound: the true score is at least the L1
                    // distance to the tree bounding box times the bond price.
                    // If that bound cannot beat the current best, skip the
                    // R-tree query; the chosen pin is unchanged.
                    if(nextPin && double(treeBoxL1(xy))*graph.minimumCostPerBondDbu()>=nearest)
                        continue;
                    auto it=vertexIndex.qbegin(bgi::nearest(boostPoint(xy[0],xy[1]),1));
                    auto q=indexPoints[it->second];const auto& loc=indexCenters[it->second];
                    const int64_t l1=std::abs(loc[0]-xy[0])+std::abs(loc[1]-xy[1]);
                    double score=l1*graph.minimumCostPerBondDbu()+
                        graph.layerDistance(graph.stateIndex(q),graph.stateIndex(p));
                    if(!nextPin||score<nearest) {nearest=score;nextPin=&pin;nearestL1=l1;}
                }
            }
            if(nextPin) targets.insert(targets.end(),nextPin->begin(),nextPin->end());
        }
        const auto selectEnd=std::chrono::steady_clock::now();
        mazeSections.select+=elapsed(sectionStart,selectEnd);
        if(targets.empty()) break;
        // O(1) target membership for the A* pop check.  The target set is
        // fixed for this growth pass; generation stamps avoid clearing.
        if(++targetGeneration==0) {
            std::fill(targetFlags.begin(),targetFlags.end(),0);
            ++targetGeneration;
        }
        for(const auto& t:targets) {
            const Resource id=graph.nodeId(t);
            if(id<targetFlags.size()) targetFlags[id]=targetGeneration;
        }
        bool accessible=false;
        for(const auto& p:targets) {
            graph.neighbors(p,net,neighborBuffer);
            for(const auto& e:neighborBuffer) {
                if(!cross && !allowDieDetour && e.type==GREdgeType::HBT) continue;
                if(graph.available(net,{e},view)) {accessible=true;break;}
                if(effort && effort->recordBlockers) effort->observe(graph.blockingResources(net,e,view));
            }
            if(accessible) break;
        }
        if(!accessible) return false;
        XY lo=graph.center(*targets.begin()),hi=lo;
        const int nLayers=graph.model.dies[0]->grid.getNumLayers()+graph.model.dies[1]->grid.getNumLayers();
        std::vector<double> layerBound(nLayers,std::numeric_limits<double>::infinity());
        std::vector<int> targetLayers;
        for(auto target:targets) {
            targetLayers.push_back(graph.stateIndex(target));
            auto xy=graph.center(target);
            for(int axis:{0,1}) {lo[axis]=std::min(lo[axis],xy[axis]);hi[axis]=std::max(hi[axis],xy[axis]);}
        }
        for(int from=0;from<nLayers;++from) for(int to:targetLayers)
            layerBound[from]=std::min(layerBound[from],graph.layerDistance(from,to));
        // 任何边的代价至少是其 bonded L1 位移乘 distancePrice，
        // 包含两侧网格错位导致的 HBT 格中心跳跃。到目标包围盒的距离是一致下界。
        auto remainingXY=[&](GRPoint p,const XY& xy) {
            if(!astarActive) return 0.;
            int64_t distance=0;
            for(int a:{0,1}) distance+=std::max<int64_t>({0,lo[a]-xy[a],xy[a]-hi[a]});
            return distance*bondDistancePrice+
                   layerBound[p.layerIdx+(p.dieIdx?die0Layers:0)];
        };
        auto remaining=[&](GRPoint p) { return remainingXY(p,graph.center(p)); };
        int64_t insideLow[2],insideHigh[2];
        auto refreshInsideBounds=[&]() {
            for(unsigned a:{0,1}) {
                insideLow[a]=std::min(lo[a],treeLow[a])-mazeMargin;
                insideHigh[a]=std::max(hi[a],treeHigh[a])+mazeMargin;
            }
        };
        refreshInsideBounds();
        auto insideXY=[&](const XY& xy) {
            if(!bounded) return true;
            return xy[0]>=insideLow[0] && xy[0]<=insideHigh[0] &&
                   xy[1]>=insideLow[1] && xy[1]<=insideHigh[1];
        };
        auto inside=[&](GRPoint p) { return insideXY(graph.center(p)); };
        // Debug-only: export this search task (the production result is not
        // changed; the export is off by default and limited by a budget).
        exportMazeTask(graph,net,view,connected,targets,lo,hi,treeLow,treeHigh,bounded,nearestL1);
        const auto setupEnd=std::chrono::steady_clock::now();
        mazeSections.setup+=elapsed(selectEnd,setupEnd);
        using Item=MazeItem;
        MazeHeap queue;
        const auto seedStart=std::chrono::steady_clock::now();
        workspace.next(graph.nodeCount(),denseWorkspace);
        bool lazyPending=lazySeed;
        int64_t seededRadius=lazySeed?nearestL1:0;
        int64_t farRadius=0;
        if(lazyPending) for(int a:{0,1})
            farRadius+=std::max<int64_t>(treeHigh[a],hi[a])-std::min<int64_t>(treeLow[a],lo[a]);
        auto boxDistance=[&](GRPoint p) {
            auto xy=graph.center(p);int64_t distance=0;
            for(int a:{0,1}) distance+=std::max<int64_t>({0,lo[a]-xy[a],xy[a]-hi[a]});
            return distance;
        };
        auto seedAll=[&]() {
            for(auto p:connected) {
                const auto id=graph.nodeId(p);
                if(workspace.distance(id)==0) continue;
                workspace.writeSeed(id,0.);
                queue.push(MazeItem{remaining(p),0.,packPoint(p)});
            }
            lazyPending=false;
        };
        if(!lazyPending) seedAll();
        const auto seedEnd=std::chrono::steady_clock::now();
        mazeSections.seed+=elapsed(seedStart,seedEnd);
        mazeSections.seeds+=lazyPending?0:connected.size();
        ++mazeSections.passes;
        // Extend the seeded shell up to `radius` around the target box.  Only
        // not-yet-seeded tree vertices are inserted, so every source appears
        // at most once.
        auto seedShell=[&](int64_t radius) {
            const auto shellStart=std::chrono::steady_clock::now();
            const double x0=double(lo[0])-double(radius),x1=double(hi[0])+double(radius);
            const double y0=double(lo[1])-double(radius),y1=double(hi[1])+double(radius);
            const boostBox area(boostPoint(x0,y0),boostPoint(x1,y1));
            uint64_t added=0;
            for(auto it=vertexIndex.qbegin(bgi::intersects(area));it!=vertexIndex.qend();++it) {
                const auto p=indexPoints[it->second];
                const auto id=graph.nodeId(p);
                if(workspace.distance(id)==0 || boxDistance(p)>radius) continue;
                workspace.writeSeed(id,0.);
                queue.push(MazeItem{remaining(p),0.,packPoint(p)});
                ++added;
            }
            mazeSections.seed+=elapsed(shellStart,std::chrono::steady_clock::now());
            mazeSections.seeds+=added;
        };
        bool reached=false,restart=false;
        uint64_t deadlineChecks=0;
        while(true) {
            // The cooperative deadline is a millisecond-scale budget; polling
            // steady_clock once per 64 pops keeps the overrun below ~64 us on
            // this loop while removing a clock read from every expansion.
            if((deadlineChecks++ & 63u)==0) time.check();
            if(lazyPending) {
                // Unseeded tree vertices lie at L1 > seededRadius, so their
                // f exceeds radius*distancePrice.  While the heap minimum is
                // below that bound the pop order is the fully-seeded one.
                if(queue.empty() || queue.top().f>double(seededRadius)*graph.minimumCostPerBondDbu()) {
                    if(seededRadius>=farRadius) seedAll();
                    else {
                        seededRadius=seededRadius==0?1:std::min<int64_t>(farRadius,seededRadius*2);
                        seedShell(seededRadius);
                    }
                    continue;
                }
            } else if(queue.empty()) break;
            Item current=queue.top();
            queue.pop();
            const auto u=unpackPoint(current.point);
            const auto from=-current.negG;
            if(from!=workspace.distance(graph.nodeId(u))) continue;
            if(isTarget(u)) {
                Edges path;
                GRPoint v=u;
                while(!isConnected(v)) {
                    const auto e=workspace.back(graph.nodeId(v),v,graph);
                    path.insert(e);
                    v=(v==e.a?e.b:e.a);
                }
                Edges combined;
                if(!cached) {
                    combined=tree.edges;
                    combined.insert(path.begin(),path.end());
                }
                // 单条边合法不保证整段路径的 Via 金属需求可容纳。
                const auto validStart=std::chrono::steady_clock::now();
                const bool valid=cached?graph.extendPath(net,path,tree.edges,treeDemand,chosenSites,view,true):
                                        graph.available(net,combined,view);
                mazeSections.validate+=elapsed(validStart,std::chrono::steady_clock::now());
                if(!valid) {
                    Profile::count(Event::MazeRetries);
                    Profile::retry();
                    Edges trial=tree.edges;
                    for(const auto& e:path) {
                        trial.insert(e);
                        if(!graph.available(net,trial,view)) {
                            if(!excluded.insert(e).second) throw std::logic_error("Repeated excluded branch");
                            restart=true;break;
                        }
                    }
                    if(!restart) throw std::logic_error("Missing conflicting edge");
                    break;
                }
                std::vector<GRPoint> newPoints;
                for(const auto& e:path) for(auto p:{e.a,e.b})
                    if(addConnected(p)) {
                        newPoints.push_back(p);
                        indexVertex(p);
                        const auto xy=graph.center(p);
                        for(unsigned axis:{0,1}) {
                            treeLow[axis]=std::min(treeLow[axis],xy[axis]);
                            treeHigh[axis]=std::max(treeHigh[axis],xy[axis]);
                        }
                    }
                if(!newPoints.empty()) refreshInsideBounds();
                excluded.clear();
                if(!cached) tree.edges.swap(combined);
                if(queued) {
                    // Exact refresh of the queued scores against the newly
                    // added path (the rest of the tree is already accounted
                    // for), then re-rank the batch.
                    for(auto& c:pendingPins) for(const auto& e:path) for(auto q:{e.a,e.b}) {
                        const auto loc=graph.center(q);
                        const int stateQ=graph.stateIndex(q);
                        for(auto p:pins[c.pin]) {
                            const auto xy=graph.center(p);
                            const int64_t l1=std::abs(loc[0]-xy[0])+std::abs(loc[1]-xy[1]);
                            const double s=l1*graph.minimumCostPerBondDbu()+
                                graph.layerDistance(stateQ,graph.stateIndex(p));
                            if(s<c.score) {c.score=s;c.l1=l1;}
                        }
                    }
                    std::sort(pendingPins.begin(),pendingPins.end(),
                              [](const PendingPin& a,const PendingPin& b){return a.score<b.score;});
                }
                if(multiTarget>1 && !multiTargetPins.empty()) {
                    bool hasRemaining=false;
                    for(int pi:multiTargetPins)
                        if(!std::any_of(pins[pi].begin(),pins[pi].end(),isConnected)) {
                            hasRemaining=true;break;
                        }
                    if(hasRemaining) {
                        // The accepted path is part of the tree now.  Seed its
                        // new vertices at distance zero and keep the same A*
                        // alive for the remaining target pins.
                        for(const GRPoint& p:newPoints) {
                            const auto id=graph.nodeId(p);
                            workspace.writeSeed(id,0.);
                            queue.push(MazeItem{remaining(p),0.,packPoint(p)});
                        }
                        continue;
                    }
                }
                reached=true;break;
            }
            if(effort) ++effort->expanded;
            Profile::count(Event::MazeExpansions);
            graph.neighbors(u,net,neighborBuffer);
            for(const auto& e:neighborBuffer) {
                if(e.type==GREdgeType::HBT && !cross && !allowDieDetour) continue;
                if(e.type==GREdgeType::WIRE) {
                    const int dir=graph.model.dies[u.dieIdx]->grid.getLayerDirection(u.layerIdx);
                    if(!onLine(u.dieIdx,1-dir,u[1-dir])) continue;
                } else if(e.type==GREdgeType::VIA &&
                    (!onLine(u.dieIdx,0,u.x)||!onLine(u.dieIdx,1,u.y))) continue;
                auto v=(u==e.a?e.b:e.a);
                const Resource vn=graph.nodeId(v);
                if(isConnectedId(vn) || (!excluded.empty() && excluded.count(e))) continue;
                const XY vxy=graph.center(v);
                if(!insideXY(vxy)) continue;
                // neighbors() already filtered these edges through allowed(),
                // so stepCost() need not repeat that legality check.
                double step=graph.stepCostStage3(net,e,view);
                if(!std::isfinite(step)) {
                    if(effort && effort->recordBlockers) effort->observe(graph.blockingResources(net,e,view));
                    continue;
                }
                double next=from+step;
                if(workspace.distance(vn)<=next) continue;
                workspace.writeEdge(vn,next,v,u,e,graph);
                queue.push(MazeItem{next+remainingXY(v,vxy),-next,packPoint(v)});
            }
        }
        mazeSections.search+=elapsed(seedEnd,std::chrono::steady_clock::now());
        if(restart) continue;
        if(!reached) return false;
    }
    try {graph.validate(net,tree,view);} catch(const std::invalid_argument&) {return false;}
    return true;
}
Json mazeSectionProfile() {
    Json j;
    j["select_seconds"]=mazeSections.select;
    j["setup_seconds"]=mazeSections.setup;
    j["seed_seconds"]=mazeSections.seed;
    j["search_seconds"]=mazeSections.search;
    j["validate_seconds"]=mazeSections.validate;
    j["passes"]=mazeSections.passes;
    j["seeds"]=mazeSections.seeds;
    return j;
}
namespace {
bool exportMazeTask(const RoutingGraph& graph,int net,const ResourceReadView* view,
                    const std::vector<GRPoint>& sources,const std::vector<GRPoint>& targets,
                    XY lo,XY hi,XY treeLow,XY treeHigh,bool bounded,int64_t nearestL1) {
    static thread_local ExportState state;
    const auto& cfg=graph.model.config;
    if(!state.init) {
        state.init=true;
        state.dir=cfg.value("jdag_maze_export_dir",std::string());
        state.remaining=cfg.value("jdag_maze_export_max",Json(0)).get<int>();
        state.minPins=cfg.value("jdag_maze_export_min_pins",Json(512)).get<int>();
        state.skip=cfg.value("jdag_maze_export_skip",Json(0)).get<int>();
        state.minL1=cfg.value("jdag_maze_export_min_l1",Json(0)).get<int64_t>();
    }
    if(state.remaining<=0 || state.dir.empty()) return false;
    if(int(graph.terminals(net).size())<state.minPins) return false;
    if(nearestL1<state.minL1) return false;
    if(state.skip>0) {--state.skip;return false;}
    if(targets.empty()) return false;
    const int die=targets.front().dieIdx;
    for(const auto& t:targets) if(t.dieIdx!=die) return false;
    const auto& grid=graph.model.dies[die]->grid;
    const int W=int(grid.getSize(0)),H=int(grid.getSize(1)),L=int(grid.getNumLayers());
    const int nGlobal=graph.model.dies[0]->grid.getNumLayers()+
                      graph.model.dies[1]->grid.getNumLayers();
    const int offset=die?int(graph.model.dies[0]->grid.getNumLayers()):0;
    const int64_t margin=int64_t(graph.model.units)*12;
    const double distancePrice=graph.minimumCostPerBondDbu();
    std::vector<int> dirs(L);
    for(int l=0;l<L;++l) dirs[l]=int(grid.getLayerDirection(l));
    std::vector<float> wire(size_t(W)*H*L,1e30f),via(size_t(W)*H*std::max(0,L-1),1e30f);
    std::vector<int64_t> centers(size_t(W)*H*2,0);
    std::vector<unsigned char> mask(size_t(W)*H*L,0);
    for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
        const auto center=graph.center(GRPoint(die,0,x,y));
        centers[2*(size_t(y)*W+x)]=center[0];
        centers[2*(size_t(y)*W+x)+1]=center[1];
    }
    auto inside=[&](GRPoint p) {
        if(!bounded) return true;
        const auto xy=graph.center(p);
        for(int a:{0,1})
            if(xy[a]<std::min(lo[a],treeLow[a])-margin || xy[a]>std::max(hi[a],treeHigh[a])+margin)
                return false;
        return true;
    };
    for(int l=0;l<L;++l) for(int y=0;y<H;++y) for(int x=0;x<W;++x) {
        const GRPoint p(die,l,x,y);
        const size_t idx=(size_t(l)*H+y)*W+x;
        const bool in=inside(p);
        mask[idx]=in?1:0;
        if(!in) continue;
        const int dir=dirs[l];
        GRPoint q=p;q[dir]+=1;
        if(q[dir]<int(grid.getSize(dir))) {
            const double cost=graph.stepCost(net,Edge(p,q,GREdgeType::WIRE),view);
            if(std::isfinite(cost)) wire[idx]=float(cost);
        }
        if(l+1<L) {
            GRPoint r=p;r.layerIdx+=1;
            const double cost=graph.stepCost(net,Edge(p,r,GREdgeType::VIA),view);
            if(std::isfinite(cost)) via[(size_t(l)*H+y)*W+x]=float(cost);
        }
    }
    std::vector<int> srcIds;
    for(const auto& p:sources) if(p.dieIdx==die && p.layerIdx<L &&
        p.x>=0 && p.x<W && p.y>=0 && p.y<H)
        srcIds.insert(srcIds.end(),{p.layerIdx,p.x,p.y});
    std::vector<int> tgtIds;
    for(const auto& p:targets) tgtIds.insert(tgtIds.end(),{p.layerIdx,p.x,p.y});
    char name[512];
    std::snprintf(name,sizeof(name),"%s/task_%d_%d.bin",state.dir.c_str(),net,state.counter++);
    FILE* f=std::fopen(name,"wb");
    if(!f) return false;
    const char magic[8]={'M','Z','T','A','S','K','2','\0'};
    std::fwrite(magic,1,8,f);
    int header[8]={W,H,L,die,offset,nGlobal,int(srcIds.size()/3),int(tgtIds.size()/3)};
    std::fwrite(header,sizeof(int),8,f);
    std::fwrite(&distancePrice,sizeof(double),1,f);
    const int boundedInt=bounded?1:0;
    std::fwrite(&boundedInt,sizeof(int),1,f);
    std::fwrite(&margin,sizeof(int64_t),1,f);
    int64_t box[8]={lo[0],lo[1],hi[0],hi[1],treeLow[0],treeLow[1],treeHigh[0],treeHigh[1]};
    std::fwrite(box,sizeof(int64_t),8,f);
    std::fwrite(dirs.data(),sizeof(int),L,f);
    for(int i=0;i<nGlobal;++i) for(int j=0;j<nGlobal;++j) {
        const double value=graph.layerDistance(i,j);
        std::fwrite(&value,sizeof(double),1,f);
    }
    std::fwrite(wire.data(),sizeof(float),wire.size(),f);
    std::fwrite(via.data(),sizeof(float),via.size(),f);
    std::fwrite(centers.data(),sizeof(int64_t),centers.size(),f);
    std::fwrite(mask.data(),1,mask.size(),f);
    std::fwrite(srcIds.data(),sizeof(int),srcIds.size(),f);
    std::fwrite(tgtIds.data(),sizeof(int),tgtIds.size(),f);
    std::fclose(f);
    --state.remaining;
    return true;
}
}

Routes SparseMaze::seed(int stride,bool allowDieDetour) const {
    Measured measured(Timing::Maze);
    if(stride<1) throw std::invalid_argument("Sparse pitch must be positive");
    const auto& pins=graph.terminals(net);
    if(pins.empty()) throw std::invalid_argument("Empty net");
    const auto& cfg=graph.model.config;
    const bool window=(graph.jdagMode() || cfg.value("routing_mode",std::string("exact"))=="fast") && cfg.value("enable_bounded_maze",true);
    while(true) {
        for(auto source:pins.front()) {
            Route tree{source,{}};
            if(window && grow(tree,stride,allowDieDetour,true)) return {std::move(tree)};
            tree={source,{}};
            if(grow(tree,stride,allowDieDetour,false)) return {std::move(tree)};
        }
        if(stride==1) {Profile::count(Event::MazeFailed);return {};}
        Profile::retry();
        Profile::count(Event::MazeRetries);
        stride=std::max(1,stride/2);
    }
}
Routes SparseMaze::candidates(int stride,bool allowDieDetour) const {
    // F2F-JDAG uses the native three-dimensional sparse graph only.  The legacy
    // pattern refinement belongs to the 2D/legacy flow and is not invoked here.
    return seed(stride,allowDieDetour);
}
}

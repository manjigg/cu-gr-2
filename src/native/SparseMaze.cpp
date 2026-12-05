#include "SparseMaze.h"
#include "Profile.h"
#include "JdagTypes.h"
#include <algorithm>
#include <queue>

namespace native3d {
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
class MazeWorkspace {
    struct Label {
        uint64_t generation=0;
        double price=0;
        GRPoint parent{0,0,0};
        GREdgeType type=GREdgeType::WIRE;
        int site=-1;
    };
    std::vector<Label> dense;
    std::unordered_map<Resource,Label> sparse;
    uint64_t generation=0;
    bool direct=false;
public:
    void next(Resource gridSize,bool useDense) {
        direct=useDense;
        ++generation;
        if(!generation) {dense.clear();++generation;}
        if(direct && dense.size()<gridSize) dense.resize(gridSize);
        if(!direct) sparse.clear();
    }
    double distance(Resource id) const {
        if(direct) {
            const auto& label=dense[id];
            if(label.generation==generation) return label.price;
        } else {
            const auto at=sparse.find(id);
            if(at!=sparse.end()) return at->second.price;
        }
        return std::numeric_limits<double>::infinity();
    }
    void write(Resource id,double price,GRPoint parent,GREdgeType type=GREdgeType::WIRE,int site=-1) {
        (direct?dense[id]:sparse[id])={generation,price,parent,type,site};
    }
    Edge back(Resource id,GRPoint point) const {
        const auto& label=direct?dense[id]:sparse.at(id);
        if(label.generation!=generation) throw std::logic_error("Stale maze predecessor");
        return Edge(point,label.parent,label.type,label.site);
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
    auto onLine=[&](int die,int axis,int position) {
        return std::binary_search(lines[die][axis].begin(),lines[die][axis].end(),position) ||
            ((cross||allowDieDetour) && graph.landingLines(die,axis).count(position));
    };
    thread_local std::vector<uint32_t> connectedFlags;
    thread_local uint32_t connectedGeneration=0;
    const Resource nodeCount=graph.nodeCount();
    if(connectedFlags.size()<nodeCount) connectedFlags.resize(nodeCount,0);
    if(++connectedGeneration==0) {
        std::fill(connectedFlags.begin(),connectedFlags.end(),0);
        ++connectedGeneration;
    }
    std::vector<GRPoint> connected;
    auto isConnected=[&](GRPoint p) {
        const Resource id=graph.nodeId(p);
        return id<connectedFlags.size() && connectedFlags[id]==connectedGeneration;
    };
    auto addConnected=[&](GRPoint p) {
        const Resource id=graph.nodeId(p);
        if(id>=connectedFlags.size()) return false;
        if(connectedFlags[id]==connectedGeneration) return false;
        connectedFlags[id]=connectedGeneration;
        connected.push_back(p);
        return true;
    };
    addConnected(tree.root);
    // 同一轮接树遭遇组合占用冲突时，重新搜索另一条回溯分支。
    Edges excluded;
    RTree vertexIndex;
    std::vector<GRPoint> indexPoints;
    auto indexVertex=[&](GRPoint p) {
        auto xy=graph.center(p);boostPoint q(xy[0],xy[1]);
        vertexIndex.insert({boostBox(q,q),int(indexPoints.size())});indexPoints.push_back(p);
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
    thread_local MazeWorkspace workspace;
    thread_local std::vector<Edge> neighborBuffer;
    Demand treeDemand;
    std::vector<int> chosenSites;
    XY treeLow=graph.center(tree.root),treeHigh=treeLow;
    while(true) {
        time.check();
        std::vector<GRPoint> targets;
        auto isTarget=[&](GRPoint p) {
            return std::find(targets.begin(),targets.end(),p)!=targets.end();
        };
        const std::vector<GRPoint>* nextPin=nullptr;
        double nearest=std::numeric_limits<double>::infinity();
        for(const auto& pin:pins) {
            if(std::any_of(pin.begin(),pin.end(),isConnected)) continue;
            if(pins.size()<=2) {targets.insert(targets.end(),pin.begin(),pin.end());continue;}
            // 按到现有树的距离挑选下一个真实终端，再从树的所有节点共同出发。
            // 避免高扇出网的巨大目标包围盒将 A* 退化为全芯片洪泛。
            for(auto p:pin) {
                auto xy=graph.center(p);
                auto it=vertexIndex.qbegin(bgi::nearest(boostPoint(xy[0],xy[1]),1));
                auto q=indexPoints[it->second];auto loc=graph.center(q);
                double score=(std::abs(loc[0]-xy[0])+std::abs(loc[1]-xy[1]))*graph.minimumCostPerBondDbu()+
                    graph.layerDistance(graph.stateIndex(q),graph.stateIndex(p));
                if(!nextPin||score<nearest) {nearest=score;nextPin=&pin;}
            }
        }
        if(nextPin) targets.insert(targets.end(),nextPin->begin(),nextPin->end());
        if(targets.empty()) break;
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
        auto remaining=[&](GRPoint p) {
            if(graph.jdagMode() && !graph.model.config.value("jdag_maze_astar",false)) return 0.;
            auto xy=graph.center(p);int64_t distance=0;
            for(int a:{0,1}) distance+=std::max<int64_t>({0,lo[a]-xy[a],xy[a]-hi[a]});
            return distance*graph.minimumCostPerBondDbu()+layerBound[graph.stateIndex(p)];
        };
        auto inside=[&](GRPoint p) {
            if(!bounded) return true;
            const auto xy=graph.center(p);
            const auto margin=int64_t(graph.model.units)*12;
            for(unsigned a:{0,1})
                if(xy[a]<std::min(lo[a],treeLow[a])-margin || xy[a]>std::max(hi[a],treeHigh[a])+margin) return false;
            return true;
        };
        using Item=std::tuple<double,double,GRPoint>;
        std::priority_queue<Item,std::vector<Item>,std::greater<Item>> queue;
        workspace.next(graph.nodeCount(),denseWorkspace);
        for(auto p:connected) {workspace.write(graph.nodeId(p),0,p);queue.emplace(remaining(p),0,p);}
        bool reached=false,restart=false;
        while(!queue.empty()) {
            time.check();
            Item current=queue.top();
            queue.pop();
            const auto u=std::get<2>(current);
            const auto from=-std::get<1>(current);
            if(from!=workspace.distance(graph.nodeId(u))) continue;
            if(isTarget(u)) {
                Edges path;
                GRPoint v=u;
                while(!isConnected(v)) {
                    const auto e=workspace.back(graph.nodeId(v),v);
                    path.insert(e);
                    v=(v==e.a?e.b:e.a);
                }
                Edges combined;
                if(!cached) {
                    combined=tree.edges;
                    combined.insert(path.begin(),path.end());
                }
                // 单条边合法不保证整段路径的 Via 金属需求可容纳。
                const bool valid=cached?graph.extendPath(net,path,tree.edges,treeDemand,chosenSites,view):
                                        graph.available(net,combined,view);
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
                for(const auto& e:path) for(auto p:{e.a,e.b})
                    if(addConnected(p)) {
                        indexVertex(p);
                        const auto xy=graph.center(p);
                        for(unsigned axis:{0,1}) {
                            treeLow[axis]=std::min(treeLow[axis],xy[axis]);
                            treeHigh[axis]=std::max(treeHigh[axis],xy[axis]);
                        }
                    }
                excluded.clear();
                if(!cached) tree.edges.swap(combined);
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
                if(isConnected(v) || excluded.count(e) || !inside(v)) continue;
                double step=graph.stepCost(net,e,view);
                if(!std::isfinite(step)) {
                    if(effort && effort->recordBlockers) effort->observe(graph.blockingResources(net,e,view));
                    continue;
                }
                double next=from+step;
                const auto id=graph.nodeId(v);
                if(workspace.distance(id)<=next) continue;
                workspace.write(id,next,u,e.type,e.site);
                queue.emplace(next+remaining(v),-next,v);
            }
        }
        if(restart) continue;
        if(!reached) return false;
    }
    try {graph.validate(net,tree,view);} catch(const std::invalid_argument&) {return false;}
    return true;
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

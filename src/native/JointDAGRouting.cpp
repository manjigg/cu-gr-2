#include "Profile.h"
#include "CrossDieDAG.h"
#include <queue>
#include <unordered_map>
namespace native3d {
namespace {
int dieOf(int state,int top) {return state>=top;}
}
JointDAGResult solveJointDAG(const RoutingGraph& graph,int net,const CrossDieDAG& dag,const Deadline& time,
                            const ResourceReadView* view,bool optimized,const std::set<std::pair<int,int>>& excluded,
                            bool geometric,const JointRestrictions* restrictions) {
    Measured profile(Timing::JdagDP);
    JointDAGResult result;
    const std::array<int,2> layers{{int(graph.model.dies[0]->grid.getNumLayers()),int(graph.model.dies[1]->grid.getNumLayers())}};
    const int total=layers[0]+layers[1];
    std::vector<std::vector<jdag::LocalChoice>> choices(dag.nodes.size());
    std::vector<std::vector<std::vector<int>>> predecessor(dag.nodes.size());
    std::map<std::pair<GRPoint,GRPoint>,double> wireCache;
    std::unordered_map<Resource,double> edgeCache;
    const bool cacheEdges=graph.model.config.value("jdag_edge_cache",true);
    auto edgeCost=[&](const Edge& edge) {
        const auto id=graph.resourceId(edge);
        const auto old=edgeCache.find(id);
        if(cacheEdges && old!=edgeCache.end()) {++result.edgeCacheHits;return old->second;}
        ++result.edgeCacheMisses;
        const double value=graph.stepCost(net,edge,view);
        if(cacheEdges) edgeCache.emplace(id,value);
        return value;
    };
    auto line=[&](GRPoint a,GRPoint b,Edges* output) {
        if(a.dieIdx!=b.dieIdx || a.layerIdx!=b.layerIdx || (a.x!=b.x && a.y!=b.y)) return jdag::infinity;
        const std::pair<GRPoint,GRPoint> key{std::min(a,b),std::max(a,b)};
        const auto old=wireCache.find(key);
        if(!output && old!=wireCache.end()) return old->second;
        double cost=0;
        const int axis=graph.model.dies[a.dieIdx]->grid.getLayerDirection(a.layerIdx);
        if(a[1-axis]!=b[1-axis]) return jdag::infinity;
        while(a!=b) {
            time.check();
            auto q=a;q[axis]+=a[axis]<b[axis]?1:-1;
            Edge edge(a,q,GREdgeType::WIRE);
            const double price=edgeCost(edge);
            if(!std::isfinite(price)) {cost=jdag::infinity;break;}
            cost+=geometric?graph.model.config.at("weights").at("wire_um").get<double>()*graph.wireUm(edge):price;
            if(output) output->insert(edge);
            a=q;
        }
        if(!output) wireCache.emplace(key,cost);
        return cost;
    };
    for(size_t id=0;id<dag.nodes.size();++id) {
        time.check();
        const auto& node=dag.nodes[id];
        choices[id].resize(total);
        result.states+=total;
        if(restrictions && !restrictions->nodes.count(int(id))) continue;
        const auto* control=restrictions?&restrictions->nodes.at(int(id)):nullptr;
        if(node.pin>=0) {
            for(int d:{0,1}) if(node.valid[d]) {
                const auto p=node.point[d];
                const int state=(d?layers[0]:0)+p.layerIdx;
                choices[id][state].cost=0;
            }
            continue;
        }
        jdag::LocalProblem problem;problem.layers=layers;
        problem.streams.resize(node.streams.size(),std::vector<jdag::StreamState>(total));
        predecessor[id].resize(node.streams.size(),std::vector<int>(total,-1));
        for(size_t stream=0;stream<node.streams.size();++stream) {
            for(size_t a=0;a<node.streams[stream].size();++a) {
                const auto arc=node.streams[stream][a];
                if(control && control->arcs.at(stream)!=int(a)) continue;
                const auto& source=dag.nodes[arc.source];
                for(int d:{0,1}) {
                    if((control && control->dies.at(stream)!=d) || (arc.die>=0 && arc.die!=d) || !node.valid[d] || !source.valid[d]) continue;
                    for(int l=0;l<layers[d];++l) {
                        const int state=(d?layers[0]:0)+l;
                        if(!std::isfinite(choices[arc.source][state].cost)) continue;
                        auto from=source.point[d],to=node.point[d];from.layerIdx=to.layerIdx=l;
                        const double value=choices[arc.source][state].cost+line(from,to,nullptr);
                        auto& best=problem.streams[stream][state];
                        if(value<best.cost) {
                            best={value,int(a)};
                            predecessor[id][stream][state]=a;
                        }
                    }
                }
            }
        }
        for(int d:{0,1}) for(int l=0;l+1<layers[d];++l) {
            auto a=node.point[d],b=a;a.layerIdx=l;b.layerIdx=l+1;
            double price=node.valid[d]?edgeCost(Edge(a,b,GREdgeType::VIA)):jdag::infinity;
            problem.vias[d].push_back(geometric && std::isfinite(price)?0:price);
        }
        if(node.site>=0 && !excluded.count({int(id),node.site})) {
            const auto& edge=graph.sites.at(node.site).transitions.front();
            problem.hbt=edgeCost(edge);
            if(geometric && std::isfinite(problem.hbt)) problem.hbt=graph.model.config.at("weights").at("hbt").get<double>();
        }
        if(control && control->mask!=3) problem.hbt=jdag::infinity;
        auto solved=jdag::solveIntervals(problem,optimized);
        result.intervals+=solved.intervals;result.maskUpdates+=solved.maskUpdates;
        choices[id]=std::move(solved.exposed);
        for(int d:{0,1}) if(!node.valid[d] || (control && control->die!=d))
            for(int l=0;l<layers[d];++l) choices[id][(d?layers[0]:0)+l].cost=jdag::infinity;
    }
    int root=-1,state=-1;
    for(int node:dag.roots) for(int s=0;s<total;++s)
        if((!restrictions || restrictions->root==node) && choices[node][s].cost<result.proxy) {
            result.proxy=choices[node][s].cost;root=node;state=s;
        }
    if(root<0) return result;
    result.restrictions.root=root;
    auto p=dag.nodes[root].point[dieOf(state,layers[0])];
    p.layerIdx=state-(p.dieIdx?layers[0]:0);
    result.route.root=p;
    Measured trace(Timing::JdagTrace);
    std::vector<std::pair<int,int>> stack{{root,state}};
    while(!stack.empty()) {
        time.check();
        const auto current=stack.back();stack.pop_back();
        const auto& node=dag.nodes[current.first];
        if(node.pin>=0) {
            result.restrictions.nodes.emplace(current.first,JointNodeControl{dieOf(current.second,layers[0]),0,{},{}});
            continue;
        }
        const auto& chosen=choices[current.first][current.second];
        if(chosen.mask==3) {
            result.route.edges.insert(graph.sites.at(node.site).transitions.front());
            result.hbtChoices.emplace_back(current.first,node.site);
        }
        for(int d:{0,1}) for(int l=chosen.low[d];l<chosen.high[d];++l) {
            auto a=node.point[d],b=a;a.layerIdx=l;b.layerIdx=l+1;
            result.route.edges.emplace(a,b,GREdgeType::VIA);
        }
        JointNodeControl selected{dieOf(current.second,layers[0]),chosen.mask,{},{}};
        for(size_t stream=0;stream<chosen.states.size();++stream) {
            const int s=chosen.states[stream],d=dieOf(s,layers[0]),l=s-(d?layers[0]:0);
            const int arcIndex=predecessor[current.first][stream][s];
            if(arcIndex<0) throw std::logic_error("Missing joint predecessor");
            selected.arcs.push_back(arcIndex);selected.dies.push_back(d);
            const auto& arc=node.streams[stream][arcIndex];
            auto a=dag.nodes[arc.source].point[d],b=node.point[d];a.layerIdx=b.layerIdx=l;
            if(!std::isfinite(line(a,b,&result.route.edges))) throw std::logic_error("Stale DAG wire");
            stack.emplace_back(arc.source,s);
        }
        result.restrictions.nodes.emplace(current.first,std::move(selected));
    }
    result.status="PROXY_SOLVED";
    return result;
}
bool normalizeJointRoute(const RoutingGraph& graph,int net,Route& route,const ResourceReadView* view) {
    Measured profile(Timing::JdagValidation);
    // Preserve compulsory physical HBTs while removing cycles through a spanning tree.
    std::map<GRPoint,GRPoint> parent;
    std::function<GRPoint(GRPoint)> find=[&](GRPoint p) {
        auto it=parent.emplace(p,p).first;
        if(it->second!=p) it->second=find(it->second);
        return it->second;
    };
    std::vector<Edge> order(route.edges.begin(),route.edges.end());
    std::stable_sort(order.begin(),order.end(),[&](const Edge& a,const Edge& b) {
        const bool fa=a.type==GREdgeType::HBT && graph.sites.at(a.site).owner==net;
        const bool fb=b.type==GREdgeType::HBT && graph.sites.at(b.site).owner==net;
        return fa>fb;
    });
    Edges tree;
    for(const auto& edge:order) {
        const auto a=find(edge.a),b=find(edge.b);
        if(a==b) {
            if(edge.type==GREdgeType::HBT && graph.sites.at(edge.site).owner==net) return false;
            continue;
        }
        parent.at(a)=b;tree.insert(edge);
    }
    std::map<GRPoint,std::set<Edge>> adj;
    adj[route.root];
    for(const auto& edge:tree) {adj[edge.a].insert(edge);adj[edge.b].insert(edge);}
    std::set<GRPoint> required;
    for(const auto& terminal:graph.terminals(net)) {
        auto hit=std::find_if(terminal.begin(),terminal.end(),[&](GRPoint q){return adj.count(q);});
        if(hit==terminal.end()) return false;
        required.insert(*hit);
    }
    for(const auto& edge:tree) if(edge.type==GREdgeType::HBT && graph.sites.at(edge.site).owner==net) {
        required.insert(edge.a);required.insert(edge.b);
    }
    std::vector<GRPoint> leaves;
    for(const auto& entry:adj) if(entry.second.size()==1) leaves.push_back(entry.first);
    for(size_t i=0;i<leaves.size();++i) {
        auto p=leaves[i];
        if(required.count(p) || adj[p].size()!=1) continue;
        const auto edge=*adj[p].begin();const auto other=edge.a==p?edge.b:edge.a;
        tree.erase(edge);adj[p].clear();adj[other].erase(edge);
        if(adj[other].size()==1) leaves.push_back(other);
    }
    route.edges.swap(tree);
    if(!required.empty()) route.root=*required.begin();
    try {graph.validate(net,route,view);}
    catch(const std::invalid_argument&) {return false;}
    return true;
}
}

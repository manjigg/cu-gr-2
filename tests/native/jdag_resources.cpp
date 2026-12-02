#include "native/CrossDieDAG.h"
#include "native/CrossDieDAGAugmentation.h"
#include "gr/PatternRoute.h"
#include "native/SparseMaze.h"
#include <iostream>
using namespace native3d;
static void require(bool condition,const char* message) {if(!condition) throw std::logic_error(message);}
static void checkCoverageValidation() {
    auto ids=[](std::initializer_list<int> values) {
        return std::make_shared<const std::vector<int>>(values);
    };
    CrossDieDAG dag;
    for(int pin:{0,1}) {
        DAGNode leaf;leaf.pin=pin;leaf.terminals=ids({pin});dag.nodes.push_back(leaf);
    }
    DAGNode first;first.terminals=ids({0,1});first.streams={{{0,-1}},{{1,-1}}};
    dag.nodes.push_back(first);
    DAGNode alternative=first;dag.nodes.push_back(alternative);dag.roots={2,3};
    dag.validate(2); // The second physical alternative reuses a checked exact partition.
    DAGNode unary;unary.terminals=ids({0,1});unary.streams={{{2,-1},{3,-1}}};
    dag.nodes.push_back(unary);dag.roots.push_back(4);dag.validate(2);
    auto rejects=[&](CrossDieDAG changed,const char* message) {
        bool failed=false;
        try {changed.validate(2);} catch(const std::logic_error&) {failed=true;}
        require(failed,message);
    };
    auto overlap=dag;overlap.nodes[3].streams[1]={{{0,-1}}};
    rejects(overlap,"memoized parent coverage must not hide overlapping streams");
    auto mixed=dag;mixed.nodes[4].streams[0].push_back({0,-1});
    rejects(mixed,"memoization must still check every alternative's coverage");
    auto cyclic=dag;cyclic.nodes[3].streams[0]={{{3,-1}}};
    rejects(cyclic,"memoization must still check every arc's topological order");
    auto absent=dag;absent.nodes[3].terminals.reset();
    rejects(absent,"missing immutable coverage must be rejected");
    auto wrong=dag;wrong.nodes[4].terminals=ids({0});
    rejects(wrong,"different immutable identities require exact content comparison");
}
int main(int argc,char** argv) {
    checkCoverageValidation();
    Parameters params(argc,argv);
    MultiDieDesign model(params,argv[1]);
    model.config["routing_mode"]="f2f_jdag";
    for(auto& die:model.config["dies"]) die["via_capacity"]=1;
    for(auto& site:model.config["bonding"]["sites"]) site["layers"]=Json::array({Json::array({"metal7","metal7"})});
    RoutingGraph graph(model);graph.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    PatternRoute::readFluteLUT();
    const auto& first=graph.sites.at(0).transitions.front();
    const auto& second=graph.sites.at(1).transitions.front();
    auto addVia=[&](Edge edge,int net) {
        Route route{edge.a,{edge}};
        for(const auto& group:graph.terminals(net)) {
            auto target=group.front();
            auto point=target.dieIdx?edge.b:edge.a;
            require(point.x==target.x && point.y==target.y,"fixture landing cell");
            while(point.layerIdx!=target.layerIdx) {
                auto next=point;next.layerIdx+=point.layerIdx<target.layerIdx?1:-1;
                route.edges.emplace(point,next,GREdgeType::VIA);point=next;
            }
        }
        return route;
    };
    auto a=addVia(first,0),b=addVia(second,1);
    auto sa=graph.prepareRoute(0,a),sb=graph.prepareRoute(1,b);
    graph.commitPrepared(0,sa);graph.commitPrepared(1,sb);
    require(graph.overflowSquared()>0,"intermediate via overflow must be observable");
    {
        const auto replacement=graph.readView(1);
        const Demand unchanged(sb->resources().begin(),sb->resources().end());
        const auto full=graph.overflowSquared(&unchanged,&replacement)-graph.overflowSquared();
        require(std::abs(graph.overflowSquaredDelta(sb,sb)-full)<1e-12,"unchanged overflow delta");
        const auto released=graph.readView(0);
        const auto before=graph.overflowSquared();
        auto smaller=graph.prepareRoute(0,addVia(second,0));
        const Demand smallerDemand(smaller->resources().begin(),smaller->resources().end());
        require(std::abs(graph.overflowSquaredDelta(sa,smaller)-
            (graph.overflowSquared(&smallerDemand,&released)-before))<1e-12,
            "sparse overflow delta equals complete resource calculation");
    }
    graph.capacityPolicy(CapacityPolicy::JDAGFinalStrict);
    const auto view=graph.readView(1);
    require(!graph.available(*sb,&view),"strict final capacity rejects overflow");
    graph.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    require(graph.available(*sb,&view),"intermediate capacity preserves physical edge");
    require(!graph.available(1,{first},&view),"HBT remains exclusive");
    graph.updateJdagPrices(1);
    require(!graph.searchPrices().empty(),"actual overflow raises negotiation prices");
    graph.release(1);graph.release(0);graph.searchPrices({});
    Deadline time(20);
    auto topology=projectTopology(graph,0);
    auto dag=buildCrossDieDAG(graph,0,*topology,2,0,nullptr,time);
    auto old=solveJointDAG(graph,0,dag,time,nullptr,true);
    auto ref=solveJointDAG(graph,0,dag,time,nullptr,false);
    require(old.proxy==ref.proxy && std::isfinite(old.proxy),"whole DAG reference equivalence");
    model.config["jdag_edge_cache"]=false;
    const auto noCache=solveJointDAG(graph,0,dag,time,nullptr,true);
    const bool sameEdges=old.route.edges.size()==noCache.route.edges.size() &&
        std::equal(old.route.edges.begin(),old.route.edges.end(),noCache.route.edges.begin(),
                   [](const Edge& a,const Edge& b){return !(a<b) && !(b<a);});
    require(old.proxy==noCache.proxy && sameEdges,
            "frozen-resource edge cache preserves proxy and complete physical trace");
    model.config["jdag_edge_cache"]=true;
    auto extended=buildCrossDieDAG(graph,0,*topology,4,1,nullptr,time);
    augmentCrossDieDAG(dag,std::move(extended),graph.terminals(0).size());
    auto augmented=solveJointDAG(graph,0,dag,time,nullptr,true);
    require(augmented.proxy<=old.proxy,"fixed-price DAG extension is monotone");
    require(normalizeJointRoute(graph,0,augmented.route,nullptr),"physical backtrace");
    graph.commit(0,augmented.route);graph.release(0);
    require(graph.demand().empty(),"complete reverse release");
    {
        model.config["enable_bounded_maze"]=false;
        model.config["enable_maze_workspace"]=false;
        auto zero=SparseMaze(graph,0,time).seed(1,false);
        model.config["jdag_maze_astar"]=true;
        model.config["enable_maze_workspace"]=true;
        auto astar=SparseMaze(graph,0,time).seed(1,false);
        require(!zero.empty() && !astar.empty(),"both maze reference searches connect the fixture");
        require(std::abs(graph.prepareRoute(0,zero.front())->cost()-
                         graph.prepareRoute(0,astar.front())->cost())<1e-9,
                "residual-layer A* lower bound agrees with zero heuristic on the fixed two-pin problem");
    }
    // Independent discrete infimal convolution for a two-level unit-L1 tree.
    for(int split=-2;split<=2;++split) {
        std::vector<double> child(17,0);
        for(int y=-8;y<=8;++y) child[y+8]=std::abs(y+3)+std::abs(y-split);
        const double minChild=*std::min_element(child.begin(),child.end());
        const auto region=unitTreeRegion({{{{-3,-3}},{{-3,-3}}},{{{split,split}},{{split,split}}}});
        for(int x=-8;x<=8;++x) {
            double reference=1e9;
            for(int y=-8;y<=8;++y) reference=std::min(reference,child[y+8]+std::abs(x-y));
            const double interval=minChild+std::max<int64_t>(0,region.low[0]-x)+std::max<int64_t>(0,x-region.high[0]);
            require(reference==interval,"unit-L1 message against direct enumeration");
        }
    }
    std::cout<<"strict/intermediate resources and DAG extension checked\n";
}

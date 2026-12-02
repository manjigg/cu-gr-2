#include "native/F2FJDAG.h"
#include "gr/PatternRoute.h"
#include <iostream>
using namespace native3d;
int main(int argc,char** argv) {
    Parameters params(argc,argv);MultiDieDesign model(params,argv[1]);
    model.config["routing_mode"]="f2f_jdag";model.config["weights"]["hbt"]=20;
    RoutingGraph high(model);high.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    PatternRoute::readFluteLUT();Deadline time(20);
    auto highTopo=projectTopology(high,0);
    const auto highDag=buildCrossDieDAG(high,0,*highTopo,5,0,nullptr,time);
    auto fewer=solveJointDAG(high,0,highDag,time,nullptr,true);
    if(!normalizeJointRoute(high,0,fewer.route,nullptr)) return 1;
    const auto fewerCost=high.prepareRoute(0,fewer.route);
    model.config["weights"]["hbt"]=0.1;
    RoutingGraph low(model);low.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    auto old=low.prepareRoute(0,fewer.route);
    low.commitPrepared(0,old);
    auto view=low.readView(0);
    auto topo=projectTopology(low,0);
    auto dag=buildCrossDieDAG(low,0,*topo,5,0,&view,time);
    auto more=solveJointDAG(low,0,dag,time,&view,true);
    model.config["jdag_dag_prefix_cache"]=false;
    const auto unshared=buildCrossDieDAG(low,0,*topo,5,0,&view,time);
    const auto reference=solveJointDAG(low,0,unshared,time,&view,true);
    if(more.proxy!=reference.proxy || dag.nodes.size()>=unshared.nodes.size()) return 1;
    model.config["jdag_dag_prefix_cache"]=true;
    auto expanded=buildCrossDieDAG(low,0,*topo,5,1,&view,time);
    const auto sharedExpanded=solveJointDAG(low,0,expanded,time,&view,true);
    model.config["jdag_dag_prefix_cache"]=false;
    const auto unsharedExpanded=buildCrossDieDAG(low,0,*topo,5,1,&view,time);
    const auto expandedReference=solveJointDAG(low,0,unsharedExpanded,time,&view,true);
    if(sharedExpanded.proxy!=expandedReference.proxy || expanded.nodes.size()>=unsharedExpanded.nodes.size()) return 1;
    model.config["jdag_dag_prefix_cache"]=true;
    if(!normalizeJointRoute(low,0,more.route,&view)) return 1;
    PreparedRoute after;
    if(!publishJdagRoute(low,0,old,more.route,after,1) ||
       after->hbtSites().size()<=old->hbtSites().size() || after->cost()>=old->cost()) return 1;
    high.commit(0,more.route);
    PreparedRoute reduced;
    const auto costly=high.prepareRoute(0,more.route);
    if(!publishJdagRoute(high,0,costly,fewer.route,reduced,1) ||
       reduced->hbtSites().size()>=costly->hbtSites().size()) return 1;
    low.release(0);high.release(0);
    if(!low.demand().empty() || !high.demand().empty()) return 1;
    if(argc>2) {
        MultiDieDesign choices(params,argv[2]);choices.config["routing_mode"]="f2f_jdag";
        RoutingGraph priced(choices);priced.capacityPolicy(CapacityPolicy::JDAGIntermediate);
        Occupancy prices;
        for(int x=0;x<3;++x) {
            GRPoint a(1,2,x,0),b(1,2,x+1,0);
            prices[priced.resourceId(Edge(a,b,GREdgeType::WIRE))]=100;
        }
        priced.searchPrices(std::move(prices));
        auto topology=projectTopology(priced,0);
        auto dag=buildCrossDieDAG(priced,0,*topology,2,0,nullptr,time);
        auto solution=solveJointDAG(priced,0,dag,time,nullptr,true);
        if(!normalizeJointRoute(priced,0,solution.route,nullptr)) return 1;
        auto prepared=priced.prepareRoute(0,solution.route);
        if(prepared->hbtSites()!=std::vector<int>{4}) return 1;
        priced.commitPrepared(0,prepared);priced.release(0);
    }
    std::cout<<"joint generation, trace, publication and reverse release: HBT quantity can grow or shrink\n";
}

#include "native/CrossDieDAG.h"
#include "gr/PatternRoute.h"
#include <iostream>
using namespace native3d;
int main(int argc,char** argv) {
    Parameters params(argc,argv);MultiDieDesign model(params,argv[1]);
    model.config["routing_mode"]="f2f_jdag";
    RoutingGraph g(model);g.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    PatternRoute::readFluteLUT();
    for(int i=2;i<argc;++i) {
        const int n=std::stoi(argv[i]);Deadline time(5);
        auto topology=projectTopology(g,n);
        auto dag=buildCrossDieDAG(g,n,*topology,4,0,nullptr,time);
        auto solved=solveJointDAG(g,n,dag,time,nullptr,true);
        std::cout<<"net="<<n<<" pins="<<g.terminals(n).size()<<" proxy="<<solved.proxy<<" nodes="<<dag.nodes.size()<<"\n";
        for(const auto& terminal:g.terminals(n)) {for(auto p:terminal) std::cout<<p.dieIdx<<","<<p.layerIdx<<","<<p.x<<","<<p.y<<" ";std::cout<<"\n";}
        try {g.validate(n,solved.route);std::cout<<"raw valid\n";}
        catch(const std::exception& e) {std::cout<<"raw invalid "<<e.what()<<"\n";}
        std::cout<<"normalized="<<normalizeJointRoute(g,n,solved.route,nullptr)<<"\n";
    }
}

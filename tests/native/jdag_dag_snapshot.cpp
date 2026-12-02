#include "native/CrossDieDAG.h"
#include "gr/PatternRoute.h"
#include <fstream>
#include <iomanip>
using namespace native3d;
int main(int argc,char** argv) try {
    if(argc!=6) throw std::invalid_argument("Usage: jdag_dag_snapshot manifest net width expansion new-output");
    if(std::ifstream(argv[5])) throw std::invalid_argument("Preserve previous snapshot");
    Parameters parameters(argc,argv);MultiDieDesign model(parameters,argv[1]);
    RoutingGraph graph(model);graph.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    PatternRoute::readFluteLUT();Deadline time(120);
    const int net=std::stoi(argv[2]);auto topology=projectTopology(graph,net);
    const auto dag=buildCrossDieDAG(graph,net,*topology,std::stoul(argv[3]),std::stoul(argv[4]),nullptr,time);
    const auto result=solveJointDAG(graph,net,dag,time,nullptr,true);
    std::ofstream output(argv[5]);output.exceptions(std::ios::failbit|std::ios::badbit);
    output<<std::setprecision(17)<<"PROXY "<<result.proxy<<'\n';
    for(size_t id=0;id<dag.nodes.size();++id) {
        const auto& node=dag.nodes[id];output<<"NODE "<<id<<' '<<node.logical<<' '<<node.pin<<' '<<node.site;
        for(int d:{0,1}) output<<' '<<node.valid[d]<<' '<<node.point[d].dieIdx<<' '<<node.point[d].layerIdx<<' '<<node.point[d].x<<' '<<node.point[d].y;
        output<<" TERMS";
#if JDAG_SHARED_TERMINALS
        for(int pin:*node.terminals) output<<' '<<pin;
#else
        for(int pin:node.terminals) output<<' '<<pin;
#endif
        output<<'\n';
        for(size_t s=0;s<node.streams.size();++s) {
            output<<"STREAM "<<id<<' '<<s;
            for(const auto& arc:node.streams[s]) output<<' '<<arc.source<<':'<<arc.die;
            output<<'\n';
        }
    }
    output<<"ROOTS";for(int id:dag.roots) output<<' '<<id;output<<'\n';
    for(const auto& e:result.route.edges) {
        output<<"EDGE "<<int(e.type)<<' '<<e.site;
        for(auto p:{e.a,e.b}) output<<' '<<p.dieIdx<<' '<<p.layerIdx<<' '<<p.x<<' '<<p.y;
        output<<'\n';
    }
    return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<std::endl;return 1;}

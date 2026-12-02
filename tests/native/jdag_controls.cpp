#include "native/CrossDieDAG.h"
#include "gr/PatternRoute.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <chrono>
#include <iomanip>
#include <boost/filesystem.hpp>
using namespace native3d;
using Clock=std::chrono::steady_clock;
static double seconds(Clock::time_point p) {return std::chrono::duration<double>(Clock::now()-p).count();}
int main(int argc,char** argv) try {
    if(argc<5 || argc>7) throw std::invalid_argument("Usage: native_jdag_controls manifest edges net_methods new-output [sample-limit] [repeat-index]");
    if(std::ifstream(argv[4])) throw std::invalid_argument("Preserve existing control output");
    const int maximum=argc>=6?std::stoi(argv[5]):16;
    const int repeat=argc>=7?std::stoi(argv[6]):1;
    if(maximum<1) throw std::invalid_argument("Invalid sample count");
    if(repeat<1) throw std::invalid_argument("Invalid repeat index");
    const boost::filesystem::path edgeDirectory=std::string(argv[4])+".routes";
    if(!boost::filesystem::create_directory(edgeDirectory)) throw std::invalid_argument("Preserve existing control edges");
    Parameters parameters(argc,argv);MultiDieDesign model(parameters,argv[1]);
    if(model.config.value("routing_mode",std::string())!="f2f_jdag") throw std::invalid_argument("Controls require an actual JDAG source run");
    RoutingGraph graph(model);graph.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    PatternRoute::readFluteLUT();
    std::set<int> routed;std::ifstream methods(argv[3]);std::string line;
    std::getline(methods,line);
    if(line!="net_id\tmethod\treason") throw std::invalid_argument("Unexpected method table");
    while(std::getline(methods,line)) {
        std::istringstream in(line);int net;std::string method;
        if(!(in>>net>>method) || net<0 || size_t(net)>=model.nets.size()) throw std::invalid_argument("Bad source inventory");
        if(method!="unrouted") routed.insert(net);
    }
    std::vector<Route> routes(model.nets.size(),Route{{0,0,0},{}});
    std::ifstream input(argv[2]);std::getline(input,line);
    if(line!="net_id\ttype\tsite_id\td0\tl0\tx0\ty0\td1\tl1\tx1\ty1\twire_um")
        throw std::invalid_argument("Unexpected physical edge table");
    while(std::getline(input,line)) {
        std::istringstream in(line);int n,s,da,la,xa,ya,db,lb,xb,yb;double length;std::string type,extra;
        if(!(in>>n>>type>>s>>da>>la>>xa>>ya>>db>>lb>>xb>>yb>>length) || in>>extra || !routed.count(n))
            throw std::invalid_argument("Bad source physical edge");
        const auto kind=type=="WIRE"?GREdgeType::WIRE:type=="VIA"?GREdgeType::VIA:type=="HBT"?GREdgeType::HBT:
            throw std::invalid_argument("Bad source edge kind");
        if(!routes[n].edges.emplace(GRPoint(da,la,xa,ya),GRPoint(db,lb,xb,yb),kind,s).second)
            throw std::invalid_argument("Repeated source physical edge");
    }
    std::vector<PreparedRoute> summaries(routes.size());
    std::vector<int> buckets[4];
    for(int net:routed) {
        auto& route=routes[net];const auto& pins=graph.terminals(net);
        if(route.edges.empty()) {
            bool found=false;
            for(auto ap:pins.front()) if(std::all_of(pins.begin(),pins.end(),[&](const std::vector<GRPoint>& p) {
                return std::find(p.begin(),p.end(),ap)!=p.end();
            })) {route.root=ap;found=true;break;}
            if(!found) throw std::invalid_argument("Missing singleton source access");
        } else route.root=route.edges.begin()->a;
        graph.commit(net,route);summaries[net]=graph.prepareRoute(net,route);
        bool cross=false;for(const auto& pin:pins) cross|=pin.front().dieIdx!=pins.front().front().dieIdx;
        if(cross) buckets[pins.size()<=2?0:pins.size()<=4?1:pins.size()<=16?2:3].push_back(net);
    }
    std::vector<int> selected;
    for(size_t at=0;selected.size()<size_t(maximum);++at) {
        bool any=false;
        for(auto& bucket:buckets) if(at<bucket.size() && selected.size()<size_t(maximum)) {
            selected.push_back(bucket[at]);any=true;
        }
        if(!any) break;
    }
    std::sort(selected.begin(),selected.end());
    Json report={{"source_connected_nets",routed.size()},{"source_total_nets",routes.size()},
        {"source_overflow_squared",graph.overflowSquared()},{"price_snapshot","zero nonnegative resource prices"},
        {"capacity_policy","JDAGIntermediate, HBT hard constraints retained"},
        {"sampling","first Net IDs round robin across pin-count buckets 2,3-4,5-16,>16"},
        {"repeat",repeat},{"comparison_tolerance","1e-9*(1+abs(reference or sequential))"},{"rows",Json::array()}};
    const auto width=size_t(integer(model.config.value("jdag_portal_width",Json(4))));
    size_t comparisons=0;
    for(int net:selected) {
        const auto view=graph.readView(net);
        try {
            Deadline buildTime(60);auto topology=projectTopology(graph,net);
            auto dag=buildCrossDieDAG(graph,net,*topology,width,0,&view,buildTime);
            auto fixed=buildCrossDieDAG(graph,net,*topology,1,0,&view,buildTime);
            std::map<std::string,double> proxies;
            const std::vector<std::string> variants=repeat%2?std::vector<std::string>{"reference","optimized","sequential","fixed_portal"}:
                std::vector<std::string>{"optimized","reference","fixed_portal","sequential"};
            for(const std::string variant:variants) {
                Json row={{"net_id",net},{"pins",graph.terminals(net).size()},{"variant",variant},
                          {"dag_nodes",variant=="fixed_portal"?fixed.nodes.size():dag.nodes.size()}};
                const auto begin=Clock::now();
                try {
                    Deadline time(60);JointDAGResult result;
                    if(variant=="sequential") {
                        const auto geometry=solveJointDAG(graph,net,dag,time,&view,true,{},true);
                        if(std::isfinite(geometry.proxy))
                            result=solveJointDAG(graph,net,dag,time,&view,true,{},false,&geometry.restrictions);
                    } else result=solveJointDAG(graph,net,variant=="fixed_portal"?fixed:dag,time,&view,variant!="reference");
                    row["solve_seconds"]=seconds(begin);row["proxy"]=std::isfinite(result.proxy)?Json(result.proxy):Json(nullptr);
                    row["status"]=std::isfinite(result.proxy)?"PROXY_SOLVED":"NO_DAG_ROUTE";
                    if(std::isfinite(result.proxy)) {
                        proxies[variant]=result.proxy;
                        const bool valid=normalizeJointRoute(graph,net,result.route,&view);
                        row["physical_valid"]=valid;
                        if(valid) {
                            const auto prepared=graph.prepareRoute(net,result.route);
                            row["physical_cost"]=prepared->cost();row["wirelength_um"]=prepared->wirelength();
                            row["vias"]=prepared->vias();row["hbt"]=prepared->hbtSites().size();
                            row["hbt_sites"]=prepared->hbtSites();
                            row["capacity_feasible"]=graph.strictAvailable(*prepared,&view);
                            const auto file=edgeDirectory/(std::to_string(net)+"-"+variant+".tsv");
                            std::ofstream edges(file.string());edges.exceptions(std::ios::failbit|std::ios::badbit);
                            edges<<"net_id\ttype\tsite_id\td0\tl0\tx0\ty0\td1\tl1\tx1\ty1\twire_um\n"<<std::setprecision(17);
                            for(const auto& e:result.route.edges) {
                                edges<<net<<'\t'<<(e.type==GREdgeType::WIRE?"WIRE":e.type==GREdgeType::VIA?"VIA":"HBT")<<'\t'<<e.site;
                                for(auto p:{e.a,e.b}) edges<<'\t'<<p.dieIdx<<'\t'<<p.layerIdx<<'\t'<<p.x<<'\t'<<p.y;
                                edges<<'\t'<<(e.type==GREdgeType::WIRE?graph.wireUm(e):0)<<'\n';
                            }
                            row["candidate_edges"]=file.string();
                        }
                    }
                } catch(const SearchTimeout&) {row["status"]="SEARCH_LIMIT";row["solve_seconds"]=seconds(begin);}
                report["rows"].push_back(std::move(row));
            }
            if(proxies.count("reference") && proxies.count("optimized")) {
                const double tolerance=1e-9*(1+std::abs(proxies.at("reference")));
                if(std::abs(proxies.at("reference")-proxies.at("optimized"))>tolerance)
                    throw std::logic_error("Reference and optimized proxies disagree");
                ++comparisons;
            }
            if(proxies.count("optimized") && proxies.count("sequential") &&
               proxies.at("optimized")>proxies.at("sequential")+1e-9*(1+std::abs(proxies.at("sequential"))))
                throw std::logic_error("Joint search lost a complete sequential feasible proxy");
        } catch(const SearchTimeout&) {report["rows"].push_back({{"net_id",net},{"status","DAG_BUILD_TIMEOUT"}});}
          catch(const DAGWorkLimit&) {report["rows"].push_back({{"net_id",net},{"status","DAG_NODE_LIMIT"}});}
    }
    for(int net:routed) graph.release(net);
    if(!graph.demand().empty()) throw std::logic_error("Source ledger not restored to empty");
    report["complete_proxy_comparisons"]=comparisons;report["resource_keys_after_release"]=graph.demand().size();
    std::ofstream output(argv[4]);output.exceptions(std::ios::failbit|std::ios::badbit);output<<report.dump(2)<<'\n';
    return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<std::endl;return 1;}

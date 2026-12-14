#include "GuideOutput.h"
#include "gr/GlobalRouter.h"
#include <algorithm>
#include <exception>
#include <sstream>
#include <thread>

namespace native3d {
static std::ofstream outputFile(const std::string& dir,const std::string& name) {
    std::ofstream os;
    os.exceptions(std::ios::failbit|std::ios::badbit);
    os.open(dir+"/"+name);
    return os;
}
namespace {
struct GuideParams {
    int expand=0;
    bool along=false,strict=false;
    double spare=0;
    bool edgeLog=true;
    bool hbtFootprint=false;
    // Targeted patch around every HBT landing cell: add a (2k+1)^2 box on
    // the landing layer and the layer below, leaving the GR route untouched.
    int hbtLanding=0;
};
// Per-net output.  Everything below depends only on the net's route and the
// immutable design/grid, so nets can be rendered in parallel and then written
// in net order; the resulting files are byte-identical to the serial writer.
struct NetOutput {
    std::string top,bottom,components,hbt,edges;
    double length[2]={0,0};
    size_t vias=0,assignments=0;
    std::vector<int> sites;
    int pinArea=0,wireArea=0;
};
void renderNet(const RoutingGraph& g,const Route& tree,int netId,const GuideParams& gp,NetOutput& out) {
    if(gp.edgeLog) out.edges.reserve(tree.edges.size()*48);
    std::ostringstream edgeStream;
    if(gp.edgeLog) edgeStream.precision(17);
    std::map<GRPoint,std::vector<Edge>> adj;
    adj[tree.root];
    for(const auto& e:tree.edges) {
        auto& a=adj[e.a];auto& b=adj[e.b];
        double um=0;
        if(e.type!=GREdgeType::HBT) {
            a.push_back(e);b.push_back(e);
            if(e.type==GREdgeType::WIRE) {um=g.wireUm(e);out.length[e.a.dieIdx]+=um;}
            else ++out.vias;
        }
        if(gp.edgeLog) {
            edgeStream<<netId<<'\t'<<(e.type==GREdgeType::WIRE?"WIRE":e.type==GREdgeType::VIA?"VIA":"HBT")<<'\t'<<e.site;
            for(auto p:{e.a,e.b}) edgeStream<<'\t'<<p.dieIdx<<'\t'<<p.layerIdx<<'\t'<<p.x<<'\t'<<p.y;
            edgeStream<<'\t'<<um<<'\n';
        }
    }
    std::map<GRPoint,int> group;
    std::vector<std::shared_ptr<GRTreeNode>> roots;
    for(const auto& item:adj) if(!group.count(item.first)) {
        int id=roots.size();
        auto root=std::make_shared<GRTreeNode>(item.first);
        roots.push_back(root);group.emplace(item.first,id);
        std::vector<std::shared_ptr<GRTreeNode>> stack{root};
        while(!stack.empty()) {
            auto p=stack.back();stack.pop_back();
            for(const auto& edge:adj.at(*p)) {
                auto q=(*p==edge.a?edge.b:edge.a);
                if(!group.emplace(q,id).second) continue;
                auto child=std::make_shared<GRTreeNode>(q);
                p->attach(child,edge.type);stack.push_back(child);
            }
        }
    }
    std::vector<Json> desc(roots.size());
    std::vector<std::vector<std::vector<GRPoint>>> pins(roots.size());
    for(size_t i=0;i<roots.size();++i) {
        auto& c=desc[i];
        int d=roots[i]->dieIdx;
        // 独立命名使同一逻辑网在单 Die 的不同连通分量不会被详细布线器短接。
        c["name"]="NC3D_"+std::to_string(netId)+"_"+std::to_string(i);
        c["net_id"]=netId;c["die"]=d;
        c["local_net"]=g.model.nets[netId].localNet[d]<0?std::string():g.model.dies[d]->design->getAllNets().at(g.model.nets[netId].localNet[d]).getName();
        c["pins"]=Json::array();c["landings"]=Json::array();
    }
    size_t ordinal=0;
    for(int d=0;d<2;++d) for(const auto& pin:g.model.nets[netId].pins) if(pin.die==d && !pin.mappingPort) {
        const auto& ap=g.terminals(netId).at(ordinal++);
        auto hit=std::find_if(ap.begin(),ap.end(),[&](GRPoint p){return group.count(p);});
        if(hit==ap.end()) throw std::logic_error("Unreachable output terminal");
        const auto& die=*g.model.dies[d]->design;
        auto i=group.at(*hit);
        pins[i].push_back({*hit});
        desc[i]["pins"].push_back({pin.original.pinIndex<0?"PIN":die.instance(pin.original.instanceIndex).getName(),die.pinName(pin.original)});
    }
    std::vector<std::vector<GRPoint>> landingPoints(roots.size());
    for(const auto& edge:tree.edges) if(edge.type==GREdgeType::HBT) {
        const auto& s=g.sites.at(edge.site); out.sites.push_back(s.id);++out.assignments;
        out.hbt+=std::to_string(netId);out.hbt+='\t';out.hbt+=std::to_string(s.id);
        out.hbt+='\t';out.hbt+=std::to_string(s.bonded[0]);out.hbt+='\t';out.hbt+=std::to_string(s.bonded[1]);
        for(auto p:{edge.a,edge.b}) {
            int d=p.dieIdx,i=group.at(p);
            Json landing;
            landing["id"]=s.id;landing["name"]="NC3DH_"+std::to_string(netId)+"_"+std::to_string(s.id);
            landing["xy"]=s.local[d];landing["layer"]=g.model.dies[d]->grid.getLayerName(p.layerIdx);
            if(gp.hbtFootprint) {
                landing["additional_reservations"]=Json::array();
                for(const auto& r:g.resources({edge})) {
                    const auto loc=g.location(r.first);
                    if(loc.type==GREdgeType::HBT || loc.die!=d) continue;
                    landing["additional_reservations"].push_back({
                        {"kind",loc.type==GREdgeType::WIRE?"WIRE":"VIA"},{"layer",loc.layer},
                        {"x",loc.x},{"y",loc.y},{"demand",r.second}});
                }
            }
            desc[i]["landings"].push_back(landing);pins[i].push_back({p});
            landingPoints[i].push_back(p);
            out.hbt+='\t';out.hbt+=std::to_string(s.local[d][0]);out.hbt+='\t';out.hbt+=std::to_string(s.local[d][1]);
            out.hbt+='\t';out.hbt+=landing["layer"].get<std::string>();out.hbt+='\t';
            out.hbt+=desc[i]["name"].get<std::string>();
        }
        out.hbt+='\t';out.hbt+=(s.owner>=0?'1':'0');out.hbt+='\n';
    }
    for(size_t i=0;i<roots.size();++i) {
        const auto name=desc[i]["name"].get<std::string>();
        int d=roots[i]->dieIdx;
        const auto& grid=g.model.dies[d]->grid;
        GRNet local(netId,name,pins[i],roots[i]);
        std::vector<std::pair<int,utils::BoxT<int>>> guides;
        GlobalRouter::componentGuides(grid,g.parameters(),local,guides,out.pinArea,out.wireArea);
        for(const auto& pin:pins[i]) for(auto p:pin) guides.emplace_back(p.layerIdx,utils::BoxT<int>(p.x,p.y));
        if(gp.hbtLanding>0) {
            // Detailed-aware HBT landing patch: give the detailed router room
            // around the landing cell on the top metal and the layer below.
            const int sx=int(grid.getSize(0)),sy=int(grid.getSize(1));
            for(const GRPoint& point:landingPoints[i]) {
                const int lowLayer=std::max(1,point.layerIdx-1);
                for(int layer=point.layerIdx;layer>=lowLayer;--layer) {
                    const int loX=std::max(0,point.x-gp.hbtLanding);
                    const int hiX=std::min(sx-1,point.x+gp.hbtLanding);
                    const int loY=std::max(0,point.y-gp.hbtLanding);
                    const int hiY=std::min(sy-1,point.y+gp.hbtLanding);
                    guides.emplace_back(layer,utils::BoxT<int>(loX,loY,hiX,hiY));
                }
            }
        }
        if(gp.expand>0) {
            // Give the detailed router freedom around the global route,
            // but only into adjacent gcells whose track edges still have
            // spare capacity.  The global route and its cost are
            // unchanged; only the guide region grows.  Expansion is
            // perpendicular to the layer's preferred direction; the
            // optional along-axis expansion also extends the wire ends.
            const int sx=int(grid.getSize(0)),sy=int(grid.getSize(1));
            for(auto& guide:guides) {
                const int layer=guide.first;
                auto& box=guide.second;
                const unsigned dir=grid.getLayerDirection(layer);
                auto expand=[&](int axis) {
                    auto& interval=box[axis];
                    const int limit=(axis==0?sx:sy);
                    const int other=1-axis;
                    for(int side=-1;side<=1;side+=2) {
                        for(int step=0;step<gp.expand;++step) {
                            const int boundary=(side<0?interval.low-1:interval.high+1);
                            if(boundary<0 || boundary>=limit) break;
                            const int lo=box[other].low,hi=box[other].high;
                            const int samples=gp.strict
                                ? hi-lo+1 : std::min(8,hi-lo+1);
                            bool spare=true;
                            for(int s=0;s<samples && spare;++s) {
                                const int pos=gp.strict
                                    ? lo+s
                                    : lo+(int)((int64_t)(hi-lo)*s/std::max(1,samples-1));
                                const int x=(axis==0?boundary:pos);
                                const int y=(axis==1?boundary:pos);
                                if(x>=sx-1 || y>=sy-1) { spare=false; break; }
                                const auto edge=grid.getEdge(layer,x,y);
                                if(edge.getResource() <
                                   gp.spare*edge.capacity + 1e-9)
                                    spare=false;
                            }
                            if(!spare) break;
                            interval.low=std::min(interval.low,boundary);
                            interval.high=std::max(interval.high,boundary);
                        }
                    }
                };
                expand(1-int(dir));
                if(gp.along) expand(int(dir));
            }
        }
        std::set<std::array<DBU,5>> unique;
        for(const auto& box:guides) unique.insert({{grid.getGridline(0,box.second.x.low),
            grid.getGridline(1,box.second.y.low),grid.getGridline(0,box.second.x.high+1),
            grid.getGridline(1,box.second.y.high+1),box.first}});
        auto& os=d?out.bottom:out.top;
        os+=name;os+="\n(\n";
        for(const auto& b:unique) {
            os+=std::to_string(b[0]);os+=' ';os+=std::to_string(b[1]);os+=' ';
            os+=std::to_string(b[2]);os+=' ';os+=std::to_string(b[3]);os+=' ';
            os+=grid.getLayerName(b[4]);os+='\n';
        }
        os+=")\n";
        out.components+=desc[i].dump();out.components+='\n';
    }
    if(gp.edgeLog) out.edges=edgeStream.str();
}
}
Json writeSolution(const RoutingGraph& g,const std::vector<Route>& routes,const std::string& dir,
                   const std::vector<bool>* selected,int hbtLandingOverride,
                   int guideExpandOverride) {
    GuideParams gp;
    gp.expand=guideExpandOverride>=0?guideExpandOverride:
        g.model.config.value("guide_expand_gcells", 0);
    gp.along=g.model.config.value("guide_expand_along", false);
    gp.strict=g.model.config.value("guide_expand_strict", false);
    gp.spare=g.model.config.value("guide_expand_spare_fraction", 0.0);
    // route_edges.tsv is an audit dump of every tree edge.  It is not read by
    // the detailed flow or by the provenance check, so timed runs may disable
    // it; the guides, components and HBT assignment are unchanged.
    gp.edgeLog=g.model.config.value("enable_route_edges_log", true);
    gp.hbtFootprint=g.model.config.value("enable_hbt_footprint", false);
    gp.hbtLanding=std::max(0,g.model.config.value("guide_hbt_landing_patch_gcells", Json(0)).get<int>());
    if(hbtLandingOverride>=0) gp.hbtLanding=hbtLandingOverride;
    const int threads=std::max(1,g.model.config.value("guide_output_threads", Json(1)).get<int>());
    auto top=outputFile(dir,"top.guide"),bottom=outputFile(dir,"bottom.guide");
    auto hbt=outputFile(dir,"hbt_assignment.tsv"),components=outputFile(dir,"components.jsonl");
    auto treeLog=outputFile(dir,"route_edges.tsv");
    hbt<<"net_id\tsite_id\tbond_x\tbond_y\ttop_x\ttop_y\ttop_layer\ttop_component\tbottom_x\tbottom_y\tbottom_layer\tbottom_component\tfixed\n";
    if(gp.edgeLog) treeLog<<"net_id\ttype\tsite_id\td0\tl0\tx0\ty0\td1\tl1\tx1\ty1\twire_um\n";
    treeLog.precision(17);
    double length[2]={0,0};
    size_t vias=0,assignments=0;
    std::set<int> usedSites;
    int pinArea=0,wireArea=0;
    const size_t chunkSize=4096;
    std::vector<int> ids;
    std::vector<NetOutput> outs;
    for(size_t begin=0;begin<g.model.nets.size();begin+=chunkSize) {
        const size_t end=std::min(begin+chunkSize,g.model.nets.size());
        ids.clear();
        for(size_t i=begin;i<end;++i) {
            const auto& net=g.model.nets[i];
            if(selected && !selected->at(net.id)) continue;
            ids.push_back(net.id);
        }
        outs.clear();outs.resize(ids.size());
        if(threads==1 || ids.size()<2) {
            for(size_t k=0;k<ids.size();++k)
                renderNet(g,routes.at(ids[k]),ids[k],gp,outs[k]);
        } else {
            std::vector<std::exception_ptr> errors(threads);
            std::vector<std::thread> workers;
            const size_t per=(ids.size()+threads-1)/threads;
            for(int t=0;t<threads;++t) {
                const size_t lo=std::min(ids.size(),per*size_t(t));
                const size_t hi=std::min(ids.size(),lo+per);
                if(lo>=hi) continue;
                workers.emplace_back([&,t,lo,hi]() {
                    try {
                        for(size_t k=lo;k<hi;++k)
                            renderNet(g,routes.at(ids[k]),ids[k],gp,outs[k]);
                    } catch(...) {
                        errors[t]=std::current_exception();
                    }
                });
            }
            for(auto& worker:workers) worker.join();
            for(auto& error:errors) if(error) std::rethrow_exception(error);
        }
        for(auto& out:outs) {
            top<<out.top;bottom<<out.bottom;components<<out.components;hbt<<out.hbt;
            if(gp.edgeLog) treeLog<<out.edges;
            length[0]+=out.length[0];length[1]+=out.length[1];
            vias+=out.vias;assignments+=out.assignments;
            for(int site:out.sites) usedSites.insert(site);
            pinArea+=out.pinArea;wireArea+=out.wireArea;
        }
    }
    top.close();bottom.close();hbt.close();components.close();treeLog.close();
    Json out;
    out["wire_um_by_die"]={length[0],length[1]};out["wirelength_um"]=length[0]+length[1];
    out["via_count"]=vias;out["used_hbt"]=usedSites.size();out["hbt_assignments"]=assignments;
    double overflow[3]={};
    for(const auto& r:g.demand()) overflow[static_cast<int>(g.location(r.first).type)]+=std::max(0.,r.second-g.capacity(r.first));
    out["wire_overflow"]=overflow[0];out["via_capacity_overflow"]=overflow[1];out["hbt_capacity_overflow"]=overflow[2];
    out["pin_patch_area"]=pinArea;out["wire_patch_area"]=wireArea;
    return out;
}
}

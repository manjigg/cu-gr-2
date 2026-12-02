#include "Profile.h"
#include "CrossDieDAG.h"
#include <numeric>

namespace native3d {
namespace {
DAGNode position(const RoutingGraph& graph,XY xy,int logical) {
    DAGNode node;node.logical=logical;
    for(int d:{0,1}) {
        const auto& die=*graph.model.dies[d];
        for(int axis:{0,1}) {
            const auto localAxis=die.transform.axes[axis];
            const int64_t value=(xy[axis]-die.transform.offset[axis])*die.transform.signs[axis];
            // A geometric skeleton may lie between local DBU. Map to containing GCell.
            const auto& lines=die.design->getGridlines()[localAxis];
            if(value<lines.front()*die.transform.scale || value>lines.back()*die.transform.scale) break;
            node.point[d][localAxis]=graph.cell(d,localAxis,static_cast<int64_t>(std::floor(double(value)/die.transform.scale)));
            if(axis==1) node.valid[d]=true;
        }
    }
    return node;
}
DAGNode portal(const RoutingGraph& graph,int site,int logical) {
    DAGNode node;node.logical=logical;node.site=site;node.valid={{true,true}};
    const auto edge=graph.sites.at(site).transitions.front();
    node.point={{edge.a,edge.b}};
    for(auto& p:node.point) p.layerIdx=0;
    return node;
}
}
void CrossDieDAG::validate(size_t count) const {
    using Partition=std::vector<const std::vector<int>*>;
    std::map<const std::vector<int>*,std::vector<Partition>> checked;
    auto equal=[](const DAGTerminalSet& a,const DAGTerminalSet& b) {
        return a && b && (a==b || *a==*b);
    };
    for(size_t id=0;id<nodes.size();++id) {
        const auto& node=nodes[id];
        if(!node.terminals) throw std::logic_error("Missing DAG terminal coverage");
        for(int d:{0,1}) if(node.valid[d] && node.point[d].dieIdx!=d)
            throw std::logic_error("DAG position lost physical die identity");
        if(node.pin>=0) {
            if(!node.streams.empty() || node.terminals->size()!=1 || node.terminals->front()!=node.pin)
                throw std::logic_error("Invalid terminal DAG leaf");
            continue;
        }
        Partition partition;
        for(const auto& stream:node.streams) {
            if(stream.empty()) throw std::logic_error("Empty mandatory DAG stream");
            if(stream.front().source<0 || size_t(stream.front().source)>=id)
                throw std::logic_error("Cyclic DAG or inconsistent alternative coverage");
            const auto& coverage=nodes.at(stream.front().source).terminals;
            for(const auto& arc:stream)
                if(arc.source<0 || size_t(arc.source)>=id || !equal(nodes[arc.source].terminals,coverage))
                    throw std::logic_error("Cyclic DAG or inconsistent alternative coverage");
            partition.push_back(coverage.get());
        }
        if(partition.size()==1) {
            if(partition.front()!=node.terminals.get() && *partition.front()!=*node.terminals)
                throw std::logic_error("DAG coverage mismatch");
            continue;
        }
        // All arcs above are checked even when an immutable partition was checked
        // at another physical position. The memo uses exact identities, no hashes.
        auto& known=checked[node.terminals.get()];
        if(std::find(known.begin(),known.end(),partition)!=known.end()) continue;
        std::set<int> required;
        for(const auto* coverage:partition) for(int p:*coverage)
            if(!required.insert(p).second) throw std::logic_error("Overlapping mandatory streams");
        if(std::vector<int>(required.begin(),required.end())!=*node.terminals) throw std::logic_error("DAG coverage mismatch");
        known.push_back(std::move(partition));
    }
    std::vector<int> all(count);std::iota(all.begin(),all.end(),0);
    for(int root:roots) if(*nodes.at(root).terminals!=all) throw std::logic_error("Missing root terminals");
}
CrossDieDAG buildCrossDieDAG(const RoutingGraph& g,int net,const ProjectedTopology& topo,size_t width,
                            unsigned expansion,const ResourceReadView* view,const Deadline& time) {
    Measured profile(Timing::JdagDAG);
    CrossDieDAG dag;dag.expansion=expansion;
    const auto& pins=g.terminals(net);
    dag.requiredTerminals=pins.size();
    std::vector<int> compulsory;
    for(const auto& site:g.sites) if(site.second.owner==net && !site.second.transitions.empty()) compulsory.push_back(site.first);
    dag.requiredTerminals+=2*compulsory.size();
    bool cross=false;
    const int die=pins.front().front().dieIdx;
    for(const auto& group:pins) for(auto ap:group) cross|=ap.dieIdx!=die;
    const int maxNodes=integer(g.model.config.value("jdag_max_nodes",Json(250000)));
    if(maxNodes<1) throw std::invalid_argument("Invalid DAG node work budget");
    auto push=[&](DAGNode node) {
        if(dag.nodes.size()>=size_t(maxNodes)) throw DAGWorkLimit();
        dag.nodes.push_back(std::move(node));return int(dag.nodes.size()-1);
    };
    const bool reuse=g.model.config.value("jdag_dag_prefix_cache",true);
    // Only OR alternatives of the same covered subtree share these prefixes.
    // The source ID fixes its entire logical coverage; no necessary streams merge.
    std::map<std::tuple<int,int,int,int,int>,int> bends;
    std::map<std::tuple<int,int,int,int>,int> gates;
    std::map<std::pair<int,int>,int> sequences;
    auto routeLeg=[&](int source,const DAGNode& dest,int first,int onlyDie) {
        std::vector<DAGArc> tails;
        for(int d:{0,1}) {
            if((onlyDie>=0 && d!=onlyDie) || !dag.nodes[source].valid[d] || !dest.valid[d]) continue;
            const auto from=dag.nodes[source].point[d],to=dest.point[d];
            if(from.x==to.x || from.y==to.y) {
                tails.push_back({source,d});
                continue;
            }
            DAGNode bend; bend.logical=dest.logical;bend.valid[d]=true;
            bend.point[d]=from;bend.point[d].layerIdx=0;bend.point[d][first]=to[first];
            const auto key=std::make_tuple(source,dest.logical,d,bend.point[d].x,bend.point[d].y);
            const auto cached=bends.find(key);
            if(reuse && cached!=bends.end()) {tails.push_back({cached->second,d});continue;}
            bend.terminals=dag.nodes[source].terminals;
            bend.streams={{{source,d}}};
            int current=push(std::move(bend));
            if(reuse) bends.emplace(key,current);
            tails.push_back({current,d});
        }
        return tails;
    };
    std::set<XY> visited;
    struct Family {std::vector<int> ids;DAGTerminalSet coverage;MedianRegion region;};
    int logical=0;
    std::vector<Family> terminalFamilies(pins.size()),fixedFamilies;
    std::function<Family(XY)> build=[&](XY xy) {
        time.check();visited.insert(xy);
        const int identity=logical++;
        std::vector<Family> children;
        std::vector<MedianRegion> regions;
        const auto terms=topo.projection.find(xy);
        if(terms!=topo.projection.end()) for(int pin:terms->second) {
            Family terminal;terminal.coverage=std::make_shared<const std::vector<int>>(std::initializer_list<int>{pin});
            terminal.region={g.center(pins[pin].front()),g.center(pins[pin].front())};
            for(auto ap:pins[pin]) {
                DAGNode leaf;leaf.logical=logical++;leaf.pin=pin;
                leaf.point[ap.dieIdx]=ap;leaf.valid[ap.dieIdx]=true;leaf.terminals=terminal.coverage;
                const int access=push(std::move(leaf));
                DAGNode landing;
                landing.logical=logical++;
                landing.point[ap.dieIdx]=ap;landing.point[ap.dieIdx].layerIdx=0;
                landing.valid[ap.dieIdx]=true;landing.terminals=terminal.coverage;
                landing.streams={{{access,ap.dieIdx}}};
                terminal.ids.push_back(push(std::move(landing)));
            }
            terminalFamilies[pin]=terminal;
            regions.push_back(terminal.region);children.push_back(std::move(terminal));
        }
        auto adjacency=topo.adjacent.find(xy);
        if(adjacency!=topo.adjacent.end()) for(XY next:adjacency->second) if(!visited.count(next)) {
            auto child=build(next);regions.push_back(child.region);children.push_back(std::move(child));
        }
        if(xy==topo.projection.begin()->first) for(size_t i=0;i<compulsory.size();++i) {
            const auto& edge=g.sites.at(compulsory[i]).transitions.front();
            auto gate=portal(g,compulsory[i],logical++);
            std::vector<int> fixedCoverage;
            for(int d:{0,1}) {
                const int obligation=int(pins.size()+2*i+d);
                DAGNode leaf;leaf.logical=logical++;leaf.pin=obligation;
                leaf.point[d]=d?edge.b:edge.a;leaf.valid[d]=true;
                leaf.terminals=std::make_shared<const std::vector<int>>(std::initializer_list<int>{obligation});
                gate.streams.push_back({{push(std::move(leaf)),d}});
                fixedCoverage.push_back(obligation);
            }
            gate.terminals=std::make_shared<const std::vector<int>>(std::move(fixedCoverage));
            Family fixed;
            fixed.region={g.sites.at(compulsory[i]).bonded,g.sites.at(compulsory[i]).bonded};
            fixed.coverage=gate.terminals;fixed.ids={push(std::move(gate))};
            fixedFamilies.push_back(fixed);
            children.push_back(std::move(fixed));regions.push_back(children.back().region);
        }
        Family result;
        if(children.size()==1) result.coverage=children.front().coverage;
        else {
            std::vector<int> coverage;
            for(const auto& child:children) coverage.insert(coverage.end(),child.coverage->begin(),child.coverage->end());
            std::sort(coverage.begin(),coverage.end());
            result.coverage=std::make_shared<const std::vector<int>>(std::move(coverage));
        }
        result.region=regions.empty()?MedianRegion{xy,xy}:unitTreeRegion(regions);
        std::vector<DAGNode> positions{position(g,xy,identity)};
        PortalCandidates portals;
        if(cross) {
            portals=hbtCandidates(g,net,result.region,width,view,time);
            dag.portalVisited+=portals.visited;dag.portalIncluded+=portals.sites.size();
            dag.blocked.insert(portals.blocked.begin(),portals.blocked.end());
            dag.portalTruncations+=portals.truncated;
            for(int site:portals.sites) positions.push_back(portal(g,site,identity));
        }
        if(expansion>0) {
            const auto ordinary=positions.front();
            for(int d:{0,1}) if(ordinary.valid[d]) for(int axis:{0,1}) for(int sign:{-1,1}) {
                auto shifted=ordinary;shifted.valid[1-d]=false;shifted.point[d][axis]+=sign;
                if(g.validPoint(shifted.point[d])) positions.push_back(std::move(shifted));
            }
        }
        for(auto target:positions) {
            time.check();
            bool complete=true;
            for(const auto& child:children) {
                std::vector<DAGArc> stream;
                for(int source:child.ids) {
                    for(int first:{0,1}) {
                        auto tails=routeLeg(source,target,first,-1);
                        stream.insert(stream.end(),tails.begin(),tails.end());
                    }
                    // Portals inside a branch are path-specific logical occurrences.
                    for(int site:portals.sites) {
                        auto gate=portal(g,site,identity);
                        gate.terminals=dag.nodes[source].terminals;
                        for(int first:{0,1}) {
                            const auto key=std::make_tuple(source,identity,site,first);
                            const auto cached=gates.find(key);
                            int middle;
                            if(reuse && cached!=gates.end()) middle=cached->second;
                            else {
                                auto ends=routeLeg(source,gate,first,-1);
                                if(ends.empty()) continue;
                                gate.streams={ends};middle=push(gate);
                                if(reuse) gates.emplace(key,middle);
                            }
                            for(int last:{0,1}) {
                                auto tails=routeLeg(middle,target,last,-1);
                                stream.insert(stream.end(),tails.begin(),tails.end());
                            }
                        }
                    }
                    if(expansion>0 && portals.sites.size()>1) {
                        // A logical portal sequence can cross more than once. Every gateway
                        // may also stay on its current die; the sequence never fixes HBT use.
                        int current=source;
                        const auto key=std::make_pair(source,identity);
                        const auto cached=sequences.find(key);
                        if(reuse && cached!=sequences.end()) current=cached->second;
                        else {for(int site:portals.sites) {
                            auto gate=portal(g,site,identity);
                            gate.terminals=dag.nodes[current].terminals;
                            std::vector<DAGArc> ends;
                            for(int first:{0,1}) {
                                auto a=routeLeg(current,gate,first,-1);
                                ends.insert(ends.end(),a.begin(),a.end());
                            }
                            if(ends.empty()) break;
                            gate.streams={ends};current=push(std::move(gate));
                        }
                        if(reuse) sequences.emplace(key,current);}
                        for(int first:{0,1}) {
                            auto a=routeLeg(current,target,first,-1);
                            stream.insert(stream.end(),a.begin(),a.end());
                        }
                    }
                    if(expansion>0) for(int d:{0,1}) if(dag.nodes[source].valid[d] && target.valid[d]) {
                        const auto a=dag.nodes[source].point[d],b=target.point[d];
                        for(int axis:{0,1}) {
                            int mid=(a[axis]+b[axis])/2;
                            for(int shift:{0,-int(expansion),int(expansion)}) {
                                DAGNode one=target,two=target;
                                one.site=two.site=-1;one.valid[1-d]=two.valid[1-d]=false;
                                one.point[d]=a;one.point[d][axis]=mid+shift;
                                two.point[d]=b;two.point[d][axis]=mid+shift;
                                if(!g.validPoint(one.point[d]) || !g.validPoint(two.point[d])) continue;
                                one.terminals=two.terminals=dag.nodes[source].terminals;
                                one.streams={{{source,d}}};
                                int u=push(one);
                                two.streams={{{u,d}}};
                                int v=push(two);
                                stream.push_back({v,d});
                            }
                        }
                    }
                }
                std::sort(stream.begin(),stream.end(),[](const DAGArc& a,const DAGArc& b) {
                    return std::tie(a.source,a.die)<std::tie(b.source,b.die);
                });
                stream.erase(std::unique(stream.begin(),stream.end(),[](const DAGArc& a,const DAGArc& b) {
                    return a.source==b.source && a.die==b.die;
                }),stream.end());
                if(stream.empty()) {complete=false;break;}
                target.streams.push_back(std::move(stream));
            }
            if(!complete) continue;
            target.terminals=result.coverage;
            if(!cross) target.valid[1-die]=false;
            result.ids.push_back(push(std::move(target)));
        }
        return result;
    };
    dag.roots=build(topo.projection.begin()->first).ids;
    // Contract a connected set of Steiner occurrences at a common portal. Its
    // terminal streams remain distinct, allowing one local HBT/via stack to be
    // shared instead of charging the same physical crossing in several subtrees.
    // Hierarchical and multi-portal alternatives above remain in the same DAG.
    const auto originalRoots=dag.roots;
    for(int root:originalRoots) if(dag.nodes[root].site>=0) {
        auto shared=portal(g,dag.nodes[root].site,logical++);
        std::vector<Family> obligations=terminalFamilies;
        obligations.insert(obligations.end(),fixedFamilies.begin(),fixedFamilies.end());
        for(const auto& terminal:obligations) {
            std::vector<DAGArc> stream;
            for(int source:terminal.ids) for(int axis:{0,1}) {
                auto tails=routeLeg(source,shared,axis,-1);
                stream.insert(stream.end(),tails.begin(),tails.end());
            }
            shared.streams.push_back(std::move(stream));
        }
        shared.terminals=dag.nodes[root].terminals;
        dag.roots.push_back(push(std::move(shared)));
    }
    dag.validate(dag.requiredTerminals);
    return dag;
}
}

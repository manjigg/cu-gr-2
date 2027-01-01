#pragma once
#include "MultiDieDesign.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <unordered_map>
#include <boost/container/small_vector.hpp>

namespace native3d {
struct Edge {
    GRPoint a,b;
    GREdgeType type;
    int site;
    Edge(GRPoint u, GRPoint v, GREdgeType t, int id=-1): a(std::min(u,v)), b(std::max(u,v)),type(t),site(id) {}
    bool operator<(const Edge& e) const {
        if(a!=e.a) return a<e.a;
        if(b!=e.b) return b<e.b;
        if(type!=e.type) return type<e.type;
        return site<e.site;
    }
};
using Edges=std::set<Edge>;
using Resource=uint64_t;
using Demand=std::map<Resource,double>;
using Occupancy=std::unordered_map<Resource,double>;
struct ResourceLocation {
    GREdgeType type;
    int die,layer,x,y;
};
struct Site {
    int id,capacity,owner;
    XY bonded;
    std::array<XY,2> local;
    std::vector<Edge> transitions;
};
struct Route {
    GRPoint root;
    Edges edges;
};
struct PathQuality {
    double cost=0,wire=0;
    size_t vias=0;
    std::vector<int> hbt;
};
class RoutingGraph;
class RouteResourceSummary {
public:
    double cost() const {return baseCost;}
    double wirelength() const {return wireUm;}
    size_t vias() const {return viaCount;}
    const std::vector<int>& hbtSites() const {return sites;}
    const std::vector<std::pair<Resource,double>>& resources() const {return demand;}
private:
    friend class RoutingGraph;
    RouteResourceSummary(const RoutingGraph* source,int id):graph(source),net(id) {}
    const RoutingGraph* graph;
    int net;
    double baseCost=0,wireUm=0;
    size_t viaCount=0;
    std::vector<int> sites;
    std::vector<std::pair<Resource,double>> demand;
};
using PreparedRoute=std::shared_ptr<const RouteResourceSummary>;

// 批次屏障之间，基础账本保持只读。视图仅持有本网不可变摘要，免去复制两颗 Die。
class ResourceReadView {
    friend class RoutingGraph;
    ResourceReadView(const RoutingGraph* graph,int net,uint64_t epoch,PreparedRoute old):
        graph(graph),net(net),epoch(epoch),old(std::move(old)) {}
    const RoutingGraph* graph;
    int net;
    uint64_t epoch;
    PreparedRoute old;
    PreparedRoute provisional;
    // O(1) released-demand lookup for reroutes.  Built when the view owns an
    // old route so the per-edge demand query does not binary-search the whole
    // summary on every maze expansion.
    std::shared_ptr<const std::unordered_map<Resource,double>> oldLookup;
};
enum class CapacityPolicy { LegacyStrict, JDAGIntermediate, JDAGFinalStrict };
class RoutingGraph {
public:
    explicit RoutingGraph(const MultiDieDesign&);
    // Stage-3-only dense capacity cache for grids above the constructor's
    // 40 MiB constructor-cache cap (bp: 2*volume = 6.56M doubles, 52.5 MB).
    // Values are identical to capacity(id); Stage 1 behavior is untouched.
    void enableStage3CapacityCache();
    // JDAG routes do not consume the legacy GridGraph demand during search;
    // synchronize it once from the ledger before guide/DEF output.
    void synchronizeGridDemand();
    void setDeferGridDemand(bool value) {
        if(value && !deferGridDemand) {
            deferredWire.clear();
            for(const auto& item:used)
                if(item.first<volume) deferredWire.push_back(item.first);
        }
        deferGridDemand=value;
    }
    void capacityPolicy(CapacityPolicy policy) { policyMode=policy; }
    CapacityPolicy capacityPolicy() const { return policyMode; }
    bool jdagMode() const { return jdag; }
    bool capacityAllows(Resource id,double demand) const;
    bool physicalEdge(int net,const Edge& edge) const { return allowed(net,edge); }
    bool strictAvailable(const RouteResourceSummary&,const ResourceReadView* view=nullptr) const;
    double overflowSquared(const Demand* addition=nullptr,const ResourceReadView* view=nullptr) const;
    double overflowSquaredDelta(const PreparedRoute& old,const PreparedRoute& next) const;
    double searchCost(const RouteResourceSummary&) const;
    void updateJdagPrices(double step);

    const MultiDieDesign& model;
    std::map<int,Site> sites;
    int cell(int d,int axis,int64_t local) const;
    XY center(GRPoint p) const {
        const auto& t=model.dies[p.dieIdx]->transform;
        const int lx = (t.axes[0]==0 ? p.x : p.y);
        const int ly = (t.axes[1]==0 ? p.x : p.y);
        return XY{{bondedAxis[p.dieIdx][0][lx],bondedAxis[p.dieIdx][1][ly]}};
    }
    std::vector<Edge> seedLanding(int net,XY target,const Edges& chosen,const std::set<int>& excluded = {}) const;
    std::vector<const Site*> sitesNearRegion(XY low,XY high,size_t count) const;
    std::vector<const Site*> sitesNearRegionFiltered(XY low,XY high,XY boxLow,XY boxHigh,size_t count) const;
    double singleHbtLowerBound(GRPoint a,GRPoint b,const Edge& landing) const;
    double landingRisk(const Edge&,const ResourceReadView* view=nullptr) const;
    std::vector<Edge> neighbors(GRPoint p,int net) const;
    void neighbors(GRPoint p,int net,std::vector<Edge>& out) const {
        if(!validPoint(p)) throw std::out_of_range("Invalid search state");
        out.clear();
        const auto& die=*model.dies[p.dieIdx];
        const auto& grid=die.grid;
        const int dir=grid.getLayerDirection(p.layerIdx);
        const int nx=int(grid.getSize(0)),ny=int(grid.getSize(1)),nl=int(grid.getNumLayers());
        for(int k:{-1,1}) {
            const int coord=p[dir]+k;
            if(p.layerIdx>=1 && coord>=0 && coord<(dir==0?nx:ny)) {
                GRPoint q=p; q[dir]=coord;
                out.push_back(Edge(p,q,GREdgeType::WIRE));
            }
            const int layer=p.layerIdx+k;
            if(layer>=0 && layer<nl) {
                const int low=std::min(p.layerIdx,layer);
                const bool exists=cacheStatic?layerPairs[p.dieIdx][low]:
                    die.design->viaTypes().count({low,low+1});
                if(exists) {
                    GRPoint q=p; q.layerIdx=layer;
                    out.emplace_back(p,q,GREdgeType::VIA);
                }
            }
        }
        const int32_t slot=landingSlot[pointId(p)];
        if(slot>=0) {
            const auto allow=hbtAllow.find(net);
            for(const auto& e:landingLists[slot]) {
                if(e.type==GREdgeType::HBT && allow!=hbtAllow.end() &&
                   !allow->second.count(e.site)) continue;
                if(allowed(net,e)) out.push_back(e);
            }
        }
    }
    // Stage-3 filtered neighbor enumeration.  The caller already evaluated
    // the sparse-line predicates for wire and via directions; skipped directions
    // are not materialized, while the emitted order is identical to neighbors().
    void neighborsStage3(GRPoint p,int net,std::vector<Edge>& out,
                         bool allowWire,bool allowVia) const {
        if(!validPoint(p)) throw std::out_of_range("Invalid search state");
        out.clear();
        const auto& die=*model.dies[p.dieIdx];
        const auto& grid=die.grid;
        const int dir=grid.getLayerDirection(p.layerIdx);
        const int nx=int(grid.getSize(0)),ny=int(grid.getSize(1)),nl=int(grid.getNumLayers());
        for(int k:{-1,1}) {
            const int coord=p[dir]+k;
            if(allowWire && p.layerIdx>=1 && coord>=0 && coord<(dir==0?nx:ny)) {
                GRPoint q=p; q[dir]=coord;
                out.push_back(Edge(p,q,GREdgeType::WIRE));
            }
            const int layer=p.layerIdx+k;
            if(allowVia && layer>=0 && layer<nl) {
                const int low=std::min(p.layerIdx,layer);
                const bool exists=cacheStatic?layerPairs[p.dieIdx][low]:
                    die.design->viaTypes().count({low,low+1});
                if(exists) {
                    GRPoint q=p; q.layerIdx=layer;
                    out.emplace_back(p,q,GREdgeType::VIA);
                }
            }
        }
        const int32_t slot=landingSlot[pointId(p)];
        if(slot>=0) {
            const auto allow=hbtAllow.find(net);
            for(const auto& e:landingLists[slot]) {
                if(e.type==GREdgeType::HBT && allow!=hbtAllow.end() &&
                   !allow->second.count(e.site)) continue;
                if(allowed(net,e)) out.push_back(e);
            }
        }
    }
    void validate(int net,const Route& route,const ResourceReadView* view=nullptr,
                  bool connectivityChecked=false) const;
    // Same checks as validate(..., connectivityChecked=true) but reuses an
    // already-built summary instead of rebuilding its resource demand map.
    void validatePrepared(int net,const Route& route,const PreparedRoute& prepared,
                          const ResourceReadView* view) const;
    bool available(int net,const Edges& edges,const ResourceReadView* view=nullptr) const;
    bool evaluateCompact(int net,const std::vector<Edge>& edges,PathQuality& quality,const ResourceReadView* view=nullptr) const;
    bool evaluateIncrement(int net,const std::vector<Edge>& parent,const Demand& parentDemand,
        const std::vector<Edge>& combined,Demand& result,PathQuality& quality) const;
    double cost(const Edges& edges) const;
    // Exact physical metrics without building a resource-demand map or checking
    // connectivity.  Used only as a cheap prefilter; committed candidates still
    // require the full PreparedRoute and capacity/validity pipeline.
    PathQuality physicalQuality(const Edges& edges) const {
        PathQuality quality;
        for (const auto& edge : edges) {
            if (edge.type == GREdgeType::WIRE) {
                const double length = wireUm(edge);
                quality.wire += length;
                quality.cost += wireWeight * length;
            } else if (edge.type == GREdgeType::VIA) {
                ++quality.vias;
                quality.cost += viaWeight;
            } else {
                quality.cost += hbtWeight;
                quality.hbt.push_back(edge.site);
            }
        }
        std::sort(quality.hbt.begin(), quality.hbt.end());
        quality.hbt.erase(std::unique(quality.hbt.begin(), quality.hbt.end()), quality.hbt.end());
        return quality;
    }
    // 对已由 neighbors() 给出的合法单位边，直接查询余量和静态价格。
    double stepCost(int net,const Edge&,const ResourceReadView* view=nullptr,bool allowChecked=false) const;
    // Stage-3 inlined fast path: identical to stepCost(net, edge, view, true)
    // under JDAGFinalStrict.  Capacity reads use the dense table when present
    // (values verified equal to capacity(id)); otherwise fall back to capacity.
    double stepCostStage3(int net,const Edge& edge,const ResourceReadView* view) const {
        checkView(net,view);
        const double inf=std::numeric_limits<double>::infinity();
        if(edge.type==GREdgeType::HBT) {
            if(!available(net,{edge},view)) return inf;
            return hbtWeight;
        }
        double value=edge.type==GREdgeType::WIRE?wireWeight*wireUm(edge):viaWeight;
        auto capacityFast=[&](Resource id) {
            return id<staticCapacity.size()?staticCapacity[id]:capacity(id);
        };
        const bool strictFinal=policyMode==CapacityPolicy::JDAGFinalStrict;
        auto add=[&](Resource id,double amount,double cap)->bool {
            const double current=externalDemand(id,view);
            const double total=current+amount;
            if(!std::isfinite(total) || total < -1e-12) return false;
            if(total>1e-12 && cap<=0) return false;
            if(!(policyMode==CapacityPolicy::JDAGIntermediate && id<2*volume) &&
               total>cap+1e-12) return false;
            // In the strict final stage, an accepted edge satisfies total <= cap
            // so current <= cap and both quadratic overflow terms are exactly 0.
            if(strictFinal && total<=cap) return true;
            const double before=std::max(0.,current-cap);
            const double after=std::max(0.,total-cap);
            value+=congestionWeight*(after*after-before*before);
            return true;
        };
        if(edge.type==GREdgeType::WIRE) {
            const Resource id=resourceId(edge);
            if(!add(id,1.,capacityFast(id))) return inf;
            if(!activeSearchPrices().empty()) value+=extraPrice(id,1.);
            return value;
        }
        const Resource viaId=resourceId(edge);
        if(!add(viaId,1.,capacityFast(viaId))) return inf;
        if(!activeSearchPrices().empty()) value+=extraPrice(viaId,1.);
        for(auto p:{edge.a,edge.b}) {
            const auto footprint=landingFootprint(p);
            if(!footprint.low && !footprint.high) return inf;
            if(footprint.demand<=0) continue;
            if(footprint.high) {
                const Resource pid=pointId(p);
                if(!add(pid,footprint.demand,capacityFast(pid))) return inf;
                if(!activeSearchPrices().empty()) value+=extraPrice(pid,footprint.demand);
            }
            if(footprint.low) {
                --p[model.dies[p.dieIdx]->grid.getLayerDirection(p.layerIdx)];
                const Resource pid=pointId(p);
                if(!add(pid,footprint.demand,capacityFast(pid))) return inf;
                if(!activeSearchPrices().empty()) value+=extraPrice(pid,footprint.demand);
            }
        }
        return value;
    }
    // Stage-3 strict-capacity fast path: the caller has already checked the
    // immutable read view once for this growth search.  In the accepted
    // common case total <= capacity, the marginal quadratic term is exactly
    // zero; the rare total in (capacity, capacity + 1e-12] keeps the original
    // arithmetic for bit-identical labels.
    double stepCostStage3Strict(int net,const Edge& edge,const ResourceReadView* view) const {
        const double inf=std::numeric_limits<double>::infinity();
        if(edge.type==GREdgeType::HBT) {
            if(!available(net,{edge},view)) return inf;
            return hbtWeight;
        }
        double value=edge.type==GREdgeType::WIRE?wireWeight*wireUm(edge):viaWeight;
        auto capacityFast=[&](Resource id) {
            return id<staticCapacity.size()?staticCapacity[id]:capacity(id);
        };
        auto add=[&](Resource id,double amount,double cap)->bool {
            const double current=externalDemand(id,view);
            const double total=current+amount;
            if(!std::isfinite(total) || total < -1e-12) return false;
            if(total>1e-12 && cap<=0) return false;
            if(total>cap+1e-12) return false;
            if(total>cap) {
                const double before=std::max(0.,current-cap);
                const double after=std::max(0.,total-cap);
                value+=congestionWeight*(after*after-before*before);
            }
            return true;
        };
        if(edge.type==GREdgeType::WIRE) {
            const Resource id=resourceId(edge);
            if(!add(id,1.,capacityFast(id))) return inf;
            if(!activeSearchPrices().empty()) value+=extraPrice(id,1.);
            return value;
        }
        const Resource viaId=resourceId(edge);
        if(!add(viaId,1.,capacityFast(viaId))) return inf;
        if(!activeSearchPrices().empty()) value+=extraPrice(viaId,1.);
        for(auto p:{edge.a,edge.b}) {
            const auto footprint=landingFootprint(p);
            if(!footprint.low && !footprint.high) return inf;
            if(footprint.demand<=0) continue;
            if(footprint.high) {
                const Resource pid=pointId(p);
                if(!add(pid,footprint.demand,capacityFast(pid))) return inf;
                if(!activeSearchPrices().empty()) value+=extraPrice(pid,footprint.demand);
            }
            if(footprint.low) {
                --p[model.dies[p.dieIdx]->grid.getLayerDirection(p.layerIdx)];
                const Resource pid=pointId(p);
                if(!add(pid,footprint.demand,capacityFast(pid))) return inf;
                if(!activeSearchPrices().empty()) value+=extraPrice(pid,footprint.demand);
            }
        }
        return value;
    }
    double wireUm(const Edge& edge) const {
        const auto& g=model.dies[edge.a.dieIdx]->grid;
        const auto dir=g.getLayerDirection(edge.a.layerIdx);
        if(cacheStatic) {
            const auto& values=wireUmTable[edge.a.dieIdx][edge.a.layerIdx];
            if(edge.a[dir]>=0 && edge.a[dir]<int(values.size())) return values[edge.a[dir]];
        }
        return double(g.getEdgeLength(dir,edge.a[dir]))/g.getLibDBU();
    }
    // Base physical cost of one unit edge without capacity, congestion or
    // dynamic search prices.  Used by the admissible coarse lower bound and
    // by lower-bound exports; never used as a routing decision cost.
    double baseEdgeCost(const Edge& edge) const {
        if(edge.type==GREdgeType::WIRE) return wireWeight*wireUm(edge);
        if(edge.type==GREdgeType::VIA) return viaWeight;
        return hbtWeight;
    }
    double wireWeightValue() const {return wireWeight;}
    double viaWeightValue() const {return viaWeight;}
    double hbtWeightValue() const {return hbtWeight;}
    double congestionWeightValue() const {return congestionWeight;}
    enum class CommitConflictKind {
        None, HbtExclusive, LandingResource, WireViaCapacity, Other
    };
    // Best-effort attribution of why committing `prepared` would be rejected
    // under the current ledger/view.  Used only for diagnostics; it does not
    // alter routing or commit behavior.
    CommitConflictKind diagnoseCommitConflict(
        int net,const Route& route,const PreparedRoute& prepared,
        const ResourceReadView* view=nullptr,
        std::vector<int>* conflictingSites=nullptr,
        uint64_t* landingConflicts=nullptr,uint64_t* wireViaConflicts=nullptr) const;
    Demand resources(const Edges& edges) const;
    double capacity(Resource id) const;
    ResourceLocation location(Resource id) const;
    Resource resourceId(const Edge& edge) const {
        if(edge.type==GREdgeType::HBT) return siteId(edge.site);
        return pointId(edge.a)+(edge.type==GREdgeType::VIA?volume:0);
    }
    Resource nodeId(GRPoint point) const {return pointId(point);}
    Resource nodeCount() const {return volume;}
    bool extendPath(int net,const Edges& path,Edges& tree,Demand& demand,std::vector<int>& hbt,const ResourceReadView* view=nullptr,bool checked=false) const;
    PreparedRoute prepareRoute(int net,const Route& route,bool connectivityChecked=false) const;
    bool available(const RouteResourceSummary& prepared,const ResourceReadView* view=nullptr) const;
    void commitPrepared(int net,const PreparedRoute& prepared,bool availabilityChecked=false);
    bool replacePrepared(int net,const PreparedRoute& prepared,bool availabilityChecked=false);
    bool replaceGroup(const std::vector<int>& nets,const std::vector<PreparedRoute>& routes);
    ResourceReadView groupView(int net,const std::vector<int>& group,const std::vector<PreparedRoute>& provisional={}) const;
    using OwnerList=boost::container::small_vector<int,2>;
    const OwnerList& users(Resource) const;
    std::vector<Resource> blockingResources(int net,const Edge&,const ResourceReadView* view=nullptr) const;
    void commit(int net,const Route& route);
    void release(int net);
    const Occupancy& demand() const {return used;}
    // O(1) ledger query used by the per-round pressure scan.  `usedDense` is the
    // exact dense mirror of `used` (verified by usedMirrorMismatches()).
    double usage(Resource id) const {return usedValue(id);}
    size_t usedMirrorMismatches() const;
    ResourceReadView readView(int net) const {
        PreparedRoute old=owned.at(net);
        ResourceReadView view(this,net,ledgerVersion,std::move(old));
        if(view.old) {
            auto lookup=std::make_shared<std::unordered_map<Resource,double>>();
            const auto& resources=view.old->resources();
            lookup->reserve(resources.size()*2+1);
            for(const auto& r:resources) lookup->emplace(r.first,r.second);
            view.oldLookup=std::move(lookup);
        }
        return view;
    }
    // Optional per-net whitelist of HBT sites for die-local maze experiments.
    void restrictHbt(int net, std::set<int> sites) { hbtAllow[net] = std::move(sites); }
    void clearHbtRestriction(int net) { hbtAllow.erase(net); }
    Resource hbtResource(int site) const {return siteId(site);}
    // Probe mode: availability ignores other nets' HBT site occupancy (spacing
    // and fixed-owner checks too).  Used only for the H4/H5 upper-bound probe;
    // never commit a route produced under this mode.
    void probeFreeSites(bool enabled) { hbtFreeProbe = enabled; }
    bool probeFreeSites() const { return hbtFreeProbe; }
    // HBT pressure instrumentation (counter-only; no routing decision uses it).
    uint64_t hbtSiteChecks() const {return hbtChecks.load(std::memory_order_relaxed);}
    uint64_t hbtRejectOccupied() const {return hbtOccupied.load(std::memory_order_relaxed);}
    uint64_t hbtRejectSpacing() const {return hbtSpacing.load(std::memory_order_relaxed);}
    std::vector<int> spacingNeighbors(int site) const;
    // Base dynamic prices are shared by all threads (updated by
    // DynamicPriceState::apply between stages).  A per-thread override lets
    // parallel non-conflicting group searches apply exchange penalties without
    // disturbing other workers or the main pipeline; the override falls back
    // to the shared base price when absent.
    struct ThreadPriceState {
        const RoutingGraph* graph = nullptr;
        const Occupancy* price = nullptr;
    };
    static std::unordered_map<const RoutingGraph*, Occupancy>& threadPriceOverrides() {
        static thread_local std::unordered_map<const RoutingGraph*, Occupancy> overrides;
        return overrides;
    }
    static ThreadPriceState& threadPriceState() {
        static thread_local ThreadPriceState state;
        return state;
    }
    void searchPrices(Occupancy prices) {dynamicPrice=std::move(prices);}
    void setThreadSearchPrices(Occupancy prices) const {
        auto& overrides = threadPriceOverrides();
        auto& slot = overrides[this];
        slot = std::move(prices);
        auto& state = threadPriceState();
        state.graph = this;
        state.price = &slot;
    }
    void clearThreadSearchPrices() const {
        auto& state = threadPriceState();
        if (state.graph == this) { state.graph = nullptr; state.price = nullptr; }
        threadPriceOverrides().erase(this);
    }
    const Occupancy& activeSearchPrices() const {
        const auto& state = threadPriceState();
        if (state.graph == this && state.price) return *state.price;
        return dynamicPrice;
    }
    const Occupancy& searchPrices() const {
        return activeSearchPrices();
    }
    void restoreCheckpointDemand(const Occupancy& recorded);
    void priceBlockedRequests(const std::map<Resource,unsigned>&,double step,double decay,double ceiling);
    const std::vector<std::vector<GRPoint>>& terminals(int net) const {return access.at(net);}
    const std::array<GridGraphView<bool>,2>& congestion() const { return congestionView; }
    void captureCongestion();
    const Parameters& parameters() const { return model.parameters; }
    bool validPoint(GRPoint p) const {
        if(p.dieIdx<0 || p.dieIdx>1) return false;
        const auto& g=model.dies[p.dieIdx]->grid;
        return p.x>=0 && p.y>=0 && p.layerIdx>=0 && p.x<int(g.getSize(0)) &&
               p.y<int(g.getSize(1)) && p.layerIdx<int(g.getNumLayers());
    }
    unsigned l1Weight(int d) const {return l1Weights.at(d);}
    int stateIndex(GRPoint p) const {return p.layerIdx+(p.dieIdx?model.dies[0]->grid.getNumLayers():0);}
    double layerDistance(int from,int to) const { return layerLower[from][to]; }
    double minimumCostPerBondDbu() const {return distancePrice;}
    const std::set<int>& landingLines(int die,int axis) const {return siteLines[die][axis];}
    bool landingLine(int die,int axis,int position) const {
        if(die<0 || die>1 || axis<0 || axis>1 || position<0 ||
           position>=int(siteLineFlags[die][axis].size())) return false;
        return siteLineFlags[die][axis][position]!=0;
    }
private:
    bool jdag=false;
    CapacityPolicy policyMode=CapacityPolicy::LegacyStrict;
    struct Footprint {
        double demand;
        bool low,high;
    };
    // Dense landing lookup: pointId -> index in landingLists, or -1.  The maze
    // asks for landings once per expansion, so a map lookup is too expensive.
    std::vector<int32_t> landingSlot;
    std::vector<std::vector<Edge>> landingLists;
    // 工艺表按真实层对指定独立于路径的额外接入预留。相同站点仍共享一个物理 ID。
    std::map<Edge,std::vector<std::pair<Resource,double>>> hbtFootprints;
    bool coupled=false;
    double accessWeight=0;
    RTree siteIndex;
    std::set<int> siteLines[2][2];
    // Dense membership of siteLines for the maze's per-expansion onLine test.
    std::array<std::array<std::vector<char>,2>,2> siteLineFlags;
    std::map<int,std::vector<int>> fixedByNet;
    std::map<int,std::set<int>> hbtAllow;
    std::array<unsigned,2> l1Weights{{1,1}};
    double distancePrice;
    std::vector<std::vector<double>> layerLower;
    std::vector<std::vector<std::vector<GRPoint>>> access;
    std::array<GridGraphView<bool>,2> congestionView;
    void publishDemand(const RouteResourceSummary& changed);
    uint64_t ledgerVersion=0;
    void checkView(int net,const ResourceReadView* view) const {
        if(view && (view->graph!=this || view->net!=net || view->epoch!=ledgerVersion))
            throw std::logic_error("Stale resource view or incorrect net owner");
    }
    double externalDemand(Resource id,const ResourceReadView* view) const {
        double total=usedValue(id);
        if(view && view->provisional) {
            const auto& added=view->provisional->demand;
            const auto row=std::lower_bound(added.begin(),added.end(),id,
                [](const std::pair<Resource,double>& r,Resource key){return r.first<key;});
            if(row!=added.end() && row->first==id) total+=row->second;
        }
        if(!view || !view->old) return total;
        if(view->oldLookup) {
            const auto old=view->oldLookup->find(id);
            if(old==view->oldLookup->end()) return total;
            const double remainder=total-old->second;
            if(remainder < -1e-12) throw std::logic_error("Released demand exceeds snapshot");
            return std::abs(remainder)<1e-12?0.:remainder;
        }
        const auto& demand=view->old->resources();
        const auto old=std::lower_bound(demand.begin(),demand.end(),id,
            [](const std::pair<Resource,double>& item,Resource key){return item.first<key;});
        if(old==demand.end() || old->first!=id) return total;
        const double remainder=total-old->second;
        if(remainder < -1e-12) throw std::logic_error("Released demand exceeds snapshot");
        return std::abs(remainder)<1e-12?0.:remainder;
    }
    double usedValue(Resource id) const {
        return id<usedDense.size()?usedDense[id]:(used.count(id)?used.at(id):0.);
    }
    static const std::vector<int>* releasedSites(const ResourceReadView* view);
    mutable std::atomic<uint64_t> hbtChecks{0}, hbtOccupied{0}, hbtSpacing{0};
    bool hbtFreeProbe = false;
    Occupancy used;
    // Dense mirror of `used` (wire/via ids in [0,2*volume), site ids above),
    // updated with the map at every mutation.  It removes a hash lookup and a
    // pointer chase from the per-edge demand queries in the DP and the maze.
    std::vector<double> usedDense;
    using OwnerMap=std::unordered_map<Resource,OwnerList>;
    OwnerMap reverseOwners;
    bool indexOwners;
    class OwnerEdit;
    Occupancy dynamicPrice;
    std::vector<PreparedRoute> owned;
    std::array<Resource,2> offsets{};
    std::array<int,2> sizeX{},sizeY{};
    Resource volume;
    std::array<std::vector<std::vector<unsigned>>,2> trackCounts;
    // Precomputed cell centers and wire lengths.  Both are pure functions of
    // the grid and are queried millions of times by the maze.
    std::array<std::vector<int64_t>,2> centerLocalX,centerLocalY;
    std::array<std::array<std::vector<int64_t>,2>,2> bondedAxis;
    std::array<std::vector<std::vector<double>>,2> wireUmTable;
    std::array<std::vector<std::vector<Footprint>>,2> footprints;
    std::array<std::vector<bool>,2> layerPairs;
    std::vector<double> staticCapacity;
    bool cacheStatic;
    bool deferGridDemand=false;
    std::vector<Resource> deferredWire;
    int viaCapacity[2];
    double spacing,wireWeight,viaWeight,hbtWeight,congestionWeight,hbtPressureWeight,shortAreaWeight;
    bool allowed(int net,const Edge& e) const;
    Resource pointId(GRPoint p) const {
        return offsets[p.dieIdx]+
               (Resource(p.layerIdx)*Resource(sizeX[p.dieIdx])+Resource(p.x))*
                   Resource(sizeY[p.dieIdx])+Resource(p.y);
    }
    void setWireDemandFast(Resource id,double demand) {
        const int d=id>=offsets[1]?1:0;
        if(d) id-=offsets[1];
        Resource q=id/Resource(sizeY[d]);
        const int y=int(id - q*Resource(sizeY[d]));
        const int x=int(q%Resource(sizeX[d]));
        const int layer=int(q/Resource(sizeX[d]));
        model.dies[d]->grid.setWireDemand(layer,x,y,demand);
    }
    Resource siteId(int id) const {return 2*volume+static_cast<unsigned>(id);}
    Footprint landingFootprint(GRPoint p) const;
    unsigned countTracks(int die,int layer,int position) const;
    template<class Range> Demand computeDemand(const Range&) const;
    template<class Range> std::vector<std::pair<Resource,double>> computeDemandVector(const Range&) const;
    template<class Range> bool collectHbtSites(int net,const Range& edges,std::vector<int>& out) const;
    bool availableSites(const std::vector<int>& sites,const std::vector<int>* released=nullptr,const ResourceReadView* view=nullptr) const;
    double resourcePrice(Resource,double cap,double demand) const;
    double extraPrice(Resource id,double demand=1.) const;
    bool scoreCompact(const std::vector<Edge>&,const Demand&,PathQuality&,const ResourceReadView*) const;
    template<class Range> double baseCost(const Range& edges,const Demand& demand) const;
    void validateConnectivity(int net,const Route& route) const;
};
}

#include "ConflictOptimizer.h"
#include "Profile.h"
#include <numeric>

namespace native3d {
template<bool indexed>
static ConflictGroups buildGroups(const RoutingGraph& graph,const std::vector<std::vector<PreparedRoute>>& byNet,
                                 size_t maxGroup,double step) {
    struct Entry {
        std::vector<int> users;
        double active=0,potential=0,projectedDelta=0;
    };
    using Index=typename std::conditional<indexed,std::unordered_map<Resource,Entry>,std::map<Resource,Entry>>::type;
    Index demand;
    std::vector<Resource> ordered;
    for(size_t id=0;id<byNet.size();++id) if(byNet[id].size()>1) {
        for(size_t i=1;i<byNet[id].size();++i) for(const auto& r:byNet[id][i]->resources())
            if(demand.emplace(r.first,Entry{}).second) ordered.push_back(r.first);
    }
    // Lookups dominate the scans of all incumbent resources. Hash indexing is
    // local to this call; canonical resource order still controls grouping and
    // price insertion, including floating sums and union-find tie decisions.
    std::sort(ordered.begin(),ordered.end());
    for(size_t id=0;id<byNet.size();++id) {
        const auto& candidates=byNet[id];
        if(candidates.empty()) continue;
        Demand maximum;
        for(const auto& candidate:candidates) for(const auto& r:candidate->resources())
            if(demand.count(r.first)) maximum[r.first]=std::max(maximum[r.first],r.second);
        for(const auto& r:maximum) {
            auto& entry=demand.at(r.first);
            entry.users.push_back(id);
            entry.potential+=r.second;
        }
        for(const auto& r:candidates.front()->resources()) {
            auto it=demand.find(r.first);
            if(it!=demand.end()) {it->second.active+=r.second;it->second.projectedDelta-=r.second;}
        }
        // 候选均匀混合作为独立的预测需求。价格只引导候选搜索，预测不会写入账本。
        for(const auto& candidate:candidates) for(const auto& r:candidate->resources()) {
            auto it=demand.find(r.first);
            if(it!=demand.end()) it->second.projectedDelta+=r.second/candidates.size();
        }
    }
    std::vector<int> parent(byNet.size());
    std::iota(parent.begin(),parent.end(),0);
    auto root=[&](int id) {
        while(parent[id]!=id) {parent[id]=parent[parent[id]];id=parent[id];}
        return id;
    };
    auto group=[&](const std::vector<int>& ids) {
        for(int id:ids) parent[root(id)]=root(ids.front());
    };
    ConflictGroups result;
    for(Resource key:ordered) {
        const auto& r=*demand.find(key);
        const auto loc=graph.location(r.first);
        const auto actual=graph.demand().find(r.first);
        const double used=actual==graph.demand().end()?0.:actual->second;
        const double cap=loc.type==GREdgeType::HBT?1.:graph.capacity(r.first);
        const auto& users=r.second.users;
        if(users.size()>1 && r.second.potential+used-r.second.active>cap+1e-12) {
            group(users);
            ++result.contested;
        }
        const double price=step*std::max(0.,used+r.second.projectedDelta-cap);
        if(price>0) result.prices.emplace(r.first,price);
        if(loc.type!=GREdgeType::HBT || users.empty()) continue;
        for(int id:graph.spacingNeighbors(loc.x)) {
            auto conflict=demand.find(graph.hbtResource(id));
            if(conflict==demand.end() || conflict->second.users.empty()) continue;
            parent[root(users.front())]=root(conflict->second.users.front());
            group(users);group(conflict->second.users);
        }
    }
    std::map<int,std::vector<int>> components;
    for(size_t id=0;id<byNet.size();++id) if(!byNet[id].empty()) components[root(id)].push_back(id);
    for(auto& item:components) {
        auto& ids=item.second;
        if(ids.size()<2 || std::none_of(ids.begin(),ids.end(),[&](int id){return byNet[id].size()>1;})) continue;
        for(size_t start=0;start+1<ids.size();start+=maxGroup) {
            auto first=ids.begin()+start,last=ids.begin()+std::min(ids.size(),start+maxGroup);
            if(last-first>=2) result.groups.emplace_back(first,last);
        }
    }
    return result;
}

ConflictGroups buildConflictGroups(const RoutingGraph& graph,const std::vector<std::vector<PreparedRoute>>& byNet,
                                   size_t maxGroup,double step) {
    const bool indexed=graph.model.config.value("enable_conflict_resource_index",true);
    auto result=indexed?buildGroups<true>(graph,byNet,maxGroup,step):buildGroups<false>(graph,byNet,maxGroup,step);
    if(graph.model.config.value("verify_conflict_resource_index",false)) {
        const auto reference=indexed?buildGroups<false>(graph,byNet,maxGroup,step):buildGroups<true>(graph,byNet,maxGroup,step);
        if(result.groups!=reference.groups || result.prices!=reference.prices || result.contested!=reference.contested)
            throw std::logic_error("Conflict resource index changed groups or prices");
    }
    return result;
}

LocalResult selectLocal(RoutingGraph& graph,const std::vector<int>& ids,
                        const std::vector<std::vector<PreparedRoute>>& choices,const Deadline& deadline,bool protectHbt,size_t hbtRoom) {
    Measured measured(Timing::Master);
    LocalResult result;
    result.selection.assign(ids.size(),0);
    std::vector<size_t> chosen(ids.size());
    std::vector<double> suffix(ids.size()+1,0.);
    double best=0;
    size_t hbtBudget=0;
    for(size_t i=ids.size();i>0;) {
        --i;
        const auto& candidates=choices.at(ids[i]);
        best+=candidates.front()->cost();
        hbtBudget+=candidates.front()->hbtSites().size();
        const auto cheap=std::min_element(candidates.begin(),candidates.end(),
            [](const PreparedRoute& a,const PreparedRoute& b){return a->cost()<b->cost();});
        suffix[i]=std::nextafter(suffix[i+1]+(*cheap)->cost(),0.);
    }
    auto excess=[&](size_t h){return h>hbtRoom?h-hbtRoom:0;};
    auto bestExcess=excess(hbtBudget);
    std::function<void(size_t,double,size_t)> search=[&](size_t i,double value,size_t hbt) {
        deadline.check();
        if(i==ids.size()) {
            if(excess(hbt)<bestExcess || (excess(hbt)==bestExcess && value+1e-9<best)) {
                bestExcess=excess(hbt);best=value;result.selection=chosen;
            }
            return;
        }
        const auto id=ids[i];
        for(size_t k=0;k<choices[id].size();++k) {
            ++result.visited;
            Profile::count(Event::MasterNodes);
            const auto& candidate=choices[id][k];
            const double next=value+candidate->cost();
            const auto nextHbt=hbt+candidate->hbtSites().size();
            if(protectHbt && nextHbt>hbtBudget) continue;
            if(excess(nextHbt)>bestExcess || (excess(nextHbt)==bestExcess && next+suffix[i+1]>best+1e-9)
               || !graph.available(*candidate)) continue;
            graph.commitPrepared(id,candidate);
            chosen[i]=k;
            try {search(i+1,next,nextHbt);}
            catch(...) {graph.release(id);throw;}
            graph.release(id);
        }
    };
    try {search(0,0.,0);}
    catch(const SearchTimeout&) {result.complete=false;}
    return result;
}
}

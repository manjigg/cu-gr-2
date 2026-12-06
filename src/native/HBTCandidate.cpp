#include "Profile.h"
#include "HBTCandidate.h"
namespace native3d {
MedianRegion unitTreeRegion(const std::vector<MedianRegion>& children) {
    if(children.empty()) throw std::invalid_argument("Empty tree convex message");
    MedianRegion region;
    for(int axis:{0,1}) {
        std::vector<int64_t> ends;
        for(const auto& child:children) {
            if(child.low[axis]>child.high[axis]) throw std::invalid_argument("Inverted convex interval");
            ends.push_back(child.low[axis]);ends.push_back(child.high[axis]);
        }
        std::sort(ends.begin(),ends.end());
        region.low[axis]=ends[children.size()-1];
        region.high[axis]=ends[children.size()];
    }
    return region;
}
PortalCandidates hbtCandidates(const RoutingGraph& graph,int net,const MedianRegion& region,size_t count,
                              const ResourceReadView* view,const Deadline& time,
                              const std::set<int>* forced) {
    Measured profile(Timing::JdagPortal);
    if(!count) throw std::invalid_argument("Zero portal candidate width");
    PortalCandidates result;
    if(forced) {
        // Local-search probe: restrict the portal layer to the requested
        // physical site(s) so the joint DP evaluates exactly that assignment.
        for(int id:*forced) {
            const auto site=graph.sites.find(id);
            if(site==graph.sites.end()) continue;
            bool usable=false;
            for(const auto& edge:site->second.transitions) {
                if(graph.available(net,{edge},view)) {usable=true;break;}
                for(auto resource:graph.blockingResources(net,edge,view))
                    result.blocked.insert(resource);
            }
            if(usable) result.sites.push_back(id);
        }
        result.legal=result.sites.size();
        result.visited=forced->size();
        return result;
    }
    std::vector<std::tuple<int64_t,int,int>> ordered;
    std::set<int> visited;
    for(int dx=-1;dx<=1;++dx) for(int dy=-1;dy<=1;++dy) {
        XY low{{INT_MIN,INT_MIN}},high{{INT_MAX,INT_MAX}};
        for(int a:{0,1}) {
            const int direction=a?dy:dx;
            if(direction<0) high[a]=region.low[a]-1;
            else if(direction>0) low[a]=region.high[a]+1;
            else {low[a]=region.low[a];high[a]=region.high[a];}
        }
        size_t width=std::min(graph.sites.size(),std::max<size_t>(8,count));
        std::vector<std::tuple<int64_t,int,int>> candidates;
        while(width) {
            time.check();
            const auto queried=graph.sitesNearRegionFiltered(region.low,region.high,low,high,width);
            candidates.clear();
            long double farthestSquared=0;
            for(const auto* site:queried) {
                visited.insert(site->id);
                int64_t distance=0;
                long double squared=0;
                for(int a:{0,1}) {
                    const int64_t delta=std::max<int64_t>({0,region.low[a]-site->bonded[a],site->bonded[a]-region.high[a]});
                    distance+=delta;squared+=static_cast<long double>(delta)*delta;
                }
                farthestSquared=std::max(farthestSquared,squared);
                bool usable=false;
                for(const auto& edge:site->transitions) {
                    if(graph.available(net,{edge},view)) {usable=true;break;}
                    for(auto resource:graph.blockingResources(net,edge,view)) result.blocked.insert(resource);
                }
                if(usable) candidates.emplace_back(distance,site->id,(dx+1)*3+dy+1);
            }
            std::sort(candidates.begin(),candidates.end());
            // Euclidean distance is a lower bound on L1 distance. Include every
            // equal-distance tie before making a deterministic Site-ID choice.
            if(queried.size()<width || width==graph.sites.size()) break;
            if(candidates.size()>=count) {
                const long double cutoff=std::get<0>(candidates[count-1]);
                if(farthestSquared>cutoff*cutoff) break;
            }
            width=std::min(graph.sites.size(),width*2);
        }
        ordered.insert(ordered.end(),candidates.begin(),candidates.end());
    }
    std::sort(ordered.begin(),ordered.end());
    result.visited=visited.size();
    result.legal=ordered.size(); // Exact within the queried region, not the unqueried full array.
    std::set<int> selected;
    // Interior points first, then one closest available representative per external region.
    for(const auto& item:ordered) if(std::get<2>(item)==4 && result.sites.size()<count &&
          selected.insert(std::get<1>(item)).second) result.sites.push_back(std::get<1>(item));
    for(int direction=0;direction<9 && result.sites.size()<count;++direction) {
        if(direction==4) continue;
        auto it=std::find_if(ordered.begin(),ordered.end(),[&](const auto& x){return std::get<2>(x)==direction;});
        if(it!=ordered.end() && selected.insert(std::get<1>(*it)).second) result.sites.push_back(std::get<1>(*it));
    }
    for(const auto& item:ordered)
        if(result.sites.size()<count && selected.insert(std::get<1>(item)).second) result.sites.push_back(std::get<1>(item));
    result.truncated=result.sites.size()<ordered.size() || result.visited<graph.sites.size();
    return result;
}
}

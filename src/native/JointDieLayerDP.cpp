#include "JointDieLayerDP.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>

namespace native3d {
namespace jdag {
namespace {
struct Range {int low=-1,high=-1;};
struct Minimum {double cost=infinity;int state=-1;};
}
LocalResult solveIntervals(const LocalProblem& p,bool optimized) {
    const int total=p.layers[0]+p.layers[1];
    for(int d:{0,1}) {
        if(p.layers[d]<1 || int(p.vias[d].size())!=p.layers[d]-1)
            throw std::invalid_argument("Invalid joint layer dimensions");
        for(double price:p.vias[d]) if(std::isnan(price) || price<0) throw std::invalid_argument("Invalid via price");
    }
    if(std::isnan(p.hbt) || p.hbt<0) throw std::invalid_argument("Invalid HBT price");
    for(const auto& stream:p.streams) {
        if(int(stream.size())!=total) throw std::invalid_argument("Invalid joint stream size");
        for(const auto& s:stream) if(std::isnan(s.cost) || s.cost<0) throw std::invalid_argument("Negative joint stream");
    }
    LocalResult result;
    result.exposed.resize(total);
    std::array<std::vector<double>,2> prefix;
    std::array<std::vector<int>,2> invalid;
    for(int d:{0,1}) {
        prefix[d].assign(p.layers[d],0);
        invalid[d].assign(p.layers[d],0);
        for(int i=1;i<p.layers[d];++i) {
            const double value=p.vias[d][i-1];
            prefix[d][i]=prefix[d][i-1]+(std::isfinite(value)?value:0);
            invalid[d][i]=invalid[d][i-1]+!std::isfinite(value);
        }
    }
    if(optimized && p.streams.size()==1) {
        // A path-exclusive bend or portal has one stream. Its stack is exactly the
        // interval between the two exposed states, or the two top-anchored stacks.
        // Enumerating state pairs is the closed form of the same interval recurrence.
        for(int parent=0;parent<total;++parent) for(int child=0;child<total;++child) {
            if(!std::isfinite(p.streams.front()[child].cost)) continue;
            const int pd=parent>=p.layers[0],cd=child>=p.layers[0];
            if(pd!=cd && !std::isfinite(p.hbt)) continue;
            const int pl=parent-(pd?p.layers[0]:0),cl=child-(cd?p.layers[0]:0);
            LocalChoice choice;
            choice.cost=p.streams.front()[child].cost;
            choice.states={child};choice.mask=(1<<pd)|(1<<cd);
            if(pd==cd) {
                choice.low[pd]=std::min(pl,cl);choice.high[pd]=std::max(pl,cl);
            } else {
                choice.cost+=p.hbt;
                choice.low[pd]=pl;choice.high[pd]=p.layers[pd]-1;
                choice.low[cd]=cl;choice.high[cd]=p.layers[cd]-1;
            }
            for(int d:{0,1}) if(choice.low[d]>=0) {
                const int a=choice.low[d],b=choice.high[d];
                choice.span+=b-a;
                if(invalid[d][a]!=invalid[d][b]) choice.cost=infinity;
                else choice.cost+=prefix[d][b]-prefix[d][a];
            }
            ++result.intervals;
            auto& best=result.exposed[parent];
            if(std::tie(choice.cost,choice.span)<std::tie(best.cost,best.span)) best=std::move(choice);
        }
        return result;
    }
    // The one-stream closed form does not use interval-minimum tables.
    std::array<std::vector<std::vector<Minimum>>,2> minima;
    for(int d:{0,1}) {
        int n=p.layers[d],offset=d?p.layers[0]:0;
        minima[d].resize(p.streams.size(),std::vector<Minimum>(n*n));
        for(size_t s=0;s<p.streams.size();++s) for(int a=0;a<n;++a) {
            Minimum best;
            for(int b=a;b<n;++b) {
                const auto cost=p.streams[s][offset+b].cost;
                if(cost<best.cost) best={cost,offset+b};
                minima[d][s][a*n+b]=best;
            }
        }
    }
    struct Config {std::array<Range,2> ranges;unsigned mask;double cost;int span;};
    std::vector<Config> configurations;
    auto add=[&](Range top,Range bottom,unsigned mask) {
        Config c{{top,bottom},mask,mask==3?p.hbt:0,0};
        for(int d:{0,1}) {
            const auto r=c.ranges[d];
            if(r.low<0) continue;
            if(invalid[d][r.high]!=invalid[d][r.low]) return;
            c.cost+=prefix[d][r.high]-prefix[d][r.low];
            c.span+=r.high-r.low;
        }
        if(std::isfinite(c.cost)) configurations.push_back(c);
    };
    for(int d:{0,1}) for(int a=0;a<p.layers[d];++a) for(int b=a;b<p.layers[d];++b)
        add(d==0?Range{a,b}:Range{},d==1?Range{a,b}:Range{},1u<<d);
    if(std::isfinite(p.hbt))
        for(int a=0;a<p.layers[0];++a) for(int b=0;b<p.layers[1];++b)
            add({a,p.layers[0]-1},{b,p.layers[1]-1},3);
    // Winners per interval are projected to exposed layers after all mask computations.
    std::vector<std::array<LocalChoice,2>> values(configurations.size());
    auto calculate=[&](const Config& c,int parent) {
        ++result.intervals;
        std::array<double,4> previous{{infinity,infinity,infinity,infinity}};
        previous[1<<parent]=0;
        std::vector<std::array<std::pair<int,int>,4>> back(p.streams.size());
        for(size_t s=0;s<p.streams.size();++s) {
            std::array<double,4> next{{infinity,infinity,infinity,infinity}};
            for(int mask=1;mask<=3;++mask) for(int d:{0,1}) {
                const auto r=c.ranges[d];
                if(r.low<0) continue;
                const auto best=minima[d][s][r.low*p.layers[d]+r.high];
                const double cost=previous[mask]+best.cost;
                const int target=mask|(1<<d);
                ++result.maskUpdates;
                if(cost<next[target]) {
                    next[target]=cost;
                    back[s][target]={mask,best.state};
                }
            }
            previous=next;
        }
        LocalChoice choice;
        choice.cost=previous[c.mask]+c.cost;
        if(!std::isfinite(choice.cost)) return choice;
        choice.mask=c.mask;choice.span=c.span;
        for(int d:{0,1}) {choice.low[d]=c.ranges[d].low;choice.high[d]=c.ranges[d].high;}
        choice.states.resize(p.streams.size());
        int mask=c.mask;
        for(size_t s=p.streams.size();s>0;) {
            --s;
            choice.states[s]=back[s][mask].second;
            mask=back[s][mask].first;
        }
        return choice;
    };
    for(size_t i=0;i<configurations.size();++i) for(int d:{0,1}) {
        const auto r=configurations[i].ranges[d];
        if(r.low<0) continue;
        if(optimized) values[i][d]=calculate(configurations[i],d);
        else for(int l=r.low;l<=r.high;++l) {
            auto candidate=calculate(configurations[i],d);
            auto& dest=result.exposed[(d?p.layers[0]:0)+l];
            if(std::tie(candidate.cost,candidate.span)<std::tie(dest.cost,dest.span)) dest=std::move(candidate);
        }
    }
    if(optimized) {
        // Sweep interval starts. At exposed layer l, retain intervals with high >= l.
        // The small layer domain gives O(K + L^2) projection without rerunning any masks.
        for(int d:{0,1}) {
            const int n=p.layers[d],offset=d?p.layers[0]:0;
            std::vector<std::vector<size_t>> start(n);
            for(size_t i=0;i<configurations.size();++i) {
                const auto r=configurations[i].ranges[d];
                if(r.low>=0 && std::isfinite(values[i][d].cost)) start[r.low].push_back(i);
            }
            std::vector<int> bestEnd(n,-1);
            for(int l=0;l<n;++l) {
                for(size_t i:start[l]) {
                    const int hi=configurations[i].ranges[d].high;
                    const int old=bestEnd[hi];
                    if(old<0 || std::make_tuple(values[i][d].cost,values[i][d].span,i)<
                       std::make_tuple(values[old][d].cost,values[old][d].span,size_t(old))) {
                        bestEnd[hi]=int(i);
                    }
                }
                int best=-1;
                for(int hi=l;hi<n;++hi) if(bestEnd[hi]>=0) {
                    const int i=bestEnd[hi];
                    if(best<0 || std::tie(values[i][d].cost,values[i][d].span,i)<
                                 std::tie(values[best][d].cost,values[best][d].span,best)) best=i;
                }
                if(best>=0) result.exposed[offset+l]=values[best][d];
            }
        }
    }
    return result;
}
}
}

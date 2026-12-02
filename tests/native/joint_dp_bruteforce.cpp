#include "native/JointDieLayerDP.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace native3d::jdag;
static void require(bool condition) {if(!condition) throw std::logic_error("Joint DP independent reference mismatch");}
static std::vector<double> brute(const LocalProblem& p) {
    const int n=p.layers[0]+p.layers[1];
    std::vector<double> answer(n,infinity);
    for(int parent=0;parent<n;++parent) {
        std::vector<int> chosen{parent};
        std::function<void(size_t,double)> visit=[&](size_t i,double cost) {
            if(i<p.streams.size()) {
                for(int k=0;k<n;++k) if(std::isfinite(p.streams[i][k].cost)) {
                    chosen.push_back(k);
                    visit(i+1,cost+p.streams[i][k].cost);
                    chosen.pop_back();
                }
                return;
            }
            int low[2]={p.layers[0],p.layers[1]},high[2]={-1,-1};
            for(int k:chosen) {
                const int d=k>=p.layers[0],l=k-(d?p.layers[0]:0);
                low[d]=std::min(low[d],l);high[d]=std::max(high[d],l);
            }
            if(high[0]>=0 && high[1]>=0) {
                cost+=p.hbt;
                for(int d:{0,1}) high[d]=p.layers[d]-1;
            }
            for(int d:{0,1}) for(int l=low[d];l<high[d];++l) cost+=p.vias[d][l];
            answer[parent]=std::min(answer[parent],cost);
        };
        visit(0,0);
    }
    return answer;
}
int main() {
    std::mt19937 rng(12751);
    size_t referenceUpdates=0,optimizedUpdates=0;
    for(int trial=0;trial<500;++trial) {
        LocalProblem p;
        p.layers={{1+int(rng()%4),1+int(rng()%4)}};
        for(int d:{0,1}) for(int i=1;i<p.layers[d];++i)
            p.vias[d].push_back(rng()%6==0?infinity:double(rng()%4));
        p.hbt=trial%3==0?infinity:double(rng()%6);
        p.streams.resize(1+rng()%4,std::vector<StreamState>(p.layers[0]+p.layers[1]));
        for(auto& s:p.streams) for(auto& c:s) c.cost=rng()%4==0?infinity:double(rng()%20)/4;
        const auto expected=brute(p);
        const auto reference=solveIntervals(p,false),optimized=solveIntervals(p,true);
        referenceUpdates+=reference.maskUpdates;optimizedUpdates+=optimized.maskUpdates;
        for(size_t i=0;i<expected.size();++i) {
            const auto& c=optimized.exposed[i];
            require(c.cost==expected[i] && reference.exposed[i].cost==expected[i]);
            if(!std::isfinite(c.cost)) continue;
            require(c.states.size()==p.streams.size());
            double actual=c.mask==3?p.hbt:0;
            int mask=1<<(i>=size_t(p.layers[0]));
            for(size_t j=0;j<c.states.size();++j) {
                actual+=p.streams[j][c.states[j]].cost;
                mask|=1<<(c.states[j]>=p.layers[0]);
            }
            for(int d:{0,1}) for(int l=c.low[d];l<c.high[d];++l) actual+=p.vias[d][l];
            require(mask==int(c.mask) && actual==c.cost);
        }
    }
    LocalProblem via;
    via.layers={{6,6}};via.vias={std::vector<double>(5,1),std::vector<double>(5,1)};via.hbt=4;
    via.streams.resize(3,std::vector<StreamState>(12));
    via.streams[0][2].cost=0;via.streams[1][4].cost=0;via.streams[2][7].cost=0;
    auto stacks=solveIntervals(via,true);
    require(stacks.exposed[5].cost==11 && stacks.exposed[5].mask==3);
    require(stacks.exposed[5].high[0]-stacks.exposed[5].low[0]==3);
    require(stacks.exposed[5].high[1]-stacks.exposed[5].low[1]==4);
    require(optimizedUpdates<referenceUpdates);
    // Same exact candidate problem, repeat kernels for a measurable equivalence comparison.
    auto bench=[&](bool optimized) {
        const auto start=std::chrono::steady_clock::now();
        double total=0;
        for(int i=0;i<1000;++i) total+=solveIntervals(via,optimized).exposed[5].cost;
        require(total==11000);
        return std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    };
    std::cout<<"500 independent complete enumerations passed\n"
             <<"reference_mask_updates="<<referenceUpdates<<" optimized_mask_updates="<<optimizedUpdates<<"\n"
             <<"reference_seconds="<<bench(false)<<" optimized_seconds="<<bench(true)<<"\n";
}

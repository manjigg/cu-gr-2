#include "F2FJDAG.h"
#include "GuideOutput.h"
#include "CrossDieDAGAugmentation.h"
#include "SparseMaze.h"
#include "Profile.h"
#include <sys/resource.h>
#include <fstream>
#include <numeric>

namespace native3d {
namespace {
using Clock=std::chrono::steady_clock;
double elapsed(Clock::time_point start) {return std::chrono::duration<double>(Clock::now()-start).count();}
struct AccumulatedSeconds {
    double& total;Clock::time_point start=Clock::now();
    explicit AccumulatedSeconds(double& value):total(value) {}
    ~AccumulatedSeconds() {total+=elapsed(start);}
};
double positive(const Json& cfg,const char* key,double fallback) {
    const double value=cfg.value(key,fallback);
    if(!std::isfinite(value) || value<=0) throw std::invalid_argument(std::string("Invalid ")+key);
    return value;
}
struct State {
    Route route{{0,0,0},{}};
    PreparedRoute prepared;
    std::shared_ptr<const ProjectedTopology> topology;
    std::string method="unrouted",reason;
    std::set<int> blockers;
    double proxy=jdag::infinity;
    void swap(State& other) noexcept {
        std::swap(route.root,other.route.root);route.edges.swap(other.route.edges);
        prepared.swap(other.prepared);topology.swap(other.topology);method.swap(other.method);
        reason.swap(other.reason);blockers.swap(other.blockers);std::swap(proxy,other.proxy);
    }
};
}
bool publishJdagRoute(RoutingGraph& graph,int net,const PreparedRoute& old,const Route& candidate,
                      PreparedRoute& published,double overflowWeight,bool force) {
    const auto view=graph.readView(net);
    graph.validate(net,candidate,&view);
    const auto prepared=graph.prepareRoute(net,candidate);
    if(old && !force) {
        const double delta=graph.overflowSquaredDelta(old,prepared);
        if(!(prepared->cost()-old->cost()+overflowWeight*delta < -1e-9 || delta < -1e-12 ||
             graph.searchCost(*prepared)+1e-9<graph.searchCost(*old))) return false;
    }
    if(old) {
        if(!graph.replacePrepared(net,prepared)) return false;
    } else graph.commitPrepared(net,prepared);
    published=prepared;
    return true;
}
int routeF2fJDAG(RoutingGraph& graph,const std::vector<int>& stages,Json report,const std::string& output) {
    const auto begin=Clock::now();
    const auto& cfg=graph.model.config;
    if(cfg.value("prefer_hbt_nonincrease",false) || cfg.count("hbt_budget") ||
       cfg.value("optimization_mode",std::string("joint"))=="budgeted")
        throw std::invalid_argument("F2F-JDAG excludes HBT quantity protection or budget");
    if(graph.parameters().threads!=1 || cfg.value("enable_parallel_maze",false) ||
       cfg.value("enable_adaptive_parallelism",false) || cfg.value("enable_conflict_aware_batching",false) ||
       cfg.value("conflict_workers",1)!=1)
        throw std::invalid_argument("F2F-JDAG reference flow requires deterministic single-thread execution");
    for(const auto& item:graph.sites) {
        if(item.second.transitions.empty()) continue;
        if(item.second.transitions.size()!=1) throw std::invalid_argument("F2F-JDAG requires one topmost landing layer pair");
        const auto& e=item.second.transitions.front();
        for(auto p:{e.a,e.b}) if(p.layerIdx+1!=int(graph.model.dies[p.dieIdx]->grid.getNumLayers()))
            throw std::invalid_argument("F2F-JDAG requires actual topmost metal landing on both dies");
    }
    const int width=integer(cfg.value("jdag_portal_width",Json(4)));
    const int iterations=integer(cfg.value("jdag_iterations",Json(3)));
    const int mazeRounds=integer(cfg.value("jdag_maze_rounds",Json(8)));
    if(width<1 || iterations<0 || iterations>100 || mazeRounds<1 || mazeRounds>100)
        throw std::invalid_argument("Invalid JDAG search dimensions");
    const double netSeconds=positive(cfg,"jdag_net_seconds",1);
    const double eta=positive(cfg,"jdag_price_step",1);
    const double alphaO=cfg.value("jdag_overflow_weight",1.);
    if(!std::isfinite(alphaO) || alphaO<0) throw std::invalid_argument("Invalid overflow objective weight");
    const bool optimized=cfg.value("jdag_optimized_dp",true);
    graph.capacityPolicy(CapacityPolicy::JDAGIntermediate);
    std::vector<State> current(graph.model.nets.size());
    std::vector<int> order(current.size());std::iota(order.begin(),order.end(),0);
    std::vector<int64_t> hpwl(order.size());
    for(int net:order) {
        const auto& pins=graph.terminals(net);
        XY lo=graph.center(pins.front().front()),hi=lo;
        for(const auto& group:pins) {
            auto xy=graph.center(group.front());
            for(int a:{0,1}) {lo[a]=std::min(lo[a],xy[a]);hi[a]=std::max(hi[a],xy[a]);}
        }
        hpwl[net]=hi[0]-lo[0]+hi[1]-lo[1];
    }
    std::stable_sort(order.begin(),order.end(),[&](int a,int b){return std::tie(hpwl[a],a)<std::tie(hpwl[b],b);});
    Json stats={{"joint_dp_calls",0},{"joint_dp_success",0},{"joint_dp_failed",0},{"joint_dp_timeout",0},
                {"joint_dp_states",0},{"joint_dp_interval_updates",0},{"dag_nodes",0},{"dag_edges",0},{"dag_streams",0},
                {"hbt_candidates_generated",0},{"hbt_candidates_expanded",0},{"hbt_candidate_truncations",0},
                {"nonlocal_conflicts",0},{"conflict_resolve_attempts",0},{"stage2_iterations",0},{"stage3_maze_calls",0},
                {"fallback_net_count",0},{"hbt_increased_net_count",0},{"hbt_decreased_net_count",0},{"hbt_unchanged_net_count",0},
                {"dag_attempts",0},{"dag_work_limit",0},{"maze_timeouts",0},{"joint_dp_committed",0},
                {"maze_group_attempts",0},{"maze_group_accepted",0},{"maze_group_timeouts",0},
                {"completed_dp_edge_cache_hits",0},{"completed_dp_edge_cache_misses",0}};
    auto count=[&](const char* key,size_t value=1) {stats[key]=stats[key].get<size_t>()+value;};
    double buildSeconds=0,dpSeconds=0,fluteSeconds=0,validationSeconds=0,commitSeconds=0,mazeSeconds=0,outputSeconds=0;
    auto physical=[&](const PreparedRoute& prepared) {return prepared?prepared->cost():0.;};
    auto sums=[&]() {
        double base=0;size_t unrouted=0;
        for(const auto& n:current) {base+=physical(n.prepared);unrouted+=!n.prepared;}
        return std::make_pair(unrouted,base+alphaO*graph.overflowSquared());
    };
    std::vector<Route> best;
    std::vector<std::string> bestMethods;
    std::vector<double> bestProxies;
    double bestObjective=jdag::infinity;
    auto saveBest=[&]() {
        const auto score=sums();
        if(score.first || graph.overflowSquared()>1e-20 || score.second>=bestObjective) return;
        std::vector<Route> saved;std::vector<std::string> methods;std::vector<double> proxies;
        for(const auto& n:current) {saved.push_back(n.route);methods.push_back(n.method);proxies.push_back(n.proxy);}
        best.swap(saved);bestMethods.swap(methods);bestProxies.swap(proxies);bestObjective=score.second;
    };
    auto attempt=[&](int net,unsigned expansion,const Deadline& parent,bool maze,bool force) {
#ifdef CUGR_JDAG_NET_PROFILE
        MeasuredNet diagnosticNet(net,maze?NetMethod::Maze:NetMethod::Pattern);
#endif
        Deadline limit(parent,netSeconds);
        auto& state=current[net];
#ifdef CUGR_JDAG_NET_PROFILE
        struct TaskTrace {
            int net;bool maze;unsigned expansion;const Deadline& limit;const State& state;
            Clock::time_point start=Clock::now();
            const char* outcome="SEARCH_FAILED";
            ~TaskTrace() noexcept {
                if(!Profile::current()) return;
                try {std::cout<<"JDAG_TASK "<<Json{{"net_id",net},{"maze",maze},{"expansion",expansion},
                    {"seconds",elapsed(start)},{"overrun_seconds",limit.overrun()},
                    {"method",state.method},{"reason",state.reason},{"outcome",outcome}}.dump()<<std::endl;}
                catch(...) {std::cerr<<"JDAG_TASK_DIAGNOSTIC_FAILED\n";}
            }
        } diagnosticTask{net,maze,expansion,limit,state};
#endif
        const auto view=graph.readView(net);
        Route candidate{{0,0,0},{}};
        double proxy=jdag::infinity;
        bool found=false;
        std::string method=maze?"sparse_maze":expansion?"joint_DP_stage2":"joint_DP_stage1";
        try {
            if(maze) {
                AccumulatedSeconds timer(mazeSeconds);
                count("stage3_maze_calls");
                MazeEffort effort;effort.recordBlockers=true;
                auto routes=SparseMaze(graph,net,limit,&view,&effort).seed(cfg.value("sparse_stride",4),false);
                for(const auto& blocked:effort.blocked) for(int owner:graph.users(blocked.first)) if(owner!=net)
                    state.blockers.insert(owner);
                if(!routes.empty()) {candidate=std::move(routes.front());found=true;}
            } else {
                count("dag_attempts");
                if(!state.topology) {
                    AccumulatedSeconds timer(fluteSeconds);
                    state.topology=projectTopology(graph,net);
                }
                CrossDieDAG dag;
                {AccumulatedSeconds timer(buildSeconds);
                dag=buildCrossDieDAG(graph,net,*state.topology,size_t(width),0,&view,limit);
                if(expansion) {
                    auto extended=buildCrossDieDAG(graph,net,*state.topology,size_t(width)*(expansion+1),expansion,&view,limit);
                    const auto obligations=dag.requiredTerminals;
                    augmentCrossDieDAG(dag,std::move(extended),obligations);
                }
                }
                for(auto resource:dag.blocked) for(int owner:graph.users(resource)) if(owner!=net)
                    state.blockers.insert(owner);
                count("dag_nodes",dag.nodes.size());
                count("hbt_candidates_generated",dag.portalVisited);
                count("hbt_candidates_expanded",dag.portalIncluded);
                count("hbt_candidate_truncations",dag.portalTruncations);
                for(const auto& node:dag.nodes) {
                    count("dag_streams",node.streams.size());
                    for(const auto& stream:node.streams) count("dag_edges",stream.size());
                }
                std::vector<std::set<std::pair<int,int>>> exclusions(1);
                const int maxRetries=integer(cfg.value("jdag_conflict_attempts",Json(16)));
                if(maxRetries<1) throw std::invalid_argument("Invalid JDAG conflict budget");
                for(size_t branch=0;branch<exclusions.size() && branch<size_t(maxRetries);++branch) {
                    limit.check();
                    JointDAGResult solved;
                    {AccumulatedSeconds timer(dpSeconds);
                    if(cfg.value("jdag_sequential_control",false)) {
                        count("joint_dp_calls");
                        const auto geometry=solveJointDAG(graph,net,dag,limit,&view,optimized,exclusions[branch],true);
                        if(std::isfinite(geometry.proxy)) {
                            count("joint_dp_calls");
                            solved=solveJointDAG(graph,net,dag,limit,&view,optimized,exclusions[branch],false,&geometry.restrictions);
                        }
                    } else {count("joint_dp_calls");solved=solveJointDAG(graph,net,dag,limit,&view,optimized,exclusions[branch]);}
                    }
                    count("joint_dp_states",solved.states);count("joint_dp_interval_updates",solved.intervals);
                    count("completed_dp_edge_cache_hits",solved.edgeCacheHits);
                    count("completed_dp_edge_cache_misses",solved.edgeCacheMisses);
                    if(!std::isfinite(solved.proxy)) {state.reason="NO_DAG_ROUTE";continue;}
                    const auto validateStart=Clock::now();
                    candidate=std::move(solved.route);
                    const bool valid=normalizeJointRoute(graph,net,candidate,&view);
                    validationSeconds+=elapsed(validateStart);
                    if(valid) {found=true;proxy=solved.proxy;count("joint_dp_success");break;}
                    count("nonlocal_conflicts");
                    state.reason="CONFLICT_UNRESOLVED";
                    // Each child excludes one selected physical gateway occurrence. Bounds
                    // limit conflict resolution work, never final HBT quantity.
                    for(const auto& selected:solved.hbtChoices) {
                        auto next=exclusions[branch];next.insert(selected);
                        if(std::find(exclusions.begin(),exclusions.end(),next)==exclusions.end()) exclusions.push_back(std::move(next));
                    }
                    count("conflict_resolve_attempts");
                }
            }
        } catch(const SearchTimeout&) {count(maze?"maze_timeouts":"joint_dp_timeout");state.reason="SEARCH_LIMIT";}
          catch(const DAGWorkLimit& error) {count("dag_work_limit");state.reason=error.what();}
          catch(const std::out_of_range& error) {state.reason=error.what();}
        if(!found) {
            if(!maze) count("joint_dp_failed");
            if(net<10
#ifdef CUGR_JDAG_NET_PROFILE
               || Profile::current()
#endif
               ) std::cout<<"JDAG_FAILED net="<<net<<" pins="<<graph.terminals(net).size()
                <<" expansion="<<expansion<<" reason="<<state.reason<<std::endl;
            return false;
        }
        const auto start=Clock::now();
        PreparedRoute prepared;
        const bool replacing=bool(state.prepared);
        const size_t oldH=state.prepared?state.prepared->hbtSites().size():0;
#ifdef CUGR_JDAG_NET_PROFILE
        diagnosticTask.outcome="NO_IMPROVEMENT_OR_COMMIT_REJECTED";
#endif
        if(!publishJdagRoute(graph,net,state.prepared,candidate,prepared,alphaO,force)) return false;
#ifdef CUGR_JDAG_NET_PROFILE
        diagnosticTask.outcome="ACCEPTED";
        if(Profile::current()) {
            double overflowDelta=0;
            if(state.prepared) overflowDelta=-graph.overflowSquaredDelta(prepared,state.prepared);
            else for(const auto& r:prepared->resources()) {
                const double after=graph.demand().at(r.first),before=after-r.second,capacity=graph.capacity(r.first);
                const double a=std::max(0.,after-capacity),b=std::max(0.,before-capacity);
                overflowDelta+=a*a-b*b;
            }
            const double costDelta=prepared->cost()-(state.prepared?state.prepared->cost():0);
            const double searchDelta=graph.searchCost(*prepared)-(state.prepared?graph.searchCost(*state.prepared):0);
            const char* reason=force?"CONNECTIVITY_PARTNER":!state.prepared?"INITIAL_CONNECTIVITY":
                costDelta+alphaO*overflowDelta<-1e-9?"REAL_OBJECTIVE":overflowDelta<-1e-12?"OVERFLOW":"FROZEN_SEARCH_PRICE";
            std::cout<<"JDAG_ACCEPT "<<Json{{"net_id",net},{"reason",reason},{"maze",maze},
                {"delta_base",costDelta},{"delta_overflow_squared",overflowDelta},
                {"delta_objective",costDelta+alphaO*overflowDelta},{"delta_search",searchDelta}}.dump()<<std::endl;
        }
#endif
        state.route=std::move(candidate);state.prepared=prepared;state.method.swap(method);state.reason.clear();
        state.proxy=proxy;
        state.topology.reset(); // Work memory released per net; static skeleton rebuilt only for selected reroutes.
        if(replacing) count(prepared->hbtSites().size()>oldH?"hbt_increased_net_count":
              prepared->hbtSites().size()<oldH?"hbt_decreased_net_count":"hbt_unchanged_net_count");
        count("joint_dp_committed",maze?0:1);
        commitSeconds+=elapsed(start);
        return true;
    };
    auto pressured=[&](int net) {
        if(!current[net].prepared) return true;
        for(const auto& r:current[net].prepared->resources()) {
            auto it=graph.demand().find(r.first);
            if(it!=graph.demand().end() && it->second>graph.capacity(r.first)+1e-12) return true;
        }
        return false;
    };
    auto mazeGroup=[&](int net,const Deadline& parent) {
        std::set<int> partners=current[net].blockers;
        if(current[net].prepared) for(const auto& r:current[net].prepared->resources()) {
            const auto used=graph.demand().find(r.first);
            if(used!=graph.demand().end() && used->second>graph.capacity(r.first)+1e-12)
                for(int owner:graph.users(r.first)) if(owner!=net) partners.insert(owner);
        }
        const int maxPartners=integer(cfg.value("jdag_conflict_attempts",Json(16)));
        int attempted=0;
        for(int owner:partners) {
            if(parent.expired() || attempted>=maxPartners) break;
            if(owner==net || !current[owner].prepared) continue;
            ++attempted;
            for(int reverse:{0,1}) {
                if(parent.expired()) break;
                const std::vector<int> ids=reverse?std::vector<int>{owner,net}:std::vector<int>{net,owner};
                count("maze_group_attempts");
                try {
                    State next[2];std::vector<PreparedRoute> prepared;
                    prepared.reserve(2);
                    for(int i=0;i<2;++i) {
                        Deadline limit(parent,netSeconds);
                        const auto view=graph.groupView(ids[i],ids,prepared);
                        count("stage3_maze_calls");
                        Routes routes;
                        {AccumulatedSeconds timer(mazeSeconds);
                        routes=SparseMaze(graph,ids[i],limit,&view).seed(cfg.value("sparse_stride",4),false);}
                        if(routes.empty()) break;
                        next[i].route=std::move(routes.front());
                        graph.validate(ids[i],next[i].route,&view);
                        next[i].prepared=graph.prepareRoute(ids[i],next[i].route);
                        next[i].method="sparse_maze";prepared.push_back(next[i].prepared);
                    }
                    if(prepared.size()!=2) continue;
                    const auto outside=graph.groupView(ids.front(),ids);
                    Demand combined;
                    double oldCost=0,newCost=0,oldSearch=0,newSearch=0;
                    bool repair=false;
                    for(int i=0;i<2;++i) {
                        repair|=!current[ids[i]].prepared;
                        oldCost+=physical(current[ids[i]].prepared);newCost+=prepared[i]->cost();
                        if(current[ids[i]].prepared) oldSearch+=graph.searchCost(*current[ids[i]].prepared);
                        newSearch+=graph.searchCost(*prepared[i]);
                        for(const auto& r:prepared[i]->resources()) combined[r.first]+=r.second;
                    }
                    const double before=graph.overflowSquared(),after=graph.overflowSquared(&combined,&outside);
                    if(!repair && !(after+1e-12<before || newCost-oldCost+alphaO*(after-before)<-1e-9 ||
                                      newSearch+1e-9<oldSearch)) continue;
                    // All allocations, complete tree checks and publication strings precede
                    // the existing atomic transaction. Views never modify the real ledger.
                    bool committed;
                    {Measured measured(Timing::Commit);AccumulatedSeconds timer(commitSeconds);
                    committed=graph.replaceGroup(ids,prepared);}
                    if(!committed) continue;
                    int hbtChange[2]={0,0};
                    for(int i=0;i<2;++i) {
                        if(current[ids[i]].prepared) {
                            const auto a=current[ids[i]].prepared->hbtSites().size(),b=prepared[i]->hbtSites().size();
                            hbtChange[i]=b>a?1:b<a?-1:0;
                        }
                        current[ids[i]].swap(next[i]);
                    }
                    for(int i=0;i<2;++i) if(next[i].prepared)
                        count(hbtChange[i]>0?"hbt_increased_net_count":hbtChange[i]<0?"hbt_decreased_net_count":"hbt_unchanged_net_count");
                    count("maze_group_accepted");
#ifdef CUGR_JDAG_NET_PROFILE
                    if(Profile::current()) std::cout<<"JDAG_GROUP_ACCEPT "<<Json{{"nets",ids},
                        {"reason",repair?"CONNECTIVITY_GROUP":after+1e-12<before?"OVERFLOW":
                            newCost-oldCost+alphaO*(after-before)<-1e-9?"REAL_OBJECTIVE":"FROZEN_SEARCH_PRICE"},
                        {"delta_base",newCost-oldCost},{"delta_overflow_squared",after-before},
                        {"delta_search",newSearch-oldSearch}}.dump()<<std::endl;
#endif
                    return true;
                } catch(const SearchTimeout&) {count("maze_group_timeouts");}
            }
        }
        return false;
    };
    for(int stage:stages) {
        Measured stageTime(stage==1?Timing::Stage1:stage==2?Timing::Stage2:Timing::Stage3);
        const auto start=Clock::now();
        if(stage==3) graph.capacityPolicy(CapacityPolicy::JDAGFinalStrict);
        Deadline deadline(stage==1?positive(cfg,"seed_seconds",1200):positive(cfg,"stage_seconds",15));
        size_t processed=0;
        if(stage==1) for(int net:order) {
            if(deadline.expired()) break;
            attempt(net,0,deadline,false,false);
            if(++processed%1000==0) std::cout<<"JDAG_PROGRESS stage=1 nets="<<processed
                <<" connected="<<current.size()-sums().first
                <<" seconds="<<elapsed(start)<<std::endl;
        } else {
            const int rounds=stage==2?iterations:mazeRounds;
            for(int round=0;round<rounds && !deadline.expired();++round) {
                if(stage==2) {graph.updateJdagPrices(eta);count("stage2_iterations");}
                size_t changes=0;
                auto work=order;
                std::stable_sort(work.begin(),work.end(),[&](int a,int b) {
                    return bool(current[a].prepared)<bool(current[b].prepared);
                });
                for(int net:work) {
                    if(deadline.expired()) break;
                    if(pressured(net)) changes+=attempt(net,unsigned(round+1),deadline,stage==3,false);
                    if(stage==3 && pressured(net) && cfg.value("jdag_maze_group_repair",true)) changes+=mazeGroup(net,deadline);
                    if(stage==2 && !current[net].prepared && !current[net].blockers.empty()) {
                        // Release one actual HBT blocker and restore both owners on failure.
                        const int owner=*current[net].blockers.begin();
                        if(!current[owner].prepared) continue;
                        const auto saved=current[owner];
                        graph.release(owner);current[owner].prepared.reset();
                        auto restore=[&]() {
                            if(current[net].prepared) {graph.release(net);current[net]=State{};}
                            if(current[owner].prepared) {graph.release(owner);current[owner].prepared.reset();}
                            const auto policy=graph.capacityPolicy();
                            graph.capacityPolicy(CapacityPolicy::JDAGIntermediate);
                            try {graph.commitPrepared(owner,saved.prepared);}
                            catch(...) {graph.capacityPolicy(policy);throw;}
                            graph.capacityPolicy(policy);current[owner]=saved;
                        };
                        bool repaired=false;
                        try {
                            repaired=attempt(net,unsigned(round+1),deadline,stage==3,false) &&
                                     attempt(owner,unsigned(round+1),deadline,stage==3,true);
                        } catch(...) {restore();throw;}
                        if(repaired) ++changes;else restore();
                    }
                }
                saveBest();
                if(!changes) break;
            }
        }
        saveBest();
        const auto score=sums();
        report["stages"].push_back({{"stage",stage},{"seconds",elapsed(start)},{"unrouted",score.first},
            {"total_objective",score.second},{"overflow_squared",graph.overflowSquared()},
            {"stop_reason",deadline.expired()?"SEARCH_LIMIT":"TASKS_COMPLETE"}});
        std::cout<<"JDAG_STAGE "<<report["stages"].back().dump()<<std::endl;
    }
    if(!best.empty()) {
        for(int net:order) if(current[net].prepared) graph.release(net);
        for(size_t net=0;net<best.size();++net) {
            graph.commit(int(net),best[net]);current[net].route=std::move(best[net]);
            current[net].prepared=graph.prepareRoute(net,current[net].route);
            current[net].method=bestMethods[net];current[net].reason.clear();
            current[net].proxy=bestProxies[net];
        }
    }
    Routes routes;std::vector<bool> routed;
    size_t missing=0,viaViolations=0,hbtViolations=0,proxyNets=0;double wireOverflow=0,viaOverflow=0,maxOver=0,base=0,proxyTotal=0;
    for(const auto& n:current) {
        routes.push_back(n.route);routed.push_back(bool(n.prepared));missing+=!n.prepared;base+=physical(n.prepared);
        if(n.prepared && std::isfinite(n.proxy)) {proxyTotal+=n.proxy;++proxyNets;}
    }
    for(const auto& r:graph.demand()) {
        const double over=std::max(0.,r.second-graph.capacity(r.first));maxOver=std::max(maxOver,over);
        const auto type=graph.location(r.first).type;
        if(type==GREdgeType::WIRE) wireOverflow+=over;
        else if(type==GREdgeType::VIA) {viaOverflow+=over;viaViolations+=over>1e-12;}
        else hbtViolations+=over>1e-12;
    }
    {Measured measured(Timing::Output);AccumulatedSeconds timer(outputSeconds);
    report["metrics"]=writeSolution(graph,routes,output,&routed);}
    report["status"]=missing?"PARTIAL_ROUTE":maxOver>1e-12?"ROUTED_WITH_OVERFLOW":"SUCCESS";
    report["algorithm"]="F2F-JDAG";report["routing_mode"]="f2f_jdag";report["thread_count"]=1;
    report["total_nets"]=current.size();report["unrouted_nets"]=missing;report["routed_nets"]=current.size()-missing;
    report["wire_overflow"]=wireOverflow;report["via_capacity_overflow"]=viaOverflow;report["hbt_capacity_overflow"]=hbtViolations;
    report["via_capacity_violations"]=viaViolations;report["max_overflow"]=maxOver;
    report["base_objective"]=base;report["overflow_penalty"]=alphaO*graph.overflowSquared();
    report["total_objective"]=base+alphaO*graph.overflowSquared();
    report["hbt_candidate_seconds"]=nullptr;report["wire_generation_seconds"]=nullptr;
    report["backtrace_seconds"]=nullptr;report["augmentation_seconds"]=nullptr;report["maze_seconds"]=mazeSeconds;
    report["guide_output_seconds"]=outputSeconds;
    report["timing_details"]="dag_build includes HBT queries; joint_dp includes wire scoring and backtrace; diagnostic Profile separates nested scopes";
    report["dag_build_seconds"]=buildSeconds;report["joint_dp_seconds"]=dpSeconds;report["flute_seconds"]=fluteSeconds;
    report["validation_seconds"]=validationSeconds;report["commit_seconds"]=commitSeconds;
    for(auto it=stats.begin();it!=stats.end();++it) report[it.key()]=it.value();
    report["routing_seconds"]=elapsed(begin)+report.value("initialization_seconds",0.);
    report["router_wall_seconds"]=report["routing_seconds"];
    report["timing_scope"]="router entry through guides; input import and final JSON write excluded";
    report["capacity_policy"]="Wire/Via negotiable stages 1/2; stage 3 strict; HBT always strict";
    report["git_commit"]=CUGR_JDAG_COMMIT;
    report["cross_die_nets"]=report["inventory"]["cross_die_nets"];
    report["local_nets"]=current.size()-report["inventory"]["cross_die_nets"].get<size_t>();
    report["hbt_violations"]=hbtViolations;
    report["illegal_edge_count"]=0;report["illegal_hbt_count"]=0;report["hbt_spacing_conflicts"]=0;
    report["paper_weight_units"]={{"wire_um","cost per micrometre"},{"via","cost per physical via"},
        {"hbt","cost per physical site"},{"overflow","cost per squared resource demand"}};
    report["total_wirelength_um"]=report["metrics"]["wirelength_um"];
    report["top_wirelength_um"]=report["metrics"]["wire_um_by_die"][0];
    report["bottom_wirelength_um"]=report["metrics"]["wire_um_by_die"][1];
    report["via_count"]=report["metrics"]["via_count"];
    report["used_hbt"]=report["metrics"]["used_hbt"];
    report["physical_route_cost"]=base;
    report["joint_dp_proxy_cost"]=proxyTotal;report["joint_dp_proxy_nets"]=proxyNets;
    report["proxy_scope"]="sum of retained DP routes with known proxy; maze routes excluded";
    report["net_order"]="bonded representative access HPWL ascending, stable Net ID";
    report["layer_counts"]={graph.model.dies[0]->grid.getNumLayers(),graph.model.dies[1]->grid.getNumLayers()};
    report["unrestricted_optimality_gap"]=nullptr;
    report["fallback_reasons"]=Json::array();
    for(const auto& stage:report["stages"]) report["stage"+std::to_string(stage["stage"].get<int>())+"_seconds"]=stage["seconds"];
    std::ofstream methods(output+"/net_methods.tsv");
    methods<<"net_id\tmethod\treason\n";
    for(size_t n=0;n<current.size();++n) methods<<n<<'\t'<<current[n].method<<'\t'<<current[n].reason<<'\n';
    methods.close();
    rusage usage{};getrusage(RUSAGE_SELF,&usage);report["router_max_rss_kb"]=usage.ru_maxrss;
    std::ofstream statsFile;statsFile.exceptions(std::ios::failbit|std::ios::badbit);
    statsFile.open(output+"/routing_statistics.json");statsFile<<report.dump(2)<<'\n';statsFile.close();
    return missing || maxOver>1e-12?2:0;
}
}

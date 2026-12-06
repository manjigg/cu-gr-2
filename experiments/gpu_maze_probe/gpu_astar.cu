// GPU bucket-parallel A* probe: one CUDA block per search, threads expand the
// current f-bucket cooperatively.  Uniform grid weights keep the Manhattan
// heuristic consistent; the production maze uses the same f-monotone A* order.
#include <cstdio>
#include <cstdlib>
#include <cuda_runtime.h>
#include <vector>
#include <queue>
#include <tuple>
#include <chrono>
#include <algorithm>
#include <climits>

static int W=256,H=256,L=7,N=0,K=1;
static const int INF=1000000000;
static int FMAX=4096;
static int POOL=0;

__device__ __host__ __forceinline__ bool blocked(int i){ return ((unsigned)(i*2654435761u)>>4)%10u==0u; }
__device__ __host__ __forceinline__ int weight(int a,int b){ (void)a;(void)b; return 1; }

static double now(){ using namespace std::chrono; return duration<double>(steady_clock::now().time_since_epoch()).count(); }

struct Entry { int node; int next; };

__global__ void init_g(int* g,int n){ int i=blockIdx.x*blockDim.x+threadIdx.x; if(i<n) g[i]=INF; }

__device__ __host__ __forceinline__ int heur(int u,int t,int W,int H,int L){
    int x=u%W,y=(u/W)%H,z=u/(W*H);
    int tx=t%W,ty=(t/W)%H,tz=t/(W*H);
    return abs(x-tx)+abs(y-ty)+abs(z-tz);
}

__global__ void astar_batch(const int* __restrict__ src,const int* __restrict__ tgt,
                            int* __restrict__ gAll,Entry* __restrict__ poolAll,
                            int* __restrict__ poolUsed,int* __restrict__ outDist,
                            int N,int FMAX,int POOL,int W,int H,int L) {
    extern __shared__ int head[]; // FMAX counters
    const int k=blockIdx.x;
    const int tid=threadIdx.x, nt=blockDim.x;
    int* g=gAll+(size_t)k*N;
    Entry* pool=poolAll+(size_t)k*POOL;
    __shared__ int active, done, poolCount;
    for(int i=tid;i<FMAX;i+=nt) head[i]=-1;
    if(tid==0){ active=0; done=0; poolCount=0; }
    __syncthreads();
    int s=src[k], t=tgt[k];
    if(tid==0) g[s]=0;
    __syncthreads();
    int f0=heur(s,t,W,H,L);
    auto push=[&](int v,int f){
        if(f<0||f>=FMAX) return;
        int e=atomicAdd(&poolCount,1);
        if(e>=POOL) return;
        int old;
        do { old=head[f]; pool[e].node=v; pool[e].next=old; __threadfence_block(); }
        while(atomicCAS(&head[f],old,e)!=old);
    };
    if(tid==0) push(s,f0);
    __syncthreads();
    for(int f=0; f<FMAX && !done; ++f) {
        while(!done) {
            if(tid==0) active=0;
            __syncthreads();
            int e=-1;
            do {
                e=head[f];
                if(e<0) break;
                int nxt=pool[e].next;
                if(atomicCAS(&head[f],e,nxt)==e) break;
            } while(true);
            if(e>=0) {
                int u=pool[e].node;
                atomicAdd(&active,1); // any successful pop keeps the bucket alive
                if(g[u]+heur(u,t,W,H,L)==f) { // not stale
                    if(u==t) done=1;
                    else {
                        int du=g[u];
                        int x=u%W,y=(u/W)%H,z=u/(W*H);
                        #define TRY(v) do { if(!blocked(v)){ int nd=du+weight(u,v); \
                            if(nd<g[v]) { int old=atomicMin(&g[v],nd); \
                                if(nd<old) push(v,nd+heur(v,t,W,H,L)); } } } while(0)
                        if(x>0) TRY(u-1);
                        if(x+1<W) TRY(u+1);
                        if(y>0) TRY(u-W);
                        if(y+1<H) TRY(u+W);
                        if(z>0) TRY(u-W*H);
                        if(z+1<L) TRY(u+W*H);
                        #undef TRY
                    }
                }
            }
            __syncthreads();
            if(active==0) break;
        }
    }
    if(tid==0) outDist[k]=g[t];
}


static int cpu_dijkstra(int source,int target){
    std::vector<int> g(N,INF);
    using P=std::pair<int,int>;
    std::priority_queue<P,std::vector<P>,std::greater<P>> pq;
    g[source]=0; pq.push({0,source});
    while(!pq.empty()){
        auto top=pq.top(); pq.pop(); int d=top.first,u=top.second;
        if(d!=g[u]) continue;
        if(u==target) return d;
        int x=u%W,y=(u/W)%H,z=u/(W*H);
        auto tryv=[&](int v){ if(blocked(v)) return; int nd=d+1; if(nd<g[v]){ g[v]=nd; pq.push({nd,v}); } };
        if(x>0) tryv(u-1); if(x+1<W) tryv(u+1);
        if(y>0) tryv(u-W); if(y+1<H) tryv(u+W);
        if(z>0) tryv(u-W*H); if(z+1<L) tryv(u+W*H);
    }
    return g[target];
}

static std::vector<int> cpu_astar(int source,int target,long long& expanded){
    std::vector<int> g(N,INF); std::vector<char> done(N,0);
    using P=std::tuple<long long,long long,int>;
    std::priority_queue<P,std::vector<P>,std::greater<P>> pq;
    auto h=[&](int u){ return (long long)heur(u,target,W,H,L); };
    g[source]=0; pq.push({h(source),0,source}); expanded=0;
    while(!pq.empty()){
        auto top=pq.top(); pq.pop(); int u=std::get<2>(top);
        if(done[u]) continue; done[u]=1; ++expanded;
        if(u==target) break;
        int du=g[u],x=u%W,y=(u/W)%H,z=u/(W*H);
        auto tryv=[&](int v){ if(blocked(v)||done[v]) return; int nd=du+weight(u,v); if(nd<g[v]){ g[v]=nd; pq.push({(long long)nd+h(v),-(long long)nd,v}); } };
        if(x>0) tryv(u-1); if(x+1<W) tryv(u+1);
        if(y>0) tryv(u-W); if(y+1<H) tryv(u+W);
        if(z>0) tryv(u-W*H); if(z+1<L) tryv(u+W*H);
    }
    return g;
}

int main(int argc,char**argv){
    if(argc>1) W=atoi(argv[1]); if(argc>2) H=atoi(argv[2]); if(argc>3) L=atoi(argv[3]); if(argc>4) K=atoi(argv[4]);
    N=W*H*L; FMAX=4*(W+H+L); POOL=8*N;
    printf("grid %dx%dx%d N=%d K=%d FMAX=%d pool=%d\n",W,H,L,N,K,FMAX,POOL);
    std::vector<int> src(K),tgt(K); long long cks=0;
    for(int k=0;k<K;k++){ src[k]=(k*7919+1)%N; tgt[k]=N-1-((k*104729)%1000); }
    if(argc>6 && K>=1){ src[0]=atoi(argv[5]); tgt[0]=atoi(argv[6]); }
    // CPU single
    double t0=now(); long long ex=0; auto d=cpu_astar(src[0],tgt[0],ex); double tc=now()-t0;
    printf("CPU A* single: %.4f s expanded %lld d=%d\n",tc,ex,d[tgt[0]]);
    // CPU batch (sequential)
    t0=now(); cks=0;
    for(int k=0;k<K;k++){ long long e2; auto dd=cpu_astar(src[k],tgt[k],e2); cks+=dd[tgt[k]]; }
    double tcb=now()-t0;
    printf("CPU A* batch %d: %.4f s cks=%lld\n",K,tcb,cks);
    int *gAll,*srcD,*tgtD,*distD,*poolUsed;
    Entry* poolD;
    cudaMalloc(&gAll,(size_t)sizeof(int)*N*K);
    cudaMalloc(&srcD,sizeof(int)*K); cudaMalloc(&tgtD,sizeof(int)*K); cudaMalloc(&distD,sizeof(int)*K);
    cudaMalloc(&poolD,(size_t)sizeof(Entry)*POOL*K);
    cudaMalloc(&poolUsed,sizeof(int)*K);
    init_g<<<(N*K+255)/256,256>>>(gAll,N*K);
    cudaMemcpy(srcD,src.data(),sizeof(int)*K,cudaMemcpyHostToDevice);
    cudaMemcpy(tgtD,tgt.data(),sizeof(int)*K,cudaMemcpyHostToDevice);
    cudaDeviceSynchronize();
    t0=now();
    astar_batch<<<K,128,sizeof(int)*FMAX>>>(srcD,tgtD,gAll,poolD,poolUsed,distD,N,FMAX,POOL,W,H,L);
    cudaError_t err=cudaDeviceSynchronize();
    double tg=now()-t0;
    if(err!=cudaSuccess) printf("CUDA error: %s\n",cudaGetErrorString(err));
    std::vector<int> hd(K); cudaMemcpy(hd.data(),distD,sizeof(int)*K,cudaMemcpyDeviceToHost);
    long long gks=0; long long bad=0;
    for(int k=0;k<K;k++){ gks+=hd[k]; long long e2; auto dd=cpu_astar(src[k],tgt[k],e2);
        if(dd[tgt[k]]!=hd[k]) { ++bad; int dij=cpu_dijkstra(src[k],tgt[k]); printf("  mismatch k=%d src=%d tgt=%d cpu=%d gpu=%d dijkstra=%d\n",k,src[k],tgt[k],dd[tgt[k]],hd[k],dij); } }
    printf("GPU A* batch %d: %.4f s cks=%lld mismatch=%lld speedup=%.2fx\n",K,tg,gks,bad,tcb/tg);
    cudaFree(gAll);cudaFree(srcD);cudaFree(tgtD);cudaFree(distD);cudaFree(poolD);cudaFree(poolUsed);
    return 0;
}

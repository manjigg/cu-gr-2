// GPU vs CPU grid shortest-path probe for the F2F-JDAG maze study.
// Same 3D grid/neighbor structure as the bonded maze; synthetic weights.
#include <cstdio>
#include <cstdlib>
#include <cuda_runtime.h>
#include <vector>
#include <queue>
#include <chrono>
#include <algorithm>
#include <climits>
#include <utility>
#include <tuple>

static int W=256,H=256,L=7,N=0,BATCH=1;
static const int INF=1000000000;

__device__ __host__ __forceinline__ bool blocked(int idx) {
    return ((unsigned)(idx*2654435761u) >> 4) % 10u == 0u;
}
__device__ __host__ __forceinline__ int edge_weight(int a,int b) {
#ifdef UNIFORM_WEIGHTS
    (void)a; (void)b; return 1;
#else
    return 1 + int(((unsigned)(a*2654435761u) ^ (unsigned)(b*2246822519u)) % 16u);
#endif
}

static double now(){ using namespace std::chrono; return duration<double>(steady_clock::now().time_since_epoch()).count(); }

__global__ void set_inf(int* d,int n){ int i=blockIdx.x*blockDim.x+threadIdx.x; if(i<n) d[i]=INF; }

__global__ void relax1(const int* __restrict__ fr,int n,int* __restrict__ dist,
                       int* __restrict__ nx,int* __restrict__ nc,int cap,
                       int W,int H,int L) {
    int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=n) return;
    int u=fr[i], du=dist[u];
    if(du>=INF) return;
    int x=u%W, y=(u/W)%H, z=u/(W*H);
    #define TRY(v) do { if(!blocked(v)){ int nd=du+edge_weight(u,v); if(nd<dist[v]){ int old=atomicMin(&dist[v],nd); if(nd<old){ int j=atomicAdd(&nc[0],1); if(j<cap) nx[j]=v; } } } } while(0)
    if(x>0) TRY(u-1);
    if(x+1<W) TRY(u+1);
    if(y>0) TRY(u-W);
    if(y+1<H) TRY(u+W);
    if(z>0) TRY(u-W*H);
    if(z+1<L) TRY(u+W*H);
    #undef TRY
}

__global__ void relaxb(const int* __restrict__ key,const int* __restrict__ fr,int n,
                       int* __restrict__ distAll,int* __restrict__ nxAll,int* __restrict__ nc,
                       int cap,int N,int W,int H,int L) {
    int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=n) return;
    int k=key[i], u=fr[i];
    int* dist=distAll+(size_t)k*N;
    int du=dist[u];
    if(du>=INF) return;
    int x=u%W, y=(u/W)%H, z=u/(W*H);
    #define TRY(v) do { if(!blocked(v)){ int nd=du+edge_weight(u,v); if(nd<dist[v]){ int old=atomicMin(&dist[v],nd); if(nd<old){ int j=atomicAdd(&nc[k],1); if(j<cap) nxAll[(size_t)k*cap+j]=v; } } } } while(0)
    if(x>0) TRY(u-1);
    if(x+1<W) TRY(u+1);
    if(y>0) TRY(u-W);
    if(y+1<H) TRY(u+W);
    if(z>0) TRY(u-W*H);
    if(z+1<L) TRY(u+W*H);
    #undef TRY
}

static std::vector<int> cpu_dijkstra(int source) {
    std::vector<int> dist(N,INF);
    using P=std::pair<int,int>;
    std::priority_queue<P,std::vector<P>,std::greater<P>> pq;
    dist[source]=0; pq.push({0,source});
    while(!pq.empty()) {
        auto top=pq.top(); pq.pop();
        int d=top.first, u=top.second;
        if(d!=dist[u]) continue;
        int x=u%W, y=(u/W)%H, z=u/(W*H);
        auto tryv=[&](int v){ if(blocked(v)) return; int nd=d+edge_weight(u,v); if(nd<dist[v]){ dist[v]=nd; pq.push({nd,v}); } };
        if(x>0) tryv(u-1);
        if(x+1<W) tryv(u+1);
        if(y>0) tryv(u-W);
        if(y+1<H) tryv(u+W);
        if(z>0) tryv(u-W*H);
        if(z+1<L) tryv(u+W*H);
    }
    return dist;
}

static double gpu_single(int source,int* outLast) {
    const int cap=6*N;
    int *dist,*fr,*nx,*nc; cudaMalloc(&dist,sizeof(int)*N); cudaMalloc(&fr,sizeof(int)*N); cudaMalloc(&nx,sizeof(int)*cap); cudaMalloc(&nc,sizeof(int));
    set_inf<<<(N+255)/256,256>>>(dist,N);
    int hz=0,hsrc=source,one=1;
    cudaMemcpy(dist+source,&hz,sizeof(int),cudaMemcpyHostToDevice);
    cudaMemcpy(fr,&hsrc,sizeof(int),cudaMemcpyHostToDevice);
    cudaMemcpy(nc,&one,sizeof(int),cudaMemcpyHostToDevice);
    int count=1; cudaDeviceSynchronize();
    double t0=now();
    for(int iter=0; iter<20000 && count>0; ++iter) {
        cudaMemcpy(nc,&hz,sizeof(int),cudaMemcpyHostToDevice);
        relax1<<<(count+255)/256,256>>>(fr,count,dist,nx,nc,cap,W,H,L);
        cudaMemcpy(&count,nc,sizeof(int),cudaMemcpyDeviceToHost);
        if(count>cap) count=cap;
        std::swap(fr,nx);
    }
    cudaDeviceSynchronize();
    double s=now()-t0;
    cudaMemcpy(outLast,dist+(N-1),sizeof(int),cudaMemcpyDeviceToHost);
    cudaFree(dist);cudaFree(fr);cudaFree(nx);cudaFree(nc);
    return s;
}

static double gpu_batch(const std::vector<int>& sources,std::vector<int>& last,int batch) {
    const int cap=6*N;
    int *distAll,*fr,*nx,*nc,*key;
    cudaMalloc(&distAll,(size_t)sizeof(int)*N*batch);
    cudaMalloc(&fr,(size_t)sizeof(int)*cap*batch);
    cudaMalloc(&nx,(size_t)sizeof(int)*cap*batch);
    cudaMalloc(&nc,(size_t)sizeof(int)*batch);
    cudaMalloc(&key,(size_t)sizeof(int)*cap*batch);
    cudaMemset(distAll,0x7f,(size_t)sizeof(int)*N*batch);
    // exact INF per batch
    std::vector<int> hk(batch), hn(batch), hc(batch,1);
    for(int k=0;k<batch;k++){ hk[k]=k; hn[k]=sources[k]; }
    for(int k=0;k<batch;k++){ int z=0; cudaMemcpy(distAll+(size_t)k*N+sources[k],&z,sizeof(int),cudaMemcpyHostToDevice); }
    cudaMemcpy(key,hk.data(),sizeof(int)*batch,cudaMemcpyHostToDevice);
    cudaMemcpy(fr,hn.data(),sizeof(int)*batch,cudaMemcpyHostToDevice);
    cudaMemcpy(nc,hc.data(),sizeof(int)*batch,cudaMemcpyHostToDevice);
    int total=batch; cudaDeviceSynchronize();
    double t0=now();
    for(int iter=0; iter<20000 && total>0; ++iter) {
        std::vector<int> zero(batch,0);
        cudaMemcpy(nc,zero.data(),sizeof(int)*batch,cudaMemcpyHostToDevice);
        relaxb<<<(total+255)/256,256>>>(key,fr,total,distAll,nx,nc,cap,N,W,H,L);
        cudaMemcpy(hc.data(),nc,sizeof(int)*batch,cudaMemcpyDeviceToHost);
        total=0; for(int k=0;k<batch;k++){ if(hc[k]>cap) hc[k]=cap; total+=hc[k]; }
        if(!total) break;
        std::vector<int> fk,fn; fk.reserve(total); fn.reserve(total);
        std::vector<int> tmp;
        for(int k=0;k<batch;k++) {
            if(!hc[k]) continue;
            tmp.resize(hc[k]);
            cudaMemcpy(tmp.data(),nx+(size_t)k*cap,sizeof(int)*hc[k],cudaMemcpyDeviceToHost);
            for(int j=0;j<hc[k];j++){ fk.push_back(k); fn.push_back(tmp[j]); }
        }
        cudaMemcpy(key,fk.data(),sizeof(int)*total,cudaMemcpyHostToDevice);
        cudaMemcpy(fr,fn.data(),sizeof(int)*total,cudaMemcpyHostToDevice);
    }
    cudaDeviceSynchronize();
    double s=now()-t0;
    last.resize(batch);
    for(int k=0;k<batch;k++) cudaMemcpy(&last[k],distAll+(size_t)k*N+(N-1),sizeof(int),cudaMemcpyDeviceToHost);
    cudaFree(distAll);cudaFree(fr);cudaFree(nx);cudaFree(nc);cudaFree(key);
    return s;
}


static std::pair<double,long long> cpu_astar(int source,int target) {
    std::vector<int> g(N,INF);
    std::vector<char> done(N,0);
    using P=std::tuple<long long,long long,int>;
    std::priority_queue<P,std::vector<P>,std::greater<P>> pq;
    auto h=[&](int u){ int x=u%W,y=(u/W)%H,z=u/(W*H); int tx=target%W,ty=(target/W)%H,tz=target/(W*H); return (long long)std::abs(x-tx)+std::abs(y-ty)+std::abs(z-tz); };
    g[source]=0; pq.push({h(source),0,source});
    long long expanded=0;
    double t0=now();
    while(!pq.empty()) {
        auto top=pq.top(); pq.pop();
        int u=std::get<2>(top);
        if(done[u]) continue;
        done[u]=1; ++expanded;
        if(u==target) break;
        int du=g[u];
        int x=u%W,y=(u/W)%H,z=u/(W*H);
        auto tryv=[&](int v){ if(blocked(v)||done[v]) return; int nd=du+edge_weight(u,v); if(nd<g[v]){ g[v]=nd; pq.push({(long long)nd+h(v),-(long long)nd,v}); } };
        if(x>0) tryv(u-1); if(x+1<W) tryv(u+1);
        if(y>0) tryv(u-W); if(y+1<H) tryv(u+W);
        if(z>0) tryv(u-W*H); if(z+1<L) tryv(u+W*H);
    }
    return {now()-t0,expanded};
}

int main(int argc,char** argv){
    if(argc>1) W=atoi(argv[1]); if(argc>2) H=atoi(argv[2]); if(argc>3) L=atoi(argv[3]); if(argc>4) BATCH=atoi(argv[4]);
    N=W*H*L;
    printf("grid %dx%dx%d = %d nodes, batch %d\n",W,H,L,N,BATCH);
    double t0=now(); auto c1=cpu_dijkstra(0); double tc1=now()-t0;
    auto ast=cpu_astar(0,N-1);
    int glast=-1; double tg1=gpu_single(0,&glast);
    printf("single A*: time %.4f s, expanded %lld nodes (dijkstra visits %d) | GPU %.4f s\n",ast.first,ast.second,N,tg1);
    printf("single: CPU %.3f s (d=%d) | GPU %.3f s (d=%d) | speedup %.2fx\n",tc1,c1[N-1],tg1,glast,tc1/tg1);
    t0=now(); std::vector<int> src(BATCH); long long cks=0;
    for(int k=0;k<BATCH;k++){ src[k]=k*7919%N; auto d=cpu_dijkstra(src[k]); cks+=d[N-1]; }
    double tcb=now()-t0;
    std::vector<int> gl; double tgb=gpu_batch(src,gl,BATCH);
    long long gks=0; for(int k=0;k<BATCH;k++) gks+=gl[k];
    printf("batch %d: CPU %.3f s (cks %lld) | GPU %.3f s (cks %lld) | speedup %.2fx\n",BATCH,tcb,cks,tgb,gks,tcb/tgb);
    return 0;
}

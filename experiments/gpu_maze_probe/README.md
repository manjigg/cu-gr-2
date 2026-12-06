# GPU maze probe

Standalone feasibility benchmark (not part of the router build).

Build and run on an A800 (CUDA 11.5):

```bash
nvcc -O3 -std=c++17 -arch=sm_80 -o gpu_maze_bench gpu_maze_bench.cu
nvcc -O3 -std=c++17 -arch=sm_80 -DUNIFORM_WEIGHTS -o gpu_maze_bench_uniform gpu_maze_bench.cu
CUDA_VISIBLE_DEVICES=0 ./gpu_maze_bench_uniform 484 484 7 16
```

Results and interpretation: `docs/paper4/gpu_maze_probe.md`.

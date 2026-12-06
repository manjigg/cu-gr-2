# GPU maze-routing feasibility probe

Branch: `paperV4Teatry`.  Question: can GPU acceleration speed up the
F2F-JDAG Stage 3 maze, which dominates bp (139 s of the 167.6 s
single-thread run, 21.3M node expansions at 5.9 us each)?

Hardware: 4x NVIDIA A800 80GB (sm_80), CUDA 11.5.

## Probe

`experiments/gpu_maze_probe/gpu_maze_bench.cu` implements the same 3D grid
and 6-neighbour structure on a 484x484x7 grid (1,639,792 nodes, 10% blocked)
and compares:

* CPU Dijkstra (binary heap, one thread);
* CPU A* with the Manhattan heuristic and the maze's tie-break (larger g
  first), which is what the production maze uses;
* GPU full-grid frontier relaxation (label-correcting, `atomicMin`), single
  source and a 16-source batch (the batch mimics independent net searches).

Two cost models: uniform weights (a tight heuristic, 30x pruning) and random
weights 1..16 (a weak heuristic that degenerates towards Dijkstra).

## Results (consistent across repeated runs)

Uniform weights (tight heuristic):

| Method | Time | Work |
| --- | ---: | ---: |
| CPU A* | **0.0148 s** | 54,895 expansions |
| GPU full search, single source | 0.0207 s | 1,639,792 nodes |
| CPU Dijkstra, single source | 0.193 s | 1,639,792 nodes |
| GPU full search, batch 16 | 0.286 s | 16 sources |
| CPU Dijkstra, batch 16 (serial) | 2.940 s | 16 sources |

Random weights (weak heuristic): CPU A* expands 1,475,828 nodes (0.360 s),
GPU full search is 0.023 s single / 0.977 s batch 16.

## Interpretation

* The GPU kernel itself is 9-13x faster per visited node than the CPU
  Dijkstra (and ~5-10x on the 16-source batch), so raw grid relaxation does
  accelerate on the A800.
* The production maze, however, is an A* with a tight lower bound: on this
  grid the CPU A* visits 54,895 nodes instead of 1,639,792 (30x pruning) and
  is **faster than the GPU full-grid search** (14.8 ms versus 20.7 ms)
  despite the GPU's per-node advantage.  In the real bp runs the pruning is
  stronger still: 21.3M expansions over 3,453 Stage 3 nets is about 6,177
  expansions per net against a 1.64M-node grid (~265x).
* The real maze also performs per-edge resource/demand checks and HBT site
  exclusivity, which the probe does not model; those checks are latency- and
  branch-heavy and would not map as cleanly as the synthetic relaxation.
* Batch-parallel searches are the GPU's best case, but the CPU evidence
  already shows that batched Stage 3 is slower end to end because HBT-site
  conflicts force serial recomputation (317.8 / 282.2 / 250.9 s versus
  163.8 s for the serial maze).

## Conclusion

A direct GPU port of the maze is **not useful** for this router: it would
lose the A* pruning that makes the CPU search competitive, and the batched
path is blocked by HBT conflicts before GPU throughput matters.  A GPU
approach would need to preserve the heuristic (bucketed/frontier A*) and a
conflict-free decomposition of the HBT assignment; that is a research
project, not an implementation step.  For the paper this is future work.

The probe source is preserved under `experiments/gpu_maze_probe/`.

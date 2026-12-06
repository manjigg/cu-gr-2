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

## Heuristic-preserving GPU A* (the "right way" attempt)

`experiments/gpu_maze_probe/gpu_astar.cu` implements the second approach:
one CUDA block per search, an f-bucket queue in shared memory, lock-free
node lists (with a block fence; without it the list had a visibility race
and produced occasional +2 suboptimal distances), and threads cooperating on
the current f bucket.  This preserves the CPU maze's A* order and pruning.

| Grid | Batch K | CPU A* batch (1 thread, sequential) | GPU A* batch | Speedup | Mismatches |
| --- | ---: | ---: | ---: | ---: | ---: |
| 256x256x7 | 16 | 0.188 s | 0.325 s | 0.58x | 0 |
| 484x484x7 | 16 | 0.572 s | 1.088 s | 0.53x | 0 |
| 484x484x7 | 32 | 1.631 s | 1.098 s | 1.49x | 0 |
| 256x256x7 | 64 | 0.488 s | 0.329 s | 1.48x | 0 |

The GPU wall saturates at about 1.1 s between K=16 and K=32: one block per
search means the A800 is underutilised at small batches, and per-search the
block's f-bucket rounds and `__syncthreads()` are slower than the CPU heap.
At batch >= 32 the concurrent blocks give about 1.5x over the single-thread
CPU sequential batch.  A multi-threaded CPU batch or the router's existing
8-thread mode would close most of that gap, and the real Stage 3 adds
per-edge resource checks, HBT transitions and conflict-driven serial
commits on top of the search.

## Conclusion

* A naive GPU port (full-grid relaxation) is **not useful**: it loses the
  A* pruning (30x on the probe grid, ~265x on bp) and is slower than the
  CPU A* even though the kernel is 9-13x faster per visited node.
* A heuristic-preserving GPU A* is correct and, at batch >= 32, about 1.5x
  faster than a single-thread CPU sequential batch on synthetic searches.
  That is a modest gain, available only for conflict-free net batches; the
  router's batched Stage 3 is already 1.5-1.9x slower because of HBT-site
  conflicts, and the search is only part of the Stage 3 time.
* For the current paper the GPU is therefore a future-work direction, not
  a practical accelerator; the useful version would need a conflict-free
  HBT-region decomposition feeding large batched GPU A* searches.

The probe sources are preserved under `experiments/gpu_maze_probe/`.

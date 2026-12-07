# Multiportal decomposition for high-fanout cross-die nets

Branch: `paperV4Teatry`.  This is the algorithmic attack on the bp Stage 3
bottleneck.  Every number below is measured; detailed validation of this
mode has not been run yet.

## Where the time goes

A pin-count breakdown of every Stage 3 attempt on bp (cap10 candidate,
139 s) shows a single dominant class:

| pins | attempts | Stage 3 time (s) | share |
| --- | ---: | ---: | ---: |
| <16 | 2,887 | 16.7 | 11.6% |
| 16-31 | 126 | 0.5 | 0.3% |
| 32-63 | 74 | 0.6 | 0.4% |
| 64-127 | 75 | 0.9 | 0.6% |
| 128-255 | 84 | 3.4 | 2.3% |
| 256-511 | 52 | 7.8 | 5.4% |
| **512+** | **174** | **110.9** | **77.1%** |

The maze grows a 500-900-pin tree one pin at a time with HBT-site
exclusivity; that per-pin 3D A* growth is the bottleneck.

## Algorithm

A config-gated pass (`jdag_multiportal_*`, default off) runs before Stage 3
on unprepared nets with at least `jdag_multiportal_pins` pins:

1. Project the terminal centers onto the bond plane (the two dies are
   aligned, so a bonded XY is shared by both dies).
2. Split the pin bounding box into `k = min(max, pins/pins_per_portal)`
   grid cells.  Keep only **mixed cells** - cells that contain pins from
   both dies.  A one-die cell would force the other die's tree to reach
   across the bond for nothing; the mixed-cell rule improved bp WL from
   +7.56% to +5.72% at identical time.
3. For each mixed cell, pick a legal HBT site: exactly one transition,
   available under the net's read view, at least one pitch away from the
   other chosen portals, nearest the cell's pin centroid.
4. Build one PatternRoute tree per die over that die's pins plus the
   landings of all chosen portals; add the `k` HBT links.  The union of the
   two die trees and the HBT links has cycles for `k>1`, so keep a Kruskal
   minimum spanning tree (by wire cost) of the union.
5. Commit through the normal resource transaction.  Stage 3 routes the
   remaining nets and repairs any overflow.

## Results (bp, single thread, seed 10 s)

| Mode | Router wall (s) | Stage 3 (s) | GR WL (um) | WL change | HBT | HBT change | accepted |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| baseline (maze) | 167.6 | 139.3 | 4,239,108 | 0 | 17,717 | 0 | - |
| multiportal, 64 pins/portal | **88.2-92.7** | 48.3-50.3 | 4,481,459 | +5.72% | 8,209 | -53.7% | 278/310 |
| multiportal, 32 pins/portal | 90.9 | 48.4 | 4,488,509 | +5.89% | 8,193 | -53.8% | 275/310 |
| multiportal, 16 pins/portal | 101.6 | 55.2 | 4,479,372 | +5.67% | 8,762 | -50.5% | 278/310 |
| grid-cell portals (no mixed filter), 64 | 91.8 | 50.3 | 4,559,445 | +7.56% | 8,016 | -54.8% | 273/310 |

Portal density saturates: from 32 to 16 pins per portal the WL moves by
0.1-0.2% and the time rises 10-13%.  The 32 rejected nets (HBT resource
conflicts) fall back to the maze and account for part of the residual
Stage 3 time.

## Seven-case result (final mixed-cell mode, all SUCCESS, 0 overflow, 0 unrouted)

| Benchmark | Wall (s) | Baseline (s) | Stage 3 (s) | GR WL change | HBT change |
| --- | ---: | ---: | ---: | ---: | ---: |
| aes | 3.53 | 3.93 | 1.3 | +0.111% | -6.16% |
| tinyRocket | 7.43 | 7.68 | 3.3 | +0.105% | -0.36% |
| ethmac | 7.82 | 8.32 | 4.1 | +0.016% | -0.05% |
| mor1kx | 26.26 | 26.42 | 15.2 | +0.012% | -0.13% |
| jpegencode | 38.84 | 40.98 | 24.1 | +0.252% | -1.46% |
| ariane | 44.61 | 58.46 | 26.8 | +1.446% | -8.79% |
| bp | 92.71 | 167.64 | 50.3 | +5.717% | -53.67% |
| **Total** | **221.2** | **313.4** | | **+2.51%** | **-18.08%** |

The total router wall drops by **29.4%** and the HBT count by 18.1%, at a
global-route wirelength cost of 2.5%.  The gain is concentrated where the
giant nets live (bp -44.7%, ariane -23.7%); the small designs change by
0.01-0.25% WL and a few tenths of a second.

## What did not work

* **Joint DP over the chosen portals**: before the FLUTE scaling the DP
  never ran on the giant nets (projectTopology threw), so the earlier
  0.2 s/net test added 68 s with no WL change.  With `jdag_flute_scale`
  the DP does run and accepts 137/310 nets with WL 4,455,304 (+5.10%),
  but 0.5 s/net consumes the 120 s pass budget, the remaining nets fall
  back to the maze, and the total wall rises to 242 s - worse than the
  167.6 s baseline.  Not viable.
* **Site selection by total pin L1 distance** instead of nearest to the
  cell centroid: +0.12% WL and +6 s on bp.
* **Per-net regression analysis**: the +242k um regression is spread over
  ~100 multiportal nets (top 50 = 46%, top 100 = 85%), each losing
  2.3-2.6k um.  Refining those nets with the maze would re-add most of the
  saved time, so a hybrid does not produce a free lunch.
* **Portals at the projected Steiner crossings** (after adding opt-in
  coordinate quantization to get past FLUTE's length bound): 4,480,344 um
  (+5.69%) and 7,149 HBT but 138.6 s - the same wirelength as the mixed
  cells at a much higher cost.  The decomposition's ~+5.7% floor on bp is
  not a portal-placement artifact.
* **Restricted die-local maze** (`jdag_multiportal_localmaze`): keep the
  maze's die-side routing but allow HBT transitions only at the chosen
  portals.  bp: 213.3 s, WL 4,454,056 (+5.07%), HBT 9,739.  The pass spends
  the full 120 s on 148 nets (0.81 s/net), then Stage 3 handles the rest;
  the HBT restriction does not speed the die-side search and the forced
  crossings do not recover the wirelength.  Worse than both the baseline
  (167.6 s, 0%) and the fast mode (88-93 s, +5.72%).
* **FLUTE bound**: the 500-900-pin nets hit
  `(x-range + y-range) * pins > INT_MAX` in projectTopology and were
  rejected before the DP ever saw them.  `jdag_flute_scale` now quantizes
  the coordinates (opt-in, default off) so these nets can enter the
  projected skeleton; this is a prerequisite for any future DP or
  skeleton-based giant-net work, but the joint DP is still too slow for
  them.

## Interpretation

The multiportal decomposition is a genuine Pareto point: it trades about
2.5% global-route wirelength for 29% runtime and 18% fewer bonding
terminals.  On the paper's Q metric (half WL ratio, half HBT ratio, versus
the H3D files) it is expected to improve on the baseline once the detailed
WL is measured, because the HBT reduction is large.  Beating the baseline
on *both* time and wirelength would require a stronger 2-layer Steiner
optimizer than either the per-pin maze or the pattern decomposition; the
joint DP is too slow on the giant nets and the pattern tree cannot recover
the maze's wirelength.

## Detailed validation (all seven cases)

The fast-mode guides were validated with the same TritonRoute flow:

| Benchmark | Detailed WL (um) | Baseline detailed WL | change | Detailed vias | Detailed HBT | DRC | Joint |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| aes | 151,899 | 151,829 | +0.046% | 122,370 | 381 | 0 | passed |
| tinyRocket | 328,333 | 327,956 | +0.115% | 202,324 | 1,961 | 0 | passed |
| ethmac | 393,206 | 393,201 | +0.001% | 209,958 | 3,822 | 0 | passed |
| mor1kx | 1,331,619 | 1,331,476 | +0.011% | 521,735 | 4,701 | 0 | passed |
| jpegencode | 2,492,470 | 2,485,887 | +0.265% | 1,386,109 | 17,189 | 0 | passed |
| ariane | 3,124,742 | 3,080,517 | +1.436% | 1,324,408 | 14,449 | 0 | passed |
| bp | 4,650,027 | 4,398,455 | +5.720% | 1,816,062 | 8,209 | 0 | passed |
| **Total** | **12,472,296** | **12,169,321** | **+2.49%** | **5,582,966** | **50,712** | **0** | **7/7** |

All seven reports PASSED with DRC 0, joint connectivity passed, geometry
passed, and `verify_final_provenance.py` reports 0 errors.  The detailed
changes track the global-route deltas (bp +5.72%, ariane +1.44%, the rest
0.001-0.27%).

Against the official H3D result files the fast mode gives mean ratios
WL **0.9818**, vias **0.9539**, HBT **0.7140**, router time **2.147** and
Q_norm **0.8479**.  Excluding the H3D ariane detailed failure the six-case
means are WL 0.979, vias 0.954, HBT 0.709, RT 2.201, Q 0.844.

The baseline quality mode remains (313.4 s, detailed WL mean 0.9715, HBT
0.7899, RT 2.536, Q 0.8807).  The fast mode trades 1.0 point of WL ratio
(still 1.8% shorter than H3D) for a 29% runtime cut, a 9.6-point HBT ratio
improvement and a better Q_norm.

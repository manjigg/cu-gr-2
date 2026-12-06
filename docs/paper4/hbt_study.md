# HBT study: usage, wirelength trade-off, and assignment experiments

Branch: `paperV4Teatry`.  All numbers are measured on the validated
single-thread candidate `result-3/paper4/singlefast_cap10` unless stated
otherwise.  HBT = hybrid bonding terminal; the physical array (pitch, sites,
capacity) is a fixed input and is never modified.

## 1. HBT usage in the final single-thread candidate

| Benchmark | used HBT | legal sites | utilization | nets with HBT | mean HBT/net | max HBT/net | conflicts |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 406 | 2,601 | 15.6% | 381 | 1.07 | 8 | 0 |
| tinyRocket | 1,968 | 7,056 | 27.9% | 1,940 | 1.01 | 6 | 0 |
| ethmac | 3,824 | 10,201 | 37.5% | 3,487 | 1.10 | 9 | 0 |
| mor1kx | 4,707 | 25,921 | 18.2% | 2,927 | 1.61 | 9 | 0 |
| jpegencode | 17,444 | 50,625 | 34.5% | 16,001 | 1.09 | 28 | 0 |
| ariane | 15,842 | 78,961 | 20.1% | 12,718 | 1.25 | 44 | 0 |
| bp | 17,717 | 114,921 | 15.4% | 3,615 | 4.90 | 101 | 0 |

HBT-using nets carry 16.7% (aes) to 74.2% (mor1kx) of the total global-route
wirelength.  Most nets use exactly one terminal; the multi-terminal tail is
dominated by the giant cross-die nets (bp: 168 nets with 33+ HBTs, mean
detailed-class WL around 11,238 um).

## 2. HBT count vs wirelength (weight sweep)

Only `weights.hbt` was changed; every other parameter and the algorithm are
unchanged.  Rows are relative to the candidate's weight 4.0.

| Benchmark | HBT weight | GR WL (um) | WL change | HBT | HBT change | vias |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| mor1kx | 1 | 1,265,898.2 | -0.265% | 5,105 | +8.46% | 354,920 |
| mor1kx | 2 | 1,266,717.2 | -0.200% | 4,986 | +5.93% | 354,072 |
| mor1kx | 4 (candidate) | 1,269,260.3 | 0 | 4,707 | 0 | 351,931 |
| mor1kx | 8 | 1,274,132.3 | +0.384% | 4,315 | -8.33% | 348,892 |
| mor1kx | 16 | 1,282,181.6 | +1.018% | 3,901 | -17.12% | 345,673 |
| ethmac | 1 | 373,190.0 | +0.017% | 3,893 | +1.80% | 153,893 |
| ethmac | 2 | 373,051.4 | -0.020% | 3,870 | +1.20% | 153,707 |
| ethmac | 4 (candidate) | 373,127.0 | 0 | 3,824 | 0 | 153,221 |
| ethmac | 8 | 373,322.3 | +0.052% | 3,744 | -2.09% | 152,467 |
| bp | 2 | 4,240,613.7 | +0.036% | 18,785 | +6.03% | 1,224,243 |
| bp | 4 (candidate) | 4,239,108.0 | 0 | 17,717 | 0 | 1,215,920 |
| bp | 8 | 4,255,903.8 | +0.396% | 15,605 | -11.92% | 1,198,220 |

All runs are SUCCESS with zero unrouted nets and zero wire overflow.  The
exchange rate is unfavourable in both directions: on mor1kx, 8.5% more
terminals buy 0.27% WL, while on ethmac and bp more terminals slightly
*worsen* WL (+0.017% / +0.036%); 17% fewer terminals cost 1.02% WL on mor1kx
and 11.9% fewer cost 0.40% on bp.  The implied rate is roughly 0.03-0.06% WL
per 1% of HBT count.  The HBT weight is therefore useful as a bond-budget
knob (fewer terminals at a measured, modest WL cost) but not as a WL
optimization lever; the candidate weight 4.0 sits near the knee.

### Detailed-level check

The bond-budget variants are sent through the same TritonRoute flow to verify
that the detailed wirelength follows the global-route trade-off:

| Benchmark | HBT weight | HBT | HBT change | Detailed WL (um) | WL change | Detailed vias | Via change | DRC |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| mor1kx | 4 (candidate) | 4,707 | 0 | 1,331,476 | 0 | 521,481 | 0 | 0 |
| mor1kx | 8 | 4,315 | -8.33% | 1,336,111 | +0.348% | 519,031 | -0.47% | 0 |
| mor1kx | 16 | 3,901 | -17.12% | 1,343,220 | +0.882% | 516,906 | -0.88% | 0 |
| ethmac | 4 (candidate) | 3,824 | 0 | 393,201 | 0 | 210,286 | 0 | 0 |
| ethmac | 8 | 3,744 | -2.09% | 393,459 | +0.066% | 209,643 | -0.31% | 0 |
| bp | 4 (candidate) | 17,717 | 0 | 4,398,455 | 0 | 1,873,580 | 0 | 0 |
| bp | 8 | 15,605 | -11.92% | 4,415,890 | +0.396% | 1,860,747 | -0.69% | 0 |

All validated runs report DRC 0, joint connectivity passed and geometry
passed.  The detailed deltas follow the global-route trade-off and are
slightly smaller (mor1kx w8 +0.348% detailed versus +0.384% GR; w16 +0.882%
versus +1.018%).  The bond-budget mode therefore trades 8-17% of the HBT
count for 0.35-0.88% detailed WL and also reduces detailed vias by up to
0.9%.  bp w8 confirms the trend at the largest design: -11.92% HBT for
+0.396% detailed WL and -0.69% vias.

## 3. Local HBT reassignment (direction 2 prototype)

A config-gated post-pass (`jdag_hbt_local_*`, default off) runs after Stage 3
when the routing is strictly legal.  For every net that uses exactly one HBT,
it enumerates the nearest free sites within a +-30 um window and re-runs the
joint DP with the portal layer restricted to that physical site; a
replacement is accepted only if the router's own weighted route cost strictly
decreases and the site/resource transaction succeeds.

| Benchmark | nets probed | DP attempts | accepted | GR WL change | time added |
| --- | ---: | ---: | ---: | ---: | ---: |
| ethmac | 200 | 1,796 | 0 | 0 | +8.4 s |
| mor1kx | 200 | 1,797 | 6 | -52.5 um (-0.004%) | +27.7 s |

The joint DP already co-optimizes the HBT site together with the die-layer
route, so post-hoc local legalization has essentially no headroom in this
flow.  This differs from flows where terminals are placed first and legalized
afterwards (BTAssign reports 2.8-3.1% there).

## 4. Net-order sensitivity (global-assignment headroom probe)

The sequential greedy assignment depends on the net order.  The candidate
manifests use `jdag_order=pin_hpwl` (except bp, `hpwl`).  Replaying every case
with `hpwl` (same algorithm and budgets):

| Benchmark | candidate order | candidate GR WL (um) | hpwl GR WL (um) | WL change | HBT change | status |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| aes | pin_hpwl | 132,892.2 | 132,795.6 | -0.073% | +2 | SUCCESS |
| tinyRocket | pin_hpwl | 306,139.7 | 305,634.5 | -0.165% | +3 | SUCCESS |
| ethmac | pin_hpwl | 373,127.0 | 372,711.2 | -0.111% | +10 | SUCCESS |
| mor1kx | pin_hpwl | 1,269,260.3 | 1,269,115.4 | -0.011% | +7 | SUCCESS |
| jpegencode | pin_hpwl | 2,372,783.6 | 2,370,209.0 | -0.109% | +34 | SUCCESS |
| ariane | pin_hpwl | 2,912,632.8 | 2,910,413.1 | -0.076% | -6 | SUCCESS |
| bp | hpwl | 4,239,108.0 | 4,239,108.0 | 0 | 0 | SUCCESS |
| **Total** | | **11,605,943.6** | **11,599,986.8** | **-0.051%** | **+50** | |

All runs are SUCCESS with zero unrouted nets and zero overflow.  `hpwl` is
uniformly (weakly) better than the mixed candidate policy: -0.051% total GR
WL for +0.08% HBT.

Order extremes measured on two cases:

| Benchmark | order | WL change | note |
| --- | --- | ---: | --- |
| ethmac | hpwl | -0.111% | best tested |
| ethmac | pin_hpwl | 0 | candidate |
| ethmac | random (6 seeds) | +1.25% to +1.43% | worse |
| ethmac | hard_first | +2.495% | worst |
| mor1kx | hpwl | -0.011% | best tested |
| mor1kx | pin_hpwl | 0 | candidate |
| mor1kx | random (3 seeds) | -0.028% to +0.004% | flat |
| mor1kx | hard_first | -0.007% | flat |

Together with the local-reassignment result, the measured headroom for an
explicit global HBT assignment is small: the best simple order (hpwl)
recovers 0.051% of the total GR WL, and no free-site local move improved the
ethmac solution.  A matching-based assignment would have to beat the best
heuristic, so its expected gain is of the same 0.05-0.1% order.

## 5. Literature context

* Hybrid bonding extends die-to-die pitch below the ~10 um microbump limit
  (5/3/1 um demonstrations) and is motivated by interconnect density,
  bandwidth-per-watt and latency: on-package die-to-die energy can go below
  0.5 pJ/bit with ~2 ns latency, versus several pJ/bit and tens of ns for
  SerDes.  Costs are yield sensitivity (sub-micron alignment, particles),
  thermal coupling and process complexity.
* BTAssign / BTAssign-R (TODAES 2026, ISPD 2024) formulate routing-aware legal
  HBT assignment and report 1-5% (avg 2.8-3.1%) routed-WL improvement with
  strict legality; bipartite-matching legalization is sensitive to the
  initial terminal positions.
* H3D (ICCAD 2025) is the native F2F 3D global router baseline: heterogeneous
  grid, DP-based HBT count/location optimization, reported 12% shorter WL and
  25% fewer HBTs versus its baselines.
* Oxho-3D (GLSVLSI 2025) reduces HBT usage to ~28.8% of the ICCAD'22 contest
  winner while keeping the best normalized WL, illustrating that HBT count is
  a first-class optimization objective in placement.
* The 2026 EDA Elite Challenge (Open3DBench) targets timing-driven 3D global
  routing with HBT co-optimization (metal-layer-sharing net selection +
  incremental HBT placement), with 6.4 um pitch, 3 ohm and 0.6 fF per HBT.

## 6. Status

* HBT usage statistics and the count/WL Pareto: complete (sections 1-2).
* Local reassignment: complete and negative for this flow (section 3).
* Global-assignment headroom: complete (section 4); a uniform `hpwl` order
  recovers 0.051% of the total GR WL, which bounds the matching headroom.
* Detailed-level Pareto: mor1kx w8/w16, ethmac w8 and bp w8 PASSED (DRC 0,
  joint passed).
* GPU maze: probe complete (`docs/paper4/gpu_maze_probe.md`).  On the
  bp-sized grid the GPU frontier kernel is 9-13x faster per visited node,
  but the production A* prunes 30x (54,895 versus 1,639,792 nodes) and the
  CPU A* is faster than the GPU full-grid search (14.8 versus 20.7 ms).
  A heuristic-preserving GPU A* was then implemented and verified: it is
  slower per search than the CPU A*, but at batch >= 32 the concurrent
  blocks give about 1.5x over a single-thread CPU sequential batch.  That
  modest gain requires conflict-free net batches, and CPU batched Stage 3
  is already 1.5-1.9x slower because of HBT-site conflicts (317.8 / 282.2 /
  250.9 s versus 163.8 s).  A direct port is therefore not useful; the
  practical version needs a conflict-free HBT-region decomposition feeding
  large GPU batches, which is research work.

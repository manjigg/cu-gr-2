# F2F-JDAG: Resource-Aware Joint 3D Global Routing for Face-to-Face Bonded 3D ICs

*Draft v0.1 — 2026-12-09. Numbers are from the frozen run2 pair (GR
`result-3/v4meeting/baseline/root_run2`, detailed
`result-3/v4meetingdetail/b0_idle_run2`) and the released H3D binary
reproduced in `h3d_zyx`. Items marked [TODO] are experiments still to run;
items marked [CITE] are references to add.*

---

## Abstract

Face-to-face (F2F) bonding stacks two dies metal-to-metal and connects
cross-die nets through a sparse array of bond posts whose landing resources
are shared and exclusive. Existing 3D global routers plan the interface on a
projected 2D Steiner tree and then route each die independently, so the
interface plan is blind to wire and via congestion and the resulting guides
can exceed capacity. We present F2F-JDAG, a resource-aware joint 3D global
router. It builds one unified wire/via/HBT resource ledger with strict
capacity and exclusive HBT sites, embeds the interface into a routing DAG,
and solves the die, layer, and HBT assignment with a joint dynamic program; a
strict-capacity 3D maze then scales the flow to 265k-net designs. On seven F2F
benchmarks, against the released H3D implementation reproduced on the same
machine, F2F-JDAG reduces detailed wirelength by 3.3%, vias by 4.2%, and HBT
usage by 21.4%, removes the global-routing overflow that H3D leaves on the
largest cases, and passes detailed routing with zero DRC and full joint
connectivity on all seven designs, at 2.2x the runtime. We further show that
the 2D RSMT is a lower bound for any 3D realization, quantify the remaining
realization premium, and report a design-space study of which resource
interactions do and do not reduce wirelength.

**Keywords:** 3D IC, face-to-face bonding, hybrid bonding, global routing,
HBT, resource-aware routing.

---

## 1. Introduction

Face-to-face (F2F) bonded 3D ICs place two dies with their top metals facing
each other. The dies are joined by a sparse array of bond posts, and every
cross-die net must pass through one or more of these posts. The bond posts
are not free vias: each post owns a small landing pad on the top metal of each
die, consumes a scarce and exclusive physical site, and competes with the
wire and via resources of two otherwise independent single-die routing
fabrics. A global router for this technology therefore has to solve three
coupled problems at once: where a net crosses the interface, on which die
each branch is routed, and how the crossings consume the shared landing
sites.

The closest prior work, H3D [CITE], handles this coupling with a staged
decomposition. It projects the pins of both dies onto a common 2D plane,
builds a FLUTE Steiner tree on the projection, assigns each tree edge to a die
with a linear-time DP that minimizes the number of HBT terminals, places the
terminals with a second DP that minimizes pure Manhattan wirelength over a
pruned set of legal sites, cuts the net at the terminals into same-die
sub-nets, and finally routes each sub-net on its own die with the original
single-die pattern router and maze. The decomposition is scalable and is the
reason the flow can handle large designs, but it has two structural
consequences. First, the interface plan is fixed before any single-die
routing and never queries wire/via congestion or capacity; the terminal count
is minimized lexicographically, and the terminal positions are chosen over a
pruned candidate set with no resource feedback. Second, the two dies remain
two separate resource graphs joined only at the terminal sites. On the
released implementation we observe residual wire overflow of 9 and 268 units
on ariane and bp respectively, which the subsequent detailed router has to
absorb.

This paper asks what happens if the interface and the two single-die fabrics
are modeled as **one** resource system. We present F2F-JDAG, a joint 3D
global router with four components:

1. **A unified resource ledger.** Wire tracks, vias (with their landing
   footprints), and HBT sites live in a single graph. HBT sites are exclusive
   and capacity-one; wire and via capacities are the real track/obstacle
   capacities of each die; the final stage forbids any overflow. The guides
   we emit are legal by construction.
2. **A joint Die-Layer-HBT formulation.** A portal-embedded DAG represents
   the projected Steiner skeleton, the per-die alternatives, and the interface
   alternatives. A joint DP over a unified layer state assigns dies, layers,
   and HBTs with congestion prices; interval, subset (BS-JDP), and adaptive
   variants trade generality for time.
3. **A scalable strict-capacity 3D maze.** The maze handles the bulk of the
   design with HBT edges, exclusive-site transactions, per-net validation,
   and rip-up rounds. It scales to 265k-net designs and produces zero wire
   and via overflow.
4. **An empirical account of the remaining gap.** We prove that the projected
   2D RSMT is a lower bound for any 3D realization, measure the realization
   premium (about 4–5% in aggregate, 8.7–10.3% on cross-die nets, and 11–20%
   on the largest nets), show that the 3D complementarity happens at the
   component level (same-die pin clusters connected through the other die),
   and report which design-space knobs do and do not reduce wirelength.

On seven F2F benchmarks, against the released H3D implementation reproduced on
the same machine (matched to the published figures within 0.3% wirelength and
exact HBT counts), F2F-JDAG reduces detailed wirelength from 12,590,358 µm to
12,170,909 µm (3.3%), detailed vias from 5,895,784 to 5,647,110 (4.2%), and
HBT usage from 78,649 to 61,835 (21.4%), while eliminating the 9/268 overflow
units and passing detailed routing with DRC 0 and full joint connectivity on
all seven designs. The runtime is 195.8 s versus 86.4 s (2.2x). We do not
claim that the remaining gap can be closed by parameter tuning: the analysis
in Section 8 shows that the residual gap is a realization premium, and that
the only candidate space that could attack it systematically (a joint DP) does
not scale to the high-fanout nets where the premium is concentrated.

**Contributions.** (1) the first strict-capacity joint resource model and
legal-by-construction flow for F2F 3D global routing; (2) a portal-embedded
joint Die-Layer-HBT formulation with interval/BS-JDP/adaptive solvers; (3) a
scalable strict-capacity 3D maze with exclusive HBT transactions that
achieves 0 overflow and 21.4% fewer HBTs; (4) a validated, reproducible
quantification of the 3D realization premium and a design-space study of what
does and does not help.

---

## 2. Background and Related Work

### 2.1 F2F bonding and the HBT resource

In F2F bonding the two dies are aligned and joined at their top metals. The
bond posts form a fixed array of legal sites; each site provides a landing
pad on the top metal of each die and connects the two pads. A site is
consumed by exactly one net, has a minimum spacing to neighboring sites, and
cannot be shared. The landing pad is a real geometric object: it occupies
top-metal area, it must be reached by a via stack from lower layers, and it
interacts with the detailed router. Wire and via resources remain per-die.

A global router for this technology must decide, for every cross-die net, the
set of sites it uses, the die of each branch, and the layer of each segment,
while keeping wire/via demand within capacity. The objective is the weighted
sum of wirelength, via count, and HBT count, with congestion as a price; the
detailed router then realizes the guides.

### 2.2 The H3D flow

H3D [CITE] is the closest prior work. It decomposes the problem into a
projected-tree interface plan followed by independent per-die routing:

- **Input and projection.** The two dies are imported as separate design
  databases with their own single-die resource graphs; the only shared
  structure is the set of legal HBT sites. For each net, the pins of both
  dies are projected onto a common 2D plane and a FLUTE Steiner tree is built
  on the projection.
- **Terminal-count DP.** A linear-time DP assigns every tree edge to a die.
  A node whose incident edges use both dies is charged one HBT terminal. The
  DP is exact for the terminal count on the fixed projected topology.
- **Terminal-position DP.** For each movable node the flow derives a
  continuous optimal region (the median interval of the children's region
  endpoints), generates discrete candidates (all legal sites inside the
  region plus the nearest sites in each of the eight directions), and
  minimizes pure Manhattan wirelength over these candidates. This stage does
  not query wire/via congestion or capacity and does not use via cost.
- **Split and per-die routing.** The net is cut at the terminals into
  same-die sub-nets (not necessarily one per die), a fixed landing pad is
  created for each terminal, and each sub-net is immediately pattern-routed
  on its die. After all nets, capacities are synchronized with the landing
  pads, and each die runs congestion repair and, if needed, maze rerouting.
- **Configurations.** The paper flow and an enhanced variant differ in the
  candidate domains, the split/topology inheritance, and site reservation.
  The released binary implements the paper flow.

Two properties of this decomposition motivate this paper. First, the
interface plan is made before any single-die routing and never sees wire/via
congestion or capacity; the terminal count is lexicographically minimized on
the projected tree, and the terminal positions minimize pure Manhattan
wirelength over a pruned candidate set that is not guaranteed to contain the
full-domain optimum. Second, the two dies remain separate resource graphs
joined only at the terminal sites. The released implementation leaves 9 and
268 units of residual wire overflow on ariane and bp.

### 2.3 Other prior work

[CITE] 3D/2.5D global routing and layer assignment; [CITE] F2F detailed
routing and bond-post planning; [CITE] CUGR pattern routing and maze; [CITE]
FLUTE; [CITE] congestion-driven global routing. The key distinction of this
paper is not a new Steiner construction—the projected RSMT is a lower bound
that no 3D router can beat—but the joint, strict-capacity treatment of the
interface and the two single-die fabrics, plus an empirical account of what
remains.

### 2.4 Comparison

| Dimension | H3D (released flow) | F2F-JDAG (this work) |
| --- | --- | --- |
| Resource graph | two independent single-die graphs + shared HBT site set | one unified wire/via/HBT ledger |
| Interface plan | min terminal count on projected tree, then pure Manhattan wirelength over pruned candidates | joint Die-Layer-HBT DP with congestion prices |
| Resource awareness | none at the planning stage; repaired afterwards | congestion in the search price; strict capacity in the final stage |
| HBT objective | lexicographic: count first | weighted cost; count is an outcome |
| Split | cut at terminals into per-die sub-nets, each routed independently | portal-embedded DAG + strict-capacity 3D maze with HBT edges |
| Overflow | possible (9 / 268 units on ariane / bp) | 0 on all seven designs |
| HBT usage | 78,649 | 61,835 (21.4% fewer) |
| Detailed WL / vias | 12,590,358 / 5,895,784 | 12,170,909 / 5,647,110 (3.3% / 4.2% lower) |
| Detailed validation | 7/7, DRC 0 (reproduction) | 7/7, DRC 0, joint passed |
| Runtime (single thread) | 86.4 s (published per-case sum 87.8 s) | 195.8 s (2.2x) |

---

## 3. Resource Model and Problem Formulation

### 3.1 Inputs and unified coordinates

A design consists of two placed DEFs (top and bottom), a LEF, and a net
mapping that pairs the two copies of each cross-die net. Pins keep their die
identity; a net's pins are distributed over the two dies. The HBT array is
given as an origin, a pitch, a minimum spacing, and a legal-site mask. Each
site provides one landing pad on the top metal of each die. The router
operates in a bonded coordinate system: both dies are mapped into one XY
plane with a die transform, and a layer is indexed by a unified layer chain
(bottom local layers first, then top local layers in reverse order), so the
bonding interface is the transition between the two chains.

### 3.2 The resource ledger

The router maintains one ledger over three resource types.

- **Wire edges.** A wire edge follows the preferred direction of its layer
  and consumes one track of the corresponding GCell edge. Its capacity is the
  number of tracks minus obstacles, computed from the DEF/LEF.
- **Via edges.** A via connects adjacent metal layers on the same die. Its
  cost includes the via weight and the minimum-area landing footprints of the
  two layers (the CUGR model); each footprint adds demand to the
  corresponding wire resources.
- **HBT edges.** An HBT edge connects the top-metal landing cells of the two
  dies at one physical array site. The site has capacity one and is owned
  exclusively by one net; a site can be used at most once.

The search price of an edge is

```
WIRE: alpha_w * length_um + lambda * [max(0, D+1-C)^2 - max(0, D-C)^2]
VIA:  beta_v + sum_r lambda * [max(0, D_r+delta_r-C_r)^2 - max(0, D_r-C_r)^2]
HBT:  gamma_h, if the site is available, otherwise INF
```

where `D` is the frozen demand of the other nets, `C` the capacity, and
`delta_r` the demand the edge adds to resource `r`. HBT exclusivity is a hard
constraint. Wire and via overflow may be temporary in the intermediate
stages but is forbidden in the final stage.

### 3.3 Problem statement

Given the two dies, the nets, and the HBT array, choose for every net a set
of wire, via, and HBT edges such that (i) the net is connected, (ii) every
cross-die connection uses a legal, exclusively owned HBT site, (iii) wire and
via demand do not exceed capacity, and (iv) the weighted cost is minimized.
The output is one guide per die plus the derived DEFs and the HBT assignment.

**Legal by construction.** A solution is legal if every resource constraint
holds with no overflow and every HBT site is used by at most one net. F2F-JDAG
guarantees this in its final stage; the intermediate stages may temporarily
exceed capacity to explore the space but never publish such a solution.

---

## 4. Joint Formulation: Portal-Embedded DAG and DP

### 4.1 Projected skeleton and DAG

All pin access points are projected onto the bonded XY plane, and FLUTE
produces a 2D Steiner skeleton over the distinct projections. Every distinct
XY keeps the complete list of original pins; no pin is dropped by projection.
The skeleton is not the answer—it is the lower bound that any realization
must pay (Section 8)—but it gives the DAG its structure.

The DAG has three kinds of nodes: pin leaves (one per access point), landing
nodes (a node that can move vertically at the same GCell), and position nodes
(one per logical skeleton node, with a straight-position alternative on each
valid die and, for cross-die nets, portal alternatives at nearby legal HBT
sites). Every mandatory stream is a set of alternative predecessor arcs;
entries of one stream are alternatives, while different streams must all be
connected. Each stream covers a disjoint terminal subset whose union equals
the node's coverage; `PortalDAG::validate` checks these invariants. A path may
contain `u -> h1 -> ... -> ht -> v`; passing a portal does not force a
crossing, because the DP may stay on one side of the interface. The candidate
set is deterministic: portals are ordered by Manhattan distance and site ID.

### 4.2 Unified layer state and joint DP

Let `LB` and `LT` be the layer counts. A bottom local layer `l` maps to
`k = l`; a top local layer `l` maps to `k = LB + (LT-1-l)`. The bonding
interface is the transition between `k = LB-1` and `k = LB`. For a DAG node
`v` with mandatory streams `i = 1..m`:

```
F(v,k) = min over q1..qm { sum_i A_i(v,qi) + J_v(min(k,q..), max(k,q..)) }

A_i(v,q) = min over predecessor arcs (u,d) usable on die(q)
           [ F(u,q) + W(u,v,q) ]

g_v(k) = via cost between k and k+1 on the same die,
         HBT cost at the bonding interface for a portal node,
         INF otherwise

J_v(a,b) = sum_{k=a}^{b-1} g_v(k)
```

A non-portal node has `g_v(interface) = INF`, so its local interval cannot
span the two dies. A portal node has a finite interface transition, so the
same interval pays the bottom access vias, one HBT, and the top access vias.

**Interval-DP.** For each lower endpoint `a`, grow `b` and maintain the
per-stream interval minimum; suffix minima project every interval to all
output layers in `O(K^2 (m+1))`.

**BS-JDP.** Forward and backward subset states propagate vertically once per
layer and attach streams at the same layer in any order; complementary
subsets merge. The recurrence is `O(K (m+1) 2^m)` with backtracking.

**Adaptive.** A single-stream node uses the closed form; multi-stream nodes
use interval or BS-JDP according to the measured state count. The three
solvers are checked against each other on 5000 random Interval/BS cases and
400 Naive cases with zero failures (Section 6.5).

### 4.3 Why joint

The formulation differs from the staged flow in two ways. First, the die,
layer, and HBT decisions are made in one cost system, so a die change can be
traded against a via stack, an HBT site, and congestion in the same DP. Second,
the HBT cost is a weight, not a lexicographic count: a net may use an extra
HBT when the wire/via saving is larger. The experiments in Section 7 show that
this joint view, together with strict capacity, is where the gains over H3D
come from.

---

## 5. Scalable Implementation

### 5.1 Strict-capacity 3D maze

The joint DP is exact for the DAG it is given but its state space grows with
the number of streams and the portal alternatives. To scale to 265k-net
designs, the implementation also runs a strict-capacity 3D sparse maze. The
maze searches the same unified graph: wire edges, via edges, and HBT edges.
For a net, it grows a tree from a root pin, connects the nearest unconnected
pin at each step with a multi-source A* from the whole tree, and commits the
result through a resource transaction. HBT sites are acquired exclusively; a
commit either succeeds with the site or fails without side effects. After the
initial pass, a bounded number of rip-up rounds reroutes the nets whose
committed demand exceeds capacity. The maze is the workhorse on large designs
(Stage 3 accounts for 58% of the bp runtime, Section 7.6), while the joint DP
handles the nets that fit its budget.

### 5.2 Stage budgets and acceleration

The flow has three stages: Stage 1 runs the joint DP, Stage 2 is optional
rip-up, and Stage 3 is the maze. The final configuration caps Stage 1 at a
small wall-clock budget (the joint DP is expensive per net) and lets Stage 3
process the rest. This is not a hidden switch: Section 7.3 reports the
Stage-1 coverage and shows that the final wirelength is insensitive to the
budget (the accelerated and 10 s-cap candidates differ by 0.011% in detailed
wirelength). The acceleration that makes the flow practical is therefore the
maze, not a truncated DP.

### 5.3 Optional GPU nearest-pin selection

For high-fanout nets, the nearest unconnected pin is selected with an optional
GPU scan. The scan is exact: a 240-pass synthetic test and a per-pass bp check
reproduce the CPU selection with zero mismatches. It does not change the
result; in our measurements it also does not reduce runtime (Section 7.5), so
it is an implementation option rather than a contribution.

### 5.4 Guide output and detailed integration

The final stage emits one guide per die, the HBT assignment, the per-net
resource ledger, and the derived DEFs. The detailed router consumes the
guides and the landing pads; the flow records the geometry provenance, the
joint connectivity, and the per-die DRC. The validation pipeline is described
in Section 6.4.

---

## 6. Experimental Setup

### 6.1 Benchmarks

Seven F2F designs: aes, tinyRocket, ethmac, mor1kx, jpegencode, ariane, and
bp. They range from 13k to 266k nets and from 2.6k to 115k legal HBT sites.
The two dies of each design are given as placed DEFs; the HBT array, the LEF,
and the net mapping are fixed and shared by all flows. Input files are
recorded with SHA-256 manifests.

| Design | Nets | Legal HBT sites |
| --- | ---: | ---: |
| aes | 13,158 | 2,601 |
| tinyRocket | 26,084 | 7,056 |
| ethmac | 23,900 | 10,201 |
| mor1kx | 57,521 | 25,921 |
| jpegencode | 205,921 | 50,625 |
| ariane | 157,126 | 78,961 |
| bp | 265,529 | 114,921 |

### 6.2 Baselines

The primary baseline is the released H3D binary, run on the same benchmarks
and the same HBT arrays. We reproduce the published H3D figures within 0.30%
wirelength (mean absolute deviation), with identical HBT counts on all seven
designs and a runtime within 3.2% (mean absolute deviation); the published
per-case figures are used as a secondary reference. We also report a
stage-budget Pareto over our own flow (Section 7.3).

### 6.3 Metrics

Global routing: wirelength (GR WL), via count, HBT count, wire/via overflow,
and runtime (`routing_total_seconds`, router entry to final commit, excluding
guide output). Detailed routing: detailed wirelength and via count, DRC
count, joint connectivity, geometry check, and provenance. Runtime is
single-thread for both flows; the guide-output threads of our implementation
are outside the reported RT.

### 6.4 Detailed validation

Each design is detailed-routed with OpenROAD/TritonRoute on both dies. The
validation requires zero DRC on each die, joint connectivity of the 3D
routes, a geometry check, and a provenance audit. All seven designs pass. The
detailed run uses the same landing pads and guides that the global router
emits; no guide is patched after the fact for the reported numbers.
[TODO: same-OpenROAD-build cross-check for both flows; see Section 9.]

### 6.5 Implementation and correctness

The router is C++14 with an optional CUDA kernel, built with GCC 9.4 at -O3.
Correctness evidence: (i) the three DP solvers agree on 5000 random
Interval/BS cases and 400 Naive cases with zero failures; (ii) 16 resource
scenarios exercise wire, via, and HBT capacity, exclusivity, and overflow;
(iii) 20 ledger invariants check that the committed demand equals the sum of
the per-net demands; (iv) every output is validated against the resource
ledger before it is published.

---

## 7. Results

### 7.1 Main comparison

Table 1 reports the per-design detailed results of the frozen run and the
released H3D binary. Our flow uses fewer HBTs on every design, fewer vias on
every design except none (it is lower on all seven), and lower wirelength on
six of seven designs; mor1kx is 0.2% higher, and aes is at parity.

**Table 1. Detailed comparison (frozen run2 vs released H3D).**

| Design | Ours WL | H3D WL | WL ratio | Ours vias | H3D vias | Ours HBT | H3D HBT | Ours RT | H3D RT |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| aes | 151,498 | 151,773 | 0.998 | 122,152 | 125,038 | 408 | 526 | 3.04 | 1.20 |
| tinyRocket | 328,120 | 336,263 | 0.976 | 202,632 | 205,993 | 1,968 | 2,179 | 6.41 | 2.51 |
| ethmac | 393,239 | 438,011 | 0.898 | 210,320 | 222,720 | 3,824 | 4,954 | 6.63 | 2.93 |
| mor1kx | 1,331,375 | 1,328,399 | 1.002 | 521,470 | 559,977 | 4,707 | 7,664 | 19.91 | 7.60 |
| jpegencode | 2,486,110 | 2,510,073 | 0.990 | 1,387,259 | 1,412,466 | 17,445 | 19,507 | 33.41 | 17.93 |
| ariane | 3,080,297 | 3,136,717 | 0.982 | 1,330,945 | 1,391,066 | 15,835 | 19,504 | 45.30 | 18.90 |
| bp | 4,400,270 | 4,689,122 | 0.938 | 1,872,332 | 1,978,524 | 17,648 | 24,315 | 81.14 | 35.31 |
| **Total** | **12,170,909** | **12,590,358** | **0.9667** | **5,647,110** | **5,895,784** | **61,835** | **78,649** | **195.83** | **86.39** |

Totals: wirelength -3.33%, vias -4.22%, HBT -21.4%. Per-design means: WL
0.9693 (-3.07%), vias 0.9602 (-3.98%), HBT 0.7853 (-21.5%), RT 2.36x. The
released H3D flow leaves 9 (ariane) and 268 (bp) units of wire overflow; our
flow leaves zero.

### 7.2 Ablations

**Stage-1 budget.** The joint DP processes 38-160 nets under the accelerated
budget and 102 under a 10 s cap. The detailed wirelength of the accelerated
and 10 s-cap candidates differs by 0.011% (12,170,653 vs 12,169,321 on the
earlier run), i.e. the maze, not the DP, determines the final quality at this
scale. Table 2 reports the Pareto.

**Table 2. Stage-budget / implementation Pareto (all validated 7/7).**

| Candidate | Runtime (s) | Detailed WL | Detailed vias | HBT |
| --- | ---: | ---: | ---: | ---: |
| full flow, single thread | 1,096.4 | 12,265,493 | 5,939,460 | 61,963 |
| v2 single thread | 373.7 | 12,262,593 | 5,925,643 | 61,910 |
| cap10 | 313.4 | 12,169,321 | 5,647,241 | 61,908 |
| CPU quality | 262.6 | 12,169,543 | 5,648,147 | 61,908 |
| 8-thread | 297.1 | 12,169,245 | 5,647,156 | 61,907 |
| GPU quality | 233.4 | 12,171,138 | 5,646,126 | 61,834 |
| accelerated | 206.3 | 12,170,653 | 5,647,160 | 61,834 |
| **frozen run2** | **195.8** | **12,170,909** | **5,647,110** | **61,835** |

**HBT and via weights.** A uniform HBT-weight sweep (0, 0.5, 1, 2, 4, 8, 16)
shows no free wirelength: lowering the HBT weight reduces wirelength by
0.39% on mor1kx and 0% on ethmac but increases bp by 0.26%, with HBT up
12-14%; raising it reduces HBT by 17-28% at +1.0-1.5% wirelength. The via
weight behaves similarly: 0.5 buys 0.36% wirelength on mor1kx at +2.3% vias;
2.0 saves 1.7-2.8% vias at +0.6-1.3% wirelength. Neither axis dominates the
final (4.0, 1.0) choice.

**Other knobs.** The local PatternRoute pass for single-die nets helps bp's
detailed wirelength (+0.216% without it, rejected). Guide expansion is a
flow-level effect (up to 0.84% on mor1kx, at a higher detailed runtime) and
is already part of the final guide policy. The GPU nearest-pin selection is
exact but does not reduce runtime. The HBT landing guide patch yields a clean
0.066% wirelength / 0.097% via reduction on ethmac in a same-route dual test,
but it is a flow-level detail, not a contribution.

### 7.3 Runtime

Table 2 gives the Pareto. The frozen run2 is 195.8 s, 2.2-2.3x the released
H3D (86.4 s; the published per-case sum is 87.8 s). The runtime is dominated
by Stage 3 (58.9 s of bp's 81.1 s; 58% overall), which is the price of strict
capacity and the 3D HBT search. Further speedups (parallel Stage 3,
incremental search) are future work; the paper's claim is quality and
legality, not speed.

### 7.4 Detailed validation

All seven designs pass detailed routing with DRC 0, joint connectivity, the
geometry check, and provenance. The detailed wirelength is 0.4-0.8% below the
respective global-router estimate on the single-die nets (the detailed router
optimizes within the guide) and 4.9-7.2% above it on the cross-die nets; the
gap is analyzed in Section 8.

### 7.5 Case studies

- **ethmac** (23.9k nets, 3,824 HBT): the largest wirelength win (10.2%),
  with 22.8% fewer HBTs. The H3D guides need 4,954 HBTs and leave no
  overflow; ours use 3,824 and still meet the same detailed quality.
- **bp** (265.5k nets, 17.6k HBT): 6.2% wirelength, 5.3% vias, and 27.4%
  fewer HBTs; H3D leaves 268 overflow units, ours zero.
- **mor1kx** (57.5k nets): the one case where our detailed wirelength is
  0.2% above H3D; the HBT usage is still 38.6% lower. This is the case to
  discuss honestly: it shows the method is not uniformly better in
  wirelength, and it bounds the claim.

### 7.6 Overhead breakdown

[CITE/TODO: figure of Stage 1/3 time per design; table in the plan.] The
Stage-3 share is 51-78% across designs; the joint DP is 1.0-5.0 s per design
under the final budget. The detailed routing is validated separately and is
not included in the reported RT.

---

## 8. Analysis: The 3D Realization Premium

### 8.1 The 2D RSMT is a lower bound

Wirelength is a Manhattan metric in the bonded plane. Any legal 3D route
projects to a connected rectilinear graph spanning the projected pin
positions, so its length is at least the 2D RSMT of those positions. FLUTE
constructs a near-optimal 2D RSMT. Therefore no Steiner construction—ours or
anyone's—can make the wirelength lower than the projected skeleton. The
interesting question is how far the realized route is above it.

### 8.2 The premium

We audited every net: the FLUTE skeleton length versus the routed wirelength
(the audit is off by default and does not change the routes). On the three
representative designs:

| Design | Skeleton (µm) | Realized GR (µm) | Premium |
| --- | ---: | ---: | ---: |
| ethmac | 354,355 | 372,535 | +5.13% |
| mor1kx | 1,251,523 | 1,269,097 | +1.40% |
| bp | 4,051,471 | 4,229,669 | +4.40% |

Single-die nets route slightly below the skeleton because of GCell
quantization (pins in the same cell contribute zero wire); cross-die nets
pay +8.7% (bp) to +10.3% (ethmac); the 512+ pin giants pay +11%, and the
worst giants +19-20%. The bp giants (174 nets) account for 40% of the
wirelength.

### 8.3 Where the premium comes from: component-level 3D complementarity

The premium is not a die-membership tax. The detailed DEF splits a logical
net into many per-die components; the components of a die are not required to
connect to each other on that die, because they can be joined through the
other die. For bp net 813 (514 pins), the die-0 pin-set RSMT is 5,078 µm but
the actual die-0 wire is only 3,864 µm; die 1 is 7,522 versus 6,630. The net
splits into 50 top and 46 bottom components. The 3D complementarity is real,
but it operates at the component level, not at the whole-net level.

This also explains why a whole-net die-detour is not profitable: a single-die
net that crosses to the other die and back pays two HBTs plus two top-metal
access stacks, and even at a near-zero interface cost only 2-4 nets use it
(≤0.04% wirelength). The 3D value is in joining same-die clusters through the
other die, which the flow already does.

### 8.4 What does not work

The design-space study is part of the contribution rather than a set of
failed experiments:

- **Geometry-first growth.** Following the FLUTE skeleton's BFS order in the
  Stage-3 maze is 1.2-1.4% worse and uses more HBTs/vias: the 2D skeleton is
  die-blind, while the nearest-pin growth is implicitly 3D-cost aware.
- **HBT reallocation.** Free site choice has an upper bound of 0.0037% on bp;
  1,093 forced site moves produce zero accepted improvements. The site
  assignment is not a wirelength lever.
- **HBT weight.** See Table 2: the (4.0, 1.0) choice is a Pareto point, not a
  tuning artifact.
- **GPU maze paths.** A GAMER-style sweep reproduces A* exactly on the real
  production tasks, but the production per-pass searches expand only 4-49
  nodes; the GPU transfer overhead is larger than the CPU search, so there is
  no net win.
- **Joint DP on the giants.** The top-20 nets by wirelength fail with
  `DAG_NODE_LIMIT`: a 65-pin net exceeds 2M DAG nodes, and a 540-pin net
  exceeds 6.5M even with enlarged budgets. The DP cannot act on the nets where
  the premium is concentrated; the maze is the de facto router there.

### 8.5 Implication

The 3.3% aggregate advantage is not a parameter-tuning result: it is the
difference between a resource-aware joint flow and a staged flow, and it is
bounded by the realization premium. Closing the remaining premium requires a
scalable joint optimization of the crossing structure (a hierarchical coarse
plan plus resource-aware local routing, iterated), which is future work. The
paper's claims are therefore deliberately bounded: we claim legality, HBT
savings, and a rigorous account of the gap, not an unbounded wirelength
breakthrough.

---

## 9. Conclusion and Future Work

F2F-JDAG treats the two dies and the bond interface as one resource system. A
unified wire/via/HBT ledger, a joint Die-Layer-HBT formulation, and a
strict-capacity 3D maze produce legal-by-construction guides with 21.4% fewer
HBTs, 3.3% lower detailed wirelength, and 4.2% fewer vias than the released
H3D implementation, with zero overflow and 7/7 detailed DRC 0, at 2.2x the
runtime. The analysis shows that the 2D RSMT is a hard lower bound, that the
residual gap is a 3D realization premium concentrated on cross-die and
high-fanout nets, and that the only mechanism that could attack it—a joint
DP—does not scale to those nets in its current form. Future work: a
hierarchical joint optimization that plans crossings coarsely and refines
locally with resource feedback, and parallel/incremental Stage-3 search to
reduce the runtime.

---

## Appendix A. Data and artifacts

- Frozen GR: `result-3/v4meeting/baseline/root_run2/`; detailed:
  `result-3/v4meetingdetail/b0_idle_run2/`.
- H3D released binary: `h3d_zyx/install/`; detailed reproduction:
  `h3d_zyx/detailed_routing/`; published reference:
  `h3d_zyx/detailed_routing/paper_ours_reference.csv`.
- Correctness: `tests/paper4/`, `tests/v4meeting/`.
- [TODO] same-OpenROAD-build cross-check for both flows (ethmac, bp).
- [TODO] figures: per-design savings, runtime Pareto, stage breakdown,
  realization premium, component-level complementarity.

## References

[CITE] H3D: Heterogeneous Resources Aware Global Router for Face-to-Face
Bonded 3D ICs. [CITE] FLUTE. [CITE] CUGR. [CITE] OpenROAD/TritonRoute.
[CITE] 3D/2.5D global routing and layer assignment. [CITE] F2F bonding and
bond-post planning. [CITE] congestion-driven global routing.

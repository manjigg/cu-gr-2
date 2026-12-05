# paperV4try: wirelength experiments

The `paperV4try` branch tests algorithmic changes aimed at lowering wirelength
beyond the validated v2 candidate (WL -2.8% versus H3D, HBT -21.3%, 373.7 s
single-thread, 7/7 detailed PASSED).  Every entry below is a measured result,
not a projection.

| Experiment | Measurement | Verdict |
| --- | --- | --- |
| TritonRoute `-or_k 0.5/1`, `-or_seed 1` (aes) | detailed WL identical (151,915), DRC 0 | no effect |
| `-droute_end_iter` | default -1 already converges before the 64-iteration cap | no headroom |
| Guide expansion, 1 gcell | mor -0.84%, jpeg -0.73%, aes +0.11%; DRT time 2-5x | inconsistent, expensive |
| Guide expansion, 2 gcells (mor) | in progress at the time of writing | dose test |
| WL polish pass (reroute top nets, accept strictly shorter) | 0 accepted: mor 57,521 attempts, aes 13,158, ethmac 23,900 | maze is a deterministic fixed point |
| Access-point-aware topology (centroid instead of first access point) | aes/ethmac/mor 0.000%, bp +0.002% (HBT -22) | no effect; access points project to the same gcells |
| Negotiated-congestion Stage 3 (JDAGIntermediate rounds, strict finish) | mor -0.011% / -0.005% / -0.014% at +2 / +9 / +13 s | no recoverable detour |
| Wire weight 2 / 3 / 5 / 10 | mor -0.56% / -0.75% / -0.87% / -0.81%, with HBT +21% / +33% / +44% / +61% | WL only by sacrificing HBT; Q_norm worsens |
| HBT weight 1 / 2 / 8 | WL within +0.02% / -0.20% / +0.40% | no free WL |
| Via weight 0 / 0.5 | WL -0.02% / -0.36%, vias up to +27% | not useful |
| Congestion weight 0 / 0.5, overflow weight 0.5 | WL identical | no effect |
| Portal width 64 / 128 | WL within 0.01% | saturated |
| Stage 2 rip-up, 10 s | ethmac 89 accepted nets, WL identical; mor 0 accepted, +10 s | no effect |
| Sparse stride 2 | aes/ethmac/mor within 0.02% | no effect |

## Conclusion

The v2 formulation is at its wirelength Pareto frontier for the fixed weights
and single-thread budget.  The global-route wirelength is already 8.0% below
H3D's detailed value; the gap to the reported detailed WL is dominated by the
TritonRoute increase from guides to detailed wires (about 5.7%), which the
routing-level knobs above do not move consistently.  A materially lower WL
therefore needs a different formulation, for example:

1. detailed-aware global routing that models track/guide constraints in the
   global cost (directly targets the 5.7% detailed increase);
2. a 3D-aware Steiner topology that co-optimizes Steiner points with HBT
   portal placement instead of projecting pins to 2D first;
3. joint topology/HBT co-optimization with a WL-aware objective.

The configurable guide expansion (`guide_expand_gcells`) and the DRT
pass-through (`detail.py --drt-extra`) remain on the branch as flow knobs;
both default to off.

## Capacity-aware guide expansion (the one positive lever)

Instead of expanding every guide box, the spare-aware policy grows a box by
one gcell only into an adjacent gcell whose track edges still have spare
capacity, and only perpendicular to the layer's preferred direction.  The
global route and its cost are untouched; only the guide region changes.

| Case | Baseline detailed WL | Spare-aware 1 gcell | Change | HBT | DRC |
| --- | ---: | ---: | ---: | ---: | ---: |
| tinyRocket | 329,814 | 327,956 | -0.563% | 1,968 | 0 |
| aes | 151,915 | 151,829 | -0.057% | 406 | 0 |
| ethmac | 396,022 | 393,201 | -0.712% | 3,824 | 0 |
| jpegencode | 2,502,927 | 2,486,146 | -0.670% | 17,446 | 0 |
| mor1kx | 1,343,647 | 1,331,476 | -0.906% | 4,707 | 0 |
| ariane | 3,102,131 | 3,079,725 | -0.722% | 15,842 | 0 |
| bp | 4,436,137 | 4,399,754 | -0.820% | 17,709 | 0 |
| **Mean** | | | **-0.638%** | | |

All seven cases pass with DRC 0 and joint connectivity.  Detailed vias also
drop by 2.3-6.9% (mean -4.17%), so the mean via ratio against H3D improves
from 1.001 to 0.960.  Against H3D the mean normalized WL is 0.9679 (the
validated tight-guide v2 candidate is 0.9740, i.e. -2.60%); the mean HBT
ratio is unchanged at 0.7851 and the combined Q_norm improves from 0.8796
to 0.8765.  The global-routing time is unchanged (373.7 s); detailed routing
time grows 3-6x (ariane 12,835 s, bp 9,476 s).

The uniform expansion regressed aes (+0.11%); the spare-aware policy avoids
that while keeping the mor/jpeg gains.  Two gcells are not better: the
spare-aware 2-gcell mor run reproduced the baseline WL exactly, and the
uniform 2-gcell run took 10,195 s for -0.404%.

Fairness note for the paper: the H3D reference detailed values were produced
with stock (unexpanded) guides, so a guide-policy gain is a flow-level
contribution and must be described as such (and ideally applied to the
baseline guides too) before it can be compared as a router-only result.

## Guide-policy variants on mor1kx (negative)

| Variant | Detailed WL | vs 1-gcell | Detailed vias | DRT time |
| --- | ---: | ---: | ---: | ---: |
| no expansion | 1,343,647 | - | 559,982 | 18 min |
| spare 1 gcell (perpendicular) | 1,331,476 | - | 521,481 | 49 min |
| + along-wire expansion | 1,332,893 | +0.106% | 519,965 | 39 min |
| adaptive 2 gcell (spare >= 50%) | 1,350,356 | +1.42% | 539,656 | 36 min |

The perpendicular 1-gcell policy remains the WL winner.  Along-wire
expansion trades about 0.1% WL for slightly fewer vias and faster detailed
routing; the adaptive 2-gcell policy is worse than the baseline on mor1kx.
Both variants stay available behind `guide_expand_along` and
`guide_expand_spare_fraction`, default off.

Stricter variants were also measured on mor1kx: checking the whole boundary
instead of 8 samples reproduces the exact 1-gcell result (WL 1,331,476,
vias 521,481), and requiring 50% spare capacity gives WL 1,331,403
(-0.005%) with 1,200 more vias.  The guide policy is therefore saturated at
the simple perpendicular 1-gcell rule; all knobs remain config-gated and
default off.

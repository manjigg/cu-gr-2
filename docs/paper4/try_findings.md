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

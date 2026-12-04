# Paper-to-code mapping (paperV4)

| Paper object | Actual code |
| --- | --- |
| Two-die import, explicit net mapping | `native/MultiDieDesign.{h,cpp}`, `native/DesignImport.cpp` |
| Snapshot-safe LEF/DEF import | `obj/Design.{h,cpp}`, `obj/Instance.{h,cpp}`, `obj/Layers.*`, `obj/Net.h` |
| Unified bonded coordinate transform | `native/MultiDieDesign.h` (`DieTransform`) |
| Real pin access groups | `gr/GRNet.{h,cpp}`, `RoutingGraph::terminals` |
| Wire/Via/HBT resource graph | `native/RoutingGraph.{h,cpp}` |
| Quadratic marginal congestion price | `RoutingGraph::stepCost` (jdag branch) |
| HBT site ownership/exclusivity | `RoutingGraph::allowed`, `availableSites`, `spacingNeighbors` |
| Frozen per-net resource snapshot | `RoutingGraph::ResourceReadView`, `readView`, `externalDemand` |
| Transactional commit/replace | `RoutingGraph::commitPrepared`, `replacePrepared`, `release`, `overflowSquaredDelta` |
| FLUTE 2D skeleton with preserved pins | `native/FluteTopology.{h,cpp}`, `projectTopology` |
| Portal candidates | `native/HBTCandidate.{h,cpp}`, `hbtCandidates` |
| Portal-embedded DAG, Streams, validation | `native/PortalDAG.{h,cpp}`, `buildPortalDAG`, `PortalDAG::validate` |
| Unified layer chain `K=LB+LT` | `native/JdagTypes.h`, `unifiedOfLocal`, `localOfUnified`, `dieOfUnified` |
| `F(v,k)`, `A_i(v,q)`, `g_v(k)` | `native/JdagRouter.cpp`, `JdagSolver::solveNode`, `verticalCost` |
| Interval-DP | `native/UnifiedLayerDP.cpp`, `solveInterval` |
| Naive-DP reference | `native/UnifiedLayerDP.cpp`, `solveNaive` |
| BS-JDP forward/backward/merge/trace | `native/UnifiedLayerDP.cpp`, `solveBS` |
| Adaptive selection and fallbacks | `native/UnifiedLayerDP.cpp`, `solve`, `Options`, `Stats` |
| Single-Stream closed form | `native/UnifiedLayerDP.cpp`, `solveOneStream` |
| Backtracking and physical edge construction | `native/JdagRouter.cpp`, `JdagSolver::trace`, `lineEdges` |
| Cycle/dangling-leaf normalization | `native/JdagRouter.cpp`, `normalizeRoute` |
| Stage 1/2/3 and lexicographic acceptance | `native/JdagRouter.cpp`, `routeF2fJdag`, `attempt`, `mazeAttempt` |
| Stage 3 overflow repair | `native/JdagRouter.cpp`, repair loop after Stage 3 |
| High-fanout restricted candidate fallback | `native/JdagRouter.cpp`, `patternFallback` |
| Native 3D sparse maze | `native/SparseMaze.{h,cpp}` |
| Guide/HBT/component output | `native/GuideOutput.cpp`, `writeSolution` |
| Detail-routing DEF derivation | `scripts/paper4/detail.py`, `derive` |
| OpenDB conductor audit | `scripts/paper4/native_geometry.py` |
| Joint cross-die connectivity | `scripts/paper4/native_joint.py`, `verify_routes` |
| Final source assembly and selection | `scripts/paper4/assemble_large.py`, `publish_final.py` |
| Final provenance check | `scripts/paper4/verify_final_provenance.py` |

## Provenance of reused infrastructure

The following modules were adapted from the project's earlier local native 3D
flow because they implement verified input import, resource bookkeeping, output
derivation, and detailed-routing validation.  They are not algorithms from the
H3D paper and were not imported by merging a branch:

* `MultiDieDesign`, `DesignImport`, `DefBlockages`, `MedianRegion`,
  `RoutingGraph`, `SparseMaze`, `GuideOutput`, `Profile`.
* GR object modifications (`GRTree` die/type identity, `GRNet` die access,
  `GridGraph::setWireDemand`, `GlobalRouter::componentGuides`).
* `scripts/paper4/detail.py`, `native_joint.py`, `native_geometry.py`.

The F2F-JDAG core in `Paper 4` is new in this branch: unified layer recurrence,
Interval-DP, Naive-DP, BS-JDP, Adaptive selection, single-Stream closed form,
portal-DAG solver/backtracking, three-stage driver, statistics, and the
quadratic marginal congestion model.

## Original CUGR modules retained

* `flute/`: unchanged FLUTE kernel.
* `obj/Design`, `GridGraph` capacity/obstacle model, `GRNet` access points.
* `GlobalRouter::componentGuides` retains the original 2D guide-patch logic.
* `MazeRoute` and `PatternRoute` remain available for the original single-die
  flow; the F2F-JDAG entry does not call the legacy single-die optimizers.

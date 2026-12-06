# Reproduce F2F-JDAG (paperV4)

All commands are run from `/home/wanghh/h3d/cu-gr-2` unless noted.

## Build

```bash
python3 scripts/build.py -o release -b build-paper4 -r run-paper4 -t route
```

The build uses C++14, GCC 9.4, Release (`-O3 -DNDEBUG`), Boost.Serialization
(for the two-die import snapshot), and the unmodified FLUTE kernel.  The binary
is `build-paper4/route`; `run-paper4/` contains the FLUTE lookup tables.

## Correctness tests

```bash
./build-paper4/paper4_dp_equivalence
./build-paper4/paper4_dp_microbench result-3/paper4/dp_microbenchmarks/dp_microbench.csv
python3 tests/paper4/test_resources.py
python3 scripts/paper4/validate_output.py \
    result-3/paper4/round1/aes/manifest.json result-3/paper4/round1/aes/output
```

The DP test uses seed 20261204 and reports 5000 Interval/BS comparisons and 400
Naive comparisons.  The microbenchmark is the calibration source for the
Adaptive constants; it is not a benchmark-quality claim.

## Global routing

One manifest per benchmark:

```bash
python3 scripts/paper4/generate_manifest.py aes \
    result-3/paper4/round1/aes/manifest.json \
    --seed-seconds 5 --stage-seconds 2
```

Run from a directory containing `POWV9.dat` and `POST9.dat`:

```bash
cd run-paper4
./route -native ../result-3/paper4/round1/aes/manifest.json \
        -output ../result-3/paper4/round1/aes/output -threads 1
```

The batch driver creates manifests, logs, and time/RSS records:

```bash
python3 scripts/paper4/run_global.py build-paper4/route \
    result-3/paper4/round1 --workdir run-paper4 --jobs 1 \
    --budgets /tmp/paper4_budgets.json
```

A budget file maps each benchmark to `[seed_seconds, stage_seconds]` or
`[seed_seconds, stage2_seconds, stage3_seconds]`.

## Detailed routing

The validated OpenROAD/TritonRoute binary is

```
/home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad
```

and the independent OpenDB geometry tool is the same directory.  Run:

```bash
python3 scripts/paper4/run_detail_batch.py \
    /home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad \
    result-3/paper4/round1 result-3/paper4detail/round1 \
    --cases aes --jobs 1 --threads 8 \
    --geometry-tool /home/wanghh/h3d/OpenROAD/detailroute-3dchange
```

The flow:

1. reads the real LEF and the original DEF,
2. derives per-die placed DEFs from `components.jsonl` and `hbt_assignment.tsv`
   (the original cut port is reused for the first landing of each local net;
   additional landings get explicit new ports),
3. runs TritonRoute with the corresponding `top.guide`/`bottom.guide`,
4. records DRC, wirelength, via count, and wall time,
5. runs the OpenDB conductor audit and the joint cross-die connectivity check.

## Summaries

```bash
python3 scripts/paper4/summarize_global.py result-3/paper4/round1
python3 scripts/paper4/summarize_detail.py \
    result-3/paper4detail/round1 result-3/paper4/round1
```

The global summary and the detailed summary are generated only from the
structured statistics and reports.  Missing values stay `NA`; failed or
unverified cases are never recorded as zero.

## Final selected version

The final version uses the routable CUGR weights `1 / 1 / 4 / 1 / 1`.
Portal width is 32 for designs with at most 100,000 global nets and 16 for
larger designs; the stage budgets scale with design size and are search limits,
not per-benchmark weight choices.  The selected global runs are
`result-3/paper4/roundD32` (small designs) and `result-3/paper4/roundD16`
(large designs):

```bash
python3 scripts/paper4/assemble_large.py result-3/paper4/roundD16final \
    --jpegencode result-3/paper4/roundD16/jpegencode \
    --ariane result-3/paper4/roundD16/ariane \
    --bp result-3/paper4/roundD16e/bp

python3 scripts/paper4/publish_final.py \
    result-3/paper4/roundD32 result-3/paper4/roundD16final \
    result-3/paper4/final --binary build-paper4/route

python3 scripts/paper4/run_detail_batch.py \
    /home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad \
    result-3/paper4/final result-3/paper4detail/final \
    --jobs 1 --threads 16 --geometry-tool \
    /home/wanghh/h3d/OpenROAD/detailroute-3dchange

python3 scripts/paper4/summarize_detail.py \
    result-3/paper4detail/final result-3/paper4/final

python3 scripts/paper4/verify_final_provenance.py \
    result-3/paper4/final result-3/paper4detail/final
```

`publish_final.py` rejects a selected source unless it is `SUCCESS` with zero
unrouted nets and zero wire overflow.  Detail reports record the exact guide
and component SHA-256 values in `guide_provenance.json`.

## Fast candidate (post-final optimization)

The fast candidate keeps the final weights, portal widths, DP solver and
transaction rules.  It sets `jdag_stage2_rounds=0`, keeps the Stage 1 budgets
used by the fast probe, and uses an 8-thread parallel Stage 1 for bp.  Every
per-case manifest is preserved in `result-3/paper4/fast2_*` and
`result-3/paper4/parallel8/bp_t8_s3serial`; the assembled root is
`result-3/paper4/fastfinal`.

Re-run one preserved manifest (this example reproduces the bp parallel run):

```bash
python3 scripts/paper4/run_from_manifest.py build-paper4/route \
    result-3/paper4/final/bp/manifest.json result-3/paper4/fast_bp \
    --workdir run-paper4 --threads 8 --seed 120 --stage2 0.1 --stage3 250 \
    --stage2-rounds 0 --fallback 0 --repair 0 --batch 32
```

Re-run a serial fast case by replaying its own manifest unchanged:

```bash
python3 scripts/paper4/run_from_manifest.py build-paper4/route \
    result-3/paper4/fast2_small/aes/manifest.json result-3/paper4/fast_aes \
    --workdir run-paper4 --threads 1
```

Assemble and summarize the seven selected fast runs:

```bash
python3 scripts/paper4/assemble_fast.py
python3 scripts/paper4/summarize_global.py result-3/paper4/fastfinal
```

Detailed validation and provenance use the same flow as the published final;
`scripts/paper4/assemble_fast_detail.py` collects the seven reports into
`result-3/paper4detail/fastfinal`, after which `summarize_detail.py` and
`verify_final_provenance.py` can be run with that root.

## Candidate reproductions

### Uniform 8-thread candidate

The selected manifests are preserved in
`result-3/paper4/uniform8/<case>/manifest.json`.  Replay one with 8 threads:

```bash
python3 scripts/paper4/run_from_manifest.py build-paper4/route \
    result-3/paper4/uniform8/aes/manifest.json \
    result-3/paper4/repro_uniform/aes --workdir run-paper4 --threads 8
```

`scripts/paper4/assemble_uniform.py` rebuilds the assembled root from the
preserved runs and `scripts/paper4/summarize_global.py
result-3/paper4/uniform8` writes the summary.  With `-threads 8`,
`global_routing_seconds` is already wall time (router entry through the final
commit).

### Single-thread candidate

The seven `-threads 1` manifests are preserved at:

* aes, tinyRocket, ethmac, mor1kx: `result-3/paper4/fast2_small/<case>/`
* jpegencode: `result-3/paper4/fast2_large/jpegencode/`
* ariane: `result-3/paper4/fast2b_large/ariane/`
* bp: `result-3/paper4/prefb/bp_lp6/` (local PatternRoute pass, no
  pre-Stage-3 fallback)

Replay unchanged with one thread:

```bash
python3 scripts/paper4/run_from_manifest.py build-paper4/route \
    result-3/paper4/prefb/bp_lp6/manifest.json \
    result-3/paper4/repro_single/bp --workdir run-paper4 --threads 1
```

`scripts/paper4/assemble_single.py` rebuilds
`result-3/paper4/singlebest` and reports router wall, process wall and the
legacy module sum side by side.  `scripts/paper4/assemble_single_detail.py`
collects the detailed reports; summarize with
`summarize_detail.py result-3/paper4detail/singlebest
result-3/paper4/singlebest --wall-metric`, then verify with
`verify_final_provenance.py`.  Use the wall metric: bp_lp6's router wall is
330.6 s while its serial module sum is 307.2 s.

### v2 single-thread candidate (dense maze, demand mirror)

The selected manifests are preserved in
`result-3/paper4/singlefast_v2/<case>/manifest.json`; they set
`jdag_maze_dense_nodes=4000000` and the reduced Stage 1 budgets
(2 / 3.5 / 3 / 9 / 30 / 22 / 45 s).  Replay one unchanged:

```bash
python3 scripts/paper4/run_from_manifest.py build-paper4/route \
    result-3/paper4/singlefast_v2/bp/manifest.json \
    result-3/paper4/repro_single_v2/bp --workdir run-paper4 --threads 1
```

`scripts/paper4/assemble_single_v2.py` writes
`result-3/paper4/singlefast_v2/selection.json`, `summary.csv`,
`summary.md` and `stage_runtime.csv` from the run statistics.
`scripts/paper4/assemble_single_v2_detail.py` collects the detailed reports
(aes is reused from the validated fast report because all four guide and
component hashes are identical); then run
`summarize_detail.py result-3/paper4detail/singlefast_v2
result-3/paper4/singlefast_v2 --wall-metric` and
`verify_final_provenance.py`.

### Stage-1 10 s cap candidate (under validation)

The Stage-1 budget sweep is reproduced by replaying a preserved manifest with
only `seed_seconds` patched, e.g. for bp at 10 s:

```bash
python3 scripts/paper4/run_from_manifest.py build-paper4/route \
    result-3/paper4/singlefast_spare/bp/manifest.json \
    result-3/paper4/seedtune/bp_s10c --workdir run-paper4 \
    --threads 1 --seed 10
```

The candidate keeps the four validated runs whose budgets are already below
the cap (aes 2 s, tinyRocket 3.5 s, ethmac 3 s, mor1kx 9 s) and uses the 10 s
runs for jpegencode, ariane and bp:

* jpegencode: `result-3/paper4/seedtune/jpegencode_s10/`
* ariane: `result-3/paper4/seedtune/ariane_s10/`
* bp: `result-3/paper4/seedtune/bp_s10c/` (`--threads 1`, clean run;
  `bp_s10`/`bp_s15`/`bp_s25` are the sweep points)

All three 10 s guide sets passed TritonRoute in
`result-3/paper4detail/seedtune_jpegencode_s10`,
`result-3/paper4detail/seedtune_ariane_s10` and
`result-3/paper4detail/seedtune_bp_s10c`; the four unchanged cases reuse
`result-3/paper4detail/singlefast_spare`.  The unified detailed root
`result-3/paper4detail/singlefast_cap10` passes
`verify_final_provenance.py` with 0 errors (7/7 reports PASSED, DRC 0,
joint connectivity passed).  Summarize with:

```bash
python3 scripts/paper4/compare_h3d_files.py \
    result-3/paper4/singlefast_cap10 result-3/paper4detail/singlefast_cap10
python3 scripts/paper4/verify_final_provenance.py \
    result-3/paper4/singlefast_cap10 result-3/paper4detail/singlefast_cap10
```

### Combined 8-thread candidate (mt8_best)

The selected global runs are preserved at:

* aes, tinyRocket, ethmac, mor1kx, jpegencode, ariane:
  `result-3/paper4/mt8_spare/<case>/` (`-threads 8`, `jdag_batch=32`,
  quartered Stage 1 budgets)
* bp: `result-3/paper4/mt8_bp10/` (`-threads 8` but `jdag_batch=1`, so the
  Stage 1 candidate evaluation is serial; 10 s budget)

They are assembled with hard links into `result-3/paper4/mt8_best`.  The
detailed runs in `result-3/paper4detail/mt8_best` were produced with:

```bash
python3 scripts/paper4/detail.py \
    /home/wanghh/h3d/OpenROAD/detailroute-3dchange/bin/openroad \
    result-3/paper4/mt8_best/<case>/manifest.json \
    result-3/paper4/mt8_best/<case>/output \
    result-3/paper4detail/mt8_best/<case> \
    --threads 8 --parallel-dies --or-seed 0 \
    --geometry-tool /home/wanghh/h3d/OpenROAD/detailroute-3dchange
```

Summarize and verify with:

```bash
python3 scripts/paper4/compare_h3d_files.py \
    result-3/paper4/mt8_best result-3/paper4detail/mt8_best
python3 scripts/paper4/verify_final_provenance.py \
    result-3/paper4/mt8_best result-3/paper4detail/mt8_best
```

## Input verification

```bash
sha256sum -c result-3/paper4/input_manifest.sha256
```

The original benchmark LEF/DEF files are read-only inputs; derived DEFs and
guides are written only under `result-3/`.

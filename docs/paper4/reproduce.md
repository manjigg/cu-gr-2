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

## Input verification

```bash
sha256sum -c result-3/paper4/input_manifest.sha256
```

The original benchmark LEF/DEF files are read-only inputs; derived DEFs and
guides are written only under `result-3/`.

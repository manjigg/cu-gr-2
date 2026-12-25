#!/usr/bin/env bash
# Open3DBench/OpenROAD-3D post-detailed-route timing evaluation for the
# finaltry-time3 W_r6 (62.657 s) AES result, plus the H3D author AES reference.
# Written to a new directory resopen3dbench_wr6/; the published resopen3dbench/
# H_r6 pilot is left untouched.
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
SC="$ROOT/scripts/open3dbench"
OUT="${OUT:-$ROOT/resopen3dbench_wr6}"
O3D="/home/wanghh/Archived/Open3DBench/OpenROAD-3D/flow"
BASE_LIB="$O3D/platforms/nangate45_3D/lib/NangateOpenCellLibrary_typical.lib"
HBT_LIB="$O3D/platforms/nangate45_3D/lib_bottom/NangateOpenCellLibrary_typical.bottom.lib"
RULES2D="$O3D/platforms/nangate45/rcx_patterns.rules"
SDC="$O3D/designs/nangate45_3D/aes_cipher_top/aes_cipher_top.sdc"
LEF="$ROOT/benchmarks/NangateOpenCellLibraryWithMacro.lef"
IMG="shiyunqi/open3dbench:eval"
RUN_STRICT="${FORCE:-0}"

run_side() {
  local side="$1" top="$2" bot="$3" comp_json="$4"
  local D="$OUT/$side"
  echo "=== $side ==="
  if [ -d "$D" ] && [ -n "$(find "$D" -mindepth 1 -maxdepth 1 2>/dev/null)" ] && [ "$RUN_STRICT" != "1" ]; then
    echo "Refusing to overwrite existing $D; set FORCE=1 to replace it." >&2
    exit 1
  fi
  rm -rf "$D"; mkdir -p "$D"/{source,platform/libs,conversion,ppa,power/grids,thermal/outputs}
  cp "$top" "$D/source/top.routed.def"
  cp "$bot" "$D/source/bottom.routed.def"
  (cd "$D/source" && sha256sum top.routed.def bottom.routed.def > sha256sums.txt)
  python3 "$SC/make_platform.py" --lef "$LEF" --rules2d "$RULES2D" --out "$D/platform" > "$D/platform/make_platform.log"
  python3 "$SC/make_libs.py" --base-lib "$BASE_LIB" --hbt-lib "$HBT_LIB" --out "$D/platform/libs" > "$D/platform/make_libs.log"
  local cj=()
  if [ -n "$comp_json" ]; then cj=(--components-jsonl "$comp_json"); fi
  python3 "$SC/convert_case.py" --top-def "$D/source/top.routed.def" --bottom-def "$D/source/bottom.routed.def" \
    --lef "$LEF" "${cj[@]}" --out-def "$D/conversion/merged.def" --mapping-json "$D/conversion/mapping.json" \
    > "$D/conversion/convert.log"
  cp "$SDC" "$D/ppa/final.sdc"
  cp "$SC/eval.tcl" "$D/conversion/eval.tcl"
  docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e WORK="/work/$side" \
    -e SDC_FILE=/design/aes_cipher_top.sdc \
    -v "$OUT:/work" -v "$O3D/designs/nangate45_3D/aes_cipher_top:/design:ro" \
    "$IMG" bash -lc 'openroad -no_init -exit /work/$0/conversion/eval.tcl' "$side" \
    > "$D/ppa/eval.log" 2>&1
  # Power grids using Open3DBench HotSpot scripts.
  python3 "$O3D/HotSpot/scripts/divide_def.py" -i "$D/ppa/final.def" -o "$D/power/" > "$D/power/divide_def.log"
  for die in upper bottom; do
    if [ "$die" = upper ]; then flp=floorplan1.flp; pre=upper; else flp=floorplan2.flp; pre=bottom; fi
    python3 "$O3D/HotSpot/scripts/divide_grid.py" -i "$D/power/6_final_${die}.def" -o "$D/power/grids" -g 10 --flp "$flp" --prefix "$pre" > "$D/power/divide_grid_${die}.log"
    docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp \
      -e HOTSPOT_OUTPUT="/work/$side/power/grids/" -e FINAL_V="/work/$side/ppa/final.v" \
      -e FINAL_SDC="/work/$side/ppa/final.sdc" -e FINAL_SPEF="/work/$side/ppa/final.spef" \
      -e NAME=aes_cipher_top \
      -e PLATFORMS_BOTTOM="/work/$side/platform/libs/NangateOpenCellLibrary_typical.bottom.lib" \
      -e PLATFORMS_UPPER="/work/$side/platform/libs/NangateOpenCellLibrary_typical.upper.lib" \
      -v "$OUT:/work" -v "$O3D/HotSpot:/hs:ro" \
      "$IMG" bash -lc 'sta /hs/scripts/run_report_power.tcl' > "$D/power/power_${die}.log" 2>&1
    mv "$D/power/grids/gcc.ptrace" "$D/power/grids/${die}.ptrace"
  done
  python3 "$O3D/HotSpot/scripts/merge_ptrace.py" -u "$D/power/grids/upper.ptrace" -b "$D/power/grids/bottom.ptrace" -o "$D/power/grids/test.ptrace" > "$D/power/merge_ptrace.log"
  # Thermal evaluation using Open3DBench 3D template.
  cp "$O3D/HotSpot/examples/thermal/"{test.config,test.lcf,test.materials,test.init,run.sh} "$D/thermal/"
  cp "$D/power/grids/floorplan1.flp" "$D/power/grids/floorplan2.flp" "$D/power/grids/test.ptrace" "$D/thermal/"
  (
    cd "$D/thermal"
    "$O3D/HotSpot/hotspot" -c test.config -p test.ptrace -grid_layer_file test.lcf -materials_file test.materials -model_type grid -detailed_3D on -steady_file outputs/test.steady -grid_steady_file outputs/test.grid.steady > hotspot_steady.log 2>&1
    cp outputs/test.steady test.init
    "$O3D/HotSpot/hotspot" -c test.config -p test.ptrace -grid_layer_file test.lcf -materials_file test.materials -model_type grid -detailed_3D on -o outputs/test.ttrace -grid_transient_file outputs/test.grid.ttrace > hotspot_transient.log 2>&1
    python3 "$O3D/HotSpot/scripts/split_grid_steady.py" outputs/test.grid.steady 6 64 64 > split.log 2>&1
    python3 "$O3D/HotSpot/scripts/temp_tran.py" -f outputs/test.grid.steady outputs/test_layer2.grid.steady outputs/test_layer0.grid.steady > temp_tran.log 2>&1
  )
  echo "done $side"
}

mkdir -p "$OUT"
{
  echo "date=$(date -Iseconds)"
  echo "git_branch=$(git -C "$ROOT" branch --show-current)"
  echo "git_head=$(git -C "$ROOT" rev-parse HEAD)"
  echo "git_status=$(git -C "$ROOT" status --short | tr '\n' ';')"
  echo "open3dbench=$O3D"
  echo "docker_image=$IMG"
  echo "docker_image_id=$(docker image inspect --format '{{.Id}}' "$IMG")"
  echo "lef=$LEF"
  echo "sdc=$SDC"
  echo "base_lib=$BASE_LIB"
  echo "hbt_lib=$HBT_LIB"
  echo "rules2d=$RULES2D"
  echo "script_sha256=$(sha256sum "$0" "$SC/convert_case.py" "$SC/eval.tcl" | tr '\n' ';')"
  echo "ours_wr6_top=$ROOT/result-3/finaltry_time3_v4/detail_W_r6/aes/top/routed.def"
  echo "ours_wr6_bottom=$ROOT/result-3/finaltry_time3_v4/detail_W_r6/aes/bottom/routed.def"
  echo "ours_wr6_components=$ROOT/result-3/finaltry_time3_v4/W_r6/aes/output/components.jsonl"
  echo "author_top=/home/wanghh/h3d/h3d_zyx/detailed_routing/aes/top/routed.def"
  echo "author_bottom=/home/wanghh/h3d/h3d_zyx/detailed_routing/aes/btm/routed.def"
} > "$OUT/run_environment.txt"

run_side "ours_wr6" \
  "$ROOT/result-3/finaltry_time3_v4/detail_W_r6/aes/top/routed.def" \
  "$ROOT/result-3/finaltry_time3_v4/detail_W_r6/aes/bottom/routed.def" \
  "$ROOT/result-3/finaltry_time3_v4/W_r6/aes/output/components.jsonl"

run_side "author_90s" \
  "/home/wanghh/h3d/h3d_zyx/detailed_routing/aes/top/routed.def" \
  "/home/wanghh/h3d/h3d_zyx/detailed_routing/aes/btm/routed.def" \
  ""

#!/usr/bin/env bash
# Run all W_r6 cases through Open3DBench/OpenROAD-3D extraction + STA using a
# single uniform virtual-clock proxy policy:
#   ideal clock vclk, period 1.0 ns, applied to every register clock pin
#   (all_registers -clock_pins), input delay 0.2 ns, no CTS.
# Output: resopen3dbench_wr6/uniform_vclk/<case>/ (does not touch the official
# AES SDC result under resopen3dbench_wr6/ours_wr6/).
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
SC="$ROOT/scripts/open3dbench"
OUT="${OUT:-$ROOT/resopen3dbench_wr6/uniform_vclk}"
O3D="/home/wanghh/Archived/Open3DBench/OpenROAD-3D/flow"
BASE_LIB="$O3D/platforms/nangate45_3D/lib/NangateOpenCellLibrary_typical.lib"
HBT_LIB="$O3D/platforms/nangate45_3D/lib_bottom/NangateOpenCellLibrary_typical.bottom.lib"
RULES2D="$O3D/platforms/nangate45/rcx_patterns.rules"
WITH_MACRO="$ROOT/benchmarks/NangateOpenCellLibraryWithMacro.lef"
WITHOUT_MACRO="$ROOT/benchmarks/NangateOpenCellLibraryWithoutMacro.lef"
IMG="shiyunqi/open3dbench:eval"
DETAIL="$ROOT/result-3/finaltry_time3_v4/detail_W_r6"
GR="$ROOT/result-3/finaltry_time3_v4/W_r6"

declare -A LEF_CASE=(
  [aes]="$WITH_MACRO"
  [tinyRocket]="$WITH_MACRO"
  [ethmac]="$WITHOUT_MACRO"
  [mor1kx]="$WITHOUT_MACRO"
  [jpegencode]="$WITHOUT_MACRO"
  [ariane]="$WITH_MACRO"
  [bp]="$WITH_MACRO"
)
# The WithoutMacro LEF uses the classic Nangate45 naming (Z, I, CLK, DFFRNQ_X1...).
# It is geometrically identical cell-by-cell to the Open3DBench Nangate45 library
# after the verified cell/pin mapping in map_classic_nangate.py; the platform and
# Liberty always use the standard WithMacro library names so all 7 cases use the
# same Open3DBench Nangate45 timing/power models.
declare -A CLASSIC_LIB=(
  [ethmac]=1
  [mor1kx]=1
  [jpegencode]=1
)
ALL_CASES=(aes tinyRocket ethmac mor1kx jpegencode ariane bp)
if [ "$#" -gt 0 ]; then CASES=("$@"); else CASES=("${ALL_CASES[@]}"); fi

mkdir -p "$OUT"
{
  echo "date=$(date -Iseconds)"
  echo "git_branch=$(git -C "$ROOT" branch --show-current)"
  echo "git_head=$(git -C "$ROOT" rev-parse HEAD)"
  echo "git_status=$(git -C "$ROOT" status --short | tr '\n' ';')"
  echo "policy=uniform_virtual_clock: create_clock -name vclk -period 1.0 [all_registers -clock_pins]; set_input_delay 0.2 -clock vclk [all_inputs]; ideal clock; no CTS"
  echo "open3dbench=$O3D"
  echo "docker_image=$IMG"
  echo "docker_image_id=$(docker image inspect --format '{{.Id}}' "$IMG")"
  echo "script_sha256=$(sha256sum "$0" "$SC/convert_case.py" "$SC/map_classic_nangate.py" "$SC/eval_vclk.tcl" | tr '\n' ';')"
} > "$OUT/run_environment_vclk.txt"

run_case() {
  local c="$1"
  local D="$OUT/$c"
  local lef="${LEF_CASE[$c]:-}"
  if [ -z "$lef" ]; then echo "No LEF mapping for $c" >&2; exit 2; fi
  echo "=== $c (lef=$(basename "$lef")) ==="
  if [ -d "$D" ] && [ -n "$(find "$D" -mindepth 1 -maxdepth 1 2>/dev/null)" ] && [ "${FORCE:-0}" != "1" ]; then
    echo "Refusing to overwrite $D; set FORCE=1 to replace." >&2; exit 1
  fi
  rm -rf "$D"; mkdir -p "$D"/{source,platform/libs,conversion,ppa}
  cp "$DETAIL/$c/top/routed.def" "$D/source/top.routed.def"
  cp "$DETAIL/$c/bottom/routed.def" "$D/source/bottom.routed.def"
  (cd "$D/source" && sha256sum top.routed.def bottom.routed.def > sha256sums.txt)
  python3 "$SC/make_platform.py" --lef "$WITH_MACRO" --rules2d "$RULES2D" --out "$D/platform" > "$D/platform/make_platform.log"
  python3 "$SC/make_libs.py" --base-lib "$BASE_LIB" --hbt-lib "$HBT_LIB" --out "$D/platform/libs" > "$D/platform/make_libs.log"
  python3 "$SC/convert_case.py" \
    --top-def "$D/source/top.routed.def" --bottom-def "$D/source/bottom.routed.def" \
    --lef "$lef" --components-jsonl "$GR/$c/output/components.jsonl" \
    --design "${c}_vclk_proxy" \
    --out-def "$D/conversion/merged.def" --mapping-json "$D/conversion/mapping.json" \
    > "$D/conversion/convert.log"
  if [ -n "${CLASSIC_LIB[$c]:-}" ]; then
    mv "$D/conversion/merged.def" "$D/conversion/merged_classic.def"
    python3 "$SC/map_classic_nangate.py" \
      --old-lef "$WITHOUT_MACRO" --new-lef "$WITH_MACRO" \
      --in-def "$D/conversion/merged_classic.def" \
      --out-def "$D/conversion/merged.def" \
      --mapping-json "$D/conversion/classic_to_nangate45.json" \
      > "$D/conversion/map_classic.log"
  fi
  cp "$SC/eval_vclk.tcl" "$D/conversion/eval_vclk.tcl"
  docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e WORK="/work/$c" \
    -v "$OUT:/work" "$IMG" bash -lc 'openroad -no_init -exit /work/$0/conversion/eval_vclk.tcl' "$c" \
    > "$D/ppa/eval.log" 2>&1
  echo "done $c"
  grep -E '^(tns|wns|worst slack)' "$D/ppa/eval.log" | head -6 || true
}

for c in "${CASES[@]}"; do run_case "$c"; done

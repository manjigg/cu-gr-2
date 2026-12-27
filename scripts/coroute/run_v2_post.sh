#!/usr/bin/env bash
set -euo pipefail
cd /home/wanghh/h3d/cu-gr-2
ROOT=/home/wanghh/h3d/cu-gr-2/result-3/f2f-coroute-v2
LOG=$ROOT/post_campaign.log
echo "[$(date '+%F %T')] waiting for campaign finished..." >> "$LOG"
while ! grep -q '"finished"' "$ROOT/campaign_status.json" 2>/dev/null; do sleep 15; done
if python3 -c "import json,sys; d=json.load(open('$ROOT/campaign_status.json')); sys.exit(1 if d.get('failed') else 0)"; then
  echo "[$(date '+%F %T')] campaign finished with no failures" >> "$LOG"
else
  echo "[$(date '+%F %T')] CAMPAIGN HAD FAILURES; stopping" >> "$LOG"
  cat "$ROOT/campaign_status.json" >> "$LOG"
  exit 1
fi

echo "[$(date '+%F %T')] final full A7 run start" >> "$LOG"
rm -rf /dev/shm/f2f_v2_final_work
python3 scripts/coroute/run_benchmark.py --binary build-gpu/route \
  --config "$ROOT/configs/A7_full_no_ml.json" \
  --work-root /dev/shm/f2f_v2_final_work --record-root "$ROOT/final" \
  --cases aes tinyRocket ethmac mor1kx jpegencode ariane bp --jobs 7 --threads 1 --keep-full >> "$LOG" 2>&1
echo "[$(date '+%F %T')] final full A7 run done" >> "$LOG"

for spec in "baseline:A0_baseline" "A7:A7_full_no_ml" "A7_parallel:A7_parallel_mt"; do
  tag=${spec%%:*}; cfg=${spec##*:}
  rec="$ROOT/repeats/multithread/$tag"
  rm -rf "$rec" /dev/shm/f2f_v2_mt_work
  echo "[$(date '+%F %T')] multithread $tag start" >> "$LOG"
  python3 scripts/coroute/run_benchmark.py --binary build-gpu/route \
    --config "$ROOT/configs/$cfg.json" \
    --work-root /dev/shm/f2f_v2_mt_work --record-root "$rec" \
    --cases aes mor1kx bp --jobs 3 --threads 4 >> "$LOG" 2>&1
  echo "[$(date '+%F %T')] multithread $tag done" >> "$LOG"
done

echo "[$(date '+%F %T')] 10round start" >> "$LOG"
python3 scripts/coroute/run_10round.py >> "$LOG" 2>&1
echo "[$(date '+%F %T')] 10round done" >> "$LOG"

echo "[$(date '+%F %T')] tests start" >> "$LOG"
python3 scripts/coroute/collect_tests.py >> "$LOG" 2>&1
echo "[$(date '+%F %T')] tests done" >> "$LOG"

echo "[$(date '+%F %T')] aggregate + report + source manifest start" >> "$LOG"
python3 scripts/coroute/aggregate_results.py >> "$LOG" 2>&1
python3 scripts/coroute/write_report.py >> "$LOG" 2>&1
python3 scripts/coroute/write_source_manifest.py >> "$LOG" 2>&1
echo "[$(date '+%F %T')] ALL POST-CAMPAIGN STEPS DONE" >> "$LOG"

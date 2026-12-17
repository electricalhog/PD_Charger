#!/usr/bin/env bash
# Load step and release in unified modulation, with the regulator trace (2026-12-17).
#
#     bench/results/2026-12-17/unified-first-light/uc_step.sh MV P_MW NAME [SECONDS]
#
# Run on the bench Pi from the repo root.  Asks the sink for MV, enables unified modulation
# (uc_enable 1, other uc_* knobs as they are), arms the trace on |error| > 400 mV with 1500
# samples after it, runs the QT Py load at P_MW (1 ohm ballast, 3 stages, at source) for SECONDS,
# then writes NAME.trace.csv, NAME.load.json and NAME.uc.json next to this script.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
B=tools/bringup/bu
mv=$1; p=$2; name=$3; secs=${4:-3}
$B sink req "$mv" 3000 --until contract --timeout 8 >/dev/null || echo "contract $mv: no reply" >&2
sleep 1
$B mem write uc_enable 1 --type u8 >/dev/null
sleep 0.5
$B regulator trace-arm --trigger error --threshold-mv 400 --post 1500 >/dev/null
$B load run --clear --ballast 1 --stages 3 --at-source --p "$p" --seconds "$secs" --limit-ma 3000 \
   --contract-mv "$mv" --vin-min-mv "$((mv * 85 / 100))" > "$HERE/$name.load.json" 2>&1 || true
sleep 0.3
f=$($B regulator trace | python3 -c "import json,sys;print(json.load(sys.stdin).get('file',''))")
[[ -n "$f" ]] && cp "$f" "$HERE/$name.trace.csv"
{
  echo "{"
  for v in "uc_active u8" "uc_branch u8" "uc_ticks u32" "uc_entries u32" "uc_exits u32" "uc_plan_fails u32" \
           "uc_valley_est_a f32" "uc_d1_extra_ns i16" "uc_valley_ma i16 3" "uc_d_ns u16 4" "uc_dt_ns u16 4" \
           "regulator_i_cmd_ma f32"; do
    set -- $v
    val=$($B mem read "$1" --type "$2" ${3:+--count $3} | python3 -c "import json,sys;print(json.load(sys.stdin)['values'])")
    echo "  \"$1\": $val,"
  done
  echo "  \"status\": $($B regulator status)"
  echo "}"
} > "$HERE/$name.uc.json"
python3 -c "import json;d=json.load(open('$HERE/$name.uc.json'))['status'];print('$name', d['state'], d['fault_source'])"

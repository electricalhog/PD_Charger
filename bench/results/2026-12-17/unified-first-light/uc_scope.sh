#!/usr/bin/env bash
# One period of SW1 (CH2), SW2 (CH3) and IL_MON (CH1) in unified modulation (2026-12-17).
#
#     bench/results/2026-12-17/unified-first-light/uc_scope.sh NAME [IL_V_PER_DIV]
#
# Run on the bench Pi from the repo root, unified modulation running.  Triggers on SW1 rising
# (single), captures raw at 250 MSa/s, and writes NAME.csv and NAME.uc.json (the uc_* telemetry)
# next to this script.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
B=tools/bringup/bu
name=$1; il=${2:-0.05}
$B scope chan 1 --on --probe 10 --scale "$il" --offset "$(python3 -c "print(-3*$il)")" >/dev/null
$B scope chan 2 --on --scale 5 --offset 5 >/dev/null
$B scope chan 3 --on --scale 5 --offset -15 >/dev/null
$B scope timebase --scale 5e-7 --offset 1e-6 >/dev/null
$B scope trigger --source CH2 --slope POS --level 6 --sweep SING >/dev/null
$B scope wait --timeout 5 >/dev/null
f=$($B scope capture CH1 CH2 CH3 --raw | python3 -c "import json,sys;print(json.load(sys.stdin)['file'])")
cp "$f" "$HERE/$name.csv"
{
  echo "{"
  for v in "uc_active u8" "uc_branch u8" "uc_ticks u32" "uc_anchor_enable u8" "uc_anchor_hits u32" \
           "uc_anchor_misses u32" "uc_anchor_err_ns i16" "uc_thr_ma u16" "uc_i_zvs_a f32" \
           "uc_valley_ma i16 3" "uc_d_ns u16 4" "uc_dt_ns u16 4" "regulator_i_cmd_ma f32"; do
    set -- $v
    val=$($B mem read "$1" --type "$2" ${3:+--count $3} | python3 -c "import json,sys;print(json.load(sys.stdin)['values'])")
    echo "  \"$1\": $val,"
  done
  echo "  \"status\": $($B regulator status)"
  echo "}"
} > "$HERE/$name.uc.json"
echo "$HERE/$name.csv"

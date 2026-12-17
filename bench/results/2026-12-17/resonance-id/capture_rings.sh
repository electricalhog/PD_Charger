#!/usr/bin/env bash
# Switch-node ring capture at several contracts (2026-12-17).
#
# For each V_out: ask the G431 sink for that fixed contract, let the charger settle with no load,
# capture SW1 (CH2) and SW2 (CH3) raw at 500 MSa/s on a falling SW1 edge, and fit the ring
# between pulses with ring_fit.py (L1 = 4.7 uH).  Run from the repo root on the bench Pi:
#
#     bench/results/2026-12-17/resonance-id/capture_rings.sh 5000 9000 15000 20000
#
# Writes ring_<mV>.csv and ring_<mV>.status.json next to this script, then fits them (ring_<mV>.json/.png)
# if this Python has scipy; otherwise fit later on another machine with
#     bench/results/2026-12-17/resonance-id/capture_rings.sh --fit-only 5000 9000 ...
# Leaves the sink at the last contract.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BU=tools/bringup/bu
L_UH=${L_UH:-4.7}

fit() {  # fit and summarize one capture
  local mv=$1
  python3 "$HERE/ring_fit.py" "$HERE/ring_${mv}.csv" --auto CH3 --l-uh "$L_UH" --plot "$HERE/ring_${mv}.png" \
    > "$HERE/ring_${mv}.json" || { echo "fit $mv failed" >&2; return 0; }
  python3 "$HERE/ring_summary.py" "$HERE/ring_${mv}.json" "$HERE/ring_${mv}.status.json"
}
if [[ "${1:-}" == "--fit-only" ]]; then shift; for mv in "$@"; do fit "$mv"; done; exit 0; fi
HAVE_SCIPY=$(python3 -c "import scipy, matplotlib; print(1)" 2>/dev/null || echo 0)

$BU scope chan 1 --off >/dev/null
$BU scope chan 4 --off >/dev/null
for mv in "$@"; do
  v=$((mv / 1000))
  # 8 divisions cover -0.5 .. 2 x V_out (the ring's swing is about +-V_out around V_out).
  scale=$(python3 -c "import math; print(max(1, math.ceil(($v*2.2+1)/8)))")
  $BU sink req "$mv" 3000 --until contract --timeout 8 >/dev/null || echo "contract $mv: no reply" >&2
  sleep 2
  for ch in 2 3; do $BU scope chan $ch --on --probe 10 --scale "$scale" --offset "$(python3 -c "print(-$v)")" >/dev/null; done
  $BU scope timebase --scale 5e-7 --offset 2e-6 >/dev/null
  $BU scope trigger --source CH2 --slope NEG --level "$(python3 -c "print(max(1.0, $v*0.6))")" --sweep SING >/dev/null
  # A raw capture leaves the scope stopped: arm one fresh acquisition for this contract and wait for it.
  $BU scope wait --timeout 5 >/dev/null || echo "contract $mv: no trigger" >&2
  csv=$($BU scope capture CH2 CH3 --raw | python3 -c "import json,sys; print(json.load(sys.stdin)['file'])")
  cp "$csv" "$HERE/ring_${mv}.csv"
  $BU regulator status > "$HERE/ring_${mv}.status.json" || true
  if [[ "$HAVE_SCIPY" == 1 ]]; then fit "$mv"; else echo "$mv mV captured (no scipy here: fit later)"; fi
done

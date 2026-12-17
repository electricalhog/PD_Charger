#!/usr/bin/env bash
# IL_MON (CH1) against SW1 (CH2) and SW2 (CH3) under load (2026-12-17).
#
#     bench/results/2026-12-17/resonance-id/il_capture.sh MV P_MW NAME [TIMEBASE_S]
#
# Asks the sink for a fixed MV contract, runs the QT Py load at P_MW (at source, 1 ohm ballast, 3 stages,
# as stress.py) for 6 s, and 2.5 s in captures the three channels raw on a falling SW2 edge.
# Writes NAME.csv, NAME.png (screen) and NAME.status.json (charger) next to this script.
# Run from the repo root on the bench Pi.
# IL_ZERO_V (default 0) centres CH1 on IL_MON's 0 A level, IL_VDIV (default 0.2) is CH1's V/div:
#     IL_ZERO_V=1.65 IL_VDIV=0.2 .../il_capture.sh 20000 5000 name      # AD8410A, REF at 1.65 V
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BU=tools/bringup/bu
mv=$1; p=$2; name=$3; tb=${4:-1e-6}
v=$((mv / 1000))
$BU sink req "$mv" 3000 --until contract --timeout 8 >/dev/null || echo "contract $mv: no reply" >&2
sleep 1
$BU scope chan 1 --on --probe 10 --scale "${IL_VDIV:-0.2}" --offset "$(python3 -c "print(-${IL_ZERO_V:-0} - 3*${IL_VDIV:-0.2})")" >/dev/null
$BU scope chan 2 --on --probe 10 --scale 5 --offset "$(python3 -c "print(-$v*0.6-10)")" >/dev/null
$BU scope chan 3 --on --probe 10 --scale 5 --offset "$(python3 -c "print(-$v*0.6+5)")" >/dev/null
$BU scope chan 4 --off >/dev/null
$BU scope timebase --scale "$tb" --offset "$(python3 -c "print(2*$tb)")" >/dev/null
$BU scope trigger --source CH3 --slope NEG --level "$(python3 -c "print($v*0.5)")" --sweep SING >/dev/null
$BU load run --clear --ballast 1 --stages 3 --at-source --p "$p" --seconds 6 --limit-ma 3000 \
    --contract-mv "$mv" --vin-min-mv "$((mv * 85 / 100))" > "$HERE/$name.load.json" 2>&1 &
lp=$!
sleep 2.5
$BU scope wait --timeout 5 >/dev/null || echo "no trigger" >&2
$BU regulator status > "$HERE/$name.status.json" || true
csv=$($BU scope capture CH1 CH2 CH3 --raw | python3 -c "import json,sys; print(json.load(sys.stdin)['file'])")
cp "$csv" "$HERE/$name.csv"
png=$($BU scope screenshot | python3 -c "import json,sys; print(json.load(sys.stdin)['file'])")
cp "$png" "$HERE/$name.png"
wait $lp || echo "load run exit $?" >&2
python3 - "$HERE/$name.status.json" <<'EOF'
import json, sys
s = json.load(open(sys.argv[1])); c = s.get("control", {})
print(s.get("state"), c.get("mode"), "ccm_active", c.get("ccm_active"), "target", c.get("target_mv"))
EOF

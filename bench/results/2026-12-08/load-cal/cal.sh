#!/usr/bin/env bash
# Load recalibration into the 1 ohm at a 28 V / 5 A EPR contract: one bu load run per step,
# scope CH1 VAVG (on the resistor) and the charger's output read SETTLE s into each step.
# Usage: STEPS="8000:1 15000:1 ..." cal.sh   (P mW : max stages).  Stops on any fault.
set -u
cd "$(dirname "$0")/../../../.."
STEPS=${STEPS:-"8000:1 15000:1 20000:1 30000:3 50000:3 70000:3 85000:3 95000:3 105000:3"}
SECONDS_RUN=${SECONDS_RUN:-20}; SETTLE=${SETTLE:-12}
OUT=bench/results/2026-12-08/load-cal; CSV=$OUT/calibration.csv; bu=tools/bringup/bu
[ -f $CSV ] || echo "step_mw,max_stages,load_ok,fault,stages,vin_mv,vout_mv,iout_ma,pout_mw,temp_mv,ch1_v,charger_state,charger_vout_mv,charger_iout_ma,run_file" > $CSV
for s in $STEPS; do
  P=${s%%:*}; N=${s##*:}
  $bu load run --ballast 1 --stages $N --p $P --seconds $SECONDS_RUN --limit-ma 5000 --contract-mv 28000 --vin-min-mv 25000 > $OUT/.run.json &
  sleep $SETTLE
  ch1=$($bu scope measure CH1 --items VAVG | python3 -c "import json,sys; print(json.load(sys.stdin)['measurements']['CH1']['VAVG'] or 'nan')")
  chg=$($bu regulator status | python3 -c "import json,sys; d=json.load(sys.stdin); a=d['adc']; print(d['state']+('/'+'+'.join(d['fault_source']) if d['fault_source'] else ''), a['v_out_mv'], a['i_out_ma'])")
  wait
  row=$(python3 - "$OUT/.run.json" "$P" "$N" "$ch1" "$chg" <<'PY'
import json, sys
f, p, n, ch1, chg = sys.argv[1:]
d = json.load(open(f)); s = d['steps'][0] if d.get('steps') else None
st, cv, ci = chg.split()
m = lambda k: round(s[k]['mean']) if s and k in s else ''
print(','.join(map(str, [p, n, int(bool(d.get('ok'))), d['last'].get('fault'), m('stages'), m('vin_mv'), m('vout_mv'),
                         m('iout_ma'), m('pout_mw'), m('temp_mv'), ch1, st, cv, ci, d.get('file')])))
sys.exit(0 if d.get('ok') and st == 'RUNNING' else 1)
PY
)
  rc=$?
  echo "$row" | tee -a $CSV
  [ $rc -eq 0 ] || { echo "STOP at $P mW"; break; }
  sleep 5
done
rm -f $OUT/.run.json

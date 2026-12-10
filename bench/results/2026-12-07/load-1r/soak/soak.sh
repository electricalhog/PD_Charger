#!/usr/bin/env bash
# 28 V / 5 A EPR soak of the QT Py buck load into the 1 ohm: CHUNKS x 60 s at P mW, stage 2.
# Per chunk: bu load run (all TEL frames), scope CH1 VAVG and the charger's output mid-chunk.
# Stops on a load or charger fault, CH1 more than 5 % off sqrt(P), or a chunk's mean temp_mv below TEMP_MIN
# (TR1 NTC to GND, R18 pull-up, values unknown; 700 mV is about 60 C if both are 10k, B 3950).
set -u
cd "$(dirname "$0")/../../../../.."
P=${P:-60000}; CHUNKS=${CHUNKS:-15}; TEMP_MIN=${TEMP_MIN:-700}
OUT=bench/results/2026-12-07/load-1r/soak; CSV=$OUT/soak_${P}mW.csv; bu=tools/bringup/bu
echo "chunk,t_end_s,load_ok,fault,vin_mv,vout_mv,iout_ma,pout_mw,stages,temp_mv_mean,temp_mv_last,ch1_v,ch1_w,charger_state,charger_w,charger_i_ma,run_file" > $CSV
T0=$(date +%s)
for c in $(seq 1 $CHUNKS); do
  $bu load run --ballast 1 --stages 2 --p $P --seconds 60 --limit-ma 5000 --contract-mv 28000 --vin-min-mv 25000 > $OUT/.run.json &
  sleep 30
  ch1=$($bu scope measure CH1 --items VAVG | python3 -c "import json,sys; print(json.load(sys.stdin)['measurements']['CH1']['VAVG'] or 'nan')")
  chg=$($bu regulator status | python3 -c "import json,sys; d=json.load(sys.stdin); a=d['adc']; print(d['state']+('/'+'+'.join(d['fault_source']) if d['fault_source'] else ''), round(a['v_out_mv']*a['i_out_ma']/1e6,1), a['i_out_ma'])")
  wait
  row=$(python3 - "$OUT/.run.json" "$c" "$(( $(date +%s) - T0 ))" "$ch1" "$chg" "$P" "$TEMP_MIN" <<'PY'
import json, math, sys
f, c, t, ch1, chg, p, tmin = sys.argv[1:]
d = json.load(open(f)); s = d['steps'][0] if d.get('steps') else None
st, cw, ci = chg.split()
v = float(ch1)
m = lambda k: round(s[k]['mean']) if s else ''
row = [c, t, int(bool(d.get('ok'))), d['last'].get('fault'), m('vin_mv'), m('vout_mv'), m('iout_ma'), m('pout_mw'),
       m('stages'), m('temp_mv'), d['last'].get('temp_mv'), v, round(v * v, 1) if v == v else '', st, cw, ci, d.get('file')]
print(','.join(map(str, row)))
bad = (not d.get('ok')) or st != 'RUNNING' or not (v == v and abs(v - math.sqrt(int(p) / 1000)) <= 0.05 * math.sqrt(int(p) / 1000)) \
      or (s and s['temp_mv']['mean'] < int(tmin))
sys.exit(1 if bad else 0)
PY
)
  rc=$?
  echo "$row" | tee -a $CSV
  [ $rc -eq 0 ] || { echo "STOP at chunk $c"; break; }
done
rm -f $OUT/.run.json

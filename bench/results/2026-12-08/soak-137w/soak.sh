#!/usr/bin/env bash
# 28 V / 5 A EPR soak of the QT Py buck load into the 1 ohm, targeted at the charger's output:
# CHUNKS x 60 s at P_SRC mW (`bu load run --at-source`, load 0.4.0+, efficiency curve in
# load-control's BENCH_1R_100W). 8 minutes by default: the user's 8-in-10-minute duty for the resistor.
# Per chunk: scope CH1 VAVG (on the resistor) and the charger's output read 30 s in.
# Stops on: a load or charger fault, CH1 more than 5 % off the load's own V_out, a chunk's mean
# temp_mv below TEMP_MIN (TR1 NTC, falling = hotter; 741 mV at the end of the 70 W soak), or the
# charger's I_out above IMAX_MA.
set -u
cd "$(dirname "$0")/../../../.."
P_SRC=${P_SRC:-137000}; CHUNKS=${CHUNKS:-8}; TEMP_MIN=${TEMP_MIN:-700}; IMAX_MA=${IMAX_MA:-5000}
OUT=bench/results/2026-12-08/soak-137w; CSV=$OUT/soak_src${P_SRC}mW.csv; bu=tools/bringup/bu
echo "chunk,t_end_s,load_ok,fault,vin_mv,vout_mv,iout_ma,pout_mw,psrc_mw,stages,temp_mv_mean,temp_mv_last,ch1_v,ch1_w,charger_state,charger_vin_mv,charger_iin_ma,charger_vout_mv,charger_iout_ma,charger_w,run_file" > $CSV
T0=$(date +%s)
for c in $(seq 1 $CHUNKS); do
  $bu load run --ballast 1 --stages 3 --at-source --p $P_SRC --seconds 60 --limit-ma 5000 --contract-mv 28000 --vin-min-mv 25000 > $OUT/.run.json 2> $OUT/.run.err &
  sleep 30
  ch1=$($bu scope measure CH1 --items VAVG | python3 -c "import json,sys; print(json.load(sys.stdin)['measurements']['CH1']['VAVG'] or 'nan')")
  chg=$($bu regulator status | python3 -c "import json,sys; d=json.load(sys.stdin); a=d['adc']; print(d['state']+('/'+'+'.join(d['fault_source']) if d['fault_source'] else ''), a['v_in_mv'], a['i_in_ma'], a['v_out_mv'], a['i_out_ma'])")
  wait
  row=$(python3 - "$OUT/.run.json" "$c" "$(( $(date +%s) - T0 ))" "$ch1" "$chg" "$TEMP_MIN" "$IMAX_MA" <<'PY'
import json, sys
f, c, t, ch1, chg, tmin, imax = sys.argv[1:]
d = json.load(open(f)); s = d['steps'][0] if d.get('steps') else None
st, vi, ii, vo, io = chg.split()
v = float(ch1)
m = lambda k: round(s[k]['mean']) if s and k in s else ''
cw = round(int(vo) * int(io) / 1e6, 1)
row = [c, t, int(bool(d.get('ok'))), d['last'].get('fault'), m('vin_mv'), m('vout_mv'), m('iout_ma'), m('pout_mw'),
       m('psrc_mw'), m('stages'), m('temp_mv'), d['last'].get('temp_mv'), v, round(v * v / 1.0155, 1) if v == v else '',
       st, vi, ii, vo, io, cw, d.get('file')]
print(','.join(map(str, row)))
vout = s['vout_mv']['mean'] / 1000 if s else 0
bad = (not d.get('ok')) or st != 'RUNNING' or not (v == v and vout and abs(v - vout) <= 0.05 * vout) \
      or (s and s['temp_mv']['mean'] < int(tmin)) or int(io) > int(imax)
sys.exit(1 if bad else 0)
PY
)
  rc=$?
  [ $rc -eq 0 ] || cat $OUT/.run.json $OUT/.run.err > $OUT/stop_chunk${c}_bu.txt
  echo "$row" | tee -a $CSV
  [ $rc -eq 0 ] || { echo "STOP at chunk $c"; break; }
done
rm -f $OUT/.run.json $OUT/.run.err

#!/usr/bin/env bash
# 137 W (charger output, `--at-source`) at 28 V / 5 A EPR into the QT Py buck + 1 ohm, fan on (GPIO20,
# high while any stage runs). CHUNKS x 8-minute continuous runs, OFF_S off between (the resistor's
# 8-in-10 duty). Per minute: the load's TEL means (NTC temp_mv: falling = hotter) and the charger's
# own readings. Stops on a load or charger fault or a minute's NTC mean under TEMP_MIN.
set -u
cd "$(dirname "$0")/../../../.."
P_SRC=${P_SRC:-137000}; CHUNKS=${CHUNKS:-4}; OFF_S=${OFF_S:-120}; TEMP_MIN=${TEMP_MIN:-550}; RUN_S=480
OUT=bench/results/2026-12-09/soak-fan; CSV=$OUT/minutes.csv; bu=tools/bringup/bu
echo "chunk,minute,t_wall_s,psrc_mw,pout_mw,vin_mv,iout_ma,stages,temp_mv_mean,temp_mv_min,charger_state,charger_vin_mv,charger_iin_ma,charger_vout_mv,charger_iout_ma" > $CSV
T0=$(date +%s)
for c in $(seq 1 $CHUNKS); do
  echo "rest NTC before chunk $c: $($bu load status | python3 -c "import json,sys;print(json.load(sys.stdin)['reply']['temp_mv'])") mV"
  $bu load run --clear --ballast 1 --stages 3 --at-source --p $P_SRC --seconds $RUN_S --limit-ma 5000 --contract-mv 28000 --vin-min-mv 25000 > $OUT/.run.json 2> $OUT/.run.err &
  LP=$!; : > $OUT/.chg
  for m in $(seq 1 8); do
    sleep 55
    $bu regulator status | python3 -c "import json,sys; d=json.load(sys.stdin); a=d['adc']; print(d['state']+('/'+'+'.join(d['fault_source']) if d['fault_source'] else ''), a['v_in_mv'], a['i_in_ma'], a['v_out_mv'], a['i_out_ma'])" >> $OUT/.chg
    kill -0 $LP 2>/dev/null || break
  done
  wait $LP
  python3 - $OUT/.run.json $OUT/.chg $c $(( $(date +%s) - T0 )) $TEMP_MIN $CSV $OUT <<'PY'
import json, sys, shutil
f, chg, c, t, tmin, csv, out = sys.argv[1:]
d = json.load(open(f)); fr = [x for x in json.load(open(d['file'])) if x.get('kind') == 'TEL' and x.get('stages')]
ch = [l.split() for l in open(chg) if l.strip()]
bad = not d.get('ok')
rows = []
for m in range(8):
    s = [x for x in fr if m * 60 <= x['t_s'] < (m + 1) * 60]
    if not s: continue
    mean = lambda k: round(sum(x[k] for x in s) / len(s))
    cs = ch[m] if m < len(ch) else ['', '', '', '', '']
    rows.append([c, m + 1, t, mean('psrc_mw'), mean('pout_mw'), mean('vin_mv'), mean('iout_ma'), max(x['stages'] for x in s),
                 mean('temp_mv'), min(x['temp_mv'] for x in s)] + cs)
    if mean('temp_mv') < int(tmin) or not cs[0].startswith('RUNNING'): bad = True
with open(csv, 'a') as o:
    for r in rows: o.write(','.join(map(str, r)) + '\n')
for r in rows: print('chunk %s min %s: psrc %s W, NTC mean %s mV (min %s), charger %s' % (r[0], r[1], r[3] / 1000, r[8], r[9], r[10]))
shutil.copy(d['file'], f'{out}/chunk{c}_load_run.json')
if bad: print('STOP: load ok=%s fault=%s' % (d.get('ok'), (d.get('fault') or {}).get('fault'))); sys.exit(1)
PY
  [ $? -eq 0 ] || { cat $OUT/.run.json $OUT/.run.err > $OUT/stop_chunk${c}_bu.txt; echo "STOP at chunk $c"; break; }
  [ $c -lt $CHUNKS ] && sleep $OFF_S
done
rm -f $OUT/.run.json $OUT/.run.err $OUT/.chg
echo DONE

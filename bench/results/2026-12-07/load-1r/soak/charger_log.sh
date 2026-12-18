#!/usr/bin/env bash
# Logs the charger's own V/I in and out once per soak chunk, 10 s after each new soak row (the soak
# script reads the charger ~30 s into a chunk; this keeps the two SWD sessions apart).
# The input current sensor is sampled once per period: it reads low in buck-boost (105 % "efficiency").
set -u
cd "$(dirname "$0")/../../../../.."
CSV=bench/results/2026-12-07/load-1r/soak/soak_${P:-70000}mW.csv; OUT=bench/results/2026-12-07/load-1r/soak/charger_${P:-70000}mW.csv
echo "t,mode,v_in_mv,i_in_ma,p_in_w,v_out_mv,i_out_ma,p_out_w,eff_self_pct" > $OUT
n=$(wc -l < $CSV)
while pgrep -f "soak.sh" >/dev/null; do
  m=$(wc -l < $CSV)
  if [ "$m" -gt "$n" ]; then
    n=$m; sleep 10
    tools/bringup/bu regulator status | python3 -c "
import json,sys,datetime; d=json.load(sys.stdin); a=d['adc']; pi=a['v_in_mv']*a['i_in_ma']/1e6; po=a['v_out_mv']*a['i_out_ma']/1e6
print(','.join(map(str,[datetime.datetime.now().strftime('%H:%M:%S'), d['control']['mode'], a['v_in_mv'], a['i_in_ma'], round(pi,1), a['v_out_mv'], a['i_out_ma'], round(po,1), round(100*po/pi,1) if pi else ''])))" | tee -a $OUT
  fi
  sleep 1
done

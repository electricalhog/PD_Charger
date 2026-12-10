#!/usr/bin/env bash
# point.sh LABEL INTERVAL_NS REFRESH_NS P_MW [TB_S]
# Sets the CCM refresh (runtime), runs the load at P_MW on 20 V, single-trigger capture on SW2's fall
# (the refresh), 5 IL ADC reads, the charger's status. Restores interval 5000 / refresh 300 at the end.
set -u
cd /home/daniel/GitHub/PD_Charger
L=$1; IV=$2; RF=$3; P=$4; TB=${5:-2e-6}
bu=tools/bringup/bu; S=/tmp/claude-1000/s/414381395215/scratchpad
$bu mem write regulator_ccm_refresh_interval_ns $IV --type u16 >/dev/null
$bu mem write regulator_ccm_refresh_ns $RF --type u16 >/dev/null
$bu scope timebase --scale $TB --offset 0 >/dev/null
$bu load run --clear --ballast 1 --stages 3 --p $P --seconds 25 --limit-ma 3000 --contract-mv ${CMV:-20000} --vin-min-mv ${VMIN:-14000} > $S/load_$L.json 2>&1 &
LP=$!
sleep 8
$bu scope trigger --source CH3 --slope NEG --level ${TRIG:-10} --sweep SING >/dev/null
timeout 20 $bu scope wait --timeout 5 >/dev/null
F=$(timeout 60 $bu scope capture CH1 CH2 CH3 CH4 --raw | python3 -c "import json,sys;print(json.load(sys.stdin).get('file'))")
cp $F $S/cap_$L.csv
ST=$($bu regulator status | python3 -c "import json,sys;d=json.load(sys.stdin);c=d['control'];a=d['adc'];print(d['state'],'ccm=%s ton=%s rf_iv=%s rf=%s iout=%s vout=%s'%(c['ccm_active'],c['on_time_ns'],c['ccm_refresh_interval_ns'],c['ccm_refresh_ns'],a['i_out_ma'],a['v_out_mv']))")
IL=""
for i in 1 2 3 4 5; do IL="$IL $($bu mem read adc_measurements+24 --type i32 --count 2 | python3 -c "import json,sys;v=json.load(sys.stdin)['values'];print('%d/%d'%(v[0],v[1]&0xffff))")"; done
wait $LP
LD=$(python3 -c "import json;d=json.load(open('$S/load_$L.json'));print('load_ok=%s fault=%s'%(d['ok'],(d.get('fault') or {}).get('fault')))")
$bu mem write regulator_ccm_refresh_interval_ns 5000 --type u16 >/dev/null
$bu mem write regulator_ccm_refresh_ns 300 --type u16 >/dev/null
echo "$L | $ST | il_ma/raw:$IL | $LD | cap_$L.csv"

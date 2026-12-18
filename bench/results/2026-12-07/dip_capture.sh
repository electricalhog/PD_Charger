#!/bin/bash
# Mode 3 V_out dip capture: CH4 (V_out AC) falling through LEVEL triggers; SW1/SW2/IL_MON show what the pulses did.
# usage: dip_capture.sh NAME [TIMEBASE_S] [LEVEL_V] [OFFSET_S]
cd "$(dirname "$0")/../../.."
B=tools/bringup/bu; N=$1; TB=${2:-50e-6}; LV=${3:--0.25}; OF=${4:-150e-6}
D=bench/results/2026-12-07/data
$B scope acquire --type NORM --mdepth AUTO >/dev/null
$B scope chan 1 --on --scale 0.5 --offset -2.5 --coupling DC >/dev/null
$B scope chan 2 --on --scale 10 --offset -10 --coupling DC >/dev/null
$B scope chan 3 --on --scale 10 --offset -10 --coupling DC >/dev/null
$B scope chan 4 --on --scale 0.2 --offset 0 --coupling AC >/dev/null
$B scope timebase --scale $TB --offset $OF >/dev/null
$B scope trigger --source CH4 --slope NEG --level $LV --coupling HFReject --sweep SING >/dev/null
W=$($B scope wait --timeout 20 | python3 -c "import json,sys;d=json.load(sys.stdin);print(d.get('ok'),d.get('state'),d.get('error'))")
echo "wait: $W"
R=$($B scope capture CH1 CH2 CH3 CH4 --raw --threshold CH2=12 --threshold CH3=7)
echo "$R" | python3 -c "
import json,sys,gzip,shutil,os
d=json.load(sys.stdin); f=d.get('file')
if not f: print('capture failed', d.get('error')); sys.exit(1)
dst='$D/dip_$N.csv.gz'
with open(f,'rb') as a, gzip.open(dst,'wb',6) as b: shutil.copyfileobj(a,b)
print(dst, d.get('sample_rate_sa_s'), {c:(v.get('min'),v.get('max')) for c,v in d['channels'].items()})"
S=$($B scope screenshot | python3 -c "import json,sys;print(json.load(sys.stdin).get('file',''))"); [ -n "$S" ] && cp $S $D/dip_$N.png && echo $D/dip_$N.png
$B scope timebase --scale 2e-6 --offset 0 >/dev/null
$B scope trigger --source CH2 --slope POS --level 13.2 --coupling DC --sweep NORM >/dev/null
$B scope run >/dev/null

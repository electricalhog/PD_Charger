#!/bin/bash
# prof_run.sh TAG: PID ISR profile at 15 V no load (20 s), then 15 V / 8 W (at source, 20 s).
set -u
cd "$(git rev-parse --show-toplevel)"
B=tools/bringup/bu; O=bench/results/2026-12-12; P=bench/results/2026-12-11/vbus-log/pid_prof.py; TAG=$1
$B sink rd both --wait 1 >/dev/null
$B sink req 15000 3000 --until contract --timeout 10 >/dev/null || { echo "no contract"; exit 1; }
$B sink tcpp 1c --wait 1 >/dev/null
sleep 2; python3 $P --reset >/dev/null; sleep 20
python3 $P > $O/prof_${TAG}_noload.txt
python3 $P --reset >/dev/null
$B load run --clear --ballast 1 --stages 3 --at-source --p 8000 --seconds 20 --limit-ma 2500 --contract-mv 15000 --vin-min-mv 13000 > $O/prof_${TAG}_load.json 2>&1
python3 $P > $O/prof_${TAG}_8w.txt
$B sink req 5000 3000 --until contract --timeout 8 >/dev/null; $B sink rd off --wait 1 >/dev/null
for f in noload 8w; do echo "== $TAG $f"; head -1 $O/prof_${TAG}_$f.txt; done
python3 -c "import json;d=json.load(open('$O/prof_${TAG}_load.json'));print('load',d['last']['state'],d['last']['fault'])"
$B regulator status | python3 -c "import json,sys;d=json.load(sys.stdin);print('charger',d['state'],d['fault_source'])"

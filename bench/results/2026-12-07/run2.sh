#!/bin/bash
# Second pass on image a31c62c9 (mode 3 over-voltage skip): SR re-run (the first had stale symbols), PPS steps with
# the error trigger, load-switch pulses in mode 0, soaks.
cd "$(dirname "$0")/../../.."
C=bench/results/2026-12-07/campaign.py
STEPS=5000:21000,21000:5000,5000:12000,12000:5000,12000:15000,15000:12000,9000:20000,20000:9000
python3 $C sr 5000,12000,21000
for m in 0 3; do python3 $C steps $m $STEPS; done
python3 $C loadstep 0 5000,12000,21000 10
python3 $C soak 0 21000 20
python3 $C soak 3 21000 20
python3 $C soak 3 12000 15
echo CAMPAIGN2 DONE $(date +%T)

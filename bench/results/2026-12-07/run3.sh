#!/bin/bash
# Third pass on the image with the mode 3 backstop >= tracker fix: mode 3 steady (dips), load-switch pulses, PPS steps,
# soaks.
cd "$(dirname "$0")/../../.."
C=bench/results/2026-12-07/campaign.py
STEPS=5000:21000,21000:5000,5000:12000,12000:5000,12000:15000,15000:12000,9000:20000,20000:9000
python3 $C steady 3 10000,12000,15000,18000,21000
python3 $C loadstep 3 5000,12000,21000 10
python3 $C steps 3 $STEPS
python3 $C soak 3 21000 15
python3 $C soak 3 12000 15
echo CAMPAIGN3 DONE $(date +%T)

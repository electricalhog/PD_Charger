#!/bin/bash
# Campaign order 2026-12-07; each phase logs to its jsonl, a phase abort (fault) moves on to the next.
cd "$(dirname "$0")/../../.."
C=bench/results/2026-12-07/campaign.py
V=5000,6000,8000,10000,12000,15000,18000,21000
STEPS=5000:21000,21000:5000,5000:12000,12000:5000,12000:15000,15000:12000,9000:20000,20000:9000
for m in 0 3; do python3 $C steady $m $V; done
for m in 0 3; do python3 $C steps $m $STEPS; done
for m in 0 3; do python3 $C loadstep $m 5000,12000,21000 10; done
python3 $C sr 5000,12000,21000
python3 $C soak 3 21000 25
python3 $C soak 0 21000 15
python3 $C soak 3 12000 25
echo CAMPAIGN DONE $(date +%T)

#!/usr/bin/env bash
# The user's resistor duty: 8 minutes on, 2 off, twice (2026-12-08). Each on-period is soak.sh.
cd "$(dirname "$0")"
for r in a b; do
  ./soak.sh; rc=$?
  mv soak_src${P_SRC:-137000}mW.csv duty_${r}.csv
  for f in stop_chunk*_bu.txt; do [ -f "$f" ] && mv "$f" "duty_${r}_$f"; done
  [ "$(wc -l < duty_${r}.csv)" -lt 9 ] && { echo "duty $r stopped early"; exit 1; }
  [ $r = a ] && { echo "off 120 s"; sleep 120; }
done

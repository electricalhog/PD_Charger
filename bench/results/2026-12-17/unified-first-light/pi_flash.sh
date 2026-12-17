#!/usr/bin/env bash
# Build and flash this checkout's HEAD on the bench Pi (2026-12-17).
#
#     bench/results/2026-12-17/unified-first-light/pi_flash.sh
#
# Pushes HEAD to the Pi's repo as refs/heads/uc-incoming (the Pi has the branch checked out, so a
# push to it is refused), fast-forwards the Pi's checkout, builds the EprPps preset, points
# bringup.local.toml's comment at the commit (bu ELF must match the flash) and flashes.
# Needs a `benchpi` git remote (benchpi:GitHub/PD_Charger) and ssh access.
set -euo pipefail
git push -q -f benchpi HEAD:refs/heads/uc-incoming
ssh benchpi 'set -e; cd GitHub/PD_Charger
  git merge -q --ff-only uc-incoming
  rev=$(git rev-parse --short HEAD)
  (cd STM32CubeIDE/final && cmake --build build/EprPps 2>&1 | grep -E "error|warning:|FLASH")
  sed -i "s|^elf_cmake = .*|elf_cmake = \"build/EprPps/final.elf\"   # $rev (claude/resonant-switching), flashed $(date +%F)|" \
    tools/bringup/bringup.local.toml
  tools/bringup/bu flash | grep -E "\"ok\"|verified|error"
  echo "flashed $rev"'

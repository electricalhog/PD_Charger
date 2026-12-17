#!/usr/bin/env bash
# Build and flash this checkout's HEAD on the bench Pi (2026-12-17).
#
#     bench/results/2026-12-17/unified-first-light/pi_flash.sh [BUILD_DIR] [-- CMAKE_ARGS...]
#     bench/results/2026-12-17/unified-first-light/pi_flash.sh EprPpsL1u -- -DINDUCTOR_NH=1000 -DIL_REF_DRIVE=ON
#
# Pushes HEAD to the Pi's repo as refs/heads/uc-incoming (the Pi may have the branch checked out, so a
# push to it is refused), checks out claude/resonant-switching there and fast-forwards it, configures
# STM32CubeIDE/final/build/BUILD_DIR from the EprPps preset plus CMAKE_ARGS if it does not exist yet
# (default EprPps), builds, points bringup.local.toml at that ELF (bu ELF must match the flash) and flashes.
# Needs a `benchpi` git remote (benchpi:GitHub/PD_Charger) and ssh access.
set -euo pipefail
build=${1:-EprPps}
shift || true
[ "${1:-}" = "--" ] && shift
cfg="$*"
git push -q -f benchpi HEAD:refs/heads/uc-incoming
ssh benchpi "set -e; cd GitHub/PD_Charger
  git checkout -q claude/resonant-switching
  git merge -q --ff-only uc-incoming
  rev=\$(git rev-parse --short HEAD)
  cd STM32CubeIDE/final
  [ -d build/$build ] || cmake --preset EprPps -B build/$build $cfg >/dev/null
  cmake --build build/$build 2>&1 | grep -E 'error|warning:|FLASH'
  cd ../..
  sed -i \"s|^elf_cmake = .*|elf_cmake = \\\"build/$build/final.elf\\\"   # \$rev (claude/resonant-switching) $cfg, flashed \$(date +%F)|\" \
    tools/bringup/bringup.local.toml
  tools/bringup/bu flash | grep -E '\"ok\"|verified|error'
  echo \"flashed \$rev build/$build\""

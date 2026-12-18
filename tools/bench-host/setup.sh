#!/usr/bin/env bash
# Provision a Raspberry Pi (3B or newer, Raspberry Pi OS Lite 64-bit) as the PD_Charger bench host.
# Run from the repo checkout on the Pi, as the normal user (it sudo's where needed):
#
#   tools/bench-host/setup.sh                  # base: packages, udev, zram, uv, bu, tailscale, bringup-mcp
#   tools/bench-host/setup.sh --scope-link     # + DS1054Z on eth0, 192.168.50.1/24 (Pi uplink on Wi-Fi)
#   tools/bench-host/setup.sh --with-rust      # + rustup, thumbv6m/thumbv7em, probe-rs (bench/ firmware)
#   tools/bench-host/setup.sh --with-claude    # + Claude Code CLI (native installer)
#
# Idempotent: re-running skips what is done. Nothing here touches the boards; every step is host-side.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SCOPE_LINK=0 WITH_RUST=0 WITH_CLAUDE=0
for a in "$@"; do
  case "$a" in
    --scope-link) SCOPE_LINK=1 ;;
    --with-rust) WITH_RUST=1 ;;
    --with-claude) WITH_CLAUDE=1 ;;
    -h|--help) sed -n 2,10p "$0"; exit 0 ;;
    *) echo "unknown option: $a" >&2; exit 2 ;;
  esac
done

say() { printf '\n== %s\n' "$*"; }
[[ $EUID -ne 0 ]] || { echo "run as your normal user, not root" >&2; exit 1; }
[[ "$(uname -m)" == aarch64 ]] || echo "warning: $(uname -m), not aarch64 (32-bit OS? use Raspberry Pi OS Lite 64-bit)" >&2

say "apt packages"
sudo apt-get update -qq
sudo apt-get install -y --no-install-recommends \
  git curl ca-certificates usbutils python3 \
  openocd gdb-multiarch cmake ninja-build \
  gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi libstdc++-arm-none-eabi-newlib \
  sigrok-cli udisks2 tmux locales

say "locale en_US.UTF-8 (ssh from the laptop forwards LANG/LC_*; Lite ships only en_GB)"
if ! locale -a 2>/dev/null | grep -qi '^en_US\.utf-\?8$'; then
  sudo sed -i 's/^# *en_US.UTF-8 UTF-8/en_US.UTF-8 UTF-8/' /etc/locale.gen
  sudo locale-gen
fi

say "udev rules + groups (ST-LINK, VCPs, Rigol USB, RP2040 BOOTSEL)"
sudo install -m 644 "$REPO/tools/bringup/udev/99-bringup.rules" /etc/udev/rules.d/99-bringup.rules
sudo udevadm control --reload && sudo udevadm trigger
sudo usermod -aG plugdev,dialout "$USER"

say "polkit: let plugdev mount the RPI-RP2 drive over ssh (bu load flash uses udisksctl)"
sudo install -d -m 755 /etc/polkit-1/rules.d
sudo tee /etc/polkit-1/rules.d/50-bringup-udisks.rules >/dev/null <<'EOF'
// bu load flash: udisksctl mount of the QT Py's RPI-RP2 drive from a headless (ssh) session.
polkit.addRule(function (action, subject) {
  if ((action.id == "org.freedesktop.udisks2.filesystem-mount" ||
       action.id == "org.freedesktop.udisks2.filesystem-mount-other-seat") &&
      subject.isInGroup("plugdev")) {
    return polkit.Result.YES;
  }
});
EOF

say "swap: zram instead of a swapfile on the SD card"
if /usr/sbin/swapon --show=NAME --noheadings | grep -q '^/dev/zram'; then
  # Raspberry Pi OS 2026-10 (trixie) already sets up zram swap (905M on a Pi 3B, seen 2026-11-29).
  echo "zram swap already active: $(/usr/sbin/swapon --show=NAME,SIZE --noheadings | grep zram)"
else
  sudo apt-get install -y --no-install-recommends zram-tools
  if systemctl list-unit-files dphys-swapfile.service >/dev/null 2>&1; then
    sudo systemctl disable --now dphys-swapfile.service 2>/dev/null || true
  fi
  sudo sed -i -e 's/^#\?ALGO=.*/ALGO=zstd/' -e 's/^#\?PERCENT=.*/PERCENT=75/' /etc/default/zramswap
  sudo systemctl restart zramswap.service
fi

say "Wi-Fi power save off (stops ssh/MCP stalls)"
if command -v nmcli >/dev/null; then
  while IFS=: read -r name type; do
    [[ "$type" == 802-11-wireless ]] && sudo nmcli connection modify "$name" 802-11-wireless.powersave 2 || true
  done < <(nmcli -t -f NAME,TYPE connection show --active)
fi

if (( SCOPE_LINK )); then
  say "eth0 point-to-point link to the scope: Pi 192.168.50.1, scope 192.168.50.2"
  if ip route show default | grep -q 'dev eth0'; then
    echo "eth0 carries the default route: bring the Pi up on Wi-Fi first, then re-run with --scope-link" >&2
    exit 1
  fi
  if ! nmcli -t -f NAME connection show | grep -qx scope-link; then
    sudo nmcli connection add type ethernet ifname eth0 con-name scope-link \
      ipv4.method manual ipv4.addresses 192.168.50.1/24 ipv4.never-default yes ipv6.method disabled
  fi
  sudo nmcli connection up scope-link || echo "scope-link not up yet (cable/scope off?); it comes up on link"
fi

say "uv"
export PATH="$HOME/.local/bin:$PATH"
command -v uv >/dev/null || curl -LsSf https://astral.sh/uv/install.sh | sh

say "bu (tools/bringup) and its Pi config"
if [[ ! -e "$REPO/tools/bringup/bringup.local.toml" ]]; then
  cp "$REPO/tools/bringup/bringup.local.toml.pi.example" "$REPO/tools/bringup/bringup.local.toml"
  echo "wrote tools/bringup/bringup.local.toml from the Pi example: fill in the two ST-LINK serials"
else
  grep -q '^backend *= *"openocd"' "$REPO/tools/bringup/bringup.local.toml" ||
    echo "note: existing bringup.local.toml has no [probe] backend = \"openocd\"; see bringup.local.toml.pi.example"
fi
(cd "$REPO/tools/bringup" && uv sync --quiet)

if (( WITH_RUST )); then
  say "Rust + bench/ firmware targets + probe-rs"
  command -v rustup >/dev/null || curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal
  # shellcheck disable=SC1091
  source "$HOME/.cargo/env"
  rustup target add thumbv7em-none-eabihf thumbv6m-none-eabi
  command -v probe-rs >/dev/null || curl --proto '=https' --tlsv1.2 -LsSf \
    https://github.com/probe-rs/probe-rs/releases/latest/download/probe-rs-tools-installer.sh | sh
fi

say "tailscale"
command -v tailscale >/dev/null || curl -fsSL https://tailscale.com/install.sh | sh
if ! tailscale status >/dev/null 2>&1; then
  sudo tailscale up --ssh     # prints a login URL; Tailscale SSH = no key setup for the desktop app's SSH session
fi
sudo tailscale set --operator="$USER"   # lets this user run `tailscale serve` without sudo
TS_NAME="$(tailscale status --json | python3 -c 'import json,sys; print(json.load(sys.stdin)["Self"]["DNSName"].rstrip("."))')"
echo "tailnet name: $TS_NAME"

say "bringup-mcp (tailnet-only, behind tailscale serve)"
MCP="$REPO/tools/bringup-mcp"
PORT=40050
if [[ ! -e "$MCP/bringup-mcp.toml" ]]; then
  python3 - "$MCP" "$REPO" "$TS_NAME" "$PORT" <<'EOF'
import re, sys
from pathlib import Path
mcp, repo, name, port = sys.argv[1:]
s = (Path(mcp) / "bringup-mcp.example.toml").read_text()
s = re.sub(r'(?m)^root\s*=.*$', f'root = "{repo}"', s)
s = re.sub(r'(?m)^allowed_hosts\s*=.*$',
           f'allowed_hosts = ["{name}:{port}", "127.0.0.1:{port}", "localhost:{port}"]', s)
(Path(mcp) / "bringup-mcp.toml").write_text(s)
EOF
  echo "wrote tools/bringup-mcp/bringup-mcp.toml (root=$REPO, host=$TS_NAME:$PORT)"
fi
(cd "$MCP" && uv sync --quiet && uv run bringup-mcp check >/dev/null && echo "bringup-mcp check: ok")

mkdir -p "$HOME/.config/systemd/user"
sed -e "s|@MCP@|$MCP|g" -e "s|@HOME@|$HOME|g" "$REPO/tools/bench-host/bringup-mcp.service" \
  > "$HOME/.config/systemd/user/bringup-mcp.service"
sudo loginctl enable-linger "$USER"     # user services run without anyone logged in
systemctl --user daemon-reload
systemctl --user enable --now bringup-mcp.service
tailscale serve --bg --https="$PORT" "http://127.0.0.1:$PORT"

if (( WITH_CLAUDE )); then
  say "Claude Code"
  command -v claude >/dev/null || curl -fsSL https://claude.ai/install.sh | bash
fi

say "done"
cat <<EOF
Next (by hand, on this Pi):
  1. Log out and back in (or reboot) so the plugdev/dialout groups apply.
  2. Fill the ST-LINK serials in tools/bringup/bringup.local.toml:  tools/bringup/bu probe list
  3. tools/bringup/bu doctor                      # cubemx/stm32_programmer show "skipped" on ARM; that is expected
  4. Set the bench state yourself before any agent can actuate:
       (cd tools/bringup-mcp && uv run bringup-mcp bench absent --note "nucleo only")
  5. Agent side:  claude mcp add --transport http pd-bu https://$TS_NAME:$PORT/mcp
EOF

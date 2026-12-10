# Raspberry Pi bench host

A Raspberry Pi 3B (or newer) at the bench takes over what the laptop does today: it runs `bu`
(scope, ST-LINKs, sink, QT Py load, logic analyzer) and `bringup-mcp`, headless, reachable over
Tailscale. The laptop is then only needed for CubeMX regeneration.

Written 2026-11-29. The repo side (OpenOCD backend, doctor, this kit) passes the offline tests
on x86. Nothing here has run on a Pi or against the boards through OpenOCD yet: the checklist
at the end does that.

## What runs where

| Job | Pi | Why |
|---|---|---|
| build (cmake + arm-none-eabi-gcc) | yes | Debian's toolchain; slower than the laptop |
| flash, reset, `mem`, `regulator`, `profile` | yes, via **OpenOCD** | `STM32_Programmer_CLI` is x86-64 only |
| `bu probe list` | yes, from sysfs | no vendor tool needed |
| scope | yes, **LAN** (`tcp://192.168.50.2:5555`) | the DS1054Z on the Pi's own Ethernet port, off the shared USB bus |
| sink / bench VCPs, QT Py load, Twonkie, `la` | yes, USB | through a powered hub |
| G431 sink and QT Py firmware (`bench/`) | yes with `--with-rust` (probe-rs) | |
| **CubeMX generate** | **no** | x86-64 only: regenerate on the laptop, commit, `git pull` on the Pi |

`bu doctor` on the Pi reports `cubemx` and `stm32_programmer` as `skipped`, which is expected.
It also adds a `pi_power` check (from `vcgencmd get_throttled`) that fails while the Pi is
under-voltage.

## Hardware

- Raspberry Pi OS **Lite 64-bit**, a good SD card (or USB SSD boot), the 2.5 A official supply.
- **Powered USB 2.0 hub** for the two Nucleos, QT Py and Twonkie. The Pi 3B supplies ~1.2 A
  total on its ports, and all four ports share one USB 2.0 bus with Ethernet.
- Scope: Ethernet cable from the DS1054Z straight to the Pi. On the scope, Utility > IO > LAN:
  DHCP off, IP `192.168.50.2`, mask `255.255.255.0`. The Pi uses Wi-Fi for the home network.
- Logic analyzer (fx2lafw): `bu la` defaults to 4 MHz. Check for dropped samples on the shared
  bus before trusting higher rates.

## Setup

On the Pi, after first boot (enable SSH and Wi-Fi in Raspberry Pi Imager, or cloud-init
`user-data` / `network-config` on the boot partition). Raspberry Pi OS Lite has no git:

```bash
sudo apt-get update && sudo apt-get install -y git
```

```bash
git clone https://github.com/electricalhog/PD_Charger ~/GitHub/PD_Charger
```

```bash
cd ~/GitHub/PD_Charger && git checkout claude/regulator-epr-pps
```

```bash
tools/bench-host/setup.sh --scope-link --with-rust --with-claude
```

The script installs packages, the udev rules and the plugdev/dialout groups, a polkit rule so
`bu load flash` can mount the RPI-RP2 drive over ssh, zram swap in place of the SD swapfile,
turns Wi-Fi power save off, `uv`, `bu`, Tailscale (`tailscale up --ssh` prints a login URL),
and `bringup-mcp` as a systemd user service behind `tailscale serve` on port 40050. It writes
`tools/bringup/bringup.local.toml` from
[`bringup.local.toml.pi.example`](../bringup/bringup.local.toml.pi.example) and
`tools/bringup-mcp/bringup-mcp.toml` with this Pi's tailnet name, unless those files already exist.

Then, by hand:

1. Log out and back in so the groups apply.
2. `tools/bringup/bu probe list`, then put the G474 and G431 serials into `bringup.local.toml`
   (`[probe] serial`, `[sink] stlink_serial`).
3. `tools/bringup/bu doctor`.
4. Set the bench state on the Pi yourself. The MCP server refuses every actuate call until you do:
   `cd tools/bringup-mcp && uv run bringup-mcp bench absent --note "nucleo only"`.

## Using it

- **Claude Code on the Pi.** In the desktop app, open an SSH session to the Pi's tailnet name
  (Tailscale SSH needs no keys). Or run `claude` on the Pi and turn on Remote Control to drive
  it from the phone or claude.ai. Either way Claude works next to the hardware with the repo's
  `hw-bringup` skill.
- **Run `claude` inside tmux** (`tmux new -As claude`). A plain ssh session takes Claude down
  with it when the link drops (laptop changes network, sleeps), and Remote Control goes with it.
  Reattach with `tmux attach -t claude`; after a lost session, `claude --continue` in the repo
  reopens the last conversation.
- **MCP from another tailnet machine:**
  `claude mcp add --transport http pd-bu https://<pi>.<tailnet>.ts.net:40050/mcp`.
- **Anthropic-hosted cloud sessions** can't reach the tailnet unless the server is made public
  (Tailscale Funnel). Don't do that: this server can flash boards and drive the regulator.

The bench rules don't change: anything that touches the LiPo pack still waits for Dan's go for
that run. Use `bringup-mcp bench attached --tokens` whenever the power stage is connected.

## Bench checklist (first time on the Pi, Nucleo only, no power stage)

1. `bu doctor`: `host` says aarch64, `openocd` is 0.12 or newer, `pi_power` ok, scope IDN answers.
2. `bu probe list` shows both ST-LINK serials.
3. `bu mem read uwTick` twice: the values move, so the core keeps running under the OpenOCD attach.
4. `bu flash` and `bu probe reset` on the G474, with the `bringup.local.toml` ELF = the flashed build.
5. `bu profile` (FreeRTOS build): functions resolve, same picture as on the laptop.
6. MCP: `probe_pc_sample {samples: 5}` returns PCs from DWT_PCSR (LR isn't available on OpenOCD).
7. A regulator mailbox command (`bu regulator ...`) on a bare Nucleo returns ok. With OpenOCD,
   mailbox writes are not read back.
8. `bu scope capture` over the Ethernet link, and time it against the laptop.
9. `bu build` time on the Pi. If it's too slow, build on the laptop and copy the ELF.

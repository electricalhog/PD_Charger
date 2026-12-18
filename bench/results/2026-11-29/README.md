# Bench 2026-11-29: first control from the Raspberry Pi bench host

Everything below ran on **benchpi** (Raspberry Pi 3 Model B Rev 1.2, Raspberry Pi OS 2026-10-06 Lite 64-bit) over
SSH, with `bu` on the OpenOCD backend (`tools/bench-host/`). The laptop was only the SSH client.

Setup as 2026-11-22: `build/Battery` on the G474, 25.3 Ω on VBUS, V_in 24.6 V. Scope CH1 IL_MON (AD8410A), CH2 SW1,
CH3 SW2, CH4 V_out ahead of the VBUS FETs (TP2). The G431 is on VBUS too. Scope on the Pi's USB (`resource = "usb"`;
eth0 not cabled), both Nucleos on the Pi's USB.

## Host checks

- Pi power: `vcgencmd get_throttled` 0x0 after the supply change. The first boot showed 0x50005 (under-voltage)
  with nothing on USB.
- `bu doctor` (`doctor_pi.json`): all pass except `rust` (cargo not installed / not on PATH; only needed for `bench/`
  firmware). CubeMX and CubeProgrammer show `skipped` on aarch64 as designed. Scope IDN DS1104Z fw 00.04.04.SP3.
- `bu probe list` from sysfs: G474 002F00343234510836303532, G431 001E002E3532510831333430.
- OpenOCD on the Pi: 0.12.0+dev-snapshot 2026-02-16. ST-LINK-V3 runs as `swd (dapdirect)` at 1000 kHz. It warns
  that `gdb_port` / `tcl_port` / `telnet_port` are deprecated (still accepted).
- **Flash = ELF:** `bu mem read 0x08000000 --size 78568` (1.6 s) compared byte for byte with `objcopy -O binary` of the
  laptop's `build/Battery/final.elf` (sha1 16faa358…, built 11-22 21:51). `verify_image` can't be used without halting:
  it runs a CRC algorithm on the target, and OpenOCD refused ("not halted").
- **Core keeps running under the OpenOCD attach:** `uwTick` 191522 → 193543 over two reads ~2 s apart.
- `bu regulator status` at idle (`regulator_status_idle.json`): IDLE, no fault, VS_GOOD 1, IS_GOOD 1. G474 uptime 195 s
  with the Pi up 2 min (the Nucleo is powered from the Pi's USB; a Pi reboot likely resets it, inferred).

## 5 V run (`run_5V.json`, `run_5V_log.json`)

`bu battery run --ceiling-mv 5000 --ilim-ma 2000 --seconds 5`, defaults (`regulator_pcmc_ccm` 0, `regulator_ccm_enable` 1),
no memory writes. Ran to the end, stopped, IDLE, no fault. Six samples: RUNNING, BUCK, ccm 0, lim 0, switch 1,
V_out 5122–5225 mV, V_in 24.65–24.69 V, **I_out 7–8 mA, I_in 6 mA**, IS raw 9–12.

| 5 V into 25.3 Ω | V_out | I_out (ID_MON) | I_in (IS_MON) |
|---|---|---|---|
| 11-22, 3V3 fixed (`run3v3_5V.json`) | 5018 | 195 mA | 55 mA |
| today | 5174 (tail mean 5184) | 7 | 6 |

**Cause (Dan): the current meter in series with the load had slipped off, so VBUS never left the board.** The run was
a no-load run. 6 mA at 24.6 V is ~0.15 W of switching loss.

Scope `measure` 2.5 s after launch (`scope_measure_5V_2p5s.json`): CH2 (SW1) VMAX 35.6 V at 200 kHz, so it was switching.
CH4 (TP2) VAVG 2.71 V / VMAX 3.6 V against the firmware's ~5.2 V: see the loaded run below (measure timing).
The `measure` call took ~3 s, so the screenshot (`scope_after_5V_run.png`) landed after the run ended and shows
nothing. Next time: a longer run, or screenshot before measure.

## 5 V run, meter re-seated (`run_5V_loaded.json`, `run_5V_loaded_log.json`)

Same command with `--seconds 10`. Ran to the end, stopped, IDLE, no fault. 14 samples: all RUNNING, BUCK, ccm 0,
lim 0. V_out 4812–5139 mV, I_out 196–202 mA, I_in 62 mA.

| 5 V into 25.3 Ω | V_out | I_out (ID_MON) | I_in (IS_MON) | IS raw |
|---|---|---|---|---|
| 11-22, 3V3 fixed (`run3v3_5V.json`) | 5018 | 195 mA | 55 mA | 75 |
| 11-22, regression (`pcmc/regress_dcm_5V.json`) | 4980 | 196 | 59 | 76 |
| today, from the Pi (tail mean) | 4974 | 198 | 62 | 78 |

V_out/25.3 Ω = 197 mA. P_out/P_in = 0.985/1.53 W = 0.64 (0.74 on 11-22; I_in 62 vs 55 mA, not looked into).

Scope (`scope_5V_loaded_running.png`, taken 2–5.5 s after launch, i.e. during the run): SW1 200 kHz DCM pulses to
about V_in with ringing after turn-off, SW2 steps to the output level and rings, CH4 (TP2) about half a division above
its 0 V marker at 10 V/div, i.e. ~5 V, as the firmware says.

**Scope timing over USB from the Pi:** `measure` of 4 channels × 4 items took 9.4 s; screenshot 3.5 s. So the CH4
`measure` values (VAVG 0.28 V) and a CH4 screen capture (done 17.6 s after launch) came after the run ended and are
not run data (capture not kept). The first run's CH4 2.71 V is most likely the same: read as the output decayed after
the stop (inferred from the timing, not checked). Next time: ask for only the items needed, or use `scope capture`
with the scope triggered during the run.

## Flash and reset from the Pi

Same `build/Battery/final.elf` (sha1 16faa358…, already verified on the board), so no HRTIM / gate-drive change.
The Battery build does not start the regulator at boot (`main.c`: the `DEFAULT_TASK_TEST_VOLTAGE_MV` start is skipped
when `BATTERY_LOAD`), so a reset leaves the switches off.

| Step | Result |
|---|---|
| `bu flash` (OpenOCD `program … verify reset`) | ok, `verified: true`, 3.6 s wall. Uptime 613 s → 2.2 s; IDLE, no fault, VS_GOOD/IS_GOOD 1 |
| `bu probe reset` | ok, 1.0 s wall. Uptime 11.1 s → 2.2 s; IDLE, no fault |
| after reset | `uwTick` 3285 → 4299 across two reads; flash read back over SWD = ELF byte for byte |

## Claude Code on the Pi

Installed by `setup.sh --with-claude` (2.1.332); Dan signed in afterwards. A headless `claude -p` one-word reply
took 10.7 s with a peak RSS of 234 MB (905 MB total, 670 MB available at idle). OpenSSH on the Pi is
key-only (`sshd -T`: password and keyboard-interactive off; the account password is locked). Over the tailnet name,
port 22 is Tailscale SSH (`RunSSH` true), which the tailnet policy holds in "check" mode: a new connection waits for a
browser approval, so unattended ssh over the tailnet hangs. `benchpi.local` (LAN, OpenSSH) works without it.
Kept on (Dan): Claude runs on the Pi itself, so only interactive ssh crosses the tailnet.

## What this shows

The Pi controls the bench end to end: probe listing, flash read-back, live memory reads, regulator status, a powered
run with keepalive and stop, and scope control over USB. The loaded 5 V run matches 11-22 within a few mA.
Flash and reset from the Pi work too. Still to check: `bu profile`, the MCP `probe_pc_sample`, the scope over Ethernet, and the build time on the Pi.

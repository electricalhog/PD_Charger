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
CH4 (TP2) VAVG 2.71 V / VMAX 3.6 V against the firmware's ~5.2 V: **not explained** (10 V/div, AUTO trigger; open).
The `measure` call took ~3 s, so the screenshot (`scope_after_5V_run.png`) landed after the run ended and shows
nothing. Next time: a longer run, or screenshot before measure.

## What this shows

The Pi controls the bench end to end: probe listing, flash read-back, live memory reads, regulator status, a powered
run with keepalive and stop, and scope control over USB. Still to check: a loaded run (meter re-seated), `bu flash`,
`bu probe reset`, `bu profile`, the MCP `probe_pc_sample`, the scope over Ethernet, and the build time on the Pi.

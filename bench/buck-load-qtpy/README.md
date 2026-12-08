# buck-load-qtpy: the 20 V buck as a power-target load (QT Py RP2040)

This firmware turns the buck converter into a power-target load, commanded from the laptop over
the QT Py's USB console (`cmd ...` at 20 Hz; `bu load run`). The I2C link to the PD sink was
dropped on 2026-10-06: this QT Py's STEMMA pads cannot drive the bus.

- Frames are defined in [`../load-link`](../load-link); the control law is in
  [`../load-control`](../load-control). Both are unit-tested on the host:
  `cargo test --target x86_64-unknown-linux-gnu` in each directory.
- Status: the `power-stage` build runs on the bench (2026-10-07): 0.5, 2 and 3 W into the
  11 Ω ballast at a 15 V contract, and a 0.5 → 2 → 3 W staircase under an EPR contract
  (`../results/2026-10-07`); 25 W into the 10 Ω for 6 s at 28 V after the wire repair
  (`../results/2026-10-19`). The buck needs 12–15 V on VIN for its gate drive.
- **0.3.0 (2026-12-07, built and host-tested, not yet flashed):** a second ballast, 1 Ω / 100 W,
  chosen per run (`ballast=`), and phases 1+3 for currents above 4.5 A in the `multi-phase`
  build (`stages=`). See "Ballasts" and "Phase stages".

## Pins and gating

`src/board.rs` maps the QT Py to the buck. The pin numbers come from the QT Py port of the buck
firmware (`_20v_Buck_Converter`, branch `electronic_load`); the QT Py is wired straight to the
buck's controller footprint.

- **Every build drives every gate pin from its first instruction:** DISABLE high, PWM low, fan
  off. The TI drivers enable themselves when DISABLE floats, so leaving the pins alone is not
  safe (`board.rs` explains the reset hazard).
- **The default build never releases them.** It runs the ADC telemetry and the USB console,
  and reports `state=no_power_stage`.
- **`--features power-stage` switches phase 2** (PWM GPIO6, DISABLE GPIO3) at 438.6 kHz, the
  port's frequency. That's the phase the port ran below 5 A. Phases 1 and 3 stay parked.
- **`--features multi-phase` (implies `power-stage`) also switches phases 1+3** (PWM GPIO4,
  DISABLE GPIO5, wired together since 2026-10-06), when the host allows `stages=2` or `3`.
  Their slice runs half a period behind phase 2's.
- **A driver is enabled only after its new compare is in force.** The RP2040's compare
  register takes effect at the next counter wrap; a driver enabled before it would run up to
  one period at the parked compare of 0, low side on, which takes the inductor to about
  −V_out · 2.3 µs / 1 µH (−18 A from 8 V). Up to 0.2.0 this could happen when the load
  re-armed with +OUT charged.

## Control

The control law runs every 1 ms:

1. Allowed power = min(host target, the ballast's limit, 0.8 · V_in · `limit_ma`, the
   current the allowed stages carry · R).
2. V\* = √(P · R), slewed at +5 V/s and −2 V/s.
3. Duty = V\*/V_in plus an integral trim on the V_out error, at most 90 %. The PWM compare
   is dithered between neighbouring counts (one count is 1/285 of the period).

The −2 V/s step-down is far slower than the R × 8.4 mF discharge (84 ms at 10 Ω, 8.4 ms at
1 Ω), so the synchronous buck never pushes energy back into VBUS.

## Ballasts

The host names the resistor in every command (`ballast=10` or `ballast=1`, ohms; missing is
10). The load takes it when it arms; a different value while running disarms it for one
period, then it re-arms with the new limits. `TEL` reports `ballast=` and both power figures:
`pout_mw` = V_out²/R and `pvi_mw` = V_out · I_out.

| | 10 Ω / 10 W (`Params::BENCH_10R_10W`) | 1 Ω / 100 W (`Params::BENCH_1R_100W`) |
|---|---|---|
| Power cap | 7 W (8.37 V, 0.84 A) | 70 W (8.37 V, 8.4 A) |
| Over-voltage trip | 9.87 V | 9.07 V (82 W) |
| Over-current trip | 1.5 A | 10 A, and the active stage's trip |
| Stage cap | none in practice (0.84 A) | 20 W on phase 2 alone, 70 W with the pair |

- **A wrong choice costs power, not hardware.** The 10 Ω preset on the 1 Ω trips over-current
  at 1.5 A (2.3 W). The 1 Ω preset on the 10 Ω faults `ballast_mismatch` within 50 ms (its
  over-voltage trip would be 8.2 W into 10 Ω anyway).
- **`ballast_mismatch`:** once V_out ≥ 1 V and V_out / R ≥ 1 A, the measured current must be
  within a factor 2 of V_out / R. It also catches an open lead or a bad current sense.
- **The 10 Ω's parameters assume 10 Ω;** the bench ballast is 11 Ω. So
  its `pout_mw` is for 10 Ω, the power into the 11 Ω is 10/11 of it, and the 7 W cap is about
  6.4 W real. `pvi_mw` shows the difference.
- **The 1 Ω's figures include its leads.** +OUT is measured at the buck, so 30 mΩ of wiring
  puts 3 % of `pout_mw` in the leads. Compare `pvi_mw`.
- **100 W power resistors of this kind are rated on a heat sink.** 70 W is the same 70 %
  derating as the 10 Ω's 7 W. `Params::BENCH_10R_OVERLOAD_25W` (25 W into the 10 Ω for a few
  seconds, 2026-10-19) is still defined but unused.

## Phase stages

The buck's own firmware ran phase 2 below 5 A, phases 1+3 from 5 to 10 A and all three above
(`_20v_Buck_Converter.c`, `write_pwm`). Here, on the current the setpoint implies
(V\*/R), with hysteresis (`Stages::BUCK` in `../load-control`):

| Stage | Phases | Up at | Down at | Power cap at 1 Ω | Over-current trip |
|---|---|---|---|---|---|
| 1 | 2 | (start) | — | 20.25 W (4.5 A) | 6 A |
| 2 | 1+3 | 4.5 A | 3.5 A | 81 W (9 A) | 11 A |
| 3 | all | 9 A | 8 A | 182 W (13.5 A) | 15 A |

`stages=N` in the command caps the stage count (missing is 1). The `power-stage` build
switches stage 1 only, whatever the host asks. The current sense is the total output current:
all three inductors meet at one node ahead of the 500 µΩ shunt R6 (the buck repo's
`20v_Buck_Converter.sch`, net PRE_SHUNT).

## Limits on the bench

- **VIN.**
  - It needs 12–15 V to switch: the gate rail comes from VIN through IC8 (L6983).
  - The VIN tap saturates at about 37.6 V (4095 counts at 108.9 counts/V; the port's
    118.5 counts/V called that 34.6 V). At 36 and 48 V
    contracts the load cannot see VIN, its input-current estimate uses the clipped value, and
    the RP2040's ADC pins sit above 3.3 V.
- **Ratings.** IC8 is a 38 V part. The load is kept on VBUS at 36 and 48 V by decision (risk
  accepted 2026-10-11); it saw about 42.5 V and 47 V on 2026-10-12.
- **Parallel load.** Since 2026-10-15 a fixed 25 Ω sits on VBUS beside the load (see
  `../README.md`). This firmware knows nothing of it.

Faults latch with all DISABLE lines high:

| Fault | Trigger |
|---|---|
| watchdog | no command for 250 ms |
| vin_sag | V_in below the host's `vin_min_mv` for more than 5 ms |
| vbus_lost | V_in below 4 V |
| input_over_current | estimated I_in more than 15 % over `limit_ma` for more than 20 ms |
| output_over_current | I_out above the ballast's or the active stage's trip (tables above) |
| output_over_voltage | V_out above the ballast's trip (tables above) |
| ballast_mismatch | I_out not within a factor 2 of V_out / R for 50 ms (see "Ballasts") |

A command with `clear=1` and `arm=0` releases a latched fault (`bu load run --clear`).

```sh
tools/bringup/bu load run --p 500,2000,3000 --seconds 4 --limit-ma 3000 --vin-min-mv 11500
```

holds each target for 4 s without disarming in between, then disarms; the `TEL` frames land in
`bringup_out/`. `--limit-ma` is the contract current the load stays under (0.8 · V · I); the
source's PDOs are 3 A since 2026-10-15.

With the 1 Ω (the buck alone on VBUS since 2026-12-07):

```sh
tools/bringup/bu load run --ballast 1 --stages 2 --p 10000,20000,30000 --seconds 4 \
    --limit-ma 3000 --contract-mv 28000 --vin-min-mv 25000
```

`--stages 2` needs the `multi-phase` build. `bu load run` reads `version` first and refuses
firmware without ballast selection, or with fewer stages than asked. If a fixed resistor is
back on VBUS beside the load, `--parallel-ohm R` takes its V/R off `--limit-ma`.

**What the source allows.** The 28 V EPR PDO is 5 A since 2026-12-07 (`pd_bench_config.h`,
`PD_EPR_28V_CURRENT_MA`); every other PDO is 3 A. The load takes at most 0.8 · V · I: 50 W at a
21 V PPS contract, and at 28 V / 5 A its own 70 W cap for the 1 Ω (run 2026-12-07: 70.1 W at
the resistor, 81 W from the charger; `../results/2026-12-07/load-1r/`). At 28 V pass
`--limit-ma 5000` (and enter EPR with `bu sink epr 140`, then `bu sink req 28000 5000`).

**Never arm with nothing on +OUT.** With no resistor the 8.4 mF bank has no discharge path,
so stepping the setpoint down (or disarming at a lower target) makes the synchronous buck run
backwards into VBUS; the −2 V/s slew assumes the ballast's R·C discharge. The 1 Ω preset
faults `ballast_mismatch` at 1 V; the 10 Ω preset has no such check below 1 A.

## Flash

```sh
tools/bringup/bu load flash                  # from the repo root; add --power-stage when approved
tools/bringup/bu load flash --multi-phase    # phases 1+3 too (implies --power-stage)
```

`[load].toolchain = "stable"` in `tools/bringup/bringup.local.toml` builds with that toolchain
instead of the `rust-toolchain.toml` pin (on the bench Pi, stable 1.100.1 builds it; the pinned
1.99.0 is not installed there).

It builds the firmware, sends `bootsel` on the QT Py's USB console, writes the UF2 to the RPI-RP2
drive, and waits for the console to come back.
- The firmware refuses BOOTSEL unless the higher buck tap reads < 4.5 V and the lower < 0.3 V,
  so VBUS must be off and +OUT discharged.
- The pico-sdk port firmware takes the 1200-baud touch instead.
- Without the console, hold BOOT and tap RESET.

`elf2uf2-rs` rejects ELFs from Rust 1.99's linker (OS/ABI = GNU); `bu load flash` writes the UF2
itself.

## Calibration constants

All of these are in `board.rs`. The QT Py port's values (118.5 counts/V for both taps, 36.5
counts/A) read low; they were recalibrated on 2026-12-07 at a 20 V contract with the 1 Ω
(`../results/2026-12-07/load-1r/`):

| | Port | Now | Reference |
|---|---|---|---|
| VIN tap | 118.5 counts/V | 108.9 | the charger's V_out (read 1.0886 low) |
| +OUT tap | 118.5 counts/V | 111.2 | scope CH1 on the resistor's terminals (1.056–1.075 low) |
| Current | 36.5 counts/A | 26.2 | CH1 / 1.00 Ω with phase 2 alone (read 0.718 low) |

- The 3.3k/330 dividers give 11.0 nominal (124 counts/V).
- +OUT is calibrated to the resistor's voltage at 4–6 A, so it includes the lead drop at those
  currents and reads slightly high at light load.
- **The current sense gain depends on the phases.** With phases 1+3 it reads 0.49 of the real
  current at the port's scale, 0.68 at 26.2, against 1.00 with phase 2. Cause unknown: the
  schematic has one shunt (R6) after all three inductors. `ballast_mismatch` (0.5–2×) still
  passes in stage 2, and the over-current trips act late there by the same factor.
- 1 Ω tolerance unknown (not measured); the current calibration assumes 1.00 Ω.
- The zero is measured at run time while the drivers are disabled; about 20 counts on the
  bench. The current sense is coarse below 1 A.

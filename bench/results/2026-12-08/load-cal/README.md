# Load recalibration at 28 V / 5 A (2026-12-08)

Charger image 9dd2790b (e001f5e), mode 0, BUCK_BOOST at 28 V from 24.5 V; sink in EPR at 28 V / 5 A.
Buck load 0.3.1 `multi-phase` (1 Ω cap 140 W, per-stage current scale 26.2 / 16.8 / 16.8 counts/A).
`cal.sh`: one 20 s `bu load run --ballast 1` per step, scope CH1 VAVG (on the resistor's terminals)
and the charger's output read 12 s in. `calibration.csv`: the first six rows are the 3 A-limited run; the rest are after the charger and load
changes below.

| Step | Stage | +OUT tap (111.2) | CH1 | I read / (CH1 / 1 Ω) |
|---|---|---|---|---|
| 8 W | 1 | 2.829 V | 2.645 V | 1.019 |
| 15 W | 1 | 3.873 V | 3.705 V | 0.999 |
| 20 W | 1 | 4.479 V | 4.334 V | 0.975 |
| 30 W | 2 | 5.472 V | 5.425 V | 0.934 |
| 50 W | 2 | 7.074 V | 6.997 V | 0.919 |
| 70 W | 2 | 8.370 V | 8.276 V | 0.917 |

New constants (`buck-load-qtpy/src/board.rs`):
- +OUT: V = (raw − 24.4) / 109.1, the least-squares line (within 0.07 V). With a fixed 1 Ω the lead
  drop is proportional to V, so it is part of the gain.
- Current, stage 2: 15.5 counts/A (16.8 × 0.92). Stage 1 stays 26.2. Stage 3 not reached: 15.5,
  provisional.
- VIN: not changed. It read 27.73–27.76 V throughout; the charger's own V_out read 27.84–28.27 V.

**The 85 W step stopped at about 75 W** (`85000mW_vin_sag_load_run.json`): the load faulted
`vin_sag` (VIN under 25 V for 5 ms) at 8.0 A, still in stage 2. The charger did not fault and the PD
link stayed up. Its fixed-contract current limit is `CCM_ILIM_MA_DEFAULT` 3000 mA
(`regulator_config.h`, "the PDO current"), whatever the contract offers: 75 W at the resistor is about
3.1 A from the charger, so the charger folded V_out back to hold 3 A. The 70 W soak on 2026-12-07 ran
at 2.86–2.92 A, just under it.

## After the charger's limit followed the PDO

The charger (built from e001f5e + this change, sha1 46cfc10c) now sets the fixed-contract current
limit to the contracted PDO's current (5 A at 28 V EPR; `pd_vbus.c` `fixed_ilim`, at most
`PD_FIXED_ILIM_MAX_MA` 5000), and its SW_OCP latch sits at ID_MON's full scale (5305 mA) instead of
5000 mA (user's call: "5 A, raise the latch").

- **70 W** again: 8.19 A read (stage 2, 15.5), 8.35 V on CH1; the user's ammeter, now in the resistor
  loop, read 8.28 A.
- **85 W, first try** (`85000mW_stage3_oc_load_run.json`): `output_over_current` at the stage 2 → 3
  hand-over (9 V). The new `trip` console command showed stage 2 at 133–138 counts for 8.8–9.0 A
  (15.3 counts/A) and stage 3's first two periods at 212–218 counts for 9.3 A: stage 3's gain is about
  23 counts/A, so 15.5 read 14 A (the trip). Not a current spike.
- **Stage 3 at 23.0 counts/A**, steady 20 s steps:

| Step | Load I | CH1 | Ammeter (user) | CH1 / ammeter | At the resistor (V·I) | From the charger | Load eff. |
|---|---|---|---|---|---|---|---|
| 85 W | 9.15 A | 9.213 V | 9.07 A | 1.0158 Ω | 83.6 W | 100.9 W (3.61 A) | 83 % |
| 95 W | 9.89 A | 9.721 V | 9.57 A | 1.0158 Ω | 93.0 W | 112.5 W (4.00 A) | 83 % |
| 105 W | 10.65 A | 10.194 V | 10.04 A | 1.0153 Ω | 102.3 W | 123.0 W (4.35 A) | 83 % |
| 112 W | 11.14 A | 10.505 V | 10.35 A | 1.0150 Ω | 108.7 W | 130.3 W (4.61 A) | 83 % |

  The 112 W step is the load's contract cap (eta 0.8 · 27.8 V · 5 A). No load fault, no charger fault.
  The +OUT tap (109.1, zero 24.4) read 1.001–1.005 of CH1.
- Constants after this: current 26.2 / 15.3 / 24.0 counts/A for stages 1 / 2 / 3 (stage 3 is not
  proportional: 1.009–1.076 at 23.0 over 9–10.4 A). The hot resistor is 1.0155 Ω; `pout_mw` assumes
  1.000 Ω and reads about 1.5 % high.

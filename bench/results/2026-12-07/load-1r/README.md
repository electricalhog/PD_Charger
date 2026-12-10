# 1 Ω / 100 W ballast, first runs (2026-12-07)

Buck load firmware 0.3.0, `multi-phase` build, 20 V fixed contract (3 A). The 25.3 Ω on VBUS
removed: the buck is the only VBUS load. 1 Ω on +OUT, scope CH1 on its terminals (10x, DC,
20 MHz limit, ground through the other probes' clips).

- `*_load_run.json`: `bu load run` output (per-step stats and every TEL frame), old scales.
  192651: 5/10/15 W, stage 1. 192719 and 193132: 15/25/35 W, stages 2. 1932xx/1933xx:
  single steps for the scope and charger readings.
- `calibration.csv`: the reference points behind the 2026-12-07 constants in
  `../../../buck-load-qtpy/src/board.rs` (VIN 108.9, +OUT 111.2 counts/V, 26.2 counts/A).

| Step (old scale) | Stage | Real at resistor | Charger out | Efficiency (leads as loss) |
|---|---|---|---|---|
| 15 W | 1 | 4.09 V, 16.7 W | 20.1 W | 83 % |
| 25 W | 2 | 5.37 V, 28.9 W | 34.8 W | 83 % |
| 35 W | 2 | 6.32 V, 40.0 W | 46.2 W | 87 % |

The current sense read 0.72 of the real current on phase 2 and 0.49 on phases 1+3.

**After the recalibration** (194302/194311/194320, same firmware with the new constants):

| Target | Stage | Load V_out | Scope CH1 | Load I_out | Real I (CH1 / 1 Ω) | Charger out | Efficiency |
|---|---|---|---|---|---|---|---|
| 15 W | 1 | 3.876 V | 3.840 V | 3.85 A | 3.84 A | 17.7 W | 83 % |
| 25 W | 2 | 4.998 V | 5.041 V | 3.41 A | 5.04 A | 30.3 W | 84 % |
| 35 W | 2 | 5.915 V | 5.922 V | 4.02 A | 5.92 A | 40.7 W | 86 % |

V_out within 1 % of the scope; current right on phase 2, 0.68 of real on phases 1+3.

**Higher power** (200238-200400): 20 V contract to 45 W, then EPR 28 V / 3 A (`epr 84`,
`req 28000 3000`) to 65 W, stage 2 throughout, 8 s per step, no faults.

| Target | Contract | Scope CH1 → P | Load I_out | I_out / real | Charger out | Efficiency | temp_mv |
|---|---|---|---|---|---|---|---|
| 40 W | 20 V | 6.319 V → 39.9 W | 4.29 A | 0.68 | 46.2 W | 86 % | 1660 |
| 45 W | 20 V | 6.696 V → 44.8 W | 4.58 A | 0.68 | 51.4 W | 87 % | 1645 |
| 50 W | 28 V | 7.069 V → 50.0 W | 4.04 A | 0.57 | 60.0 W | 83 % | 1630 |
| 55 W | 28 V | 7.419 V → 55.0 W | 4.22 A | 0.57 | 64.9 W | 85 % | 1612 |
| 60 W | 28 V | 7.749 V → 60.0 W | 4.46 A | 0.57 | 70.6 W | 85 % | 1585 |
| 65 W | 28 V | 8.043 V → 64.7 W | 4.64 A | 0.58 | 75.9 W | 85 % | 1572 |

The stage 2 current reading falls to 0.57 of real at 28 V (0.68 at 20 V), nearer the 0.5
`ballast_mismatch` limit. 65 W is the ceiling at this contract (0.8 · 27.8 V · 3 A = 66.7 W).

**28 V / 5 A** (2009xx, 201003): charger firmware with `PD_EPR_28V_CURRENT_MA` 5000 (other
PDOs still 3 A), EPR entered with `epr 140`, `req 28000 5000`, load `--limit-ma 5000`.

| Target | Scope CH1 → P | Load I_out (/ real) | Charger out | Efficiency |
|---|---|---|---|---|
| 65 W | (off screen) | 4.63 A | 77.0 W | ≈ 84 % |
| 70 W | 8.372 V → 70.1 W | 4.84 A (0.58) | 81.0 W | 86.5 % |
| 75 W | held at the 70 W cap (load pout 70.1 W) | 4.85 A | 81.8 W | |

70 W is the load's cap for the 1 Ω (`Params::BENCH_1R_100W`), not the source's: 28 V × 5 A
allows 112 W by the load's 0.8 · V · I rule.

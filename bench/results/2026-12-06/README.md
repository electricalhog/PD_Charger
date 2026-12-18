# Bench 2026-12-06: mode 3 SW_OVP and HW_FLT1 at 21 V, root causes and fixes; PPS sweep 21 -> 5 V

EprPps, 25.3 Ω, V_in 24.5 V, sink at PPS 21 V unless noted. Mode 3 is set in RAM (`regulator_pcmc_ccm` 3); the boot
default stays mode 0. Firmware: the uncommitted mode 3 rework of 2026-12-05 plus the fixes below (final image
`8bb63052`).

## Symptoms

- SW_OVP at V_out 23.2 V (on-time ~4.4 µs, command ~280 mA), three times, on mode 0 <-> mode 3 switches at 21 V.
  The scope (CH4, HF-reject trigger) confirmed it was real: a 1.6 V dip, then ~22.9 V (`m3_ovp_scope.csv.gz`, `.png`).
- HW_FLT1 (VS_GOOD low for > 0.75 µs, the fault inputs' filter) twice, both with forced-CCM operation.

## Instrument: the hand-over ring

`regulator_hx[64][9]`: per PID cycle, after step 6's writes, the path that wrote the edges (DCM / duty law / mode 3),
TA CMP4/CMP2, TC CMP2/CMP3, TA RSTx1R, DAC3 reset/step, command and CCM current, ADC trigger, Timer B CPT1, output
enables. Freezes on any `enter_fault`; `regulator_hx_freeze_after` N freezes N cycles after peak mode starts. Off at
boot (it costs 1.6 µs of PID ISR): write `regulator_hx_frozen` 0 to arm. Decoder: `hx_decode.py`.

## Causes, in the order the ring showed them

| # | Ring / trace | Cause | Fix |
|---|---|---|---|
| 1 | backstop 4.25 -> 4.56 µs one capture at a time, all hits | a pulse the CMP2 backstop ended was taken for COMP1's on-time, so the next backstop sat 1/8 past it (the committed tracker did the same at ~1/32) | `pcmc_de_measure`: a backstop-ended capture leaves the on-time and tracker alone and opens the backstop one margin; `pcmc_de_cap_ticks` bounds it by the command (L1 from 0 A to 1.25 x threshold + 0.4 A) |
| 2 | Q2 on to the period end (TC CMP3 parked) at 0.83 A, V_out 21.1 -> 19.2 V | that long on-time classed the period CCM: Q2 synchronous into a DCM load, current negative | the edges use min(on-time, backstop) |
| 3 | on-time 3.97 -> 4.56 µs while the command fell 870 -> 444 mA, V_out 22.4 V | COMP1's ramp aligned to the last pulse carries ~0.8 of its width into the next (positive feedback in CCM) | ramp aligned to the 1/4 tracker of COMP1 pulses, as on 2026-11-22 (T·V_out/V_in tried first: 0.38 µs long in CCM, 1.2 A high, OVER_BAND) |
| 4 | shape CCM <-> DCM every cycle, then HW_FLT1 | the volt-second test alone keeps a forced-CCM state (Q2's negative current lengthens the pulse) and sits on the boundary | CCM shape also needs the average current over half the ripple, ±15 % (`PCMC_DE_CCM_HYST_PCT`); Q2's DCM window ends inside the period |
| 5 | mode 3 entered from the duty law's CCM with a long-gone DCM on-time | `pcmc_de_dcm_ton_ns` kept while the duty law ran CCM | zeroed then; the entry seeds from the duty law's on-time |

## After (image `8bb63052`, f07538f8 for the sweep)

- 21 V switches, each with a 4 s trace: DCM -> 3 20.89–21.11 V, CCM -> 3 20.85–21.09 V, 3 -> 0 20.65–21.25 V. Before:
  SW_OVP. Backstop hits 0–1 per 180 k captures (before: 23 % with the first cap, 0.3 % on 12-05).
- Mode 3 entered from forced CCM held 16 s (the HW_FLT1 reproducer, 2 s before the fix): DCM, no fault.
- PPS sweep 21 -> 5 V in mode 3 (`sweep/` with gzipped raw CSVs, `sweep.svg`; one status read and one raw 4-channel capture per step):
  DCM throughout, no fault, sink Hard Resets unchanged. Tail refresh at 2.75–3.18 µs from 15 V down; at 18 and 21 V
  there is no room (refresh at the period start). Skipping never ran (command never on its floor at this load).
- PID ISR, 12 V: mode 0 30.2 µs mean (43 max), mode 3 40.6 µs (53.6 max). 2 µs above 2026-12-05 (38.5 / 51.9) and the
  max still overruns 50 µs on full-recompute cycles; not from the added arithmetic (gating the cap changed nothing).

Open: the ISR budget (CCM SRAM placement); modes 1/2 (`peak_mode_tracked_cycle`) still let backstop hits move their
tracker (~1/32 per capture); the 2026-12-05 run's "3.3 V" step was outside the 5–21 V PPS range.

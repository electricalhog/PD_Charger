# Bench 2026-12-03: mode 3 refresh in the DCM tail, light-load skipping, and the PID ISR budget

EprPps, 25.3 Ω load, sink at PPS 12 V. Scope: CH1 IL_MON, CH2 SW1, CH3 SW2, CH4 V_out (TP2).

## What changed (mode 3 only; the boot default stays mode 0)

- **Q4's refresh in the DCM tail** (`regulator_pcmc_de_tail_enable`, `pcmc_de_tail_refresh_ns`):
  - Mode 3 refreshes every second period. Until now the refresh sat at the period start, so that period's pulse
    fell inside the AD8410A's 1–1.7 µs hold-off and ran blind on the tracked on-time.
  - In DCM the refresh now goes into the last period's idle tail. It starts 150 ns after L1's current is back at
    0 (the peak is m1 × the tracked on-time, so COMP1's overshoot is included). It ends 1.7 µs
    (`regulator_pcmc_de_holdoff_ns`) before the next Q1 turn-on.
  - COMP1 then ends every pulse, behind Q1's own blanking.
  - Where the tail is too short it stays at the period start: heavier DCM, CCM, and 400 kHz.
  - The ADC scan is placed clear of the refresh.
- **Light-load skipping** (`regulator_pcmc_de_skip_enable`):
  - On the floor, mode 3 skips whole PID cycles while V_out is over v_cmd + 60 mV, and resumes under 20 mV.
  - While skipping, Q1 and Q2's diode window are parked. Q2's and Q4's bootstrap refreshes keep running.
  - The LIGHT_LOAD and floor exits to the duty law are off while it is enabled.

## Result: the tail placed itself, then the PID ISR overran

- At 12 V the refresh started 3134–3159 ns into the period, as computed.
- The PID ISR then ran past its 50 µs period:
  - ICSR showed TIM7 always active and pending again; uwTick froze.
  - The PD stack got no CPU, and the sink sent Hard Resets.
  - Disabling the HRTIM outputs over SWD (ODISR) brought the firmware back. SW_UVP followed (my output cut) and
    was cleared once.
- The user watched the scope during the run and saw the tail-refresh waveforms as designed. My own raw capture
  (`20261203-221022_scope_*`) landed after a re-attach in mode 0, so the repo has no capture of it.

## PID ISR budget (temporary DWT markers per step, mean)

| | mode 0 | mode 3 (old) | mode 3 + tail |
|---|---|---|---|
| whole ISR | 33.4 µs | 49.8 µs | 52.1 µs |
| `pcmc_ccm_step` | – | 12.6 µs | 15.0 µs |
| step 5b (CCM in/out) | 6.6 µs | 8.9 µs | 8.9 µs |
| step 1 (ADC) | 6.3 µs | 5.8 µs | 5.9 µs |

- Inside `pcmc_ccm_step`, each part costs 2–3.6 µs: capture, timing and writes, command prep, `pcmc_ccm_command`,
  and the tail.
- The core runs at 170.2 MHz (DWT against uwTick). The flash cache and prefetch are on.
- With the ISR in `.RamFunc`, the totals were 29.5, 45.2 and 47.7 µs: about 10 %, so the cost is not cache
  misses.
- **Mode 3 leaves the PD stack almost no CPU, even without tonight's change.** In each mode 3 window, sink Hard
  Resets, re-attaches and two `pd_wd` reboots followed within seconds. The reboots were
  `SRC_READY_WITHOUT_SOURCE_CAPS` after `HARDRESET_RX`, the watchdog's first catch outside a test. This is a
  likely cause of mode 3's Hard Resets (2026-11-30).

## Next

- Cut mode 3's ISR time to about 35 µs before re-testing. Candidates:
  - run the slow-changing parts (thresholds, I_fl, refresh placement, CCM kind and config checks) every N cycles;
  - the `.RamFunc` placement.
- Then scope the tail refresh against IL_MON, and sweep PPS 12 → 5 V through the skipping region.

End state: `f9a2d34c` (committed HEAD) flashed and verified, IDLE; sink Rd off, target 5 V; scope as found.

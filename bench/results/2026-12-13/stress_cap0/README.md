# 2026-12-13: 12 V input stress, AWD reject cap 0 (12vin-awdcap0-boost-release-ovp)

Firmware 1aef33c, EprPps preset built on the Pi (`AWD_MAX_REJECTS_PER_TICK 0`, ADC slow means every 4th
PID tick).  Same bench as 2026-12-12 12vin-awdcap2-boost-release-ovp (which ran the skim1 build, cap 2): 12 V supply, QT Py load,
G431 sink logging VBUS at 8.16 kSa/s.

    python3 bench/results/2026-12-12/stress/stress.py --max-w 85 --no-soak --out bench/results/2026-12-13/stress_cap0/12vin-awdcap0-boost-release-ovp

Before the run: after the flash the charger latched SW_UVP 136 ms after boot, with the sink stalled
(VBUS 3.25 V, tcpp_ok 0, 42541 Hard Resets since the 12vin-awdcap2-boost-release-ovp stop).  Sink MCU reset over its ST-Link, then one
clear-fault: RUNNING at 5.00 V, sink 5 V contract.

![staircase](12vin-awdcap0-boost-release-ovp/staircase.svg)

**Stopped at the end of the 20 V contract again: the release from 58 W in boost overshot VBUS 19.23 -> 21.98 V
in one ring sample (< 123 us) and the charger latched SW_OVP.**  The 28 V AVS steps did not run.  The script
then died on a KeyError (`hard_resets` missing from a sink status reply) after parking the sink.

| contract | step | cap 2 p-p (12vin-awdcap2-boost-release-ovp) | cap 0 p-p (12vin-awdcap0-boost-release-ovp) | cap 0 mode |
|---|---|---|---|---|
| 9 V PPS | 3 / 6 / 9 W | 282 / 91 / 100 mV | 299 / 100 / 100 mV | buck CCM (5/6, 6/6, 6/6) |
| 15 V | 10 / 20 / 30 / 40 W | 116 / 108 / 125 / 133 mV | 100 / 125 / 116 / 116 mV | buck-boost CCM |
| 20 V | 15 / 30 / 45 / 60 W | 125 / 150 / 150 / 166 mV | **598** / 158 / 166 / 158 mV | boost, **DCM at 15 W (CCM 0/6)**, then CCM |

20 V release, sink ring (`vbus_FIX_20000.u16`, both runs):

| | level before | peak (1 sample) | next samples |
|---|---|---|---|
| 12vin-awdcap2-boost-release-ovp, cap 2 | 19.28 V | 22.35 V | 21.30, 20.72, 20.18, 19.66 ... discharging to 10.9 V over 30 samples |
| 12vin-awdcap0-boost-release-ovp, cap 0 | 19.23 V | 21.98 V | 21.55, 20.93, 20.40, 19.88 ... discharging to 11.1 V over 30 samples |

- Cap 0 lowered this peak by 0.37 V, not enough: both are over SW_OVP (+10 %, 22.0 V for a 20 V contract;
  the charger's own frozen ADC snapshot at the trip reads V_out 22.007 V).
- Charger ADC at the trip (frozen at the fault): V_in 10.99 V, I_in 0.66 A, V_out 22.01 V, I_out 2.90 A.
  I_in had already fallen from 5.1 A while I_out still read the loaded 2.9 A (I_out is the 4-tick slow
  mean, 200 us; whether it lags the release is not measured here).
- 20 V / 15 W ran boost DCM here (598 mV p-p, 19.05-20.03 V); 12vin-awdcap2-boost-release-ovp held CCM 6/6 at the same step (125 mV).
  Not investigated.
- Raw ring captures (`*.u16`, `*.idx.csv`, `*.openocd.log`) stay on the bench Pi.

State left: charger FAULT SW_OVP (not cleared), sink parked (no contract, VBUS 3.25 V).

## 12vin-ovcut-2sample-false-cuts: b161d2e (CCM OV cut) + start settle window, 12 V input, `--max-w 85 --no-soak`

Firmware b161d2e plus the uncommitted-at-the-time start UVP settle window (`SOFT_START_SETTLE_MS` 20,
`SOFT_START_SETTLE_PCT` 90). Without the settle window every attach from 11.8 V in latched SW_UVP (43 of 43):
V_out was 2.47 V at the end of the 5 ms ramp, still rising ~1.25 V/ms. With it, starts reached 90 % 5-32
ticks after the ramp and none faulted.

- PPS 9 V 3/6/9 W: buck CCM 6/6, 91-291 mV p-p, no cuts.
- FIX 15 V, buck-boost CCM: the OV cut **false-triggered** on VD_MON switching noise: 12 cuts,
  `ccm_ov_cut_mv` 15919 on the last one while the sink ring peaked at 14.7-14.94 V. Each cut dropped the stage
  to DCM: ~-0.5 V dips at 10 W, and at 20 W VBUS 14.60 -> 11.62 V in ~1.5 ms with a >10 ms recovery; the load
  faulted `vin_sag` (< 85 %, 12.75 V) and the run stopped. Runs 3 and 4 had no dips at this step.
- The 20 V release peak (what the cut is for) was not reached. `ccm_exit_reason` read LIGHT_LOAD after the
  run (overwritten after the cut).
- Next: compare the cut against the trimmed-mean V_out instead of single VD_MON samples.

State left: charger IDLE, no fault; sink parked.

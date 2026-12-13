# 2026-12-13: 12 V input stress, AWD reject cap 0 (run4_12vin)

Firmware 1aef33c, EprPps preset built on the Pi (`AWD_MAX_REJECTS_PER_TICK 0`, ADC slow means every 4th
PID tick).  Same bench as 2026-12-12 run3_12vin (which ran the skim1 build, cap 2): 12 V supply, QT Py load,
G431 sink logging VBUS at 8.16 kSa/s.

    python3 bench/results/2026-12-12/stress/stress.py --max-w 85 --no-soak --out bench/results/2026-12-13/stress_cap0/run4_12vin

Before the run: after the flash the charger latched SW_UVP 136 ms after boot, with the sink stalled
(VBUS 3.25 V, tcpp_ok 0, 42541 Hard Resets since the run3 stop).  Sink MCU reset over its ST-Link, then one
clear-fault: RUNNING at 5.00 V, sink 5 V contract.

![staircase](run4_12vin/staircase.svg)

**Stopped at the end of the 20 V contract again: the release from 58 W in boost overshot VBUS 19.23 -> 21.98 V
in one ring sample (< 123 us) and the charger latched SW_OVP.**  The 28 V AVS steps did not run.  The script
then died on a KeyError (`hard_resets` missing from a sink status reply) after parking the sink.

| contract | step | run3 (cap 2) p-p | run4 (cap 0) p-p | run4 mode |
|---|---|---|---|---|
| 9 V PPS | 3 / 6 / 9 W | 282 / 91 / 100 mV | 299 / 100 / 100 mV | buck CCM (5/6, 6/6, 6/6) |
| 15 V | 10 / 20 / 30 / 40 W | 116 / 108 / 125 / 133 mV | 100 / 125 / 116 / 116 mV | buck-boost CCM |
| 20 V | 15 / 30 / 45 / 60 W | 125 / 150 / 150 / 166 mV | **598** / 158 / 166 / 158 mV | boost, **DCM at 15 W (CCM 0/6)**, then CCM |

20 V release, sink ring (`vbus_FIX_20000.u16`, both runs):

| | level before | peak (1 sample) | next samples |
|---|---|---|---|
| run3, cap 2 | 19.28 V | 22.35 V | 21.30, 20.72, 20.18, 19.66 ... discharging to 10.9 V over 30 samples |
| run4, cap 0 | 19.23 V | 21.98 V | 21.55, 20.93, 20.40, 19.88 ... discharging to 11.1 V over 30 samples |

- Cap 0 lowered this peak by 0.37 V, not enough: both are over SW_OVP (+10 %, 22.0 V for a 20 V contract;
  the charger's own frozen ADC snapshot at the trip reads V_out 22.007 V).
- Charger ADC at the trip (frozen at the fault): V_in 10.99 V, I_in 0.66 A, V_out 22.01 V, I_out 2.90 A.
  I_in had already fallen from 5.1 A while I_out still read the loaded 2.9 A (I_out is the 4-tick slow
  mean, 200 us; whether it lags the release is not measured here).
- 20 V / 15 W ran boost DCM here (598 mV p-p, 19.05-20.03 V); run3 held CCM 6/6 at the same step (125 mV).
  Not investigated.
- Raw ring captures (`*.u16`, `*.idx.csv`, `*.openocd.log`) stay on the bench Pi.

State left: charger FAULT SW_OVP (not cleared), sink parked (no contract, VBUS 3.25 V).

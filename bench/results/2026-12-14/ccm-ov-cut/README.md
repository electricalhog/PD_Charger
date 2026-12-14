# 2026-12-14: CCM over-voltage cut on a trimmed mean, 12 V input

Firmware: b161d2e (CCM OV cut) + ea32076 (start UVP settle window) + the cut on the trimmed mean of the
newest `CCM_OV_CUT_SAMPLES` = 6 VD_MON samples (highest and lowest dropped) instead of 2 consecutive samples
over the line.  Same bench as 2026-12-13 (`stress_cap0/12vin-ovcut-2sample-false-cuts`): 12 V supply, QT Py load.

    python3 bench/results/2026-12-12/stress/stress.py --max-w 85 --no-soak --out bench/results/2026-12-14/ccm-ov-cut/12vin-trimmed-mean-n6-85w

## 12vin-trimmed-mean-n6-85w-stale-load-fault (aborted)

Stopped after the 9 V steps on a load `vin_sag` frame at t = 0.002 s, before any step ran (load VIN 8.97 V,
steps 3/6/9 W all normal, min 8.71 V).  Most likely the load's latch from the 2026-12-13 15 V collapse.  Charger
IDLE, no fault, 0 cuts.  Load status read fault none afterwards; rerun below.

## 12vin-trimmed-mean-n6-85w

![staircase](12vin-trimmed-mean-n6-85w/staircase.svg)

Full staircase, **no stop**: 9 V 3-9 W, 15 V 10-40 W, 20 V 15-60 W, 28 V AVS 20-80 W.  Charger IDLE, no fault
after; PD watchdog reboots 4 -> 4.

- 15 V buck-boost CCM: 6/6 at every step, 100-125 mV p-p (2-sample cut: 125 mV at 10 W with -0.5 V dips,
  then 2558 mV and a load `vin_sag` at 20 W).  No false cuts.
- 20 V / 15 W held boost CCM 6/6 (125 mV); 12vin-awdcap0-boost-release-ovp ran it DCM (598 mV).
- 28 V / 20 W ran boost DCM (ccm 0/6, 133 mV); 40-80 W CCM, 158-216 mV.

Load releases, sink ring (8.2 kSa/s per channel, one sample ~123 us):

| contract | released from | before | peak (1 sample) | next samples |
|---|---|---|---|---|
| 15 V | 40 W | 14.39 V | 15.76 V | 15.75, 15.62, 15.52, 15.42 |
| 20 V | 58 W | 19.25 V | **21.42 V** | 21.21, 21.01, 20.84, 20.64 |
| 28 V | 81 W | ~27.0 V | 28.04 V | no overshoot visible over the unloaded 27.8-28.0 V |

- 20 V release: 21.42 V vs 22.35 V (AWD cap 2) and 21.98 V (cap 0) with no cut; SW_OVP (22.0 V) not reached,
  0.58 V margin.  The estimate in `regulator_config.h` was ~21.5 V.
- Charger after the run: `ccm_ov_cuts` 4, last `ccm_ov_cut_mv` 28854 (line 28.84 V), `ccm_exit_reason`
  OV_CUT.  Which releases the other 3 were is not recorded (the counter is cumulative since start).
- Start settle: `start_settle_ticks` 5, `start_settle_late` 4; no SW_UVP.
- Raw ring captures (`*.u16`, `*.idx.csv`, `*.openocd.log`) stay on the bench Pi.

State left: charger IDLE, no fault; sink parked.

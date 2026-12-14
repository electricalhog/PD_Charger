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

## 24vin-trimmed-mean-n6-140w (stopped at 28 V / 60 W)

Same firmware, input back at 24.5 V (live ADC2 VS_MON 1450 counts; `bu regulator status` reads a stale
V_in while IDLE).  `stress.py --no-soak` (to 140 W).

- 9-20 V (buck): no cuts, 116-125 mV p-p in CCM, 249-532 mV in DCM; 20 V to 60 W clean.
- **28 V AVS, buck-boost CCM: false cuts.**  20 W clean (116 mV p-p); at 40 W 3.4 V p-p, at 60 W 4.1 V p-p.
  The sink ring dips to 22.4-24.7 V about once a second from 40 W on, and dips to 19.9 V at 60 W; the load
  faulted `vin_sag` (< 85 %, 23.8 V).  Charger after: `ccm_ov_cuts` 196, last `ccm_ov_cut_mv` 29009 against
  a 28.84 V line while the sink read at most ~27.4 V (~0.9 V cable drop: charger ~28.3 V).  So the
  trimmed mean of 6 was +0.7 V over the actual output: a bias, not single outliers.
- Unexplained, sink side: at the PPS 9 V contract the sink reported 15.29 V, and its ring read 15.15 V for
  the first ~25 s (the 3 W step's window) while the charger read 9.02 V and the load's VIN 8.88 V over
  the same step; then the ring read 8.8 V.  The 3 W row's sink numbers are wrong.

State left: charger IDLE, no fault; sink parked.

## 24vin-boost-only-cut-140w

![staircase](24vin-boost-only-cut-140w/staircase.svg)

Firmware: the cut limited to boost CCM (`ccm_ov_cut_mode`), otherwise as above.  Input 24.7 V.  `load.py` now
keeps the replies to its `--clear` out of the run (`cleared_fault`: the PPS run cleared the previous run's
`vin_sag` latch).

Full staircase to 140 W, **no stop**, `ccm_ov_cuts` 0 (no boost at 24 V in), charger IDLE, no fault.

- 28 V AVS buck-boost CCM 6/6 at every step, 20-140 W: 100-150 mV p-p (with the buck-boost cut: 3.4-4.1 V
  p-p at 40-60 W and a load `vin_sag`).
- 9-20 V buck: CCM 116-125 mV p-p, DCM 249-465 mV.
- Releases (sink ring): 15 V from 40 W 14.48 -> 15.79 V; 20 V from 60 W 19.35 -> 20.46 V; 28 V from 140 W
  26.80 -> 28.37 V.  The ring minima (13.35 V, 18.81 V) are 1.9 s into the 15/20 V segments, before the
  load started (the contract's voltage step), not in a step.
- One load console `usage: cmd` ERR at 28 V (benign, as in 24vin-140w-stopped-console-err).

State left: charger IDLE, no fault; sink parked.  Boost (12 V in) not yet rerun with this build.

## 12vin-boost-only-cut-85w

![staircase](12vin-boost-only-cut-85w/staircase.svg)

Same boost-only build, input 11.93 V.  Full staircase to 80 W, **no stop**, charger IDLE, no fault after.
`ccm_ov_cuts` 2, last 28.889 V (line 28.84 V), `ccm_exit_reason` OV_CUT.

- 15 V buck-boost CCM 6/6 at 10-40 W, 108-141 mV p-p, no cut armed.
- 20 V boost CCM 6/6 at 15-60 W, 125-191 mV p-p.  28 V: 20 W DCM (141 mV), 40-80 W CCM, 150-216 mV.

Releases (sink ring):

| contract | mode | released from | before | peak | with the buck-boost cut (12vin-trimmed-mean-n6-85w) |
|---|---|---|---|---|---|
| 15 V | buck-boost, no cut | 40 W | 14.39 V | **16.30 V** | 15.76 V |
| 20 V | boost, cut | 58 W | 19.29 V | 21.32 V | 21.42 V |
| 28 V | boost, cut | 81 W | 26.97 V | 28.01 V | 28.04 V |

- The 15 V buck-boost release, without a cut, peaks at 16.30 V: under SW_OVP (+10 %, 16.5 V) by 0.2 V at the
  sink, so less at the charger's VD_MON.  At 24 V in, 15 V is buck: 15.79 V.

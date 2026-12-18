# 2026-12-12: VBUS through the cable and SRC1M1, PID ISR from CCM SRAM

## Bench change
VBUS now runs charger → USB-C cable → SRC1M1 receptacle → TCPP02 provider FET (reverse) → CN3 → buck
load VIN. A 47k across the shield's 40k on A0 makes the sink's divider /10.26 (33.8 V full scale).
- The sink closes the provider gate at boot (TCPP02 control 0x1C). Provider and consumer together (0x14)
  is refused (ack 0x18).
- IANA (PC1, 42 V/V over 7 mΩ) reads only provider-direction current: it sat at raw 6.9 at 0, 0.2 and
  0.55 A of reverse current (rel15). The sink ring now samples VBUS/IBUS interleaved (8.1 kSa/s each).
- The sink reads 1.9 % low against the charger at 5 V and 15 V with no load (scale error, not drop).
- The first try faulted the charger (SW_UVP, then SW_OVP): the USB-C-to-XT60 lead on CN3 was reversed.

## PID ISR: same code from flash vs CCM SRAM (corrected profiler, prof_*.txt)
| build                         | no load mean / max | 15 V 8 W mean / max |
|-------------------------------|--------------------|---------------------|
| flash (flashv)                | 29.1 / 38.2 µs     | 30.8 / 38.9 µs      |
| CCM (ccm3)                    | 19.1 / 23.5 µs     | 20.2 / 25.4 µs      |
| 10.6 V 9 W hold, CCM          |                    | 20.5 / 26.4 µs      |

Changes, none of them to control behaviour:
- The control code runs from CCM SRAM at 0x10000000 (linker `.ccmram`, `ccm_code_init()` in main.c,
  then SYSCFG_SWPR write-protects the pages). It holds the PID, AWD and Timer A ISRs, adc_monitor,
  buck_ccm, pid_controller, slope_comp, the IRQ handlers, memset and the 64-bit divide (31.3 of 32 KB).
  RAM shrinks to 96K, because the old 128K overlapped the CCM alias at 0x20018000.
- The V_out median of 9 is a sorting network. It matches the sort on all 9! permutations and on 300 k
  random sets.
- `-fno-math-errno` on the control files: sqrtf becomes VSQRT.
- The profiler's section split is opt-in (`pid_prof.py --reset --sections`, about 2 µs per tick).
  `pid_prof_hold` freezes the counters while they are read, and the histogram has 1 µs bins.
  Every mean before this (2026-12-11's 29.8 µs, this morning's 25.3/17.3 µs) was about 15 % low: the
  tick count was read last, about 4 s after the sums.

## Checks on the CCM build
- 10.6 V / 9 W hold, 60 s (ccm_hold): 0 Hard Resets, 0 transition timeouts, 14 keep-alives.
- 15 V 3 W / 8 W (rel15): the release from 8 W overshoots to 15.45 V at the receptacle. The 15 W
  release on the previous build latched SW_OVP at 16.59 V. That is still to re-test.

## Release tune: AWD reject cap swept live (release_071700/, release_tune.py)
`regulator_awd_max_rejects` (new, RAM, default AWD_MAX_REJECTS_PER_TICK = 2; 0 = no cap). 15 V fixed,
8 W and 15 W at source, 6 s, then release; 2 reps each. The 47k across A0 was open for the whole sweep (the sink
read a steady 24.23 V at 15 V, i.e. divider 6), so the sink mV below are rescaled x0.609 to the meter.

| cap | 8 W release overshoot | 15 W release overshoot | 15 W loaded ripple p2p | AWD masks/s (15 W) | PID mean |
|-----|-----------------------|------------------------|------------------------|--------------------|----------|
| 2   | 0.50 / 0.63 V         | 0.87 / 0.89 V          | 1.58 V                 | 11 k               | 19.8 µs  |
| 3   | 0.57 / 0.53 V         | 1.06 / 0.85 V          | 1.46 V                 | 8 k                | 19.9 µs  |
| 4   | 0.48 / 0.69 V         | 0.85 / 0.90 V          | 1.49 V                 | 7.5 k              | 20.1 µs  |
| 6   | 0.51 / 0.41 V         | 0.67 / 0.64 V          | 0.71 V                 | 1 k                | 19.3 µs  |
| 0   | 0.27 / 0.26 V         | 0.31 / 0.36 V          | 0.46 V                 | 0                  | 19.3 µs  |

No CCM entries, no faults, no sink Hard Resets on any run; no-load ripple ~65 mV for every cap.
Cap 0 at the PPS 10.6 V / 9 W hold (60 s, the 2026-12-11 failure case): 0 Hard Resets, 14 keep-alives, but the PID
ISR (which counts AWD preemption) went to mean 23.7 µs, p99.99 40-41 µs, max 46.3 µs (cap 2: 20.5 / 26.4 µs).

Calibration: invalid. The sink's reading jumped during fixed contracts (9 V: 8.82 -> 12.5 V) while the charger
and the meter didn't: the 47k contact is intermittent. Meter vs charger V_out: +0.1 % (5 V), +0.9 % (9 V),
+1.5 % (15 V), +1.9 % (20 V). The fit is kept as release_071700/cal_invalid_47k_open.json, not used.

Calibration redone with the 47k reseated (release_073744/): the sink ring is steady at every contract. Against the
meter readings above (same fixed contracts) the sink read -0.45 / -0.87 / -0.57 / -0.38 % at 5 / 9 / 15 / 20 V.
Gain only fits within 33 mV: VBUS_DIVIDER_X1000 = 10_307 (was 10_256 nominal), flashed in the sink. cal.json
holds it. The charger's own V_out is not a good reference: ±1.5 % between samples at the same setpoint.

## ISR skim 1 (prof_skim1_*.txt), same control behaviour
- 64-bit divides of period x voltage products -> 32-bit UDIV (5 sites; bound asserted: VPERIOD_PRODUCT_FITS,
  12047 ns x 70.6 V < 2^32). The SR window's two stay 64-bit (no bound on t_dis_ns).
- BuckCcmGains for the current limit (5d) and the CCM law (6c) stored static, live fields written per tick:
  the compound literals memset 48 bytes every tick.
- ccm_cfg_valid() answer stored per kind with the config it was for (inline 7-word compare), recomputed only
  when a field changes: 5b's entry test asked every DCM tick.

| build  | no load mean / max | 15 V 8 W mean / max |
|--------|--------------------|---------------------|
| ccm3   | 19.1 / 23.5 µs     | 20.2 / 25.4 µs      |
| skim1  | 17.9 / 22.7 µs     | 19.1 / 24.4 µs      |

PC-sample split under 8 W (pc_sections.py; the first run read 16 registers per block, so x16):
median-of-9 ~1.6 µs, 5a ~2.1, 5b ~1.6, 6b ~1.6, soft-start ~1.4, the rest 0.3-1 µs each. What's left is
spread across the ISR's real logic; the next cuts move work off the 20 kHz tick (control-visible).

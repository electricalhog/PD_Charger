# IL_MON on the MCP6C02T-020: first bench check (2026-12-08)

Charger image `278820ca` (6e56f55, EprPps preset, `IL_SENSE_DIFF` 1), built and flashed on benchpi.
The MCP6C02T-020 is in the AD8410A's place on R5 (5 mΩ, L1 → SW2a → R5 → SW2), so its VIP is SW2.

Wiring (`il_sense.h`): amp OUT to PA1 (COMP1) and PB12 (ADC1_IN11); PB1 (OPAMP3 out) → isolation
resistor → REF pin → PB2 (OPAMP3 VINM0), bypass cap on the REF node, small cap PB1–PB2.
Scope: CH1 IL_MON, CH2 SW1, CH3 SW2, CH4 VBUS before the output FET.

## Registers after the flash (`bu mem read`)

| Register | Value | Meaning |
|---|---|---|
| OPAMP3_CSR (0x40010308) | 0x1088000D | OPAEN, VP_SEL 11 (DAC3_CH2), VM_SEL 00 (PB2); upper bits factory trim |
| DAC3_CR (0x50001000) | 0x000100F7 | EN1 (CH1 sawtooth config), EN2 |
| DAC3_DHR12R2 / DOR2 | 2048 / 2048 | REF code for 1.65 V |
| ADC1_DIFSEL (0x500000B0) | 0x800 | channel 11 differential |

## Wiring faults found on the way

1. REF and feedback wires were on PB11/PB12 (the other side of the connector), not PB1/PB2. OPAMP3
   ran at its rail with nothing closing the loop: REF node 0.1 V (user's meter), IL_MON ~0 V,
   ADC IL code 0–1 (PB12 − PB1 at the bottom of the differential range).
2. After moving them, nothing was on PB12: the ADC converted a floating pin (817–1365 counts,
   mean ~1063) while IL_MON on the scope sat at 1.59 V.

## Readings

ADC: the IL rank of `adc1_dma_buffer` (index 2 of each [VD, VD, IL] scan), 64 scans per read.
Conversion: mA = (code − 2048) × 66000 / 4096 (16.1 mA per count, 5 mΩ × 20 V/V).

| Condition | SW2 (CH3) | IL_MON (CH1) | IL code min / mean / max | Mean |
|---|---|---|---|---|
| Running, 5 V PD contract, I_out ~40 mA (`running_5V_scope.png`) | rings around ~3 V, −0.8 to 7.6 V | −0.18 to 3.36 V, mean 1.20 V | ~1058–1136 (PB12 not yet wired) | — |
| Stopped, PB12 wired, SW2 not biased | 0.69 V (−0.8 to 1.2) | 1.23 V (1.16–1.42) | 1644 / 1773 / 1966 | −4.4 A |
| Stopped, SW2 biased by hand to 4.8 V (on the Q3/Q4 side of R5) | 4.76 V (4.4–5.6) | 1.62 V (1.46–1.68) | 1843 / 2038 / 2165 | −160 mA |
| same, 1 s later | | | 1931 / 2038 / 2172 | −158 mA |
| same, 1 s later | | | 1948 / 2038 / 2129 | −170 mA |

With SW2 biased, CH4 (VBUS) rose to 3.32 V: the bias reaches the output through Q3's reverse
conduction, about 1.4 V below SW2. That path does not go through R5.

## What this shows

- The REF path (DAC3 CH2 → OPAMP3, closed through PB2) and the differential conversion work:
  with SW2 unbiased, the ADC's −0.44 V (PB12 − PB1) matches CH1's 1.23 V against a 1.65 V REF.
- With VIP in range (4.76 V) and no switching, the zero is 2038 counts, a −160 mA offset, steady to
  ±6 mA across three reads. Its share between the OPAMP, the ADC's differential offset and the
  amplifier is not separated. Firmware has no zero trim for it yet.
- Single samples spread ±100–150 counts (about ±2 A) around the mean at 0 A. Not explained; the
  MCP6C02's 25 kHz chopping is one candidate, not checked.
- With SW2 at 0.7 V (regulator stopped, no bias) the amplifier's VIP is below its HV POR (1.7–1.95 V
  falling, DS20006129B): IL_MON read 1.59 V before PB12 was wired and 1.23 V after, so that state is
  not a valid zero.
- While switching at 5 V / 40 mA, IL_MON swings 0–3.4 V in step with the SW1/SW2 edges: no usable
  current reading. SW2 averaged ~3.1 V with only TA1/TA2 enabled (Q3 not held on), at or under the
  MCP6C02's 3.0 V VIP minimum, with edges faster than its ±25 V/µs VIP limit (edge rate not measured).

## Scope capture note

At CH4 0.5 V/div, offset −1.5 V, `bu scope capture` returned CH4 mean 0.005 V with no clipping
warning; VBUS was off the top of the screen (4.87 V at 2 V/div). Screen-data captures of an
off-screen trace can read as ~0 V.

## Zero trim and loaded tests (later on 2026-12-08)

Firmware (not committed yet): `IL_ZERO_TRIM_MV` −16 (regulator_config.h) from the −10-count zero above.
- **ADC zero:** `il_sense_zero_counts`, 2038 at boot, writable over SWD.
- **COMP1 zero:** `IL_MON_ZERO_MV` 1634, DAC 2028.
- **Raw readout:** `adc_measurements.i_l_diff_raw`.
- **`il_zero_measure` window:** ±40 DAC counts with this part (was ±200), and a result at the window's edge
  counts as failed.
  - Why: at a start, SW2 is under VIP's 3 V minimum and the first image latched 1829 (1.47 V, −1.6 A) as
    COMP1's zero; the next one, still with the wrong `#if` order, hit the window's edge at 1989.
  - Now the search fails and the trimmed 2028 stands (`regulator_il_zero_meas` 0).

The loaded runs below used 20 V fixed / 3 A, mode 0 (the duty law), the buck load into the 1 Ω, and the
scope on CH1 IL_MON, CH2 SW1, CH3 SW2, CH4 VBUS. The refresh settings were changed at runtime
(`regulator_ccm_refresh_interval_ns`, `regulator_ccm_refresh_ns`; `ccm/point.sh`) and set back to
5000 / 300 afterwards. Plots: `ccm/*.png` (`ccm/plot.py`), one panel per channel, 1 µs grid.
Expected IL_MON in CCM: 1.634 V + 0.1 V/A, rising about 0.1 V/µs during Q1 at 24.5 → 20 V.

| Capture | State | I_out (charger) | ADC IL (5 reads, mA) | CH1 mean → A |
|---|---|---|---|---|
| `dcm_20V_noload` | DCM, all FETs off between pulses | 0.04 A | −3657 … +4608 | — |
| `ccm_20V_iv5000_rf300_20W` | CCM, refresh every period (default) | 1.29 A | −16548, −15887, −16242 | −5.3 |
| `ccm_20V_iv5k_rf300` (15 W) | same | 0.98 A | −17.6 … −18.7 A | −8.8 |
| `ccm_20V_iv10k_rf300` (20 W) | CCM, refresh every 2nd period | 1.29 A | −6.8 … −7.8 A | −1.2 |
| `ccm_20V_iv10k_rf300b` (15 W) | same | 0.97 A | −10.3 … −11.0 A | −4.6 |
| `ccm_20V_iv10k_rf150` (15 W) | 150 ns every 2nd period | 1.11 A | −9.6 … −10.3 A | −6.5 |

- **DCM:** SW1 and SW2 ring 0–22 V between pulses, and IL_MON follows the ringing from 0 V to the 3.3 V rail.
- **DCM → CCM on a load ramp** (`dcm_ramp_sag_screen.png`, 5 ms/div):
  - VBUS sagged to about 17 V, then oscillated about 15–22 V for about 15 ms until CCM took over.
  - Three load runs stopped on vin_sag there, one at 10 W (VIN 15.8 V).
  - Suspected cause, not proven: IL_MON's rail excursions cross COMP1's PEAK_PROTECT level (9 A, about 2.53 V)
    and end Q1's pulses early. The same ramps ran to 137 W with the AD8410A.
- **CCM, refresh every period:**
  - At each Q4 refresh IL_MON spikes to about 3.4 V.
  - It then falls about 0.6 V through Q1's on-time while L1's current rises.
  - It rises again around Q1's turn-off.
  - Nowhere in the period is it the inductor current.
- **CCM, refresh every 2nd period (10 µs, the longest Timer B allows at 200 kHz):**
  - After the refresh IL_MON spikes to the rail, then sags about 0.7 V over 3.5 µs.
  - About 4 µs after the refresh it jumps about 0.6 V near SW1's fall.
  - In the period without a refresh it rises about 71 mV/µs during Q1 (about 100 expected), but sits 2–4 A low.
  - The mean is off by −1.2 to −4.6 A between two runs at the same setting.
- **150 ns refresh:** Q3 lost its gate drive (SW2 rang free for several µs), so it is ruled out regardless.
- **9 V:** no CCM data. The load stopped on its own output over-current while VBUS sagged in DCM.

## Verdict

The MCP6C02T-020 is not usable for peak current control at R5.
- **Why:**
  - VIP is SW2, which Q4's refresh pulls from V_out to 0 V in nanoseconds (hundreds of V/µs, against a
    ±25 V/µs limit and below the 3 V minimum).
  - The amp needs longer than the 10 µs between refreshes to recover.
  - Q3's bootstrap droop sets the longest refresh interval (2.9–3.6 V gate before a refresh at 5 µs,
    2026-11-02), so it cannot be stretched far enough.
- **Timer B limit:** it caps the interval at about 12 µs anyway (0xFFDF ticks at ×32).
- **Not tested:** moving the refresh to just after Q1's turn-off (most time before the next on-time).
  - The recovery seen here is longer than a whole period, so it would not help.
  - It also needs edge-program changes that move gate timing.
- **What would work here:** a part built for PWM common mode, e.g. INA240/INA241 or the AD8410A this part replaced.
  Otherwise the shunt has to move to a node whose common mode does not switch.

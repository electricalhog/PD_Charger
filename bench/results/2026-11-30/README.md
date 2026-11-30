# Bench 2026-11-30: peak current mode (mode 2) with the USB-PD stack, does not start

Run from benchpi. Setup as 2026-11-29: V_in 24.6 V, 25.3 Ω on VBUS after the output switch, G431 sink on the
Type-C. Scope CH1 IL_MON, CH2 SW1, CH3 SW2, CH4 V_out ahead of the VBUS FETs (TP2).

## Build

`build/PdPcmc`: preset Pd15V + `-DPD_BENCH_20V=ON` + `CMAKE_C_FLAGS=-DPCMC_CCM_DEFAULT=2u` (no source change).
Checked in the ELF: `regulator_pcmc_ccm` 2, `regulator_ccm_enable` 1, `regulator_buck_fsw_khz` 200, refresh
5000 ns (mode 2 raises it to 2·T = N 2). Offers 5 / 9 / 15 / 20 V at 3 A (`pd_status_fault.json`).

## Result: SW_OVP on every attach, no contract

- First attach (at boot): FAULT SW_OVP ~130 ms after reset. The PD stack then loops: attach → `VBUS_ON_FAILED`
  → Hard Reset (97 attaches, 0 contracts by the second read). `sink rd off` does not stop it: the sink's next UCPD
  re-init after a Hard Reset re-enables Rd.
- One instrumented start (`trace_start_3.csv`, trace from the start; `scope_start_3.png`):
  - Soft-start ramps `v_cmd` at 1 V/ms with the output switch open (`switch_on` 0 throughout).
  - 0.1–1.2 ms: CCM, V_out jumps to ~1.0 V at once and climbs to 1.7 V while `v_cmd` is 0.15–1.25 V.
  - 1.25–2.8 ms: out of CCM, skipping, V_out holds 1.7 V (D·V_in at the minimum pulse).
  - 2.85–3.95 ms: back in CCM; V_out rises ~4 V/ms against the 1 V/ms ramp, 5.69 V at `v_cmd` 2.75 V → SW_OVP.
    `i_cmd` 0 the whole time, tracked on-time 0.3 → 1.09 µs.
  - Scope: one ~4 ms switching burst, then TP2 holds ~5 V (switch open, nothing to discharge it).
- This is the 2026-11-22 open item "No-load start fails (SW_OVP)": below ~0.5 µs on-time IL_MON overshoots, so
  COMP1 has no authority and V_out runs ahead of the command. In the PD build the regulator soft-starts to 5 V with
  the output switch open, so there is no load until V_out is within 1 V of 5 V (`OUTPUT_CONNECT_MARGIN_MV`); the
  runaway reaches SW_OVP first. The 11-22 Battery-build 5 V mode-2 starts into the same resistor did reach the
  switch; why the margin differs between the builds was not checked.

**So peak current mode as the only mode cannot be confirmed with the PD stack: it never gets a 5 V contract.**
No PDO transitions were run.

## End state

`build/Battery` (sha1 16faa358…) flashed back and verified; IDLE, no fault; sink detached, Hard Resets stop.
`bringup.local.toml` back to `build/Battery`. Scope back to 2 µs/div, CH2 8 V NORM.

## Option 1: DCM start, peak current mode after the switch closes (`pd_pcmc2/`, `pd_pcmc3/`)

Firmware (uncommitted, `regulator.c` / `regulator.h` / `regulator_config.h`):
- `regulator_pcmc_ccm_switch_first` (`PCMC_CCM_SWITCH_FIRST` 1): mode 2's CCM entry also waits for the output switch
  closed, soft-start over and `CCM_SWITCH_SETTLE` (20 ms).
- `regulator_pcmc_entry_offset_ma_per_v` (`PCMC_ENTRY_OFFSET_MA_PER_V` 35): the entry seeds the integrator at the
  measured current less 35 mA/V · V_out (mode 2 settled with its command under I_out on 11-22). Mode 1 unchanged.

**DCM start now works:** V_out held 4.90–4.97 V with the switch closed, 192 mA into the resistor, for the 20 ms
settle (`pd_pcmc2/trace_entry.csv`). **The entry into peak current mode still trips SW_OVP**, before the 5 V
contract's PS_RDY:

| Run | Seed | V_out after the entry (0 / 0.1 / 0.2 / 0.3 ms) | i_cmd | tracked on-time |
|---|---|---|---|---|
| `pd_pcmc2` | I_out (195 mA) | 4915 / 4743 / 5415 / 5864 mV | 195 → 29 mA | 933 → 1123 ns |
| `pd_pcmc3` | I_out − 172 mA | 4932 / 4898 / 5346 / 5691 mV | 194 → 0 mA (−160 at the fault) | 936 → 1097 ns |

- Frozen at the `pd_pcmc3` fault: i_cmd −160 mA, threshold 2230 mA, DAC reset 2546 / step 156 (12.4), zero 2083,
  tracked 1136 ns, last comparator pulse 1251 ns; `regulator_pcmc_ccm_samples` 12, `bs_hits` 6 (half the comparator
  periods ran to the backstop). The threshold matches the command (i_cmd + ΔI/2), so the comparator is asked for
  the right peak but the output gets ≥ 0.2 A more than asked, and the tracked on-time ratchets up with V_out.
- Ruled out: the switching period and Timer E (same period in DCM and CCM, `mode_period_ticks`), and one-time
  setup (Timer E, capture DMA, DAC3 sawtooth are configured at init).
- Not found: why an entry from DCM at 4.9 V behaves differently from 11-22's start in CCM from 0 V into the same
  resistor. The scope record (`pd_pcmc3/scope_entry.csv.gz`, 250 MSa/s) triggered on a V_out spike during the DCM
  soft-start, not at the entry. It does show IL_MON reading 2–4.5 A peaks for 150–280 ns DCM pulses whose true peak
  is 0.6–1.2 A (the known short-pulse overshoot).

Seven SW_OVP trips today (three open-switch starts, four peak-mode entries), all at 5.7–6.2 V; the ADM1270
never tripped.

End state: `build/Battery` (sha1 16faa358…) flashed back and verified, IDLE, no fault; sink detached;
`bringup.local.toml` back to `build/Battery`; scope back to CH1 0.5 V/div, CH4 10 V/div, 2 µs/div, CH2 8 V NORM.

## Schmitt-band handover, PDO walk at 25.3 Ω (`pd_walk/`)

Firmware (uncommitted): mode 2 runs the DCM law at light load. It enters peak current mode only when DCM's command
reaches `CCM_ENTER_PCT` (85 %) of `i_max_ma`, the switch has been closed for `CCM_SWITCH_SETTLE`, and the target is
not ramping down. It leaves on LIGHT_LOAD (< 50 % measured, after `CCM_MIN_DWELL`) or OVER_BAND, then holds for
`CCM_REENTRY_HOLD`. `build/PdPcmc` sha1 e6514ee1.

5 V contract at attach, then 5 → 9 → 15 → 20 → 15 → 9 → 5 V with `sink req`: all RUNNING, no fault, 0 Hard Resets,
`ccm_entries` 0 throughout (the load never reaches the band). V_out ramps at ~80 V/s with no visible overshoot or
undershoot. CH4 at TP2 reads ~0.2 V under the firmware, as before. The first 9 → 5 V scope shot triggered on noise
and was retaken.

| Contract | i_cmd | i_out | i_max | entry at | on-time |
|---|---|---|---|---|---|
| 5 V | 270 | 225 | 1859 | 1580 | 384 ns |
| 9 V | 432–441 | 322–380 | 2520 | 2142 | 704–711 ns |
| 15 V | 642 | 561–619 | 2510 | 2134 | 1384–1391 ns |
| 20 V | 820 | 759 | 1579 | 1342 | 2637 ns |

So the DCM side and the band are clean. The peak-mode handover and peak-mode PDO transitions are untested: they need
≥ ~1.6 A at 5 V (≈ 3 Ω) or ≥ 1.35 A at 20 V (≈ 15 Ω).

## Peak current mode in DCM: the SW2 common-mode step (`scope_dcm5V.png`)

**Correction (later the same day): IL_MON was dead in this shot** (~0 V at idle, see "Mode 3" below), so the flat
IL_MON here is not the deglitch. The common-mode reasoning below rests on 2026-11-22's data only.

5 V, 25.3 Ω, rectifier off (`sr_enable` 0 in this build): Q1 is on for ~390 ns (true peak ≈ 19.6 V × 0.39 µs /
4.7 µH ≈ 1.6 A, i.e. 160 mV on IL_MON). SW2 floats and rings between pulses, then steps up to V_out + V_f as Q1 turns
on. IL_MON shows only the turn-on ring, with no ramp during the pulse. This is the 11-22 finding: the AD8410A's
input common mode is SW2, and its ~1–1.7 µs deglitch after an SW2 step blanks the whole DCM on-time. (The raw
3-channel capture hung the scope's USB on the Pi, and the screen capture came back with one point, so there is a
screenshot only.)

Two limits stand between this and peak current mode across DCM and CCM:
1. **Common mode:** SW2 must sit at V_out for ≥ 1.7 µs before Q1 turns on. In buck DCM that means Q3 stays on through
   the whole period, as it does in CCM. Q4's bootstrap refresh then moves to an idle stretch: a skipped period, or
   the dead tail after the discharge when it is ≥ 1.7 µs long. Otherwise it goes every Nth period with the CMP2
   backstop at the tracked on-time, as mode 2's CCM does now. Q2 does the diode emulation (off at the predicted zero),
   or stays off.
2. **Bandwidth:** below ~0.5 µs on-time IL_MON overshoots (11-22), so the comparator needs a minimum peak,
   m1 · 0.5 µs: ≈ 2.1 A at 5 V, 1.6 A at 9 V, 1.0 A at 15 V, 0.5 A at 20 V (V_in 24.6 V). Below the load that a
   full-rate train of minimum-peak pulses carries (≈ 0.5 A at 5 V), the regulator skips pulses at that fixed peak.
   At 2.1 A and 5 V that is ≈ 2.6 µC per pulse, ≈ 9 mV on 300 µF.

With both in place, DCM → CCM is the same comparator and the same Q3 schedule; only Q2's window grows to the end of
the period. The duty-law ↔ peak-mode handover and its band would then only be needed below the minimum peak (if at all).

End state: `build/Battery` (16faa358) flashed and verified, IDLE, no fault; `bringup.local.toml` back to
`build/Battery`; scope back to 2 µs/div, CH2 8 V NORM, CH4 10 V/div.

## Mode 3 (`PCMC_CCM_DE`): first run trips SW_OVP, but IL_MON is dead (`pd_de/`)

Firmware (uncommitted): `regulator_pcmc_ccm` 3 = mode 2's CCM legs (Q3 held on, Q4 refresh every 2nd period) plus Q2
diode emulation, a 0.5 µs peak floor, and a duty-law handover below the floor's full-rate load I_fl (enter at 150 %
on DCM's command, exit at 110 % on measured current or 1 ms on the floor). `build/PdPcmcDe` (`-DPCMC_CCM_DEFAULT=3u`),
sha1 ab732f90. Built on the Pi.

- 5 V contract: duty law, I_fl 512 mA, i_cmd 280 mA, no entry (as designed).
- 5 → 9 V: entered mode 3 at V_out 8.0 V on the ramp (i_cmd ~400 mA). All 7 comparator periods ran to the CMP2
  backstop (`bs_hits` 7/7), the tracked on-time ratcheted 626 → 855 ns in 0.35 ms, and V_out rose 8.0 → 9.5 V
  with i_cmd on the floor: SW_OVP (`trace_9.csv`). This is the same signature as the mode-2 entries earlier today.
- The cause is upstream of the design: **`regulator_il_zero_meas` 1832, the search's lower bound (2031 − 199)**.
  COMP1 read IL_MON below DAC 1832 (1.48 V) at the start, and the scope reads IL_MON at **~0.04 V at idle**
  (`scope_ilmon_fault.png`; again on `build/Battery`, IDLE), against 1.64 V normally. The `pd_pcmc3` capture this
  morning had IL_MON alive (1.68 V median, zero 2083). So the AD8410A output (or its supply or wiring) went away
  between the `pd_pcmc3` SW_OVP trip and test 1. With IL_MON at 0 V COMP1 can never trip, so mode 3 is untested.
- The PDO walk above didn't need IL_MON (DCM duty law), so it stands.

Not settled: whether the morning's mode-2 entry trips had a live IL_MON throughout (the `pd_pcmc3` scope says yes at
that capture).

End state: `build/Battery` (16faa358) flashed and verified, IDLE, no fault; `bringup.local.toml` back to
`build/Battery`; scope back to CH1 0.5 V/div, CH4 10 V/div, 2 µs/div, CH2 8 V NORM. The sink is detached (663 Hard
Resets counted during the FAULT re-attach loop).

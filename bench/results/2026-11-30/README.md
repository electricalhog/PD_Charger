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

## Mode 3 again with IL_MON alive: SW_OVP, the PI can't steer in DCM (`pd_de2/`)

Same `build/PdPcmcDe` (ab732f90). IL_MON read 1.65 V at idle before flashing, and `regulator_il_zero_meas` was 2082
(normal), so this time the comparator was live: `bs_hits` 0 (every period tripped on COMP1, none on the backstop).

- On boot the sink still held its 9 V target and tripped SW_OVP before I had a trace armed (`reg_fault.json`). The
  PD source then looped attach → hard reset while latched (VBUS never came on). The loop stopped on reflashing Battery.
- Cleared once, attached at 5 V (duty law, i_cmd 276 mA, no entry), armed `trace-arm --trigger ccm`, stepped
  5 → 9 V. Same trip (`trace_9.csv`):
  - Entry at V_out 7.95 V on the ramp (DCM i_cmd 393 mA ≥ 150 % I_fl). The integrator was seeded at u = −913 mA,
    i_thr 1.95 A.
  - Over the next 2 ms the PI only walked i_cmd from −913 to −1112 mA, while V_out ran 7.5 → 9.09 V (v_cmd 8.18 V)
    and the on-time grew 554 → 677 ns. i_thr stayed at ~1.95 A the whole time.
  - The command never reached the floor (−1397 mA), so neither floor exit fired; measured I_out 284 mA was above the
    110 % exit (245 mA). SW_OVP at 9.26 V.
- Cause: the command → threshold map is the CCM one, i_thr = i_cmd + m1·t_ff/2 − m1·τ, with t_ff from the measured
  V_out (`regulator.c:1123`). In DCM that's wrong twice:
  1. i_cmd is no longer the average current. 280 mA delivered maps to i_cmd ≈ −1.1 A, and the plant gain
     dI_out/di_cmd = dI_out/dI_pk ≈ 2·I_out/I_pk ≈ 0.3. The CCM-tuned PI (Kp 0.19 mA/mV, 100 Hz) is about 3× too weak.
  2. m1·t_ff/2 = (V_in − V_out)·V_out·T/(2·L·V_in) rises with V_out below V_in/2. Rising V_out raises the threshold
     (+~130 mA from 8 to 9 V), which cancelled most of what the PI took off.
- Mode 3 has no exit for "V_out well above v_cmd with i_cmd between the floor and the band".

End state: `build/Battery` (16faa358) flashed and verified, IDLE, no fault; toml back to Battery; sink Rd off, target
5 V; scope back to CH4 10 V/div, 2 µs/div, CH2 8 V NORM.

## Mode 3 with the average-current map: PDO walk clean (`pd_de3/`)

Firmware (uncommitted): `pcmc_de_avg_to_cmd_ma()` (`regulator.c`) turns the voltage loop's command back into an
average current in both modes. With R = m1·t_ff/2 (the half ripple `pcmc_ccm_command` adds, t_ff = T·V_out/V_in),
a DCM triangle every period averages I_pk²/(4R), so below i_avg = R the peak is 2√(i_avg·R). At and above R it is
the CCM i_avg + R, and the two meet at R. The PID floor is now I_fl, the average of the floor triangle, and the
entry seeds the integrator at the measured current. `build/PdPcmcDe` sha1 9556893e. Expected at the pd_de2 entry
(8 V, 393 mA): 602 ns, against the duty law's 607–625 ns.

25.3 Ω, 5 V attach, then 5 → 9 → 15 → 20 → 15 → 9 → 5 V, three times (`reg_*`, `reg3_*`):

- All RUNNING, no faults, `bs_hits` 0. Walks 1 and 3: 0 Hard Resets, one attach for twelve contracts in walk 3.
- Mode 3 takes over on the 5 → 9 V ramp at ~7.9 V. The on-time is 618–625 ns before the entry and 615–625 ns after
  (`trace_5000_9000.csv`). It stays in peak current mode, in DCM (`pcmc_de_dcm` 1), at 9, 15 and 20 V. It hands
  back to the duty law on the 9 → 5 V step through the floor exit (LIGHT_LOAD, `floor_exits` 1 per walk) and
  re-enters on the next 5 → 9 V.
- One 1.52 µs pulse remains on the entry period (seen in pd_de2 as well).
- Command against measured output current: 9 V 314/323 mA, 15 V 487/561 mA, 20 V 529–554/762 mA. The command
  reads 13–30 % under I_out at 15–20 V, which the integrator absorbs. But the entry (150 % I_fl, judged on DCM's
  command) and the exit (110 % I_fl, measured) compare different scales there. I_fl itself is only 83 mA at 15 V
  and 29 mA at 20 V.

| Contract | i_cmd | i_out | on-time | I_fl |
|---|---|---|---|---|
| 9 V | 311–316 | 323–380 | 663–668 ns | 225 |
| 15 V | 480–491 | 561–616 | 1447–1461 ns | 83 |
| 20 V | 506–554 | 762–763 | 2841–2919 ns | 29 |

**Hard Resets with the trace armed (walk 2, not mode 3).** With `trace-arm --trigger error` left armed through
`sink req`, the sink's request went unanswered and it sent Hard Reset (within 50 ms, `hard_reset_tx`). That happened
on 6/6 steps in one run and on 9 → 15 V after a fresh reset. A plain 5 V attach then failed too until the G474 was
reset. With the trace idle (walk 1, `--trigger ccm` fires and finishes at once; walk 3, not armed), 18/18 requests
went through, mode 3 included. Mean ISR load is ~20 % with or without the armed trace (`isr_hp_cyc`), so it isn't
average CPU. Not yet explained. Resetting the sink alone didn't recover; resetting the source did.

The scope's single-shot capture returned one point per step (flat CH4), so the transitions have no scope data.

End state: `build/Battery` (16faa358) flashed and verified, IDLE, no fault; toml back to Battery; sink Rd off,
target 5 V; scope back to CH4 10 V/div, 2 µs/div, CH2 8 V NORM.

## Mode 3 as the USB-PD default: stress run (`stress/`)

Mode 3 moved out of the bench `-D` build: `PCMC_CCM_DEFAULT` is now 3 in every USB-PD build and stays 0 with
`BATTERY_LOAD` (a scratch Battery build puts `regulator_pcmc_ccm` in `.bss`; EprPps puts 3 in `.data`). The bench
now stays on `build/EprPps` (5/9/15/20 V fixed, PPS 5–21 V 3 A, EPR 28 V; 36/48 V not tried because of the
VD_MON under-read, 10-11). Load: the fixed 25.3 Ω; the sink's load board isn't attached. VBUS at the sink's
connector comes from the G431's own divider, which saturates over 19.8 V. Harness: `stress/stress.py` (one
JSONL line per step). It never clears a fault, stops at the first one, and stops after more than 3 Hard Resets.
`isr_hp_max[]` (new, `stm32g4xx_it.c`) holds each high-priority ISR's longest single run.

### Fixes found by the stress run

1. **Chatter at the entry band (PPS 7–9 V).** The entry was judged on the duty law's command, which reads ~45 % over
   the measured current at 7 V; the exit used the measured current. In real current that put the entry (~102 % I_fl)
   under the exit (110 %), and `ccm_entries` ran 10 → 215 in two PPS steps (~30 handovers/s, `pps_v1.jsonl`).
   Now both use `regulator_ccm_i_avg_ma`. Rerun: 7 entries for 7 crossings (up at 9.1–10 V, down at ~7 V).
2. **Re-entry over the band (EPR 28 → 20 V).** At 20 V I_fl is ~30 mA, so the entry check always passed. Mode 3
   re-entered 1 ms after each OVER_BAND exit, 520 times, and held V_out at 21.1 V (`epr_v1.jsonl`). The mode-3
   entry now also needs V_out ≤ setpoint + skip_above/2, as the other CCM entries do. That left 16 and 132
   OVER_BAND cycles on the two 28 → 20 V steps (`epr_v2.jsonl`).
3. **Entry seed.** COMP1 trips 0.1–0.35 A over its threshold, more at higher V_out, so mode 3's command settles under
   the measured current (0.95 / 0.80 / 0.66 of it at 9 / 15 / 20 V). Seeding at the measured current therefore
   overshot the band. The seed is now measured × `regulator_pcmc_de_k[V_out in volts]`: a 32-bin table that starts
   on 1.2 − 0.027·V and is learned (1/4096 per cycle) while mode 3 runs settled. A seed from the duty law's own
   peak (m1 × on-time) was tried and dropped: 978 mA at 20 V, worse than the measured 800 mA. After the fix: 4
   entries in the whole EPR phase, no chatter.

### Final firmware (`build/EprPps` 90d70d3d, then 745693df, same code plus a comment), with sink VBUS on every check

| Phase | Steps | Result |
|---|---|---|
| Fixed PDOs, 40 random among 5/9/15/20 V | 41 | 40 ok, 1 sink sample 8.52 V at 9 V (−5.3 %, the sample before 8.83 V), 0 HR |
| PPS 5–21 V up/down in 1 V, 20 mV steps at 9 V, 20 random | 63 | 63 ok, 0 HR |
| PPS current limit (`pd_pps_cl_min_ma` set to 200 for the phase, then back to 1000) | 10 | 10 ok; folds to 200–501 mA real (V_out / 25.3 Ω) within 2 %, in the duty law and in mode 3 |
| EPR: enter at 140 W, 28 ↔ 20/15/9/5 V, exit | 14 | 14 ok, 0 HR |
| Attach/detach, 20 random targets, 0.3–2 s off | 20 | 20 ok, 1 HR that recovered by itself |
| Output-switch load steps 1/5/20 ms at 9/15/20 V | 22 | 22 ok; a 20 ms open gives one OVER_BAND exit and one re-entry |
| Soak, EPR 20 V, 600 s (mode 3, EPR keepalives) | 50 | V_out 19.59–20.42 V, mode 3 held, 0 HR |
| EPR 28 ↔ 20 V, 12 transitions (`epr_loop_*`) | 12 | 12 contracts, 0 HR |

**VBUS at the sink, PPS 5.0–19.8 V in 0.4 V steps (`vbus.jsonl`):** 1.0–2.75 % under the request, inside ±5 %. It
reads 50–600 mV under the source ADC, more at higher current (0.2–0.78 A), consistent with ~0.5 Ω of output
switch and cable plus divider gain. The source ADC is a single snapshot: two of 39 points were off by
0.4–0.6 V (5.4 V and 11 V) while the sink read normally.

**Worst-case PID ISR (`isr_hp_max[1]`):** 42–49 µs in steady operation (mode 3 adds ~5 µs), 62–69 µs at
transitions, against a 50 µs period. 11-03 tied a PD stall to this preemption.

### Open: Hard Reset, and sometimes a stuck PD stack

The sink sometimes sends a Hard Reset right after a request: no Accept, its Soft_Reset (0x008d) first, as on
11-03. Twice today the G474's PD stack then got stuck. After that, every attach reaches `STATE_SRC_READY` with no
`SRCCAP_SENT` and no `SETUP_POWER`, the regulator stays IDLE (`vbus_on_failures` 0), and the sink's SinkWaitCap
expires, so it hard-resets again ~1 s later, over and over. Resetting the sink didn't help; only resetting the
G474 did.
- Once with `trace-arm --trigger error` left armed through the requests (walk 2 above).
- Once on EPR 28 → 20 V, with the 20 V chatter running. The source's protections didn't fire
  (`pd_vbus_lost_resets` 0, `pd_bench_high_v_resets` 0), so it was sink-sent.

It didn't come back in 12 targeted EPR transitions, the 600 s EPR soak, or the final suite (2 HRs in ~180 steps,
both recovered). The UCPD event ring from 11-03 is no longer in the firmware. A source that needs a reset after a
Hard Reset would be a showstopper on a real device.

### Not covered

- **CCM.** At 25.3 Ω the most current is 0.83 A at 21 V (1.17 A at 28 V boost). Mode 3 has only run in DCM, so
  CCM and the DCM/CCM boundary at 1.5–3 A (where peak current mode is meant to earn its keep) need the sink's
  load board or a real device.
- **V_in variation.** The supply stayed at 24.6 V.
- **EPR 36/48 V.**

End state: `build/EprPps` (745693df) flashed and verified, mode 3, IDLE, no fault; `bringup.local.toml` on
EprPps; sink Rd off, target 5 V.

## Fine PPS sweep on the reconnected IL_MON (stress/ppsfine*)

After the IL_MON wire came off and was put back (the wiring stays non-ideal until the board rev),
`MAX_CLEARS=5 stress.py ppsfine` ran:
- 5.0-21.0-5.0 V in 100 mV steps (324 steps);
- then 7.0-10.0-7.0 V in 20 mV steps (301 steps).

The dwell was 0.5 s, and each step read the board's V_out and the sink's VBUS once. `ppsfine_partial.*`
are the first 11 steps of a run stopped to add clear-and-continue (the user OK'd clearing faults on this
bench).

Results:
- **613 of 628 checks ok.**
- **One SW_UVP fault.** On the fine sweep up, mode 3 entered at 9.10 V. At 9.12 V, V_out collapsed to
  4.3 V (snapshot `[4294, 24582, 309, 249, 9120, 1112]`). This matches the 5 -> 20 V failure earlier
  today: COMP1 ends pulses early on the reconnected IL_MON. One clear recovered it.
- **Three source-sent Hard Resets** on falling steps (8.8, 6.0, 7.68 V), with transition timeouts
  counted. These are not understood yet.
- **Sink VBUS:** median -1.6 % (100 mV part) and -1.8 % (20 mV part) below the request; p5-p95 from
  -2.8 % to -0.6 %.
- **Board V_out:** median -0.2 % / -0.1 %.
- **Mode 3 entries:** 7 in 625 steps. It entered near 9.1 V going up, held through 21 V, and exited at
  8.3 V going down (LIGHT_LOAD). There was no chatter.
- **The other 11 off-tolerance readings** are single samples 3-7 % low (and one high reading of the
  board's V_out at 7.36 V, outside mode 3). Most are in mode 3 around 9-10 V, where both the board and
  the sink jitter by +/-300-600 mV from sample to sample. The PI command sits near 950 mA there, whatever
  the voltage. This needs a trace or scope to tell ripple from bursting.
- **ISR maximum:** PID ISR 64.8 us.

## Mid-range V_out on the scope, mode 0 vs mode 3 (2026-12-01, stress/midscope*)

V_out was read on CH4 (TP2): HRES acquisition, 2 ms/div, 20 MHz BWL, 4 readings per step. PPS ran
7-12 V in 250 mV steps, up and down, first in mode 0 and then in mode 3, on the reconnected IL_MON.

- **Mode 0 (duty law):** ripple 0.11-0.28 V p-p (median), occasional maxima to 0.4 V.
- **Mode 3, wherever it was active (8.5-12 V):** 0.44-0.81 V p-p (median), maxima to 0.94 V.
  V_out drops 400-600 mV for 0.3-0.5 ms every few ms (minimum 8.32 V at a 9.0 V request, -7.6 %,
  outside the PD tolerance of +/-5 %).
- **Mode 3's current command holds steady through the dips** (regulator trace
  20261201-063502), so the stage under-delivers. This fits COMP1 tripping early on IL_MON noise.
- **Below 8.3 V,** where mode 3 is off, the two modes are the same.
- **Mean V_out** is the same in both modes. The scope reads about 2 % low against the board ADC.
- **The mode 3 entry collapse happened again:** SW_UVP at 9.25 V going up, recovered with one clear.
- **Switching-edge spikes:** at 20 us/div V_out also carries 1.5 V spikes at the 217 kHz edges in both
  modes, most likely probe pickup. Averaged per switching period over 2.4 ms, V_out at 9.5 V in mode 3
  varied 69 mV p-p (16 mV rms) in a window without a dip.

## Mode 0 is the default again: full band on the scope, then regression (stress/fullscope*, *_m0*)

Mode 0 (the duty law) was swept with V_out on the scope (CH4, HRES, 2 ms/div, 20 MHz BWL), with
`regulator_pcmc_ccm` written to 0 in RAM:
- **PPS 5-21 V in 0.5 V steps, up and down:** median ripple 0.09-0.30 V p-p; the largest reading was
  0.5 V (at 15 V).
- **Fixed 5/9/15/20 V, also inside EPR:** 0.10-0.16 V p-p median.
- **EPR 28 V (boost CCM, which this choice does not touch):** 0.30-0.53 V p-p AC-coupled, under 2 %, with
  occasional ~1 kHz bursts.
- Screenshots and the mode 3 dip trace: `stress/scope/`.
- **Mode 3 at the same points was 0.44-0.81 V p-p with -7.6 % dips** (section above).

`PCMC_CCM_DEFAULT` is now 0 in every build. Image 0317ad9a, flashed; it boots with
`regulator_pcmc_ccm=0`.

Regression on that image (`PHASE_SUFFIX=_m0`):

| Phase | Result |
|---|---|
| Fixed PDOs, 20 random | 21/21 ok |
| PPS (sweep, 20 mV steps, 20 random) | 62/63 ok. One board V_out sample read 4.26 V at 5 V; the sink read 4.96 V. |
| EPR 28 V <-> 20/15/9/5 V | 14/14 ok, 0 HR |
| Attach/detach, 10 random | 10/10 contracts. One source-sent HR recovered by itself. |

The first PPS run (`*_m0_wedged.jsonl`, `regress_m0_run1.log`) hit the PD stack wedge from the open
issues:
- At 15.38 -> 9.38 V the link dropped.
- After that, every attach reached STATE_SRC_READY with no SRCCAP_SENT, and the sink hard-reset.
- EPR and attach then failed only because of the wedge. A G474 reset cleared it, and the rows above are
  the re-run.

The regulator was RUNNING with no fault throughout. Worst PID ISR: 56-61 us.

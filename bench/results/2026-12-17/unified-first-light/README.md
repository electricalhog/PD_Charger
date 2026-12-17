# 2026-12-17: unified ZVS modulation, first light, 12 V input, 20 V contract

Branch `claude/resonant-switching` (from e33efd5), EprPps build.  Design: `plans/zvs-unified-modulation.md`;
resonances it relies on: `../resonance-id/README.md`.  Bench: 12 V supply (~11.75 V at VS), G431 sink at the
20 V fixed contract, QT Py load (1 ohm ballast).  Scope CH1 IL_MON (0.1 V/A), CH2 SW1, CH3 SW2.

The firmware runs the legacy DCM/CCM loop until `uc_enable` is written to 1 over SWD; then step 5u of the
PID ISR hands the loop's current command to `uc_plan()` every 50 us (four edges per period, both legs
switching, no buck / boost / buck-boost mode).  `uc_enable` 0 (the default) leaves the legacy behaviour.

    bench/results/2026-12-17/unified-first-light/pi_flash.sh          # build + flash HEAD on the Pi
    bench/results/2026-12-17/unified-first-light/uc_scope.sh NAME     # one period, SW1/SW2/IL_MON + uc_* (on the Pi)
    bench/results/2026-12-17/unified-first-light/uc_step.sh 20000 10000 NAME   # load step with the trace (on the Pi)
    python3 bench/results/2026-12-17/unified-first-light/edges.py CAPTURE.csv --plot OUT.png
    python3 bench/results/2026-12-17/unified-first-light/plot_traces.py

## Result in one line

Soft switching works: at no load all four switch-node edges swing on L1's current.  Regulation does not:
with timed edges nothing sets L1's DC current, and every transient tried (a 10 W release, a change of the ZVS
current, entry under 30 W) ran V_out into SW_OVP (22 V).  The hardware anchor that would fix it needs IL_MON
to see L1 rise out of a negative valley, and it does not.

## 1. First light, 20 V, no load (532b187, timed edges)

    uc_enable 1  ->  RUNNING, no fault, i_cmd 46 mA, branch FORWARD
    plan d1/d2/d3/d4 = 919 / 170 / 469 / 3440 ns, valley -1.0 A, i_a +1.32 A, i_b +1.0 A, dead times 29/40/29/52 ns

![no load](uc_20v_noload.png)

Edges (`edges.py uc_20v_noload.csv`, 250 MSa/s, 10-90 %):

| edge | measured at | plan | 10-90 % | slew | current through it (plan) |
|---|---|---|---|---|---|
| SW1 rise | 0 ns | E1 | 28 ns | 0.35 V/ns | -1.0 A (valley) |
| SW2 rise | 904 ns | E1 + 919 | 24 ns | 0.69 V/ns (overshoot to 23.4 V) | +1.32 A |
| SW1 fall | 1060 ns | + 170 | 20-24 ns | 0.41-0.49 V/ns | +1.0 A |
| SW2 fall | 1536 ns | + 469 | 40 ns | 0.41 V/ns | -1.0 A |

- Every edge lands where the plan put it, at 200.0 kHz.
- 1 A into the ~2.5 nF node is 0.4 V/ns: the measured slews.  For comparison, the legacy boost CCM capture
  of the same morning (`../resonance-id/il_boost_20v_30w.csv`, same script) has SW2 falling (Q4 turning on
  hard) inside one 4 ns sample (>= 4.25 V/ns, sampling-limited) and SW1 rising in 4 ns.
  **Inference:** the unified edges are zero-voltage (current-driven); not measured: gate timing against the
  node (no gate probes), so whether each node finished its swing before its FET turned on is not shown.
- p_in read 1.39 W (status `p_in_mw`) at no load; the legacy figure at the same point was not taken.

## 2. 10 W step at 20 V: SW_OVP at the release (532b187, then f4fd101)

`bu load run --p 10000 --seconds 4` held 19.8 V at the load's input for the whole step (charger
i_cmd 475 mA), then SW_OVP at the release.  With the legacy gains (100 Hz on an assumed 300 uF) and again
with the unified loop's own 1 kHz on 80 uF (`trace_10w_ovp_fc1k.csv`, top of the figure below):

- the release lifts V_out 0.9 V in 100 us; the command goes through 0 to its -1 A floor in 0.7 ms;
- V_out keeps **rising** at ~2 V/ms the whole time (+0.16 A into ~80 uF) while the command is -1 A.

![traces](traces.png)

Cause (worked out from the law, then confirmed by the next two runs): the edges balance volt-seconds at the
measured V_in and V_out, so the period ends at the current it started from, whatever the plan calls the
valley.  REVERSE and HEAVY move the planned valley (and a new I_zvs moves it too); L1's real valley stays,
and the difference becomes a DC offset with the opposite sign to the one the loop asked for.  On a release
the loop asks for reverse current, the planned valley drops, the real current is then relatively higher:
positive feedback.

## 3. Anchor on IL_MON in d1 (9e15e32): worse

COMP1 captured IL_MON rising through a threshold in d1 (Timer B CPT1/CPT2 on EEV4 rising, CMP2/CMP4
auto-delayed with the CMP1 timeout, RM0440 28.3.4).  At 20 V no load, 67 PID cycles after entry: SW_OVP.
`uc_anchor_err_ns` read +1202 ns (capture 1.2 us after the planned crossing), so every period ran to the
timeout, 300 ns late, adding ~0.77 A to L1 each time: a ratchet, not an anchor.

![IL_MON at no load](uc_20v_noload_ilmon.png)

`uc_20v_noload_ilmon.csv` (anchor off, CH1 at 50 mV/div): **IL_MON stays at 0 +- 5 mV through all of d1**,
where the plan has L1 rising from -1.0 A to +1.3 A (a 0.13 V ramp); only switching spikes show.  Either L1
never goes positive or the AD8410A does not follow it out of the negative valley (its output is held at
ground while the current is negative).  The loop's own steady command (46 mA at no load, matching the sink's
draw) argues against a large offset, so **inference:** IL_MON does not recover in time from a negative
current.  On 2026-12-17 it tracked L1 to within 3 % with L1 positive all period (`../resonance-id`).
Not checked: the amplifier's recovery from a negative input on the bench alone.  (Amplifier named
INA293 here at first; IL_MON is the AD8410A adapter on R5, `../../2026-11-22/README.md` "IL_MON blind spot".)

## 4. Valley tracking (1573d34): still SW_OVP

The plan's valley now moves only through d1 unbalanced over the PID cycle's ten periods, from a model
estimate (`uc_valley_est_a`).  Two runs, both SW_OVP:

- **I_zvs 1.0 -> 1.5 A at no load** (`trace_izvs_1to1p5.csv`, middle): the command was already drifting from
  +60 mA to -180 mA over 3 ms with V_out 0.1 V high, then sat on its -300 mA floor while V_out climbed
  1.7 V/ms.  So the offset is not only the plan's steps: a systematic volt-second error every period drives
  it.  **Inference:** the four node transitions (20-40 ns each, booked by the plan at full voltage) are
  ~0.1 A/period of imbalance; L/R (~4.7 uH / ~30-50 mohm, ~100-150 us) lets that settle at amps.
- **Entry under 30 W** (`trace_30w_entry_ovp.csv`, bottom; before 0 ms the trace's command column is the
  legacy CCM law's u): V_out +1 V in the first 50 us of unified, 22.47 V in the next sample, command 0.94 A
  then 0: the converter was delivering ~3 A against a 1.5 A load from the first period.

`uc_20v_noload_izvs2p5.*`: a scope capture taken just before an earlier I_zvs 1 -> 2.5 A step tripped
(same edges as section 1; IL_MON flat as in section 3).

## 5. IL_MON re-check (Dan saw CH1 active on the scope; 4b5e538, valley tracking off)

Entered at no load with `uc_i_zvs_a` 2.0 set beforehand (no step), CH1 at 0.1 V/div, bandwidth limit off:
`ilmon_check_izvs2.0.csv`, `.png`.  SW_OVP again within 42 PID cycles; the capture is from before it, with
the command already on its -300 mA floor (REVERSE: plan valley -3.76 A, i_a +0.24 A, d1 1604 ns).

![IL_MON check](ilmon_check_izvs2.0.png)

- CH1 is active at every switch-node edge: spikes to +0.69 V / -0.21 V ("6.9 A"), ringing out in ~100 ns.
  That is coupling at the edges, not L1's current.
- Between the edges CH1 sits at 0.0-0.02 V, through d1 as well.  With this plan's i_a of only +0.24 A
  (a 24 mV ramp) that neither confirms nor rules out section 3's inference (settled in section 6).
- A second run at `uc_i_zvs_a` 1.0 was captured after the fault (no switching) and is not kept.

Bench back on e33efd5 afterwards (RUNNING, 20 V, no fault).

## 6. L1's real current, rebuilt from the switch nodes: the plan holds, IL_MON is blind to it

    python3 bench/results/2026-12-17/unified-first-light/il_rebuilt.py uc_20v_noload.csv --i-out 0.046

The shape is (1/L) * integral(SW1 - SW2) dt over one whole period (its mean v_L, +0.05 V, removed).  The
offset comes from the output: Q3 passes L1's current to C_out only while SW2 is high, so that charge must
equal I_out * T (46 mA, the loop's command at no load; ID_MON read 67 mA at 5 V for the sink alone).

![rebuilt](il_rebuilt_noload.png)

| | rebuilt | plan (section 1) |
|---|---|---|
| valley (d4) | -0.97 A | -1.0 A |
| end of d1 (i_a) | +1.38 A at 0.91 us | +1.32 A at 0.92 us |

- **So the timed law did put L1 where it planned at first light.**  The runaways are what the loop does
  after that (sections 2 and 4), not a wrong starting waveform.
- IL_MON reads 0 (+-0.2 A of quantisation and spikes) through all of d1, while L1 is above +0.5 A for
  ~0.4 us and reaches +1.38 A.  SW2 had been low for 3.4 us before d1, longer than the AD8410A's
  1.0-1.7 us common-mode hold (`2026-11-22` README), so the hold does not explain it.  **Inference:** the
  amplifier's output, pinned at 0 V by the negative input through d4 (-0.97 A, -97 mV demanded at its
  output), does not recover within the ~0.5 us of positive current.  Not measured: the recovery time alone.
- The rebuild needs only SW1 and SW2 on the scope; it is the way to check L1 in any later unified run
  (the runaway traces had no scope capture).

`../ilmon-5v-dcm/README.md` has the same rebuild for the legacy 5 V DCM pulses that Dan saw IL_MON spike on.

## State left

Pi back on `claude/regulator-epr-pps` e33efd5, EprPps rebuilt and flashed, `bringup.local.toml` pointing at
it; charger RUNNING, BOOST, 20 V contract, no fault.  The Pi's untracked `bench/results/2026-12-17/
resonance-id` copy is back in place.  Scope CH1 0.2 V/div, CH2/CH3 5 V/div, 1 us/div, trigger SING on CH2.

# Unified ZVS modulation: one edge law instead of modes (2026-12-17)

Question (Dan): is resonant-type switching possible on this board, and can it beat the present loop's
stability without the modes that separate its parameters?

Short answer, from the bench (`bench/results/2026-12-17/resonance-id`, `.../unified-first-light`):

- **Resonant conversion (LLC / series tank): no.**  The power stage has no tank.  Its only resonances are
  L1 with the two switch nodes in series (1.6-2.1 MHz, C_SW 2.0-3.0 nF each, Q ~20) and L1 with the output
  capacitance (the control plant).
- **Soft switching (ZVS on all four edges): yes, at light to moderate power.**  The four-interval law below
  ran at 20 V from 12 V with every node swinging on L1's current (0.35-0.7 V/ns, about 1 A into 2.5 nF), no
  mode, both legs switching every period.  Modelled ZVS reach at 200 kHz with I = 1 A (host test):
  from 12 V, 0.69 A at 5 V out up to 1.32 A at 15 V (1.17 A, 23 W, at 20 V); from 24 V, 2.0-3.1 A for
  9-28 V out.  Above that the HEAVY branch hard-switches two edges, as four-switch CCM does.
- **Better stability: not on this hardware.**  The law sets edge times; nothing measures L1's DC current,
  and the volt-second errors of every edge (node transitions booked at full voltage) drive it at
  ~0.1 A/period.  Every transient tried ran V_out into SW_OVP.  The fix is an anchor on L1's current each
  period, and IL_MON (INA293 on R5, common mode SW2, reads 0 V at and below 0 A) does not follow L1 out of the negative valley
  ZVS needs.

## The law (Core/Src/unified_modulation.c, host-tested in tests/unified_modulation)

Four intervals per period, edges in a fixed order (L1's current i positive from SW1 to SW2):

| interval | on | v_L | i |
|---|---|---|---|
| d1 | Q1 + Q4 | +V_in | valley -> i_a |
| d2 | Q1 + Q3 | V_in - V_out | i_a -> i_b |
| d3 | Q2 + Q3 | -V_out | i_b -> valley |
| d4 | Q2 + Q4 | 0 | valley |

Valley < 0 < i_a, i_b: each node swings toward the FET that turns on next, so all four edges are
zero-voltage.  The same equations hold below, at and above V_in: buck side (V_in > V_out) the plateau's low
corner is i_a, boost side it is i_b, and both meet at V_in = V_out.  The output takes charge in d2 + d3;
`um_plan()` places the commanded charge i_out T there with four branches, continuous in i_out:

- REVERSE (i_out < 0): the light-load triangle (d2 = 0, ±I) lowered;
- FORWARD: d2 grows, the plateau's low corner at the ZVS current I, d4 the slack;
- PEAK: d4 at its floor, the plateau lifted by e with the valley held (still ZVS); q(e) is an exact
  quadratic, stopped at 3/4 of its top, and skipped where its climb is flat (far boost);
- HEAVY: the PEAK shape lifted bodily (valley above 0: two edges hard).

The host test checks 171 549 plans (V_in 5-28 V, V_out 3.3-28 V, i_out -1..6 A): volt-seconds balance, the
integrated charge equals i_out T, ZVS signs in FORWARD/PEAK, no step over 50 ns per 2 mA.

## On the HRTIM (Core/Src/unified_control.c, regulator.c step 5u)

Every output from compares (no dead-time generator): Timer A CMP1-4 for Q2 off / Q1 on / Q1 off / Q2 on,
Timer B for Q4 off / Q3 on / Q3 off, Timer D CMP3 (TIMEVNT5) for Q4 on.  Dead time per edge is the node's
C V / |i| (clamped 12-60 ns).  The PID's current command [mA] is the period's charge; the unified loop has
its own crossover (`uc_loop_fc_hz` 1 kHz on `uc_c_out_uf` 80 uF).  `uc_enable` (default 0) switches it in
once the output is connected and the legacy loop is not in CCM; no mode changes or pulse skipping while it
runs.

## Why it fails here, and what would fix it

1. Re-planning the valley (branch lifts, a new I) does not move L1's real valley: balanced periods end where
   they started.  Fixed in 1573d34 by moving the valley through an unbalanced d1 from a model estimate.
2. The model is wrong by the transitions' volt-seconds every period, so the estimate drifts from L1 (bench:
   command drifting to its floor at no load, then 1.7 V/ms up into SW_OVP).  This one needs a measurement.
3. The anchor (COMP1 on IL_MON in d1, Timer B capture -> auto-delayed E2) needs IL_MON to rise with L1 out
   of the valley.  Measured: flat at 0 V through d1; captures 1.2 us late; the timeout then ratchets L1 up.
   L1 itself was where the plan put it (rebuilt from SW1 - SW2: valley -0.97 A, i_a +1.38 A against -1.0 and
   +1.32 planned).  SW2 had been still 3.4 us, past the ~1 us the INA293 took to settle after an SW2
   step in boost CCM, so the blind d1 is (inference) its recovery from the negative valley.

What would make the law regulate (hardware, so outside this board per the fixed-hardware rule):

- a bidirectional, ground-referenced current sense: shunts in the Q2 and Q4 source legs (no common-mode
  step; d4 has both on, so the valley is readable every period), or a bidirectional amplifier with its
  reference at mid-supply and a specified overload recovery under ~100 ns;
- with that, the d1 anchor as built here (or a valley comparator on the Q4 shunt) closes a per-period
  current loop, and the voltage loop sees a first-order plant in every ratio without modes.

Until then, the legacy loop's DCM pulse skipping and the CCM OV cut remain the release protection; the
unified code stays in the tree switched off (`uc_enable` 0) so the next board can pick it up.

## Frequency: why not 2 MHz with this L1 (2026-12-17)

`make -C STM32CubeIDE/final/tests/unified_modulation reach` (tool `reach_vs_fsw.c`, d4_min 50 ns): the largest
I_out with all four edges soft, by frequency.  -1: no soft plan at all.

| V_in -> V_out | I_zvs | 200 kHz | 400 kHz | 1 MHz | 2 MHz |
|---|---|---|---|---|---|
| 12 -> 20 | 1.0 A | 1.28 A | 0.46 A | -1 | -1 |
| 24 -> 20 | 1.0 A | 3.32 A | 1.30 A | 0.09 A | -1 |
| 12 -> 20 | 0.5 A | 1.65 A | 0.62 A | 0.12 A | -1 |
| 24 -> 20 | 0.5 A | 3.65 A | 1.62 A | 0.42 A | 0.01 A |

The limit is L1, not the GaN slew: going from -I_zvs to +I_zvs takes 2 L I_zvs / V of the period in d1
(4.7 uH x 2 A / 12 V = 0.78 us at 1 A) and the same back down in d3, so the period must be over ~1 us.  A
smaller I_zvs shortens that but lengthens each node swing (C_sw V / I: 2.5 nF x 20 V / 0.2 A = 250 ns).  At
2 MHz the swings would be most of the period, which is the L1 - C_sw ring itself (Z0 = sqrt(4.7 uH / 2.5 nF)
= 43 ohm, so +-0.47 A at 20 V): a few watts at most.  2 MHz soft switching wants L1 near 1 uH (inference).

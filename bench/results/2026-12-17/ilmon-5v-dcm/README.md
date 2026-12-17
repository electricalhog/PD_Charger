# 2026-12-17: IL_MON on the 5 V DCM pulses (legacy firmware), against L1 rebuilt from the switch nodes

Dan saw a small IL_MON spike on CH1 "fairly after the switching time" while the bench sat at a 5 V contract,
and suggested a smoother, more continuous current would come through the amplifier better.  This checks what
that spike is.

Firmware e33efd5 (`claude/regulator-epr-pps`, EprPps), 12 V input, G431 sink at 5 V fixed, BUCK, DCM at
200 kHz.  Scope 250 MSa/s, CH1 IL_MON (INA293 on R5 (20 V/V, 0.1 V/A; Dan, 2026-12-17: back to the INA293 from the AD8410A adapter), 50-100 mV/div, BW limit off),
CH2 SW1, CH3 SW2.  Three captures: `dcm_5v_a.csv` with no load; `_b` and `_c` during `bu load run` at 3 and
8 W, but the load never drew (its log: 52 and -10 mA; status `i_out_filt_ma` 67 both times), so all three
are the sink's own draw.

    python3 bench/results/2026-12-17/ilmon-5v-dcm/ilmon_vs_vl.py dcm_5v_*.csv --plot ilmon_vs_vl.png

![IL_MON against L1](ilmon_vs_vl.png)

L1 is integrated from 0 at each SW1 rise (DCM: every pulse starts from zero; the rings after it are
+-0.2 A).  Check: 300-360 nC a pulse at 200 kHz is 60-72 mA; ID_MON read 67 mA.

| capture | pulse | L1 peak | L1 back to 0 | L1 charge | IL_MON peak (from 150 ns) | IL_MON charge |
|---|---|---|---|---|---|---|
| a | 0 us | 0.65 A at 0.43 us | 0.79 us | 298 nC | 0.27 A at 0.40 us (spike) | 63 nC |
| a | 5 us | 0.65 A at 0.43 us | 0.79 us | 297 nC | 0.82 A at 1.12 us | 291 nC |
| b | 0 us | 0.70 A at 0.52 us | 0.90 us | 357 nC | 0.30 A at 0.18 us (spike) | 88 nC |
| b | 5 us | 0.70 A at 0.52 us | 0.90 us | 356 nC | 1.09 A at 0.76 us | 632 nC |
| c | 0 us | 0.70 A at 0.52 us | 0.89 us | 353 nC | 0.67 A at 1.21 us | 310 nC |
| c | 5 us | 0.70 A at 0.52 us | 0.90 us | 361 nC | 0.18 A at 0.17 us (spike) | 44 nC |

- **L1's pulses are the same every period; IL_MON's are not.**  Three of six pulses show nothing past the
  edge spike.  The other three show a bump that starts 0.5-0.7 us after the SW1 rise (near L1's peak), lasts
  until 1.4-1.6 us (after L1 is back at zero) and carries 0.8-1.8x L1's charge.  That is not a delayed copy:
  a linear filter would give the same answer for identical pulses.
- SW2 has no FET on between pulses (DCM, rectifier off): it rings ~0-5 V, then steps to V_out + V_f (~7.4 V)
  when Q1 turns on.  R5's common mode is SW2 (`../../2026-11-22/README.md`), so every pulse starts with a
  common-mode step of a size set by the ring's phase.  **Inference:** the late, varying bump is the INA293's
  response to that step plus the pulse, not L1 alone.  The November 1.0-1.7 us hold was the AD8410A's
  deglitch and does not carry over; this INA293's own step response is not measured.
- On a smoother current: in boost CCM at 30 W (`../resonance-id/README.md`) IL_MON followed L1's slopes
  within 3 % once SW2 had been steady ~1 us, with L1 positive all period.  In unified modulation at no load
  SW2 was steady for 3.4 us before d1 and IL_MON still read nothing while L1 rose to +1.38 A
  (`../unified-first-light/README.md` section 6), after a valley at -0.97 A.  So what IL_MON needs is SW2
  still for >= 1.7 us **and** L1 not negative just before; continuity alone is not enough.

Bench left on e33efd5 at the 5 V contract, RUNNING, no fault.

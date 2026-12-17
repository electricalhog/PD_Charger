# 2026-12-17: 1 uH L1 and the AD8410A (REF from PB1), legacy DCM at 20 V

Hardware changed by Dan in one go: L1 now a 1 uH, 58 A part; IL_MON back on the AD8410A with REF1/REF2 tied and
wired to PB1.  Firmware 5d9da86, build `EprPpsL1u` (EprPps preset + `-DINDUCTOR_NH=1000 -DIL_REF_DRIVE=ON`):
OPAMP3 follows DAC3 CH2 onto PB1 at 1650 mV (OPAMP3_CSR read 0x1088006d: VM_SEL 11 follower, VP_SEL 11 DAC3_CH2,
enabled), CCM off by default below 2 uH.  COMP1's zero search at start: 2083 codes (1.68 V).
Scope 250 MSa/s: CH1 IL_MON (0.2 V/div, centred on 1.65 V), CH2 SW1, CH3 SW2.  Contract 20 V (a 12 V
request got no reply).

    IL_ZERO_V=1.65 IL_VDIV=0.2 bench/results/2026-12-17/resonance-id/il_capture.sh 20000 P NAME   # on the Pi
    python3 bench/results/2026-12-17/l1u-ad8410a/il_vs_l1.py NAME.csv --i-out I_OUT [--edge sw2] --plot NAME_vs.png

| capture | V_in | mode | I_out (status) | L1 rebuilt | IL_MON - L1 rms, no lag / best lag |
|---|---|---|---|---|---|
| `l1u_20v_0mw` | 11.7 V | boost DCM | 52 mA | -0.50 .. +2.56 A | 0.47 A / 0.31 A at 204 ns |
| `l1u_20v_5000mw` | 11.6 V | boost DCM | 268 mA | -0.60 .. +5.52 A | 1.39 A / 0.91 A at 508 ns |
| `l1u_buck_20v_3000mw` | 24.6 V | buck DCM | 208 mA | -0.79 .. +2.53 A | 0.69 A / 0.26 A at 344 ns |
| `l1u_buck_20v_10000mw_b` | 24.5 V | buck DCM | 414 mA | -0.81 .. +3.40 A | 1.07 A / 0.53 A at 580 ns |
| `l1u_buck_20v_20000mw` | 24.5 V | buck DCM | 816 mA | -0.78 .. +4.44 A | 1.64 A / 1.04 A at 596 ns |
| `l1u_buck_20v_20000mw_b` | 24.5 V | buck DCM | 816 mA | -0.82 .. +4.52 A | 1.59 A / 0.95 A at 596 ns |

(`_b`: second takes; the script's 12 V contract request was not answered, so they ran at 20 V.)

![buck 20 W](l1u_buck_20v_20000mw_vs.png)

- **SW2 is not quiet in this buck DCM.**  Each pulse starts right after a bootstrap refresh with both nodes
  low (~-2.5 V); at Q1's turn-on SW2 steps to ~22 V (V_out + Q3's reverse conduction, Q3 is not driven), and
  between pulses both nodes ring in antiphase around V_out.
- IL_MON is flat for ~0.95 us after that SW2 step, then lands on L1 (4.4 A at 1.3 us) and follows its fall.
  The AD8410A's common-mode hold, as on 2026-11-22.  The lag fits above are that hold smeared, not a delay.
- The idle ring is now 3.3 MHz, +-0.7 A in L1 just after the pulse (1.7 MHz with 4.7 uH: sqrt(4.7) = 2.2x).
  IL_MON does not show it (SW2 swings all through it).
- IL_MON reads ~-0.3 A at idle, i.e. ~30 mV under the 1.65 V REF set point; not trimmed yet.

Not done: boost captures not looked at beyond the table; no unified run on this hardware.

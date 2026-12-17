# 2026-12-17: is L1's current a 2 MHz sine under load?  20 V boost, legacy firmware, 5-40 W

Dan's question: load the buck enough to keep L1 positive (CCM); does the current go sinusoidal near the
L1 - C_SW resonance (~2 MHz, `../resonance-id`)?  Firmware e33efd5 (EprPps), 12 V input, 20 V fixed
contract (the QT Py load needs VIN >= 12 V, so not 5 V), QT Py 1 ohm ballast, 3 stages, power at source.
Scope 250 MSa/s: CH1 IL_MON (INA293, 0.1 V/A), CH2 SW1, CH3 SW2.

    bench/results/2026-12-17/resonance-id/il_capture.sh 20000 P ccm_ring_20v_Pmw      # on the Pi, P = 5000..40000
    python3 bench/results/2026-12-17/ccm-ring/ccm_ring.py \
        ccm_ring_20v_5000mw.csv:0.330 ccm_ring_20v_10000mw.csv:0.476 \
        ccm_ring_20v_20000mw.csv:0.929 ccm_ring_20v_40000mw.csv:1.991 --plot ccm_ring.png

L1's current is rebuilt from the nodes, (1/L) * integral(SW1 - SW2) dt over one period, offset so that the
charge while SW2 is high equals I_out * T (I_out = status `i_out_filt_ma`, after each name above).

![L1 against IL_MON](ccm_ring.png)

| P at source | I_out | mode (status) | L1 min / max | 2 MHz ring: share of period, amplitude, f | rest: rms off straight lines |
|---|---|---|---|---|---|
| 5 W | 330 mA | DCM | -0.31 / +2.76 A | 47 %, +-241 mA, 1.76 MHz | 4 mA |
| 10 W | 476 mA | DCM | -0.42 / +3.35 A | 37 %, +-283 mA, 1.72 MHz | 5 mA |
| 20 W | 929 mA | forced CCM | -0.76 / +4.18 A | none | 4 mA |
| 40 W | 1991 mA | forced CCM | +1.23 / +6.26 A | none | 5 mA |

- **No sine in CCM.**  With a FET pair always on, L1 sees fixed voltages and its current is a triangle:
  straight to within 4-5 mA rms at 20 and 40 W.  The 1.7 MHz sine exists only in DCM idle, when both boost
  FETs are off (SW1 held at V_in by Q1, SW2 ringing ~5-18 V around it): +-0.24-0.28 A, 37-47 % of the period.
  The ring is the same L1 - C_SW mode as `../resonance-id` (1.6-2.1 MHz there).
- Making the current a sine at ~2 MHz would need switching at ~2 MHz with the node swings as the whole
  interval (a resonant-transition converter): about ten times this design's 200 kHz.  Not tried.
- **Soft edges already in legacy CCM** (`../unified-first-light/edges.py`, 10-90 %):
  - SW2 rise (Q4 off) is current-driven at both loads: 1.40 V/ns at 4.2 A, 2.16 V/ns at 6.3 A
    (I / 2.6 nF: 1.6 and 2.4 V/ns).
  - SW2 fall (Q4 on): 12 ns (1.40 V/ns) at 20 W, where the valley is -0.76 A, against 4 ns (4.3 V/ns) at
    40 W, valley +1.23 A.  A -0.76 A swing alone would take ~70 ns, so **inference:** the negative valley
    starts the swing in the dead time and Q4 finishes it, partly soft.  Gate timing not probed.
- IL_MON (black) against the rebuilt current at 20/40 W: after each SW2 step it dips, then overshoots by up
  to ~+1.5 A around 0.6 us, and lands on L1 ~1.0-1.2 us after the step.  Between, it follows L1's slopes.
  In DCM (5/10 W) it shows a ~1 A bump ~1.5 us after the SW2 fall and nothing of the +-0.25 A ring.

Bench left on e33efd5 at the 20 V contract, RUNNING, no fault.

# 2026-12-17: switch-node resonances and IL_MON under load, 12 V input

Firmware: e33efd5 (EprPps build, as flashed on the bench Pi), unchanged.  12 V supply (~11.77 V at VS),
G431 sink asking fixed contracts, QT Py load (1 ohm ballast) for the loaded capture.  Scope: CH1 IL_MON
(INA293 on R5 (20 V/V, 0.1 V/A; Dan, 2026-12-17: back to the INA293 from the AD8410A adapter)), CH2 SW1, CH3 SW2, CH4 off; raw captures at 500 MSa/s.

Question behind it: what resonances does the power stage have for a soft-switched (ZVS) modulation to use,
and can IL_MON anchor L1's valley current every period?  Design in `plans/zvs-unified-modulation.md`.

## Switch-node rings (no load)

    bench/results/2026-12-17/resonance-id/capture_rings.sh 5000 9000 15000 20000      # on the Pi
    bench/results/2026-12-17/resonance-id/capture_rings.sh --fit-only 5000 9000 15000 20000   # needs scipy

After every DCM pulse L1 rings with the two switch-node capacitances in series.  `ring_fit.py` fits a damped
sinusoid per channel; with L1 = 4.7 uH the frequency gives the series C (C_eq), and the two nodes' amplitude
ratio splits it (C_SW1 = C_eq (1 + A_SW2/A_SW1), C_SW2 likewise).

| contract | mode | f | C_eq | C_SW1 | C_SW2 | SW1-SW2 phase | zeta |
|---|---|---|---|---|---|---|---|
| 5 V | buck DCM | 1.989 MHz | 1.36 nF | 2.48 nF | 3.02 nF | -179 deg | 0.025 |
| 9 V | buck DCM | 2.011 MHz | 1.33 nF | 2.55 nF | 2.79 nF | -179 deg | 0.024-0.025 |
| 15 V | buck-boost DCM | 2.123 MHz | 1.20 nF | 2.40 nF | 2.38 nF | -176 deg | 0.024-0.027 |
| 20 V | boost DCM (SW1 held by Q1) | 1.634 MHz | 2.02 nF (SW2 alone) | - | 2.02 nF | - | 0.021 |

- The nodes ring in antiphase (-176..-179 deg): one L1-C_SW1-C_SW2 mode, Q ~ 20.
- 15 V windows set by hand (0.45-4.0 us); 20 V CH3 only (1.15-4.6 us), SW1 sits at V_in.
- C falls with bias (C_SW2 3.0 nF at ~3 V to 2.0-2.4 nF at 8-12 V): the EPC2306 C_oss curve, plus layout.
- No other resonance: there is no tank.  The only others are L1 with C_out (kHz, the control plant) and the
  cable.  Series/LLC resonant conversion is not possible on this board; soft switching (ZVS) is.

Inference, not measured: a node of ~2.5 nF swings 24 V on 2 A in ~30 ns (C V / I), and below ~0.5 A it does
not finish inside a sensible dead time.  So ZVS wants |i_L| >= ~1 A at each edge.

Files: `ring_<mV>.csv` (raw), `.json` (fit), `.png` (fit plot), `.status.json` (charger at capture);
`buck_dcm_5v_sw1_sw2.csv` + `buck_dcm_5v_fit.png` the first 5 V capture.

## IL_MON against the switch nodes

    bench/results/2026-12-17/resonance-id/il_capture.sh 20000 30000 il_boost_20v_30w

![IL_MON 20 V boost 30 W](il_boost_20v_30w_plot.png)

20 V boost, 30 W at source (status read `ccm_active` 0, waveform continuous).

| | measured | from V / L (5 mohm x 20 V/V) |
|---|---|---|
| rising slope (Q4 on) | 0.257-0.263 V/us | 0.255 V/us |
| falling slope (Q3 on) | -0.175 V/us | -0.170 V/us |
| mean | 0.254 V (2.54 A) | |
| residual after a line fit | 12-20 mV rms (~0.15 A) | |

- The falling slope matches only from ~0.8-1.0 us after SW2 rises: the INA293 settles that long after the
  common-mode step.  A comparator on IL_MON is usable in d3 only when Q3 has been on >= ~1.2 us.
- IL_MON is unidirectional (0 V at 0 A): a valley below zero is never seen, only the falling crossing of a
  positive threshold (>= ~0.4 A) shortly before it.
- `il_mon_boost_20v_noload.csv` + `_screen.png`: the same with no load (DCM pulses), for the settle time.

State left: charger RUNNING at the 20 V contract, 12 V input; scope CH1 0.2 V/div, CH2/CH3 5 V/div.

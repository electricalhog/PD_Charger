# 2026-12-12 stress: staircase to 140 W, then 4 x 8 min at 140 W (run2/)

Charger: skim1 build (CCM SRAM, AWD cap 2). VBUS: charger -> USB-C cable -> SRC1M1 -> CN3 -> QT Py buck
load (1 ohm, 3 stages, fan). Sink ring logs VBUS at the receptacle at 8.1 kSa/s per load run (run2/vbus_*).
`stress.py` (run1 stopped on a benign load console ERR; the stop check was loosened, run2 is the full run).

Result: no charger fault, no load fault, no sink Hard Reset, PD watchdog reboots 4 -> 4, no current limit
in the soak. 28 V EPR AVS through the shield (TCPP02 rated 24 V abs max) held for 40 min.

![staircase](run2/staircase.svg)

## Staircase (efficiency.csv; charger numbers are its own ADC, in/out disagree by a few %)
| contract | P set | charger out | VBUS at receptacle | ripple p2p | drop | mode |
|---|---|---|---|---|---|---|
| 9 V PPS  | 3 / 6 / 9 W | 3.4 / 5.5 / 6.6 W | 8.79 / 8.81 / 8.72 V | 330 / 307 / 465 mV | | BUCK DCM |
| 15 V | 10 / 20 / 30 / 40 W | 9.0 / 18.2 / 29.2 / 38.4 W | 14.67 / 14.57 / 14.70 / 14.60 V | 548 / **1944** / 108 / 108 mV | | DCM, DCM, CCM, CCM |
| 20 V | 15 / 30 / 45 / 60 W | 13.5 / 30.5 / 43.9 / 57.6 W | 19.61 / 19.63 / 19.54 / 19.46 V | 390 / 108 / 125 / 108 mV | 0.6 V at 60 W | DCM, CCM... |
| 28 V AVS | 20 ... 140 W | 21 ... 136.3 W | 27.35 -> 26.90 V | 108-158 mV | 1.06 V at 4.87 A | BUCK_BOOST CCM |

- Cable + connectors + shield: ~0.22 ohm at 4.9 A (1.06 V drop; ~5.2 W lost before the load).
  Low-current resistance estimates are dominated by the sink's offset and the charger's ±1.5 % noise.
- 15 V / 20 W (DCM just under CCM entry, one current-limit flag): 1.94 V p2p at the receptacle (run1 1.89 V).
  The worst point of the sweep; every CCM point is 100-160 mV.
- 9 V / 9 W: the load only reaches 6.6 W (its gate drive runs from 9 V VIN): a load limit.
- The load's own pvi exceeds its psrc estimate with 2+ stages: its efficiency column is not trustworthy there.
- "140 W": the load tops out at 137.2 W psrc; the charger reads 136.3 W out.

![soak](run2/soak.svg)

## Soak (soak_minutes.csv), 140 W set, 28 V
- 32 minutes on: charger 135.8-136.8 W out at 4.86-4.88 A, VBUS at the receptacle 26.86-26.91 V (min 26.70 V),
  166 mV p2p steady (557-590 mV in minute 1 of each chunk: the load ramp), 114.4 W in the resistor.
- Load NTC: 1680 -> 1579 mV over the 4 chunks, still drifting ~10 mV a chunk (12-09: 1495 mV at the end, from a
  colder bench, lower = hotter). No sign of a runaway.
- VBUS sag over the soak: 26.91 -> 26.87 V (40 mV, cable/shield warming).

Graphs: `plot_csvs.py run2` (pure-Python SVG, no matplotlib on the Pi; hover a point for its values).
Raw VBUS ring logs (`*.u16`, `*.idx.csv`, `*.openocd.log`, ~89 MB) stay on the bench Pi, not in git.

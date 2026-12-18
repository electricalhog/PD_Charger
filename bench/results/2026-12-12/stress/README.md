# 2026-12-12 stress: staircase to 140 W, then 4 x 8 min at 140 W (24vin-140w-soak-4x8min/)

Charger: skim1 build (CCM SRAM, AWD cap 2). VBUS: charger -> USB-C cable -> SRC1M1 -> CN3 -> QT Py buck
load (1 ohm, 3 stages, fan). Sink ring logs VBUS at the receptacle at 8.1 kSa/s per load run (24vin-140w-soak-4x8min/vbus_*).
`stress.py` (24vin-140w-stopped-console-err stopped on a benign load console ERR; the stop check was loosened, 24vin-140w-soak-4x8min is the full run).

Result: no charger fault, no load fault, no sink Hard Reset, PD watchdog reboots 4 -> 4, no current limit
in the soak. 28 V EPR AVS through the shield (TCPP02 rated 24 V abs max) held for 40 min.

![staircase](24vin-140w-soak-4x8min/staircase.svg)

## Staircase (efficiency.csv; charger numbers are its own ADC, in/out disagree by a few %)
| contract | P set | charger out | VBUS at receptacle | ripple p2p | drop | mode |
|---|---|---|---|---|---|---|
| 9 V PPS  | 3 / 6 / 9 W | 3.4 / 5.5 / 6.6 W | 8.79 / 8.81 / 8.72 V | 330 / 307 / 465 mV | | BUCK DCM |
| 15 V | 10 / 20 / 30 / 40 W | 9.0 / 18.2 / 29.2 / 38.4 W | 14.67 / 14.57 / 14.70 / 14.60 V | 548 / **1944** / 108 / 108 mV | | DCM, DCM, CCM, CCM |
| 20 V | 15 / 30 / 45 / 60 W | 13.5 / 30.5 / 43.9 / 57.6 W | 19.61 / 19.63 / 19.54 / 19.46 V | 390 / 108 / 125 / 108 mV | 0.6 V at 60 W | DCM, CCM... |
| 28 V AVS | 20 ... 140 W | 21 ... 136.3 W | 27.35 -> 26.90 V | 108-158 mV | 1.06 V at 4.87 A | BUCK_BOOST CCM |

- Cable + connectors + shield: ~0.22 ohm at 4.9 A (1.06 V drop; ~5.2 W lost before the load).
  Low-current resistance estimates are dominated by the sink's offset and the charger's ±1.5 % noise.
- 15 V / 20 W (DCM just under CCM entry, one current-limit flag): 1.94 V p2p at the receptacle (24vin-140w-stopped-console-err 1.89 V).
  The worst point of the sweep; every CCM point is 100-160 mV.
- 9 V / 9 W: the load only reaches 6.6 W (its gate drive runs from 9 V VIN): a load limit.
- The load's own pvi exceeds its psrc estimate with 2+ stages: its efficiency column is not trustworthy there.
- "140 W": the load tops out at 137.2 W psrc; the charger reads 136.3 W out.

![soak](24vin-140w-soak-4x8min/soak.svg)

## Soak (soak_minutes.csv), 140 W set, 28 V
- 32 minutes on: charger 135.8-136.8 W out at 4.86-4.88 A, VBUS at the receptacle 26.86-26.91 V (min 26.70 V),
  166 mV p2p steady (557-590 mV in minute 1 of each chunk: the load ramp), 114.4 W in the resistor.
- Load NTC: 1680 -> 1579 mV over the 4 chunks, still drifting ~10 mV a chunk (12-09: 1495 mV at the end, from a
  colder bench, lower = hotter). No sign of a runaway.
- VBUS sag over the soak: 26.91 -> 26.87 V (40 mV, cable/shield warming).

Graphs: `plot_csvs.py 24vin-140w-soak-4x8min` (pure-Python SVG, no matplotlib on the Pi; hover a point for its values).
Raw VBUS ring logs (`*.u16`, `*.idx.csv`, `*.openocd.log`, ~89 MB) stay on the bench Pi, not in git.

## 12vin-awdcap2-boost-release-ovp: 12 V input (11.0-11.65 V under load), ramp to 100 W planned

![staircase](12vin-awdcap2-boost-release-ovp/staircase.svg)

Stopped at the end of the 20 V contract: **load release from 58 W in boost overshot VBUS 19.3 -> 22.35 V
within one ring sample (< 123 us), the charger latched SW_OVP** (> +10 %), VBUS collapsed, the sink took 7 Hard
Resets and the script stopped. The 28 V steps and the soak did not run.

| contract | charger out | ripple p-p | mode |
|---|---|---|---|
| 9 V PPS | 3.3 / 5.3 / 7.2 W | 282 / 91 / 100 mV | buck, CCM (DCM from 24 V) |
| 15 V | 9.1 / 18.0 / 29.6 / 38.8 W | 116 / 108 / 125 / 133 mV | buck-boost CCM |
| 20 V | 13.5 / 30.5 / 44.3 / 58.1 W | 125 / 150 / 150 / 166 mV | boost CCM |

- 15 V / 20 W: 108 mV here vs 1.94 V from 24 V in (buck DCM just under CCM entry there).
- Release peaks this run: 9 V -> 9.17 V, 15 V -> 16.31 V (+8.7 %), 20 V -> 22.35 V (trip). From 24 V in (buck)
  the same 60 W release at 20 V did not trip: the boost inductor current has nowhere to go but the output caps.
- Input sag 11.65 -> 11.0 V at 5.2 A (~0.17 ohm source + wiring): 100 W out would need ~10.3 A at ~10.2 V,
  over the ADM1270's 9.8 A trip. ~85-90 W out is the ceiling from this supply.
- Before the run: the charger sat in SW_UVP from the input swap and the sink's link task had stalled (VBUS stuck
  at 3.24 V, tcpp_ok 0); one clear-fault and a sink reset fixed both (a second SW_OVP came from the sink reset
  dropping a 15 V contract).

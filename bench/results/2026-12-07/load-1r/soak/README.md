# 28 V / 5 A soak into the 1 Ω (2026-12-07 evening)

Charger image 9dd2790b (b9f57b7 + `PD_EPR_28V_CURRENT_MA` 5000), mode 0, BUCK_BOOST at 28 V from
24.5 V. Buck load 0.3.0 `multi-phase`, recalibrated taps, `--ballast 1 --stages 2 --limit-ma 5000`, stage 2
(phases 1+3) throughout. `soak.sh`: 60 s `bu load run` chunks (the load disarms for 1–2 s between chunks and
ramps back at 5 V/s), scope CH1 (on the resistor) and the charger's output read 30 s into each chunk.

| File | Target | Minutes | At the resistor (CH1²/1 Ω) | Charger out | Load efficiency | NTC mean, first → last |
|---|---|---|---|---|---|---|
| `soak_60000mW_part1.csv` | 60 W | 4 | 57.0–60.2 W | 70.0–70.7 W | 82 % | 1604 → 1243 mV |
| `soak_60000mW.csv` | 60 W | 11 | 56.7–60.4 W | 69.5–71.1 W | 82 % | 1200 → 841 mV |
| `soak_70000mW.csv` | 70 W | 15 | 68.5–69.5 W | 79.9–82.0 W | 85 % | 978 → 741 mV |

No load fault, no charger fault, no sink Hard Reset during any soak minute. The load's input held 27.78–27.93 V.

- **NTC** (TR1 to GND, R18 pull-up, values not in the schematic): falling mV = hotter (user). If both are
  10 kΩ with B = 3950: 22 °C at rest (1737 mV), about 57 °C at 70 W, flat from minute 12 (758, 758, 742,
  741 mV). Part 1 stopped on a guard that tested the chunk minimum (single samples 200 mV below the mean);
  the guard now tests the mean, floor 700 mV.
- **Contact resistance, buck +OUT → resistor:** minutes 2–4 of part 1 and 1–8 of part 2 lost 0.18–0.21 V
  (about 24 mΩ extra, 3 W); it cleared by itself at part 2 minute 9. After the user reseated the contacts the
  70 W soak started at 39 mV (5 mΩ at 8.3 A), drifting to 80–90 mV as the leads warmed. Part 2 was stopped at
  minute 11 on the user's call (wiring between charger and buck felt suspect).
- **The reseat** (between part 2 and the 70 W soak) latched the charger in `SW_UVP`; the PD stack then
  looped `VBUS_ON_FAILED` → Hard Reset (45 by the time it was read). One `clear-fault` (logged in
  `../../.fault_clears`) and it renegotiated by itself.
- **Charger efficiency is not measured here.**
  - Its output is solid: its own I_out (2.86–2.92 A) matches the user's ammeter in VBUS (2.924 A).
  - Its own input reading gives 100–107 % (`charger_70000mW.csv`). The INA293 is sampled once per period,
    which misses part of the pulsed buck-boost input current.
  - The bench PSU's display read 3.11 A with the scope's CH1 ground clip on the resistor's negative end, and
    3.39 A with the clip off. So about 0.28 A of return current ran through the scope's ground (also the
    1.3–2.3 V of spikes on CH1).
  - 3.39 A × 24.0–24.5 V = 81–83 W against 81–82 W out is still 98–100 %, above what a 4-switch converter
    does (expect 94–96 %, about 3.5–3.6 A). The PSU's display at about 5 % of its range is not accurate
    enough; use the ammeter in the input lead.
  - PSU to resistor overall: about 69 W / 83 W = 84 %.
- **Current sense, stage 2:** 5.19–5.42 A read against 8.3 A real (0.63–0.65), above the 0.5
  `ballast_mismatch` limit.

# 137 W soak with the buck fan, 8-minute chunks (2026-12-09)

Charger: INA293A1 back on IL (20 V/V, 0 V at 0 A; `IL_SENSE_DIFF` 0, zero search skipped), mode 0,
BUCK_BOOST, 28 V / 5 A EPR. Load: QT Py buck 0.4.0, 1 Ω ballast, stage 3, `--at-source --p 137000`.
Fan on the buck (FAN_ENABLE, QT Py TX / GPIO20), driven high by the load whenever a stage runs.
`soak8.sh`: 4 × 8 min on, 2 min off (the resistor's 8-in-10 duty). Started cold (NTC 1766 mV).

| Chunk | Rest NTC before | NTC mean, min 1 → 8 [mV] |
|---|---|---|
| 1 | 1766 | 1676, 1584, 1561, 1552, 1541, 1531, 1527, 1526 |
| 2 | 1566 | 1547, 1532, 1531, 1526, 1522, 1512, 1516, 1516 |
| 3 | 1545 | 1528, 1519, 1516, 1518, 1511, 1505, 1501, 1502 |
| 4 | 1536 | 1522, 1515, 1509, 1506, 1502, 1507, 1497, 1495 |

Per-minute data: `minutes.csv`; full TEL per chunk: `chunkN_load_run.json.gz`.

- **No load fault, no charger fault, no PD reset in 32 minutes on.** psrc 136.9–137.1 W (minute 1 of
  each chunk 133.8 W: the ramp), 114.2–114.4 W at the resistor. Charger's own readings 133.4–137.6 W
  out, 131.3–135.1 W in (the in/out disagreement from 2026-12-08 stands).
- **Temperature levels.** A single exponential over minutes 2–8 of all chunks (8 on / 2 off as
  continuous time) fits 1506 mV, τ 7.3 min, rms 7.4 mV. The data is already under that (1495 mV at
  the end), with a slow drift of about 7–14 mV per 10-minute cycle left: the asymptote is about
  1470–1500 mV.
- On the 10k/10k, B 3950 guess (values not on the schematic): 1766 mV ≈ 22 °C, 1495 mV ≈ 29 °C,
  1470 mV ≈ 30 °C. Without the fan (2026-12-08) the same load reached 558 mV (≈ 66 °C) in 8 minutes
  and had not levelled.
- The per-minute NTC minimum runs about 110 mV under the mean (1384–1523 mV): ADC noise during
  switching, not temperature.

# 137 W from the charger into the 1 Ω (2026-12-08)

Charger 46cfc10c (fixed-contract limit = the PDO's current, 5 A at 28 V EPR; SW_OCP at ID_MON full
scale), mode 0, BUCK_BOOST. Buck load 0.4.0 `multi-phase`, `--at-source --p 137000` (the efficiency
curve turns it into about 114 W at the resistor), stage 3. `soak.sh`: 60 s chunks, the load disarms
for 1–2 s between them.

| Min | Load: P_out / psrc | CH1 → resistor (/1.0155 Ω) | Charger self: in | Charger self: out | NTC mean |
|---|---|---|---|---|---|
| 1 | 114.3 / 137.0 W | 10.746 V, 113.7 W | 23.70 V, 5.34 A | 27.98 V, 4.77 A, 133.5 W | 1368 mV |
| 2 | 114.3 / 137.1 W | 10.769 V, 114.2 W | 23.68 V, 5.47 A | 28.20 V, 4.77 A, 134.5 W | 1187 mV |
| 3 | 114.2 / 136.9 W | 10.755 V, 113.9 W | 23.70 V, 5.47 A | 27.99 V, 4.76 A, 133.4 W | 1031 mV |
| 4 | 114.1 / 136.9 W | 10.780 V, 114.4 W | 23.66 V, 5.44 A | 27.89 V, 4.76 A, 132.7 W | 911 mV |

No load fault, no charger fault, no PD reset. The load's input held 27.81–27.85 V.

**Minute 5 stopped on the host side at 15.5 s.** The load was running normally (114–115 W, stage 3, no
fault) when `bu load run` disarmed it; the TEL frames show the host's target dropping to 0. Its JSON
reply (with the reason) was overwritten by the script, which now keeps it (`stop_chunk*_bu.txt`).
`chunk5_stopped_load_run.json` is the TEL record.

**The user's meters** (minute 1–2): VIN clamp meter 5.54 A, VBUS series ammeter 4.795 A; at the
charger's ceramic bypass 24.47 V in and 28.28 V out. That is 135.6 W in and 135.6 W out: 100 %, which
is not physical. At least one current reads about 2–4 % off. The VBUS ammeter agreed with the
charger's own I_out (4.77 A, 0.5 % low), as on 2026-12-07.
- The charger's own V_in reads 23.68–23.70 V against 24.47 V at the bypass: 3.2 % low.
- Its own I_in (5.34–5.47 A, the INA293) is within 1.5–3.6 % of the clamp. So two independent input
  current readings agree on about 5.4–5.5 A. True efficiency at 97 % would need 5.71 A.
- **Charger efficiency at 135 W: 98–100 % on these meters, not resolved.** A DC clamp's ±2 % plus zero
  offset covers most of the gap.

**Load:** the real source power (135.6 W at the bypass) against the curve's 137 W estimate is 1 %
apart. Charger output to resistor: 114 / 135.6 = 84 %.

**Temperature:** the NTC mean fell 120–180 mV a minute and had not levelled (911 mV at minute 4,
against 741 mV at the end of 15 minutes at 70 W). At that rate it would reach the 700 mV guard in
about minute 6.

## Rerun (`soak_src137000mW.csv`, run 1 is now `soak_src137000mW_run1.csv`)

Started with the buck still warm (NTC 1197 mV at rest; about 1740 mV cold). Six minutes, then the
temperature guard stopped it (minute 6 mean 679 mV < 700; `stop_chunk6_bu.txt`, `ok: true`, no fault).

| Min | Load P_out / psrc | Load I | CH1 | Charger self: in | Charger self: out | NTC mean |
|---|---|---|---|---|---|---|
| 1 | 114.3 / 137.0 W | 11.13 A | 10.933 V | 23.70 V, 5.37 A | 27.94 V, 4.75 A, 132.8 W | 1080 mV |
| 2 | 114.3 / 137.1 W | 11.21 A | 10.951 V | 23.68 V, 5.38 A | 28.04 V, 4.75 A, 133.3 W | 949 mV |
| 3 | 114.3 / 137.0 W | 11.24 A | 10.966 V | 23.68 V, 5.37 A | 27.96 V, 4.76 A, 133.0 W | 841 mV |
| 4 | 114.4 / 137.2 W | 11.31 A | 10.874 V | 23.64 V, 5.38 A | 27.98 V, 4.73 A, 132.3 W | 788 mV |
| 5 | 114.3 / 137.1 W | 11.36 A | 10.849 V | 23.63 V, 5.37 A | 27.77 V, 4.75 A, 131.8 W | 716 mV |
| 6 | 114.2 / 136.9 W | 11.39 A | 10.981 V | 23.64 V, 5.38 A | 28.13 V, 4.73 A, 133.0 W | 679 mV |

No load fault, no charger fault, no PD reset. Minute 5 of run 1 (the host-side stop) did not recur.
- **NTC:** 130, 110, 50, 70, 40 mV a minute: slowing, but under the 700 mV guard at minute 6. The
  10k/10k, B 3950 guess puts 679 mV at about 60 °C (values not on the schematic).
- **CH1 read 10.85–10.98 V against the load's +OUT tap at 10.77 V.** In run 1 they agreed (10.75 vs
  10.77). The resistor's voltage cannot exceed the buck's output, so CH1 (or its ground) changed
  between runs. Its powers here are not used.
- **The load's current reading rose 2.4 % (11.13 → 11.39 A) at constant V_out** while a hotter
  resistor should draw less: the stage 3 sense gain drifts with temperature.

## Duty test: 8 on, 2 off, 8 on (`duty.sh`, `duty_a.csv`, `duty_b.csv`)

The user's 10-minute duty for the resistor, at 137 W from the charger (about 114 W at the resistor).
Buck NTC stop lowered to 550 mV for this (user's call; about 68 °C on the 10k/10k guess). Started with
the buck at 978 mV.

- **Period A: all 8 minutes.** P_out 114.2–114.4 W, psrc 136.9–137.2 W; charger 131.6–133.6 W out
  (its own readings), its I_in 5.37–5.47 A. NTC 898 → 818 → 751 → 693 → 657 → 614 → 598 → 558 mV.
- **2 minutes off.** NTC back to about 700 mV.
- **Period B: 7 minutes,** then the 550 mV stop (minute 7 mean 540 mV; `duty_b_stop_chunk7_bu.txt`,
  `ok: true`, no fault). P_out 114.2–114.4 W, charger 131.9–133.9 W. NTC 701 → 665 → 623 → 596 →
  572 → 551 → 540 mV, falling 11–42 mV a minute at the end.
- No load fault, no charger fault, no PD reset in either period: 15 of the 16 minutes on.
- **The buck, not the resistor, is the limit** for this duty at 114 W: its NTC does not level within
  8 minutes, and 2 minutes off recovers only about 150 mV of the 340 mV it fell.

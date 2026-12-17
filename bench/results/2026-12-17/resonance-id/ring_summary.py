#!/usr/bin/env python3
"""One summary line from a ring_fit.py JSON and the `bu regulator status` taken with the capture.

    ring_summary.py ring_9000.json ring_9000.status.json
"""
import json
import sys

f = json.load(open(sys.argv[1]))
s = json.load(open(sys.argv[2])) if len(sys.argv) > 2 else {}
c = s.get("control", {})
lc = f.get("lc", {})
print("%5s mV  mode %-10s f %.3f MHz  C_eq %.2f nF  C_SW1 %s  C_SW2 %s  phase %s  zeta %s" % (
    c.get("target_mv"), c.get("mode"), lc.get("f_hz", 0) / 1e6, lc.get("c_eq_f", 0) * 1e9,
    "%.2f nF" % (lc["c_CH2_f"] * 1e9) if "c_CH2_f" in lc else "-",
    "%.2f nF" % (lc["c_CH3_f"] * 1e9) if "c_CH3_f" in lc else "-",
    "%.0f deg" % lc["phase_diff_deg"] if "phase_diff_deg" in lc else "-",
    "/".join("%.3f" % v["zeta"] for v in f["channels"].values() if v.get("ok"))))

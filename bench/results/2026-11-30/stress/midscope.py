#!/usr/bin/env python3
"""Mid-range PPS (or `full <mode>`: PPS 5-21 V in 0.5 V steps, fixed PDOs and EPR 28 V) (7-12 V) with V_out on the scope (CH4, HRES, 2 ms/div, 20 MHz BWL):
mode 0 (duty law) against mode 3 (PCMC_CCM_DE).  python3 midscope.py  (from the repo root)."""
import json, subprocess, time
BU = ["timeout", "60", "tools/bringup/bu"]
OUT = "bench/results/2026-11-30/stress/midscope.jsonl"
def bu(*a):
    o = subprocess.run(BU + [str(x) for x in a], capture_output=True, text=True).stdout
    try: return json.loads(o)
    except json.JSONDecodeError: return {"raw": o[-300:]}
def scope(n=4):
    r = [bu("scope", "measure", "CHAN4", "--items", "VAVG,VPP,VMAX,VMIN").get("measurements", {}).get("CHAN4", {}) for _ in range(n)]
    r = [x for x in r if None not in (x.get("VPP"), x.get("VAVG"), x.get("VMIN"), x.get("VMAX"))]
    return {"vavg": round(sum(x["VAVG"] for x in r) / len(r), 3) if r else None,
            "vpp_max": max((x["VPP"] for x in r), default=None), "vpp_med": sorted(x["VPP"] for x in r)[len(r) // 2] if r else None,
            "vmin": min((x["VMIN"] for x in r), default=None), "vmax": max((x["VMAX"] for x in r), default=None)}
import sys
f = open(OUT, "a")
up = [7000 + 250 * i for i in range(21)]
modes = (0, 3)
if len(sys.argv) > 1 and sys.argv[1] == "full":       # full band, one mode: python3 midscope.py full <mode>
    OUT = OUT.replace("midscope", "fullscope"); f = open(OUT, "a")
    up = list(range(int(sys.argv[3]) if len(sys.argv) > 3 else 5000, 21001, 500)); modes = (int(sys.argv[2]),)
for mode in modes:
    bu("sink", "pps", 5000, "--until", "contract", "--timeout", 5); time.sleep(1)
    bu("mem", "write", "regulator_pcmc_ccm", mode, "--type", "u8")
    for d, seq in (("up", up), ("down", up[::-1])):
        for mv in seq:
            bu("sink", "pps", mv, "--until", "contract", "--timeout", 5); time.sleep(1.0)
            bu("scope", "chan", 4, "--scale", 0.2 if mv <= 12000 else 0.5, "--offset", -mv / 1000.0)
            time.sleep(0.5)
            s = scope()
            r = bu("regulator", "status"); c = r.get("control", {})
            if r.get("state") == "FAULT":
                bu("regulator", "clear-fault"); bu("sink", "rd", "both", "--until", "contract", "--wait", 4)
            row = {"mode": mode, "dir": d, "mv": mv, "state": r.get("state"), "fault": r.get("fault_source"),
                   "ccm": c.get("ccm_active"), "v_out_adc": r.get("adc", {}).get("v_out_mv"), **s}
            f.write(json.dumps(row) + "\n"); f.flush()
            print(f"m{mode} {d:4} {mv:5} {row['state']} ccm={row['ccm']} adc={row['v_out_adc']} avg={s['vavg']} pp_med={s['vpp_med']} pp_max={s['vpp_max']} min={s['vmin']}", flush=True)
if len(sys.argv) > 1 and sys.argv[1] == "full":
    in_epr = False
    for mv, epr in ((5000, 0), (9000, 0), (15000, 0), (20000, 0), (28000, 1), (20000, 1), (9000, 1), (28000, 1), (5000, 1)):
        if epr and not in_epr:
            bu("sink", "epr", 140, "--wait", 4); in_epr = True
        bu("sink", "req", mv, "--until", "contract", "--timeout", 5); time.sleep(1.5)
        bu("scope", "chan", 4, "--scale", 0.2 if mv <= 12000 else 0.5, "--offset", -mv / 1000.0); time.sleep(0.5)
        s = scope(); r = bu("regulator", "status"); c = r.get("control", {})
        row = {"mode": modes[0], "dir": "fixed_epr" if epr else "fixed", "mv": mv, "state": r.get("state"),
               "fault": r.get("fault_source"), "ccm": c.get("ccm_active"), "v_out_adc": r.get("adc", {}).get("v_out_mv"), **s}
        f.write(json.dumps(row) + "\n"); f.flush()
        print(f"m{modes[0]} {row['dir']:9} {mv:5} {row['state']} ccm={row['ccm']} adc={row['v_out_adc']} avg={s['vavg']} pp_med={s['vpp_med']} pp_max={s['vpp_max']} min={s['vmin']} max={s['vmax']}", flush=True)
    bu("sink", "eprexit", "--wait", 3)
bu("sink", "pps", 5000, "--until", "contract", "--timeout", 5)
if not (len(sys.argv) > 1 and sys.argv[1] == "full"):
    bu("mem", "write", "regulator_pcmc_ccm", 3, "--type", "u8")
    print("restored mode 3")

#!/usr/bin/env python3
"""release_tune.py: calibrate the G431 sink's VBUS reading, then sweep the AWD reject cap
(regulator_awd_max_rejects) over load-on / load-release steps and compare the release overshoot.

Run from anywhere in the repo, in a terminal (the calibration asks for meter readings):

    python3 bench/results/2026-12-12/release_tune.py                    # cal, then the sweep
    python3 bench/results/2026-12-12/release_tune.py --no-cal           # sweep only
    python3 bench/results/2026-12-12/release_tune.py --cal-only
    python3 bench/results/2026-12-12/release_tune.py --caps 3,4 --p 8000,15000 --reps 3

Calibration: at each --cal-mv contract, with no load, the script averages 2 s of the sink's VBUS ring and
the charger's V_out, then asks for your meter reading at the SRC1M1 VBUS (A0 side of the divider, or CN3:
no current flows, so they're the same). It fits meter = a * pin + b and prints the VBUS_DIVIDER_X1000 for
bench/pd-sink-g431/src/vbus_ring.rs. The sweep uses the fit for its numbers (cal.json is reused with
--no-cal if it exists).

Sweep: per cap, per load step, per rep: 2 s no load, `bu load run --p P` for --hold s, release, 3 s. The
sink ring (8 kSa/s) gives the step-on dip, the release peak, the settle and ripple; the charger gives the
AWD reject/mask counts, the AWD ISR cycle max, the PID ISR profile, CCM entries, and its V_out and I_out
halfway through the hold (cable + shield drop). A charger FAULT stops the sweep: no clear-fault here.
The cap goes back to what it was at the start (RAM only) unless --keep sets one.
"""
import argparse, json, os, signal, statistics as st, subprocess, sys, threading, time

ROOT = subprocess.run(["git", "rev-parse", "--show-toplevel"], capture_output=True, text=True,
                      cwd=os.path.dirname(os.path.abspath(__file__))).stdout.strip()
sys.path.insert(0, os.path.join(ROOT, "bench/results/2026-12-11/vbus-log"))
import ringload  # noqa: E402

BU = os.path.join(ROOT, "tools/bringup/bu")
VBUS_LOG = os.path.join(ROOT, "bench/pd-sink-g431/vbus_log.py")
PID_PROF = os.path.join(ROOT, "bench/results/2026-12-11/vbus-log/pid_prof.py")
HERE = os.path.dirname(os.path.abspath(__file__))
FIXED = {5000, 9000, 15000, 20000}
PIN_MV_PER_COUNT = 3300 / 4095
CAP_SYM = "regulator_awd_max_rejects"


def bu(*args, check=True, timeout=120, tries=2):
    for k in range(tries):
        r = subprocess.run([BU, *map(str, args)], capture_output=True, text=True, timeout=timeout, cwd=ROOT)
        try:
            d = json.loads(r.stdout)
        except json.JSONDecodeError:
            d = {"ok": False, "error": (r.stdout + r.stderr).strip()[-400:]}
        if d.get("ok"):
            return d
        time.sleep(0.5)
    if check:
        raise SystemExit(f"bu {' '.join(map(str, args))}: {d.get('error') or json.dumps(d)[:400]}")
    return d


def mem_u32(sym, count=1):
    v = bu("mem", "read", sym, "--type", "u32", "--count", count)["values"]
    return v if count > 1 else v[0]


def mem_w(sym, val):
    bu("mem", "write", sym, val, "--type", "u32")


def charger():
    return bu("regulator", "status")


def sink_status():
    return bu("sink", "status")["reply"][0]


def contract(mv):
    if mv in FIXED:
        d = bu("sink", "req", mv, 3000, "--until", "contract", "--timeout", 10, check=False)
    else:
        d = bu("sink", "pps", mv, 3000, "--until", "contract", "--timeout", 10, check=False)
    if not d.get("ok"):
        raise SystemExit(f"no {mv} mV contract: {d.get('error')}")


def park():
    bu("sink", "req", 5000, 3000, "--until", "contract", "--timeout", 8, check=False)
    bu("sink", "rd", "off", "--wait", 1, check=False)


def fault_stop(why, cap0):
    print(f"\n!! {why}")
    st_ = charger()
    print(f"   charger {st_['state']} {st_['fault_source']}  diagnosis: {st_.get('diagnosis')}")
    try:
        mem_w(CAP_SYM, cap0)
    except SystemExit:
        pass
    park()
    print("   sink parked, cap restored. Not clearing the fault: look at why first "
          "(`bu regulator status`), then `bu regulator clear-fault`.")
    sys.exit(2)


class Logger:
    """vbus_log.py in the background, stopped with SIGTERM."""

    def __init__(self, prefix, seconds=120):
        self.prefix = prefix
        self.out = open(prefix + ".log.json", "w")
        self.p = subprocess.Popen([sys.executable, VBUS_LOG, prefix, "--seconds", str(seconds)],
                                  stdout=self.out, stderr=subprocess.STDOUT, cwd=ROOT)
        time.sleep(1.0)
        if self.p.poll() is not None:
            raise SystemExit(f"vbus_log.py exited: see {prefix}.log.json")

    def stop(self):
        if self.p.poll() is None:
            self.p.send_signal(signal.SIGTERM)
        self.p.wait(timeout=15)
        self.out.close()
        return ringload.load(self.prefix)


class Ring:
    """Epoch-indexed view of a ringload capture, in mV through the calibration."""

    def __init__(self, r, cal):
        self.v = r["v"]
        self.pts = [(r["t0_epoch"] + h, i) for h, i, _ in r["idx"]]
        self.rate = r["rate"] or 8130.0
        self.sat = r["SAT"]
        self.a, self.b = cal

    def index(self, t):
        p = self.pts
        if t <= p[0][0]:
            return max(0, int(p[0][1] - (p[0][0] - t) * self.rate))
        for (t0, i0), (t1, i1) in zip(p, p[1:]):
            if t0 <= t <= t1:
                return int(i0 + (i1 - i0) * (t - t0) / max(t1 - t0, 1e-9))
        return int(p[-1][1] + (t - p[-1][0]) * self.rate)

    def mv(self, raw):
        return self.a * raw * PIN_MV_PER_COUNT + self.b

    def win(self, t0, t1):
        i0, i1 = max(0, self.index(t0)), min(len(self.v), self.index(t1))
        return [self.mv(x) for x in self.v[i0:i1]], self.v[i0:i1]

    def stats(self, t0, t1):
        w, raw = self.win(t0, t1)
        if len(w) < 10:
            return None
        s = sorted(w)
        n = len(s)
        # sustained extremes: max/min of a 3-sample rolling min/max (one-sample spikes don't count)
        smax = max(min(w[k:k + 3]) for k in range(n - 2))
        smin = min(max(w[k:k + 3]) for k in range(n - 2))
        return dict(mean=st.fmean(w), std=st.pstdev(w), p2p=s[int(n * .995) - 1] - s[int(n * .005)],
                    max=s[-1], min=s[0], smax=smax, smin=smin, n=n, sat=sum(x >= self.sat for x in raw))


# ---------------------------------------------------------------------------------------------- calibration
def calibrate(args, out):
    print("\n=== Sink VBUS calibration (no load) ===")
    print("Meter on the SRC1M1 VBUS (A0 / CN3) to GND. At each prompt type the reading in volts")
    print("(Enter skips the point, q ends the calibration).")
    pts = []
    for mv in args.cal_mv:
        contract(mv)
        time.sleep(2.0)
        lg = Logger(os.path.join(out, f"cal_{mv}"))
        cs = []
        for _ in range(3):
            cs.append(charger()["adc"]["v_out_mv"])
            time.sleep(0.4)
        r = lg.stop()
        v = r["v"]
        if not v:
            print(f"  {mv} mV: empty ring capture, skipped")
            continue
        raw = st.fmean(v)
        pin = raw * PIN_MV_PER_COUNT
        sink_now = pin * r["K"] / PIN_MV_PER_COUNT
        ch = st.fmean(cs)
        ans = input(f"  {mv / 1000:5.1f} V contract: sink reads {sink_now / 1000:7.3f} V, charger V_out "
                    f"{ch / 1000:7.3f} V.  Meter [V]: ").strip().lower()
        if ans == "q":
            break
        if not ans:
            continue
        try:
            m = float(ans)
        except ValueError:
            print("   not a number, skipped")
            continue
        m_mv = m if m > 100 else m * 1000
        pts.append(dict(contract_mv=mv, raw=raw, pin_mv=pin, sink_mv=sink_now, charger_mv=ch, meter_mv=m_mv))
    park()
    if not pts:
        print("  no points; the sweep uses the firmware's divider.")
        return None
    if len(pts) == 1:
        a, b = pts[0]["meter_mv"] / pts[0]["pin_mv"], 0.0
    else:
        xs, ys = [p["pin_mv"] for p in pts], [p["meter_mv"] for p in pts]
        mx, my = st.fmean(xs), st.fmean(ys)
        a = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sum((x - mx) ** 2 for x in xs)
        b = my - a * mx
    print(f"\n  fit: meter = {a:.4f} x pin_mV {b:+.0f} mV   (firmware divider {pts[0]['sink_mv'] / pts[0]['pin_mv']:.4f})")
    print(f"  {'contract':>8} {'meter':>8} {'sink':>8} {'sink err':>9} {'fit err':>8} {'charger':>8} {'chg err':>8}")
    for p in pts:
        fit = a * p["pin_mv"] + b
        print(f"  {p['contract_mv']:8d} {p['meter_mv']:8.0f} {p['sink_mv']:8.0f} "
              f"{100 * (p['sink_mv'] / p['meter_mv'] - 1):+8.2f}% {fit - p['meter_mv']:+7.0f}mV "
              f"{p['charger_mv']:8.0f} {100 * (p['charger_mv'] / p['meter_mv'] - 1):+7.2f}%")
    a0 = sum(p["meter_mv"] * p["pin_mv"] for p in pts) / sum(p["pin_mv"] ** 2 for p in pts)
    print(f"\n  vbus_ring.rs: VBUS_DIVIDER_X1000 = {round(a0 * 1000):_}   (gain only, through zero;"
          f" offset of the full fit {b:+.0f} mV)")
    cal = dict(a=a, b=b, a_zero=a0, points=pts, t=time.time())
    json.dump(cal, open(os.path.join(out, "cal.json"), "w"), indent=1)
    json.dump(cal, open(os.path.join(HERE, "cal.json"), "w"), indent=1)
    return cal


# ---------------------------------------------------------------------------------------------- sweep
def load_run(p_mw, args):
    return subprocess.run([BU, "load", "run", "--clear", "--ballast", "1", "--stages", "3", "--at-source",
                           "--p", str(p_mw), "--seconds", str(args.hold), "--limit-ma", str(args.limit_ma),
                           "--contract-mv", str(args.mv), "--vin-min-mv", str(int(args.mv * 0.85))],
                          capture_output=True, text=True, cwd=ROOT, timeout=args.hold + 60)


def one_run(cap, p_mw, rep, args, cal, out):
    tag = f"cap{cap}_p{p_mw}_r{rep}"
    bu("mem", "write", "regulator_cyc_awd+4", 0, "--type", "u32", check=False)   # [1] max, instrumentation
    subprocess.run([sys.executable, PID_PROF, "--reset"], capture_output=True, cwd=ROOT)
    c0 = charger()["control"]
    rej0, msk0 = mem_u32("regulator_awd_rejected"), mem_u32("regulator_awd_masked")
    hr0 = sink_status()["hard_resets"]
    lg = Logger(os.path.join(out, tag))
    time.sleep(2.0)
    mid = {}

    def sample_mid():
        time.sleep(args.hold / 2 + 2.5)   # load run arms in ~2 s
        try:
            mid.update(charger()["adc"])
        except SystemExit:
            pass
    th = threading.Thread(target=sample_mid, daemon=True)
    th.start()
    t_load0 = time.time()
    lr = load_run(p_mw, args)
    th.join(timeout=5)
    time.sleep(3.0)
    r = lg.stop()
    t_end = time.time()
    rej1, msk1 = mem_u32("regulator_awd_rejected"), mem_u32("regulator_awd_masked")
    cyc = mem_u32("regulator_cyc_awd", 3)
    prof = subprocess.run([sys.executable, PID_PROF], capture_output=True, text=True, cwd=ROOT).stdout
    chg = charger()
    hr1 = sink_status()["hard_resets"]
    res = dict(cap=cap, p_mw=p_mw, rep=rep, tag=tag, charger_state=chg["state"],
               charger_fault=chg["fault_source"], awd_rejects=rej1 - rej0, awd_masked=msk1 - msk0,
               awd_cyc_max=cyc[1], pid_prof=prof.splitlines()[0] if prof else "",
               ccm_entries=chg["control"]["ccm_entries"] - c0["ccm_entries"],
               sink_hard_resets=hr1 - hr0, seconds=t_end - t_load0, mid=mid)
    try:
        ld = json.loads(lr.stdout)
    except json.JSONDecodeError:
        ld = {"ok": False, "error": (lr.stdout + lr.stderr)[-300:]}
    json.dump(ld, open(os.path.join(out, tag + "_load.json"), "w"), indent=1)
    res["load_fault"] = ld.get("fault") if ld.get("ok") else ld.get("error")
    t_on = t_rel = None
    try:
        frames = json.load(open(os.path.join(ROOT, ld["file"])))
        for f in frames:
            if f.get("kind") != "TEL":
                continue
            t = ld["t0_unix"] + f["t_s"]
            if f["state"] != "off" and t_on is None:
                t_on = t
            elif f["state"] == "off" and t_on is not None and t_rel is None:
                t_rel = t
        res["load_pvi_mw"] = ld["steps"][0]["pvi_mw"]["mean"]
        res["load_vin_mv"] = ld["steps"][0]["vin_mv"]["mean"]
    except (KeyError, OSError, IndexError, TypeError, json.JSONDecodeError):
        pass
    if t_on and t_rel and r["v"]:
        ring = Ring(r, cal)
        res["noload"] = ring.stats(t_on - 1.6, t_on - 0.2)
        res["loaded"] = ring.stats(t_rel - 1.5, t_rel - 0.3)
        res["step_on"] = ring.stats(t_on - 0.1, t_on + 1.0)
        res["release"] = ring.stats(t_rel - 0.3, t_rel + 1.5)
        res["settled"] = ring.stats(t_rel + 1.5, t_rel + 2.5)
        if res["loaded"] and mid.get("i_out_ma"):
            drop = mid["v_out_mv"] - res["loaded"]["mean"]
            res["cable_drop_mv"] = drop
            res["cable_mohm"] = 1000 * drop / mid["i_out_ma"] if mid["i_out_ma"] > 200 else None
    else:
        res["error"] = "no load on/off edge or empty ring"
    json.dump(res, open(os.path.join(out, tag + ".json"), "w"), indent=1)
    return res


def fmt(res, mv):
    g = lambda k, f: (res.get(k) or {}).get(f, float("nan"))
    rel_pk = g("release", "smax")
    rel_os = rel_pk - g("settled", "mean")
    dip = g("noload", "mean") - g("step_on", "smin")
    m = res.get("pid_prof", "")
    pm = m.split("mean ")[1].split(" us")[0] if "mean " in m else "?"
    px = m.split("max ")[1].split(" us")[0] if "max " in m else "?"
    drop = res.get("cable_drop_mv")
    return (f"{res['cap']:>3} {res['p_mw'] / 1000:5.1f} {res['rep']:>2} {g('loaded', 'mean') / 1000:7.3f} "
            f"{dip:6.0f} {rel_pk / 1000:7.3f} {g('release', 'max') / 1000:7.3f} {rel_os:6.0f} "
            f"{100 * rel_pk / mv - 100:+5.1f}% {g('noload', 'p2p'):5.0f} {g('loaded', 'p2p'):5.0f} "
            f"{res['awd_rejects'] / max(res['seconds'], 1):8.0f} {res['awd_masked'] / max(res['seconds'], 1):7.0f} "
            f"{res['awd_cyc_max'] / 170:5.1f} {pm:>5}/{px:<5} {res['ccm_entries']:>3} "
            f"{'%5.0f' % drop if drop is not None else '    -'} {res['charger_state']:>7} {res['load_fault'] or ''}")


HDR = (f"{'cap':>3} {'P[W]':>5} {'rp':>2} {'V_load':>7} {'dip':>6} {'pk(3s)':>7} {'pk':>7} {'over':>6} "
       f"{'%OVP':>6} {'rip0':>5} {'ripL':>5} {'rej/s':>8} {'mask/s':>7} {'awdus':>5} {'pid us':>11} {'ccm':>3} "
       f"{'drop':>5} {'charger':>7} load")
UNITS = ("    (V)     W  -     V      mV     V       V      mV  vs set  mV p2p     "
         "rejects  masks   ISR max mean/max  entries mV")


def sweep(args, cal, out):
    a, b = (cal["a"], cal["b"]) if cal else (ringload_divider() * 1.0, 0.0)
    print(f"\n=== Release sweep at {args.mv / 1000:.1f} V: caps {args.caps}, loads {args.p} mW, "
          f"{args.reps} rep(s), {args.hold} s hold ===")
    print("   (sink scale: " + (f"calibrated a={a:.4f} b={b:+.0f} mV" if cal else "firmware divider, uncalibrated")
          + ")")
    bu("sink", "rd", "both", "--wait", 1, check=False)
    contract(args.mv)
    bu("sink", "tcpp", "1c", "--wait", 1, check=False)
    time.sleep(2.0)
    cap0 = mem_u32(CAP_SYM)
    rows = []
    print(HDR)
    try:
        for cap in args.caps:
            mem_w(CAP_SYM, cap)
            for p_mw in args.p:
                for rep in range(1, args.reps + 1):
                    res = one_run(cap, p_mw, rep, args, (a, b), out)
                    rows.append(res)
                    print(fmt(res, args.mv), flush=True)
                    if res["charger_state"] == "FAULT":
                        fault_stop(f"charger FAULT after cap {cap}, {p_mw} mW release", cap0)
                    if res["sink_hard_resets"]:
                        print(f"   ! sink saw {res['sink_hard_resets']} Hard Reset(s)")
                    if res["charger_state"] != "RUNNING":
                        contract(args.mv)
                        time.sleep(2.0)
    except KeyboardInterrupt:
        print("\n  interrupted")
    finally:
        keep = args.keep if args.keep is not None else cap0
        mem_w(CAP_SYM, keep)
        park()
        print(f"\n  cap set to {keep} (RAM only; a reset brings back the build's default). Sink parked.")
    json.dump(rows, open(os.path.join(out, "sweep.json"), "w"), indent=1)
    summary(rows, args)


def ringload_divider():
    return 10.256


def summary(rows, args):
    by = {}
    for r in rows:
        if r.get("release") and r.get("settled"):
            by.setdefault(r["cap"], []).append(r)
    if not by:
        return
    print(f"\n  {'cap':>3} {'worst pk':>9} {'mean over':>9} {'rip0':>5} {'ripL':>5} {'rej/s':>7} {'mask/s':>7} {'awd us':>6}")
    best = None
    for cap, rs in by.items():
        pk = max(r["release"]["smax"] for r in rs)
        ov = st.fmean(r["release"]["smax"] - r["settled"]["mean"] for r in rs)
        r0 = st.fmean(r["noload"]["p2p"] for r in rs if r.get("noload"))
        rl = st.fmean(r["loaded"]["p2p"] for r in rs if r.get("loaded"))
        rj = st.fmean(r["awd_rejects"] / r["seconds"] for r in rs)
        mk = st.fmean(r["awd_masked"] / r["seconds"] for r in rs)
        cy = max(r["awd_cyc_max"] for r in rs) / 170
        print(f"  {cap:>3} {pk / 1000:8.3f}V {ov:8.0f}mV {r0:5.0f} {rl:5.0f} {rj:7.0f} {mk:7.0f} {cy:6.1f}")
        if best is None or ov < best[1]:
            best = (cap, ov)
    print(f"\n  lowest mean release overshoot: cap {best[0]} ({best[1]:.0f} mV). Results: {os.path.relpath(args.out, ROOT)}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--caps", default="2,3,4,6,0", help="AWD reject caps to try (0 = no cap)")
    ap.add_argument("--p", default="8000,15000", help="load steps, charger output power [mW]")
    ap.add_argument("--mv", type=int, default=15000, help="sweep contract [mV]")
    ap.add_argument("--hold", type=float, default=6.0, help="seconds at load per step")
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--limit-ma", type=int, default=2500)
    ap.add_argument("--cal-mv", default="5000,9000,15000,20000",
                    help="calibration contracts (5/9/15/20 V fixed, others PPS)")
    ap.add_argument("--no-cal", action="store_true")
    ap.add_argument("--cal-only", action="store_true")
    ap.add_argument("--keep", type=int, help="leave this cap in RAM at the end (default: restore)")
    ap.add_argument("--out", help="results dir (default release_<time> next to this script)")
    args = ap.parse_args()
    args.caps = [int(x) for x in args.caps.split(",")]
    args.p = [int(x) for x in args.p.split(",")]
    args.cal_mv = [int(x) for x in args.cal_mv.split(",")]
    if args.mv < 12000 and max(args.p) > 9000:
        raise SystemExit("bench rule: at most 9 W below 12 V")
    args.out = args.out or os.path.join(HERE, time.strftime("release_%H%M%S"))
    os.makedirs(args.out, exist_ok=True)

    chg = charger()
    if chg["state"] == "FAULT":
        raise SystemExit(f"charger in FAULT {chg['fault_source']}: look at it before running this")
    try:
        mem_u32(CAP_SYM)
    except SystemExit:
        raise SystemExit(f"{CAP_SYM} not in the flashed ELF: build and flash the charger first")

    cal = None
    if not args.no_cal:
        cal = calibrate(args, args.out)
    elif os.path.exists(os.path.join(HERE, "cal.json")):
        cal = json.load(open(os.path.join(HERE, "cal.json")))
        print(f"using {os.path.relpath(os.path.join(HERE, 'cal.json'), ROOT)}: a={cal['a']:.4f} b={cal['b']:+.0f} mV")
    if args.cal_only:
        return
    sweep(args, cal, args.out)


if __name__ == "__main__":
    main()

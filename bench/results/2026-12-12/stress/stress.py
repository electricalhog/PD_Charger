#!/usr/bin/env python3
"""stress.py: power staircase with efficiency points (9 V PPS -> 15 V -> 20 V -> 28 V EPR AVS up to 140 W),
then a 140 W soak at 28 V in 8-minute chunks, with the sink's VBUS (A0 at the SRC1M1, the load's input
side) logged at 8 kSa/s over SWD for the whole run.

    python3 bench/results/2026-12-12/stress/stress.py                 # staircase + 4 soak chunks
    python3 bench/results/2026-12-12/stress/stress.py --no-sweep --chunks 2
    python3 bench/results/2026-12-12/stress/stress.py --no-soak

Per staircase step (STEP_S at each power, one `bu load run --p a,b,c` per contract so the load stays armed):
  charger: V_in, I_in, V_out, I_out (its own ADC, sampled every ~2 s), mode, CCM, current-limit flag
  load:    VIN tap, P at its input (pvi), P into the resistor (pout), source-power estimate (psrc)
  sink:    VBUS at the receptacle (mean, p2p ripple, min, max) from the ring
  -> charger eta (its own in/out: the in/out sensors disagree by a few %, 2026-12-08), cable + shield drop and
     resistance (charger V_out - sink VBUS over I_out), load eta (pout / pvi).
Soak: per minute the load's TEL means (NTC temp_mv: lower = hotter) + the charger and the sink ring.

Stops (and parks the sink, no clear-fault) on: charger not RUNNING, a load fault, a contract that doesn't
come, sink VBUS under 85 % of the contract, a sink Hard Reset, or a load NTC minute mean under --temp-min
(1000 mV ~ 45-50 C on the 10k/B3950 guess; 12-09 with the fan levelled at ~1500 mV, without it hit 558).
Bench limits: <= 9 W under 12 V (the load's gate drive runs from VIN); the load trips ~77 W at 20 V.
"""
import argparse, json, os, statistics as st, subprocess, sys, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import release_tune as rt  # noqa: E402  (bu helpers, Logger, Ring)

ROOT = rt.ROOT

STAIRS = [  # (kind, mV, [P_mW at source], contract mA)
    ("PPS", 9000, [3000, 6000, 9000], 3000),
    ("FIX", 15000, [10000, 20000, 30000, 40000], 3000),
    ("FIX", 20000, [15000, 30000, 45000, 60000], 3000),
    ("AVS", 28000, [20000, 40000, 60000, 80000, 100000, 120000, 130000, 140000], 5000),
]


class Stop(Exception):
    pass


def log(msg, fh=None):
    line = time.strftime("%H:%M:%S ") + msg
    print(line, flush=True)
    if fh:
        fh.write(line + "\n")
        fh.flush()


def sink():
    return rt.sink_status()


def get_contract(kind, mv, ma, state):
    """A contract at mv (EPR entry first for AVS). True when the sink reports it."""
    if kind == "AVS":
        if not state.get("epr"):
            rt.bu("sink", "req", 5000, 3000, "--until", "contract", "--timeout", 8, check=False)
            rt.bu("sink", "epr", 140, "--until", "contract", "--timeout", 12, check=False)
            state["epr"] = True
        rt.bu("sink", "avs", mv, ma, "--until", "contract", "--timeout", 8, check=False)
    elif kind == "PPS":
        rt.bu("sink", "pps", mv, ma, "--until", "contract", "--timeout", 8, check=False)
    else:
        rt.bu("sink", "req", mv, ma, "--until", "contract", "--timeout", 8, check=False)
    time.sleep(1.5)
    s = sink()
    ok = abs(s["contract_mv"] - mv) <= 150 and s["vbus_mv"] > 0.85 * mv
    return ok, s


class ChargerSampler(threading.Thread):
    """Charger status every ~period s while a load run is going: (epoch, dict)."""

    def __init__(self, period=2.0):
        super().__init__(daemon=True)
        self.period, self.rows, self.go = period, [], True

    def run(self):
        while self.go:
            t = time.time()
            d = rt.bu("regulator", "status", check=False)
            if d.get("ok"):
                c, a = d["control"], d["adc"]
                self.rows.append((t, dict(state=d["state"], fault=d["fault_source"], mode=c["mode"],
                                          ccm=c["ccm_active"], limiting=c.get("ccm_limiting", 0),
                                          vin=a["v_in_mv"], iin=a["i_in_ma"], vout=a["v_out_mv"], iout=a["i_out_ma"])))
                if d["state"] != "RUNNING":
                    return
            time.sleep(max(0.0, self.period - (time.time() - t)))

    def stop(self):
        self.go = False
        self.join(timeout=10)


def load_run(p_list, secs, contract_mv, limit_ma):
    vmin = int(contract_mv * 0.85)
    return subprocess.Popen([rt.BU, "load", "run", "--clear", "--ballast", "1", "--stages", "3", "--at-source",
                             "--p", ",".join(map(str, p_list)), "--seconds", str(secs), "--limit-ma", str(limit_ma),
                             "--contract-mv", str(contract_mv), "--vin-min-mv", str(vmin)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=ROOT)


def load_result(proc):
    out = proc.communicate()[0]
    try:
        d = json.loads(out)
    except json.JSONDecodeError:
        return {"ok": False, "error": out[-400:]}, []
    frames = []
    try:
        frames = [f for f in json.load(open(os.path.join(ROOT, d["file"]))) if f.get("kind") == "TEL"]
    except (KeyError, OSError, json.JSONDecodeError):
        pass
    return d, frames


def mean_of(rows, key):
    v = [r[key] for r in rows]
    return st.fmean(v) if v else float("nan")


def ring_view(prefix):
    """ringload.load with arrays (2 bytes a sample, not a tuple of ints): a soak chunk is ~8 M samples."""
    import array, re
    raw = array.array("H")
    with open(prefix + ".u16", "rb") as f:
        raw.frombytes(f.read())
    L = open(prefix + ".idx.csv").read().splitlines()
    hdr = dict(re.findall(r"(\w+)=([\d.]+)", L[0]))
    ch = int(hdr.get("channels", 1))
    div = int(hdr["divider_x1000"]) / 1000
    idx = [(float(a), int(b) // ch, int(g)) for a, b, g in (l.split(",") for l in L[2:] if l.count(",") == 2)]
    rate = (idx[-1][1] - idx[0][1]) / (idx[-1][0] - idx[0][0]) if len(idx) > 1 else 0
    r = dict(v=raw[0::ch], idx=idx, t0_epoch=float(hdr["t0_epoch"]), rate=rate, SAT=4087, K=3300 / 4095 * div)
    return rt.Ring(r, (div, 0.0))   # mV through the sink's (calibrated) divider


class Seg:
    """One vbus_log.py segment around one load run."""

    def __init__(self, out, name):
        self.prefix = os.path.join(out, "vbus_" + name)
        self.lg = rt.Logger(self.prefix, seconds=3600)

    def close(self):
        if self.lg.p.poll() is None:
            self.lg.p.send_signal(rt.signal.SIGTERM)
        self.lg.p.wait(timeout=20)
        self.lg.out.close()
        return ring_view(self.prefix)


def fault_check(rows, d, frames, s_before, tag):
    bad = []
    if rows and rows[-1][1]["state"] != "RUNNING":
        bad.append(f"charger {rows[-1][1]['state']} {rows[-1][1]['fault']}")
    # ok=False alone is not a stop: one garbled console line ("usage: cmd" ERR) clears it (24vin-140w-stopped-console-err, 15 V).
    last = d.get("last") or {}
    if (d.get("fault") not in (None, "none", {}) or d.get("stopped_early") or last.get("fault", "none") != "none"
            or "steps" not in d):
        bad.append(f"load fault={d.get('fault')} stopped_early={d.get('stopped_early')} last={last.get('fault')} "
                   f"err={str(d.get('error', ''))[:120]}")
    elif not d.get("ok"):
        log(f"   ({tag}: load ok=False with no fault: {[e.get('text') for e in d.get('errors', [])][:3]})")
    s = sink()
    if "hard_resets" not in s:   # 2026-12-13 12vin-awdcap0-boost-release-ovp: a status reply without it (sink busy after SW_OVP) -> KeyError
        bad.append(f"sink status unreadable: {str(s)[:120]}")
        s = s_before
    elif s["hard_resets"] > s_before["hard_resets"]:
        bad.append(f"sink Hard Reset(s) +{s['hard_resets'] - s_before['hard_resets']}")
    if bad:
        raise Stop(f"{tag}: " + "; ".join(bad))
    return s


# ------------------------------------------------------------------------------------------------- staircase
def staircase(args, out, fh):
    state = {}
    rows_out = []
    hdr = ("contract,P_set_W,charger_vin_V,charger_iin_A,charger_pin_W,charger_vout_V,charger_iout_A,charger_pout_W,"
           "charger_eta_pct,sink_vbus_V,sink_p2p_mV,sink_min_V,sink_max_V,drop_mV,cable_mohm,load_vin_V,load_pvi_W,"
           "load_pout_W,load_psrc_W,load_eta_pct,mode,ccm,limiting,n_chg")
    csv = open(os.path.join(out, "efficiency.csv"), "w")
    csv.write(hdr + "\n")
    log("staircase: contract | P set | charger in -> out (eta) | sink VBUS (p2p) | drop (R) | load pvi -> pout (eta)", fh)
    for kind, mv, plist, ma in STAIRS:
        plist = [p for p in plist if p <= args.max_w * 1000]
        if not plist:
            continue
        ok, s0 = get_contract(kind, mv, ma, state)
        if not ok:
            raise Stop(f"no {kind} {mv} mV contract (sink contract {s0['contract_mv']} mV, VBUS {s0['vbus_mv']} mV)")
        log(f"-- {kind} {mv / 1000:.1f} V contract, sink VBUS {s0['vbus_mv'] / 1000:.2f} V; steps {[p / 1000 for p in plist]} W", fh)
        seg = Seg(out, f"{kind}_{mv}")
        cs = ChargerSampler(2.0)
        lp = load_run(plist, args.step_s, mv, ma)
        cs.start()
        d, frames = load_result(lp)
        cs.stop()
        json.dump(d, open(os.path.join(out, f"load_{kind}_{mv}.json"), "w"), indent=1)
        ring = seg.close()
        t0 = d.get("t0_unix", 0)
        for i, p in enumerate(plist):
            fr = [f for f in frames if f.get("p_target") == p and f["state"] != "off"]
            if not fr:
                continue
            ta, tb = t0 + fr[0]["t_s"], t0 + fr[-1]["t_s"]
            ta = max(ta, tb - args.step_s * 0.6)   # the settled last 60 %
            fw = [f for f in fr if t0 + f["t_s"] >= ta]
            ch = [r for t, r in cs.rows if ta <= t <= tb]
            rs = ring.stats(ta, tb) or {}
            vin, iin = mean_of(ch, "vin"), mean_of(ch, "iin")
            vout, iout = mean_of(ch, "vout"), mean_of(ch, "iout")
            pin, pout = vin * iin / 1e6, vout * iout / 1e6
            lvin = st.fmean(f["vin_mv"] for f in fw) / 1000
            pvi = st.fmean(f["pvi_mw"] for f in fw) / 1000
            lpout = st.fmean(f["pout_mw"] for f in fw) / 1000
            psrc = st.fmean(f["psrc_mw"] for f in fw) / 1000
            vb = rs.get("mean", float("nan")) / 1000
            drop = vout - rs.get("mean", float("nan"))
            r_mohm = 1000 * drop / iout if iout > 300 else float("nan")
            row = [f"{kind}{mv // 1000}", p / 1000, vin / 1000, iin / 1000, pin, vout / 1000, iout / 1000, pout,
                   100 * pout / pin if pin > 0 else float("nan"), vb, rs.get("p2p", float("nan")),
                   rs.get("min", float("nan")) / 1000, rs.get("max", float("nan")) / 1000, drop, r_mohm, lvin, pvi,
                   lpout, psrc, 100 * lpout / pvi if pvi > 0 else float("nan"),
                   ch[-1]["mode"] if ch else "", sum(r["ccm"] for r in ch), sum(r["limiting"] for r in ch), len(ch)]
            csv.write(",".join(f"{x:.4g}" if isinstance(x, float) else str(x) for x in row) + "\n")
            csv.flush()
            rows_out.append(row)
            log(f"{kind}{mv // 1000:>2} {p / 1000:6.1f} W | {pin:6.1f} -> {pout:6.1f} W ({row[8]:5.1f} %) | "
                f"{vb:6.3f} V ({row[10]:4.0f} mV p2p) | {drop:5.0f} mV ({r_mohm:4.0f} mohm) | "
                f"{pvi:6.1f} -> {lpout:6.1f} W ({row[19]:4.1f} %) {row[20]} ccm {row[21]}/{len(ch)} lim {row[22]}", fh)
        fault_check(cs.rows, d, frames, s0, f"{kind} {mv}")
        time.sleep(3)
    csv.close()
    return state


# ------------------------------------------------------------------------------------------------- soak
def soak(args, out, fh, state):
    ok, s0 = get_contract("AVS", 28000, 5000, state)
    if not ok:
        raise Stop(f"no 28 V AVS contract for the soak (sink {s0['contract_mv']} mV)")
    csv = open(os.path.join(out, "soak_minutes.csv"), "w")
    csv.write("chunk,minute,t_s,psrc_W,pvi_W,pout_W,load_vin_V,temp_mv_mean,temp_mv_min,charger_state,"
              "charger_pin_W,charger_pout_W,charger_vout_V,charger_iout_A,sink_vbus_V,sink_p2p_mV,sink_min_V,limiting\n")
    t_start = time.time()
    for c in range(1, args.chunks + 1):
        st0 = rt.bu("load", "status")["reply"]["temp_mv"]
        log(f"== soak chunk {c}/{args.chunks}: {args.soak_w} W at 28 V for {args.chunk_s} s (load NTC at rest {st0} mV)", fh)
        seg = Seg(out, f"soak{c}")
        cs = ChargerSampler(5.0)
        lp = load_run([args.soak_w * 1000], args.chunk_s, 28000, 5000)
        cs.start()
        # watch the NTC through the charger-side clock: the load streams TEL to its own run; we check it after,
        # and per minute through the stop conditions on the charger
        d, frames = load_result(lp)
        cs.stop()
        json.dump(d, open(os.path.join(out, f"soak_chunk{c}_load.json"), "w"), indent=1)
        ring = seg.close()
        t0 = d.get("t0_unix", 0)
        on = [f for f in frames if f["state"] != "off"]
        hot = False
        for m in range(int(args.chunk_s // 60) + 1):
            fw = [f for f in on if m * 60 <= f["t_s"] - (on[0]["t_s"] if on else 0) < (m + 1) * 60]
            if len(fw) < 10:
                continue
            ta, tb = t0 + fw[0]["t_s"], t0 + fw[-1]["t_s"]
            ch = [r for t, r in cs.rows if ta <= t <= tb]
            rs = ring.stats(ta, tb) or {}
            tm = st.fmean(f["temp_mv"] for f in fw)
            row = [c, m + 1, round(ta - t_start), st.fmean(f["psrc_mw"] for f in fw) / 1000,
                   st.fmean(f["pvi_mw"] for f in fw) / 1000, st.fmean(f["pout_mw"] for f in fw) / 1000,
                   st.fmean(f["vin_mv"] for f in fw) / 1000, tm, min(f["temp_mv"] for f in fw),
                   ch[-1]["state"] if ch else "?", mean_of(ch, "vin") * mean_of(ch, "iin") / 1e6,
                   mean_of(ch, "vout") * mean_of(ch, "iout") / 1e6, mean_of(ch, "vout") / 1000,
                   mean_of(ch, "iout") / 1000, rs.get("mean", float("nan")) / 1000, rs.get("p2p", float("nan")),
                   rs.get("min", float("nan")) / 1000, sum(r["limiting"] for r in ch)]
            csv.write(",".join(f"{x:.4g}" if isinstance(x, float) else str(x) for x in row) + "\n")
            csv.flush()
            log(f"   chunk {c} min {m + 1}: psrc {row[3]:6.1f} W, resistor {row[5]:6.1f} W, charger {row[10]:6.1f} -> "
                f"{row[11]:6.1f} W, VBUS {row[14]:6.3f} V ({row[15]:4.0f} mV p2p, min {row[16]:6.3f}), "
                f"NTC {tm:5.0f} mV, lim {row[17]}", fh)
            if tm < args.temp_min:
                hot = True
        fault_check(cs.rows, d, frames, s0, f"soak chunk {c}")
        if hot:
            raise Stop(f"load NTC under {args.temp_min} mV in chunk {c}: too hot (fan?)")
        if c < args.chunks:
            log(f"   rest {args.rest_s} s", fh)
            time.sleep(args.rest_s)
    csv.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-sweep", action="store_true")
    ap.add_argument("--no-soak", action="store_true")
    ap.add_argument("--max-w", type=float, default=140, help="highest staircase step [W]")
    ap.add_argument("--step-s", type=int, default=20, help="seconds per staircase step")
    ap.add_argument("--soak-w", type=int, default=140)
    ap.add_argument("--chunks", type=int, default=4)
    ap.add_argument("--chunk-s", type=int, default=480)
    ap.add_argument("--rest-s", type=int, default=120)
    ap.add_argument("--temp-min", type=int, default=1000, help="stop under this load NTC minute mean [mV]")
    ap.add_argument("--out")
    args = ap.parse_args()
    out = args.out or os.path.join(HERE, time.strftime("run_%H%M%S"))
    os.makedirs(out, exist_ok=True)
    fh = open(os.path.join(out, "stress.log"), "w")

    chg = rt.charger()
    if chg["state"] == "FAULT":
        raise SystemExit(f"charger in FAULT {chg['fault_source']}: look at it first")
    pd0 = rt.bu("pd", "status")["watchdog"]["reboots"]
    log(f"out {os.path.relpath(out, ROOT)}; charger {chg['state']}, PD watchdog reboots {pd0}, "
        f"load NTC {rt.bu('load', 'status')['reply']['temp_mv']} mV", fh)
    rt.bu("sink", "rd", "both", "--wait", 1, check=False)
    rt.bu("sink", "req", 5000, 3000, "--until", "contract", "--timeout", 8, check=False)
    rt.bu("sink", "tcpp", "1c", "--wait", 1, check=False)
    code = 0
    state = {}
    try:
        if not args.no_sweep:
            state = staircase(args, out, fh) or {}
        if not args.no_soak:
            soak(args, out, fh, state)
        log("DONE: no stop condition", fh)
    except Stop as e:
        log(f"STOP: {e}", fh)
        code = 2
    except KeyboardInterrupt:
        log("interrupted", fh)
        code = 130
    finally:
        subprocess.run(["pkill", "-TERM", "-f", "vbus_log.py " + out], check=False)
        rt.bu("sink", "req", 5000, 3000, "--until", "contract", "--timeout", 8, check=False)
        rt.bu("sink", "eprexit", "--wait", 2, check=False)
        rt.bu("sink", "req", 5000, 3000, "--until", "contract", "--timeout", 8, check=False)
        rt.bu("sink", "rd", "off", "--wait", 1, check=False)
        chg = rt.charger()
        pd1 = rt.bu("pd", "status", check=False).get("watchdog", {}).get("reboots", "?")
        log(f"parked. charger {chg['state']} {chg['fault_source']}, PD watchdog reboots {pd0} -> {pd1}", fh)
    sys.exit(code)


if __name__ == "__main__":
    main()

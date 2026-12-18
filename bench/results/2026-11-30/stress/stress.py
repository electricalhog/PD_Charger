#!/usr/bin/env python3
"""Mode 3 (PCMC_CCM_DE) stress run on the EprPps image, 25.3 ohm load.

    python3 stress.py <phase> [args]      (from the repo root)

Phases: fixed N | pps | ppsfine | ppscl | epr | attach N | pulse | soak <mv> <s> [epr] | vbus

Each check also reads VBUS at the G431 sink (its divider saturates over 19.8 V) and flags
SINK_VBUS_OFF past the same tolerance.

Every step logs one JSON line to stress/<phase>.jsonl. Never clears a fault: the first regulator
FAULT stops the run (sink to 5 V, Rd off). More than MAX_HR hard resets in a phase also stop it.
"""
import json, random, subprocess, sys, time

BU = ["timeout", "60", "tools/bringup/bu"]
D = "bench/results/2026-11-30/stress"
MAX_HR = 3
MAX_CLEARS = int(__import__("os").environ.get("MAX_CLEARS", "0"))   # >0: clear a FAULT and go on (user OK, 2026-11-30)


def bu(*args, raw=False):
    out = subprocess.run(BU + [str(a) for a in args], capture_output=True, text=True).stdout
    if raw:
        return out
    try:
        return json.loads(out)
    except json.JSONDecodeError:
        return {"ok": False, "raw": out[-400:]}


def mem(name, typ="u32", count=1):
    d = bu("mem", "read", name, "--type", typ, "--count", count)
    v = d.get("values") or [None]
    return v if count > 1 else v[0]


def isr_max_reset():
    for i in range(6):
        bu("mem", "write", f"isr_hp_max+{4 * i}", "0", "--type", "u32")


def snap():
    r = bu("regulator", "status")
    p = bu("pd", "status")
    c = r.get("control", {})
    return {
        "state": r.get("state"), "fault": r.get("fault_source"), "v_out": r.get("adc", {}).get("v_out_mv"),
        "v_in": r.get("adc", {}).get("v_in_mv"), "tgt": c.get("target_mv"), "ccm": c.get("ccm_active"),
        "entries": c.get("ccm_entries"), "exits": c.get("ccm_exits"), "exit_reason": c.get("ccm_exit_reason"),
        "i_cmd": round(c.get("i_cmd_ma") or 0), "i_out": c.get("i_out_filt_ma"), "on_ns": c.get("on_time_ns"),
        "mode": c.get("mode"), "ilim": c.get("ccm_limiting"),
        "contract": p.get("contract"), "pd": {k: v for k, v in p.get("counters", {}).items() if v},
        "sink_vbus": sink_vbus(),
        "wd_trips": (p.get("watchdog") or {}).get("trips"),     # PD watchdog (firmware >= 6915d871)
    }


def sink_vbus():
    """VBUS at the G431 sink's connector (after the output switch and cable); None when saturated (>19.8 V)."""
    d = bu("sink", "status")
    st = (d.get("reply") or [{}])[0]
    if st.get("vbus_sat"):
        return None
    return st.get("vbus_mv")


def sink_events(d):
    return [e.get("event") for e in d.get("events", [])]


class Run:
    def __init__(self, phase):
        phase += __import__("os").environ.get("PHASE_SUFFIX", "")
        self.f = open(f"{D}/{phase}.jsonl", "a")
        self.phase = phase
        self.hr0 = snap()["pd"].get("hard_reset_count", 0)
        self.clears = 0
        self.n = 0
        isr_max_reset()

    def log(self, step, d):
        d = {"t": round(time.time(), 2), "phase": self.phase, "step": step, **d}
        self.f.write(json.dumps(d) + "\n"); self.f.flush()
        s = d.get("snap", {})
        print(f"{step:>22} {s.get('state')} {s.get('fault') or ''} v={s.get('v_out')} sink={s.get('sink_vbus')} tgt={s.get('tgt')} "
              f"ccm={s.get('ccm')} ent={s.get('entries')} ex={s.get('exits')}/{s.get('exit_reason')} "
              f"icmd={s.get('i_cmd')} iout={s.get('i_out')} on={s.get('on_ns')} ev={d.get('ev', '')} "
              f"{d.get('verdict', '')}", flush=True)

    def check(self, step, ev=None, want_mv=None, tol=0.05, extra=None):
        s = snap()
        hr = s["pd"].get("hard_reset_count", 0) - self.hr0
        verdict = "ok"
        if s["state"] != "RUNNING":
            verdict = "NOT_RUNNING"
        elif want_mv and s["v_out"] is not None and abs(s["v_out"] - want_mv) > tol * want_mv:
            verdict = "V_OUT_OFF"
        elif want_mv and s["sink_vbus"] and abs(s["sink_vbus"] - want_mv) > tol * want_mv:
            verdict = "SINK_VBUS_OFF"
        if ev and "hard_reset" in " ".join(ev):
            verdict = "HARD_RESET" if verdict == "ok" else verdict
        self.log(step, {"snap": s, "ev": ev, "want_mv": want_mv, "hr": hr, "verdict": verdict, **(extra or {})})
        self.n += 1
        if s["state"] == "FAULT":
            if self.clears >= MAX_CLEARS:
                self.stop(f"FAULT {s['fault']} at {step}")
            self.clears += 1
            fs = mem("regulator_fault_snapshot", "u32", 6)
            bu("regulator", "clear-fault")
            d = bu("sink", "rd", "both", "--until", "contract", "--wait", 4)
            time.sleep(1.5)
            s2 = snap()
            self.log(f"CLEAR {self.clears}", {"snap": s2, "after": step, "fault_snapshot": fs, "ev": sink_events(d),
                                             "verdict": "RECOVERED" if s2["state"] == "RUNNING" else "NOT_RECOVERED"})
            self.hr0 = s2["pd"].get("hard_reset_count", 0) - hr
        if hr > MAX_HR + 2 * self.clears:
            self.stop(f"{hr} hard resets")
        return s, verdict

    def stop(self, why):
        bu("sink", "req", 5000); bu("sink", "rd", "off")
        self.finish(why)
        sys.exit(1)

    def finish(self, why="done"):
        isr = mem("isr_hp_max", "u32", 6)
        us = [round(x / 170.0, 1) for x in isr] if isinstance(isr, list) else isr
        s = snap()
        self.log("END", {"why": why, "isr_max_us": us, "snap": s,
                         "hr": s["pd"].get("hard_reset_count", 0) - self.hr0})
        print("isr max us [TIM6 TIM7_PID TIM4 HRTIM_A ADC12 HRTIM_FLT]:", us)


def req(r, mv, ma=None, pps=False, dwell=2.5, step=None):
    args = ["sink", "pps" if pps else "req", mv] + ([ma] if ma else [])
    d = bu(*args, "--until", "contract", "--timeout", 5)
    time.sleep(dwell)
    return r.check(step or f"{'pps' if pps else 'req'} {mv}{'/' + str(ma) if ma else ''}", sink_events(d),
                   want_mv=None if (ma and pps) else mv)


def phase_fixed(n):
    r = Run("fixed"); rnd = random.Random(1130)
    for _ in range(n):
        req(r, rnd.choice([5000, 9000, 15000, 20000]))
    req(r, 5000); r.finish()


def phase_pps():
    r = Run("pps")
    for mv in list(range(5000, 21001, 1000)) + list(range(21000, 4999, -1000)):
        req(r, mv, pps=True, dwell=1.5)
    for mv in [9000, 9020, 9040, 9100, 9000, 8980, 8900, 9000]:      # 20 mV LSB steps around mode 3 at 9 V
        req(r, mv, pps=True, dwell=1.0)
    rnd = random.Random(7)
    for _ in range(20):
        req(r, 5000 + 20 * rnd.randrange(0, 801), pps=True, dwell=1.5)
    req(r, 5000); r.finish()


def phase_ppscl():
    """PPS current limit below the 25.3 ohm load's draw: the source must fold V_out back."""
    r = Run("ppscl")
    for mv, ma in [(9000, 1000), (9000, 300), (9000, 200), (15000, 400), (15000, 300), (20000, 500),
                   (20000, 300), (12000, 250), (9000, 1000)]:
        s, _ = req(r, mv, ma, pps=True, dwell=3.0)
    req(r, 5000); r.finish()


def phase_epr():
    r = Run("epr")
    d = bu("sink", "epr", 140, "--wait", 4)
    r.check("epr enter 140W", sink_events(d))
    for mv in [28000, 20000, 28000, 9000, 28000, 5000, 15000, 28000, 20000, 9000, 5000]:
        req(r, mv)
    d = bu("sink", "eprexit", "--wait", 3); r.check("epr exit", sink_events(d))
    req(r, 5000); r.finish()


def phase_attach(n):
    r = Run("attach"); rnd = random.Random(42)
    for i in range(n):
        mv = rnd.choice([5000, 9000, 15000, 20000])
        bu("sink", "req", mv)                       # target persists across attaches
        bu("sink", "rd", "off"); time.sleep(rnd.choice([0.3, 1.0, 2.0]))
        d = bu("sink", "rd", "both", "--until", "contract", "--wait", 4)
        time.sleep(1.0)
        r.check(f"attach->{mv}", sink_events(d), want_mv=mv)
    bu("sink", "req", 5000); r.finish()


def phase_pulse():
    """Output switch open/close (bench load step 0 <-> 25.3 ohm) in mode 3."""
    r = Run("pulse")
    for mv in [9000, 15000, 20000]:
        req(r, mv)
        for ms in [1, 5, 20, 1, 5, 20]:
            d = bu("regulator", "switch-pulse", ms)
            time.sleep(1.0)
            r.check(f"pulse {mv} {ms}ms", None, want_mv=mv, extra={"pulse": d})
    req(r, 5000); r.finish()


def phase_soak(mv, secs, epr=False):
    r = Run(f"soak{mv}{'epr' if epr else ''}")
    if epr:
        d = bu("sink", "epr", 140, "--wait", 4); r.check("epr enter", sink_events(d))
    req(r, mv)
    t0 = time.time()
    while time.time() - t0 < secs:
        time.sleep(10)
        r.check(f"soak {int(time.time() - t0)}s", None, want_mv=mv)
    if epr:
        bu("sink", "eprexit", "--wait", 3)
    req(r, 5000); r.finish()


def phase_ppsfine(step=100, fine=20, dwell=0.5):
    """Quasi-continuous PPS ramp: 5.0-21.0-5.0 V in `step` mV, then 7-10-7 V in `fine` mV
    (the PPS LSB), across mode 3's entry/exit region."""
    r = Run("ppsfine")
    req(r, 5000, pps=True, dwell=1.0)
    for mv in list(range(5000, 21001, step)) + list(range(21000, 4999, -step)):
        req(r, mv, pps=True, dwell=dwell)
    for mv in list(range(7000, 10001, fine)) + list(range(10000, 6999, -fine)):
        req(r, mv, pps=True, dwell=dwell)
    req(r, 5000); r.finish()


def phase_vbus():
    """Source ADC (V_out) against the sink's VBUS, PPS 5.0-19.8 V in 0.4 V steps."""
    r = Run("vbus")
    for mv in range(5000, 19801, 400):
        req(r, mv, pps=True, dwell=1.5)
    req(r, 5000); r.finish()


if __name__ == "__main__":
    p = sys.argv[1]; a = sys.argv[2:]
    {"fixed": lambda: phase_fixed(int(a[0])), "pps": phase_pps, "ppscl": phase_ppscl, "epr": phase_epr,
     "attach": lambda: phase_attach(int(a[0])), "ppsfine": phase_ppsfine, "pulse": phase_pulse, "vbus": phase_vbus,
     "soak": lambda: phase_soak(int(a[0]), int(a[1]), len(a) > 2)}[p]()

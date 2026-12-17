#!/usr/bin/env python3
"""Unified ZVS modulation for the 4-switch buck-boost (plans/zvs-unified-modulation.md): the edge law and a
switched simulation of the plant under it.

Every period runs four intervals, both legs switching once (L1 current i, SW1 -> SW2 positive):
    d1  Q1+Q4  v_L = +V_in            i: -I0 -> Ia
    d2  Q1+Q3  v_L = V_in - V_out     i: Ia  -> Ib
    d3  Q2+Q3  v_L = -V_out           i: Ib  -> -I0
    d4  Q2+Q4  v_L = 0                i: held at -I0 (freewheel)
Edges: SW1 rises at 0 (Q2->Q1, i = -I0 < 0 charges SW1: ZVS), SW2 rises at d1 (Q4->Q3, Ia > 0 charges SW2),
SW1 falls at d1+d2 (Q1->Q2, Ib > 0 discharges SW1), SW2 falls at d1+d2+d3 (Q3->Q4, -I0 discharges SW2).
The same law covers V_out below, at and above V_in: no mode boundary.

Law (closed form): d4 is fixed (d4_ns), the rest of the period S = T - d4 is split so that the inductor's
volt-seconds balance (it ends where it started) and the charge into the output (the B-leg's high time,
d2 + d3) is the commanded I_out T.

    python3 plans/scripts/zvs_bb_model.py law  --vin 12 --vout 20 --iout 3
    python3 plans/scripts/zvs_bb_model.py map  [--vin 12]           # max I_out and ZVS currents over V_out
    python3 plans/scripts/zvs_bb_model.py step --vin 12 --vout 20 --i1 3 --i2 0 [--ctrl timed|valley] [--plot x.png]
"""
import argparse
import json
import math
import sys

L1_H = 4.7e-6


def shape(vin, vout, d2, e, i0, iz, l_h):
    """The waveform for a d2 (direct interval) and plateau lift e: Ia, Ib at the ZVS current iz on the side
    that needs it (buck: Ia = iz, boost: Ib = iz; continuous through vin = vout), both raised by e."""
    k = (vin - vout) / l_h
    dlt = k * d2
    ia = iz + e + (abs(dlt) - dlt) / 2
    ib = iz + e + (abs(dlt) + dlt) / 2
    d1 = l_h * (ia + i0) / vin
    d3 = l_h * (ib + i0) / vout
    q = d2 * (ia + ib) / 2 + d3 * (ib - i0) / 2
    return d1, d3, ia, ib, q


def _bisect(f, a, b, n=60):
    fa = f(a)
    for _ in range(n):
        m = (a + b) / 2
        if (f(m) < 0) == (fa < 0):
            a, fa = m, f(m)
        else:
            b = m
    return (a + b) / 2


def law(vin, vout, iout, t_s=5e-6, i0=1.0, d4_s=0.25e-6, l_h=L1_H, iz=None):
    """Edge times for one period (dict; ok False out of reach).

    Light load: d4 takes the slack and the plateau sits at iz (the ZVS current) -> q rises with d2.
    Once d1 + d2 + d3 fills S = T - d4min, the plateau is lifted by e with the period kept full.
    Both are continuous in iout: one law, no mode boundary.  The MCU form is the closed-form version of
    the same two branches (zvs_modulation.c)."""
    iz = i0 if iz is None else iz
    S = t_s - d4_s
    q_want = iout * t_s

    def span(d2, e):
        d1, d3, *_ = shape(vin, vout, d2, e, i0, iz, l_h)
        return d1 + d2 + d3

    # branch 1: e = 0, find d2 with q = q_want (q monotonic in d2); d2 limited by span <= S
    d2_lim = _bisect(lambda d2: span(d2, 0.0) - S, 0.0, S) if span(S, 0.0) > S else S
    q_at = lambda d2, e: shape(vin, vout, d2, e, i0, iz, l_h)[4]
    q_min = q_at(0.0, 0.0)
    if q_want < q_min:
        # reverse charge: the light-load triangle (d2 = 0) lowered by w < 0, linear in q
        d1, d3, ia, ib, q = shape(vin, vout, 0.0, 0.0, i0, iz, l_h)
        w = (q_want - q) / d3
        return _finish(vin, vout, t_s, d1, 0.0, d3, ia + w, ib + w, i0 - w, 0.0, w)
    if q_want <= q_min + 1e-15:
        d2, e = 0.0, 0.0
    elif q_want <= q_at(d2_lim, 0.0):
        d2, e = _bisect(lambda d2: q_at(d2, 0.0) - q_want, 0.0, d2_lim), 0.0
    else:
        # branch 2: full period; for each e the d2 that fills S, then q(e) rises with e
        def d2_for(e):
            if span(0.0, e) >= S:
                return None
            return _bisect(lambda d2: span(d2, e) - S, 0.0, S)
        e_hi = _bisect(lambda e: span(0.0, e) - S, 0.0, 100.0)
        q_top = q_at(0.0, e_hi)
        # q along the full-period curve: find its max for the reach
        es = [e_hi * k / 200 for k in range(201)]
        qs = [q_at(d2_for(e), e) if d2_for(e) is not None else q_top for e in es]
        kmax = max(range(len(qs)), key=lambda k: qs[k])
        if q_want > qs[kmax]:
            # past ZVS reach: keep the max-reach shape and lift the whole waveform by w (valley -I0 + w);
            # volt-seconds are unchanged, the charge grows by w (d2 + d3).  Two edges lose ZVS once w > I0.
            e = es[kmax]
            d2 = d2_for(e)
            d1, d3, ia, ib, q = shape(vin, vout, d2, e, i0, iz, l_h)
            w = (q_want - q) / (d2 + d3)
            return _finish(vin, vout, t_s, d1, d2, d3, ia + w, ib + w, i0 - w, e, w)
        e = _bisect(lambda e: q_at(d2_for(e), e) - q_want, 0.0, es[kmax])
        d2 = d2_for(e)
    d1, d3, ia, ib, q = shape(vin, vout, d2, e, i0, iz, l_h)
    return _finish(vin, vout, t_s, d1, d2, d3, ia, ib, i0, e, 0.0)


def _finish(vin, vout, t_s, d1, d2, d3, ia, ib, i0, e, w):
    d4 = t_s - d1 - d2 - d3

    def seg_ms(i_a, i_b, dt):
        return dt * (i_a * i_a + i_a * i_b + i_b * i_b) / 3
    ms = (seg_ms(-i0, ia, d1) + seg_ms(ia, ib, d2) + seg_ms(ib, -i0, d3) + d4 * i0 * i0) / t_s
    qin = d1 * (-i0 + ia) / 2 + d2 * (ia + ib) / 2
    q = d2 * (ia + ib) / 2 + d3 * (ib - i0) / 2
    return {"ok": True, "d1": d1, "d2": d2, "d3": d3, "d4": d4, "e": e, "w": w, "ia": ia, "ib": ib, "i0": i0,
            "ipk": max(ia, ib), "irms": math.sqrt(ms), "iin": qin / t_s, "iout": q / t_s, "zvs": ia > 0 and ib > 0}


def reach(vin, vout, t_s=5e-6, i0=1.0, d4_s=0.25e-6, l_h=L1_H):
    """Largest iout with full ZVS (w = 0)."""
    lo, hi = 0.0, 50.0
    for _ in range(40):
        m = (lo + hi) / 2
        if law(vin, vout, m, t_s, i0, d4_s, l_h).get("w", 1) == 0.0:
            lo = m
        else:
            hi = m
    return lo


def simulate(vin, vout_ref, i1, i2, ctrl="timed", t_end=3e-3, t_step=1e-3, t_s=5e-6, i0=1.0, d4_s=0.25e-6,
             c_board=16e-6, c_far=60e-6, l_cable=0.6e-6, r_cable=0.08, r_loss=0.03, fs_ctrl=20e3,
             fc=1.0e3, l_err=0.0, dt=5e-9, ff=True):
    """Switched simulation of L1 (+ r_loss) into c_board, a cable (l_cable, r_cable) to c_far where the
    load (a current) sits; the load steps i1 -> i2 at t_step.  Every 1/fs_ctrl the controller samples
    V_in and the board V_out, runs the PI (output-current command, kp = 2 pi fc C_total, zero at fc/4)
    and the law; the new edges apply one control period later (as the PID ISR does).
      ctrl 'timed':  every edge at its computed time (the L1 offset is free to drift).
      ctrl 'valley': d3 ends when i_L falls to the law's valley (an ideal comparator), so every period
                     starts at the commanded current.
    l_err: the law's L is (1 + l_err) x the real one."""
    n_ctrl = int(round(1 / (fs_ctrl * t_s)))
    l_law = L1_H * (1 + l_err)
    c_tot = c_board + c_far
    kp = 2 * math.pi * fc * c_tot
    ki = kp * 2 * math.pi * fc / 4
    cmd = law(vin, vout_ref, i1, t_s, i0, d4_s, l_law)
    i_l, v_b, i_c, v_f = -cmd["i0"], vout_ref, i1, vout_ref
    integ = 0.0 if ff else i1
    t = 0.0
    k = 0
    rec = []
    pending = None
    while t < t_end:
        if k % n_ctrl == 0:
            if pending is not None:
                cmd = pending
            err = vout_ref - v_b
            i_ff = i_c if ff else 0.0          # the output current the board sees (ID_MON)
            i_cmd = i_ff + integ + kp * err
            i_hi, i_lo = 8.0, -3.0
            if i_lo < i_cmd < i_hi or (i_cmd >= i_hi and err < 0) or (i_cmd <= i_lo and err > 0):
                integ += ki * err / fs_ctrl     # conditional integration (anti-windup)
            i_cmd = min(max(i_cmd, i_lo), i_hi)
            nxt = law(vin, max(v_b, 1.0), i_cmd, t_s, i0, d4_s, l_law)
            pending = nxt if nxt.get("ok") else cmd
        d1, d2, d3 = cmd["d1"], cmd["d2"], cmd["d3"]
        i_valley = -cmd["i0"]
        tp = 0.0
        phase = 0
        bounds = [d1, d1 + d2, d1 + d2 + d3, t_s]
        while tp < t_s - 1e-15:
            a_on = phase in (0, 1)
            b_on = phase in (1, 2)
            if phase < 3 and tp >= bounds[phase] - 1e-15:
                phase += 1
                continue
            if ctrl == "valley" and phase == 2 and i_l <= i_valley:
                phase = 3
                continue
            h = min(dt, (bounds[phase] if phase < 3 else t_s) - tp)
            vl = (vin if a_on else 0.0) - (v_b if b_on else 0.0) - r_loss * i_l
            load = i1 if t < t_step else i2
            di_c = (v_b - v_f - r_cable * i_c) / l_cable
            i_l += vl / L1_H * h
            v_b += ((i_l if b_on else 0.0) - i_c) / c_board * h
            i_c += di_c * h
            v_f += (i_c - load) / c_far * h
            tp += h
            t += h
        rec.append((t, v_b, v_f, i_l))
        k += 1
    return rec


def cmd_law(a):
    r = law(a.vin, a.vout, a.iout, a.t_us * 1e-6, a.i0, a.d4_ns * 1e-9)
    print(json.dumps(r, indent=1))


def cmd_map(a):
    T = a.t_us * 1e-6
    print("V_in %.1f V, T %.1f us, I0 = Iz %.2f A, d4 min %d ns" % (a.vin, a.t_us, a.i0, a.d4_ns))
    print(" V_out  I_out_max   P_max   I_out_min |  I_out 0: ipk irms |  0.5 max: ipk irms  e |  max: ipk irms")
    for vout in (5, 9, 12, 15, 20, 28, 36, 48):
        imax = reach(a.vin, vout, T, a.i0, a.d4_ns * 1e-9)
        z = law(a.vin, vout, 0.0, T, a.i0, a.d4_ns * 1e-9)
        h = law(a.vin, vout, imax / 2, T, a.i0, a.d4_ns * 1e-9)
        m = law(a.vin, vout, imax * 0.999, T, a.i0, a.d4_ns * 1e-9)
        imin = law(a.vin, vout, -50, T, a.i0, a.d4_ns * 1e-9).get("iout_min")
        print("%5d   %6.2f A  %5.0f W  %7.3f A | %5.2f %5.2f | %5.2f %5.2f %4.2f | %5.2f %5.2f" % (
            vout, imax, imax * vout, imin, z["ipk"], z["irms"], h["ipk"], h["irms"], h["e"], m["ipk"], m["irms"]))


def cmd_step(a):
    rec = simulate(a.vin, a.vout, a.i1, a.i2, ctrl=a.ctrl, l_err=a.l_err, fc=a.fc, t_s=a.t_us * 1e-6, i0=a.i0,
                   ff=not a.no_ff)
    t0 = 1e-3
    vb = [(t, v) for t, v, _, _ in rec]
    after = [v for t, v in vb if t > t0]
    before = [v for t, v in vb if t0 - 0.2e-3 < t < t0]
    vf_after = [vf for t, _, vf, _ in rec if t > t0]
    print(json.dumps({"ctrl": a.ctrl, "v_before": sum(before) / len(before), "v_peak": max(after),
                      "v_min": min(after), "v_far_peak": max(vf_after), "v_far_min": min(vf_after),
                      "i_l_peak": max(i for _, _, _, i in rec)}, indent=1))
    if a.plot:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        fig, ax = plt.subplots(2, 1, figsize=(9, 5), sharex=True)
        ax[0].plot([r[0] * 1e3 for r in rec], [r[1] for r in rec], lw=0.8, label="board V_out")
        ax[0].plot([r[0] * 1e3 for r in rec], [r[2] for r in rec], lw=0.8, label="VBUS far end")
        ax[0].legend(); ax[0].grid(alpha=0.3); ax[0].set_ylabel("V")
        ax[1].plot([r[0] * 1e3 for r in rec], [r[3] for r in rec], lw=0.6)
        ax[1].set_ylabel("i_L at period start [A]"); ax[1].set_xlabel("ms"); ax[1].grid(alpha=0.3)
        fig.tight_layout(); fig.savefig(a.plot, dpi=110)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("law", "map", "step"):
        p = sub.add_parser(name)
        p.add_argument("--vin", type=float, default=12.0)
        p.add_argument("--t-us", type=float, default=5.0)
        p.add_argument("--i0", type=float, default=1.0)
        p.add_argument("--d4-ns", type=float, default=250.0)
        if name == "law":
            p.add_argument("--vout", type=float, required=True)
            p.add_argument("--iout", type=float, required=True)
        if name == "step":
            p.add_argument("--vout", type=float, required=True)
            p.add_argument("--i1", type=float, required=True)
            p.add_argument("--i2", type=float, required=True)
            p.add_argument("--ctrl", choices=["timed", "valley"], default="timed")
            p.add_argument("--fc", type=float, default=1000.0)
            p.add_argument("--no-ff", action="store_true", help="no I_out feedforward")
            p.add_argument("--l-err", type=float, default=0.0)
            p.add_argument("--plot", default=None)
    a = ap.parse_args()
    {"law": cmd_law, "map": cmd_map, "step": cmd_step}[a.cmd](a)


if __name__ == "__main__":
    main()

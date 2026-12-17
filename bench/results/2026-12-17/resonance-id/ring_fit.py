#!/usr/bin/env python3
"""Fit a damped sinusoid to switch-node ringing in a `bu scope capture` CSV.

Each channel in a window is fitted with
    v(t) = v_dc + A exp(-(t - t0) / tau) cos(2 pi f (t - t0) + phi)
(frequency seeded from the FFT peak, then least squares).

With --l-uh, the ring is read as L1 swinging charge between the two switch
nodes: SW1 = C1 to AC ground (V_in, GND), SW2 = C2 to AC ground (V_out).
In series through L1, C_eq = C1 C2 / (C1 + C2) = 1 / ((2 pi f)^2 L), and
charge conservation gives the amplitude ratio |A1| / |A2| = C2 / C1, so
    C1 = C_eq (1 + |A2| / |A1|),   C2 = C_eq (1 + |A1| / |A2|).
If only one node rings (the other held by a FET that is on), give that one
channel: C_node = C_eq.

Usage:
    ring_fit.py CAPTURE.csv --t0 0.45e-6 --t1 4.5e-6 [--ch CH2 CH3] [--l-uh 4.7] [--plot out.png]
    ring_fit.py CAPTURE.csv --auto CH3 ...   # window = the longest run of evenly spaced crossings on CH3
Prints one JSON object.
"""
import argparse
import json
import math
import sys

import numpy as np
from scipy.optimize import curve_fit


def load(path):
    data = np.genfromtxt(path, delimiter=",", names=True)
    return data


def damped(t, vdc, a, tau, f, phi):
    return vdc + a * np.exp(-t / tau) * np.cos(2 * math.pi * f * t + phi)


def fit_channel(t, v):
    """t starts at 0.  Returns a dict of the fit."""
    v0 = v - v.mean()
    n = len(v0)
    spec = np.abs(np.fft.rfft(v0 * np.hanning(n), n=8 * n))
    freqs = np.fft.rfftfreq(8 * n, d=(t[1] - t[0]))
    k = int(np.argmax(spec[1:])) + 1
    f0 = float(freqs[k])
    a0 = float((v0.max() - v0.min()) / 2)
    best = None
    for phi0 in np.linspace(-math.pi, math.pi, 8, endpoint=False):
        try:
            p, cov = curve_fit(damped, t, v, p0=[v.mean(), a0, t[-1] / 2, f0, phi0],
                               bounds=([-200, -200, 1e-9, f0 * 0.5, -10], [200, 200, 1e-2, f0 * 1.5, 10]),
                               maxfev=20000)
        except RuntimeError:
            continue
        res = float(np.sqrt(np.mean((damped(t, *p) - v) ** 2)))
        if best is None or res < best[2]:
            best = (p, cov, res)
    if best is None:
        return {"ok": False, "f_fft_hz": f0}
    p, cov, res = best
    vdc, a, tau, f, phi = (float(x) for x in p)
    if a < 0:
        a, phi = -a, phi + math.pi
    phi = (phi + math.pi) % (2 * math.pi) - math.pi
    w = 2 * math.pi * f
    zeta = 1.0 / math.sqrt(1.0 + (w * tau) ** 2)
    return {"ok": True, "f_hz": f, "f_fft_hz": f0, "amp_v": a, "tau_s": tau, "zeta": zeta,
            "q": (1 / (2 * zeta)) if zeta > 0 else None, "v_dc": vdc, "phase_rad": phi,
            "rms_residual_v": res, "f_std_hz": float(math.sqrt(max(cov[3, 3], 0.0)))}


def auto_window(t, v, tol=0.2, min_cycles=3):
    """Longest run of crossings of the median, every half period within tol of the run's median."""
    m = np.median(v)
    h = 0.1 * (np.percentile(v, 95) - np.percentile(v, 5))   # hysteresis against quantization noise
    state, idx = 0, []
    for k, x in enumerate(v):
        if x > m + h and state <= 0:
            if state < 0:
                idx.append(k)
            state = 1
        elif x < m - h and state >= 0:
            if state > 0:
                idx.append(k)
            state = -1
    idx = np.array(idx, dtype=int)
    if len(idx) < 2 * min_cycles + 1:
        raise SystemExit(json.dumps({"ok": False, "error": "auto window: too few crossings"}))
    tc = t[idx]
    dt = np.diff(tc)
    best = (0, 0)
    i = 0
    while i < len(dt):
        j = i
        while j + 1 < len(dt) and abs(dt[j + 1] - np.median(dt[i:j + 2])) <= tol * np.median(dt[i:j + 2]):
            j += 1
        if j - i > best[1] - best[0]:
            best = (i, j)
        i = j + 1
    i, j = best
    if j - i + 1 < 2 * min_cycles:
        raise SystemExit(json.dumps({"ok": False, "error": "auto window: no run of %d cycles" % min_cycles}))
    half = float(np.median(dt[i:j + 1]))
    return float(tc[i] + 0.5 * half), float(tc[j + 1] - 0.25 * half)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv")
    ap.add_argument("--t0", type=float, default=None, help="window start [s, capture time axis]")
    ap.add_argument("--t1", type=float, default=None, help="window end [s]")
    ap.add_argument("--auto", default=None, metavar="CH",
                    help="pick the window on this channel: the longest run of mean-crossings spaced within 20%%")
    ap.add_argument("--ch", nargs="+", default=None, help="channels (default: all in the file)")
    ap.add_argument("--l-uh", type=float, default=None, help="inductance for C from f [uH]")
    ap.add_argument("--plot", default=None, help="write a PNG of data and fit")
    a = ap.parse_args()

    d = load(a.csv)
    t_all = d["t_s"]
    if a.auto:
        a.t0, a.t1 = auto_window(t_all, d[a.auto])
    if a.t0 is None or a.t1 is None:
        ap.error("give --t0 and --t1, or --auto CH")
    chans = a.ch or [n for n in d.dtype.names if n != "t_s"]
    sel = (t_all >= a.t0) & (t_all <= a.t1)
    t = t_all[sel] - a.t0
    out = {"ok": True, "file": a.csv, "window_s": [a.t0, a.t1], "points": int(sel.sum()), "channels": {}}
    for ch in chans:
        out["channels"][ch] = fit_channel(t, d[ch][sel])

    fits = [out["channels"][c] for c in chans if out["channels"][c].get("ok")]
    if a.l_uh and fits:
        L = a.l_uh * 1e-6
        f = float(np.mean([x["f_hz"] for x in fits]))
        c_eq = 1.0 / ((2 * math.pi * f) ** 2 * L)
        lc = {"l_h": L, "f_hz": f, "c_eq_f": c_eq, "z0_ohm": math.sqrt(L / c_eq)}
        if len(fits) == 2:
            a1, a2 = fits[0]["amp_v"], fits[1]["amp_v"]
            lc.update({"c_" + chans[0] + "_f": c_eq * (1 + a2 / a1), "c_" + chans[1] + "_f": c_eq * (1 + a1 / a2),
                       "phase_diff_deg": math.degrees((fits[0]["phase_rad"] - fits[1]["phase_rad"] + math.pi)
                                                      % (2 * math.pi) - math.pi)})
        out["lc"] = lc

    if a.plot:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        fig, ax = plt.subplots(len(chans), 1, figsize=(9, 2.6 * len(chans)), sharex=True, squeeze=False)
        for i, ch in enumerate(chans):
            ax[i][0].plot(t * 1e6, d[ch][sel], lw=0.8, label=ch)
            fc = out["channels"][ch]
            if fc.get("ok"):
                ax[i][0].plot(t * 1e6, damped(t, fc["v_dc"], fc["amp_v"], fc["tau_s"], fc["f_hz"], fc["phase_rad"]),
                              lw=0.8, ls="--", label="fit %.3f MHz, zeta %.3f" % (fc["f_hz"] / 1e6, fc["zeta"]))
            ax[i][0].set_ylabel("V")
            ax[i][0].legend(loc="upper right", fontsize=8)
            ax[i][0].grid(alpha=0.3)
        ax[-1][0].set_xlabel("us after t0")
        fig.tight_layout()
        fig.savefig(a.plot, dpi=110)
        out["plot"] = a.plot
    json.dump(out, sys.stdout, indent=1)
    print()


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Where is L1's current a sine (the 1.6-2.1 MHz L1 - C_SW ring) and where a triangle?  Boost, legacy firmware.

    python3 ccm_ring.py ccm_ring_20v_5000mw.csv:0.330 [more.csv:I_OUT_A ...] [--plot ccm_ring.png]

Captures from `../resonance-id/il_capture.sh 20000 P NAME` (CH1 IL_MON 0.1 V/A, CH2 SW1, CH3 SW2, raw).
I_OUT_A is the charger's output current at the time (status `i_out_filt_ma`).

One whole period from a hard SW2 rise (Q4 off, faster than 0.3 V/ns; a ring is < 0.1 V/ns) to the next
(in DCM Q4 turns on near a ring trough, so its fall is too small to find):
  shape  i = (1/L) * integral(SW1 - SW2) dt, the period's mean v_L removed (steady state);
  offset the charge while SW2 is above 0.85 x its top (Q3 passing L1 to C_out) equals I_OUT * T.
The period is then split into
  ring   SW2 between 0.15 and 0.75 x its plateau for more than 150 ns (both boost FETs off, DCM idle):
         reported as its share of the period, L1's current amplitude and frequency there;
  lines  everything else, 60 ns clear of the edges, fitted with a straight line per segment:
         the residual (rms) is how far the current is from a triangle.
"""
import argparse

import numpy as np

GUARD_S = 60e-9
RING_MIN_S = 150e-9
EDGE_V_PER_NS = 0.3


def runs(mask):
    """(start, stop) of each run of True."""
    m = np.concatenate([[0], mask.astype(int), [0]])
    d = np.diff(m)
    return list(zip(np.flatnonzero(d == 1), np.flatnonzero(d == -1)))


def analyse(path, i_out, l_h):
    d = np.genfromtxt(path, delimiter=',', names=True)
    t, sw1, sw2, il = d['t_s'], d['CH2'], d['CH3'], d['CH1'] * 10.0
    dt = t[1] - t[0]
    top = np.median(sw2[sw2 > 0.5 * sw2.max()])  # the plateau, not the overshoot
    w = max(1, int(20e-9 / dt))
    fast = (sw2[w:] - sw2[:-w]) > EDGE_V_PER_NS * 20.0
    edges = []
    settle = int(100e-9 / dt)
    for k, _ in runs(fast):
        if k + w + 2 * settle >= len(sw2) or np.median(sw2[k + w + settle:k + w + 2 * settle]) < 0.75 * top:
            continue  # a ring overshoot after a fall, not Q4 turning off
        if not edges or k - edges[-1] > int(1e-6 / dt):
            edges.append(k)
    a, b = edges[0], edges[1]
    s = slice(a, b)
    v_l = sw1[s] - sw2[s]
    i = np.cumsum(v_l - v_l.mean()) * dt / l_h
    out_on = sw2[s] > 0.75 * top
    i += (i_out * (b - a) * dt - np.sum(i * out_on) * dt) / (np.sum(out_on) * dt)

    mid = (sw2[s] > 0.15 * top) & (sw2[s] < 0.75 * top)
    ring = np.zeros(len(i), bool)
    # a ring is a long stretch where SW2 keeps crossing mid-band: join mid runs closer than 150 ns
    spans = runs(mid)
    joined = []
    for lo, hi in spans:
        if joined and lo - joined[-1][1] < int(400e-9 / dt):
            joined[-1][1] = hi
        else:
            joined.append([lo, hi])
    for lo, hi in joined:
        if hi - lo > int(RING_MIN_S / dt):
            ring[lo:hi] = True
    ring_amp = ring_f = 0.0
    if ring.any():
        lo, hi = max(runs(ring), key=lambda r: r[1] - r[0])
        seg = i[lo:hi] - i[lo:hi].mean()
        ring_amp = 0.5 * np.ptp(seg)
        v = sw2[s][lo:hi] - sw2[s][lo:hi].mean()
        zc = np.flatnonzero(np.diff(np.sign(v)) != 0)
        if len(zc) > 2:
            ring_f = (len(zc) - 1) / 2 / ((zc[-1] - zc[0]) * dt)

    state = (sw2[s] > 0.75 * top).astype(int) * 2 + (sw1[s] > 0.5 * sw1.max()).astype(int)
    state[ring] = -1
    g = int(GUARD_S / dt)
    res = []
    edges = [0, *(np.flatnonzero(np.diff(state)) + 1), len(i)]
    for lo, hi in zip(edges[:-1], edges[1:]):
        if state[lo] < 0 or hi - lo - 2 * g < 10:
            continue
        x = np.arange(lo + g, hi - g)
        res.append(i[x] - np.polyval(np.polyfit(x, i[x], 1), x))
    res = np.concatenate(res) if res else np.zeros(1)
    return dict(path=path, t_us=(t[s] - t[a]) * 1e6, i=i, il=il[s], sw2=sw2[s], ring=ring,
                T_us=(b - a) * dt * 1e6, valley=i.min(), peak=i.max(),
                ring_share=ring.mean(), ring_amp=ring_amp, ring_f=ring_f, line_rms=np.sqrt(np.mean(res ** 2)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('runs', nargs='+', help='CSV:I_OUT_A')
    ap.add_argument('--l-uh', type=float, default=4.7)
    ap.add_argument('--plot')
    args = ap.parse_args()
    out = []
    print('capture                     T us  L1 min   max |  ring: share  amp     f    | lines: rms off a triangle')
    for run in args.runs:
        path, i_out = run.rsplit(':', 1)
        r = analyse(path, float(i_out), args.l_uh * 1e-6)
        out.append(r)
        print(f"{path.split('/')[-1]:27s} {r['T_us']:4.2f} {r['valley']:+6.2f} {r['peak']:+5.2f} |"
              f"  {r['ring_share'] * 100:4.0f} %  {r['ring_amp'] * 1e3:4.0f} mA {r['ring_f'] * 1e-6:4.2f} MHz |"
              f" {r['line_rms'] * 1e3:4.0f} mA")
    if args.plot:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        fig, axes = plt.subplots(len(out), 1, figsize=(10, 2.4 * len(out)), sharex=True)
        for ax, r in zip(np.atleast_1d(axes), out):
            ax.plot(r['t_us'], r['i'], lw=1.3, label='L1 from (SW1-SW2)/L')
            ax.plot(r['t_us'], r['il'], 'k', lw=0.5, label='IL_MON')
            ax.plot(r['t_us'], r['sw2'] / 10, 'C1', lw=0.5, label='SW2 / 10 V')
            ax.fill_between(r['t_us'], -1, 7, where=r['ring'], color='C2', alpha=0.12, label='ring (DCM idle)')
            ax.set_ylim(-1.5, 7.5)
            ax.set_ylabel('A')
            ax.grid(alpha=0.3)
            ax.set_title(r['path'].split('/')[-1], fontsize=9)
        np.atleast_1d(axes)[0].legend(fontsize=7, loc='upper right', ncol=2)
        np.atleast_1d(axes)[-1].set_xlabel('us from the SW2 rise (Q4 off)')
        fig.tight_layout()
        fig.savefig(args.plot, dpi=90)


if __name__ == '__main__':
    main()

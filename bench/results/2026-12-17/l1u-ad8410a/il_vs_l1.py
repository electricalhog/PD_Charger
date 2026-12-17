#!/usr/bin/env python3
"""IL_MON against L1's current rebuilt from the switch nodes, for any mode, with a mid-rail IL_MON.

    python3 il_vs_l1.py CAPTURE.csv --i-out 0.45 [--l-uh 1.0] [--zero-v 1.65] [--edge sw1|sw2] [--plot out.png]

Capture: `bu scope capture CH1 CH2 CH3 --raw` (CH1 IL_MON, 0.1 V/A around --zero-v; CH2 SW1; CH3 SW2).
Periods start at a hard rise of the switching node (--edge: sw1 in buck, sw2 in boost) that then stays above
0.75 x its plateau for 150 ns (a 1 uH ring, ~4 MHz, does not).  Over the first whole period after the first such rise:
  shape  i = (1/L) * integral(SW1 - SW2) dt, the period's mean v_L removed (steady state);
  offset the output takes L1's current while SW2 is near its plateau (Q3 on), so that charge = I_OUT * T.
  In buck SW2 sits at V_out all period, so the offset is simply the mean = I_OUT.
Prints the rebuilt range and IL_MON's error against it (rms and max, edges +-80 ns left out), and the lag of
IL_MON behind L1 that best lines the two up.
"""
import argparse

import numpy as np


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('csv')
    ap.add_argument('--i-out', type=float, required=True)
    ap.add_argument('--l-uh', type=float, default=1.0)
    ap.add_argument('--zero-v', type=float, default=1.65)
    ap.add_argument('--edge', choices=('sw1', 'sw2'), default='sw1')
    ap.add_argument('--plot')
    a = ap.parse_args()
    d = np.genfromtxt(a.csv, delimiter=',', names=True)
    t, sw1, sw2 = d['t_s'], d['CH2'], d['CH3']
    il = (d['CH1'] - a.zero_v) * 10.0
    dt = t[1] - t[0]
    node = sw1 if a.edge == 'sw1' else sw2
    top = np.median(node[node > 0.5 * node.max()])
    w = max(1, int(20e-9 / dt))
    fast = np.flatnonzero((node[w:] - node[:-w]) > 0.3 * 20.0)
    rises = []
    for k in fast:
        stay = slice(k + w + int(30e-9 / dt), k + w + int(180e-9 / dt))
        if (not rises or k - rises[-1] > int(1e-6 / dt)) and stay.stop < len(node) \
                and node[stay].min() > 0.75 * top:   # a pulse stays up; a 1 uH ring (~4 MHz) does not
            rises.append(k)
    if len(rises) < 2:
        raise SystemExit(f'{a.csv}: fewer than two {a.edge} rises')
    s = slice(rises[0], rises[1])
    v_l = sw1[s] - sw2[s]
    i = np.cumsum(v_l - v_l.mean()) * dt / (a.l_uh * 1e-6)
    sw2_top = np.median(sw2[sw2 > 0.5 * sw2.max()])
    on = sw2[s] > 0.75 * sw2_top
    i += (a.i_out * len(i) * dt - np.sum(i * on) * dt) / (np.sum(on) * dt)
    m = il[s]
    # leave out +-80 ns round every hard edge of either node
    g = int(80e-9 / dt)
    keep = np.ones(len(i), bool)
    for x in (sw1[s], sw2[s]):
        e = np.flatnonzero(np.abs(x[w:] - x[:-w]) > 0.3 * 20.0)
        for k in e:
            keep[max(0, k - g):k + g + w] = False
    best = (1e9, 0)
    for lag in range(0, int(600e-9 / dt)):
        mm = m[lag:]
        ii = i[:len(i) - lag]
        kk = keep[:len(i) - lag] & keep[lag:]
        if kk.sum() < 50:
            break
        err = np.sqrt(np.mean((mm[kk] - ii[kk]) ** 2))
        if err < best[0]:
            best = (err, lag)
    err0 = m[keep] - i[keep]
    print(f'{a.csv}: T {len(i) * dt * 1e6:.2f} us, L1 {i.min():+.2f} .. {i.max():+.2f} A (mean {i.mean():+.2f})')
    print(f'  IL_MON - L1, no lag: rms {np.sqrt(np.mean(err0 ** 2)):.2f} A, max |{np.abs(err0).max():.2f}| A;'
          f' best lag {best[1] * dt * 1e9:.0f} ns: rms {best[0]:.2f} A')
    if a.plot:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        tt = (t[s] - t[rises[0]]) * 1e6
        fig, ax = plt.subplots(figsize=(10, 3.8))
        ax.plot(tt, i, lw=1.4, label='L1 from (SW1-SW2)/L')
        ax.plot(tt, m, 'k', lw=0.5, label='IL_MON')
        ax.plot(tt, sw1[s] / 10, 'C2', lw=0.5, label='SW1 / 10 V')
        ax.plot(tt, sw2[s] / 10, 'C1', lw=0.5, label='SW2 / 10 V')
        lo, hi = min(i.min(), -1) - 0.5, max(i.max(), sw1.max() / 10) + 0.5
        ax.set_ylim(lo, hi)
        ax.set_xlabel(f'us from the {a.edge.upper()} rise')
        ax.set_ylabel('A')
        ax.grid(alpha=0.3)
        ax.legend(fontsize=7, ncol=4)
        ax.set_title(a.csv.split('/')[-1], fontsize=9)
        fig.tight_layout()
        fig.savefig(a.plot, dpi=90)


if __name__ == '__main__':
    main()

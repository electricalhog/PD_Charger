#!/usr/bin/env python3
"""Switch-node edges of a unified-modulation capture (2026-12-17).

    python3 edges.py CAPTURE.csv [--plot OUT.png] [--vin 11.75] [--vout 20]

CAPTURE.csv: `bu scope capture CH1 CH2 CH3 --raw` (CH1 IL_MON 0.1 V/A, CH2 SW1, CH3 SW2).
For every SW1 and SW2 edge prints the 10-90 % transition time and the slew.  A zero-voltage edge
swings on L1's current through the dead time: a slow, straight ramp (C V / I, ~20-60 ns here).
A hard edge is the FET pulling the node: a few ns, then ringing.
The plot shows one period and a zoom on each of the four edges.
"""
import argparse
import csv

import numpy as np


def load(path):
    with open(path) as f:
        r = csv.reader(f)
        head = next(r)
        data = np.array([[float(x) for x in row] for row in r])
    return head, data


def edges(t, v, lo, hi):
    """(t_start_10, t_end_90, rising) for every full swing between lo and hi."""
    out = []
    span = hi - lo
    l10, l90 = lo + 0.1 * span, lo + 0.9 * span
    state = None
    i10 = i90 = None
    for i in range(1, len(v)):
        if v[i - 1] < l10 <= v[i]:
            i10 = i
        if v[i - 1] < l90 <= v[i] and i10 is not None and state != 'hi':
            out.append((t[i10], t[i], True))
            state = 'hi'
        if v[i - 1] > l90 >= v[i]:
            i90 = i
        if v[i - 1] > l10 >= v[i] and i90 is not None and state != 'lo':
            out.append((t[i90], t[i], False))
            state = 'lo'
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('csv')
    ap.add_argument('--plot')
    args = ap.parse_args()
    head, d = load(args.csv)
    t = d[:, 0]
    res = {}
    for name, col in (('SW1', head.index('CH2')), ('SW2', head.index('CH3'))):
        v = d[:, col]
        lo, hi = np.percentile(v, 2), np.percentile(v, 98)
        es = edges(t, v, lo, hi)
        res[name] = es
        print(f'{name}: {lo:.2f} V to {hi:.2f} V')
        for a, b, rising in es:
            dt = b - a
            print(f'  {"rise" if rising else "fall"} at {a * 1e9:8.1f} ns  10-90 % {dt * 1e9:5.1f} ns  '
                  f'{0.8 * (hi - lo) / dt * 1e-9:5.2f} V/ns')
    if args.plot:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        fig = plt.figure(figsize=(12, 8))
        ax = fig.add_subplot(2, 1, 1)
        ax.plot(t * 1e6, d[:, head.index('CH2')], label='SW1')
        ax.plot(t * 1e6, d[:, head.index('CH3')], label='SW2')
        ax2 = ax.twinx()
        ax2.plot(t * 1e6, d[:, head.index('CH1')] * 10.0, 'k', lw=0.8, label='IL_MON [A]')
        ax2.set_ylabel('IL_MON [A] (0.1 V/A, >= 0 only)')
        ax.set_xlabel('t [us]')
        ax.set_ylabel('V')
        ax.legend(loc='upper left')
        ax.set_title(args.csv)
        picks = []
        for name in ('SW1', 'SW2'):
            for rising in (True, False):
                e = [x for x in res[name] if x[2] == rising]
                if e:
                    picks.append((name, rising, e[0]))
        for k, (name, rising, (a, b, _)) in enumerate(picks[:4]):
            ax = fig.add_subplot(2, 4, 5 + k)
            m = (t > a - 60e-9) & (t < b + 80e-9)
            ax.plot((t[m] - a) * 1e9, d[m, head.index('CH2')], label='SW1')
            ax.plot((t[m] - a) * 1e9, d[m, head.index('CH3')], label='SW2')
            ax.set_title(f'{name} {"rise" if rising else "fall"} {(b - a) * 1e9:.0f} ns')
            ax.set_xlabel('ns')
        fig.tight_layout()
        fig.savefig(args.plot, dpi=110)


if __name__ == '__main__':
    main()

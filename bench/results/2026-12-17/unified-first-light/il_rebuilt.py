#!/usr/bin/env python3
"""L1's current over one switching period, rebuilt from the two switch nodes, against IL_MON.

    python3 il_rebuilt.py uc_20v_noload.csv --i-out 0.046 [--plot il_rebuilt_noload.png] [--l-uh 4.7]

Capture: `bu scope capture CH1 CH2 CH3 --raw` (CH1 IL_MON 0.1 V/A, CH2 SW1, CH3 SW2) holding one whole period
after the first SW1 rise.  Shape: i = (1/L) * integral(SW1 - SW2) dt with the period's mean v_L removed (the
period is in steady state).  Offset: L1 feeds C_out only while SW2 is high (Q3 on), so that charge is set to
I_out * T.  Pass the output current the charger delivered at the time (the loop's command or ID_MON).
"""
import argparse

import numpy as np


def rebuild(path, i_out, l_h, period_s=5e-6):
    d = np.genfromtxt(path, delimiter=',', names=True)
    t, sw1, sw2, il = d['t_s'], d['CH2'], d['CH3'], d['CH1'] * 10.0
    dt = t[1] - t[0]
    n = int(round(period_s / dt))
    rises = np.where((sw1[:-1] < 8.0) & (sw1[1:] >= 8.0))[0]
    a = next((r for r in rises if r + n <= len(t)), None)
    if a is None:
        raise SystemExit(f'{path}: no whole period after an SW1 rise')
    s = slice(a, a + n)
    v_l = sw1[s] - sw2[s]
    v_mean = v_l.mean()
    i = np.cumsum(v_l - v_mean) * dt / l_h
    high = sw2[s] > 0.5 * sw2[s].max()
    i += (i_out * period_s - np.sum(i * high) * dt) / (np.sum(high) * dt)
    return dict(t_us=(t[s] - t[a]) * 1e6, i=i, il=il[s], sw2=sw2[s], v_mean=v_mean, high_ns=high.sum() * dt * 1e9)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('csv')
    ap.add_argument('--i-out', type=float, required=True, help='output current [A] during the capture')
    ap.add_argument('--l-uh', type=float, default=4.7)
    ap.add_argument('--period-us', type=float, default=5.0)
    ap.add_argument('--plot')
    args = ap.parse_args()
    r = rebuild(args.csv, args.i_out, args.l_uh * 1e-6, args.period_us * 1e-6)
    k = int(np.argmax(r['i']))
    print(f"mean v_L removed {r['v_mean']:+.2f} V, SW2 high {r['high_ns']:.0f} ns")
    print(f"valley {r['i'].min():+.2f} A, peak {r['i'][k]:+.2f} A at {r['t_us'][k]:.2f} us")
    if args.plot:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        fig, ax = plt.subplots(figsize=(10, 3.6))
        ax.plot(r['t_us'], r['i'], label='L1 rebuilt from (SW1-SW2)/L, offset from I_out')
        ax.plot(r['t_us'], r['il'], 'k', lw=0.6, label='IL_MON')
        ax.plot(r['t_us'], r['sw2'] / 10, 'C1', lw=0.6, label='SW2 / 10 V')
        ax.set_ylim(-1.5, 2.0)
        ax.set_xlabel('us from the SW1 rise')
        ax.set_ylabel('A')
        ax.grid(alpha=0.3)
        ax.legend(fontsize=8)
        ax.set_title(args.csv.split('/')[-1], fontsize=9)
        fig.tight_layout()
        fig.savefig(args.plot, dpi=90)


if __name__ == '__main__':
    main()

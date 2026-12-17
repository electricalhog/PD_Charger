#!/usr/bin/env python3
"""IL_MON against L1's current rebuilt from the switch nodes, one row per SW1 pulse.

    python3 ilmon_vs_vl.py dcm_5v_a.csv [more.csv ...] [--plot out.png] [--l-uh 4.7]

Captures: `bu scope capture CH1 CH2 CH3 --raw` with CH1 IL_MON (0.1 V/A), CH2 SW1, CH3 SW2.
L1's current is integrated from 0 at each SW1 rise:  i = (1/L) * integral(SW1 - SW2) dt.  That holds in DCM,
where each pulse starts from zero current (rings of tens of mA aside); in CCM it gives only the ripple.
IL_MON's charge is counted from 150 ns after the rise, to leave out the edge spike.
"""
import argparse

import numpy as np

SPIKE_S = 150e-9
WINDOW_S = 2.5e-6
SW1_RISE_V = 8.0


def pulses(path, l_h):
    d = np.genfromtxt(path, delimiter=',', names=True)
    t, sw1, sw2, il = d['t_s'], d['CH2'], d['CH3'], d['CH1'] * 10.0
    dt = t[1] - t[0]
    il = il - np.median(il)
    skip = int(SPIKE_S / dt)
    for r in np.where((sw1[:-1] < SW1_RISE_V) & (sw1[1:] >= SW1_RISE_V))[0]:
        a, b = r, r + int(WINDOW_S / dt)
        if b > len(t):
            continue
        i = np.cumsum(sw1[a:b] - sw2[a:b]) * dt / l_h
        k = int(np.argmax(i))
        z = k + int(np.argmax(i[k:] <= 0))
        m = il[a:b]
        km = skip + int(np.argmax(m[skip:]))
        yield dict(file=path, t0_us=t[r] * 1e6,
                   true_peak_a=i[k], true_peak_us=k * dt * 1e6, true_end_us=z * dt * 1e6,
                   true_q_nc=np.trapezoid(np.clip(i[:z], 0, None), dx=dt) * 1e9,
                   mon_peak_a=m[km], mon_peak_us=km * dt * 1e6,
                   mon_q_nc=np.trapezoid(np.clip(m[skip:], 0, None), dx=dt) * 1e9,
                   t=(t[a:b] - t[r]) * 1e6, i=i, m=m)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('csv', nargs='+')
    ap.add_argument('--l-uh', type=float, default=4.7)
    ap.add_argument('--plot')
    args = ap.parse_args()
    rows = [p for f in args.csv for p in pulses(f, args.l_uh * 1e-6)]
    print('file                 t0 us | L1: peak A @us  end us  Q nC | IL_MON: peak A @us  Q nC')
    for p in rows:
        print(f"{p['file'][-20:]:20s} {p['t0_us']:5.2f} | {p['true_peak_a']:5.2f} {p['true_peak_us']:5.2f}"
              f" {p['true_end_us']:6.2f} {p['true_q_nc']:5.0f} | {p['mon_peak_a']:5.2f} {p['mon_peak_us']:5.2f}"
              f" {p['mon_q_nc']:5.0f}")
    if args.plot:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        fig, axes = plt.subplots(len(rows), 1, figsize=(9, 2.2 * len(rows)), sharex=True)
        for ax, p in zip(np.atleast_1d(axes), rows):
            ax.plot(p['t'], p['i'], 'C0', label='L1 from (SW1-SW2)/L')
            ax.plot(p['t'], p['m'], 'k', lw=0.7, label='IL_MON')
            ax.set_ylim(-0.6, 1.5)
            ax.set_ylabel('A')
            ax.set_title(f"{p['file'].split('/')[-1]}  pulse at {p['t0_us']:.2f} us", fontsize=9)
            ax.grid(alpha=0.3)
        np.atleast_1d(axes)[0].legend(fontsize=8)
        np.atleast_1d(axes)[-1].set_xlabel('us from the SW1 rise')
        fig.tight_layout()
        fig.savefig(args.plot, dpi=90)


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""The three unified-modulation SW_OVP traces of 2026-12-17 on one figure.

    python3 plot_traces.py      # writes traces.png next to this script

Each trace is `bu regulator trace` (one sample per PID cycle, 50 us): V_out and the loop's signed
current command (u_mv; in unified modulation it is the command in mA).
"""
import csv
import os

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
RUNS = [
    ('trace_10w_ovp_fc1k.csv', '10 W release at 20 V (anchor off, no valley tracking)'),
    ('trace_izvs_1to1p5.csv', 'I_zvs 1.0 -> 1.5 A at 20 V, no load (valley tracking on)'),
    ('trace_30w_entry_ovp.csv', 'entry from boost CCM at 30 W, 20 V'),
]
fig, axes = plt.subplots(len(RUNS), 1, figsize=(10, 9))
for ax, (name, title) in zip(axes, RUNS):
    rows = list(csv.DictReader(open(os.path.join(HERE, name))))
    rows = rows[-140:]
    t = [float(r['t_ms']) for r in rows]
    ax.plot(t, [int(r['v_out_mv']) * 1e-3 for r in rows], 'C0', label='V_out [V]')
    ax.axhline(22.0, color='r', lw=0.8, ls='--', label='SW_OVP 22 V')
    ax.set_ylabel('V')
    ax2 = ax.twinx()
    ax2.plot(t, [int(r['u_mv']) for r in rows], 'k', lw=0.9, label='command [mA]')
    ax2.set_ylabel('mA')
    ax.set_title(title, fontsize=10)
    ax.legend(loc='upper left', fontsize=8)
    ax2.legend(loc='lower left', fontsize=8)
axes[-1].set_xlabel('ms from the trigger (|error| over the threshold)')
fig.tight_layout()
fig.savefig(os.path.join(HERE, 'traces.png'), dpi=100)

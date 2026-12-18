#!/usr/bin/env python3
"""Reduce the raw captures in data/ (local only) to the small CSVs in figures/ that the report's plots use.

Run from anywhere: python3 figures.py. Pure Python.

figures/
  load_m{0,3}_12V.csv    regulator trace around a 10 ms output-switch pulse at 12 V, -5..75 ms (50 us samples)
  steady_m{0,3}_12V.csv  regulator trace, 12 V steady state, 95 ms (50 us samples)
  sw_m{0,3}.csv          scope, 12 V switching (IL_MON, SW1, SW2), -1..11 us, every 2nd sample (8 ns)
  dip_zoom.csv           scope, mode 3 dip onset, -12..3 us, every 2nd sample
  dip_periods.csv        scope, mode 3 dip reduced to one row per 5 us period: Q1 on-time (SW1 > 12.3 V, the pulse
                         that starts within 0.35 us of the period grid and is > 300 ns), widest later SW1 pulse > 300 ns
                         in the same period (0 = none), mean V_out (AC) and IL_MON peak
  ovp_env.csv            scope, fault_1 reproduction (first OV-skip version), V_out min/max/mean and IL_MON mean
                         per 10 us
"""
import csv, gzip, os

D = os.path.dirname(os.path.abspath(__file__))
SRC, OUT = os.path.join(D, 'data'), os.path.join(D, 'figures')
TH = 12.3  # SW1 threshold, V (half of V_in)


def rows(name):
    return list(csv.DictReader(gzip.open(os.path.join(SRC, name), 'rt')))


def scope(name):
    return [tuple(map(float, x)) for x in list(csv.reader(gzip.open(os.path.join(SRC, name), 'rt')))[1:]]


def writer(name, header):
    w = csv.writer(open(os.path.join(OUT, name), 'w'))
    w.writerow(header)
    return w


def sw1_pulses(r):
    out, hi, st = [], False, 0.0
    for t, _i, s1, _s2, _v in r:
        if not hi and s1 > TH:
            hi, st = True, t
        elif hi and s1 < TH:
            hi = False
            out.append((st, t - st))
    return out


os.makedirs(OUT, exist_ok=True)

for out, src, lo, hi in (('load_m0_12V.csv', 'load_m0_12000mV_10ms_trace.csv.gz', -5, 75),
                         ('load_m3_12V.csv', '3d541ed5_load_m3_12000mV_10ms_trace.csv.gz', -5, 75),
                         ('steady_m0_12V.csv', 'steady_m0_12000mV_trace.csv.gz', 0, 95),
                         ('steady_m3_12V.csv', '3d541ed5_steady_m3_12000mV_trace.csv.gz', 0, 95)):
    w = writer(out, ['t_ms', 'v_out_mv', 'switch_on'])
    for x in rows(src):
        if lo - 1e-6 <= float(x['t_ms']) <= hi + 1e-6:
            w.writerow([x['t_ms'], x['v_out_mv'], x['switch_on']])

for out, src in (('sw_m0.csv', 'steady_m0_12000mV_sw.csv.gz'), ('sw_m3.csv', '3d541ed5_steady_m3_12000mV_sw.csv.gz')):
    w = writer(out, ['t_us', 'il_v', 'sw1_v', 'sw2_v'])
    for i, x in enumerate(scope(src)):
        if -1e-6 <= x[0] <= 11e-6 and i % 2 == 0:
            w.writerow(['%.3f' % (x[0] * 1e6), x[1], x[2], x[3]])

r = scope('dip_m3_12V.csv.gz')
w = writer('dip_zoom.csv', ['t_us', 'il_v', 'sw1_v', 'sw2_v', 'vout_mv'])
for i, x in enumerate(r):
    if -12e-6 <= x[0] <= 3e-6 and i % 2 == 0:
        w.writerow(['%.3f' % (x[0] * 1e6), x[1], x[2], x[3], '%.0f' % (x[4] * 1000)])

pul = sw1_pulses(r)
mains = [p for p in pul if p[1] > 300e-9 and min((p[0] + 0.5e-6) % 5e-6, 5e-6 - (p[0] + 0.5e-6) % 5e-6) < 0.35e-6]
w = writer('dip_periods.csv', ['t_us', 'q1_ns', 'extra_ns', 'vout_mv', 'il_pk_v'])
for k, (st, wd) in enumerate(mains[:-1]):
    en = mains[k + 1][0]
    seg = [x for x in r if st <= x[0] < en]
    ex = max([p[1] for p in pul if st + wd < p[0] < en and p[1] > 300e-9] or [0])
    w.writerow(['%.2f' % (st * 1e6), '%.0f' % (wd * 1e9), '%.0f' % (ex * 1e9),
                '%.0f' % (1000 * sum(x[4] for x in seg) / len(seg)), '%.3f' % max(x[1] for x in seg)])

r = scope('ovp_loaddrop_m3_12V.csv.gz')
w = writer('ovp_env.csv', ['t_ms', 'v_min', 'v_max', 'v_mean', 'il_mean'])
B = 250  # 10 us at 25 MSa/s
for k in range(0, len(r) - B + 1, B):
    seg = r[k:k + B]
    v = [x[4] for x in seg]
    w.writerow(['%.3f' % (seg[0][0] * 1e3), '%.3f' % min(v), '%.3f' % max(v), '%.3f' % (sum(v) / B),
                '%.3f' % (sum(x[1] for x in seg) / B)])

print(OUT)

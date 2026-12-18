#!/usr/bin/env python3
"""pid_prof.py [--reset [--sections]]: read the PID ISR profile (regulator.c pid_hist, pid_tick_*, pid_sec_*) via bu.

--reset clears it; with --sections the firmware also keeps the per-section split (pid_prof_sections = 1,
about 2 us per tick), without it only the tick histogram, mean and maximum.  A read sets pid_prof_hold for its
duration, so all counters come from the same instant (each bu read takes ~1 s; before 2026-12-12 the tick count
was read last and every mean came out ~15 % low).  Needs firmware from 2026-12-12 (pid_prof_hold, 1 us bins)."""
import json, subprocess, sys
B = '/home/daniel/GitHub/PD_Charger/tools/bringup/bu'
def rd(s, n): return json.loads(subprocess.run([B, 'mem', 'read', s, '--type', 'u32', '--count', str(n)], capture_output=True, text=True).stdout)['values']
def wr(s, v): subprocess.run([B, 'mem', 'write', s, str(v), '--type', 'u32'], capture_output=True)
if '--reset' in sys.argv:
    sec = 1 if '--sections' in sys.argv else 0
    wr('pid_prof_sections', sec); wr('pid_prof_reset', 1)
    print('reset, sections', sec); sys.exit()
names = ['entry..debug_poll', '1 ADC update', '2 gains/vin filt/sweep', '4a slew + 3b mode select', '4 softstart/connect/5 V-loop DCM math',
         '5a currents..5d ilim', '5b CCM enter/leave decisions', '5c CCM OCP + pcmc', '6 modulator/6a PCMC DCM', '6b..6c CCM/HRTIM writes',
         '7 telemetry/7b skip', '8 safety/9 ready', '10 debug capture/10b trace']
wr('pid_prof_hold', 1)
try:
    ticks, ts, tmax, hist, sec = rd('pid_ticks', 1)[0], rd('pid_tick_sum', 2), rd('pid_tick_max', 1)[0], rd('pid_hist', 64), rd('pid_prof_sections', 1)[0]
    if sec: ssum, smax, cp = rd('pid_sec_sum', 13), rd('pid_sec_max', 13), rd('pid_cp_max', 14)
finally:
    if '--keep-hold' not in sys.argv: wr('pid_prof_hold', 0)
tot = ts[0] | ts[1] << 32
n = max(ticks, 1)
def pct(p):
    acc = 0
    for k, h in enumerate(hist):
        acc += h
        if acc >= p * sum(hist): return k
print(f'{ticks} ticks, mean {tot / n / 170:.2f} us, p50 {pct(.5)}-{pct(.5)+1} us, p99 {pct(.99)}-{pct(.99)+1} us, '
      f'p99.99 {pct(.9999)}-{pct(.9999)+1} us, max {tmax / 170:.1f} us' + ('  [section split on: +~2 us]' if sec else ''))
if sec:
    print(f'{"section":42} {"mean us":>8} {"share":>6} {"max us":>7}  slowest-tick split (us)')
    st = sum(ssum)
    for i, nm in enumerate(names):
        nxt = next((cp[j] for j in range(i + 1, 14) if cp[j]), None)
        split = f'{(nxt - (cp[i] if i else 0)) / 170:6.1f}' if (i == 0 or cp[i]) and nxt else '     -'
        print(f'{nm:42} {ssum[i] / n / 170:8.2f} {100 * ssum[i] / max(st, 1):5.1f}% {smax[i] / 170:7.1f}  {split}')
print('histogram (1 us bins):', ' '.join(f'{k}:{h}' for k, h in enumerate(hist) if h))

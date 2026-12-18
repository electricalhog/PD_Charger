import csv, json, sys, os
D = sys.argv[1]
steps = [json.loads(l) for l in open(os.path.join(D, 'steps.jsonl'))]
CH = [('CH1', 'IL_MON', 'V'), ('CH2', 'SW1', 'V'), ('CH3', 'SW2', 'V'), ('CH4', 'V_out ripple (AC)', 'mV')]
SURF, INK, INK2, GRID, SER = '#ffffff', '#191919', '#666666', '#e6e6e6', '#257de0'
data = {}
for s in steps:
    rows = list(csv.reader(open(os.path.join(D, 'pps_%d.csv' % s['pps']))))[1:]
    t = [float(r[0]) * 1e6 for r in rows]
    chs = [[float(r[i + 1]) * (1000 if i == 3 else 1) for r in rows] for i in range(4)]
    data[s['pps']] = (t, chs)
# shared y range per column (robust: 0.5 / 99.5 percentile)
yr = []
for i in range(4):
    v = sorted(x for (t, c) in data.values() for x in c[i])
    lo, hi = v[int(len(v) * 0.002)], v[int(len(v) * 0.998)]
    pad = (hi - lo) * 0.08
    yr.append((lo - pad, hi + pad))
PW, PH, LW, TOP, GAPX, GAPY = 260, 92, 260, 84, 18, 14
W = LW + 4 * PW + 3 * GAPX + 20
H = TOP + len(steps) * (PH + GAPY) + 40
o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" font-family="system-ui,sans-serif" font-size="12">' % (W, H),
     '<rect width="100%%" height="100%%" fill="%s"/>' % SURF,
     '<text x="16" y="24" font-size="16" font-weight="600" fill="%s">Mode 3 PPS sweep 21 → 5 V, 25.3 Ω, V_in 24.6 V (2026-12-06, image f07538f8)</text>' % INK,
     '<text x="16" y="44" fill="%s">One raw acquisition per step, 250 MSa/s, trigger SW1 rising, ±12 µs (about 5 periods). Each column shares one y-scale.</text>' % INK2]
for j, (_, name, unit) in enumerate(CH):
    x0 = LW + j * (PW + GAPX)
    o.append('<text x="%d" y="%d" font-weight="600" fill="%s">%s [%s]</text>' % (x0, TOP - 22, INK, name, unit))
    o.append('<text x="%d" y="%d" fill="%s">y %.3g to %.3g</text>' % (x0, TOP - 7, INK2, yr[j][0], yr[j][1]))
for k, s in enumerate(steps):
    y0 = TOP + k * (PH + GAPY)
    lab1 = '%.1f V  ·  %d mA' % (s['vout'] / 1000, s['iout'])
    lab2 = '%s  ·  t_on %d ns' % ('DCM' if s['dcm'] else 'CCM', s['ton_ns'])
    lab3 = 'tail refresh %s  ·  ISR %.1f µs' % (('%.2f µs' % (s['tail_ns'] / 1000)) if s['tail_ns'] else 'at start', s['isr_mean_us'])
    o.append('<text x="16" y="%d" font-weight="600" fill="%s">PPS %d V</text>' % (y0 + 18, INK, s['pps'] // 1000))
    for n, l in enumerate((lab1, lab2, lab3)):
        o.append('<text x="16" y="%d" fill="%s">%s</text>' % (y0 + 36 + 16 * n, INK2, l))
    t, chs = data[s['pps']]
    t0, t1 = t[0], t[-1]
    for j in range(4):
        x0 = LW + j * (PW + GAPX)
        lo, hi = yr[j]
        X = lambda tt: x0 + (tt - t0) / (t1 - t0) * PW
        Y = lambda v: y0 + PH - (min(max(v, lo), hi) - lo) / (hi - lo) * PH
        o.append('<rect x="%d" y="%d" width="%d" height="%d" fill="none" stroke="%s"/>' % (x0, y0, PW, PH, GRID))
        for g in range(-10, 11, 5):
            gx = X(g)
            o.append('<line x1="%.1f" x2="%.1f" y1="%d" y2="%d" stroke="%s"/>' % (gx, gx, y0, y0 + PH, GRID))
        if lo < 0 < hi:
            o.append('<line x1="%d" x2="%d" y1="%.1f" y2="%.1f" stroke="%s"/>' % (x0, x0 + PW, Y(0), Y(0), GRID))
        # min/max envelope per pixel column keeps the edges and spikes
        c = chs[j]; nb = PW * 2; per = max(1, len(c) // nb); pts = []
        for b in range(0, len(c), per):
            seg = c[b:b + per]; tt = t[b]
            a, z = min(seg), max(seg)
            pts += [(X(tt), Y(a)), (X(tt), Y(z))] if seg.index(a) < seg.index(z) else [(X(tt), Y(z)), (X(tt), Y(a))]
        o.append('<polyline fill="none" stroke="%s" stroke-width="1.2" points="%s"><title>PPS %d V, %s: min %.2f, max %.2f %s</title></polyline>'
                 % (SER, ' '.join('%.1f,%.1f' % p for p in pts), s['pps'] // 1000, CH[j][1], min(c), max(c), CH[j][2]))
        if k == len(steps) - 1:
            for g in range(-10, 11, 5):
                o.append('<text x="%.1f" y="%d" text-anchor="middle" fill="%s">%d µs</text>' % (X(g), y0 + PH + 16, INK2, g))
o.append('</svg>')
open(os.path.join(D, 'sweep.svg'), 'w').write('\n'.join(o))
print(os.path.join(D, 'sweep.svg'))

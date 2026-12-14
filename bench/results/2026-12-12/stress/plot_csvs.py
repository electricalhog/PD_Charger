#!/usr/bin/env python3
"""Quick SVG graphs of a stress run's efficiency.csv and soak_minutes.csv.

Pure Python (no matplotlib on the Pi). Usage: plot_csvs.py 24vin-140w-soak-4x8min
Writes 24vin-140w-soak-4x8min/staircase.svg and 24vin-140w-soak-4x8min/soak.svg.
"""
import csv
import sys
from pathlib import Path

# Okabe-Ito order (colour-blind safe); assigned by contract, never by rank.
COLORS = {"PPS9": "#0072B2", "FIX15": "#E69F00", "FIX20": "#009E73", "AVS28": "#D55E00"}
NAMES = {"PPS9": "9 V PPS", "FIX15": "15 V", "FIX20": "20 V", "AVS28": "28 V AVS"}
INK, MUTED, GRID = "#222", "#666", "#e3e3e3"


def nice_ticks(lo, hi, n=5):
    span = (hi - lo) or 1.0
    raw = span / n
    mag = 10 ** __import__("math").floor(__import__("math").log10(raw))
    step = min((m * mag for m in (1, 2, 2.5, 5, 10) if m * mag >= raw), default=10 * mag)
    t0 = (lo // step) * step
    ticks = []
    t = t0
    while t <= hi + step * 1e-9:
        if t >= lo - step * 1e-9:
            ticks.append(round(t, 10))
        t += step
    return ticks, step


def fmt(v):
    return f"{v:g}" if abs(v) >= 1 or v == 0 else f"{v:.2g}"


class Panel:
    """One chart: single y-axis, x/y linear."""

    def __init__(self, x0, y0, w, h, title, xlab, ylab, xr, yr):
        self.x0, self.y0, self.w, self.h = x0, y0, w, h
        self.title, self.xlab, self.ylab = title, xlab, ylab
        self.xt, _ = nice_ticks(*xr)
        self.yt, _ = nice_ticks(*yr)
        self.xr = (min(self.xt[0], xr[0]), max(self.xt[-1], xr[1]))
        self.yr = (min(self.yt[0], yr[0]), max(self.yt[-1], yr[1]))
        self.out = []

    def X(self, x):
        return self.x0 + (x - self.xr[0]) / ((self.xr[1] - self.xr[0]) or 1) * self.w

    def Y(self, y):
        return self.y0 + self.h - (y - self.yr[0]) / ((self.yr[1] - self.yr[0]) or 1) * self.h

    def frame(self):
        o = self.out
        o.append(f'<text x="{self.x0}" y="{self.y0 - 14}" class="t">{self.title}</text>')
        for t in self.yt:
            y = self.Y(t)
            o.append(f'<line x1="{self.x0}" x2="{self.x0 + self.w}" y1="{y:.1f}" y2="{y:.1f}" stroke="{GRID}"/>')
            o.append(f'<text x="{self.x0 - 6}" y="{y + 4:.1f}" class="a" text-anchor="end">{fmt(t)}</text>')
        for t in self.xt:
            x = self.X(t)
            o.append(f'<text x="{x:.1f}" y="{self.y0 + self.h + 16}" class="a" text-anchor="middle">{fmt(t)}</text>')
        o.append(f'<line x1="{self.x0}" x2="{self.x0 + self.w}" y1="{self.y0 + self.h}" y2="{self.y0 + self.h}" stroke="{MUTED}"/>')
        o.append(f'<text x="{self.x0 + self.w / 2}" y="{self.y0 + self.h + 34}" class="a" text-anchor="middle">{self.xlab}</text>')
        o.append(f'<text x="{self.x0 - 44}" y="{self.y0 + self.h / 2}" class="a" text-anchor="middle" '
                 f'transform="rotate(-90 {self.x0 - 44} {self.y0 + self.h / 2})">{self.ylab}</text>')

    def line(self, pts, color, dash=None, marker=True, tips=None):
        if not pts:
            return
        d = " ".join(f"{self.X(x):.1f},{self.Y(y):.1f}" for x, y in pts)
        da = f' stroke-dasharray="{dash}"' if dash else ""
        self.out.append(f'<polyline points="{d}" fill="none" stroke="{color}" stroke-width="2"{da}/>')
        if marker:
            for i, (x, y) in enumerate(pts):
                tip = f"<title>{tips[i]}</title>" if tips else ""
                self.out.append(f'<circle cx="{self.X(x):.1f}" cy="{self.Y(y):.1f}" r="4" fill="{color}" '
                                f'stroke="#fff" stroke-width="2">{tip}</circle>')

    def label(self, x, y, text, anchor="start", dx=6, dy=-6):
        self.out.append(f'<text x="{self.X(x) + dx:.1f}" y="{self.Y(y) + dy:.1f}" class="l" '
                        f'text-anchor="{anchor}">{text}</text>')


def svg(path, w, h, title, panels, legend=None):
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}" '
         f'font-family="system-ui, sans-serif">',
         f'<style>.t{{font-size:13px;font-weight:600;fill:{INK}}}.a{{font-size:11px;fill:{MUTED}}}'
         f'.l{{font-size:11px;fill:{INK}}}.h{{font-size:15px;font-weight:600;fill:{INK}}}</style>',
         f'<rect width="{w}" height="{h}" fill="#fff"/>',
         f'<text x="20" y="24" class="h">{title}</text>']
    if legend:
        x = 20
        for name, color in legend:
            o.append(f'<rect x="{x}" y="36" width="12" height="12" rx="2" fill="{color}"/>')
            o.append(f'<text x="{x + 17}" y="46" class="l">{name}</text>')
            x += 30 + 7 * len(name)
    for p in panels:
        o += p.out
    o.append("</svg>")
    Path(path).write_text("\n".join(o) + "\n")
    print("wrote", path)


def rows(p):
    with open(p) as f:
        return list(csv.DictReader(f))


def staircase(run):
    r = rows(run / "efficiency.csv")
    groups = {}
    for row in r:
        groups.setdefault(row["contract"], []).append(row)
    f = lambda row, k: float(row[k])
    pmax = max(f(x, "charger_pout_W") for x in r)
    W, PW, PH = 1020, 400, 230
    pos = [(80, 100), (580, 100), (80, 420), (580, 420)]

    p1 = Panel(*pos[0], PW, PH, "VBUS ripple at the receptacle (sink, p-p)", "charger P_out (W)", "mV p-p",
               (0, pmax), (0, max(f(x, "sink_p2p_mV") for x in r)))
    p2 = Panel(*pos[1], PW, PH, "VBUS at the receptacle, change from first step", "charger P_out (W)", "mV",
               (0, pmax), (-500, 50))
    p3 = Panel(*pos[2], PW, PH, "Charger P_out vs load setpoint (dashed: equal)", "load P_set (W)", "charger P_out (W)",
               (0, 140), (0, 140))
    p4 = Panel(*pos[3], PW, PH, "Charger V_out minus receptacle VBUS (cable + shield)", "charger I_out (A)", "mV",
               (0, max(f(x, "charger_iout_A") for x in r)), (0, max(f(x, "drop_mV") for x in r)))
    for p in (p1, p2, p3, p4):
        p.frame()
    p3.line([(0, 0), (140, 140)], MUTED, dash="4 4", marker=False)
    for c, g in groups.items():
        col = COLORS.get(c, INK)
        po = [f(x, "charger_pout_W") for x in g]
        tips = [f"{NAMES.get(c, c)} set {x['P_set_W']} W: out {x['charger_pout_W']} W, "
                f"VBUS {x['sink_vbus_V']} V, {x['sink_p2p_mV']} mV p-p, {x['mode']} ccm={x['ccm']}" for x in g]
        p1.line(list(zip(po, [f(x, "sink_p2p_mV") for x in g])), col, tips=tips)
        v0 = f(g[0], "sink_vbus_V")
        p2.line(list(zip(po, [(f(x, "sink_vbus_V") - v0) * 1000 for x in g])), col, tips=tips)
        p3.line(list(zip([f(x, "P_set_W") for x in g], po)), col, tips=tips)
        p4.line(list(zip([f(x, "charger_iout_A") for x in g], [f(x, "drop_mV") for x in g])), col, tips=tips)
    worst = max(r, key=lambda x: f(x, "sink_p2p_mV"))
    p1.label(f(worst, "charger_pout_W"), f(worst, "sink_p2p_mV"),
             f"{NAMES.get(worst['contract'])} {worst['P_set_W']} W, DCM: {float(worst['sink_p2p_mV']):.0f} mV",
             dy=4)
    last = r[-1]
    p3.label(f(last, "P_set_W"), f(last, "charger_pout_W"), f"{f(last, 'charger_pout_W'):.1f} W", anchor="end",
             dx=-8, dy=14)
    svg(run / "staircase.svg", W, 720, f"Stress staircase, {run.name}: one point per 20 s load step",
        [p1, p2, p3, p4], legend=[(NAMES[c], COLORS[c]) for c in groups if c in COLORS])


def soak(run):
    r = rows(run / "soak_minutes.csv")
    f = lambda row, k: float(row[k])
    t = [f(x, "t_s") / 60 for x in r]
    chunks = sorted({x["chunk"] for x in r})
    W, PW, PH = 1020, 400, 200
    specs = [
        ("Charger P_out (W)", "charger_pout_W", (130, 140)),
        ("VBUS at the receptacle (V)", "sink_vbus_V", (26.7, 27.0)),
        ("VBUS ripple, sink p-p (mV)", "sink_p2p_mV", (0, 600)),
        ("Load NTC (mV, lower = hotter)", "temp_mv_mean", (1550, 1700)),
    ]
    pos = [(80, 80), (580, 80), (80, 370), (580, 370)]
    panels = []
    for (title, key, yr), (x0, y0) in zip(specs, pos):
        ys = [f(x, key) for x in r]
        p = Panel(x0, y0, PW, PH, title, "time since soak start (min)", "", (0, max(t)),
                  (min(yr[0], min(ys)), max(yr[1], max(ys))))
        p.frame()
        for c in chunks:  # one polyline per chunk so the rests show as gaps
            pts = [(ti, yi) for ti, yi, x in zip(t, ys, r) if x["chunk"] == c]
            tips = [f"chunk {x['chunk']} min {x['minute']}: {x[key]}" for x in r if x["chunk"] == c]
            p.line(pts, COLORS["AVS28"], tips=tips)
        panels.append(p)
    panels[2].label(t[0], f(r[0], "sink_p2p_mV"), "minute 1 of each chunk: load ramp", dy=-4)
    svg(run / "soak.svg", W, 640,
        f"140 W soak, {run.name}: 4 x 8 min at 28 V, 2 min rests (one point per minute)", panels)


if __name__ == "__main__":
    run = Path(sys.argv[1] if len(sys.argv) > 1 else "24vin-140w-soak-4x8min")
    staircase(run)
    if (run / "soak_minutes.csv").exists():
        soak(run)

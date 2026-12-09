#!/usr/bin/env python3
"""Minimal pure-Python waveform PNG: plot.py CSV OUT.png [t0_us t1_us] [CH:lo:hi ...]
One panel per channel, vertical grid every 1 us (every 5 us darker), horizontal grid
lines at each integer volt of CH1 (0.5 V for ranges under 5 V)."""
import csv, struct, sys, zlib

def png(path, w, h, px):
    raw = b''.join(b'\x00' + bytes(px[y * w * 3:(y + 1) * w * 3]) for y in range(h))
    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

def main():
    a = sys.argv[1:]
    src, out = a[0], a[1]
    rows = list(csv.reader(open(src)))
    hdr, data = rows[0], [[float(x) for x in r] for r in rows[1:] if r]
    t = [r[0] * 1e6 for r in data]
    t0, t1 = (float(a[2]), float(a[3])) if len(a) > 3 else (t[0], t[-1])
    specs = []
    for s in a[4:]:
        n, lo, hi = s.split(':'); specs.append((n, float(lo), float(hi)))
    if not specs:
        for i, n in enumerate(hdr[1:], 1):
            v = [r[i] for r in data]; specs.append((n, min(v), max(v)))
    W, PH = 1400, 220
    H = PH * len(specs)
    px = bytearray([255] * (W * H * 3))
    def put(x, y, c):
        if 0 <= x < W and 0 <= y < H:
            k = (y * W + x) * 3; px[k:k + 3] = bytes(c)
    cols = [(200, 160, 0), (0, 150, 200), (190, 0, 160), (0, 90, 220), (0, 150, 60)]
    for p, (n, lo, hi) in enumerate(specs):
        y0 = p * PH
        for x in range(W):
            put(x, y0, (0, 0, 0))
        us = int(t0)
        while us <= t1:
            x = int((us - t0) / (t1 - t0) * (W - 1))
            g = (150, 150, 150) if us % 5 == 0 else (225, 225, 225)
            for y in range(y0 + 1, y0 + PH):
                put(x, y, g)
            us += 1
        step = 0.5 if hi - lo < 5 else (5.0 if hi - lo > 20 else 1.0)
        v = step * int(lo / step)
        while v <= hi:
            y = y0 + PH - 1 - int((v - lo) / (hi - lo) * (PH - 4)) - 2
            for x in range(0, W, 3):
                put(x, y, (200, 200, 200) if v != 0 else (90, 90, 90))
            v += step
        ci = hdr.index(n)
        prev = None
        for r, tt in zip(data, t):
            if tt < t0 or tt > t1:
                continue
            x = int((tt - t0) / (t1 - t0) * (W - 1))
            vv = min(max(r[ci], lo), hi)
            y = y0 + PH - 1 - int((vv - lo) / (hi - lo) * (PH - 4)) - 2
            if prev:
                px0, py0 = prev
                for yy in range(min(py0, y), max(py0, y) + 1):
                    put(x, yy, cols[p % len(cols)])
            put(x, y, cols[p % len(cols)])
            prev = (x, y)
    png(out, W, H, px)

main()

"""ringload.py: load a vbus_log.py capture (OUT.u16 + OUT.idx.csv) of either sink ring format.

load(prefix) -> dict(v=VBUS raw samples, i=IBUS raw samples or None, K=mV per VBUS count, SAT=saturation
count, idx=[(host_s, per-channel sample index, gap)], t0_epoch, rate=per-channel Sa/s estimate).
channels=1 (before 2026-12-11 night): VBUS only, divider 6.  channels=2: VBUS/IBUS interleaved, starting
with VBUS, divider_x1000 in the header (10256 with the 47k across the shield's 40k)."""
import re, struct

def load(prefix):
    raw = open(prefix + '.u16', 'rb').read()
    s = struct.unpack(f'<{len(raw) // 2}H', raw)
    L = open(prefix + '.idx.csv').read().splitlines()
    hdr = dict(re.findall(r'(\w+)=([\d.]+)', L[0]))
    ch = int(hdr.get('channels', 1))
    div = int(hdr['divider_x1000']) / 1000 if 'divider_x1000' in hdr else float(hdr.get('divider', 6))
    idx = [(float(a), int(b) // ch, int(g)) for a, b, g in (l.split(',') for l in L[2:])]
    v = s[0::ch] if ch > 1 else s
    i = s[1::ch] if ch > 1 else None
    rate = (idx[-1][1] - idx[0][1]) / (idx[-1][0] - idx[0][0]) if len(idx) > 1 else 0
    return dict(v=v, i=i, K=3300 / 4095 * div, SAT=4087, idx=idx, t0_epoch=float(hdr['t0_epoch']), rate=rate,
                channels=ch)

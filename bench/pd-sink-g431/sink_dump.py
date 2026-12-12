#!/usr/bin/env python3
"""sink_dump.py [--elf ELF] [--serial SN] [--json]: read the sink's EVT_RING (last ~2 kB of emitted lines,
'<ms> line') and the stack high-water mark over SWD, without halting the core (src/shared.rs, main.rs)."""
import argparse, json, subprocess, sys, tempfile, os
HERE = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser()
ap.add_argument("--elf", default=os.path.join(HERE, "target/thumbv7em-none-eabihf/release/pd-sink-g431"))
ap.add_argument("--serial", default="001E002E3532510831333430")
ap.add_argument("--json", action="store_true")
a = ap.parse_args()
nm = {l.split()[2]: int(l.split()[0], 16) for l in subprocess.run(["arm-none-eabi-nm", a.elf], capture_output=True,
      text=True, check=True).stdout.splitlines() if len(l.split()) == 3}
ring, head, se = nm["EVT_RING"], nm["EVT_RING_HEAD"], nm["_stack_end"]
top = 0x20008000
with tempfile.TemporaryDirectory() as td:
    f1, f2, f3 = (os.path.join(td, n) for n in ("r", "h", "s"))
    cmd = f"init; dump_image {f1} {ring:#x} 2048; dump_image {f2} {head:#x} 4; dump_image {f3} {se:#x} {top - se}; shutdown"
    cp = subprocess.run(["openocd", "-c", "gdb_port disabled; tcl_port disabled; telnet_port disabled", "-f", "interface/stlink.cfg",
                         "-c", f"adapter serial {a.serial}", "-f", "target/stm32g4x.cfg", "-c", cmd], capture_output=True, text=True)
    if cp.returncode:
        sys.exit(cp.stderr[-800:])
    r, h, st = open(f1, "rb").read(), int.from_bytes(open(f2, "rb").read(), "little"), open(f3, "rb").read()
n = len(r)
data = r[h % n:] + r[:h % n] if h >= n else r[:h]
lines = data.decode(errors="replace").split("\n")
if h >= n:
    lines = lines[1:]  # first is cut
lines = [l for l in lines if l]
k = 0
while k + 4 <= len(st) and st[k:k + 4] == b"\xa5\xa5\xa5\xa5":
    k += 4
used = top - (se + k)
out = {"bytes_written": h, "stack_bytes": top - se, "stack_used_max": used, "stack_free_min": k, "lines": lines}
print(json.dumps(out, indent=1) if a.json else "\n".join(lines) + f"\n# stack used max {used} of {top - se} B, {k} B never touched")

#!/usr/bin/env python3
"""Stream the G431 sink's VBUS ADC ring (src/vbus_ring.rs) over SWD, no target CPU time.

ADC1 + DMA fill VBUS_RING continuously (~16.3 kSa/s); this script runs its own OpenOCD on the
sink's ST-LINK (no reset, no halt) and reads the ring and the DMA CNDTR register through the
debug port while the core runs.

    vbus_log.py OUT_PREFIX [--elf ELF] [--serial SN] [--seconds S]

Writes OUT_PREFIX.u16 (raw 12-bit samples, little endian, continuous; with channels=2 in the
header, VBUS/IBUS pairs starting with VBUS) and OUT_PREFIX.idx.csv
(host_time_s, sample_index after each read, gap flag).  Stops on SIGINT/SIGTERM or --seconds.
A gap (host fell behind by more than the ring) is flagged and the stream resynchronises.
"""
import argparse, os, signal, socket, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ELF = os.path.join(HERE, "target/thumbv7em-none-eabihf/release/pd-sink-g431")
SN = "001E002E3532510831333430"
TCL_PORT = 6670
MAGIC = 0x56425553     # "VBUS": 1 channel, integer divider
MAGIC2 = 0x56424932    # "VBI2": VBUS/IBUS interleaved, divider x1000, IANA uA/mV x1000


def symbols(elf):
    out = subprocess.run(["arm-none-eabi-nm", elf], capture_output=True, text=True, check=True).stdout
    return {l.split()[2]: int(l.split()[0], 16) for l in out.splitlines() if len(l.split()) == 3}


class Tcl:
    def __init__(self, port):
        for _ in range(50):
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
                return
            except OSError:
                time.sleep(0.1)
        raise SystemExit("openocd tcl port did not open")

    def cmd(self, c):
        self.s.sendall(c.encode() + b"\x1a")
        buf = b""
        while not buf.endswith(b"\x1a"):
            d = self.s.recv(1 << 16)
            if not d:
                raise SystemExit("openocd closed")
            buf += d
        return buf[:-1].decode()

    def halfwords(self, addr, count):
        """count u16 from addr (2-aligned) using 32-bit block reads (much faster on ST-LINK)."""
        a0 = addr & ~3
        nw = (addr + 2 * count - a0 + 3) // 4
        w = self.words(a0, 32, nw)
        h = [x for v in w for x in (v & 0xFFFF, v >> 16)]
        o = (addr - a0) // 2
        return h[o:o + count]

    def words(self, addr, width, count):
        r = self.cmd(f"read_memory {addr:#x} {width} {count}")
        try:
            return [int(x, 16) for x in r.split()]
        except ValueError:
            raise SystemExit(f"read_memory failed: {r[:200]}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--elf", default=ELF)
    ap.add_argument("--serial", default=SN)
    ap.add_argument("--seconds", type=float, default=0)
    a = ap.parse_args()

    sy = symbols(a.elf)
    ring, info = sy["VBUS_RING"], sy["VBUS_RING_INFO"]
    ocd = subprocess.Popen(
        ["openocd", "-c", f"gdb_port disabled; telnet_port disabled; tcl_port {TCL_PORT}",
         "-f", "interface/stlink.cfg", "-c", f"adapter serial {a.serial}",
         "-c", "adapter speed 24000", "-f", "target/stm32g4x.cfg", "-c", "init; log_output /dev/null"],
        stdout=subprocess.DEVNULL, stderr=open(a.out + ".openocd.log", "w"))
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    signal.signal(signal.SIGINT, lambda *_: stop.append(1))
    try:
        t = Tcl(TCL_PORT)
        magic, n, cndtr, div = t.words(info, 32, 4)
        if magic == MAGIC:
            hdr = f"channels=1 divider={div}"
        elif magic == MAGIC2:
            ua = t.words(info + 16, 32, 1)[0]
            hdr = f"channels=2 divider_x1000={div} isense_ua_per_mv_x1000={ua}"
        else:
            raise SystemExit(f"VBUS_RING_INFO magic {magic:#x}: wrong ELF for the flashed sink?")
        fb, fi = open(a.out + ".u16", "wb"), open(a.out + ".idx.csv", "w")
        fi.write(f"# ring={n} {hdr} t0_epoch={time.time():.3f}\nhost_s,index,gap\n")
        t0 = time.monotonic()
        # Start on an even ring index: with 2 channels, even stream offsets are VBUS, odd IBUS.
        prev = ((n - t.words(cndtr, 32, 1)[0]) % n) & ~1
        total, tprev, rate = 0, t0, 16270.0
        while not stop and not (a.seconds and time.monotonic() - t0 > a.seconds):
            head = (n - t.words(cndtr, 32, 1)[0]) % n
            now = time.monotonic()
            k = (head - prev) % n
            gap = (now - tprev) * rate > n * 0.8  # may have lapped: data unreliable
            if k:
                if head > prev:
                    s = t.halfwords(ring + 2 * prev, k)
                else:
                    s = t.halfwords(ring + 2 * prev, n - prev) + (t.halfwords(ring, head) if head else [])
                fb.write(struct.pack(f"<{len(s)}H", *s))
                total += len(s)
            fi.write(f"{now - t0:.4f},{total},{int(gap)}\n")
            if now - t0 > 1:
                rate = total / (now - t0)
            prev, tprev = head, now
        el = time.monotonic() - t0
        print(f'{{"ok": true, "samples": {total}, "seconds": {el:.2f}, "rate_sa_s": {total / el:.0f}}}')
    finally:
        ocd.terminate()
        ocd.wait()


if __name__ == "__main__":
    main()

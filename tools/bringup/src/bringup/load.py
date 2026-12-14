"""The bench buck load's own USB console (bench/buck-load-qtpy, QT Py RP2040).

The load is commanded over this USB CDC port (the I2C link to the sink was
dropped 2026-10-06): ``run_load`` streams ``cmd`` lines at 20 Hz, ``exchange``
sends one console command (``status``, ``version``, ``bootsel``).

Two ballasts (2026-12-07): the 10 Ω / 10 W (``ballast=10``, the firmware's
default) and the 1 Ω / 100 W (``ballast=1``).  More than one phase stage
(``stages`` 2-3, above 4.5 A) needs a ``multi-phase`` build.

``flash`` builds the firmware, asks it (or the pico-sdk port firmware it
replaced) to reboot into BOOTSEL, and writes a UF2 to the RPI-RP2 drive.  The
firmware refuses BOOTSEL unless both buck taps are low (main.rs
``bootsel_allowed``): the RP2040 resets with every pad pulled down, which
enables the gate drivers with the low-side FETs on.
"""

from __future__ import annotations

import signal
import struct
import time
from pathlib import Path

from .config import REPO_ROOT, ToolError, out_file, rel, run, tail
from .serialmon import list_ports
from .sink import parse_line

RPI_VID, PICO_CDC_PID = "2e8a", "000a"
PRODUCT = "buck-load-qtpy"
FIRMWARE_DIR = REPO_ROOT / "bench" / "buck-load-qtpy"
ELF = FIRMWARE_DIR / "target" / "thumbv6m-none-eabi" / "release" / "buck-load-qtpy"

# UF2 (https://github.com/microsoft/uf2), RP2040 family.
UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
UF2_FLAG_FAMILY_ID = 0x00002000
RP2040_FAMILY_ID = 0xE48BFF56
FLASH_START, FLASH_END = 0x10000000, 0x11000000
PAGE = 256


def _port(cfg: dict) -> str:
    lc = cfg.get("load", {})
    if lc.get("port"):
        return lc["port"]
    cands = [p for p in list_ports()["ports"] if p["vid"] == RPI_VID and p["pid"] == PICO_CDC_PID]
    ours = [p for p in cands if PRODUCT in (p["description"] or "") or p["serial"] == PRODUCT]
    if ours:
        return ours[0]["device"]
    if len(cands) == 1:
        return cands[0]["device"]   # pico-sdk port firmware, before the first flash
    raise ToolError(f"no {PRODUCT} USB console found ({len(cands)} RP2040 CDC ports)",
                    hint="set [load].port in bringup.local.toml", ports=list_ports()["ports"])


def exchange(cfg: dict, command: str, timeout: float = 2.0) -> dict:
    """One console command, one reply line (parsed like the sink's lines)."""
    import serial
    port = _port(cfg)
    try:
        ser = serial.Serial(port, 115200, timeout=0.05, write_timeout=2.0)
    except serial.SerialException as e:
        raise ToolError(f"cannot open {port}: {e}", hint="user must be in the 'dialout' group") from e
    buf = b""
    with ser:
        ser.reset_input_buffer()
        try:
            ser.write(command.encode() + b"\n")
        except serial.SerialTimeoutException as e:
            raise ToolError(f"{port} accepts no data: the load firmware is not running its USB task",
                            hint="reset the QT Py (RESET button or replug)") from e
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            buf += ser.read(512)
            if b"\n" in buf:
                break
    line = buf.split(b"\n", 1)[0].decode(errors="replace").strip()
    if not line:
        raise ToolError(f"no reply to {command!r} from {port}")
    reply = parse_line(line)
    return {"ok": reply.get("kind") not in ("ERR",), "port": port, "reply": reply, "line": line}


TEL_FIELDS = ("vin_mv", "vout_mv", "iout_ma", "pout_mw", "pvi_mw", "psrc_mw", "duty_pm", "stages", "temp_mv")
BALLASTS = (10, 1)


def firmware_caps(cfg: dict) -> dict:
    """``version`` reply as {"version", "power_stage", "ballasts", "max_stages"}.

    Firmware before 0.3.0 reports no ``ballasts=``: it rejects the ``ballast``
    and ``stages`` keys, so ``run_load`` refuses to drive it.
    """
    v = exchange(cfg, "version")
    r = v["reply"]
    words = v["line"].split()
    ballasts = [int(x) for x in str(r.get("ballasts", "")).split(",") if x]
    return {"line": v["line"], "version": words[2] if len(words) > 2 else None,
            "power_stage": r.get("power_stage"), "ballasts": ballasts, "max_stages": r.get("max_stages", 1)}


def load_limit_ma(contract_ma: int, contract_mv: int, parallel_ohm: float) -> int:
    """The share of the contract current the load may draw beside a fixed resistor on VBUS.

    The bench's 25.3 Ω sits on VBUS beside the load (bench/README.md) and the load
    knows nothing of it: at 28 V it takes 1.1 A of a 3 A contract.  The firmware
    caps its power at the contract (through its efficiency curve), so pass it what is left.
    """
    if parallel_ohm <= 0:
        return contract_ma
    if contract_mv <= 0:
        raise ToolError("--parallel-ohm needs --contract-mv (the fixed resistor's current is V/R)")
    left = contract_ma - int(round(contract_mv / parallel_ohm))
    if left <= 0:
        raise ToolError(f"the {parallel_ohm} ohm on VBUS takes the whole {contract_ma} mA at {contract_mv} mV")
    return left


def run_load(cfg: dict, p_mw: list[int], seconds: float, limit_ma: int = 500, contract_mv: int = 0,
             vin_min_mv: int = 0, clear: bool = False, period_s: float = 0.05, ballast: int = 10,
             stages: int = 1, parallel_ohm: float = 0.0, at_source: bool = False) -> dict:
    """Hold the load at each power target in ``p_mw`` for ``seconds``.

    Sends ``cmd`` every 50 ms (the firmware faults after 250 ms without one),
    stepping the target without disarming in between, and keeps every
    ``TEL`` reply tagged with the target in force.  Always ends with a few
    ``arm=0`` frames, on a fault or an exception too, so the load never waits
    on its watchdog.  Per-step stats cover the second half of each step,
    after the 5 mV/ms V_out ramp.

    ``ballast`` is the resistor on the buck output in ohms (10 or 1); the
    firmware applies that ballast's limits.  ``stages`` caps the phase stages
    (1 = phase 2 alone, 4.5 A; 2 = phases 1+3, 9 A; 3 = all).  ``limit_ma`` is
    the contract current; with ``parallel_ohm`` the current of a fixed
    resistor on VBUS at ``contract_mv`` is taken off it first.

    ``at_source``: each ``p_mw`` is the source's power (the charger's
    output), which the load converts through its measured efficiency curve
    (firmware 0.4.0+); ``psrc_mw`` in ``TEL`` is that estimate while it runs.
    """
    import json

    import serial
    if ballast not in BALLASTS:
        raise ToolError(f"ballast {ballast} ohm unknown", hint=f"one of {BALLASTS}")
    if not 1 <= stages <= 3:
        raise ToolError("stages is 1..3")
    caps = firmware_caps(cfg)
    if ballast not in caps["ballasts"]:
        raise ToolError(f"load firmware does not know ballast selection: {caps['line']}",
                        hint="flash buck-load-qtpy 0.3.0 or later (bu load flash --power-stage)")
    if stages > caps["max_stages"]:
        raise ToolError(f"load firmware switches at most {caps['max_stages']} stage(s): {caps['line']}",
                        hint="stages > 1 needs the multi-phase build (bu load flash --multi-phase); ASK FIRST")
    if at_source and tuple(int(x) for x in (caps["version"] or "0.0.0").split(".")[:2]) < (0, 4):
        raise ToolError(f"load firmware has no source-power target: {caps['line']}",
                        hint="flash buck-load-qtpy 0.4.0 or later (bu load flash --multi-phase)")
    load_ma = load_limit_ma(limit_ma, contract_mv, parallel_ohm)
    port = _port(cfg)
    try:
        ser = serial.Serial(port, 115200, timeout=0, write_timeout=1.0)
    except serial.SerialException as e:
        raise ToolError(f"cannot open {port}: {e}", hint="user must be in the 'dialout' group") from e
    tel: list[dict] = []
    seq = 0
    buf = b""
    target = p_mw[0]
    t0 = time.monotonic()

    def send(arm: bool, clear_fault: bool = False) -> None:
        nonlocal seq
        seq = (seq + 1) & 0xFF
        ser.write((f"cmd seq={seq} arm={int(arm)} clear={int(clear_fault)} p_mw={target if arm else 0} "
                   f"limit_ma={load_ma} contract_mv={contract_mv} vin_min_mv={vin_min_mv} "
                   f"ballast={ballast} stages={stages}" + (" src=1" if at_source else "") + "\n").encode())

    def drain(armed: bool) -> None:
        nonlocal buf
        buf += ser.read(4096)
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.decode(errors="replace").strip()
            if line:
                r = parse_line(line)
                r["t_s"] = round(time.monotonic() - t0, 3)
                r["p_target"] = target if armed else 0
                tel.append(r)

    total = seconds * len(p_mw)
    stopped = False

    def stop(*_):
        # SIGTERM or Ctrl-C ends the run early; it still disarms and reports.
        nonlocal stopped
        stopped = True

    old_term = signal.signal(signal.SIGTERM, stop)
    t0_unix = time.time()
    with ser:
        ser.reset_input_buffer()
        try:
            if clear:
                for _ in range(3):
                    send(False, clear_fault=True)
                    time.sleep(period_s)
                # The replies to the clear still carry the latched fault: keep them apart, or the
                # run's first frame (t_s ~0) reads as a fault of this run (2026-12-14, a vin_sag
                # latched by the previous run stopped the next one before its first step).
                time.sleep(period_s)
                drain(False)
                for r in tel:
                    r["pre_run"] = True
            t0 = time.monotonic()
            t0_unix = time.time()
            next_t = t0
            while not stopped and (el := time.monotonic() - t0) < total:
                target = p_mw[min(int(el // seconds), len(p_mw) - 1)]
                send(True)
                drain(True)
                # A fault ends the run.  A lone ERR (a command line garbled on the way to the
                # QT Py: "unknown command" mid-run, 2026-12-11) does not: the next cmd lands
                # 50 ms later.  Three ERRs in a row with no telemetry between them do.
                if tel and tel[-1].get("state") == "fault":
                    break
                k = 0
                for r in reversed(tel):
                    if r.get("kind") != "ERR":
                        break
                    k += 1
                if k >= 3:
                    break
                next_t += period_s
                try:
                    time.sleep(max(0.0, next_t - time.monotonic()))
                except KeyboardInterrupt:
                    stopped = True
        finally:
            for _ in range(3):
                send(False)
                time.sleep(period_s)
            drain(False)
            signal.signal(signal.SIGTERM, old_term)

    cleared = [r for r in tel if r.get("pre_run") and r.get("kind") == "TEL" and r.get("fault") not in (None, "none")]
    frames = [r for r in tel if r.get("kind") == "TEL" and not r.get("pre_run")]
    f = out_file(cfg, "load_run", "json")
    f.write_text(json.dumps(frames))
    steps = []
    # A run stopped early holds its last target for less than `seconds`.
    run_s = max((r["t_s"] for r in frames if r.get("p_target")), default=0.0)
    step_s = min(seconds, run_s - seconds * (len(p_mw) - 1)) if stopped else seconds
    for i, p in enumerate(p_mw):
        a = seconds * i + (step_s if i == len(p_mw) - 1 else seconds) / 2
        b = seconds * i + (step_s if i == len(p_mw) - 1 else seconds)
        sel = [r for r in frames if a <= r["t_s"] < b and r.get("state") == "running"]
        st = {"p_mw": p, "frames": len(sel)}
        for k in TEL_FIELDS:
            v = [r[k] for r in sel if isinstance(r.get(k), int)]
            if v:
                st[k] = {"min": min(v), "max": max(v), "mean": round(sum(v) / len(v))}
        steps.append(st)
    faults = [r for r in frames if r.get("fault") not in (None, "none")]
    errors = [r for r in tel if r.get("kind") == "ERR"]
    return {"ok": not faults and not errors and all(s["frames"] for s in steps), "port": port,
            "ballast_ohm": ballast, "max_stages": stages, "limit_ma": load_ma, "contract_ma": limit_ma,
            "firmware": caps["line"], "errors": errors[:3], "error_count": len(errors), "frames": len(frames),
            "t0_unix": round(t0_unix, 3), "stopped_early": stopped,
            "fault": faults[0] if faults else None, "last": frames[-1] if frames else None,
            "cleared_fault": cleared[0].get("fault") if cleared else None,
            "steps": steps, "other_lines": [r for r in tel if r.get("kind") != "TEL"][:5], "file": rel(f)}


def elf_flash_segments(elf: bytes) -> list[tuple[int, bytes]]:
    """(load address, bytes) of every PT_LOAD segment with file data in flash."""
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ToolError("not a little-endian ELF32 file")
    phoff, = struct.unpack_from("<I", elf, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", elf, 0x2A)
    segs = []
    for i in range(phnum):
        p_type, p_offset, _vaddr, p_paddr, p_filesz = struct.unpack_from("<IIIII", elf, phoff + i * phentsize)
        if p_type == 1 and p_filesz and FLASH_START <= p_paddr < FLASH_END:
            segs.append((p_paddr, elf[p_offset:p_offset + p_filesz]))
    if not segs:
        raise ToolError("no flash segments in the ELF")
    return sorted(segs)


def uf2_from_segments(segs: list[tuple[int, bytes]]) -> bytes:
    """256-byte UF2 blocks covering every segment (gaps inside a page are 0)."""
    pages: dict[int, bytearray] = {}
    for addr, data in segs:
        for i, b in enumerate(data):
            a = addr + i
            pages.setdefault(a & ~(PAGE - 1), bytearray(PAGE))[a & (PAGE - 1)] = b
    out = bytearray()
    order = sorted(pages)
    for n, base in enumerate(order):
        payload = bytes(pages[base]) + bytes(476 - PAGE)
        out += struct.pack("<8I", UF2_MAGIC0, UF2_MAGIC1, UF2_FLAG_FAMILY_ID, base, PAGE, n, len(order),
                           RP2040_FAMILY_ID) + payload + struct.pack("<I", UF2_MAGIC_END)
    return bytes(out)


def _rpi_rp2_mount(wait_s: float = 15.0) -> Path:
    """The RPI-RP2 drive's mount point, mounting it with udisksctl if needed."""
    deadline = time.monotonic() + wait_s
    tried = set()
    while time.monotonic() < deadline:
        r = run(["findmnt", "-rn", "-o", "TARGET", "-S", "LABEL=RPI-RP2"])
        if r.returncode == 0 and r.stdout.strip():
            return Path(r.stdout.split("\n")[0].strip().replace("\\x20", " "))
        r = run(["blkid", "-L", "RPI-RP2"])
        dev = r.stdout.strip()
        if dev and dev not in tried:
            tried.add(dev)
            run(["udisksctl", "mount", "-b", dev])
        time.sleep(0.3)
    raise ToolError("RPI-RP2 drive did not appear", hint="the QT Py did not enter BOOTSEL; check `bu load status`")


def _wait_console(cfg: dict, wait_s: float = 15.0) -> dict:
    deadline = time.monotonic() + wait_s
    last = None
    while time.monotonic() < deadline:
        try:
            return exchange(cfg, "version", timeout=1.0)
        except ToolError as e:
            last = e
            time.sleep(0.3)
    raise ToolError(f"{PRODUCT} console did not come back: {last}")


def flash(cfg: dict, power_stage: bool = False, build: bool = True, multi_phase: bool = False) -> dict:
    """``multi_phase`` (implies ``power_stage``) also switches phases 1+3 when a run allows stages > 1.

    ``[load].toolchain`` in bringup.toml / bringup.local.toml overrides the
    crate's rust-toolchain.toml pin (RUSTUP_TOOLCHAIN), e.g. "stable" on a
    machine without the pinned release.
    """
    steps = {}
    power_stage = power_stage or multi_phase
    if build:
        feature = "multi-phase" if multi_phase else "power-stage" if power_stage else None
        cmd = ["cargo", "build", "--release"] + (["--features", feature] if feature else [])
        toolchain = cfg.get("load", {}).get("toolchain")
        env = {"RUSTUP_TOOLCHAIN": toolchain} if toolchain else None
        r = run(cmd, cwd=FIRMWARE_DIR, timeout=1800, env=env)
        if r.returncode != 0:
            raise ToolError("cargo build failed", stderr_tail=tail(r.stderr))
        steps["build"] = " ".join(cmd) + (f" (RUSTUP_TOOLCHAIN={toolchain})" if toolchain else "")
    uf2 = uf2_from_segments(elf_flash_segments(ELF.read_bytes()))

    import serial
    already = run(["findmnt", "-rn", "-o", "TARGET", "-S", "LABEL=RPI-RP2"])
    if already.returncode == 0 and already.stdout.strip():
        steps["bootsel"] = "already in the bootloader (RPI-RP2 mounted)"
        return _write_uf2(cfg, uf2, steps, power_stage, multi_phase)
    if Path("/dev/disk/by-label/RPI-RP2").exists():
        # In the bootloader but not mounted, e.g. after an earlier flash failed past BOOTSEL.
        steps["bootsel"] = "already in the bootloader (RPI-RP2 present)"
        return _write_uf2(cfg, uf2, steps, power_stage, multi_phase)
    port = _port(cfg)
    try:
        boot = exchange(cfg, "bootsel", timeout=2.0)
        if boot["reply"].get("kind") != "OK":
            raise ToolError(f"load refused BOOTSEL: {boot['line']}",
                            hint="VBUS must be off and +OUT discharged (main.rs bootsel_allowed)")
        steps["bootsel"] = boot["line"]
    except ToolError as e:
        if "refused" in str(e):
            raise
        # pico-sdk port firmware: no console, but it honours the 1200-baud touch.
        with serial.Serial(port, 1200):
            time.sleep(0.2)
        steps["bootsel"] = "1200-baud touch"
    return _write_uf2(cfg, uf2, steps, power_stage, multi_phase)


def _write_uf2(cfg: dict, uf2: bytes, steps: dict, power_stage: bool, multi_phase: bool = False) -> dict:
    mount = _rpi_rp2_mount()
    target = mount / "firmware.uf2"
    with open(target, "wb") as f:
        f.write(uf2)
        f.flush()
    steps["uf2"] = f"{len(uf2) // 512} blocks -> {target}"
    v = _wait_console(cfg)
    return {"ok": True, "elf": rel(ELF), "power_stage": power_stage, "multi_phase": multi_phase, "steps": steps,
            "version": v["line"]}



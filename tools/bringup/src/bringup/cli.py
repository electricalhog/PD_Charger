"""`bu` - agent-facing bring-up CLI. Every command prints one JSON object.

Exit code 0 when the JSON has ok=true, 1 otherwise. Large outputs (captures,
logs, diffs, screenshots) are written under bringup_out/ and referenced by path.
"""

from __future__ import annotations

import argparse
import json
import platform
import re
import shutil
import sys
import traceback
from pathlib import Path

from . import build as build_mod
from . import battery, bench, cubemx, load, logic, pd, pd_trace, probe, profile, regulator, serialmon, sink, usercode
from .config import REPO_ROOT, ToolError, cubemx_exe, gdb_exe, load_config, paths, programmer_exe, rel, run
from .ioc import Ioc, diff_ioc


# ------------------------------------------------------------------ helpers

def _project_file(cfg: dict, f: str) -> Path:
    p = Path(f)
    for cand in (p, paths(cfg).project_dir / p, REPO_ROOT / p):
        if cand.exists():
            return cand.resolve()
    raise ToolError(f"file not found: {f} (paths may be relative to the project dir)")


def _read_body(args) -> str:
    if args.text is not None:
        return args.text
    if args.from_file:
        return Path(args.from_file).read_text()
    return sys.stdin.read()


# ------------------------------------------------------------------ ioc

def cmd_ioc(cfg, a):
    P = paths(cfg)
    ioc = Ioc(P.ioc)
    if a.op == "get":
        vals = {k: ioc.get(k) for k in a.keys}
        missing = [k for k, v in vals.items() if v is None]
        return {"ok": not missing, "values": vals, **({"missing": missing} if missing else {})}
    if a.op == "search":
        hits = ioc.search(a.pattern)
        return {"ok": True, "count": len(hits), "matches": dict(list(hits.items())[:a.limit]),
                "truncated": len(hits) > a.limit}
    if a.op == "ips":
        return {"ok": True, "ips": ioc.ips()}
    if a.op == "pins":
        pins = ioc.pins()
        if a.pin:
            pins = {k: v for k, v in pins.items() if k.upper().startswith(a.pin.upper())}
        return {"ok": True, "pins": pins}
    if a.op == "set":
        changes = []
        for kv in a.assignments:
            if "=" not in kv:
                raise ToolError(f"expected KEY=VALUE, got {kv!r}")
            k, v = kv.split("=", 1)
            changes.append(ioc.set(k.strip(), v))
        if not a.dry_run:
            ioc.save()
        return {"ok": True, "saved": not a.dry_run, "changes": changes,
                "next": "bu cubemx generate  (dry-run first), then --apply, then bu build"}
    if a.op == "delete":
        ch = [ioc.delete(k) for k in a.keys]
        if not a.dry_run:
            ioc.save()
        return {"ok": True, "saved": not a.dry_run, "changes": ch}
    if a.op == "diff":
        cp = run(["git", "show", f"{a.ref}:{rel(P.ioc)}"], cwd=REPO_ROOT, timeout=30)
        if cp.returncode:
            raise ToolError(f"git show failed: {cp.stderr.strip()}")
        import tempfile
        with tempfile.NamedTemporaryFile("w", suffix=".ioc", delete=False) as f:
            f.write(cp.stdout)
        try:
            d = diff_ioc(Ioc(Path(f.name)), ioc)
        finally:
            Path(f.name).unlink()
        return {"ok": True, "ref": a.ref, **d}


# ------------------------------------------------------------------ usercode

def cmd_usercode(cfg, a):
    if a.op == "scan":
        root = paths(cfg).project_dir
        files = {}
        for p in usercode.iter_files(root):
            rp = p.relative_to(root)
            if rp.parts[0] in ("Drivers", "Middlewares") and not a.all:
                continue
            text = p.read_text(errors="replace")
            if "USER CODE BEGIN" not in text:
                continue
            secs = usercode.parse(text, rp)
            non_empty = [s.id for s in secs if not s.empty]
            files[str(rp)] = {"sections": len(secs), "non_empty": non_empty}
        return {"ok": True, "project": rel(root), "files": files}
    path = _project_file(cfg, a.file)
    if a.op == "list":
        secs = usercode.list_sections(path)
        return {"ok": True, "file": rel(path), "sections": [
            {"id": s.id, "begin_line": s.begin_line, "end_line": s.end_line, "lines": s.body.count("\n"),
             "empty": s.empty} for s in secs]}
    if a.op == "get":
        s = usercode.get_section(path, a.id)
        return {"ok": True, "file": rel(path), "id": s.id, "begin_line": s.begin_line, "end_line": s.end_line,
                "body": s.body}
    if a.op == "set":
        r = usercode.set_section(path, a.id, _read_body(a))
        r["file"] = rel(path)
        return {"ok": True, **r}


# ------------------------------------------------------------------ doctor

def cmd_doctor(cfg, a):
    P = paths(cfg)
    checks = {}

    def check(name, fn):
        try:
            checks[name] = {"ok": True, **fn()}
        except ToolError as e:
            checks[name] = {"ok": False, "error": str(e), **e.details}
        except Exception as e:  # noqa: BLE001 - doctor must never crash
            checks[name] = {"ok": False, "error": f"{type(e).__name__}: {e}"}

    def exe(path, ver_args=None):
        if not path:
            raise ToolError("not found")
        out = {"path": path}
        if ver_args:
            cp = run([path, *ver_args], timeout=30)
            out["version"] = (cp.stdout or cp.stderr).strip().splitlines()[0] if (cp.stdout or cp.stderr).strip() else None
        return out

    check("project", lambda: {"dir": rel(P.project_dir), "ioc": rel(P.ioc), "build_system": P.build_system,
                              "elf": rel(P.elf), "elf_exists": P.elf.exists(),
                              "keep_user_code": Ioc(P.ioc).get("ProjectManager.KeepUserCode")})
    host = host_info()
    backend = cfg.get("probe", {}).get("backend", "cubeprog")
    check("host", lambda: {**host, "probe_backend": backend})

    def x86_tool(path, name, used=True):
        # STM32CubeMX and STM32_Programmer_CLI ship for x86-64 only. On an ARM bench host
        # (Raspberry Pi) their absence is expected: say so instead of failing the doctor.
        if path:
            return exe(path)
        if not used:
            return {"skipped": f"{name} not used: [probe] backend = \"{backend}\""}
        if not host["x86_64"]:
            return {"skipped": f"{name} is x86-64 only; not available on {host['machine']}"}
        raise ToolError("not found")

    def _cubemx():
        r = x86_tool(cubemx_exe(cfg), "STM32CubeMX")
        if "skipped" in r:
            r["hint"] = "regenerate from the .ioc on an x86 machine and commit; this host builds and flashes"
        return r
    check("cubemx", _cubemx)
    check("arm_gcc", lambda: exe(shutil.which("arm-none-eabi-gcc"), ["--version"]))
    check("cmake", lambda: exe(shutil.which("cmake"), ["--version"]))
    check("ninja", lambda: exe(shutil.which("ninja"), ["--version"]))
    check("gdb", lambda: exe(gdb_exe()))

    def _programmer():
        r = x86_tool(programmer_exe(cfg), "STM32_Programmer_CLI", used=backend == "cubeprog")
        if backend == "cubeprog" and "skipped" in r:
            raise ToolError(r["skipped"], hint='set [probe] backend = "openocd" in bringup.local.toml')
        return r
    check("stm32_programmer", _programmer)

    def _openocd():
        path = shutil.which(cfg.get("probe", {}).get("openocd") or "openocd")
        if not path and backend != "openocd":
            return {"skipped": "openocd not used: [probe] backend = \"cubeprog\""}
        r = exe(path, ["--version"])
        if (m := re.search(r"(\d+)\.(\d+)", r.get("version") or "")) and (int(m[1]), int(m[2])) < (0, 12):
            raise ToolError(f"openocd {m[0]} is too old: 'adapter serial' (two ST-LINKs) needs 0.12", **r)
        return r
    check("openocd", _openocd)
    if host.get("raspberry_pi"):
        check("pi_power", pi_power)

    def _rust():
        # bench/ firmware: the G431 sink (thumbv7em) and the QT Py load (thumbv6m).
        cargo = shutil.which("cargo")
        if not cargo:
            raise ToolError("cargo not found: install Rust from https://rustup.rs (needed for bench/ firmware)")
        need = ["thumbv7em-none-eabihf", "thumbv6m-none-eabi"]
        have = run(["rustup", "target", "list", "--installed"], timeout=30).stdout.split() \
            if shutil.which("rustup") else []
        flashers = {t: bool(shutil.which(t)) for t in ("probe-rs", "elf2uf2-rs", "picotool")}
        missing = [t for t in need if t not in have]
        if missing:
            raise ToolError(f"rustup target add {' '.join(missing)}", missing=missing, flash_tools=flashers)
        return {**exe(cargo, ["--version"]), "targets": need, "flash_tools": flashers}
    check("rust", _rust)
    if not a.offline:
        def _probes():
            r = probe.list_probes(cfg)
            if not r["count"]:
                raise ToolError("no ST-LINK detected (board unplugged, or needs udev rules)")
            return r
        check("stlink_probes", _probes)
        check("serial_ports", serialmon.list_ports)
        check("bench_devices", lambda: bench.devices(cfg))
        check("sigrok", lambda: logic.scan(cfg))

        def _scope():
            from .scope import Scope
            with Scope(cfg) as s:
                return s.idn()
        check("scope", _scope)
    return {"ok": all(c["ok"] for c in checks.values()), "checks": checks}


def host_info() -> dict:
    """What this machine is: architecture, RAM and swap, and whether it is a Raspberry Pi."""
    machine = platform.machine()
    info = {"machine": machine, "system": platform.system(), "python": platform.python_version(),
            "x86_64": machine.lower() in ("x86_64", "amd64")}
    try:
        model = Path("/proc/device-tree/model").read_text(errors="replace").strip("\0 \n")
        info["model"] = model
        info["raspberry_pi"] = model.startswith("Raspberry Pi")
    except OSError:
        info["raspberry_pi"] = False
    try:
        mem = dict(line.split(":", 1) for line in Path("/proc/meminfo").read_text().splitlines() if ":" in line)
        info["mem_total_mb"] = int(mem["MemTotal"].split()[0]) // 1024
        info["swap_total_mb"] = int(mem["SwapTotal"].split()[0]) // 1024
    except (OSError, KeyError, ValueError):
        pass
    return info


# vcgencmd get_throttled bits (Raspberry Pi firmware): low half = now, high half = since boot.
_THROTTLE_BITS = {0: "under_voltage", 1: "arm_freq_capped", 2: "throttled", 3: "soft_temp_limit"}


def pi_power() -> dict:
    """Raspberry Pi supply health. Under-voltage on a bench Pi usually means the USB loads
    (two Nucleos, QT Py, Twonkie) are on the Pi's own ports instead of a powered hub."""
    vc = shutil.which("vcgencmd")
    if not vc:
        return {"skipped": "vcgencmd not found"}
    cp = run([vc, "get_throttled"], timeout=10)
    m = re.search(r"throttled=(0x[0-9a-fA-F]+)", cp.stdout)
    if not m:
        raise ToolError("could not read vcgencmd get_throttled", output=cp.stdout + cp.stderr)
    v = int(m[1], 16)
    now = [n for b, n in _THROTTLE_BITS.items() if v >> b & 1]
    since_boot = [n for b, n in _THROTTLE_BITS.items() if v >> (b + 16) & 1]
    r = {"throttled": m[1], "now": now, "since_boot": since_boot}
    if "under_voltage" in now:
        raise ToolError("Pi is under-voltage now: move the boards to a powered USB hub / use a 2.5 A supply", **r)
    if "under_voltage" in since_boot:
        r["warning"] = "under-voltage occurred since boot"
    return r


# ------------------------------------------------------------------ scope

def _thresholds(specs: list[str] | None) -> dict:
    """['1.65'] -> {'*': 1.65}; ['CH2=1.2'] -> {'CH2': 1.2}; resolved per channel by analysis."""
    out: dict = {}
    for sp in specs or []:
        if "=" in sp:
            ch, v = sp.split("=", 1)
            out[ch.strip().upper()] = float(v)
        else:
            out["*"] = float(sp)
    return out


def cmd_scope(cfg, a):
    if a.op == "analyze":
        from . import analysis
        return analysis.analyze(a.file, _thresholds(a.threshold), a.delay)
    from .scope import Scope
    with Scope(cfg) as s:
        op = a.op
        if op == "idn":
            return {"ok": True, **s.idn()}
        if op == "state":
            return {"ok": True, **s.state()}
        if op in ("run", "stop", "single", "force", "autoscale", "clear", "reset"):
            return s.action(op)
        if op == "chan":
            disp = True if a.on else False if a.off else None
            return s.channel(a.n, disp, a.scale, a.offset, a.coupling, a.probe, a.bwl, a.invert)
        if op == "timebase":
            return s.timebase(a.scale, a.offset)
        if op == "trigger":
            return s.trigger(a.source, a.slope, a.level, a.sweep, a.coupling, a.holdoff)
        if op == "acquire":
            return s.acquire(a.mdepth, a.type, a.averages)
        if op == "measure":
            return s.measure(a.sources, a.items.split(",") if a.items else None)
        if op == "delay":
            return s.measure_between(a.item, a.a, a.b)
        if op == "wait":
            return s.wait_trigger(a.timeout, arm=not a.no_arm)
        if op == "capture":
            return s.capture(a.sources, "raw" if a.raw else "normal", a.points, _thresholds(a.threshold), a.delay)
        if op == "screenshot":
            return s.screenshot()
        if op == "scpi":
            return s.raw(a.command)


# ------------------------------------------------------------------ parser

def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="bu", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("schema", help="machine-readable catalogue of all commands/args (for MCP tool generation)")
    d = sub.add_parser("doctor", help="check toolchain, probe, scope, analyzer")
    d.add_argument("--offline", action="store_true", help="skip hardware checks")

    # ioc
    io = sub.add_parser("ioc", help="read/edit the CubeMX .ioc").add_subparsers(dest="op", required=True)
    g = io.add_parser("get"); g.add_argument("keys", nargs="+")
    g = io.add_parser("search", help="regex over keys and values"); g.add_argument("pattern"); g.add_argument("--limit", type=int, default=200)
    io.add_parser("ips", help="enabled peripherals/middleware")
    g = io.add_parser("pins"); g.add_argument("pin", nargs="?", help="prefix filter, e.g. PA or PB14")
    g = io.add_parser("set", help="KEY=VALUE ... (keeps IPParameters/GPIOParameters in sync)")
    g.add_argument("assignments", nargs="+"); g.add_argument("--dry-run", action="store_true")
    g = io.add_parser("delete"); g.add_argument("keys", nargs="+"); g.add_argument("--dry-run", action="store_true")
    g = io.add_parser("diff", help="semantic diff vs a git ref"); g.add_argument("--ref", default="HEAD")

    # usercode
    uc = sub.add_parser("usercode", help="USER CODE sections").add_subparsers(dest="op", required=True)
    g = uc.add_parser("scan", help="all files with user sections"); g.add_argument("--all", action="store_true", help="include Drivers/Middlewares")
    g = uc.add_parser("list"); g.add_argument("file")
    g = uc.add_parser("get"); g.add_argument("file"); g.add_argument("id")
    g = uc.add_parser("set", help="replace a section body (from --text, --from FILE, or stdin)")
    g.add_argument("file"); g.add_argument("id"); g.add_argument("--text"); g.add_argument("--from", dest="from_file")

    # cubemx
    cx = sub.add_parser("cubemx", help="headless CubeMX").add_subparsers(dest="op", required=True)
    g = cx.add_parser("generate", help="generate code (dry-run unless --apply)")
    g.add_argument("--apply", action="store_true", help="copy generated files into the project")
    g.add_argument("--force", action="store_true", help="apply even if USER CODE would be lost")
    g.add_argument("--diff-lines", type=int, default=200)
    g.add_argument("--only", action="append", metavar="GLOB",
                   help="with --apply: only copy generated files matching this project-relative glob (repeatable)")
    g = cx.add_parser("script", help="run raw CubeMX script commands"); g.add_argument("commands", nargs="+")

    # build
    b = sub.add_parser("build", help="compile firmware")
    b.add_argument("--clean", action="store_true"); b.add_argument("--reconfigure", action="store_true")
    b.add_argument("-j", "--jobs", type=int, default=0)

    # probe / flash / memory
    pr = sub.add_parser("probe", help="ST-LINK").add_subparsers(dest="op", required=True)
    pr.add_parser("list")
    g = pr.add_parser("reset"); g.add_argument("--hard", action="store_true")
    f = sub.add_parser("flash", help="program the target (default: built ELF)")
    f.add_argument("--elf"); f.add_argument("--no-verify", action="store_true"); f.add_argument("--no-reset", action="store_true")
    s = sub.add_parser("sym", help="list ELF symbols (addr,size)"); s.add_argument("pattern", nargs="?", default="")
    s = sub.add_parser("layout", help="type layout with offsets (gdb ptype /o)"); s.add_argument("expr")
    m = sub.add_parser("mem", help="live memory by symbol/address").add_subparsers(dest="op", required=True)
    g = m.add_parser("read"); g.add_argument("target", help="symbol, symbol+off, or 0xADDR")
    g.add_argument("--type", default="u32"); g.add_argument("--count", type=int); g.add_argument("--size", type=int)
    g.add_argument("--save", action="store_true")
    g = m.add_parser("write"); g.add_argument("target"); g.add_argument("value"); g.add_argument("--type", default="u32")

    g = sub.add_parser("profile", help="statistical CPU profile over SWD (DWT PC sampling): time per ISR/task and function")
    g.add_argument("--samples", type=int, default=1000); g.add_argument("--top", type=int, default=25)
    g.add_argument("--lines", type=int, default=0, help="also the N hottest PCs with source lines (addr2line)")

    # USB-PD source
    pp = sub.add_parser("pd", help="USB-PD source: offered PDOs, contract, EPR mode, event log").add_subparsers(dest="op", required=True)
    pp.add_parser("status", help="decode the firmware's pd_status block over SWD (core keeps running)")
    g = pp.add_parser("trace", help="capture + decode the UCPD tracer on the VCP (921600 8N1); not while CubeMonitor-UCPD holds the port")
    g.add_argument("--seconds", type=float, default=5.0); g.add_argument("--port", help="the G474's VCP (auto may pick the sink's)")
    g.add_argument("--file", help="decode a saved capture instead of capturing")
    g.add_argument("--show", type=int, default=200, help="decoded lines returned (all go to the .log)")

    # bench buck load (bench/buck-load-qtpy), its own USB console
    lo = sub.add_parser("load", help="QT Py buck load over its USB console: status, pins, bootsel, flash").add_subparsers(dest="op", required=True)
    lo.add_parser("status", help="state, taps, current, raw ADC counts, I2C link counters")
    lo.add_parser("pins", help="link pins (GPIO22/23) idle level and edges over 50 ms")
    lo.add_parser("sniff", help="software I2C decode of the link pins (30 ms): addresses seen and ACK/NACK")
    lo.add_parser("i2c", help="I2C1 target register snapshot and link-pin function select")
    lo.add_parser("edges", help="transition record (96 ns samples) from one START")
    lo.add_parser("sartest", help="bench test: answer the TCPP02's address 0x34 for 120 ms, report bytes received")
    lo.add_parser("sarscan", help="bench test: step the I2C1 target address 0x08..0x77 (~5 s), list where it flags itself addressed")
    lo.add_parser("drivetest", help="bench test: drive SDA/SCL low ~3 us in an idle gap and read the pads back (dead output driver?)")
    lo.add_parser("padtest", help="control for drivetest: read back driven pins, toggle the unpopulated GPIO24/25")
    lo.add_parser("i2cpoll", help="busy-poll I2C1 raw interrupts/status for 100 ms (bypasses the driver)")
    lo.add_parser("glitch", help="50 ms of link transitions: START/STOP vs glitch (SDA edge with SCL high, < 4 us before SCL falls)")
    lo.add_parser("bootsel", help="reboot into the RP2040 bootloader (refused unless VBUS off and +OUT discharged)")
    g = lo.add_parser("run", help="hold a power target: cmd at 20 Hz, TEL collected, disarmed at the end")
    g.add_argument("--p", required=True, dest="p_mw",
                   help="output power target [mW]; a comma list steps through them without disarming")
    g.add_argument("--seconds", type=float, default=5.0, help="per step")
    g.add_argument("--limit-ma", type=int, default=500, help="input current limit, the PD contract [mA]")
    g.add_argument("--contract-mv", type=int, default=0)
    g.add_argument("--vin-min-mv", type=int, default=0, help="fault if VIN stays below this [mV]")
    g.add_argument("--clear", action="store_true", help="clear a latched fault first")
    g.add_argument("--ballast", type=int, default=10, choices=(10, 1),
                   help="resistor on the buck output [ohm]: 10 (10 W) or 1 (100 W); sets the firmware's limits")
    g.add_argument("--stages", type=int, default=1, choices=(1, 2, 3),
                   help="most phase stages: 1 = phase 2 (4.5 A), 2 = phases 1+3 (9 A), 3 = all; >1 needs --multi-phase firmware")
    g.add_argument("--parallel-ohm", type=float, default=0.0,
                   help="fixed resistor on VBUS beside the load (25.3 on the bench): its V/R comes off --limit-ma")
    g.add_argument("--at-source", action="store_true",
                   help="--p is the charger's output power; the load converts it through its efficiency curve (0.4.0+)")
    g = lo.add_parser("flash", help="build, BOOTSEL, write the UF2, wait for the console")
    g.add_argument("--power-stage", action="store_true", help="build with the gate drivers live (phase 2)")
    g.add_argument("--multi-phase", action="store_true",
                   help="also switch phases 1+3 when a run allows --stages > 1 (implies --power-stage)")
    g.add_argument("--no-build", action="store_true", help="flash the existing ELF")

    # bench USB-PD sink (bench/pd-sink-g431)
    g = sub.add_parser("sink", help="send one command to the NUCLEO-G431RB PD sink over its VCP "
                                    "(status, caps, req MV [MA], pps MV [MA], epr W, eprexit, getcaps, version)")
    g.add_argument("words", nargs="+", help="the sink command, e.g. `req 9000 400`")
    g.add_argument("--timeout", type=float, default=2.0)
    g.add_argument("--until", default=None, help="after the reply, wait for this EVT (e.g. contract)")
    g.add_argument("--wait", type=float, default=0.0, help="collect events for S more seconds after the reply")

    # three-board bench: G474 source, G431 sink, QT Py load
    bb = sub.add_parser("bench", help="source + sink + load together").add_subparsers(dest="op", required=True)
    g = bb.add_parser("status", help="snapshot: sink STATUS, load telemetry, source regulator + pd_status, readiness")
    g.add_argument("--no-swd", action="store_true", help="skip the G474 (SWD) part")
    g = bb.add_parser("sweep", help="per voltage: req (until contract), then step load power targets; CSV per point; "
                                    "stops at the first fault and always ends with load off")
    g.add_argument("--mv", required=True, help="contract voltages, e.g. 5000,9000")
    g.add_argument("--mw", required=True, help="load power targets, e.g. 500,1000,2000")
    g.add_argument("--ma", type=int, default=500, help="requested operating current [mA]")
    g.add_argument("--dwell", type=float, default=2.0, help="seconds per point before sampling")
    g.add_argument("--epr", type=int, default=None, metavar="W", help="enter EPR mode first with this PDP")
    g.add_argument("--no-swd", action="store_true", help="skip the G474 (SWD) samples")
    g.add_argument("--allow-no-power-stage", action="store_true",
                   help="run the sequence with a telemetry-only load (link + renegotiation test, no power)")

    # regulator / input protection
    rg = sub.add_parser("regulator", help="state, ADM1270 input protection, fault recovery").add_subparsers(dest="op", required=True)
    rg.add_parser("status", help="state, fault source, protection lines, HRTIM fault/output state, diagnosis")
    g = rg.add_parser("clear-fault", help="firmware re-arms the ADM1270 (cool-down + ENABLE toggle), verifies VS, releases FAULT")
    g.add_argument("--timeout", type=float, default=3.0)
    g.add_argument("--force", action="store_true", help="retry even though the last attempt hit a repeat over-current")
    g = rg.add_parser("stop", help="controlled stop: outputs off, input/output path off"); g.add_argument("--timeout", type=float, default=3.0)
    g = rg.add_parser("bench-pwm", help="open-loop gate-signal test (IDLE, input path off): TA1/TA2/TB1/TB2 at PER/CMP2/CMP3 + dead-time")
    g.add_argument("action", choices=["on", "off"]); g.add_argument("--timeout", type=float, default=3.0)
    g = rg.add_parser("bench-ccm-pwm", help="buck forced-CCM gate program at a fixed on-time (IDLE, input path off); "
                                            "stop with 'bench-pwm off'")
    g.add_argument("--t-on-ns", type=int, required=True, help="Q1 on-time, ns (clamped to the CCM window)")
    g.add_argument("--fsw", type=int, default=400, choices=[200, 400], help="switching frequency, kHz")
    g.add_argument("--timeout", type=float, default=3.0)
    g = rg.add_parser("set-voltage", help="new target (mV) while running or idle; the firmware slews to it")
    g.add_argument("mv", type=int); g.add_argument("--timeout", type=float, default=3.0)
    g = rg.add_parser("sweep", help="set-voltage through MV,MV,...; per point: control telemetry, debug_log stats, "
                                    "optional scope VAVG/VPP; stops at the first fault")
    g.add_argument("targets", help="comma list of mV, e.g. 24000,20000,12000")
    g.add_argument("--dwell", type=float, default=1.0, help="seconds after the slew before sampling")
    g.add_argument("--scope", metavar="CHn", help="also measure VAVG/VPP on this channel")
    g = rg.add_parser("snapshot", help="freeze the VD_MON ring and mark the moment on SW2 (100 us without pulses)")
    g.add_argument("--timeout", type=float, default=3.0)
    g = rg.add_parser("start", help="set the target (mV) and start from IDLE (after stop or clear-fault)")
    g.add_argument("mv", type=int); g.add_argument("--timeout", type=float, default=5.0)
    g = rg.add_parser("trace-arm", help="arm the 20 kHz regulator trace (V_out, I_cmd, its ceiling, on-time, flags); "
                                        "it freezes POST samples after the trigger")
    g.add_argument("--trigger", choices=["now", "switch", "ceiling", "error", "ccm", "mode", "after", "sweep"], default="now",
                   help="now; switch (a switch-pulse opens the output switch); ceiling (on-time at its window limit); "
                        "error (|setpoint - V_out| above --threshold-mv); ccm (the first forced-CCM cycle); "
                        "after (--threshold-mv is a delay in ms from the start); sweep (a turnaround of the "
                        "bench sweep, regulator_sweep_*)")
    g.add_argument("--post", type=int, default=1536, help="samples after the trigger, 50 us each (max 2047)")
    g.add_argument("--threshold-mv", type=int, default=0)
    g.add_argument("--timeout", type=float, default=3.0)
    g = rg.add_parser("switch-pulse", help="open the output switch for MS (0.001-50, timed by TIM4 to 1 us) at the "
                                           "present contract, then reconnect it: a load drop then a connect")
    g.add_argument("ms", type=float); g.add_argument("--timeout", type=float, default=3.0)
    rg.add_parser("trace", help="read the regulator trace (oldest first) into a CSV, with a summary")

    # battery load (cmake --preset Battery: the no-USB build)
    ba = sub.add_parser("battery", help="battery-load build: a LiPo on VBUS as a power sink").add_subparsers(
        dest="op", required=True)
    ba.add_parser("status", help="ceiling, pack reading, keepalive, current limit, regulator state")
    g = ba.add_parser("run", help="set the current, START at the ceiling (reads the pack first), keep alive and log "
                                  "for SECONDS, then stop; Ctrl-C or SIGTERM stops early")
    gc = g.add_mutually_exclusive_group(required=True)
    gc.add_argument("--ceiling-mv", type=int, help="highest V_out; below the pack's full voltage")
    gc.add_argument("--above-pack-mv", type=int,
                    help="ceiling = the pack (read by a START at 5 V, which refuses) + this; at most 1500")
    g.add_argument("--ilim-ma", type=int, required=True, help="current into the pack (regulator_ccm_ilim_ma)")
    g.add_argument("--seconds", type=float, required=True)
    g.add_argument("--interval", type=float, default=0.2, help="sample and keepalive period, s (timeout 2 s)")
    g.add_argument("--watch", action="append", metavar="SYM[:TYPE]",
                   help="also log this symbol each sample (u8 u16 u32 i8 i16 i32 f32); repeatable")

    # scope
    sc = sub.add_parser("scope", help="Rigol DS1054Z").add_subparsers(dest="op", required=True)
    for n in ("idn", "state", "run", "stop", "single", "force", "autoscale", "clear", "reset", "screenshot"):
        sc.add_parser(n)
    g = sc.add_parser("chan"); g.add_argument("n", type=int, choices=[1, 2, 3, 4])
    g.add_argument("--on", action="store_true"); g.add_argument("--off", action="store_true")
    g.add_argument("--scale", type=float, help="V/div"); g.add_argument("--offset", type=float, help="V")
    g.add_argument("--coupling", choices=["DC", "AC", "GND", "dc", "ac", "gnd"]); g.add_argument("--probe", type=float)
    g.add_argument("--bwl", choices=["20M", "OFF", "20m", "off"]); g.add_argument("--invert", type=lambda x: x.lower() in ("1", "on", "true"))
    g = sc.add_parser("timebase"); g.add_argument("--scale", type=float, help="s/div"); g.add_argument("--offset", type=float)
    g = sc.add_parser("trigger"); g.add_argument("--source"); g.add_argument("--slope", choices=["POS", "NEG", "RFAL", "pos", "neg", "rfal"])
    g.add_argument("--level", type=float); g.add_argument("--sweep", choices=["AUTO", "NORM", "SING", "auto", "norm", "sing"])
    g.add_argument("--coupling"); g.add_argument("--holdoff", type=float)
    g = sc.add_parser("acquire"); g.add_argument("--mdepth", help="AUTO,12k,120k,1.2M,12M,24M (per enabled ch count)")
    g.add_argument("--type", choices=["NORM", "AVER", "PEAK", "HRES", "norm", "aver", "peak", "hres"]); g.add_argument("--averages", type=int)
    g = sc.add_parser("measure"); g.add_argument("sources", nargs="+"); g.add_argument("--items", help="comma list, e.g. VPP,FREQuency,PDUTy")
    g = sc.add_parser("delay", help="two-source timing: RDELay/FDELay/RPHase/FPHase"); g.add_argument("item"); g.add_argument("a"); g.add_argument("b")
    g = sc.add_parser("wait", help="arm single and wait for trigger"); g.add_argument("--timeout", type=float, default=10); g.add_argument("--no-arm", action="store_true")
    g = sc.add_parser("capture", help="download waveform(s) to CSV + summary"); g.add_argument("sources", nargs="+")
    g.add_argument("--raw", action="store_true", help="full memory depth (stops scope)"); g.add_argument("--points", type=int)
    g.add_argument("--threshold", action="append", metavar="[CHn=]V",
                   help="edge threshold in volts, global or per channel (default: midpoint of low/high levels)")
    g.add_argument("--delay", action="append", metavar="CHa:edge,CHb:edge",
                   help="edge-to-edge delay stats over all periods, e.g. CH2:fall,CH3:rise (repeatable)")
    g = sc.add_parser("analyze", help="re-analyse a saved capture CSV offline (no scope needed)")
    g.add_argument("file")
    g.add_argument("--threshold", action="append", metavar="[CHn=]V")
    g.add_argument("--delay", action="append", metavar="CHa:edge,CHb:edge")
    g = sc.add_parser("scpi", help="raw SCPI; queries end with ?"); g.add_argument("command")

    # logic analyzer
    la = sub.add_parser("la", help="logic analyzer via sigrok-cli").add_subparsers(dest="op", required=True)
    la.add_parser("scan"); la.add_parser("decoders")
    g = la.add_parser("capture"); g.add_argument("--channels", required=True, help="e.g. D0=HI,D1=LO")
    g.add_argument("--samplerate", default="4m"); g.add_argument("--samples", type=int); g.add_argument("--time-ms", type=int)
    g.add_argument("--trigger", help="e.g. HI=r"); g.add_argument("--driver"); g.add_argument("--config", action="append")
    g.add_argument("-P", "--decoder", action="append", help="e.g. i2c:scl=D2:sda=D3 (repeatable, stacks)")
    g.add_argument("-A", "--annotations")
    g = la.add_parser("decode"); g.add_argument("file"); g.add_argument("-P", "--decoder", action="append", required=True)
    g.add_argument("-A", "--annotations")
    g = la.add_parser("edges", help="per-channel stats of an existing .sr"); g.add_argument("file")

    # serial
    se = sub.add_parser("serial", help="VCP / UART capture").add_subparsers(dest="op", required=True)
    g = se.add_parser("list"); g.add_argument("--all", action="store_true", help="include non-USB ports")
    g = se.add_parser("capture"); g.add_argument("--seconds", type=float, default=3); g.add_argument("--port"); g.add_argument("--baud", type=int)
    g.add_argument("--hex", action="store_true"); g.add_argument("--until"); g.add_argument("--send")
    g.add_argument("--bytesize", type=int, default=8); g.add_argument("--parity", default="N")
    return p


# Side-effect class per command, for MCP tool annotations / confirmation policy.
#   read      : reads files/hardware state only
#   write     : modifies files in the repo (sources, .ioc) - reversible with git
#   actuate   : changes live hardware state (flash, reset, memory, gate outputs, scope settings)
EFFECTS = {
    "doctor": "read", "schema": "read",
    "ioc get": "read", "ioc search": "read", "ioc ips": "read", "ioc pins": "read", "ioc diff": "read",
    "ioc set": "write", "ioc delete": "write",
    "usercode scan": "read", "usercode list": "read", "usercode get": "read", "usercode set": "write",
    "cubemx generate": "write", "cubemx script": "write", "build": "write",
    "probe list": "read", "probe reset": "actuate", "flash": "actuate",
    "sym": "read", "layout": "read", "mem read": "read", "mem write": "actuate",
    "profile": "read", "pd status": "read", "pd trace": "read", "sink": "actuate", "load status": "read", "load pins": "read", "load sniff": "read", "load i2c": "read", "load edges": "read", "load glitch": "read", "load i2cpoll": "read", "load sartest": "actuate", "load sarscan": "actuate", "load drivetest": "actuate", "load padtest": "actuate", "load bootsel": "actuate", "load flash": "actuate", "load run": "actuate", "bench status": "read", "bench sweep": "actuate", "regulator status": "read", "regulator clear-fault": "actuate", "regulator stop": "actuate",
    "regulator bench-pwm": "actuate", "regulator bench-ccm-pwm": "actuate", "regulator set-voltage": "actuate", "regulator sweep": "actuate", "regulator snapshot": "actuate", "regulator start": "actuate", "regulator trace-arm": "actuate", "regulator switch-pulse": "actuate", "regulator trace": "read",
    "battery status": "read", "battery run": "actuate",
    "scope analyze": "read", "scope idn": "read", "scope state": "read", "scope measure": "read",
    "scope delay": "read", "scope screenshot": "read", "scope capture": "actuate",
    "la scan": "read", "la decoders": "read", "la decode": "read", "la edges": "read", "la capture": "read",
    "serial list": "read", "serial capture": "read",
}


def _schema(parser: argparse.ArgumentParser) -> dict:
    """Machine-readable command catalogue (for generating MCP tool definitions)."""
    def args_of(p):
        out = []
        for act in p._actions:
            if isinstance(act, (argparse._HelpAction, argparse._SubParsersAction)):
                continue
            kind = ("flag" if isinstance(act, (argparse._StoreTrueAction, argparse._StoreFalseAction))
                    else "list" if isinstance(act, argparse._AppendAction) or act.nargs in ("+", "*") else "value")
            out.append({
                "name": act.dest, "flags": act.option_strings or None, "positional": not act.option_strings,
                "required": bool(act.required) if act.option_strings else act.nargs not in ("?", "*"),
                "kind": kind, "type": getattr(act.type, "__name__", None) if act.type else "str",
                "choices": list(act.choices) if act.choices else None,
                "default": act.default if act.default not in (None, False, argparse.SUPPRESS) else None,
                "help": act.help,
            })
        return out

    cmds = []

    def walk(p, prefix):
        subs = [a for a in p._actions if isinstance(a, argparse._SubParsersAction)]
        if not subs:
            name = " ".join(prefix)
            cmds.append({"command": name, "argv_prefix": prefix, "effect": EFFECTS.get(name, "actuate"),
                         "help": p.description or None, "args": args_of(p)})
            return
        helps = {ca.dest: ca.help for ca in subs[0]._choices_actions}
        for n, sp in subs[0].choices.items():
            sp.description = sp.description or helps.get(n)
            walk(sp, [*prefix, n])

    walk(parser, [])
    return {"ok": True, "invoke": "tools/bringup/bu <argv_prefix...> <args...>  (prints one JSON object; exit 1 if ok=false)",
            "effects": {"read": "no state change", "write": "modifies repo files (git-reversible)",
                        "actuate": "changes live hardware/instrument state"},
            "commands": cmds}


def dispatch(cfg: dict, a) -> dict:
    c = a.cmd
    if c == "schema":
        return _schema(build_parser())
    if c == "doctor":
        return cmd_doctor(cfg, a)
    if c == "ioc":
        return cmd_ioc(cfg, a)
    if c == "usercode":
        return cmd_usercode(cfg, a)
    if c == "cubemx":
        if a.op == "generate":
            return cubemx.generate(cfg, apply=a.apply, force=a.force, diff_lines=a.diff_lines, only=a.only)
        return cubemx.run_script(cfg, a.commands)
    if c == "build":
        return build_mod.build(cfg, clean=a.clean, reconfigure=a.reconfigure, jobs=a.jobs)
    if c == "probe":
        return probe.list_probes(cfg) if a.op == "list" else probe.reset(cfg, a.hard)
    if c == "flash":
        return probe.flash(cfg, a.elf, verify=not a.no_verify, reset=not a.no_reset)
    if c == "sym":
        syms = probe.symbols(cfg, a.pattern)
        return {"ok": True, "count": len(syms),
                "symbols": {k: {"addr": f"{v[0]:#010x}", "size": v[1]} for k, v in list(syms.items())[:300]}}
    if c == "layout":
        return probe.layout(cfg, a.expr)
    if c == "mem":
        if a.op == "read":
            return probe.mem_read(cfg, a.target, a.size, a.type, a.count, a.save)
        return probe.mem_write(cfg, a.target, a.value, a.type)
    if c == "profile":
        return profile.profile(cfg, a.samples, a.top, a.lines)
    if c == "pd":
        if a.op == "trace":
            return pd_trace.trace(cfg, a.seconds, a.port, a.file, a.show)
        return pd.status(cfg)
    if c == "load":
        if a.op == "flash":
            return load.flash(cfg, a.power_stage, not a.no_build, a.multi_phase)
        if a.op == "run":
            return load.run_load(cfg, [int(x) for x in a.p_mw.split(",")], a.seconds, a.limit_ma,
                                 a.contract_mv, a.vin_min_mv, a.clear, ballast=a.ballast, stages=a.stages,
                                 parallel_ohm=a.parallel_ohm, at_source=a.at_source)
        return load.exchange(cfg, a.op, timeout=10.0 if a.op == "sarscan" else 2.0)
    if c == "sink":
        return sink.exchange(cfg, " ".join(a.words), a.timeout, a.until, a.wait)
    if c == "bench":
        if a.op == "status":
            return bench.status(cfg, swd=not a.no_swd)
        return bench.sweep(cfg, [int(x) for x in a.mv.split(",")], [int(x) for x in a.mw.split(",")],
                           a.ma, a.dwell, swd=not a.no_swd, epr_w=a.epr,
                           allow_no_power_stage=a.allow_no_power_stage)
    if c == "regulator":
        if a.op == "status":
            return regulator.status(cfg)
        if a.op == "sweep":
            return regulator.sweep(cfg, [int(x) for x in a.targets.split(",")], a.dwell, scope_source=a.scope)
        if a.op == "trace":
            return regulator.trace_read(cfg)
        if a.op == "trace-arm":
            return regulator.command(cfg, "trace-arm", a.timeout,
                                     arg=regulator.trace_arg(a.trigger, a.post, a.threshold_mv))
        if a.op == "switch-pulse":
            return regulator.command(cfg, "switch-pulse", a.timeout, arg=regulator.pulse_us(a.ms))
        if a.op == "bench-ccm-pwm":
            return regulator.command(cfg, "bench-ccm-pwm", a.timeout, arg=regulator.ccm_pwm_arg(a.t_on_ns, a.fsw))
        name = f"bench-pwm-{a.action}" if a.op == "bench-pwm" else a.op
        return regulator.command(cfg, name, a.timeout, getattr(a, "force", False), getattr(a, "mv", None))
    if c == "battery":
        if a.op == "run":
            return battery.run(cfg, a.ceiling_mv, a.ilim_ma, a.seconds, a.interval, a.above_pack_mv, a.watch)
        return battery.status(cfg)
    if c == "scope":
        return cmd_scope(cfg, a)
    if c == "la":
        if a.op == "scan":
            return logic.scan(cfg)
        if a.op == "decoders":
            return logic.list_decoders(cfg)
        if a.op == "capture":
            return logic.capture(cfg, a.channels, a.samplerate, a.samples, a.time_ms, a.trigger, a.driver,
                                 a.decoder, a.annotations, a.config)
        if a.op == "decode":
            return {"ok": True, **logic.decode(cfg, a.file, a.decoder, a.annotations)}
        return {"ok": True, **logic.edges(cfg, a.file)}
    if c == "serial":
        if a.op == "list":
            return serialmon.list_ports(a.all)
        return serialmon.capture(cfg, a.seconds, a.port, a.baud, a.hex, a.until, a.send, a.bytesize, a.parity)
    raise ToolError(f"unknown command {c}")


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        result = dispatch(load_config(), args)
    except ToolError as e:
        result = {"ok": False, "error": str(e), **e.details}
    except KeyboardInterrupt:
        result = {"ok": False, "error": "interrupted"}
    except Exception as e:  # noqa: BLE001 - always emit JSON for the agent
        result = {"ok": False, "error": f"{type(e).__name__}: {e}", "traceback": traceback.format_exc(limit=5)}
    print(json.dumps(result, indent=1, default=str))
    return 0 if result.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())

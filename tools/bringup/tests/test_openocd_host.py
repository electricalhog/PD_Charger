"""Offline tests for the ARM bench-host path: openocd backend, sysfs probe listing, host-aware doctor."""

import subprocess
import types

from bringup import cli, probe

OCD = {"probe": {"backend": "openocd", "serial": "SN474"}}


def _fake_run(monkeypatch, stdout="", stderr="", rc=0):
    calls = []

    def run(cmd, timeout=None, **kw):
        calls.append(cmd)
        return subprocess.CompletedProcess(cmd, rc, stdout, stderr)
    monkeypatch.setattr(probe, "run", run)
    return calls


def test_openocd_session_selects_probe_disables_ports_and_shuts_down(monkeypatch):
    calls = _fake_run(monkeypatch)
    probe._ocd(OCD, "reset run", 30, "reset")
    cmd = calls[0]
    assert "adapter serial SN474" in cmd
    assert any("gdb_port disabled" in c for c in cmd)
    assert cmd[-1] == "init; reset run; shutdown"


def test_openocd_failure_is_a_tool_error(monkeypatch):
    _fake_run(monkeypatch, stderr="Error: open failed\n", rc=1)
    try:
        probe._ocd(OCD, "reset run", 30, "reset")
    except probe.ToolError as e:
        assert "openocd reset failed" in str(e)
    else:
        raise AssertionError("expected ToolError")


def test_openocd_writes_use_one_aligned_access():
    assert probe._openocd_write_cmds(0x40016800, (0x5).to_bytes(4, "little")) == "mww 0x40016800 0x5"
    assert probe._openocd_write_cmds(0x20000002, (0x1234).to_bytes(2, "little")) == "mwh 0x20000002 0x1234"
    assert probe._openocd_write_cmds(0x20000000, bytes(range(8))) == \
        "mww 0x20000000 0x3020100; mww 0x20000004 0x7060504"
    assert probe._openocd_write_cmds(0x20000001, b"\x01\x02").count("mwb") == 2


def test_openocd_volatile_write_skips_readback(monkeypatch):
    calls = _fake_run(monkeypatch)
    monkeypatch.setattr(probe, "resolve", lambda cfg, t: (0x20000100, 4, t))
    r = probe.mem_write(OCD, "mailbox", "3", volatile_target=True)
    assert r["ok"] and r["verified"] is False
    assert len(calls) == 1 and "mww 0x20000100 0x3" in calls[0][-1]


def test_read_words_seq_openocd_keeps_order(monkeypatch):
    out = "".join(f"0xe000101c: {pc:08x} \n" for pc in (0x08001000, 0x08001000, 0x08002000))
    calls = _fake_run(monkeypatch, stderr=out)
    got = probe.read_words_seq(OCD, [0xE000101C] * 3)
    assert got == [(0xE000101C, 0x08001000), (0xE000101C, 0x08001000), (0xE000101C, 0x08002000)]
    assert calls[0][-1].count("mdw 0xe000101c") == 3


def test_sysfs_stlinks(tmp_path):
    def dev(name, vid, pid, serial, product):
        d = tmp_path / name
        d.mkdir()
        for k, v in (("idVendor", vid), ("idProduct", pid), ("serial", serial), ("product", product)):
            (d / k).write_text(v + "\n")
    dev("1-1.2", "0483", "374e", "002F0034", "STLINK-V3")
    dev("1-1.3", "0483", "374b", "001E002E", "STM32 STLink")
    dev("1-1.4", "239a", "80f4", "QTPY", "QT Py")
    (tmp_path / "1-1:1.0").mkdir()                     # interface node, no attributes
    got = probe._sysfs_stlinks(tmp_path)
    assert [p["st_link_sn"] for p in got] == ["002F0034", "001E002E"]
    assert [p["index"] for p in got] == [0, 1]


def _doctor(monkeypatch, host, cfg):
    monkeypatch.setattr(cli, "host_info", lambda: host)
    monkeypatch.setattr(cli, "cubemx_exe", lambda cfg: None)
    monkeypatch.setattr(cli, "programmer_exe", lambda cfg: None)
    cfg = {"project": {}, **cfg}
    monkeypatch.setattr(cli, "paths", lambda cfg: types.SimpleNamespace(
        project_dir=cli.REPO_ROOT, ioc=cli.REPO_ROOT / "x.ioc", build_system="cmake", elf=cli.REPO_ROOT / "x.elf"))
    return cli.cmd_doctor(cfg, types.SimpleNamespace(offline=True))["checks"]


PI = {"machine": "aarch64", "system": "Linux", "python": "3.11", "x86_64": False, "raspberry_pi": False}


def test_doctor_on_arm_skips_x86_only_tools(monkeypatch):
    checks = _doctor(monkeypatch, PI, OCD)
    assert checks["cubemx"]["ok"] and "x86-64 only" in checks["cubemx"]["skipped"]
    assert checks["stm32_programmer"]["ok"] and "not used" in checks["stm32_programmer"]["skipped"]


def test_doctor_on_arm_with_cubeprog_backend_says_switch(monkeypatch):
    checks = _doctor(monkeypatch, PI, {"probe": {"backend": "cubeprog"}})
    assert not checks["stm32_programmer"]["ok"]
    assert "openocd" in checks["stm32_programmer"]["hint"]


def test_doctor_on_x86_still_requires_cubemx(monkeypatch):
    checks = _doctor(monkeypatch, {**PI, "machine": "x86_64", "x86_64": True}, {})
    assert not checks["cubemx"]["ok"]


def test_pi_power_flags_under_voltage(monkeypatch):
    monkeypatch.setattr(cli.shutil, "which", lambda n: "/usr/bin/vcgencmd")
    monkeypatch.setattr(cli, "run", lambda cmd, timeout=None: subprocess.CompletedProcess(cmd, 0, "throttled=0x50000\n", ""))
    r = cli.pi_power()
    assert r["now"] == [] and "under_voltage" in r["since_boot"] and "warning" in r
    monkeypatch.setattr(cli, "run", lambda cmd, timeout=None: subprocess.CompletedProcess(cmd, 0, "throttled=0x50005\n", ""))
    try:
        cli.pi_power()
    except cli.ToolError as e:
        assert "under-voltage" in str(e)
    else:
        raise AssertionError("expected ToolError")

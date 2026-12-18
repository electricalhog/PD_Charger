"""probe_pc_sample on the ARM bench host ([probe] backend = "openocd"): DWT_PCSR in one session."""

import types

import pytest

from bringup_mcp import extras
from bringup_mcp.runner import Outcome

pytestmark = pytest.mark.anyio


@pytest.fixture
def anyio_backend():
    return "asyncio"


def _repo(tmp_path, demcr):
    bu = tmp_path / "tools/bringup"
    bu.mkdir(parents=True)
    (bu / "bringup.toml").write_text('[probe]\nbackend = "cubeprog"\n')
    (bu / "bringup.local.toml").write_text('[probe]\nbackend = "openocd"\nserial = "SN474"\n')
    out = f"0xe000edfc: {demcr:08x} \n" + "".join(f"0xe000101c: {pc:08x} \n" for pc in (0x08001234, 0x08005678))
    calls = []

    class W:
        async def run_raw(self, argv, cwd, timeout, call, stdin):
            calls.append(argv)
            return Outcome(True, details={"stdout": "", "stderr": out, "returncode": 0}, call=call)
    return types.SimpleNamespace(repo_root=tmp_path), W(), calls


async def test_openocd_pc_sample_reads_pcsr_in_one_session(tmp_path):
    cfg, worker, calls = _repo(tmp_path, demcr=0x01000000)
    r = await extras.probe_pc_sample(cfg, worker, 2)
    assert r.ok, r.message
    assert [s["pc"] for s in r.result["samples"]] == ["0x08001234", "0x08005678"]
    assert r.result["backend"] == "openocd"
    argv = calls[0]
    assert "adapter serial SN474" in argv and argv[-1].count("mdw 0xe000101c") == 2
    assert argv[-1].endswith("shutdown")


async def test_openocd_pc_sample_refuses_when_dwt_off(tmp_path):
    cfg, worker, _ = _repo(tmp_path, demcr=0)
    r = await extras.probe_pc_sample(cfg, worker, 2)
    assert not r.ok and "TRCENA" in r.message

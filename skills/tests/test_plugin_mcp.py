"""Real, license-free MCP stdio checks for the xverif plugin launcher."""

from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import sys

import anyio
import pytest
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/xverif_plugin.py"


@pytest.fixture
def plugin(tmp_path, monkeypatch):
    spec = importlib.util.spec_from_file_location("xverif_plugin", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    monkeypatch.setattr(
        os, "environ", {k: v for k, v in os.environ.items() if not k.startswith("XVERIF_")}
    )
    monkeypatch.setenv("XDG_CACHE_HOME", str(tmp_path / "cache"))
    return module


@pytest.mark.parametrize("shared", [False, True])
def test_real_stdio_bit_conversion(plugin, tmp_path, monkeypatch, shared):
    if shared:
        monkeypatch.setenv("XVERIF_HOME", str(ROOT))
        # An empty plugin directory must be enough for a shared runtime.
        monkeypatch.setattr(plugin, "ROOT", tmp_path)
    mode, home = plugin.runtime()
    assert home == ROOT and mode == ("shared" if shared else "self-contained")
    launcher = SCRIPT
    if shared:
        launcher = tmp_path / "plugin copy.py"
        launcher.write_bytes(SCRIPT.read_bytes())
    params = StdioServerParameters(
        command=sys.executable,
        args=[str(launcher), "serve"],
        cwd=str(tmp_path),
        env={
            key: os.environ[key] for key in ("XDG_CACHE_HOME", "XVERIF_HOME") if key in os.environ
        },
    )

    async def exchange():
        with anyio.fail_after(30):
            async with (
                stdio_client(params, errlog=errlog) as streams,
                ClientSession(*streams) as client,
            ):
                await client.initialize()
                tools = {tool.name for tool in (await client.list_tools()).tools}
                assert {"xverif_debug_session_open", "xverif_bit_convert"} <= tools
                result = await client.call_tool(
                    "xverif_bit_convert", {"value": "8'hA5", "output_format": "json"}
                )
                assert not result.isError
                assert "165" in result.content[0].text

    with (tmp_path / "stderr").open("w") as errlog:
        anyio.run(exchange)

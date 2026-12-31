"""Plugin packaging, manifest, and launcher unit checks."""

from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tomllib

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/xverif_plugin.py"


def read(path):
    return json.loads((ROOT / path).read_text(encoding="utf-8"))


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


def test_marketplaces_and_manifests():
    version = tomllib.loads((ROOT / "pyproject.toml").read_text(encoding="utf-8"))["project"][
        "version"
    ]
    for manifest, market, config, token in (
        ("plugin.json", ".agents/plugins/marketplace.json", "mcp.json", "PLUGIN_ROOT"),
        (
            ".claude-plugin/plugin.json",
            ".claude-plugin/marketplace.json",
            ".claude-plugin/mcp.json",
            "CLAUDE_PLUGIN_ROOT",
        ),
    ):
        meta = read(manifest)
        assert meta["name"] == "xverif" and meta["version"] == version
        assert meta["repository"] == "https://github.com/BLANK2077/xverif"
        (entry,) = read(market)["plugins"]
        assert entry["name"] == meta["name"]
        src = entry["source"]
        assert (src["path"] if isinstance(src, dict) else src) == "./"
        server = read(config)["mcpServers"]["xverif"]
        assert server["type"] == "stdio" and server["command"] == "python3"
        assert server["args"] == ["${%s}/scripts/xverif_plugin.py" % token, "serve"]
    assert read(".claude-plugin/plugin.json")["mcpServers"] == "./.claude-plugin/mcp.json"
    assert not (ROOT / ".mcp.json").exists()
    native = read("mcp_config.json")["mcpServers"]["xverif"]
    assert dict(native, type="stdio") == read("mcp.json")["mcpServers"]["xverif"]
    assert {s.parent.name for s in ROOT.glob("skills/*/SKILL.md")} == {
        "x-npi",
        "xverif",
        "xsimdebug",
        "xverif-admin",
        "xwiki",
    }


def test_opencode_uses_absolute_paths(tmp_path):
    result = subprocess.check_output([sys.executable, SCRIPT, "opencode"], cwd=tmp_path)
    config = json.loads(result)
    assert config["skills"] == [str(ROOT / "skills")]
    entry = config["mcp"]["servers"]["xverif"]
    assert entry["type"] == "local"
    assert entry["command"] == [sys.executable, str(SCRIPT), "serve"]
    assert not list(tmp_path.iterdir())


def test_invalid_shared_runtime_never_uses_bundled_code(plugin, tmp_path, monkeypatch):
    monkeypatch.setenv("XVERIF_HOME", str(tmp_path))
    with pytest.raises(ValueError, match="incomplete shared"):
        plugin.runtime()
    with pytest.raises(ValueError, match="shared"):
        plugin.build()
    with pytest.raises(ValueError, match="managed"):
        plugin.init()
    assert not list(tmp_path.iterdir())


def test_init_publishes_only_after_success(plugin, monkeypatch):
    def create_staging_env(stage, *, with_pip):
        assert with_pip
        stage.mkdir()

    calls = []

    def install(args, check):
        assert check
        calls.append(args)
        if len(calls) == 1:
            raise subprocess.CalledProcessError(1, args)

    monkeypatch.setattr(plugin.venv, "create", create_staging_env)
    monkeypatch.setattr(plugin.subprocess, "run", install)
    with pytest.raises(subprocess.CalledProcessError):
        plugin.init()
    assert not plugin.env_dir().exists()
    plugin.init()
    plugin.init()
    assert len(calls) == 3
    assert calls[1][1:4] == ["-m", "pip", "install"]
    assert calls[1][4:] == plugin.dependencies()
    assert plugin.interpreter() == plugin.venv_python(plugin.env_dir())


def test_managed_python_selection(plugin, monkeypatch):
    assert plugin.interpreter() == Path(sys.executable)
    plugin.env_dir().mkdir(parents=True)
    assert plugin.interpreter() == plugin.venv_python(plugin.env_dir())
    monkeypatch.setenv("XVERIF_PYTHON", "relative")
    with pytest.raises(ValueError, match="XVERIF_PYTHON"):
        plugin.interpreter()


def test_multi_version_doctor_uses_runtime_toolchain_validation(plugin, monkeypatch):
    monkeypatch.setenv("XVERIF_TOOLCHAINS_CONFIG", "{}")
    with pytest.raises(ValueError, match="build_toolchains"):
        plugin.build()
    result = subprocess.run(
        [sys.executable, SCRIPT, "doctor", "--native"],
        env=dict(os.environ),
        capture_output=True,
        text=True,
    )
    assert result.returncode == 1
    assert json.loads(result.stdout)["error"]["code"] == "TOOLCHAIN_CONFIG_ERROR"


def test_cache_publication_and_invalidation(plugin, tmp_path, monkeypatch):
    # Simulate only make. Never invoke compilers or require an EDA installation.
    source = tmp_path / "plugin"
    source.mkdir()
    (source / "Makefile").write_text("fixture")
    monkeypatch.setattr(plugin, "ROOT", source)
    monkeypatch.setenv("VERDI_HOME", str(tmp_path / "eda"))
    monkeypatch.setenv("XVERIF_PYTHON", sys.executable)
    calls = []

    def make(args, *, cwd, check):
        assert args[:3] == ["make", "xdebug", "xcov"] and check
        assert any(arg.startswith("-j") for arg in args)
        assert cwd.is_relative_to(plugin.cache_dir())
        calls.append((cwd, args))
        if len(calls) == 1:
            raise subprocess.CalledProcessError(2, args)
        for rel in plugin.NATIVE:
            path = cwd / rel
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_text("fixture")
            path.chmod(0o700)

    monkeypatch.setattr(plugin.subprocess, "run", make)
    with pytest.raises(subprocess.CalledProcessError):
        plugin.build(jobs=4)
    assert not plugin.native_dir().exists()
    plugin.build(jobs=4)
    plugin.build(jobs=4)
    assert len(calls) == 2
    assert "-j4" in calls[1][1]
    plugin.check_native(plugin.native_dir())
    (source / "Makefile").write_text("changed")
    assert not plugin.native_dir().exists()
    (source / "Makefile").write_text("fixture")
    for env_var, value in (
        ("COMMON_CXXFLAGS", "-O3"),
        ("CXXSTD", "-std=c++17"),
        ("WARN_FLAGS", "-Wall -Werror"),
        ("COVERAGE", "1"),
        ("OPT", "-O0"),
        ("LDFLAGS", "-Wl,--as-needed"),
        ("FRONTEND_LDFLAGS", "-pthread -ldl"),
    ):
        monkeypatch.setenv(env_var, value)
        assert not plugin.native_dir().exists()
        monkeypatch.delenv(env_var)
    monkeypatch.setenv("VERDI_HOME", str(tmp_path / "other"))
    assert not plugin.native_dir().exists()
    assert list(source.iterdir()) == [source / "Makefile"]


def test_publish_directory_tolerates_concurrent_winner(plugin, tmp_path):
    stage = tmp_path / "stage"
    target = tmp_path / "target"
    stage.mkdir()
    target.mkdir()
    (target / "existing").write_text("ok")
    plugin._publish_directory(stage, target)
    assert (target / "existing").read_text() == "ok"


def test_launch_prepends_existing_pythonpath(plugin, monkeypatch):
    captured = {}

    def record_execve(path, argv, env):
        captured["path"] = path
        captured["argv"] = argv
        captured["env"] = env

    monkeypatch.setenv("PYTHONPATH", "/existing/site-packages")
    monkeypatch.setattr(plugin.os, "execve", record_execve)
    plugin.launch(doctor=False, require_native=False)
    parts = captured["env"]["PYTHONPATH"].split(os.pathsep)
    assert parts == [str(ROOT / "xverif_mcp/src"), str(ROOT), "/existing/site-packages"]


def test_sources_include_xdebug_examples_and_runtime_checks_manifest(
    plugin, tmp_path, monkeypatch
):
    staged = set(plugin.sources())
    assert Path("xdebug/examples/requests-invalid/manifest.json") in staged
    assert Path("xdebug/examples/requests/value.at.basic.json") in staged
    for rel in (
        "xverif_mcp/src/xverif_mcp/server.py",
        "xdebug/specs/actions/actions.yaml",
        "tools/xdebug",
        "tools/xcov",
        "xbit/src/xbit/__init__.py",
        "xentry/src/xentry/api.py",
        "xsva/xsva/contracts.py",
        "xloc/xloc/resolver.py",
        "xverif_mcp/src/xverif_loop/config.py",
    ):
        target = tmp_path / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text("ok", encoding="utf-8")
    monkeypatch.setenv("XVERIF_HOME", str(tmp_path))
    with pytest.raises(ValueError, match=r"requests-invalid[/\\]manifest\.json"):
        plugin.runtime()


def test_main_rejects_non_posix(plugin, monkeypatch):
    monkeypatch.setattr(plugin.os, "name", "nt")
    with pytest.raises(ValueError, match="POSIX/Linux"):
        plugin.main()

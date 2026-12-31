#!/usr/bin/env python3
"""Bootstrap xverif without writing to the plugin installation."""

from __future__ import annotations

import argparse
import errno
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import venv

if sys.version_info < (3, 11):
    sys.exit("xverif plugin requires Python 3.11+ on PATH")

import tomllib

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ("xdebug/xdebug", "xdebug/libexec/xdebug-engine", "xcov/bin/xcov")
# Copy only runtime/build inputs. Never copy an entire developer checkout into a cache.
INPUTS = (
    "Makefile",
    "mk/*.mk",
    "tools/xbit",
    "tools/xcov",
    "tools/xdebug",
    "tools/xentry",
    "tools/xloc",
    "tools/xsva",
    "tools/xwaveform",
    "tools/xverif-mcp",
    "tools/*_lsf",
    "tools/*_slurm",
    "tools/xverif_lsf_env_capture",
    "tools/build_toolchains.py",
    "xcov/tools/check_ucapi_abi.py",
    "tools/xverif-*-doctor",
    "xdebug/Makefile",
    "xdebug/help.txt",
    "xdebug/src",
    "xdebug/tools",
    "xdebug/specs",
    "xdebug/schemas",
    "xdebug/examples",
    "xdebug/third_party",
    "xcov/Makefile",
    "xcov/src",
    "xcov/xcov",
    "xverif_mcp/src",
    "xbit/src",
    "xentry/src",
    "xloc/xloc",
    "xsva/xsva",
    "xwaveform/src",
)


def cache_dir() -> Path:
    base = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
    if not base.is_absolute():
        raise ValueError("XDG_CACHE_HOME must be absolute")
    return base / "xverif-plugin"


def dependencies() -> list[str]:
    result = []
    for project in ("xverif_mcp", "xwaveform"):
        with (ROOT / project / "pyproject.toml").open("rb") as f:
            result.extend(tomllib.load(f)["project"]["dependencies"])
    return result


def env_dir() -> Path:
    key = hashlib.sha256(repr((sys.version_info[:2], dependencies())).encode()).hexdigest()
    return cache_dir() / "python" / key[:20]


def venv_python(directory: Path) -> Path:
    return directory / "bin/python"


def _publish_directory(stage: Path, target: Path) -> None:
    try:
        stage.rename(target)
    except OSError as exc:
        if exc.errno in (errno.EEXIST, errno.ENOTEMPTY) and target.is_dir():
            return
        raise


def init() -> None:
    if "XVERIF_HOME" in os.environ or "XVERIF_PYTHON" in os.environ:
        raise ValueError(
            "init is for managed installations only. Use doctor for an external runtime."
        )
    directory = env_dir()
    directory.parent.mkdir(parents=True, exist_ok=True)
    if not directory.exists():
        # Publish only complete installations. Invoke the interpreter directly, never
        # relocated pip entry points (their shebangs contain the staging directory).
        with tempfile.TemporaryDirectory(dir=directory.parent) as temp:
            stage = Path(temp) / "venv"
            venv.create(stage, with_pip=True)
            python = venv_python(stage)
            subprocess.run([python, "-m", "pip", "install", *dependencies()], check=True)
            subprocess.run(
                [python, "-I", "-c", "import mcp.server.fastmcp, jsonschema, numpy, PIL"],
                check=True,
            )
            _publish_directory(stage, directory)
    print(f"Managed Python: {venv_python(directory)}")


def interpreter() -> Path:
    if "XVERIF_PYTHON" in os.environ:
        python = Path(os.environ["XVERIF_PYTHON"])
        if not python.is_absolute() or not python.is_file() or not os.access(python, os.X_OK):
            raise ValueError("XVERIF_PYTHON must name an executable absolute path")
        return python
    if "XVERIF_HOME" not in os.environ and env_dir().is_dir():
        return venv_python(env_dir())
    return Path(sys.executable)


def sources():
    for pattern in INPUTS:
        for item in sorted(ROOT.glob(pattern)):
            paths = sorted(item.rglob("*")) if item.is_dir() else [item]
            for path in paths:
                if "__pycache__" not in path.parts and path.is_file() and path.suffix != ".pyc":
                    yield path.relative_to(ROOT)


def native_dir() -> Path:
    # Invalidate compiled tools on a source, site config or EDA environment change.
    key = hashlib.sha256()
    for name in (
        "VERDI_HOME",
        "VCS_HOME",
        "CXX",
        "CXXSTD",
        "WARN_FLAGS",
        "COMMON_CXXFLAGS",
        "CXXFLAGS",
        "COVERAGE",
        "OPT",
        "LDFLAGS",
        "FRONTEND_LDFLAGS",
        "NPI_CXXFLAGS",
        "NPI_LDFLAGS",
        "EXTRA_CXXFLAGS",
        "EXTRA_LDFLAGS",
    ):
        key.update(f"{name}={os.environ.get(name, '')}\0".encode())
    for rel in sources():
        key.update(os.fsencode(rel) + b"\0")
        key.update(hashlib.sha256((ROOT / rel).read_bytes()).digest())
    return cache_dir() / "native" / key.hexdigest()


def check_native(root: Path) -> None:
    for rel in NATIVE:
        if not (root / rel).is_file() or not os.access(root / rel, os.X_OK):
            raise ValueError(f"missing native executable: {root / rel}")


def build(jobs: int | None = None) -> None:
    if "XVERIF_HOME" in os.environ:
        raise ValueError("build cannot modify a shared XVERIF_HOME")
    if "XVERIF_TOOLCHAINS_CONFIG" in os.environ:
        raise ValueError("use tools/build_toolchains.py for XVERIF_TOOLCHAINS_CONFIG")
    if not os.environ.get("VERDI_HOME"):
        raise ValueError("build requires a configured VERDI_HOME")
    job_count = jobs if jobs is not None else (os.cpu_count() or 1)
    if job_count < 1:
        raise ValueError("build jobs must be >= 1")
    target = native_dir()
    if not target.exists():
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=target.parent) as temp:
            stage = Path(temp) / "runtime"
            for rel in sources():
                dst = stage / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / rel, dst)
                if rel.parent == Path("tools"):
                    dst.chmod(dst.stat().st_mode | 0o100)
            subprocess.run(
                ["make", "xdebug", "xcov", f"-j{job_count}", f"PYTHON={interpreter()}"],
                cwd=stage,
                check=True,
            )
            check_native(stage)
            if native_dir() != target:
                raise ValueError("source changed during build, rerun build with stable inputs")
            _publish_directory(stage, target)
    check_native(target)
    print(f"Native runtime: {target}")


def runtime() -> tuple[str, Path]:
    if "XVERIF_HOME" in os.environ:
        root = Path(os.environ["XVERIF_HOME"])
        if not root.is_absolute():
            raise ValueError("XVERIF_HOME must be an absolute path to a shared xverif installation")
        root = root.resolve()
        mode = "shared"
    else:
        root = ROOT
        mode = "self-contained"
        if "XVERIF_TOOLCHAINS_CONFIG" not in os.environ and (cache_dir() / "native").is_dir():
            cached = native_dir()
            if cached.is_dir():
                check_native(cached)
                root = cached
    for rel in (
        "xverif_mcp/src/xverif_mcp/server.py",
        "xdebug/specs/actions/actions.yaml",
        "xdebug/examples/requests-invalid/manifest.json",
        "tools/xdebug",
        "tools/xcov",
        "xbit/src/xbit/__init__.py",
        "xentry/src/xentry/api.py",
        "xsva/xsva/contracts.py",
        "xloc/xloc/resolver.py",
        "xverif_mcp/src/xverif_loop/config.py",
    ):
        if not (root / rel).is_file():
            raise ValueError(f"incomplete {mode} runtime, missing {root / rel}")
    return mode, root


def launch(doctor: bool, require_native: bool) -> None:
    mode, root = runtime()
    python = interpreter()
    env = dict(os.environ)
    pythonpath = os.pathsep.join(map(str, (root / "xverif_mcp/src", root)))
    if env.get("PYTHONPATH"):
        pythonpath = pythonpath + os.pathsep + env["PYTHONPATH"]
    env.update(
        XVERIF_HOME=str(root),
        PYTHON=str(python),
        PYTHONDONTWRITEBYTECODE="1",
        PYTHONPATH=pythonpath,
        PATH=str(root / "tools") + os.pathsep + env.get("PATH", ""),
    )
    if doctor:
        subprocess.run([python, "-P", "-B", "-c", "import xverif_mcp.server"], env=env, check=True)
        if "XVERIF_TOOLCHAINS_CONFIG" in env:
            if require_native:
                # Let the selected runtime resolve dist_root and per-version overrides.
                result = subprocess.run(
                    [python, "-P", "-B", "-m", "xverif_loop.toolchains.doctor", "--json"],
                    env=env,
                )
                raise SystemExit(result.returncode)
            print(
                json.dumps(
                    {
                        "mode": mode,
                        "home": str(root),
                        "python": str(python),
                        "mcp_import": "ok",
                        "native": "configured toolchains (use --native)",
                    }
                )
            )
            return
        missing = [rel for rel in NATIVE if not os.access(root / rel, os.X_OK)]
        print(
            json.dumps(
                {
                    "mode": mode,
                    "home": str(root),
                    "python": str(python),
                    "mcp_import": "ok",
                    "missing_native": missing,
                },
                indent=2,
            )
        )
        if require_native:
            check_native(root)
        return
    # Leave stdout exclusively to the MCP stdio protocol.
    argv = [str(python), "-P", "-B", "-m", "xverif_mcp.server"]
    os.execve(python, argv, env)


def main() -> None:
    if os.name != "posix":
        raise ValueError("xverif plugin requires a POSIX/Linux environment")
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("init", help="install Python dependencies in a private cache")
    build_parser = commands.add_parser("build", help="build xdebug and xcov in a private Linux cache")
    build_parser.add_argument("-j", "--jobs", type=int, default=None, help="parallel make jobs")
    commands.add_parser("serve", help="start the MCP stdio service")
    commands.add_parser("doctor", help="check the selected runtime").add_argument(
        "--native", action="store_true"
    )
    commands.add_parser("opencode", help="print OpenCode configuration for this installation")
    args = parser.parse_args()
    if args.command == "init":
        init()
    elif args.command == "build":
        build(args.jobs)
    elif args.command == "opencode":
        print(
            json.dumps(
                {
                    "$schema": "https://opencode.ai/config.json",
                    "skills": [str(ROOT / "skills")],
                    "mcp": {
                        "servers": {
                            "xverif": {
                                "type": "local",
                                "command": [sys.executable, str(Path(__file__).resolve()), "serve"],
                            }
                        }
                    },
                },
                indent=2,
            )
        )
    else:
        launch(args.command == "doctor", getattr(args, "native", False))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(f"xverif plugin: {exc}")

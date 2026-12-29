"""Read-only diagnostic CLI for multi-version VCS/Verdi toolchains."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
from typing import Any, Sequence

from xverif_loop.config import repo_root
from xverif_loop.toolchains.config import (
    CONFIG_ENV,
    ToolchainConfigError,
    ToolchainEntry,
    ToolchainsConfig,
    load_toolchains_config,
)
from xverif_loop.toolchains.detector import (
    detect_daidir_version,
    detect_fsdb_version,
    detect_vdb_version,
)
from xverif_loop.toolchains.env_builder import build_toolchain_env
from xverif_loop.toolchains.resolver import (
    ToolchainResolutionError,
    _is_elf_binary,
    _read_build_manifest,
    resolve_toolchain_for_session,
)

Json = dict[str, Any]


def _check_abi_for_entry(
    entry: ToolchainEntry,
    *,
    repo: Path,
    base_env: dict[str, str],
) -> Json:
    result: Json = {}
    cxx = (entry.build.cxx if entry.build and entry.build.cxx else "g++")
    verdi_home = entry.env.get("VERDI_HOME", "")
    vcs_home = entry.env.get("VCS_HOME", "")

    if verdi_home:
        npi_inc = Path(verdi_home) / "share" / "NPI" / "inc"
        npi_l1_inc = Path(verdi_home) / "share" / "NPI" / "L1" / "C" / "inc"
        npi_lib = Path(verdi_home) / "share" / "NPI" / "lib" / "LINUX64"
        if not npi_lib.is_dir():
            npi_lib = Path(verdi_home) / "share" / "NPI" / "lib" / "linux64"
        probe_script = repo / "xdebug" / "tools" / "check_npi_toolchain.py"
        if probe_script.is_file() and npi_inc.is_dir() and npi_lib.is_dir():
            cxxflags = f"-std=c++17 -I{npi_inc} -I{npi_l1_inc}"
            if entry.build and entry.build.cxxflags:
                cxxflags = f"{cxxflags} {entry.build.cxxflags}"
            ldflags = f"-L{npi_lib} -Wl,-rpath-link,{npi_lib} -lnpiL1 -lNPI -ldl -lrt -lz"
            if entry.build and entry.build.ldflags:
                ldflags = f"{ldflags} {entry.build.ldflags}"
            proc = subprocess.run(
                [
                    sys.executable,
                    str(probe_script),
                    "--cxx",
                    cxx,
                    "--cxxflags",
                    cxxflags,
                    "--ldflags",
                    ldflags,
                ],
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
                env=base_env,
            )
            result["npi"] = {
                "ok": proc.returncode == 0,
                "message": (proc.stdout or proc.stderr).strip(),
            }
        else:
            result["npi"] = {
                "ok": False,
                "message": "NPI include/lib directories not found under VERDI_HOME",
            }

    if vcs_home:
        header = Path(vcs_home) / "linux64" / "include" / "covdb_user.h"
        probe_script = repo / "xcov" / "tools" / "check_ucapi_abi.py"
        if probe_script.is_file() and header.is_file():
            proc = subprocess.run(
                [
                    sys.executable,
                    str(probe_script),
                    "--cxx",
                    cxx,
                    "--header",
                    str(header),
                ],
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
                env=base_env,
            )
            result["ucapi"] = {
                "ok": proc.returncode == 0,
                "message": (proc.stdout or proc.stderr).strip(),
            }
        else:
            result["ucapi"] = {
                "ok": False,
                "message": "covdb_user.h not found under VCS_HOME",
            }
    return result


def _inspect_entry(
    entry: ToolchainEntry,
    *,
    config: ToolchainsConfig,
    repo: Path,
    check_abi: bool,
) -> Json:
    xdebug_path = Path(entry.xdebug_bin)
    xdebug_ok = xdebug_path.is_file() and os.access(xdebug_path, os.X_OK)
    engine_path = xdebug_path.resolve().parent / "libexec" / "xdebug-engine"
    engine_required = xdebug_ok and _is_elf_binary(xdebug_path)
    engine_ok = (not engine_required) or (
        engine_path.is_file() and os.access(engine_path, os.X_OK)
    )
    xcov_path = Path(entry.xcov_bin)
    xcov_ok = xcov_path.is_file() and os.access(xcov_path, os.X_OK)

    verdi_home = entry.env.get("VERDI_HOME")
    vcs_home = entry.env.get("VCS_HOME")
    verdi_dir_ok = (verdi_home is None) or Path(verdi_home).is_dir()
    vcs_dir_ok = (vcs_home is None) or Path(vcs_home).is_dir()

    item: Json = {
        "key": entry.key,
        "vcs_version": entry.vcs_version,
        "verdi_version": entry.verdi_version,
        "xdebug_bin": {
            "path": entry.xdebug_bin,
            "executable": xdebug_ok,
            "engine_ok": engine_ok,
        },
        "xcov_bin": {
            "path": entry.xcov_bin,
            "executable": xcov_ok,
        },
        "eda_homes": {
            "verdi_home_configured": bool(verdi_home),
            "verdi_home_exists": verdi_dir_ok,
            "vcs_home_configured": bool(vcs_home),
            "vcs_home_exists": vcs_dir_ok,
        },
        "env_var_names": sorted(entry.env.keys()),
    }
    manifest = _read_build_manifest(entry.xdebug_bin) or _read_build_manifest(entry.xcov_bin)
    if manifest is not None:
        item["build_manifest"] = manifest
    if entry.build is not None:
        item["build"] = {
            "cxx": entry.build.cxx,
            "cxxflags_set": bool(entry.build.cxxflags),
            "ldflags_set": bool(entry.build.ldflags),
            "source_dir": entry.build.source_dir,
            "patch": entry.build.patch,
        }
    abi_ok = True
    if check_abi:
        child_env = build_toolchain_env(
            entry,
            all_entries=config.toolchains.values(),
            repo_root_path=str(repo),
        )
        abi = _check_abi_for_entry(entry, repo=repo, base_env=child_env)
        item["abi"] = abi
        abi_ok = all(section.get("ok", False) for section in abi.values())
    item["ok"] = all((xdebug_ok, engine_ok, xcov_ok, verdi_dir_ok, vcs_dir_ok, abi_ok))
    return item


def _infer_probe_kind(raw_path: str) -> str:
    p = Path(raw_path)
    name = p.name.lower()
    if name.endswith(".vdb"):
        return "vdb"
    if name.endswith(".daidir") or name.endswith(".kdb"):
        return "daidir"
    if name.endswith(".vf"):
        return "vf"
    if name.endswith(".fsdb"):
        return "fsdb"
    if p.is_dir():
        if (p / ".vdb_version").exists() or (p / "snps" / "coverage").is_dir():
            return "vdb"
        return "daidir"
    return "fsdb"


def probe_resource(
    raw_path: str,
    *,
    config: ToolchainsConfig | None,
    repo: Path,
) -> Json:
    kind = _infer_probe_kind(raw_path)
    if kind == "daidir":
        detected = detect_daidir_version(raw_path)
        backend = "xdebug"
        kwargs: Json = {"daidir": raw_path}
    elif kind == "vdb":
        detected = detect_vdb_version(raw_path)
        backend = "xcov"
        kwargs = {"vdb": raw_path}
    else:
        detected = detect_fsdb_version(raw_path)
        backend = "xdebug"
        kwargs = {"fsdb": raw_path}

    out: Json = {
        "path": raw_path,
        "inferred_kind": kind,
        "detected": detected.to_public_dict(),
    }
    if config is None:
        out["routing"] = {"status": "config_not_set"}
        return out
    try:
        resolved = resolve_toolchain_for_session(
            config=config,
            backend=backend,
            repo_root_path=str(repo),
            check_binary=False,
            **kwargs,
        )
        out["routing"] = {
            "ok": True,
            "selected": resolved.key,
            "match_mode": resolved.match_mode,
            "tool_bin": resolved.tool_bin,
            "warnings": list(resolved.warnings),
        }
    except ToolchainResolutionError as exc:
        out["routing"] = {
            "ok": False,
            "error": exc.to_error_response()["error"],
        }
    return out


def run_doctor(
    *,
    config_arg: str | None = None,
    probes: Sequence[str] = (),
    check_abi: bool = False,
) -> tuple[bool, Json]:
    repo = Path(repo_root())
    try:
        config = load_toolchains_config(
            config_value=config_arg,
            repo_root_path=str(repo),
        )
    except ToolchainConfigError as exc:
        return False, {
            "ok": False,
            "error": {"code": "TOOLCHAIN_CONFIG_ERROR", "message": str(exc)},
        }

    report: Json = {
        "ok": True,
        "config_loaded": config is not None,
    }
    if config is not None:
        entries = [
            _inspect_entry(entry, config=config, repo=repo, check_abi=check_abi)
            for entry in config.toolchains.values()
        ]
        report["config"] = {
            "source": config.source,
            "schema_version": config.schema_version,
            "dist_root": config.dist_root,
            "default": config.default,
            "fingerprint": config.fingerprint,
        }
        report["toolchains"] = entries
        if not all(e["ok"] for e in entries):
            report["ok"] = False
    elif not probes:
        report["note"] = (
            f"{CONFIG_ENV} is not set; xverif is running in single-version mode."
        )

    if probes:
        probe_results = [
            probe_resource(p, config=config, repo=repo) for p in probes
        ]
        report["probes"] = probe_results
        if config is not None and any(
            not item["routing"].get("ok", False) for item in probe_results
        ):
            report["ok"] = False

    return bool(report["ok"]), report


def _format_text(report: Json) -> str:
    lines: list[str] = []
    if not report.get("config_loaded"):
        if "error" in report:
            lines.append(f"ERROR: {report['error']['message']}")
            return "\n".join(lines)
        lines.append(report.get("note", "single-version mode"))
    else:
        cfg = report["config"]
        lines.append(f"Config      : {cfg['source']}")
        lines.append(f"Dist Root   : {cfg['dist_root']}")
        lines.append(f"Default     : {cfg['default'] or '<none>'}")
        lines.append(f"Fingerprint : {cfg['fingerprint'][:16]}")
        lines.append("Toolchains:")
        for tc in report.get("toolchains", []):
            status = "OK" if tc["ok"] else "FAIL"
            lines.append(
                f"  - [{status}] {tc['key']} (vcs={tc['vcs_version']}, verdi={tc['verdi_version']})"
            )
            lines.append(
                f"      xdebug={tc['xdebug_bin']['path']} "
                f"(exec={tc['xdebug_bin']['executable']}, engine={tc['xdebug_bin']['engine_ok']})"
            )
            lines.append(
                f"      xcov={tc['xcov_bin']['path']} (exec={tc['xcov_bin']['executable']})"
            )
            if "abi" in tc:
                for abi_name, abi_info in tc["abi"].items():
                    lines.append(
                        f"      abi.{abi_name}={'OK' if abi_info['ok'] else 'FAIL'}: "
                        f"{abi_info['message'].splitlines()[0] if abi_info['message'] else ''}"
                    )
    if report.get("probes"):
        lines.append("Probes:")
        for item in report["probes"]:
            det = item["detected"]
            lines.append(
                f"  - {item['path']} [{item['inferred_kind']}]: "
                f"vcs={det.get('vcs_version')} ({det.get('vcs_source')}), "
                f"verdi={det.get('verdi_version')} ({det.get('verdi_source')})"
            )
            routing = item["routing"]
            if routing.get("status") == "config_not_set":
                lines.append("      routing: skipped (no toolchains config)")
            elif routing.get("ok"):
                lines.append(
                    f"      routing: OK -> {routing['selected']} "
                    f"(mode={routing['match_mode']}, bin={routing['tool_bin']})"
                )
                for warn in routing.get("warnings", []):
                    lines.append(f"      warning: {warn}")
            else:
                err = routing.get("error", {})
                lines.append(
                    f"      routing: FAIL [{err.get('code')}] {err.get('message')}"
                )
    return "\n".join(lines)


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="xverif-toolchain-doctor",
        description="Inspect multi-version toolchain config, artifacts, ABI, and sample detection.",
    )
    parser.add_argument("--config", default=None, help="Path or inline JSON for toolchains config.")
    parser.add_argument(
        "--probe",
        action="append",
        default=[],
        help="Probe a daidir, .fsdb, .vf, or .vdb path (repeatable).",
    )
    parser.add_argument(
        "--check-abi",
        action="store_true",
        help="Run NPI and UCAPI header ABI probes for each configured toolchain.",
    )
    parser.add_argument("--json", action="store_true", help="Emit JSON output.")
    ns = parser.parse_args(argv)
    ok, report = run_doctor(
        config_arg=ns.config,
        probes=ns.probe,
        check_abi=ns.check_abi,
    )
    if ns.json:
        print(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True))
    else:
        print(_format_text(report))
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())

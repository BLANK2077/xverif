"""Read-only diagnostic CLI for multi-version VCS/Verdi toolchains."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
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
from xverif_loop.toolchains.staging import UnsafePatchError, stage_source_with_patch

Json = dict[str, Any]


def _summarize_abi_output(raw: str, *, max_lines: int = 8) -> str:
    lines = [line.strip() for line in raw.splitlines() if line.strip()]
    if len(lines) <= max_lines:
        return "\n".join(lines)
    return "\n".join([*lines[:max_lines], f"... ({len(lines) - max_lines} more lines omitted)"])


def _check_abi_for_entry(
    entry: ToolchainEntry,
    *,
    repo: Path,
    base_env: dict[str, str],
) -> Json:
    result: Json = {}
    cxx = (
        entry.build.cxx if entry.build and entry.build.cxx else None
    ) or entry.env.get("CXX") or "g++"
    verdi_home = entry.env.get("VERDI_HOME", "")
    vcs_home = entry.env.get("VCS_HOME", "") or entry.env.get("XVERIF_XCOV_UCAPI_HOME", "")
    base_source = (
        Path(entry.build.source_dir)
        if (entry.build and entry.build.source_dir)
        else repo
    )
    if not base_source.is_dir():
        msg = f"configured build.source_dir does not exist ({base_source.name})"
        if verdi_home:
            result["npi"] = {"ok": False, "message": msg}
        if vcs_home and entry.env.get("XVERIF_XCOV_BACKEND", "ucapi") != "urg":
            result["ucapi"] = {"ok": False, "message": msg}
        return result

    with tempfile.TemporaryDirectory(prefix=f"xverif-abi-{entry.key}-") as stage_tmp:
        effective_source = base_source
        if entry.build and entry.build.patch:
            patch_path = Path(entry.build.patch)
            staged = Path(stage_tmp) / "src"
            try:
                stage_source_with_patch(
                    base_source,
                    patch_path,
                    staged,
                    dirs=("mk", "xdebug", "xcov"),
                )
                effective_source = staged
            except (RuntimeError, UnsafePatchError, OSError) as exc:
                err_msg = f"failed to stage patched source for ABI check: {exc}"
                if verdi_home:
                    result["npi"] = {"ok": False, "message": err_msg}
                if vcs_home and entry.env.get("XVERIF_XCOV_BACKEND", "ucapi") != "urg":
                    result["ucapi"] = {"ok": False, "message": err_msg}
                return result

        if verdi_home:
            npi_inc = Path(verdi_home) / "share" / "NPI" / "inc"
            npi_l1_inc = Path(verdi_home) / "share" / "NPI" / "L1" / "C" / "inc"
            npi_lib = Path(verdi_home) / "share" / "NPI" / "lib" / "LINUX64"
            if not npi_lib.is_dir():
                npi_lib = Path(verdi_home) / "share" / "NPI" / "lib" / "linux64"
            probe_script = effective_source / "xdebug" / "tools" / "check_npi_toolchain.py"
            if not probe_script.is_file():
                probe_script = repo / "xdebug" / "tools" / "check_npi_toolchain.py"
            if probe_script.is_file() and npi_inc.is_dir() and npi_lib.is_dir():
                cxxflags_parts = [
                    "-std=c++11",
                    f"-I{npi_inc}",
                    f"-I{npi_l1_inc}",
                ]
                ldflags_parts = [
                    f"-L{npi_lib}",
                    f"-Wl,-rpath-link,{npi_lib}",
                    "-lnpiL1",
                    "-lNPI",
                    "-ldl",
                    "-lrt",
                    "-lz",
                ]
                try:
                    if entry.build and entry.build.cxxflags:
                        cxxflags_parts.extend(shlex.split(entry.build.cxxflags))
                    if entry.build and entry.build.ldflags:
                        ldflags_parts.extend(shlex.split(entry.build.ldflags))
                except ValueError as exc:
                    result["npi"] = {
                        "ok": False,
                        "message": f"invalid build cxxflags/ldflags syntax: {exc}",
                    }
                else:
                    cxxflags = shlex.join(cxxflags_parts)
                    ldflags = shlex.join(ldflags_parts)
                    proc = subprocess.run(
                        [
                            sys.executable,
                            str(probe_script),
                            f"--cxx={cxx}",
                            f"--cxxflags={cxxflags}",
                            f"--ldflags={ldflags}",
                        ],
                        text=True,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                        check=False,
                        env=base_env,
                    )
                    result["npi"] = {
                        "ok": proc.returncode == 0,
                        "message": _summarize_abi_output(proc.stdout or proc.stderr),
                    }
            else:
                result["npi"] = {
                    "ok": False,
                    "message": "NPI include/lib directories not found under VERDI_HOME",
                }

        if vcs_home and entry.env.get("XVERIF_XCOV_BACKEND", "ucapi") != "urg":
            header = Path(vcs_home) / "linux64" / "include" / "covdb_user.h"
            probe_script = effective_source / "xcov" / "tools" / "check_ucapi_abi.py"
            if not probe_script.is_file():
                probe_script = repo / "xcov" / "tools" / "check_ucapi_abi.py"
            xcov_src_dir = effective_source / "xcov" / "src"
            if probe_script.is_file() and header.is_file():
                cmd = [
                    sys.executable,
                    str(probe_script),
                    f"--cxx={cxx}",
                    "--header",
                    str(header),
                    "--xcov-src-dir",
                    str(xcov_src_dir),
                ]
                if entry.build and entry.build.cxxflags:
                    cmd.append(f"--cxxflags={entry.build.cxxflags}")
                proc = subprocess.run(
                    cmd,
                    text=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    check=False,
                    env=base_env,
                )
                result["ucapi"] = {
                    "ok": proc.returncode == 0,
                    "message": _summarize_abi_output(proc.stdout or proc.stderr),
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
    verdi_home = entry.env.get("VERDI_HOME")
    vcs_home = entry.env.get("VCS_HOME")
    ucapi_home = entry.env.get("XVERIF_XCOV_UCAPI_HOME")
    ucapi_lib = entry.env.get("XVERIF_XCOV_UCAPI_LIB")
    xcov_backend = entry.env.get("XVERIF_XCOV_BACKEND", "ucapi")
    child_env = build_toolchain_env(
        entry,
        all_entries=config.toolchains.values(),
        repo_root_path=str(repo),
    )

    xdebug_path = Path(entry.xdebug_bin)
    xdebug_ok = xdebug_path.is_file() and os.access(xdebug_path, os.X_OK)
    engine_path = xdebug_path.resolve().parent / "libexec" / "xdebug-engine"
    engine_required = xdebug_ok and _is_elf_binary(xdebug_path)
    engine_ok = (not engine_required) or (
        engine_path.is_file() and os.access(engine_path, os.X_OK)
    )
    xdebug_required = bool(verdi_home)
    xdebug_effective_ok = (not xdebug_required) or (xdebug_ok and engine_ok)

    if xcov_backend == "urg":
        xcov_repo = Path(child_env.get("XVERIF_HOME") or str(repo))
        xcov_path = xcov_repo / "tools" / "xcov"
        xcov_ok = xcov_path.is_file() and os.access(xcov_path, os.X_OK)
        xcov_required = True
    else:
        xcov_path = Path(entry.xcov_bin)
        xcov_ok = xcov_path.is_file() and os.access(xcov_path, os.X_OK)
        xcov_required = bool(vcs_home or ucapi_home or ucapi_lib)
    xcov_effective_ok = (not xcov_required) or xcov_ok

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
            "required": xdebug_required,
        },
        "xcov_bin": {
            "path": str(xcov_path),
            "backend": xcov_backend,
            "executable": xcov_ok,
            "required": xcov_required,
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
            "source_dir_configured": bool(entry.build.source_dir),
            "source_dir_name": Path(entry.build.source_dir).name if entry.build.source_dir else None,
            "patch_configured": bool(entry.build.patch),
            "patch_name": Path(entry.build.patch).name if entry.build.patch else None,
        }
    abi_ok = True
    if check_abi:
        abi = _check_abi_for_entry(entry, repo=repo, base_env=child_env)
        item["abi"] = abi
        abi_ok = all(section.get("ok", False) for section in abi.values())
    item["ok"] = all((xdebug_effective_ok, xcov_effective_ok, verdi_dir_ok, vcs_dir_ok, abi_ok))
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

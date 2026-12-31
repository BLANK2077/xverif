#!/usr/bin/env python3
"""Build isolated per-version xdebug/xcov binaries from XVERIF_TOOLCHAINS_CONFIG."""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from typing import Sequence

_REPO_ROOT = Path(__file__).resolve().parents[1]
_MCP_SRC = _REPO_ROOT / "xverif_mcp" / "src"
if str(_MCP_SRC) not in sys.path:
    sys.path.insert(0, str(_MCP_SRC))

from xverif_loop.toolchains.config import (  # noqa: E402
    ToolchainConfigError,
    ToolchainEntry,
    ToolchainsConfig,
    load_toolchains_config,
)
from xverif_loop.toolchains.env_builder import build_toolchain_env  # noqa: E402
from xverif_loop.toolchains.staging import (  # noqa: E402
    UnsafePatchError,
    stage_source_with_patch,
)


def _git_metadata(source_dir: Path) -> tuple[str, bool]:
    rev_proc = subprocess.run(
        ["git", "-C", str(source_dir), "rev-parse", "--short=12", "HEAD"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    rev = rev_proc.stdout.strip() if rev_proc.returncode == 0 else "unknown"
    status_proc = subprocess.run(
        ["git", "-C", str(source_dir), "status", "--porcelain"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    dirty = bool(status_proc.stdout.strip()) if status_proc.returncode == 0 else False
    return rev or "unknown", dirty


def _preferred_python(base_source: Path) -> str:
    for root in (base_source, _REPO_ROOT):
        cand = root / ".conda-xverif" / "bin" / "python"
        if cand.is_file() and os.access(cand, os.X_OK):
            return str(cand)
    return sys.executable


def _stage_patched_source(source_dir: Path, patch_file: Path, dest_dir: Path) -> str:
    return stage_source_with_patch(source_dir, patch_file, dest_dir)


def _write_manifest(
    *,
    out_dir: Path,
    entry: ToolchainEntry,
    source_dir: Path,
    targets: Sequence[str],
    git_rev: str,
    git_dirty: bool,
    patch_sha256: str | None,
) -> None:
    manifest_path = out_dir / "build_manifest.json"
    merged_targets = list(targets)
    if manifest_path.is_file():
        try:
            previous = json.loads(manifest_path.read_text(encoding="utf-8"))
            prev_targets = previous.get("targets") if isinstance(previous, dict) else None
            if isinstance(prev_targets, list):
                merged_targets = sorted(
                    {t for t in (*prev_targets, *targets) if isinstance(t, str) and t}
                )
        except (OSError, ValueError):
            pass

    schema_path = source_dir / "xdebug" / "specs" / "actions" / "actions.yaml"
    schema_rev = (
        hashlib.sha256(schema_path.read_bytes()).hexdigest()
        if schema_path.is_file()
        else "unknown"
    )
    manifest: dict[str, object] = {
        "schema_version": "xverif-toolchain-build.v1",
        "toolchain_id": entry.key,
        "vcs_version": entry.vcs_version,
        "verdi_version": entry.verdi_version,
        "git_revision": git_rev,
        "git_dirty": git_dirty or bool(patch_sha256),
        "schema_revision": schema_rev,
        "built_at_utc": datetime.datetime.now(datetime.timezone.utc).strftime(
            "%Y-%m-%dT%H:%M:%SZ"
        ),
        "targets": merged_targets,
        "verdi_home_set": bool(entry.env.get("VERDI_HOME")),
        "vcs_home_set": bool(entry.env.get("VCS_HOME")),
    }
    if patch_sha256:
        manifest["patch_sha256"] = patch_sha256
    if entry.build and entry.build.source_dir:
        manifest["source_dir"] = entry.build.source_dir
    if entry.build and entry.build.cxx:
        manifest["cxx"] = entry.build.cxx
    manifest_path.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
    )


def _run_make(
    args: list[str],
    *,
    cwd: Path,
    env: dict[str, str],
    dry_run: bool,
) -> None:
    if dry_run:
        print("DRY-RUN:", " ".join(args), f"(cwd={cwd})")
        return
    proc = subprocess.run(args, cwd=str(cwd), env=env, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"command failed with exit code {proc.returncode}: {' '.join(args)}"
        )


def build_entry(
    entry: ToolchainEntry,
    *,
    config: ToolchainsConfig,
    dist_root: Path,
    targets: tuple[str, ...],
    explicit_targets: bool,
    jobs: int,
    clean_build: bool,
    skip_ucapi_abi_check: bool,
    dry_run: bool,
) -> None:
    base_source = Path(entry.build.source_dir) if (entry.build and entry.build.source_dir) else _REPO_ROOT
    if not base_source.is_dir():
        raise RuntimeError(
            f"source_dir for toolchain '{entry.key}' does not exist: {base_source}"
        )
    out_dir = dist_root / entry.key
    git_rev, git_dirty = _git_metadata(base_source)
    helper_python = _preferred_python(base_source)

    child_env = build_toolchain_env(
        entry,
        all_entries=config.toolchains.values(),
        repo_root_path=str(base_source),
    )

    make_vars = [
        f"TOOLCHAIN_ID={entry.key}",
        f"OUT_DIR={out_dir}",
        f"PYTHON={helper_python}",
        f"XDEBUG_GIT_REVISION_OVERRIDE={git_rev}",
        "LOCAL_MK=",
    ]
    if entry.build and entry.build.cxx:
        make_vars.append(f"CXX={entry.build.cxx}")
    if entry.build and entry.build.cxxflags:
        make_vars.append(f"EXTRA_CXXFLAGS={entry.build.cxxflags}")
    if entry.build and entry.build.ldflags:
        make_vars.append(f"EXTRA_LDFLAGS={entry.build.ldflags}")

    effective_targets: list[str] = []
    for target in targets:
        if target == "xdebug" and not child_env.get("VERDI_HOME"):
            if explicit_targets:
                raise RuntimeError(
                    f"toolchain '{entry.key}' cannot build xdebug because VERDI_HOME is not configured"
                )
            print(f"SKIP xdebug for '{entry.key}': VERDI_HOME is not configured")
            continue
        if target == "xcov" and child_env.get("XVERIF_XCOV_BACKEND") == "urg":
            if not explicit_targets:
                print(
                    f"SKIP C++ xcov for '{entry.key}': XVERIF_XCOV_BACKEND=urg uses repo wrapper"
                )
                continue
        effective_targets.append(target)

    if not effective_targets:
        print(f"NOTE: no buildable targets selected for '{entry.key}'")
        return

    patch_sha256: str | None = None
    with tempfile.TemporaryDirectory(prefix=f"xverif-build-{entry.key}-") as stage_tmp:
        build_source = base_source
        if entry.build and entry.build.patch:
            patch_path = Path(entry.build.patch)
            if dry_run:
                print(
                    f"DRY-RUN: stage {base_source} -> {stage_tmp} and apply patch {patch_path}"
                )
            else:
                build_source = Path(stage_tmp) / "src"
                build_source.mkdir(parents=True, exist_ok=True)
                patch_sha256 = _stage_patched_source(base_source, patch_path, build_source)

        if not dry_run:
            out_dir.mkdir(parents=True, exist_ok=True)

        if "xdebug" in effective_targets:
            xdebug_target_path = Path(entry.xdebug_bin)
            xdebug_vars = list(make_vars)
            if xdebug_target_path != out_dir / "xdebug":
                xdebug_vars.append(f"EXE={xdebug_target_path}")
                xdebug_vars.append(f"LIBEXEC={xdebug_target_path.parent / 'libexec'}")
            if clean_build:
                _run_make(
                    ["make", "-C", str(build_source / "xdebug"), "clean", *xdebug_vars],
                    cwd=build_source,
                    env=child_env,
                    dry_run=dry_run,
                )
            _run_make(
                [
                    "make",
                    f"-j{jobs}",
                    "-C",
                    str(build_source / "xdebug"),
                    "all",
                    *xdebug_vars,
                ],
                cwd=build_source,
                env=child_env,
                dry_run=dry_run,
            )

        if "xcov" in effective_targets:
            xcov_target_path = Path(entry.xcov_bin)
            xcov_vars = list(make_vars)
            if xcov_target_path != out_dir / "xcov":
                xcov_vars.append(f"EXE={xcov_target_path}")
            vcs_home = child_env.get("VCS_HOME", "") or child_env.get("XVERIF_XCOV_UCAPI_HOME", "")
            covdb_header = Path(vcs_home) / "linux64" / "include" / "covdb_user.h" if vcs_home else None
            abi_cxx = (
                entry.build.cxx if (entry.build and entry.build.cxx) else None
            ) or entry.env.get("CXX")
            if not skip_ucapi_abi_check:
                if covdb_header and covdb_header.is_file():
                    abi_cmd = [
                        helper_python,
                        str(build_source / "xcov" / "tools" / "check_ucapi_abi.py"),
                        "--header",
                        str(covdb_header),
                        "--xcov-src-dir",
                        str(build_source / "xcov" / "src"),
                    ]
                    if abi_cxx:
                        abi_cmd.append(f"--cxx={abi_cxx}")
                    if entry.build and entry.build.cxxflags:
                        abi_cmd.append(f"--cxxflags={entry.build.cxxflags}")
                    _run_make(abi_cmd, cwd=build_source, env=child_env, dry_run=dry_run)
                elif vcs_home:
                    print(
                        f"WARNING: covdb_user.h not found under VCS_HOME/XVERIF_XCOV_UCAPI_HOME for '{entry.key}'; "
                        "skipping UCAPI ABI pre-check",
                        file=sys.stderr,
                    )
            if clean_build:
                _run_make(
                    ["make", "-C", str(build_source / "xcov"), "clean", *xcov_vars],
                    cwd=build_source,
                    env=child_env,
                    dry_run=dry_run,
                )
            _run_make(
                [
                    "make",
                    f"-j{jobs}",
                    "-C",
                    str(build_source / "xcov"),
                    "all",
                    *xcov_vars,
                ],
                cwd=build_source,
                env=child_env,
                dry_run=dry_run,
            )

        if not dry_run:
            manifest_dirs: dict[Path, list[str]] = {out_dir.resolve(): list(effective_targets)}
            if "xdebug" in effective_targets:
                xdebug_dir = Path(entry.xdebug_bin).resolve().parent
                if xdebug_dir != out_dir.resolve():
                    manifest_dirs.setdefault(xdebug_dir, []).append("xdebug")
            if "xcov" in effective_targets:
                xcov_dir = Path(entry.xcov_bin).resolve().parent
                if xcov_dir != out_dir.resolve():
                    manifest_dirs.setdefault(xcov_dir, []).append("xcov")
            for target_dir, target_list in manifest_dirs.items():
                target_dir.mkdir(parents=True, exist_ok=True)
                _write_manifest(
                    out_dir=target_dir,
                    entry=entry,
                    source_dir=build_source,
                    targets=target_list,
                    git_rev=git_rev,
                    git_dirty=git_dirty,
                    patch_sha256=patch_sha256,
                )


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build isolated per-version xdebug/xcov toolchains into a unified dist directory."
    )
    parser.add_argument("--config", default=None, help="Toolchains JSON file path or inline JSON.")
    parser.add_argument("--dist-root", default=None, help="Override unified output root directory.")
    parser.add_argument(
        "--only",
        action="append",
        default=[],
        help="Build only specific toolchain key(s) (repeatable).",
    )
    parser.add_argument(
        "--targets",
        default=None,
        help="Comma-separated targets to build: xdebug, xcov (default: xdebug,xcov).",
    )
    parser.add_argument("-j", "--jobs", type=int, default=max(1, min(os.cpu_count() or 1, 8)))
    parser.add_argument("--clean-build", action="store_true", help="Clean per-toolchain build dir before building.")
    parser.add_argument("--skip-ucapi-abi-check", action="store_true", help="Skip UCAPI header ABI verification.")
    parser.add_argument("--dry-run", action="store_true", help="Print build commands without executing.")
    ns = parser.parse_args(argv)

    explicit_targets = ns.targets is not None
    targets_spec = ns.targets if ns.targets is not None else "xdebug,xcov"
    raw_targets = tuple(t.strip() for t in targets_spec.split(",") if t.strip())
    if not raw_targets or any(t not in {"xdebug", "xcov"} for t in raw_targets):
        print("ERROR: --targets must be a comma-separated subset of xdebug,xcov", file=sys.stderr)
        return 2

    load_env = dict(os.environ)
    if ns.dist_root:
        load_env["XVERIF_DIST_DIR"] = ns.dist_root
    try:
        config = load_toolchains_config(
            environ=load_env,
            config_value=ns.config,
            repo_root_path=str(_REPO_ROOT),
        )
    except ToolchainConfigError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    if config is None:
        print("ERROR: set XVERIF_TOOLCHAINS_CONFIG or pass --config", file=sys.stderr)
        return 2

    selected_keys = list(ns.only) if ns.only else list(config.toolchains.keys())
    missing = [k for k in selected_keys if k not in config.toolchains]
    if missing:
        print(f"ERROR: unknown toolchain key(s): {', '.join(missing)}", file=sys.stderr)
        return 2

    dist_root = Path(os.path.abspath(os.path.expanduser(ns.dist_root))) if ns.dist_root else Path(config.dist_root)
    for key in selected_keys:
        entry = config.toolchains[key]
        print(f"==> Building toolchain {key} -> {dist_root / key}")
        try:
            build_entry(
                entry,
                config=config,
                dist_root=dist_root,
                targets=raw_targets,
                explicit_targets=explicit_targets,
                jobs=max(1, ns.jobs),
                clean_build=ns.clean_build,
                skip_ucapi_abi_check=ns.skip_ucapi_abi_check,
                dry_run=ns.dry_run,
            )
        except (Exception, UnsafePatchError) as exc:
            print(f"ERROR building toolchain {key}: {exc}", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

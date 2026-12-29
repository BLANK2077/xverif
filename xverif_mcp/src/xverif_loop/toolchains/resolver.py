"""Toolchain selection, fallback warning, and preflight validation."""

from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import Path
from typing import Any, Mapping

from xverif_loop.config import repo_root
from xverif_loop.toolchains.config import ToolchainEntry, ToolchainsConfig
from xverif_loop.toolchains.detector import (
    DetectedVersionInfo,
    detect_daidir_version,
    detect_fsdb_version,
    detect_vdb_version,
)
from xverif_loop.toolchains.env_builder import build_toolchain_env

Json = dict[str, Any]


class ToolchainResolutionError(RuntimeError):
    """Structured failure when a toolchain cannot be resolved or preflighted."""

    def __init__(self, code: str, message: str, **details: Any) -> None:
        self.code = code
        self.message = message
        self.details = dict(details)
        super().__init__(message)

    def to_error_response(self) -> Json:
        error: Json = {
            "code": self.code,
            "message": self.message,
            "error_layer": "toolchain_router",
        }
        error.update(self.details)
        return {"ok": False, "error": error}


@dataclass(frozen=True)
class ResolvedToolchain:
    key: str
    entry: ToolchainEntry
    backend: str
    tool_bin: str
    env: dict[str, str]
    match_mode: str
    detected: Json
    warnings: tuple[str, ...] = ()
    build_manifest: Json | None = None

    def public_summary(self, *, verbose: bool = False) -> Json:
        summary: Json = {
            "key": self.key,
            "vcs_version": self.entry.vcs_version,
            "verdi_version": self.entry.verdi_version,
            "match_mode": self.match_mode,
            "detected": self.detected,
        }
        if self.warnings:
            summary["warnings"] = list(self.warnings)
        if verbose:
            summary["tool_bin"] = self.tool_bin
            if self.build_manifest is not None:
                summary["build_manifest"] = self.build_manifest
        return summary


def _is_elf_binary(path: Path) -> bool:
    try:
        with path.open("rb") as fh:
            return fh.read(4) == b"\x7fELF"
    except OSError:
        return False


def _read_build_manifest(tool_bin: str) -> Json | None:
    manifest_path = Path(tool_bin).resolve().parent / "build_manifest.json"
    if not manifest_path.is_file():
        return None
    try:
        raw = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    if not isinstance(raw, dict):
        return None
    allowed = (
        "schema_version",
        "toolchain_id",
        "git_revision",
        "git_dirty",
        "schema_revision",
        "built_at_utc",
        "patch_sha256",
        "targets",
    )
    return {k: raw[k] for k in allowed if k in raw}


def _select_candidate(
    candidates: list[ToolchainEntry],
    *,
    preferred_key: str | None,
    default_key: str | None,
    reason: str,
    warnings: list[str],
    detected_summary: Json,
    available: list[str],
    allow_default_tiebreak: bool = True,
) -> ToolchainEntry:
    if len(candidates) == 1:
        return candidates[0]
    if preferred_key:
        for entry in candidates:
            if entry.key == preferred_key:
                warnings.append(
                    f"Multiple configured toolchains match {reason}; selected exact key '{entry.key}'."
                )
                return entry
    if allow_default_tiebreak and default_key:
        for entry in candidates:
            if entry.key == default_key:
                warnings.append(
                    f"Multiple configured toolchains match {reason}; selected default toolchain '{entry.key}'."
                )
                return entry
    raise ToolchainResolutionError(
        "TOOLCHAIN_AMBIGUOUS",
        f"multiple configured toolchains match {reason}: "
        + ", ".join(sorted(e.key for e in candidates)),
        detected=detected_summary,
        candidates=sorted(e.key for e in candidates),
        available_toolchains=available,
        warnings=list(warnings),
    )


def _resolve_tool_bin(
    entry: ToolchainEntry,
    *,
    backend: str,
    child_env: Mapping[str, str],
    repo_root_path: str | None,
) -> str:
    if backend == "xdebug":
        return entry.xdebug_bin
    if backend == "xcov":
        xcov_backend = child_env.get("XVERIF_XCOV_BACKEND", "ucapi")
        if xcov_backend not in {"ucapi", "urg"}:
            raise ToolchainResolutionError(
                "TOOLCHAIN_CONFIG_ERROR",
                f"unsupported XVERIF_XCOV_BACKEND value {xcov_backend!r} for toolchain '{entry.key}'; "
                "expected 'ucapi' or 'urg'",
                toolchain=entry.key,
                backend=backend,
            )
        if xcov_backend == "urg":
            resolved_repo = child_env.get("XVERIF_HOME") or repo_root_path or repo_root()
            return os.path.join(resolved_repo, "tools", "xcov")
        return entry.xcov_bin
    raise ValueError(f"unsupported toolchain backend: {backend}")


def _preflight_binary(
    tool_bin: str,
    *,
    backend: str,
    entry: ToolchainEntry,
    detected_summary: Json,
    warnings: list[str],
) -> None:
    binary_path = Path(tool_bin)
    if not binary_path.is_file() or not os.access(binary_path, os.X_OK):
        raise ToolchainResolutionError(
            "TOOLCHAIN_BINARY_MISSING",
            f"configured {backend} binary for toolchain '{entry.key}' is missing or not executable "
            f"({binary_path.name}); rebuild with tools/build_toolchains.py or run tools/xverif-toolchain-doctor",
            toolchain=entry.key,
            backend=backend,
            tool_bin_name=binary_path.name,
            detected=detected_summary,
            warnings=list(warnings),
        )
    if backend == "xdebug" and _is_elf_binary(binary_path):
        engine_path = binary_path.resolve().parent / "libexec" / "xdebug-engine"
        if not engine_path.is_file() or not os.access(engine_path, os.X_OK):
            raise ToolchainResolutionError(
                "TOOLCHAIN_BINARY_MISSING",
                f"xdebug-engine companion binary for toolchain '{entry.key}' is missing or not executable "
                "(libexec/xdebug-engine); rebuild with tools/build_toolchains.py",
                toolchain=entry.key,
                backend=backend,
                tool_bin_name=binary_path.name,
                engine_bin_name="libexec/xdebug-engine",
                detected=detected_summary,
                warnings=list(warnings),
            )


def _finalize_resolution(
    entry: ToolchainEntry,
    *,
    config: ToolchainsConfig,
    backend: str,
    match_mode: str,
    detected_summary: Json,
    warnings: list[str],
    base_env: Mapping[str, str] | None,
    repo_root_path: str | None,
    check_binary: bool,
) -> ResolvedToolchain:
    child_env = build_toolchain_env(
        entry,
        base_env=base_env,
        all_entries=config.toolchains.values(),
        repo_root_path=repo_root_path,
    )
    tool_bin = _resolve_tool_bin(
        entry,
        backend=backend,
        child_env=child_env,
        repo_root_path=repo_root_path,
    )
    if check_binary:
        _preflight_binary(
            tool_bin,
            backend=backend,
            entry=entry,
            detected_summary=detected_summary,
            warnings=warnings,
        )
    manifest = _read_build_manifest(tool_bin)
    return ResolvedToolchain(
        key=entry.key,
        entry=entry,
        backend=backend,
        tool_bin=tool_bin,
        env=child_env,
        match_mode=match_mode,
        detected=detected_summary,
        warnings=tuple(warnings),
        build_manifest=manifest,
    )


def resolve_toolchain_for_session(
    *,
    config: ToolchainsConfig,
    backend: str,
    fsdb: str | None = None,
    daidir: str | None = None,
    vdb: str | None = None,
    explicit_toolchain: str | None = None,
    base_env: Mapping[str, str] | None = None,
    repo_root_path: str | None = None,
    check_binary: bool = True,
    allow_explicit_toolchain: bool = True,
) -> ResolvedToolchain:
    """Resolve toolchain profile, binary, env, and warnings for one session/resource."""
    available = sorted(config.toolchains.keys())
    warnings: list[str] = []

    if explicit_toolchain is not None:
        if not isinstance(explicit_toolchain, str) or not explicit_toolchain.strip():
            raise ToolchainResolutionError(
                "INVALID_TOOLCHAIN",
                "toolchain must be a non-empty string",
                available_toolchains=available,
            )
        entry = config.toolchains.get(explicit_toolchain)
        if entry is None:
            raise ToolchainResolutionError(
                "TOOLCHAIN_NOT_FOUND",
                f"requested toolchain '{explicit_toolchain}' is not configured",
                requested_toolchain=explicit_toolchain,
                available_toolchains=available,
            )
        return _finalize_resolution(
            entry,
            config=config,
            backend=backend,
            match_mode="explicit",
            detected_summary={"primary": {"source_kind": "explicit", "key": explicit_toolchain}},
            warnings=warnings,
            base_env=base_env,
            repo_root_path=repo_root_path,
            check_binary=check_binary,
        )

    primary: DetectedVersionInfo | None = None
    secondary: DetectedVersionInfo | None = None

    if backend == "xdebug":
        if daidir:
            primary = detect_daidir_version(daidir)
            if fsdb:
                secondary = detect_fsdb_version(fsdb)
                if secondary.exists:
                    if (
                        primary.vcs_version
                        and secondary.vcs_version
                        and primary.vcs_version != secondary.vcs_version
                    ):
                        warnings.append(
                            f"daidir VCS version ({primary.vcs_version}) differs from "
                            f"fsdb VCS version ({secondary.vcs_version}); routing with daidir version."
                        )
                    if (
                        primary.verdi_version
                        and secondary.verdi_version
                        and primary.verdi_version != secondary.verdi_version
                    ):
                        warnings.append(
                            f"daidir Verdi version ({primary.verdi_version}) differs from "
                            f"fsdb Verdi version ({secondary.verdi_version}); routing with daidir version."
                        )
        elif fsdb:
            primary = detect_fsdb_version(fsdb)
    elif backend == "xcov":
        if vdb:
            primary = detect_vdb_version(vdb)
    else:
        raise ValueError(f"unsupported toolchain backend: {backend}")

    if primary is None:
        return resolve_toolchain_for_one_shot(
            config=config,
            backend=backend,
            base_env=base_env,
            repo_root_path=repo_root_path,
            check_binary=check_binary,
        )

    detected_summary: Json = {"primary": primary.to_public_dict()}
    if secondary is not None:
        detected_summary["secondary"] = secondary.to_public_dict()

    if not primary.exists:
        resource_name = os.path.basename(primary.path or "") or primary.source_kind
        raise ToolchainResolutionError(
            "RESOURCE_NOT_FOUND",
            f"target {primary.source_kind} does not exist: {resource_name}",
            resource_name=resource_name,
            detected=detected_summary,
            available_toolchains=available,
            warnings=list(warnings),
        )

    vcs = primary.vcs_version
    verdi = primary.verdi_version
    merged_sources: dict[str, str] = {}
    if secondary is not None and secondary.exists:
        if vcs is None and secondary.vcs_version is not None:
            vcs = secondary.vcs_version
            merged_sources["vcs_version"] = secondary.source_kind
        if verdi is None and secondary.verdi_version is not None:
            verdi = secondary.verdi_version
            merged_sources["verdi_version"] = secondary.source_kind
    if merged_sources:
        detected_summary["complemented_from_secondary"] = merged_sources
    entries = list(config.toolchains.values())

    if vcs and verdi:
        exact_pair = [
            e for e in entries if e.vcs_version == vcs and e.verdi_version == verdi
        ]
        if exact_pair:
            chosen = _select_candidate(
                exact_pair,
                preferred_key=vcs if vcs == verdi else None,
                default_key=config.default,
                reason=f"VCS/Verdi pair ({vcs}, {verdi})",
                warnings=warnings,
                detected_summary=detected_summary,
                available=available,
                allow_default_tiebreak=False,
            )
            return _finalize_resolution(
                chosen,
                config=config,
                backend=backend,
                match_mode="exact_pair",
                detected_summary=detected_summary,
                warnings=warnings,
                base_env=base_env,
                repo_root_path=repo_root_path,
                check_binary=check_binary,
            )

        warnings.append(
            f"Detected VCS/Verdi pair (vcs={vcs}, verdi={verdi}) is not configured "
            f"in toolchains; attempting fallback match using VCS version '{vcs}'."
        )
        vcs_matches = [e for e in entries if e.vcs_version == vcs]
        if vcs_matches:
            chosen = _select_candidate(
                vcs_matches,
                preferred_key=vcs,
                default_key=config.default,
                reason=f"VCS version '{vcs}'",
                warnings=warnings,
                detected_summary=detected_summary,
                available=available,
            )
            return _finalize_resolution(
                chosen,
                config=config,
                backend=backend,
                match_mode="vcs_fallback",
                detected_summary=detected_summary,
                warnings=warnings,
                base_env=base_env,
                repo_root_path=repo_root_path,
                check_binary=check_binary,
            )
        raise ToolchainResolutionError(
            "TOOLCHAIN_NOT_FOUND",
            f"no configured toolchain matches VCS/Verdi pair (vcs={vcs}, verdi={verdi}) "
            f"or VCS version '{vcs}'",
            detected=detected_summary,
            available_toolchains=available,
            warnings=list(warnings),
        )

    if vcs:
        vcs_matches = [e for e in entries if e.vcs_version == vcs]
        if vcs_matches:
            chosen = _select_candidate(
                vcs_matches,
                preferred_key=vcs,
                default_key=config.default,
                reason=f"VCS version '{vcs}'",
                warnings=warnings,
                detected_summary=detected_summary,
                available=available,
            )
            return _finalize_resolution(
                chosen,
                config=config,
                backend=backend,
                match_mode="vcs_only",
                detected_summary=detected_summary,
                warnings=warnings,
                base_env=base_env,
                repo_root_path=repo_root_path,
                check_binary=check_binary,
            )
        raise ToolchainResolutionError(
            "TOOLCHAIN_NOT_FOUND",
            f"no configured toolchain matches detected VCS version '{vcs}'",
            detected=detected_summary,
            available_toolchains=available,
            warnings=list(warnings),
        )

    if verdi:
        verdi_matches = [e for e in entries if e.verdi_version == verdi]
        if verdi_matches:
            chosen = _select_candidate(
                verdi_matches,
                preferred_key=verdi,
                default_key=config.default,
                reason=f"Verdi version '{verdi}'",
                warnings=warnings,
                detected_summary=detected_summary,
                available=available,
            )
            return _finalize_resolution(
                chosen,
                config=config,
                backend=backend,
                match_mode="verdi_only",
                detected_summary=detected_summary,
                warnings=warnings,
                base_env=base_env,
                repo_root_path=repo_root_path,
                check_binary=check_binary,
            )
        raise ToolchainResolutionError(
            "TOOLCHAIN_NOT_FOUND",
            f"no configured toolchain matches detected Verdi version '{verdi}'",
            detected=detected_summary,
            available_toolchains=available,
            warnings=list(warnings),
        )

    if config.default is not None:
        warnings.append(
            f"Could not detect VCS/Verdi version from {primary.source_kind}; "
            f"falling back to configured default toolchain '{config.default}'."
        )
        return _finalize_resolution(
            config.toolchains[config.default],
            config=config,
            backend=backend,
            match_mode="default_fallback",
            detected_summary=detected_summary,
            warnings=warnings,
            base_env=base_env,
            repo_root_path=repo_root_path,
            check_binary=check_binary,
        )

    hint = (
        "specify toolchain explicitly or set 'default'"
        if allow_explicit_toolchain
        else "set 'default' in toolchains config"
    )
    raise ToolchainResolutionError(
        "TOOLCHAIN_VERSION_UNDETECTED",
        f"could not detect VCS/Verdi version from {primary.source_kind} and no "
        f"default toolchain is configured; {hint}",
        detected=detected_summary,
        available_toolchains=available,
        warnings=list(warnings),
    )


def resolve_toolchain_for_one_shot(
    *,
    config: ToolchainsConfig,
    backend: str,
    base_env: Mapping[str, str] | None = None,
    repo_root_path: str | None = None,
    check_binary: bool = True,
) -> ResolvedToolchain:
    """Resolve toolchain for resource-free requests (actions, schema, help)."""
    available = sorted(config.toolchains.keys())
    warnings: list[str] = []
    if config.default is not None:
        entry = config.toolchains[config.default]
    elif len(config.toolchains) == 1:
        entry = next(iter(config.toolchains.values()))
    else:
        raise ToolchainResolutionError(
            "TOOLCHAIN_DEFAULT_REQUIRED",
            "multiple toolchains are configured; set 'default' in toolchains config "
            "for resource-free requests",
            available_toolchains=available,
        )
    return _finalize_resolution(
        entry,
        config=config,
        backend=backend,
        match_mode="default_one_shot",
        detected_summary={"primary": {"source_kind": "none"}},
        warnings=warnings,
        base_env=base_env,
        repo_root_path=repo_root_path,
        check_binary=check_binary,
    )

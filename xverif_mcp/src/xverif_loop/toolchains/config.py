"""Strict parser and validator for XVERIF_TOOLCHAINS_CONFIG."""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
from typing import Any, Mapping

from xverif_loop.config import repo_root
from xverif_loop.toolchains.detector import normalize_version

SCHEMA_VERSION = "xverif-toolchains.v1"
CONFIG_ENV = "XVERIF_TOOLCHAINS_CONFIG"
DIST_DIR_ENV = "XVERIF_DIST_DIR"

_KEY_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]{0,127}$")
_ENV_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_RESERVED_ENV_VARS = frozenset({
    "XVERIF_LSF_CLI_ENTRY_DIR",
    "XVERIF_LSF_CLI_LOADED_CONFIG_PATH",
    "XVERIF_LSF_CLI_CONFIG_FINGERPRINT",
    "XVERIF_LSF_ENV_KEYS",
    "XVERIF_LSF_ENV_FINGERPRINT",
    "XVERIF_LSF_ENV_VERIFIED_FINGERPRINT",
    "XVERIF_LOOP_BACKEND",
    CONFIG_ENV,
})
_TOP_LEVEL_KEYS = frozenset({
    "schema_version",
    "dist_root",
    "default",
    "toolchains",
})
_ENTRY_KEYS = frozenset({
    "vcs_version",
    "verdi_version",
    "env",
    "xdebug_bin",
    "xcov_bin",
    "build",
})
_BUILD_KEYS = frozenset({
    "cxx",
    "cxxflags",
    "ldflags",
    "source_dir",
    "patch",
})
_NON_EMPTY_ENV_VARS = frozenset({
    "VERDI_HOME",
    "VCS_HOME",
    "NOVAS_HOME",
    "XVERIF_HOME",
    "XVERIF_XCOV_VERDI_HOME",
    "XVERIF_XCOV_BACKEND",
    "XVERIF_XCOV_UCAPI_LIB",
    "XVERIF_XCOV_UCAPI_HOME",
})
_VALID_XCOV_BACKENDS = frozenset({"ucapi", "urg"})


class ToolchainConfigError(ValueError):
    """Raised when XVERIF_TOOLCHAINS_CONFIG is malformed or unsafe."""


@dataclass(frozen=True)
class ToolchainBuildSpec:
    cxx: str | None = None
    cxxflags: str | None = None
    ldflags: str | None = None
    source_dir: str | None = None
    patch: str | None = None


@dataclass(frozen=True)
class ToolchainEntry:
    key: str
    vcs_version: str
    verdi_version: str
    env: dict[str, str]
    xdebug_bin: str
    xcov_bin: str
    build: ToolchainBuildSpec | None = None


@dataclass(frozen=True)
class ToolchainsConfig:
    schema_version: str
    source: str
    fingerprint: str
    dist_root: str
    default: str | None
    toolchains: dict[str, ToolchainEntry]


def _reject_duplicate_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ToolchainConfigError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def _strict_loads(text: str) -> object:
    def reject_constant(value: str) -> None:
        raise ToolchainConfigError(f"non-finite JSON constant is forbidden: {value}")

    return json.loads(
        text,
        parse_constant=reject_constant,
        object_pairs_hook=_reject_duplicate_pairs,
    )


def _non_empty_str(value: object, field: str) -> str:
    if type(value) is not str or not value or value != value.strip() or "\x00" in value:
        raise ToolchainConfigError(
            f"{field} must be a non-empty string without surrounding whitespace or NUL"
        )
    return value


def _optional_str(value: object, field: str, *, allow_empty: bool = False) -> str | None:
    if value is None:
        return None
    if type(value) is not str or "\x00" in value:
        raise ToolchainConfigError(f"{field} must be a string without NUL")
    if not allow_empty and (not value or value != value.strip()):
        raise ToolchainConfigError(
            f"{field} must be a non-empty string without surrounding whitespace"
        )
    return value


def _resolve_path(raw: str, base_dir: Path) -> str:
    expanded = Path(os.path.expanduser(raw))
    if not expanded.is_absolute():
        expanded = base_dir / expanded
    return os.path.abspath(str(expanded))


def _validate_env_map(value: object, key: str) -> dict[str, str]:
    if type(value) is not dict or not value:
        raise ToolchainConfigError(f"toolchains.{key}.env must be a non-empty object")
    env: dict[str, str] = {}
    for name, raw in value.items():
        if type(name) is not str or not _ENV_NAME_RE.fullmatch(name):
            raise ToolchainConfigError(
                f"toolchains.{key}.env has invalid variable name: {name!r}"
            )
        if name in _RESERVED_ENV_VARS:
            raise ToolchainConfigError(
                f"toolchains.{key}.env cannot set reserved variable: {name}"
            )
        if type(raw) is not str or "\x00" in raw:
            raise ToolchainConfigError(
                f"toolchains.{key}.env.{name} must be a string without NUL"
            )
        if name in _NON_EMPTY_ENV_VARS and (not raw or raw != raw.strip()):
            raise ToolchainConfigError(
                f"toolchains.{key}.env.{name} must be a non-empty string without surrounding whitespace"
            )
        if name == "XVERIF_XCOV_BACKEND" and raw not in _VALID_XCOV_BACKENDS:
            raise ToolchainConfigError(
                f"toolchains.{key}.env.XVERIF_XCOV_BACKEND must be one of "
                f"{sorted(_VALID_XCOV_BACKENDS)}, got {raw!r}"
            )
        env[name] = raw
    if not (env.get("VERDI_HOME") or env.get("VCS_HOME")):
        raise ToolchainConfigError(
            f"toolchains.{key}.env must specify at least VERDI_HOME or VCS_HOME"
        )
    return env


def _validate_build_spec(
    value: object,
    key: str,
    base_dir: Path,
) -> ToolchainBuildSpec | None:
    if value is None:
        return None
    if type(value) is not dict:
        raise ToolchainConfigError(f"toolchains.{key}.build must be an object")
    unknown = sorted(set(value) - _BUILD_KEYS)
    if unknown:
        raise ToolchainConfigError(
            f"unknown fields in toolchains.{key}.build: {', '.join(unknown)}"
        )
    cxx = _optional_str(value.get("cxx"), f"toolchains.{key}.build.cxx")
    cxxflags = _optional_str(
        value.get("cxxflags"),
        f"toolchains.{key}.build.cxxflags",
        allow_empty=True,
    )
    ldflags = _optional_str(
        value.get("ldflags"),
        f"toolchains.{key}.build.ldflags",
        allow_empty=True,
    )
    raw_source = _optional_str(
        value.get("source_dir"),
        f"toolchains.{key}.build.source_dir",
    )
    raw_patch = _optional_str(
        value.get("patch"),
        f"toolchains.{key}.build.patch",
    )
    source_dir = _resolve_path(raw_source, base_dir) if raw_source else None
    patch = _resolve_path(raw_patch, base_dir) if raw_patch else None
    return ToolchainBuildSpec(
        cxx=cxx,
        cxxflags=cxxflags,
        ldflags=ldflags,
        source_dir=source_dir,
        patch=patch,
    )


def _parse_document(
    text: str,
    *,
    source: str,
    base_dir: Path,
    environ: Mapping[str, str],
    repo_root_path: str,
) -> ToolchainsConfig:
    try:
        document = _strict_loads(text)
    except (TypeError, ValueError) as exc:
        raise ToolchainConfigError(f"invalid toolchains JSON ({source}): {exc}") from exc
    if type(document) is not dict:
        raise ToolchainConfigError(f"toolchains config must be one JSON object ({source})")

    unknown_top = sorted(set(document) - _TOP_LEVEL_KEYS)
    if unknown_top:
        raise ToolchainConfigError(
            f"unknown top-level toolchains config fields: {', '.join(unknown_top)}"
        )

    schema_version = document.get("schema_version")
    if schema_version != SCHEMA_VERSION:
        raise ToolchainConfigError(
            f"toolchains config schema_version must be {SCHEMA_VERSION!r}, "
            f"got {schema_version!r}"
        )

    env_dist = environ.get(DIST_DIR_ENV)
    raw_dist = _optional_str(document.get("dist_root"), "dist_root")
    if env_dist is not None:
        if not env_dist or env_dist != env_dist.strip() or "\x00" in env_dist:
            raise ToolchainConfigError(
                f"{DIST_DIR_ENV} must be a non-empty path without surrounding whitespace"
            )
        dist_root = os.path.abspath(os.path.expanduser(env_dist))
    elif raw_dist is not None:
        dist_root = _resolve_path(raw_dist, base_dir)
    else:
        dist_root = os.path.abspath(os.path.join(repo_root_path, "dist"))

    raw_toolchains = document.get("toolchains")
    if type(raw_toolchains) is not dict or not raw_toolchains:
        raise ToolchainConfigError("toolchains must be a non-empty object")

    entries: dict[str, ToolchainEntry] = {}
    for key, raw_entry in raw_toolchains.items():
        if type(key) is not str or not _KEY_RE.fullmatch(key) or ".." in key:
            raise ToolchainConfigError(
                f"invalid toolchain key {key!r}; expected safe version/profile identifier"
            )
        if type(raw_entry) is not dict:
            raise ToolchainConfigError(f"toolchains.{key} must be an object")
        unknown_entry = sorted(set(raw_entry) - _ENTRY_KEYS)
        if unknown_entry:
            raise ToolchainConfigError(
                f"unknown fields in toolchains.{key}: {', '.join(unknown_entry)}"
            )
        raw_vcs = _optional_str(
            raw_entry.get("vcs_version"),
            f"toolchains.{key}.vcs_version",
        )
        raw_verdi = _optional_str(
            raw_entry.get("verdi_version"),
            f"toolchains.{key}.verdi_version",
        )
        vcs_version = normalize_version(raw_vcs if raw_vcs is not None else key)
        verdi_version = normalize_version(raw_verdi if raw_verdi is not None else key)
        if not vcs_version or not verdi_version:
            raise ToolchainConfigError(
                f"toolchains.{key} resolved to an empty vcs_version or verdi_version"
            )
        env = _validate_env_map(raw_entry.get("env"), key)
        raw_xdebug_bin = _optional_str(
            raw_entry.get("xdebug_bin"),
            f"toolchains.{key}.xdebug_bin",
        )
        raw_xcov_bin = _optional_str(
            raw_entry.get("xcov_bin"),
            f"toolchains.{key}.xcov_bin",
        )
        xdebug_bin = (
            _resolve_path(raw_xdebug_bin, base_dir)
            if raw_xdebug_bin
            else os.path.join(dist_root, key, "xdebug")
        )
        xcov_bin = (
            _resolve_path(raw_xcov_bin, base_dir)
            if raw_xcov_bin
            else os.path.join(dist_root, key, "xcov")
        )
        build = _validate_build_spec(raw_entry.get("build"), key, base_dir)
        entries[key] = ToolchainEntry(
            key=key,
            vcs_version=vcs_version,
            verdi_version=verdi_version,
            env=env,
            xdebug_bin=xdebug_bin,
            xcov_bin=xcov_bin,
            build=build,
        )

    default_key = _optional_str(document.get("default"), "default")
    if default_key is not None and default_key not in entries:
        raise ToolchainConfigError(
            f"default toolchain {default_key!r} is not defined in toolchains"
        )

    canonical_payload = json.dumps(
        {
            "source": source,
            "dist_root": dist_root,
            "default": default_key,
            "toolchains": {
                k: {
                    "vcs_version": v.vcs_version,
                    "verdi_version": v.verdi_version,
                    "env": v.env,
                    "xdebug_bin": v.xdebug_bin,
                    "xcov_bin": v.xcov_bin,
                    "source_dir": v.build.source_dir if v.build else None,
                }
                for k, v in sorted(entries.items())
            },
        },
        sort_keys=True,
        separators=(",", ":"),
    )
    fingerprint = hashlib.sha256(canonical_payload.encode("utf-8")).hexdigest()
    return ToolchainsConfig(
        schema_version=SCHEMA_VERSION,
        source=source,
        fingerprint=fingerprint,
        dist_root=dist_root,
        default=default_key,
        toolchains=entries,
    )


def load_toolchains_config(
    environ: Mapping[str, str] | None = None,
    *,
    repo_root_path: str | None = None,
    config_value: str | None = None,
) -> ToolchainsConfig | None:
    """Load XVERIF_TOOLCHAINS_CONFIG (file path or inline JSON), or None if unset."""
    env = os.environ if environ is None else environ
    raw = env.get(CONFIG_ENV) if config_value is None else config_value
    if raw is None:
        return None
    if not raw or not raw.strip() or "\x00" in raw:
        raise ToolchainConfigError(
            f"{CONFIG_ENV} must be a JSON file path or inline JSON object"
        )
    resolved_repo = repo_root_path or env.get("XVERIF_HOME") or repo_root()
    stripped = raw.strip()
    if stripped.startswith("{"):
        return _parse_document(
            stripped,
            source="<inline>",
            base_dir=Path(resolved_repo),
            environ=env,
            repo_root_path=resolved_repo,
        )
    path = Path(os.path.abspath(os.path.expanduser(stripped)))
    if not path.is_file():
        raise ToolchainConfigError(f"toolchains config file not found: {path}")
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        raise ToolchainConfigError(
            f"cannot read toolchains config file {path}: {exc}"
        ) from exc
    return _parse_document(
        text,
        source=str(path),
        base_dir=path.parent,
        environ=env,
        repo_root_path=resolved_repo,
    )


def toolchains_config_fingerprint(
    environ: Mapping[str, str] | None = None,
    *,
    repo_root_path: str | None = None,
) -> str | None:
    """Return the canonical fingerprint of active toolchains config, or None."""
    cfg = load_toolchains_config(environ, repo_root_path=repo_root_path)
    return None if cfg is None else cfg.fingerprint

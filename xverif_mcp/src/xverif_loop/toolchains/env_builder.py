"""Sanitized per-session environment construction for multi-version EDA toolchains."""

from __future__ import annotations

import os
from pathlib import Path
from typing import Iterable, Mapping, Sequence

from xverif_loop.config import repo_root
from xverif_loop.env_config import (
    ENV_FINGERPRINT_ENV,
    ENV_KEYS_ENV,
    observed_environment_fingerprint,
)
from xverif_loop.toolchains.config import ToolchainEntry

_EDA_HOME_VARS = (
    "VERDI_HOME",
    "VCS_HOME",
    "NOVAS_HOME",
    "XVERIF_XCOV_UCAPI_LIB",
    "XVERIF_XCOV_UCAPI_HOME",
)
_TOOLCHAIN_VERIFIED_VARS = (
    "VERDI_HOME",
    "VCS_HOME",
    "NOVAS_HOME",
    "XVERIF_HOME",
    "XVERIF_XCOV_BACKEND",
    "XVERIF_XCOV_UCAPI_LIB",
    "XVERIF_XCOV_UCAPI_HOME",
)


def _norm_prefix(raw: str | None) -> str | None:
    if not raw or not raw.strip():
        return None
    return os.path.normpath(raw.strip())


def _is_under_any_prefix(path_entry: str, prefixes: tuple[str, ...]) -> bool:
    if not path_entry:
        return False
    normed = os.path.normpath(path_entry)
    for prefix in prefixes:
        if normed == prefix or normed.startswith(prefix + os.sep):
            return True
    return False


def _dedupe_path_entries(entries: Iterable[str]) -> list[str]:
    seen: set[str] = set()
    result: list[str] = []
    for raw in entries:
        item = raw.strip()
        if not item:
            continue
        normed = os.path.normpath(item)
        if normed in seen:
            continue
        seen.add(normed)
        result.append(item)
    return result


def _strip_stale_paths(raw_path: str, stale_prefixes: tuple[str, ...]) -> list[str]:
    if not raw_path:
        return []
    kept: list[str] = []
    for part in raw_path.split(os.pathsep):
        if not part:
            continue
        if stale_prefixes and _is_under_any_prefix(part, stale_prefixes):
            continue
        kept.append(part)
    return kept


def _verdi_library_paths(verdi_home: str) -> list[str]:
    root = Path(verdi_home)
    npi_upper = root / "share" / "NPI" / "lib" / "LINUX64"
    npi_lower = root / "share" / "NPI" / "lib" / "linux64"
    if npi_upper.is_dir():
        libs = [str(npi_upper)]
    elif npi_lower.is_dir():
        libs = [str(npi_lower)]
    else:
        libs = [str(npi_upper)]
    for rel in (
        ("platform", "linux64", "lib", "Qt5", "lib"),
        ("platform", "linux64", "lib", "Qt5", "lib", "depends", "ssl"),
    ):
        candidate = root.joinpath(*rel)
        if candidate.is_dir():
            libs.append(str(candidate))
    return libs


def build_toolchain_env(
    entry: ToolchainEntry,
    *,
    base_env: Mapping[str, str] | None = None,
    all_entries: Iterable[ToolchainEntry] = (),
    repo_root_path: str | None = None,
) -> dict[str, str]:
    """Build an isolated child environment for one toolchain profile."""
    source_env = dict(os.environ if base_env is None else base_env)

    stale_set: set[str] = set()
    for var in ("VERDI_HOME", "VCS_HOME", "NOVAS_HOME"):
        pref = _norm_prefix(source_env.get(var))
        if pref:
            stale_set.add(pref)
    for other in all_entries:
        for var in ("VERDI_HOME", "VCS_HOME", "NOVAS_HOME"):
            pref = _norm_prefix(other.env.get(var))
            if pref:
                stale_set.add(pref)
    stale_prefixes = tuple(sorted(stale_set))

    sanitized_ld = _strip_stale_paths(
        source_env.get("LD_LIBRARY_PATH", ""),
        stale_prefixes,
    )
    sanitized_path = _strip_stale_paths(
        source_env.get("PATH", ""),
        stale_prefixes,
    )

    child = dict(source_env)
    for var in _EDA_HOME_VARS:
        child.pop(var, None)

    explicit_ld: list[str] = []
    explicit_path: list[str] = []
    for name, value in entry.env.items():
        if name == "LD_LIBRARY_PATH":
            explicit_ld.extend(p for p in value.split(os.pathsep) if p)
        elif name == "PATH":
            explicit_path.extend(p for p in value.split(os.pathsep) if p)
        else:
            child[name] = value

    resolved_repo = (
        entry.env.get("XVERIF_HOME")
        or source_env.get("XVERIF_HOME")
        or repo_root_path
        or repo_root()
    )
    child["XVERIF_HOME"] = resolved_repo

    derived_ld: list[str] = []
    derived_bins: list[str] = []

    verdi_home = child.get("VERDI_HOME", "")
    if verdi_home:
        child.setdefault("NOVAS_HOME", verdi_home)
        derived_ld.extend(_verdi_library_paths(verdi_home))
        derived_bins.append(os.path.join(verdi_home, "bin"))

    vcs_home = child.get("VCS_HOME", "")
    if vcs_home:
        derived_bins.append(os.path.join(vcs_home, "bin"))

    final_ld = _dedupe_path_entries([*derived_ld, *explicit_ld, *sanitized_ld])
    if final_ld:
        child["LD_LIBRARY_PATH"] = os.pathsep.join(final_ld)
    else:
        child.pop("LD_LIBRARY_PATH", None)

    final_path = _dedupe_path_entries([*derived_bins, *explicit_path, *sanitized_path])
    if final_path:
        child["PATH"] = os.pathsep.join(final_path)

    return child


def prepare_lsf_session_env(
    child_env: Mapping[str, str],
    entry: ToolchainEntry,
    *,
    base_keys: Sequence[str] = (),
) -> tuple[dict[str, str], str]:
    """Attach per-session SDK-free LSF fingerprint variables for remote_env verification.

    Excludes host EDA home variables that build_toolchain_env deliberately stripped
    (not present in child_env) so pre-existing compute-node env vars cannot trigger
    false LSF_ENV_MISMATCH failures. Also avoids forcing PATH/LD_LIBRARY_PATH into
    the SHA-256 fingerprint unless already tracked in base_keys or entry.env.
    """
    env = dict(child_env)
    stripped_vars = frozenset(_EDA_HOME_VARS)
    key_set: set[str] = {
        k
        for k in base_keys
        if k and (k not in stripped_vars or k in env)
    }
    key_set.update(entry.env.keys())
    for var in _TOOLCHAIN_VERIFIED_VARS:
        if var in env:
            key_set.add(var)
    names = tuple(sorted(key_set))
    fingerprint = observed_environment_fingerprint(names, env)
    env[ENV_KEYS_ENV] = ",".join(names)
    env[ENV_FINGERPRINT_ENV] = fingerprint
    return env, fingerprint

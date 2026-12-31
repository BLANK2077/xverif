"""Scheduler-neutral process codecs and submission options.

The loop runtime treats LSF and Slurm as peer schedulers.  Backend modules
own their command construction and line parsing; this module only defines the
small shared shapes the launcher/protocol layer depends on.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
from dataclasses import dataclass
from typing import Callable, List, Mapping, Optional

_PYTHON_BASENAME_RE = re.compile(
    r"^(?:python(?:\d+(?:\.\d+)*)?t?(?:-dbg)?|pypy\d*(?:\.\d+)*)$"
)
_SHELL_BASENAMES = frozenset({"sh", "bash", "dash", "zsh", "ksh", "csh", "tcsh"})
_ENV_BOOL_FLAGS = frozenset({"-i", "-0", "-v", "--ignore-environment", "--null", "--debug"})
_ENV_UNARY_FLAGS = frozenset({"-u", "--unset", "-C", "--chdir"})
_PYTHON_SHORT_BOOL_CHARS = frozenset("uBEIsSOvqP")
_PYTHON_LONG_BOOL_FLAGS = frozenset({"--isolated"})
_PYTHON_UNARY_FLAGS = frozenset({"-W", "-X"})
_SHELL_SAFE_SHORT_BOOL_CHARS = frozenset("eufx")

_LSF_FINGERPRINT_ENV_KEYS = (
    "XVERIF_LSF_BSUB",
    "XVERIF_LSF_BSUB_ARGS",
    "XVERIF_LSF_BKILL",
    "XVERIF_LSF_SESSION_QUEUE",
    "XVERIF_LSF_SESSION_RESOURCE",
    "XVERIF_LSF_SESSION_WALL_TIME_SEC",
    "XVERIF_LOOP_FAKE_LSF",
)
_SLURM_FINGERPRINT_ENV_KEYS = (
    "XVERIF_SLURM_SALLOC",
    "XVERIF_SLURM_SALLOC_ARGS",
    "XVERIF_SLURM_SCANCEL",
    "XVERIF_SLURM_SQUEUE",
    "XVERIF_SLURM_SESSION_PARTITION",
    "XVERIF_SLURM_SESSION_WALL_TIME_SEC",
    "XVERIF_LOOP_FAKE_SLURM",
)


def active_scheduler_env_keys(
    backend: str,
    environ: Optional[Mapping[str, str]] = None,
) -> List[str]:
    """Return sorted active scheduler env key names for one backend."""
    env = os.environ if environ is None else environ
    if backend == "lsf":
        keys = _LSF_FINGERPRINT_ENV_KEYS
    elif backend == "slurm":
        keys = _SLURM_FINGERPRINT_ENV_KEYS
    else:
        return []
    return sorted(k for k in keys if k in env)


def scheduler_runtime_fingerprint(
    backend: str,
    environ: Optional[Mapping[str, str]] = None,
) -> Optional[str]:
    """Return a stable SHA-256 digest of active scheduler env settings, or None if all unset."""
    env = os.environ if environ is None else environ
    if backend == "lsf":
        keys = _LSF_FINGERPRINT_ENV_KEYS
    elif backend == "slurm":
        keys = _SLURM_FINGERPRINT_ENV_KEYS
    else:
        return None
    present = {k: env[k] for k in keys if k in env}
    if not present:
        return None
    payload = json.dumps(present, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(payload).hexdigest()


def combine_manager_config_fingerprint(
    *,
    backend: str,
    lsf_config_fp: Optional[str],
    toolchains_fp: Optional[str],
    environ: Optional[Mapping[str, str]] = None,
) -> Optional[str]:
    """Combine env-file, toolchain, and active scheduler env fingerprints."""
    sched_fp = scheduler_runtime_fingerprint(backend, environ)
    parts: List[str] = []
    if lsf_config_fp:
        parts.append(lsf_config_fp)
    if toolchains_fp:
        parts.append(f"tc:{toolchains_fp}")
    if sched_fp:
        parts.append(f"sched:{sched_fp}")
    return ":".join(parts) if parts else None


def _valid_non_flag_token(tok: str) -> bool:
    return (
        bool(tok)
        and tok == tok.strip()
        and not tok.startswith("-")
        and not any(ch in tok for ch in ("\x00", "\n", "\r"))
    )


def _valid_wrapper_value(tok: str) -> bool:
    return (
        bool(tok)
        and tok == tok.strip()
        and not any(ch in tok for ch in ("\x00", "\n", "\r"))
    )


def split_scheduler_command(
    tokens: List[str],
    *,
    source: str,
) -> tuple[List[str], List[str]]:
    """Split a configured scheduler command into a locked executable prefix and default flags.

    The locked prefix always includes any chained ``env`` wrappers, Python/PyPy
    interpreter + ``-m <module>`` or script path, or POSIX shell + safe flags +
    script path, while never swallowing scheduler flags such as ``bsub -m <host>``.
    """
    if not tokens:
        raise ValueError(f"{source} resolved to an empty command")
    idx = 0
    total = len(tokens)

    # Optional chained leading `env [opts] [KEY=VAL ...] <cmd>` wrappers.
    while (
        idx < total
        and _valid_non_flag_token(tokens[idx])
        and os.path.basename(tokens[idx]) == "env"
    ):
        idx += 1
        while idx < total:
            tok = tokens[idx]
            if tok == "--":
                idx += 1
                break
            if tok in _ENV_BOOL_FLAGS:
                idx += 1
                continue
            if tok in _ENV_UNARY_FLAGS:
                if idx + 1 >= total or not _valid_wrapper_value(tokens[idx + 1]):
                    raise ValueError(f"{source} env flag {tok} requires a non-empty value")
                idx += 2
                continue
            if tok.startswith(("--unset=", "--chdir=")):
                _, _, eq_val = tok.partition("=")
                if not _valid_wrapper_value(eq_val):
                    raise ValueError(f"{source} env flag {tok!r} requires a non-empty value")
                idx += 1
                continue
            if tok.startswith("-"):
                raise ValueError(f"{source} contains unsupported env flag {tok!r}")
            if "=" in tok and not tok.startswith("="):
                if any(ch in tok for ch in ("\x00", "\n", "\r")):
                    raise ValueError(
                        f"{source} env assignment must not contain NUL or newline characters"
                    )
                idx += 1
                continue
            break
        if idx >= total or not _valid_non_flag_token(tokens[idx]):
            raise ValueError(f"{source} env wrapper is missing a valid executable")

    if idx >= total or not _valid_non_flag_token(tokens[idx]):
        raise ValueError(f"{source} resolved to an empty or invalid executable")

    cmd_name = os.path.basename(tokens[idx])
    if _PYTHON_BASENAME_RE.fullmatch(cmd_name):
        idx += 1
        saw_double_dash = False
        while idx < total:
            tok = tokens[idx]
            if tok == "--":
                idx += 1
                saw_double_dash = True
                break
            if tok in _PYTHON_LONG_BOOL_FLAGS:
                idx += 1
                continue
            if tok in _PYTHON_UNARY_FLAGS:
                if idx + 1 >= total or not _valid_wrapper_value(tokens[idx + 1]):
                    raise ValueError(f"{source} python flag {tok} requires a non-empty value")
                idx += 2
                continue
            if tok.startswith(("-W", "-X")) and len(tok) > 2:
                if not _valid_wrapper_value(tok[2:]):
                    raise ValueError(
                        f"{source} python flag {tok!r} requires a valid non-empty value"
                    )
                idx += 1
                continue
            if tok.startswith("-") and len(tok) >= 2 and not tok.startswith("--"):
                if all(ch in _PYTHON_SHORT_BOOL_CHARS for ch in tok[1:]):
                    idx += 1
                    continue
            break
        if not saw_double_dash and idx < total and tokens[idx] == "-m":
            if idx + 1 >= total or not _valid_non_flag_token(tokens[idx + 1]):
                raise ValueError(f"{source} python -m requires a non-empty module name")
            idx += 2
        elif (
            not saw_double_dash
            and idx < total
            and tokens[idx].startswith("-m")
            and len(tokens[idx]) > 2
            and _valid_non_flag_token(tokens[idx][2:])
        ):
            idx += 1
        elif idx < total and _valid_non_flag_token(tokens[idx]):
            idx += 1
        else:
            raise ValueError(
                f"{source} python executable must specify a script path or -m <module>"
            )
    elif cmd_name in _SHELL_BASENAMES:
        idx += 1
        while idx < total:
            tok = tokens[idx]
            if tok == "--":
                idx += 1
                break
            if (
                tok.startswith("-")
                and len(tok) >= 2
                and not tok.startswith("--")
                and all(ch in _SHELL_SAFE_SHORT_BOOL_CHARS for ch in tok[1:])
            ):
                idx += 1
                continue
            break
        if idx < total and _valid_non_flag_token(tokens[idx]):
            idx += 1
        else:
            raise ValueError(f"{source} shell wrapper must specify a script path")
    else:
        idx += 1

    return list(tokens[:idx]), list(tokens[idx:])


@dataclass(frozen=True)
class ResolvedSubmission:
    """Single source of truth for a scheduler submission's argv and metadata."""

    argv: List[str]
    queue: Optional[str] = None
    resource: Optional[str] = None
    effective_bsub_args: Optional[str] = None
    effective_salloc_args: Optional[str] = None


@dataclass(frozen=True)
class SchedulerOptions:
    """Resolved scheduler request for one submission."""

    queue: Optional[str] = None
    resource: Optional[str] = None
    resources: tuple[str, ...] = ()
    job_name: Optional[str] = None
    wall_time_minutes: Optional[str] = None
    propagate_environment: bool = False
    bsub_args: Optional[str] = None
    salloc_args: Optional[str] = None


@dataclass(frozen=True)
class SchedulerCodec:
    """Backend-specific scheduler framing and job-identity parsing."""

    name: str
    parse_job_id: Callable[[str], Optional[str]]
    is_framing: Callable[[str], bool]


def scheduler_codec(mode: str) -> Optional[SchedulerCodec]:
    """Return the codec for one scheduled backend, or ``None`` for direct."""

    if mode == "lsf":
        from xverif_loop.lsf.adapter import LSF_CODEC

        return LSF_CODEC
    if mode == "slurm":
        from xverif_loop.slurm.adapter import SLURM_CODEC

        return SLURM_CODEC
    return None

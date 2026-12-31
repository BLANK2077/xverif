"""Slurm scheduler support built on the ``salloc`` command.

``salloc`` is the Slurm counterpart of ``bsub -I``: it allocates one job, runs
the command with stdin/stdout/stderr attached, prints a stable job allocation
id on stderr, and returns the command's exit status.  ``scancel`` terminates the
allocation; ``squeue`` verifies that no live job remains.
"""

from __future__ import annotations

import re
import shlex
from dataclasses import dataclass
from typing import List, Optional

from xverif_loop.sessions.scheduler import (
    ResolvedSubmission,
    SchedulerCodec,
    SchedulerOptions,
    split_scheduler_command,
)


_JOB_PATTERNS = (
    re.compile(r"^salloc: Pending job allocation (?P<job_id>\d+)$"),
    re.compile(r"^salloc: Granted job allocation (?P<job_id>\d+)$"),
    re.compile(r"^salloc: job (?P<job_id>\d+) queued and waiting for resources$"),
    re.compile(r"^salloc: job (?P<job_id>\d+) has been allocated resources$"),
)

_FRAMING_PATTERNS = (
    re.compile(r"^salloc: (?:Pending|Granted|Relinquishing) job allocation \d+$"),
    re.compile(
        r"^salloc: job \d+ (?:queued and waiting for resources|has been allocated resources)$"
    ),
    re.compile(r"^salloc: Nodes .* are ready for job$"),
    re.compile(r"^salloc: error: .*$"),
)

SALLOC_BOOLEAN_FLAGS = frozenset({
    "--exclusive",
    "--contiguous",
    "--nice",
})

SALLOC_UNARY_FLAGS = frozenset({
    "-p",
    "--partition",
    "--mem",
    "--mem-per-cpu",
    "-c",
    "--cpus-per-task",
    "-C",
    "--constraint",
    "-w",
    "--nodelist",
    "-x",
    "--exclude",
    "-A",
    "--account",
    "--qos",
    "--reservation",
    "--gres",
    "--tmp",
    "--licenses",
    "--wckey",
})

_NICE_INT_RE = re.compile(r"^[+-]?[0-9]+$")

SALLOC_MANAGED_FLAG_HINTS = {
    "-J": "job name (-J/--job-name) is managed automatically by xverif",
    "--job-name": "job name (-J/--job-name) is managed automatically by xverif",
    "-t": "use XVERIF_SLURM_SESSION_WALL_TIME_SEC instead of -t/--time",
    "--time": "use XVERIF_SLURM_SESSION_WALL_TIME_SEC instead of -t/--time",
    "-N": "node count (-N/--nodes) is fixed to 1 by xverif; use --mem/-c for sizing",
    "--nodes": "node count (-N/--nodes) is fixed to 1 by xverif; use --mem/-c for sizing",
    "-n": "task count (-n/--ntasks) is fixed to 1 by xverif; use -c/--cpus-per-task and --mem",
    "--ntasks": "task count (-n/--ntasks) is fixed to 1 by xverif; use -c/--cpus-per-task and --mem",
}

SALLOC_FORBIDDEN_FLAGS = frozenset({
    "-D",
    "--chdir",
    "--export",
    "--get-user-env",
    "--prolog",
    "--epilog",
    "--task-prolog",
    "--task-epilog",
    "--srun",
    "-i",
    "--input",
    "-o",
    "--output",
    "-e",
    "--error",
})


@dataclass(frozen=True)
class ParsedSallocArgs:
    """Validated Slurm salloc submission flags split from partition override."""

    tokens: tuple[str, ...]
    partition: Optional[str] = None


def parse_salloc_args(
    raw: object,
    *,
    source: str = "salloc_args",
) -> ParsedSallocArgs:
    """Parse and strictly validate Slurm salloc flags (never executable argv[0])."""
    if not isinstance(raw, str) or not raw or raw != raw.strip():
        raise ValueError(
            f"{source} must be a non-empty string without surrounding whitespace"
        )
    if "\x00" in raw or "\n" in raw or "\r" in raw:
        raise ValueError(f"{source} must not contain NUL or newline characters")
    try:
        tokens = shlex.split(raw)
    except ValueError as exc:
        raise ValueError(f"{source} has invalid shell quoting: {exc}") from exc
    if not tokens:
        raise ValueError(f"{source} must contain at least one salloc flag")

    other_tokens: List[str] = []
    extracted_partition: Optional[str] = None
    index = 0
    while index < len(tokens):
        token = tokens[index]
        if token == "--":
            raise ValueError(f"{source} must not include '--'")
        if token.startswith("--") and "=" in token:
            flag, eq_val = token.split("=", 1)
            if flag in SALLOC_MANAGED_FLAG_HINTS:
                raise ValueError(
                    f"{source} must not set {flag}; {SALLOC_MANAGED_FLAG_HINTS[flag]}"
                )
            if flag in SALLOC_FORBIDDEN_FLAGS:
                raise ValueError(
                    f"{source} forbids {flag} (breaks stdio-loop transport or execution safety)"
                )
            if flag == "--nice":
                if not _NICE_INT_RE.fullmatch(eq_val):
                    raise ValueError(
                        f"{source} flag --nice=<int> requires a signed integer value (got {eq_val!r})"
                    )
                other_tokens.append(f"--nice={eq_val}")
                index += 1
                continue
            if flag in SALLOC_BOOLEAN_FLAGS:
                raise ValueError(
                    f"{source} boolean flag {flag} does not accept '=value'; pass bare {flag!r} instead"
                )
            if flag in SALLOC_UNARY_FLAGS:
                if not eq_val or eq_val != eq_val.strip() or eq_val == "--":
                    raise ValueError(
                        f"{source} flag {flag} requires a non-empty value without surrounding whitespace"
                    )
                if eq_val.startswith("-"):
                    raise ValueError(
                        f"{source} flag {flag} value must not start with '-' (got {eq_val!r})"
                    )
                if flag == "--partition":
                    if extracted_partition is not None:
                        raise ValueError(
                            f"{source} must not specify -p/--partition more than once"
                        )
                    extracted_partition = eq_val
                else:
                    other_tokens.append(f"{flag}={eq_val}")
                index += 1
                continue
            raise ValueError(
                f"{source} contains unsupported or disallowed salloc flag {flag!r}; "
                f"supported flags: {' '.join(sorted(SALLOC_BOOLEAN_FLAGS | SALLOC_UNARY_FLAGS))}"
            )
        if token in SALLOC_MANAGED_FLAG_HINTS:
            raise ValueError(
                f"{source} must not set {token}; {SALLOC_MANAGED_FLAG_HINTS[token]}"
            )
        if token in SALLOC_FORBIDDEN_FLAGS:
            raise ValueError(
                f"{source} forbids {token} (breaks stdio-loop transport or execution safety)"
            )
        if token in SALLOC_BOOLEAN_FLAGS:
            other_tokens.append(token)
            index += 1
            continue
        if token in SALLOC_UNARY_FLAGS:
            if index + 1 >= len(tokens):
                raise ValueError(f"{source} flag {token} requires a value")
            value = tokens[index + 1]
            if not value or value != value.strip() or value == "--":
                raise ValueError(
                    f"{source} flag {token} requires a non-empty value without surrounding whitespace"
                )
            if value.startswith("-"):
                raise ValueError(
                    f"{source} flag {token} value must not start with '-' (got {value!r})"
                )
            if token in {"-p", "--partition"}:
                if extracted_partition is not None:
                    raise ValueError(
                        f"{source} must not specify -p/--partition more than once"
                    )
                extracted_partition = value
            else:
                other_tokens.extend([token, value])
            index += 2
            continue
        if not token.startswith("-") or token == "-":
            raise ValueError(
                f"{source} must only contain salloc flags, not positional command token {token!r}"
            )
        raise ValueError(
            f"{source} contains unsupported or disallowed salloc flag {token!r}; "
            f"supported flags: {' '.join(sorted(SALLOC_BOOLEAN_FLAGS | SALLOC_UNARY_FLAGS))}"
        )
    return ParsedSallocArgs(
        tokens=tuple(other_tokens),
        partition=extracted_partition,
    )


def _split_salloc_command(tokens: List[str]) -> tuple[List[str], List[str]]:
    """Split configured XVERIF_SLURM_SALLOC into locked executable prefix and default flags."""
    return split_scheduler_command(tokens, source="XVERIF_SLURM_SALLOC")


_SALLOC_MANAGED_LONG_NAMES = ("partition", "job-name", "time", "nodes", "ntasks")
_SALLOC_MANAGED_SHORT_CHARS = frozenset("pJtnN")
_SALLOC_BOOLEAN_LONG_NAMES = ("exclusive", "contiguous", "verbose", "quiet")
_SALLOC_LONG_FLAG_RE = re.compile(r"^--[A-Za-z0-9][A-Za-z0-9_-]*$")
_SALLOC_DEFAULT_BOOLEAN_FLAGS = SALLOC_BOOLEAN_FLAGS | frozenset({"-v", "-Q", "--verbose", "--quiet"})
_SALLOC_DEFAULT_UNARY_FLAGS = SALLOC_UNARY_FLAGS | frozenset({
    "-D", "--chdir", "--export", "--prolog", "--epilog",
    "--task-prolog", "--task-epilog", "-i", "--input",
    "-o", "--output", "-e", "--error", "-m", "--distribution",
})


def _is_managed_salloc_long(flag: str) -> bool:
    """Return True if a `--flag` matches or abbreviates any managed Slurm option."""
    if not flag.startswith("--"):
        return False
    stem = flag[2:]
    if not stem:
        return False
    return any(name.startswith(stem) for name in _SALLOC_MANAGED_LONG_NAMES)


def _validate_salloc_default_flags(default_flags: List[str]) -> None:
    """Reject managed flags (incl. getopt_long abbreviations/bundles), '--', unknown dangling flags, or positional args."""
    index = 0
    total = len(default_flags)
    while index < total:
        token = default_flags[index]
        if token == "--":
            raise ValueError("XVERIF_SLURM_SALLOC must not include '--'")
        if not token.startswith("-") or token == "-":
            raise ValueError(
                f"XVERIF_SLURM_SALLOC contains unexpected positional argument {token!r}; "
                "wrap non-standard launchers in an executable script"
            )
        if token.startswith("--"):
            flag, has_eq, eq_val = token.partition("=")
            if not _SALLOC_LONG_FLAG_RE.fullmatch(flag):
                raise ValueError(
                    f"XVERIF_SLURM_SALLOC contains invalid long option syntax {token!r}"
                )
            if _is_managed_salloc_long(flag):
                raise ValueError(
                    "XVERIF_SLURM_SALLOC must not preconfigure managed flags"
                )
            stem = flag[2:]
            if has_eq:
                if "nice".startswith(stem):
                    if not _NICE_INT_RE.fullmatch(eq_val):
                        raise ValueError(
                            f"XVERIF_SLURM_SALLOC flag --nice=<int> requires an ASCII signed integer (got {eq_val!r})"
                        )
                elif any(name.startswith(stem) for name in _SALLOC_BOOLEAN_LONG_NAMES):
                    raise ValueError(
                        f"XVERIF_SLURM_SALLOC boolean flag {flag} does not accept '=value'"
                    )
                else:
                    if not eq_val or eq_val != eq_val.strip() or eq_val == "--" or eq_val.startswith("-"):
                        raise ValueError(
                            f"XVERIF_SLURM_SALLOC flag {flag} requires a valid value without leading '-'"
                        )
                index += 1
                continue
            if flag in _SALLOC_DEFAULT_UNARY_FLAGS:
                if index + 1 >= total:
                    raise ValueError(f"XVERIF_SLURM_SALLOC flag {flag} requires a value")
                value = default_flags[index + 1]
                if not value or value != value.strip() or value == "--" or value.startswith("-"):
                    raise ValueError(
                        f"XVERIF_SLURM_SALLOC flag {flag} requires a valid value without leading '-'"
                    )
                index += 2
                continue
            if flag in _SALLOC_DEFAULT_BOOLEAN_FLAGS:
                index += 1
                continue
            raise ValueError(
                f"XVERIF_SLURM_SALLOC contains unsupported or ambiguous flag {token!r}; "
                "use --flag=value form for custom site flags"
            )

        # Single-dash option: guard against bundled/attached managed short flags (getopt_long).
        short_body = token[1:]
        if any(ch in _SALLOC_MANAGED_SHORT_CHARS for ch in short_body):
            raise ValueError(
                "XVERIF_SLURM_SALLOC must not preconfigure managed flags"
            )
        if token in _SALLOC_DEFAULT_UNARY_FLAGS:
            if index + 1 >= total:
                raise ValueError(f"XVERIF_SLURM_SALLOC flag {token} requires a value")
            value = default_flags[index + 1]
            if not value or value != value.strip() or value == "--" or value.startswith("-"):
                raise ValueError(
                    f"XVERIF_SLURM_SALLOC flag {token} requires a valid value without leading '-'"
                )
            index += 2
            continue
        if token in _SALLOC_DEFAULT_BOOLEAN_FLAGS:
            index += 1
            continue
        raise ValueError(
            f"XVERIF_SLURM_SALLOC contains unsupported or ambiguous flag {token!r}"
        )


def format_effective_salloc_args(
    *,
    explicit_salloc_args: Optional[str],
    default_salloc_args: Optional[str],
    effective_queue: Optional[str],
) -> Optional[str]:
    """Return canonical effective salloc_args matching the real submitted argv."""
    if explicit_salloc_args is not None:
        return explicit_salloc_args
    if default_salloc_args is None:
        return None
    parsed = parse_salloc_args(
        default_salloc_args, source="XVERIF_SLURM_SALLOC_ARGS"
    )
    if parsed.partition is None or effective_queue == parsed.partition:
        return default_salloc_args
    rebuilt: List[str] = []
    if effective_queue is not None:
        rebuilt.extend(["--partition", effective_queue])
    rebuilt.extend(parsed.tokens)
    return shlex.join(rebuilt) if rebuilt else None


def parse_slurm_job_id(text: str) -> Optional[str]:
    """Parse a Slurm job allocation id from one salloc stderr line."""

    stripped = text.strip()
    for pattern in _JOB_PATTERNS:
        match = pattern.match(stripped)
        if match:
            return match.group("job_id")
    return None


def is_slurm_framing(text: str) -> bool:
    """Return true only for known salloc scheduler framing lines."""

    stripped = text.strip()
    return any(pattern.match(stripped) for pattern in _FRAMING_PATTERNS)


def slurm_job_gone(returncode: int, stdout: str, stderr: str) -> Optional[bool]:
    """Classify a ``squeue -h -j <id>`` probe.

    ``True`` means the job is no longer live, ``False`` means it is still
    listed, and ``None`` means the probe could not answer.
    """

    if returncode == 0:
        return stdout.strip() == ""
    if "Invalid job id specified" in stderr:
        return True
    return None


@dataclass
class SallocOptions:
    """Options owned by xverif for one ``salloc`` submission."""

    queue: Optional[str] = None
    resource: Optional[str] = None
    job_name: Optional[str] = None
    wall_time: Optional[str] = None
    salloc_args: Optional[str] = None

    def extra_args(self) -> List[str]:
        extras: List[str] = []
        if self.job_name:
            extras.extend(["--job-name", self.job_name])
        extras.extend(["--nodes", "1", "--ntasks", "1"])
        if self.queue:
            extras.extend(["--partition", self.queue])
        if self.wall_time:
            extras.extend(["--time", self.wall_time])
        return extras


class SallocRunner:
    """Build and validate ``salloc`` invocations for managed loop processes."""

    def __init__(
        self,
        salloc_cmd: Optional[str] = None,
        *,
        default_salloc_args: Optional[str] = None,
    ) -> None:
        self.salloc_cmd = salloc_cmd or "salloc"
        self.default_salloc_args = default_salloc_args

    def resolve(
        self,
        command: List[str],
        opts: Optional[SallocOptions] = None,
    ) -> ResolvedSubmission:
        opts = opts or SallocOptions()
        if opts.resource:
            raise ValueError("resource is not supported by the Slurm backend")
        if any(ch in self.salloc_cmd for ch in ("\x00", "\n", "\r")):
            raise ValueError("XVERIF_SLURM_SALLOC must not contain NUL or newline characters")
        raw_base = shlex.split(self.salloc_cmd)
        executable_prefix, default_flags = _split_salloc_command(raw_base)
        _validate_salloc_default_flags(default_flags)
        effective_queue = opts.queue
        if effective_queue is not None and (
            not effective_queue
            or effective_queue != effective_queue.strip()
            or effective_queue.startswith("-")
            or any(ch in effective_queue for ch in ("\x00", "\n", "\r"))
        ):
            raise ValueError(
                f"invalid Slurm partition {effective_queue!r}; must be single-line without leading '-'"
            )
        if opts.salloc_args is not None:
            parsed = parse_salloc_args(opts.salloc_args, source="salloc_args")
            if parsed.partition is not None:
                if effective_queue is not None and effective_queue != parsed.partition:
                    raise ValueError(
                        f"conflicting Slurm partition: queue={effective_queue!r} "
                        f"conflicts with '--partition {parsed.partition}' in salloc_args"
                    )
                effective_queue = parsed.partition
            argv = list(executable_prefix) + list(parsed.tokens)
        else:
            argv = list(executable_prefix) + list(default_flags)
            if self.default_salloc_args is not None:
                parsed = parse_salloc_args(
                    self.default_salloc_args,
                    source="XVERIF_SLURM_SALLOC_ARGS",
                )
                argv.extend(parsed.tokens)
                if parsed.partition is not None and effective_queue is None:
                    effective_queue = parsed.partition
        resolved_opts = SallocOptions(
            queue=effective_queue,
            resource=None,
            job_name=opts.job_name,
            wall_time=opts.wall_time,
            salloc_args=opts.salloc_args,
        )
        argv.extend(resolved_opts.extra_args())
        argv.append("--")
        argv.extend(list(command))
        effective_salloc_args = format_effective_salloc_args(
            explicit_salloc_args=opts.salloc_args,
            default_salloc_args=self.default_salloc_args,
            effective_queue=effective_queue,
        )
        return ResolvedSubmission(
            argv=argv,
            queue=effective_queue,
            resource=None,
            effective_salloc_args=effective_salloc_args,
        )

    def build(
        self,
        command: List[str],
        opts: Optional[SallocOptions] = None,
    ) -> List[str]:
        return self.resolve(command, opts).argv


SLURM_CODEC = SchedulerCodec(
    name="slurm",
    parse_job_id=parse_slurm_job_id,
    is_framing=is_slurm_framing,
)


class SlurmAdapter:
    """Build ``salloc`` argv for one managed loop process."""

    name = "slurm"
    supports_resource = False

    def __init__(self, salloc: SallocRunner) -> None:
        self.salloc = salloc

    def submit_argv(
        self,
        command: List[str],
        options: SchedulerOptions,
    ) -> List[str]:
        return self.salloc.build(
            command,
            SallocOptions(
                queue=options.queue,
                job_name=options.job_name,
                wall_time=options.wall_time_minutes,
                salloc_args=options.salloc_args,
            ),
        )

"""bsub -I command construction and startup."""

from __future__ import annotations

import os
import re
import shlex
from dataclasses import dataclass
from typing import Iterable, List, Optional

from .protocol import JsonlProcess
from xverif_loop.config import RuntimeConfig
from xverif_loop.logging import StructuredLogger, argv_hash
from xverif_loop.sessions.scheduler import (
    ResolvedSubmission,
    split_scheduler_command,
)


# LSF typical output: "Job <123456> is submitted to queue <interactive>."
_JOB_RE = re.compile(r"Job\s+<(?P<job_id>\d+)>\s+is\s+submitted")
_SCHEDULER_FRAMING = (
    re.compile(r"^Job\s+<\d+>\s+is\s+submitted(?:\s+to\s+queue\s+<[^>]+>)?\.?$"),
    re.compile(r"^<<(?:Waiting for dispatch|Starting on|Job is finished).*>>$"),
)


def parse_lsf_job_id(text: str) -> Optional[str]:
    """Parse job ID from bsub stderr/stdout output."""
    m = _JOB_RE.search(text)
    return m.group("job_id") if m else None


def is_lsf_scheduler_framing(text: str) -> bool:
    """Return true only for known bsub interactive scheduler framing."""
    return any(pattern.fullmatch(text.strip()) for pattern in _SCHEDULER_FRAMING)


# Allowed safe LSF bsub submission flags for XVERIF_LSF_BSUB_ARGS and per-session bsub_args.
# Keeping an explicit grammar prevents positional command injection and guarantees
# deterministic parsing in both real bsub and fake_bsub.
BSUB_BOOLEAN_FLAGS = frozenset({
    "-I",
    "-x",
    "-hl",
    "-rn",
})

BSUB_UNARY_FLAGS = frozenset({
    "-q",
    "-R",
    "-M",
    "-n",
    "-m",
    "-P",
    "-G",
    "-app",
    "-sla",
    "-g",
    "-U",
    "-sp",
    "-S",
    "-D",
    "-v",
    "-C",
    "-F",
    "-Lp",
    "-ext",
    "-We",
    "-gpu",
})

BSUB_MANAGED_FLAG_HINTS = {
    "-J": "job name (-J) is managed automatically by xverif",
    "-W": "use XVERIF_LSF_SESSION_WALL_TIME_SEC instead of -W",
    "-env": "environment propagation (-env) is managed by xverif",
}

BSUB_FORBIDDEN_FLAGS = frozenset({
    "-K",
    "-Is",
    "-Ip",
    "-r",
    "-a",
    "-o",
    "-oo",
    "-e",
    "-eo",
    "-i",
    "-is",
    "-tty",
    "-E",
    "-Ep",
    "-f",
    "-L",
    "-cwd",
})


@dataclass(frozen=True)
class ParsedBsubArgs:
    """Validated LSF bsub submission flags split from queue/resource overrides."""

    tokens: tuple[str, ...]
    queue: Optional[str] = None
    resources: tuple[str, ...] = ()


def parse_bsub_args(raw: object, *, source: str = "bsub_args") -> ParsedBsubArgs:
    """Parse and strictly validate LSF bsub submission flags (never executable argv[0])."""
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
        raise ValueError(f"{source} must contain at least one bsub flag")

    other_tokens: List[str] = []
    extracted_queue: Optional[str] = None
    extracted_resources: List[str] = []

    index = 0
    while index < len(tokens):
        token = tokens[index]
        if token == "--":
            raise ValueError(f"{source} must not include '--'")
        if token in BSUB_MANAGED_FLAG_HINTS:
            raise ValueError(
                f"{source} must not set {token}; {BSUB_MANAGED_FLAG_HINTS[token]}"
            )
        if token in BSUB_FORBIDDEN_FLAGS:
            raise ValueError(
                f"{source} forbids {token} (breaks stdio-loop transport or execution safety)"
            )
        if token in BSUB_BOOLEAN_FLAGS:
            other_tokens.append(token)
            index += 1
            continue
        if token in BSUB_UNARY_FLAGS:
            if index + 1 >= len(tokens):
                raise ValueError(f"{source} flag {token} requires a value")
            value = tokens[index + 1]
            if not value or value != value.strip() or value == "--":
                raise ValueError(
                    f"{source} flag {token} requires a non-empty value without surrounding whitespace"
                )
            if value.startswith("-") and not (token == "-gpu" and value == "-"):
                raise ValueError(
                    f"{source} flag {token} value must not start with '-' (got {value!r})"
                )
            if token == "-q":
                if extracted_queue is not None:
                    raise ValueError(f"{source} must not specify -q more than once")
                extracted_queue = value
            elif token == "-R":
                extracted_resources.append(value)
            else:
                other_tokens.extend([token, value])
            index += 2
            continue
        if not token.startswith("-") or token == "-":
            raise ValueError(
                f"{source} must only contain bsub flags, not positional command token {token!r}"
            )
        raise ValueError(
            f"{source} contains unsupported or disallowed bsub flag {token!r}; "
            f"supported flags: {' '.join(sorted(BSUB_BOOLEAN_FLAGS | BSUB_UNARY_FLAGS))}"
        )
    return ParsedBsubArgs(
        tokens=tuple(other_tokens),
        queue=extracted_queue,
        resources=tuple(extracted_resources),
    )


def validate_bsub_args(raw: object, *, source: str = "bsub_args") -> List[str]:
    """Return validated token list for one bsub_args string."""
    parsed = parse_bsub_args(raw, source=source)
    out = list(parsed.tokens)
    if parsed.queue is not None:
        out.extend(["-q", parsed.queue])
    for res in parsed.resources:
        out.extend(["-R", res])
    return out


def _split_bsub_command(tokens: List[str]) -> tuple[List[str], List[str]]:
    """Split configured XVERIF_LSF_BSUB into locked executable prefix and default flags."""
    return split_scheduler_command(tokens, source="XVERIF_LSF_BSUB")


_BSUB_DEFAULT_UNARY_FLAGS = BSUB_UNARY_FLAGS | frozenset({
    "-a", "-o", "-oo", "-e", "-eo", "-i", "-is", "-E", "-Ep", "-f", "-L", "-cwd",
})
_BSUB_DEFAULT_BOOLEAN_FLAGS = BSUB_BOOLEAN_FLAGS | frozenset({
    "-Is", "-Ip", "-r", "-B", "-N", "-H", "--interactive",
})
_BSUB_LONG_FLAG_RE = re.compile(r"^--[A-Za-z0-9][A-Za-z0-9_-]*$")
_BSUB_WE_SUFFIX_RE = re.compile(r"^[0-9]+(?::[0-9]+)?$")


def _validate_bsub_default_flags(default_flags: List[str]) -> None:
    """Validate XVERIF_LSF_BSUB default flags with strict arity & value checks (fail-closed)."""
    index = 0
    total = len(default_flags)
    while index < total:
        token = default_flags[index]
        if token == "--":
            raise ValueError("XVERIF_LSF_BSUB must not include '--'")
        if not token.startswith("-") or token == "-":
            raise ValueError(
                f"XVERIF_LSF_BSUB contains unexpected positional argument {token!r}; "
                "wrap non-standard launchers in an executable script"
            )
        if token == "-J" or (token.startswith("-J") and len(token) > 2):
            raise ValueError(
                "XVERIF_LSF_BSUB must not set -J; job name is managed automatically by xverif"
            )
        if token == "-env" or (token.startswith("-env") and len(token) > 4):
            raise ValueError(
                "XVERIF_LSF_BSUB must not set -env; xverif requires explicit '-env all'"
            )
        if token == "-W" or (
            token.startswith("-W")
            and len(token) > 2
            and not token.startswith("-We")
        ):
            raise ValueError(
                "XVERIF_LSF_BSUB must not set -W; "
                "use XVERIF_LSF_SESSION_WALL_TIME_SEC instead"
            )
        if token == "-q" or (token.startswith("-q") and len(token) > 2):
            raise ValueError(
                "XVERIF_LSF_BSUB must not preconfigure -q; "
                "use XVERIF_LSF_SESSION_QUEUE or XVERIF_LSF_BSUB_ARGS instead"
            )
        if token == "-R" or (token.startswith("-R") and len(token) > 2):
            raise ValueError(
                "XVERIF_LSF_BSUB must not preconfigure -R; "
                "use XVERIF_LSF_SESSION_RESOURCE or XVERIF_LSF_BSUB_ARGS instead"
            )
        if token == "-K" or (token.startswith("-K") and len(token) > 2):
            raise ValueError(
                "XVERIF_LSF_BSUB must not set -K (incompatible with interactive -I stdio-loop)"
            )
        if token in _BSUB_DEFAULT_UNARY_FLAGS:
            if index + 1 >= total:
                raise ValueError(f"XVERIF_LSF_BSUB flag {token} requires a value")
            value = default_flags[index + 1]
            if not value or value != value.strip() or value == "--":
                raise ValueError(
                    f"XVERIF_LSF_BSUB flag {token} requires a non-empty value without surrounding whitespace"
                )
            if value.startswith("-") and not (token == "-gpu" and value == "-"):
                raise ValueError(
                    f"XVERIF_LSF_BSUB flag {token} value must not start with '-' (got {value!r})"
                )
            index += 2
            continue
        if token in _BSUB_DEFAULT_BOOLEAN_FLAGS:
            index += 1
            continue
        if token.startswith("-We") and len(token) > 3:
            if not _BSUB_WE_SUFFIX_RE.fullmatch(token[3:]):
                raise ValueError(
                    f"XVERIF_LSF_BSUB flag {token!r} requires numeric [hour:]minute duration"
                )
            index += 1
            continue
        if token.startswith("--"):
            flag, has_eq, eq_val = token.partition("=")
            if has_eq and _BSUB_LONG_FLAG_RE.fullmatch(flag):
                if (
                    not eq_val
                    or eq_val != eq_val.strip()
                    or eq_val == "--"
                    or eq_val.startswith("-")
                ):
                    raise ValueError(
                        f"XVERIF_LSF_BSUB flag {flag} requires a valid value without leading '-'"
                    )
                index += 1
                continue
            raise ValueError(
                f"XVERIF_LSF_BSUB contains unsupported or ambiguous long flag {token!r}; "
                "use --flag=value form for custom site flags"
            )
        raise ValueError(
            f"XVERIF_LSF_BSUB contains unsupported or ambiguous flag {token!r}"
        )


def _has_bsub_interactive_flag(tokens: List[str]) -> bool:
    """Arity-aware scan of bsub flag positions for -I/-Is/-Ip (never matches flag values)."""
    interactive = {"-I", "-Is", "-Ip"}
    index = 0
    total = len(tokens)
    while index < total:
        token = tokens[index]
        if token in interactive:
            return True
        if token in _BSUB_DEFAULT_UNARY_FLAGS:
            index += 2
            continue
        index += 1
    return False


def format_effective_bsub_args(
    *,
    explicit_bsub_args: Optional[str],
    default_bsub_args: Optional[str],
    effective_queue: Optional[str],
    effective_resources: List[str],
) -> Optional[str]:
    """Return canonical effective bsub_args matching the real submitted argv."""
    if explicit_bsub_args is not None:
        return explicit_bsub_args
    if default_bsub_args is None:
        return None
    parsed = parse_bsub_args(default_bsub_args, source="XVERIF_LSF_BSUB_ARGS")
    queue_changed = (
        parsed.queue is not None and effective_queue != parsed.queue
    )
    resources_changed = (
        bool(parsed.resources) and list(parsed.resources) != effective_resources
    )
    if not queue_changed and not resources_changed:
        return default_bsub_args
    rebuilt: List[str] = list(parsed.tokens)
    if parsed.queue is not None and effective_queue is not None:
        rebuilt.extend(["-q", effective_queue])
    if parsed.resources:
        for res in effective_resources:
            rebuilt.extend(["-R", res])
    return shlex.join(rebuilt) if rebuilt else None


@dataclass
class BsubOptions:
    queue: Optional[str] = None
    resource: Optional[str] = None
    resources: tuple[str, ...] = ()
    job_name: Optional[str] = None
    wall_time: Optional[str] = None
    propagate_environment: bool = False
    bsub_args: Optional[str] = None

    def extra_args(self) -> List[str]:
        """Extra flags to pass to bsub before the command."""
        extras: List[str] = []
        if self.job_name:
            extras.extend(["-J", self.job_name])
        if self.queue:
            extras.extend(["-q", self.queue])
        if self.wall_time:
            extras.extend(["-W", self.wall_time])
        if self.resources:
            for res in self.resources:
                extras.extend(["-R", res])
        elif self.resource:
            extras.extend(["-R", self.resource])
        if self.propagate_environment:
            extras.extend(["-env", "all"])
        return extras


class BsubRunner:
    def __init__(
        self,
        bsub_cmd: Optional[str] = None,
        *,
        default_bsub_args: Optional[str] = None,
    ) -> None:
        self.bsub_cmd = bsub_cmd or os.environ.get("XVERIF_LSF_BSUB", "bsub")
        self.default_bsub_args = default_bsub_args

    def resolve(
        self,
        command: Iterable[str],
        opts: Optional[BsubOptions] = None,
    ) -> ResolvedSubmission:
        opts = opts or BsubOptions()
        if any(ch in self.bsub_cmd for ch in ("\x00", "\n", "\r")):
            raise ValueError("XVERIF_LSF_BSUB must not contain NUL or newline characters")
        raw_base = shlex.split(self.bsub_cmd)
        executable_prefix, default_flags = _split_bsub_command(raw_base)
        _validate_bsub_default_flags(default_flags)
        effective_queue = opts.queue
        if effective_queue is not None and (
            not effective_queue
            or effective_queue != effective_queue.strip()
            or effective_queue.startswith("-")
            or any(ch in effective_queue for ch in ("\x00", "\n", "\r"))
        ):
            raise ValueError(
                f"invalid LSF queue {effective_queue!r}; must be single-line without leading '-'"
            )
        effective_resources = list(opts.resources) if opts.resources else (
            [opts.resource] if opts.resource else []
        )
        for res in effective_resources:
            if (
                not res
                or res != res.strip()
                or res.startswith("-")
                or any(ch in res for ch in ("\x00", "\n", "\r"))
            ):
                raise ValueError(
                    f"invalid LSF resource {res!r}; must be single-line without leading '-'"
                )
        if opts.bsub_args is not None:
            parsed = parse_bsub_args(opts.bsub_args, source="bsub_args")
            base = list(executable_prefix) + list(parsed.tokens)
            if parsed.queue is not None:
                if effective_queue is not None and effective_queue != parsed.queue:
                    raise ValueError(
                        f"conflicting LSF queue: queue={effective_queue!r} "
                        f"conflicts with '-q {parsed.queue}' in bsub_args"
                    )
                effective_queue = parsed.queue
            if parsed.resources:
                if effective_resources and list(parsed.resources) != effective_resources:
                    raise ValueError(
                        "conflicting LSF resource: specify resource either via "
                        "resource parameter or -R in bsub_args, not both"
                    )
                effective_resources = list(parsed.resources)
        else:
            base = list(executable_prefix) + list(default_flags)
            if self.default_bsub_args is not None:
                parsed = parse_bsub_args(
                    self.default_bsub_args,
                    source="XVERIF_LSF_BSUB_ARGS",
                )
                base.extend(parsed.tokens)
                if parsed.queue is not None and effective_queue is None:
                    effective_queue = parsed.queue
                if parsed.resources and not effective_resources:
                    effective_resources = list(parsed.resources)
        # Default to -I (interactive).  -Is is allowed when admin explicitly sets it via
        # XVERIF_LSF_BSUB, while AI bsub_args is restricted to -I for strict JSONL framing.
        # Arity-aware scan after executable_prefix so neither `python3 -I` nor flag values mask -I.
        if not _has_bsub_interactive_flag(base[len(executable_prefix):]):
            base.append("-I")
        resolved_opts = BsubOptions(
            queue=effective_queue,
            resource=None,
            resources=tuple(effective_resources),
            job_name=opts.job_name,
            wall_time=opts.wall_time,
            propagate_environment=opts.propagate_environment,
            bsub_args=opts.bsub_args,
        )
        base.extend(resolved_opts.extra_args())
        base.extend(list(command))
        effective_resource_str = (
            effective_resources[0]
            if len(effective_resources) == 1
            else (" ".join(effective_resources) if effective_resources else None)
        )
        effective_bsub_args = format_effective_bsub_args(
            explicit_bsub_args=opts.bsub_args,
            default_bsub_args=self.default_bsub_args,
            effective_queue=effective_queue,
            effective_resources=effective_resources,
        )
        return ResolvedSubmission(
            argv=base,
            queue=effective_queue,
            resource=effective_resource_str,
            effective_bsub_args=effective_bsub_args,
        )

    def build(self, command: Iterable[str], opts: Optional[BsubOptions] = None) -> List[str]:
        return self.resolve(command, opts).argv

    def start(self, command: Iterable[str], opts: Optional[BsubOptions] = None,
              *,
              runtime: RuntimeConfig,
              logger: StructuredLogger,
              log_context: Optional[dict] = None) -> JsonlProcess:
        opts = opts or BsubOptions()
        resolved = self.resolve(command, opts)
        argv = resolved.argv
        alias = (log_context or {}).get("alias")
        logger.lsf(alias, "bsub.start", True,
                   argv_hash=argv_hash(argv), queue=resolved.queue,
                   resource=resolved.resource, job_name=opts.job_name,
                   wall_time=opts.wall_time,
                   bsub_args=resolved.effective_bsub_args)
        proc = JsonlProcess.start(
            argv,
            runtime=runtime,
            logger=logger,
            log_context=log_context,
        )
        proc.job_name = opts.job_name
        proc.submitted_queue = resolved.queue
        proc.submitted_resource = resolved.resource
        proc.submitted_wall_time = opts.wall_time
        proc.submitted_bsub_args = resolved.effective_bsub_args
        return proc

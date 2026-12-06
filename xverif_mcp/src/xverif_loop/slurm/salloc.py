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

from xverif_loop.sessions.scheduler import SchedulerCodec, SchedulerOptions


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

_MANAGED_FLAGS = frozenset({
    "-p",
    "--partition",
    "-J",
    "--job-name",
    "-t",
    "--time",
    "-N",
    "--nodes",
    "-n",
    "--ntasks",
})
_MANAGED_PREFIXES = (
    "--partition=",
    "--job-name=",
    "--time=",
    "--nodes=",
    "--ntasks=",
)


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

    def __init__(self, salloc_cmd: Optional[str] = None) -> None:
        self.salloc_cmd = salloc_cmd or "salloc"

    def build(
        self,
        command: List[str],
        opts: Optional[SallocOptions] = None,
    ) -> List[str]:
        opts = opts or SallocOptions()
        if opts.resource:
            raise ValueError("resource is not supported by the Slurm backend")
        base = shlex.split(self.salloc_cmd)
        if not base:
            raise ValueError("salloc command is empty")
        for token in base:
            if token == "--":
                raise ValueError("XVERIF_SLURM_SALLOC must not include '--'")
            if token in _MANAGED_FLAGS or token.startswith(_MANAGED_PREFIXES):
                raise ValueError(
                    "XVERIF_SLURM_SALLOC must not preconfigure managed flags"
                )
        argv = list(base)
        argv.extend(opts.extra_args())
        argv.append("--")
        argv.extend(list(command))
        return argv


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
            ),
        )

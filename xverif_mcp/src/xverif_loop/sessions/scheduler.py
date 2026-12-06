"""Scheduler-neutral process codecs and submission options.

The loop runtime treats LSF and Slurm as peer schedulers.  Backend modules
own their command construction and line parsing; this module only defines the
small shared shapes the launcher/protocol layer depends on.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, Optional


@dataclass(frozen=True)
class SchedulerOptions:
    """Resolved scheduler request for one submission."""

    queue: Optional[str] = None
    resource: Optional[str] = None
    job_name: Optional[str] = None
    wall_time_minutes: Optional[str] = None
    propagate_environment: bool = False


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

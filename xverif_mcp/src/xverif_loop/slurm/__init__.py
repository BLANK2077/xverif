"""Slurm scheduler support for managed loop sessions and URG."""

from .salloc import (
    SLURM_CODEC,
    SallocOptions,
    SallocRunner,
    SlurmAdapter,
    is_slurm_framing,
    parse_slurm_job_id,
    slurm_job_gone,
)

__all__ = [
    "SLURM_CODEC",
    "SallocOptions",
    "SallocRunner",
    "SlurmAdapter",
    "is_slurm_framing",
    "parse_slurm_job_id",
    "slurm_job_gone",
]

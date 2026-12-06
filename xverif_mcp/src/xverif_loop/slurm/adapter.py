"""Compatibility import surface for the Slurm scheduler adapter."""

from .salloc import SLURM_CODEC, SallocOptions, SallocRunner, SlurmAdapter

__all__ = ["SLURM_CODEC", "SallocOptions", "SallocRunner", "SlurmAdapter"]

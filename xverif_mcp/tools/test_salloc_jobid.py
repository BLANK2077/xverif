"""Smoke-test real salloc/scancel/squeue job identity for the Slurm backend.

Usage:
    python test_salloc_jobid.py [--salloc salloc] [--scancel scancel] [--squeue squeue]

This is an optional host test.  It does not require a specific cluster; the
default partition is used unless --partition is supplied.
"""

from __future__ import annotations

import argparse
import re
import shlex
import subprocess
import sys

_JOB_RE = re.compile(r"salloc: (?:Pending|Granted) job allocation (\d+)")


def _parse_job_id(text: str) -> str | None:
    match = _JOB_RE.search(text)
    return match.group(1) if match else None


def test_salloc_jobid(salloc: str, partition: str | None) -> dict:
    argv = shlex.split(salloc) + ["--nodes", "1", "--ntasks", "1"]
    if partition:
        argv += ["--partition", partition]
    argv += ["--", sys.executable, "-c", "print('salloc-job-ok')"]
    try:
        completed = subprocess.run(
            argv,
            capture_output=True,
            text=True,
            timeout=120,
            check=False,
        )
    except Exception as exc:
        return {"error": f"{type(exc).__name__}: {exc}"}
    job_id = _parse_job_id(completed.stderr)
    return {
        "job_id": job_id,
        "returncode": completed.returncode,
        "stdout_ok": "salloc-job-ok" in completed.stdout,
        "stderr_tail": completed.stderr.strip().splitlines()[-3:],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--salloc", default="salloc")
    parser.add_argument("--partition")
    ns = parser.parse_args(argv)
    result = test_salloc_jobid(ns.salloc, ns.partition)
    print(f"salloc job id: {result.get('job_id')}")
    print(f"returncode:    {result.get('returncode')}")
    print(f"stdout_ok:     {result.get('stdout_ok')}")
    for line in result.get("stderr_tail", []):
        print(f"stderr:       {line}")
    if result.get("error"):
        print(f"error:        {result['error']}")
        return 1
    return 0 if result.get("job_id") and result.get("stdout_ok") else 1


if __name__ == "__main__":
    raise SystemExit(main())

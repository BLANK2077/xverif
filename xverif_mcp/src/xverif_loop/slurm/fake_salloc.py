"""A small fake of ``salloc`` for local tests.

It mirrors the framing lines produced by Slurm's salloc client and then runs
the requested command with stdin/stdout/stderr attached.  Fault-injection knobs
use the ``FAKE_SALLOC_*`` namespace, parallel to ``FAKE_BSUB_*``.
"""

from __future__ import annotations

import os
import signal
import subprocess
import sys
import time
from typing import List, Optional


def _env_int(name: str, default: int = 0) -> int:
    try:
        return int(os.environ.get(name, str(default)))
    except ValueError:
        return default


_FAKE_SALLOC_UNARY_FLAGS = frozenset({
    "--job-name",
    "-J",
    "--nodes",
    "-N",
    "--ntasks",
    "-n",
    "--partition",
    "-p",
    "--time",
    "-t",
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
    "-D",
    "--chdir",
    "--export",
    "--prolog",
    "--epilog",
    "--task-prolog",
    "--task-epilog",
    "-i",
    "--input",
    "-o",
    "--output",
    "-e",
    "--error",
    "-m",
    "--distribution",
})


def _split_command(argv: List[str]) -> List[str]:
    args = list(argv)
    while args:
        token = args[0]
        if token == "--":
            args.pop(0)
            break
        if not token.startswith("-"):
            break
        flag = args.pop(0)
        if flag in _FAKE_SALLOC_UNARY_FLAGS and args:
            args.pop(0)
    return args


def main(argv: Optional[List[str]] = None) -> int:
    raw_args = list(argv or sys.argv[1:])
    command = _split_command(raw_args)
    if not command:
        print("fake_salloc: missing command", file=sys.stderr)
        return 2
    if os.environ.get("FAKE_SALLOC_EXIT_BEFORE_READY"):
        print("fake_salloc: forced early exit", file=sys.stderr)
        return 77

    job_id = os.environ.get("FAKE_SALLOC_JOB_ID", str(os.getpid()))
    pending_delay_ms = _env_int("FAKE_SALLOC_PENDING_DELAY_MS")
    if pending_delay_ms > 0:
        print(f"salloc: Pending job allocation {job_id}", file=sys.stderr, flush=True)
        print(
            f"salloc: job {job_id} queued and waiting for resources",
            file=sys.stderr,
            flush=True,
        )
        time.sleep(pending_delay_ms / 1000.0)

    if os.environ.get("FAKE_SALLOC_STDOUT_FRAMING"):
        print(f"salloc: Granted job allocation {job_id}", flush=True)
    print(f"salloc: Granted job allocation {job_id}", file=sys.stderr, flush=True)
    print(
        "salloc: Nodes fake-node are ready for job",
        file=sys.stderr,
        flush=True,
    )

    stderr_lines = _env_int("FAKE_SALLOC_STDERR_LINES")
    for index in range(stderr_lines):
        print(f"fake_salloc stderr line {index}", file=sys.stderr, flush=True)

    child_env = dict(os.environ)
    drop_name = child_env.get("FAKE_SALLOC_DROP_ENV")
    if drop_name:
        child_env.pop(drop_name, None)
    mutate_name = child_env.get("FAKE_SALLOC_MUTATE_ENV")
    if mutate_name:
        child_env[mutate_name] = "fake-salloc-mutated"

    proc = subprocess.Popen(command, env=child_env)

    def _terminate_child(signum, frame):  # type: ignore[no-untyped-def]
        del frame
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        print(f"salloc: Relinquishing job allocation {job_id}", file=sys.stderr, flush=True)
        raise SystemExit(128 + int(signum))

    signal.signal(signal.SIGTERM, _terminate_child)
    signal.signal(signal.SIGINT, _terminate_child)

    kill_after = _env_int("FAKE_SALLOC_KILL_CHILD_AFTER_MS")
    if kill_after > 0:
        time.sleep(kill_after / 1000.0)
        if proc.poll() is None:
            proc.kill()

    rc = proc.wait()
    print(f"salloc: Relinquishing job allocation {job_id}", file=sys.stderr, flush=True)
    if os.environ.get("FAKE_SALLOC_EXIT_AFTER_READY"):
        return 88
    return rc


if __name__ == "__main__":
    raise SystemExit(main())

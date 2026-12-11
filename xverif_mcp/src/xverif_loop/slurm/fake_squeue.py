"""A small fake of ``squeue`` used only by fake-Slurm tests."""

from __future__ import annotations

import os
import sys
from typing import Sequence


def main(argv: Sequence[str] | None = None) -> int:
    del argv
    output = os.environ.get("FAKE_SQUEUE_OUTPUT")
    if output:
        sys.stdout.write(output)
        if not output.endswith("\n"):
            sys.stdout.write("\n")
    error = os.environ.get("FAKE_SQUEUE_ERROR")
    if error:
        sys.stderr.write(error)
        if not error.endswith("\n"):
            sys.stderr.write("\n")
    try:
        return int(os.environ.get("FAKE_SQUEUE_EXIT", "0"))
    except ValueError:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())

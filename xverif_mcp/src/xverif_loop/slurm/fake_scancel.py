"""A small fake of ``scancel`` used only by fake-Slurm tests."""

from __future__ import annotations

import os
import sys
from pathlib import Path
from typing import Sequence


def main(argv: Sequence[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if not args:
        return 2
    if os.environ.get("FAKE_SCANCEL_FAIL"):
        return 1
    log_path = os.environ.get("FAKE_SCANCEL_LOG")
    if log_path:
        Path(log_path).open("a", encoding="utf-8").write(" ".join(args) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

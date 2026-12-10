"""Isolated PyNPI writer for the active VDB's report-time exclusions."""
from __future__ import annotations

import json
import sys

from .backend import NpiCoverageBackend
from .errors import XcovError


def main() -> None:
    request = json.load(sys.stdin)
    expected = set(request["locators"])
    backend = NpiCoverageBackend(request["vdb"], exclusion_policy=request["policy"])
    try:
        backend._walk_report_exclusions(replay=expected)
        backend.save_exclusions("snapshot.el")
        backend.unload_exclusions()
        backend.load_exclusions(["snapshot.el"])
        if backend._walk_report_exclusions() != expected:
            raise XcovError("EXCLUSION_EXPORT_FAILED", "reloaded EL has different report-time exclusions")
    finally:
        backend.close()


if __name__ == "__main__":
    main()

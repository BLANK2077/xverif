#!/usr/bin/env python3
"""Probe export path policy for both xcov backends."""

from __future__ import annotations

import json
import os
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]


def fixture_vdb() -> pathlib.Path:
    import glob
    pattern = str(ROOT / ".xverif-test-cache" / "fixtures" /
                  "xcov.comprehensive" / "versions" / "*" / "resources" /
                  "comprehensive.vdb")
    return pathlib.Path(sorted(glob.glob(pattern))[-1]).resolve()


def run(backend: str, kind: str) -> dict:
    vdb = fixture_vdb()
    allowed = pathlib.Path(tempfile.mkdtemp(prefix="xcov-policy-root-"))
    env = dict(os.environ)
    env["XVERIF_HOME"] = str(ROOT)
    env["XVERIF_XCOV_BACKEND"] = backend
    env["XVERIF_XCOV_LOG_DIR"] = tempfile.mkdtemp(prefix="xcov-policy-log-")
    env["XVERIF_XCOV_EXPORT_ROOTS"] = str(allowed)
    if kind == "outside_roots":
        output = pathlib.Path(tempfile.mkdtemp(prefix="xcov-policy-outside-")) / "out"
    elif kind == "existing_directory":
        output = allowed / "existing"
        output.mkdir()
    elif kind == "dotdot":
        output = allowed / "a" / ".." / "b"
    else:
        raise ValueError(kind)
    requests = [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "c"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "export.code_coverage", "target": {"session_id": "c"},
         "args": {"scopes": ["top.u_core0"], "metrics": ["line"],
                  "output": {"path": str(output), "allow_absolute_path": True}}},
    ]
    process = subprocess.run(
        [str(ROOT / "tools" / "xcov"), "--stdio-loop"],
        input="\n".join(json.dumps(item) for item in requests) + "\n",
        capture_output=True, text=True, env=env, cwd=str(ROOT),
    )
    rows = [json.loads(line)["json"] for line in process.stdout.splitlines()
            if line.strip() and json.loads(line).get("type") != "ready"]
    result = rows[-1]
    return {"ok": result.get("ok"), "error": result.get("error"),
            "output": str(output)}


def main() -> int:
    results = {}
    for backend in ("urg", "ucapi"):
        results[backend] = {
            "outside_roots": run(backend, "outside_roots"),
            "existing_directory": run(backend, "existing_directory"),
            "dotdot": run(backend, "dotdot"),
        }
    print(json.dumps(results, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

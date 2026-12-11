#!/usr/bin/env python3
"""Probe CSV/EL backend round trips for capability parity."""

from __future__ import annotations

import glob
import json
import os
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]


def fixture_vdb() -> pathlib.Path:
    pattern = str(ROOT / ".xverif-test-cache" / "fixtures" /
                  "xcov.comprehensive" / "versions" / "*" / "resources" /
                  "comprehensive.vdb")
    return pathlib.Path(sorted(glob.glob(pattern))[-1]).resolve()


def run(backend: str, requests: list[dict]) -> list[dict]:
    env = dict(os.environ)
    env["XVERIF_HOME"] = str(ROOT)
    env["XVERIF_XCOV_BACKEND"] = backend
    env["XVERIF_XCOV_LOG_DIR"] = tempfile.mkdtemp(prefix="xcov-roundtrip-log-")
    env["XVERIF_XCOV_EXPORT_ROOTS"] = tempfile.gettempdir()
    process = subprocess.run(
        [str(ROOT / "tools" / "xcov"), "--stdio-loop"],
        input="\n".join(json.dumps(item) for item in requests) + "\n",
        capture_output=True, text=True, env=env, cwd=str(ROOT),
    )
    return [json.loads(line)["json"] for line in process.stdout.splitlines()
            if line.strip() and json.loads(line).get("type") != "ready"]


def req(rid: str, action: str, args: dict) -> dict:
    return {"api_version": "xcov.v1", "request_id": rid,
            "action": action, "target": {"session_id": "c"}, "args": args}


def open_req() -> dict:
    return {"api_version": "xcov.v1", "request_id": "0",
            "action": "session.open", "target": {"vdb": str(fixture_vdb())},
            "args": {"name": "c"}}


def metrics(response: dict) -> list:
    return [(row["metric"], row["covered"], row["coverable"])
            for row in response.get("data", {}).get("items", [])]


def produce(backend: str, out: pathlib.Path) -> dict:
    responses = run(backend, [
        open_req(),
        req("1", "exclude.instance.add",
            {"items": [{"scope": "top.u_core0", "reason": "roundtrip"}]}),
        req("2", "metrics.list", {}),
        req("3", "exclude.csv.export",
            {"directory": str(out / "csv"), "allow_absolute_path": True}),
        req("4", "export.exclude",
            {"output": {"path": str(out / "x.el"),
                        "allow_absolute_path": True}}),
    ])
    compile_out = out / "compile"
    compiled = run(backend, [
        open_req(),
        req("1", "exclude.csv.compile",
            {"directory": str(out / "csv"),
             "output_directory": str(compile_out),
             "allow_absolute_path": True}),
    ])
    files = []
    if compile_out.is_dir():
        files = sorted((str(path.relative_to(compile_out)), path.stat().st_size)
                       for path in compile_out.rglob("*") if path.is_file())
    return {
        "add": responses[1].get("ok"),
        "metrics": metrics(responses[2]),
        "csv": responses[3].get("ok"),
        "el": responses[4].get("ok"),
        "compile": compiled[1].get("ok"),
        "compile_error": compiled[1].get("error"),
        "compile_files": files,
        "csv_error": responses[3].get("error"),
        "el_error": responses[4].get("error"),
    }


def consume(backend: str, produced: str, out: pathlib.Path) -> dict:
    if produced == "csv":
        response = run(backend, [
            open_req(),
            req("1", "exclude.csv.apply",
                {"directory": str(out / "csv")}),
            req("2", "metrics.list", {}),
        ])
        return {"apply": response[1].get("ok"),
                "error": response[1].get("error"),
                "metrics": metrics(response[2])}
    response = run(backend, [
        open_req(),
        req("1", "exclude.load",
            {"paths": [str(out / "x.el")], "allow_absolute_path": True}),
        req("2", "metrics.list", {}),
    ])
    return {"load": response[1].get("ok"),
            "error": response[1].get("error"),
            "metrics": metrics(response[2])}


def main() -> int:
    root = pathlib.Path(tempfile.mkdtemp(prefix="xcov-roundtrip-"))
    results = {"produce": {}, "consume": {}}
    for backend in ("urg", "ucapi"):
        out = root / backend
        results["produce"][backend] = produce(backend, out)
        for artifact in ("csv", "el"):
            other = "ucapi" if backend == "urg" else "urg"
            results["consume"].setdefault(f"{backend}->{backend}", {})[artifact] = \
                consume(backend, artifact, out)
            results["consume"].setdefault(f"{backend}->{other}", {})[artifact] = \
                consume(other, artifact, out)
    print(json.dumps(results, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

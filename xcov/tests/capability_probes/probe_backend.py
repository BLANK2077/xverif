#!/usr/bin/env python3
"""Capability probe for the xcov urg/ucapi backends.

This script is intentionally self-contained and does not import the historical
tmp probe helpers. Run it twice and compare the JSON output; paths and elapsed
times are expected to differ, semantic results are not.
"""

from __future__ import annotations

import glob
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[3]

FIXTURES = {
    "comprehensive": ("xcov.comprehensive", "comprehensive.vdb"),
    "edge": ("xcov.modinfo_edge_layouts", "edge_cases.vdb"),
}


def fixture_vdb(key: str) -> pathlib.Path:
    fixture, vdb_name = FIXTURES[key]
    pattern = str(ROOT / ".xverif-test-cache" / "fixtures" / fixture /
                  "versions" / "*" / "resources" / vdb_name)
    matches = glob.glob(pattern)
    if not matches:
        raise SystemExit(f"fixture VDB missing: {pattern}")
    return pathlib.Path(sorted(matches)[-1]).resolve()


def request(request_id: str, action: str, args: dict) -> dict:
    return {
        "api_version": "xcov.v1",
        "request_id": request_id,
        "action": action,
        "target": {"session_id": "c"},
        "args": args,
    }


def open_request(vdb: pathlib.Path, policy: str = "default") -> dict:
    args = {"name": "c"}
    if policy != "default":
        args["exclusion_policy"] = policy
    return {
        "api_version": "xcov.v1",
        "request_id": "0",
        "action": "session.open",
        "target": {"vdb": str(vdb)},
        "args": args,
    }


def run_loop(backend: str, vdb: pathlib.Path, requests: list[dict]) -> dict:
    env = dict(os.environ)
    env["XVERIF_HOME"] = str(ROOT)
    env["XVERIF_XCOV_BACKEND"] = backend
    env["XVERIF_XCOV_LOG_DIR"] = tempfile.mkdtemp(prefix="xcov-probe-log-")
    export_root = pathlib.Path(tempfile.gettempdir())
    env["XVERIF_XCOV_EXPORT_ROOTS"] = str(export_root)
    process = subprocess.Popen(
        [str(ROOT / "tools" / "xcov"), "--stdio-loop"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, text=True, env=env, cwd=str(ROOT),
    )
    ready = process.stdout.readline()
    results = []
    for item in requests:
        started = time.perf_counter()
        process.stdin.write(json.dumps(item) + "\n")
        process.stdin.flush()
        line = process.stdout.readline()
        elapsed = time.perf_counter() - started
        try:
            payload = json.loads(line)["json"]
        except Exception:
            payload = {"ok": False, "error": {"message": line[:300]}}
        results.append({
            "request_id": item["request_id"],
            "action": item["action"],
            "elapsed_ms": round(elapsed * 1000.0, 3),
            "ok": payload.get("ok"),
            "error": payload.get("error"),
            "summary": payload.get("summary"),
            "data_items": payload.get("data", {}).get("items"),
            "data_structured": payload.get("data", {}).get("structured"),
        })
    process.stdin.write(json.dumps({
        "api_version": "xcov.v1", "request_id": "quit",
        "action": "stdio.quit",
    }) + "\n")
    process.stdin.flush()
    try:
        process.wait(timeout=15)
    except subprocess.TimeoutExpired:
        process.kill()
    return {
        "ready": ready.strip()[:200],
        "stderr_tail": process.stderr.read()[-800:],
        "export_root": str(export_root),
        "results": results,
    }


def main() -> int:
    probes = {}
    comprehensive = fixture_vdb("comprehensive")
    edge = fixture_vdb("edge")

    def build_requests(export_dir: pathlib.Path) -> list[dict]:
        return [
            open_request(comprehensive),
            request("1", "metrics.list", {}),
            request("2", "functional_coverage.summary",
                    {"group_by": "covergroup", "limits": {"max_items": 2}}),
            request("3", "functional_coverage.summary",
                    {"group_by": "coverpoint", "limits": {"max_items": 2}}),
            request("4", "functional_coverage.summary",
                    {"group_by": "cross", "limits": {"max_items": 2}}),
            request("5", "export.code_coverage", {
                "scopes": ["top.u_core0"], "metrics": ["line", "toggle"],
                "output": {"path": str(export_dir), "allow_absolute_path": True},
            }),
            request("6", "export.functional_coverage", {
                "output": {"path": str(export_dir / "functional"),
                           "allow_absolute_path": True},
            }),
            request("7", "export.assert", {
                "output": {"path": str(export_dir / "assert"),
                           "allow_absolute_path": True},
            }),
        ]

    probes["comprehensive"] = {"vdb": str(comprehensive)}
    for backend in ("urg", "ucapi"):
        export_dir = pathlib.Path(tempfile.mkdtemp(
            prefix=f"xcov-probe-code-{backend}-"))
        result = run_loop(backend, comprehensive, build_requests(export_dir))
        result["code_export_dir"] = str(export_dir)
        probes["comprehensive"][backend] = result

    strict_requests = [
        open_request(comprehensive, policy="strict"),
        request("1", "exclude.instance.add",
                {"items": [{"scope": "top.u_core0", "reason": "strict"}]}),
        request("2", "metrics.list", {}),
    ]
    probes["strict"] = {
        "urg": run_loop("urg", comprehensive, strict_requests),
        "ucapi": run_loop("ucapi", comprehensive, strict_requests),
    }

    instance_requests = [
        open_request(edge),
        request("1", "metrics.list", {}),
        request("2", "exclude.instance.add",
                {"items": [{"scope": "route_matrix", "recursive": True,
                            "reason": "probe"}]}),
        request("3", "exclude.instance.remove",
                {"items": [{"scope": "route_matrix", "recursive": True}]}),
        request("4", "metrics.list", {}),
    ]
    probes["instance"] = {
        "vdb": str(edge),
        "urg": run_loop("urg", edge, instance_requests),
        "ucapi": run_loop("ucapi", edge, instance_requests),
    }

    json.dump(probes, sys.stdout, indent=2, sort_keys=True)
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

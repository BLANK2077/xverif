#!/usr/bin/env python3
"""Probe exclude.add exports with artifacts from each backend."""

from __future__ import annotations

import glob
import json
import os
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]


def vdb() -> pathlib.Path:
    p = str(ROOT / ".xverif-test-cache" / "fixtures" / "xcov.comprehensive" /
            "versions" / "*" / "resources" / "comprehensive.vdb")
    return pathlib.Path(sorted(glob.glob(p))[-1]).resolve()


def run(backend: str, requests: list[dict]) -> list[dict]:
    env = dict(os.environ)
    env["XVERIF_HOME"] = str(ROOT)
    env["XVERIF_XCOV_BACKEND"] = backend
    env["XVERIF_XCOV_LOG_DIR"] = tempfile.mkdtemp(prefix="xcov-exp-log-")
    env["XVERIF_XCOV_EXPORT_ROOTS"] = tempfile.gettempdir()
    p = subprocess.run(
        [str(ROOT / "tools" / "xcov"), "--stdio-loop"],
        input="\n".join(json.dumps(x) for x in requests) + "\n",
        capture_output=True, text=True, env=env, cwd=str(ROOT))
    return [json.loads(line)["json"] for line in p.stdout.splitlines()
            if line.strip() and json.loads(line).get("type") != "ready"]


def req(rid: str, action: str, args: dict) -> dict:
    return {"api_version": "xcov.v1", "request_id": rid,
            "action": action, "target": {"session_id": "c"}, "args": args}


def open_req() -> dict:
    return {"api_version": "xcov.v1", "request_id": "0",
            "action": "session.open", "target": {"vdb": str(vdb())},
            "args": {"name": "c"}}


def produce(backend: str, out: pathlib.Path) -> dict:
    responses = run(backend, [
        open_req(),
        req("1", "export.code_coverage", {
            "scopes": ["top.u_core0"], "metrics": ["line", "toggle"],
            "output": {"path": str(out), "allow_absolute_path": True},
        }),
    ])
    artifacts = []
    for path in out.rglob("*.json"):
        try:
            payload = json.loads(path.read_text())
        except Exception:
            continue
        gap = None
        for candidate in payload.get("gaps", []):
            if candidate.get("gap_id"):
                gap = candidate
                break
        if gap is not None:
            artifacts.append({"path": str(path), "gap_id": gap["gap_id"],
                              "full_name": gap.get("full_name"),
                              "metric": payload.get("metric")})
    return {"export": responses[1].get("ok"),
            "error": responses[1].get("error"),
            "artifacts": artifacts}


def consume(backend: str, artifact: str, gap_id: str) -> dict:
    responses = run(backend, [
        open_req(),
        req("1", "exclude.add", {"exports": [{
            "path": artifact,
            "items": [{"gap_id": gap_id, "reason": "exports probe"}],
        }]}),
        req("2", "metrics.list", {}),
    ])
    return {"ok": responses[1].get("ok"),
            "error": responses[1].get("error"),
            "items": responses[1].get("data", {}).get("items"),
            "metrics": [(r["metric"], r["covered"], r["coverable"])
                        for r in responses[2].get("data", {}).get("items", [])]}


def main() -> int:
    root = pathlib.Path(tempfile.mkdtemp(prefix="xcov-exports-"))
    result = {"produce": {}, "consume": {}}
    for backend in ("urg", "ucapi"):
        out = root / backend
        result["produce"][backend] = produce(backend, out)
        for artifact in result["produce"][backend]["artifacts"][:2]:
            for consumer in ("urg", "ucapi"):
                result["consume"].setdefault(
                    f"{backend}->{consumer}", []).append({
                        "artifact": artifact,
                        "result": consume(consumer, artifact["path"],
                                          artifact["gap_id"]),
                    })
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

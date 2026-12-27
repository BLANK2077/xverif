"""xdebug response shaping shared by SDK-free loop clients."""
from __future__ import annotations

from typing import Any, Dict, Optional

Json = Dict[str, Any]
FORBIDDEN_NATIVE_SESSION_ACTIONS = {"session.open", "session.close", "session.kill", "session.gc", "session.doctor", "session.status", "session.list"}


def is_forbidden_native_session_action(action: str | None) -> bool:
    return action in FORBIDDEN_NATIVE_SESSION_ACTIONS


def forbidden_native_session_error(action: str | None, backend: str = "debug") -> Json:
    prefix = "xverif_cov" if backend == "cov" else "xverif_debug"
    if action == "session.open":
        tool, args = f"{prefix}_session_open", ({"name": "cov_a", "vdb": "<merged.vdb>"} if backend == "cov" else {"name": "case_a", "fsdb": "<waves.fsdb>"})
    elif action in {"session.close", "session.kill"}:
        if backend == "cov" and action == "session.kill":
            tool, args = f"{prefix}_session_kill", {"session_id": "cov_a"}
        else:
            tool, args = f"{prefix}_session_close", {"session_id": "cov_a" if backend == "cov" else "case_a"}
            if backend == "debug" and action == "session.kill":
                args["mode"] = "force"
    elif action in {"session.doctor", "session.status"}:
        tool, args = f"{prefix}_session_doctor", {"session_id": "cov_a" if backend == "cov" else "case_a"}
    elif action == "session.gc":
        tool, args = f"{prefix}_session_gc", {}
    else:
        tool, args = f"{prefix}_session_list", {}
    return {"ok": False, "error": {"code": "NATIVE_SESSION_ACTION_FORBIDDEN", "message": f"MCP {backend} query does not allow native lifecycle action {action or 'session.*'}; use {prefix}_session_* tools for managed session lifecycle", "recoverable": True, "error_layer": "wrapper", "correct_example": {"tool": tool, "args": args}}}


def translate_native_example_for_query(
    response: Json,
    *,
    session_id: Optional[str],
    tool_name: str = "xverif_debug_query",
) -> Json:
    out = dict(response)
    error = out.get("error")
    if not isinstance(error, dict):
        return out
    example = error.get("correct_example")
    if not isinstance(example, dict):
        return out
    args: Json = {
        "action": example.get("action") or out.get("action"),
        "args": (
            example.get("args")
            if isinstance(example.get("args"), dict)
            else {}
        ),
    }
    if session_id is not None:
        args["session_id"] = session_id
    if tool_name == "xverif_debug_query":
        for key in ("limits",):
            if isinstance(example.get(key), dict):
                args[key] = example[key]
    error = dict(error)
    error["correct_example"] = {"tool": tool_name, "args": args}
    error.pop("example_note", None)
    out["error"] = error
    return out

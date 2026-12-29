"""Stateless CLI runner for non-session tools (xbit, xentry, xloc, xsva)."""
from __future__ import annotations

import json
import os
import subprocess
from typing import Any, Dict, List, Optional, Union

from xverif_loop.config import (
    default_tool_path,
    resolve_mcp_cli_timeout,
    validate_positive_timeout,
)
from xverif_loop.lsf.protocol import terminate_process_group
from .errors import bad_json, bad_xout, cli_failed, tool_timeout
from .framing import strict_json_loads, validate_xout_text

Json = Dict[str, Any]


def _as_text(value: object) -> str:
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return str(value)


def _parse_native_error_xout(text: str) -> Optional[Json]:
    """Extract structured error fields from a contract-shaped native error XOUT."""
    import re
    lines = text.splitlines()
    if not lines:
        return None
    header = lines[0].strip()
    is_direct_error = (
        header.startswith("@xdebug.error.")
        or header.startswith("@xcov.error.")
        or (header.startswith("@xcov.v1 ") and " error " in header)
    )
    fields: Dict[str, Any] = {}
    in_error = is_direct_error
    current_section: Optional[str] = None
    validation_headers: Optional[List[str]] = None
    bool_keys = {
        "recoverable", "issues_truncated", "unreachable", "cleanup_succeeded",
        "termination_confirmed", "scan_complete", "analysis_complete",
    }
    int_keys = {
        "issue_count", "max_bytes", "received_bytes", "max_request_bytes",
        "max_response_bytes", "expected_size_bytes", "actual_size_bytes",
        "total_count", "returned_count", "timeout_ms", "requested_count",
        "removed_count", "retained_count",
    }
    list_keys = {
        "available_values", "required_any_of", "mutually_exclusive",
        "truncation_scopes", "failed_session_ids",
    }
    scalar_keys = {
        "error_layer", "invalid_arg", "expected",
        "received_type", "received", "did_you_mean", "missing_name",
        "missing_resource", "example_note", "cause_code",
        "schema_path", "health_status", "session_id",
        "limit_name", "manifest_path", "manifest_field", "startup_reason",
        "diagnostic_log", "transport", "phase", "resource",
        "session_mode", "session_transport", "session_state",
        "backend_error_code", "expected_path", "actual_path",
        "expected_sha256", "actual_sha256", "change_kind", "resource_path",
        "idle_sec", "idle_timeout_sec", "exit_status", "compensation_status",
        "cancel_state", "signal", "time", "query", "stream", "entry",
        "expression", "cause", "action",
    }
    for line in lines[1:]:
        if not line.strip():
            continue
        stripped = line.strip()
        if stripped == "error:":
            in_error = True
            current_section = "error"
            validation_headers = None
            continue
        if stripped.endswith(":") and not line.startswith((" ", "\t")):
            section = stripped[:-1].strip()
            validation_headers = None
            if section in {
                "correct_example", "next_actions", "candidates",
                "validation_issues", "advisories",
            }:
                current_section = section
                in_error = True
                continue
            current_section = section
            continue
        if not in_error:
            continue
        if current_section == "next_actions":
            fields.setdefault("next_actions", []).append(stripped)
            continue
        if current_section == "candidates":
            fields.setdefault("candidates", []).append(stripped)
            continue
        if current_section == "advisories":
            fields.setdefault("advisories", []).append(stripped)
            continue
        if current_section == "validation_issues":
            if validation_headers is None:
                meta_match = re.match(r"^(issue_count|issues_truncated)\s*:\s?(.*)$", stripped)
                if meta_match:
                    mkey, mval = meta_match.group(1), meta_match.group(2).strip()
                    if mkey == "issue_count":
                        try:
                            fields["issue_count"] = int(mval)
                        except ValueError:
                            pass
                    else:
                        fields["issues_truncated"] = mval == "true"
                    continue
            parts = [part.strip() for part in re.split(r"\s{2,}", stripped) if part.strip()]
            if (
                validation_headers is None
                and len(parts) >= 2
                and parts[0] in {"path", "code", "field"}
            ):
                validation_headers = parts
                continue
            if validation_headers and len(parts) >= 2:
                issue: Dict[str, Any] = {}
                for idx, col in enumerate(validation_headers):
                    if idx < len(parts):
                        issue[col] = parts[idx]
                fields.setdefault("validation_issues", []).append(issue)
            else:
                fields.setdefault("validation_issues", []).append(stripped)
            continue
        match = re.match(r"^([A-Za-z0-9_.-]+)\s*:\s?(.*)$", stripped)
        if not match:
            continue
        key, value = match.group(1), match.group(2).strip()
        if key in {"json", "correct_example"}:
            try:
                fields["correct_example"] = strict_json_loads(value)
            except (json.JSONDecodeError, ValueError):
                pass
            continue
        if key == "next_actions":
            try:
                parsed = strict_json_loads(value)
                if isinstance(parsed, list):
                    fields["next_actions"] = parsed
                    continue
            except (json.JSONDecodeError, ValueError):
                pass
            if value:
                fields.setdefault("next_actions", []).append(value)
            continue
        if key == "requires":
            try:
                parsed = strict_json_loads(value)
                if isinstance(parsed, list):
                    fields["requires"] = parsed
                    continue
            except (json.JSONDecodeError, ValueError):
                pass
            fields["requires"] = value
            continue
        if key in {"code", "message"}:
            if current_section in {None, "error"} or key not in fields:
                fields[key] = value
            continue
        if key in bool_keys:
            fields[key] = value == "true"
        elif key in int_keys:
            try:
                fields[key] = int(value)
            except ValueError:
                pass
        elif key in list_keys:
            try:
                parsed = strict_json_loads(value)
                if isinstance(parsed, list):
                    fields[key] = parsed
                    continue
            except (json.JSONDecodeError, ValueError):
                pass
            fields[key] = [item.strip() for item in value.split(",") if item.strip()]
        elif key in scalar_keys:
            fields[key] = value
        elif key.startswith("detail."):
            try:
                fields[key] = strict_json_loads(value)
            except (json.JSONDecodeError, ValueError):
                fields[key] = value
    if "code" not in fields and "message" not in fields:
        return None
    if isinstance(fields.get("received"), str):
        rtype = fields.get("received_type")
        if rtype in {"integer", "number", "boolean", "null", "array", "object"}:
            try:
                fields["received"] = strict_json_loads(fields["received"])
            except (json.JSONDecodeError, ValueError):
                pass
    fields.setdefault("code", "TOOL_ERROR")
    fields.setdefault("message", "native tool returned an error")
    fields.setdefault("recoverable", True)
    fields.setdefault("error_layer", "handler")
    return fields


class StatelessCliRunner:
    def __init__(self, timeout_sec: Optional[float] = None) -> None:
        self.timeout_sec = (
            resolve_mcp_cli_timeout()
            if timeout_sec is None
            else validate_positive_timeout(timeout_sec, source="timeout_sec")
        )

    def _effective_timeout(self, timeout_sec: Optional[float]) -> float:
        return (
            self.timeout_sec
            if timeout_sec is None
            else validate_positive_timeout(timeout_sec, source="timeout_sec")
        )

    def tool_path(self, tool: str) -> str:
        return default_tool_path(tool)

    def run_json(
        self,
        tool: str,
        argv: List[str],
        input_text: Optional[str] = None,
        timeout_sec: Optional[float] = None,
        extra_env: Optional[Dict[str, str]] = None,
        cwd: Optional[str] = None,
        tool_bin: Optional[str] = None,
        env_override: Optional[Dict[str, str]] = None,
    ) -> Json:
        effective_timeout = self._effective_timeout(timeout_sec)
        raw = self._run_raw(tool, argv, input_text, effective_timeout, extra_env,
                            cwd=cwd, tool_bin=tool_bin, env_override=env_override)
        if raw.get("timed_out"):
            return tool_timeout(
                tool,
                effective_timeout,
                stdout_tail=raw["stdout"],
                stderr_tail=raw["stderr"],
            )
        try:
            payload = strict_json_loads(raw["stdout"])
        except (json.JSONDecodeError, ValueError):
            if raw["exit_code"] != 0:
                return cli_failed(tool, raw["exit_code"], raw["stdout"], raw["stderr"])
            return bad_json(tool, raw["stdout"], raw["stderr"])
        if not isinstance(payload, dict) or not isinstance(payload.get("ok"), bool):
            return bad_json(tool, raw["stdout"], raw["stderr"])
        if raw["exit_code"] != 0 and payload["ok"]:
            return cli_failed(tool, raw["exit_code"], raw["stdout"], raw["stderr"])
        return payload

    def run_text(
        self,
        tool: str,
        argv: List[str],
        input_text: Optional[str] = None,
        timeout_sec: Optional[float] = None,
        extra_env: Optional[Dict[str, str]] = None,
        cwd: Optional[str] = None,
    ) -> Union[str, Json]:
        effective_timeout = self._effective_timeout(timeout_sec)
        raw = self._run_raw(tool, argv, input_text, effective_timeout, extra_env,
                            cwd=cwd)
        if raw.get("timed_out"):
            return tool_timeout(
                tool,
                effective_timeout,
                stdout_tail=raw["stdout"],
                stderr_tail=raw["stderr"],
            )
        if raw["exit_code"] != 0:
            return cli_failed(tool, raw["exit_code"], raw["stdout"],
                              raw["stderr"])
        return raw["stdout"]

    def run_xout(
        self,
        tool: str,
        argv: List[str],
        input_text: Optional[str] = None,
        timeout_sec: Optional[float] = None,
        extra_env: Optional[Dict[str, str]] = None,
        cwd: Optional[str] = None,
        tool_bin: Optional[str] = None,
        env_override: Optional[Dict[str, str]] = None,
    ) -> Union[str, Json]:
        effective_timeout = self._effective_timeout(timeout_sec)
        raw = self._run_raw(tool, argv, input_text, effective_timeout, extra_env,
                            cwd=cwd, tool_bin=tool_bin, env_override=env_override)
        if raw.get("timed_out"):
            return tool_timeout(
                tool,
                effective_timeout,
                stdout_tail=raw["stdout"],
                stderr_tail=raw["stderr"],
            )
        try:
            expected_action = None
            if tool in {"xdebug", "xcov"} and input_text:
                try:
                    request = strict_json_loads(input_text)
                except (json.JSONDecodeError, ValueError):
                    request = None
                if isinstance(request, dict) and isinstance(request.get("action"), str):
                    expected_action = request["action"]
            validate_xout_text(raw["stdout"], tool=tool, expected_action=expected_action)
        except ValueError:
            if raw["exit_code"] != 0:
                return cli_failed(tool, raw["exit_code"], raw["stdout"], raw["stderr"])
            return bad_xout(tool, raw["stdout"], raw["stderr"])
        if raw["exit_code"] != 0:
            if tool in {"xdebug", "xcov"} and raw["exit_code"] == 1:
                parsed = _parse_native_error_xout(raw["stdout"])
                error = parsed if parsed else {
                    "code": "TOOL_ERROR",
                    "message": "native tool returned a tool-level error",
                    "recoverable": True,
                    "error_layer": "handler",
                }
                return {
                    "ok": False,
                    "tool": tool,
                    "exit_code": raw["exit_code"],
                    "xout": raw["stdout"],
                    "error": error,
                }
            return cli_failed(tool, raw["exit_code"], raw["stdout"], raw["stderr"])
        return raw["stdout"]

    def _run_raw(
        self,
        tool: str,
        argv: List[str],
        input_text: Optional[str] = None,
        timeout_sec: Optional[float] = None,
        extra_env: Optional[Dict[str, str]] = None,
        cwd: Optional[str] = None,
        tool_bin: Optional[str] = None,
        env_override: Optional[Dict[str, str]] = None,
    ) -> dict:
        cmd = [tool_bin or self.tool_path(tool)] + argv
        env = dict(env_override) if env_override is not None else dict(os.environ)
        if extra_env:
            env.update(extra_env)
        effective_timeout = self._effective_timeout(timeout_sec)
        try:
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                env=env,
                cwd=cwd or os.getcwd(),
                # Isolate the process group so a timed-out tool cannot leave
                # grandchildren behind.
                start_new_session=True,
            )
        except OSError as exc:
            return {"exit_code": -1, "stdout": "", "stderr": "",
                    "error_type": type(exc).__name__}
        try:
            stdout, stderr = proc.communicate(
                input=input_text,
                timeout=effective_timeout,
            )
        except subprocess.TimeoutExpired as exc:
            cleanup = terminate_process_group(proc)
            stdout, stderr = proc.communicate()
            return {
                "exit_code": -1,
                "stdout": _as_text(stdout) if stdout is not None else _as_text(exc.output),
                "stderr": _as_text(stderr) if stderr is not None else _as_text(exc.stderr),
                "timed_out": True,
                "cleanup": cleanup,
            }
        return {"exit_code": proc.returncode, "stdout": stdout,
                "stderr": stderr}

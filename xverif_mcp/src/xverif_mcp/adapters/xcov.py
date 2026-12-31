"""Stateful xcov adapter for VCS/Verdi coverage database queries."""
from __future__ import annotations

from typing import Any, Dict, Optional

from xverif_loop.config import RuntimeConfig, default_xcov_bin, resolve_mcp_runtime_config
from xverif_loop.json_contract import strict_json_dumps
from xverif_loop.logging import StructuredLogger, resolve_logger
from xverif_loop.sessions.session_manager import McpSessionManager
from xverif_loop.toolchains import (
    ToolchainConfigError,
    ToolchainResolutionError,
    load_toolchains_config,
    resolve_toolchain_for_session,
)

Json = Dict[str, Any]


_XCOV_SESSION_TOOLS: Dict[str, Json] = {
    "session.open": {
        "tool": "xverif_cov_session_open",
        "required": ["name", "vdb"],
        "properties": {
            "name": {"type": "string", "description": "Stable name for the new managed coverage session."},
            "vdb": {"type": "string", "description": "VDB path to open."},
            "run_manifest": {"type": "string", "description": "Optional published run-manifest path to verify before opening."},
            "queue": {"type": "string", "description": "Optional LSF -q queue or Slurm --partition override."},
            "resource": {"type": "string", "description": "Optional LSF -R resource requirement override; rejected on Slurm (use salloc_args)."},
            "bsub_args": {"type": "string", "description": "LSF-only override for default bsub flags (supports -q/-R/-M/-n/-m/-P/-G/-app/-sla/-x etc., executable locked); rejected on direct/Slurm."},
            "salloc_args": {"type": "string", "description": "Slurm-only override for default salloc flags (supports -p/--partition/--mem/-c/-C/-w/--exclusive etc., executable locked); rejected on direct/LSF."},
            "toolchain": {"type": "string", "description": "Optional explicit toolchain key from XVERIF_TOOLCHAINS_CONFIG."},
        },
    },
    "session.status": {
        "tool": "xverif_cov_session_doctor",
        "required": ["session_id"],
        "properties": {
            "session_id": {"type": "string", "description": "Managed session identifier."},
            "verbose": {"type": "boolean", "default": False, "description": "Include native session.status response."},
        },
    },
    "session.close": {
        "tool": "xverif_cov_session_close",
        "required": ["session_id"],
        "properties": {
            "session_id": {"type": "string", "description": "Managed session identifier to close."},
            "confirm_discard_reasons": {"type": "boolean", "default": False, "description": "Explicitly confirm discarding unpersisted exclusion reasons."},
        },
    },
}


class XverifCoverageAdapter:
    def __init__(
        self,
        mode: Optional[str] = None,
        startup_timeout_sec: Optional[float] = None,
        request_timeout_sec: Optional[float] = None,
        *,
        session_manager: Any = None,
        runtime: RuntimeConfig | None = None,
        logger: StructuredLogger | None = None,
    ) -> None:
        self.runtime = (runtime or resolve_mcp_runtime_config()).with_overrides(
            backend=mode,
            startup_timeout_sec=startup_timeout_sec,
            request_timeout_sec=request_timeout_sec,
        )
        self.logger = logger or resolve_logger(self.runtime)
        self.mode = self.runtime.backend
        self._sessions = session_manager
        if self._sessions is None:
            self._sessions = McpSessionManager(
                runtime=self.runtime,
                xdebug_bin=default_xcov_bin(),
                backend="xcov",
                api_version="xcov.v1",
                ready_protocol="xcov-stdio-loop",
                target_key="vdb",
                recovery_tool="xverif_cov_session_open",
                logger=self.logger,
            )

    def actions(self) -> Json:
        native = self._one_shot({"api_version": "xcov.v1", "action": "actions"})
        if not isinstance(native, dict) or native.get("ok") is not True:
            return native
        data = native.get("data")
        items = data.get("items") if isinstance(data, dict) else None
        if not isinstance(items, list):
            return native
        filtered = [
            item for item in items
            if not (isinstance(item, dict) and item.get("name") in _XCOV_SESSION_TOOLS)
        ]
        summary = dict(native.get("summary") or {})
        summary["total_count"] = len(filtered)
        summary["returned_count"] = len(filtered)
        projected_actions: Json = {
            "ok": True,
            "action": "actions",
            "summary": summary,
            "data": {"items": filtered},
        }
        if native.get("warnings"):
            projected_actions["warnings"] = list(native["warnings"])
        return projected_actions

    def schema(self, action: str, kind: str = "request") -> Json:
        native = self._one_shot({
            "api_version": "xcov.v1", "action": "schema",
            "args": {"action": action, "kind": kind},
        })
        if not isinstance(native, dict) or native.get("ok") is not True:
            return native
        data = native.get("data")
        schema = data.get("schema") if isinstance(data, dict) else None
        if not isinstance(schema, dict):
            return native
        native_warnings = tuple(native.get("warnings") or ())
        if kind == "response":
            return self._attach_warnings(
                {
                    "ok": True,
                    "action": "schema",
                    "summary": {"action": action, "kind": "response", "view": "response"},
                    "data": {"schema": schema},
                },
                native_warnings,
            )
        if action in _XCOV_SESSION_TOOLS:
            spec = _XCOV_SESSION_TOOLS[action]
            args_schema: Json = {
                "type": "object",
                "properties": spec["properties"],
                "additionalProperties": False,
            }
            if spec.get("required"):
                args_schema["required"] = spec["required"]
            minimal = {name: f"<{name}>" for name in spec.get("required", [])}
            return self._attach_warnings(
                {
                    "ok": True,
                    "action": "schema",
                    "summary": {"action": action, "kind": "request", "view": "mcp"},
                    "data": {
                        "call_with": spec["tool"],
                        "description": schema.get("description", ""),
                        "session_contract": {"mode": "dedicated_tool"},
                        "args_schema": args_schema,
                        "minimal_call": minimal,
                    },
                },
                native_warnings,
            )
        props = schema.get("properties") if isinstance(schema.get("properties"), dict) else {}
        args_schema = props.get("args", {"type": "object", "properties": {}, "additionalProperties": False})
        minimal_call: Json = {"session_id": "<session_id>", "action": action}
        example = schema.get("x-correct-example")
        if isinstance(example, dict) and isinstance(example.get("args"), dict) and example["args"]:
            minimal_call["args"] = example["args"]
        projected: Json = {
            "call_with": "xverif_cov_query",
            "session_contract": {"session_id": "required"},
            "args_schema": args_schema,
            "minimal_call": minimal_call,
        }
        if isinstance(schema.get("description"), str) and schema["description"]:
            projected["description"] = schema["description"]
        return self._attach_warnings(
            {
                "ok": True,
                "action": "schema",
                "summary": {"action": action, "kind": "request", "view": "mcp"},
                "data": projected,
            },
            native_warnings,
        )

    def _resolve_one_shot_toolchain(
        self, target: Optional[Json] = None
    ) -> tuple[Optional[str], Optional[dict[str, str]], tuple[str, ...], Optional[Json]]:
        try:
            cfg = load_toolchains_config()
        except ToolchainConfigError as exc:
            return None, None, (), {
                "ok": False,
                "error": {
                    "code": "TOOLCHAIN_CONFIG_ERROR",
                    "message": str(exc),
                    "error_layer": "toolchain_router",
                },
            }
        if cfg is None:
            return None, None, (), None
        vdb = target.get("vdb") if isinstance(target, dict) else None
        try:
            resolved = resolve_toolchain_for_session(
                config=cfg,
                backend="xcov",
                vdb=(vdb if isinstance(vdb, str) and vdb else None),
                allow_explicit_toolchain=False,
            )
        except ToolchainResolutionError as exc:
            return None, None, (), exc.to_error_response()
        return resolved.tool_bin, resolved.env, resolved.warnings, None

    @staticmethod
    def _attach_warnings(result: Any, warnings: tuple[str, ...]) -> Any:
        if not warnings or not isinstance(result, dict):
            return result
        if result.get("ok") is False and isinstance(result.get("error"), dict):
            existing = list(result["error"].get("warnings") or [])
            for item in warnings:
                if item not in existing:
                    existing.append(item)
            result["error"]["warnings"] = existing
            return result
        existing = list(result.get("warnings") or [])
        for item in warnings:
            if item not in existing:
                existing.append(item)
        result["warnings"] = existing
        return result

    def request(self, request: Json, output_format: str = "xout") -> Any:
        from xverif_mcp.runner import StatelessCliRunner
        from xverif_loop.xdebug_errors import translate_native_example_for_query

        req = dict(request)
        req.setdefault("api_version", "xcov.v1")
        action_name = req.get("action")
        tool_bin, env_override, tc_warnings, err = self._resolve_one_shot_toolchain(req.get("target"))
        if err is not None:
            return err
        runner = StatelessCliRunner()
        input_text = strict_json_dumps(req)
        extra_kwargs: Json = {}
        if tool_bin is not None or env_override is not None:
            extra_kwargs["tool_bin"] = tool_bin
            extra_kwargs["env_override"] = env_override
        if output_format == "xout":
            result = runner.run_xout("xcov", ["-"], input_text, **extra_kwargs)
            if isinstance(result, dict) and not result.get("ok", True):
                err_obj = dict(result["error"]) if isinstance(result.get("error"), dict) else result.get("error")
                if isinstance(err_obj, dict) and isinstance(action_name, str) and err_obj.get("action") == action_name:
                    err_obj.pop("action", None)
                clean: Json = {
                    "ok": False,
                    "error": err_obj,
                }
                if isinstance(action_name, str) and action_name:
                    clean["action"] = action_name
                translated = translate_native_example_for_query(
                    clean, session_id=None, tool_name="xverif_cov_query",
                )
                return self._attach_warnings(translated, tc_warnings)
            return self._attach_warnings(result, tc_warnings)
        if output_format == "json":
            result = runner.run_json("xcov", ["--json", "-"], input_text, **extra_kwargs)
            if isinstance(result, dict) and not result.get("ok", True):
                translated = translate_native_example_for_query(
                    result, session_id=None, tool_name="xverif_cov_query",
                )
                return self._attach_warnings(translated, tc_warnings)
            return self._attach_warnings(result, tc_warnings)
        return {
            "ok": False,
            "error": {
                "code": "INVALID_ARGUMENT",
                "message": "output_format='envelope' requires a managed stdio-loop session; one-shot xcov requests support xout or json",
                "recoverable": True,
                "error_layer": "wrapper",
            },
        }

    def _one_shot(self, req: Json) -> Json:
        from xverif_mcp.runner import StatelessCliRunner
        req = dict(req)
        tool_bin, env_override, tc_warnings, err = self._resolve_one_shot_toolchain(req.get("target"))
        if err is not None:
            return err
        runner = StatelessCliRunner()
        payload = strict_json_dumps(req)
        if tool_bin is None and env_override is None:
            return self._attach_warnings(runner.run_json("xcov", ["--json", "-"], payload), tc_warnings)
        return self._attach_warnings(
            runner.run_json(
                "xcov",
                ["--json", "-"],
                payload,
                tool_bin=tool_bin,
                env_override=env_override,
            ),
            tc_warnings,
        )

    def session_open(self, name: str, vdb: str, run_manifest: Optional[str] = None, **kwargs: Any) -> Json:
        return self._sessions.open_session(
            name=name, fsdb=vdb, run_manifest=run_manifest, **kwargs
        )

    def session_list(self, **kwargs: Any) -> Json:
        return self._sessions.list_sessions(**kwargs)

    def session_close(
        self,
        session_id: str,
        *,
        confirm_discard_reasons: bool = False,
    ) -> Json:
        return self._sessions.close_session(
            session_id,
            confirm_discard_reasons=confirm_discard_reasons,
        )

    def session_doctor(self, session_id: str, verbose: bool = False) -> Json:
        return self._sessions.doctor_session(session_id, verbose=verbose)

    def session_kill(self, session_id: str) -> Json:
        return self._sessions.kill_session(session_id)

    def session_gc(self, verbose: bool = False) -> Json:
        return self._sessions.gc_sessions(verbose=verbose)

    def close_all(self) -> None:
        self._sessions.close_all()

    def query(self, **kwargs: Any) -> Any:
        if kwargs.get("output_format", "xout") != "xout":
            return self._sessions.query(**kwargs)
        response = self._sessions.query(**kwargs, retain_transport_envelope=True)
        if not isinstance(response, dict):
            return response
        if response.get("ok") is not True:
            if isinstance(response.get("json"), dict):
                return response["json"]
            return response
        if "payload_format" in response:
            from xverif_mcp.framing import frame_transport_xout
            return frame_transport_xout(response, tool="xcov")
        return response.get("xout", response)

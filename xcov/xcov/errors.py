from __future__ import annotations

from typing import Any, Dict

Json = Dict[str, Any]


class XcovError(Exception):
    def __init__(self, code: str, message: str, **detail: Any) -> None:
        super().__init__(message)
        self.code = code
        self.message = message
        self.detail = detail

    def to_json(self) -> Json:
        err: Json = {"code": self.code, "message": self.message}
        layer = self.detail.get("error_layer")
        if not isinstance(layer, str) or not layer:
            if self.code in {"SCHEMA_INVALID", "API_VERSION_UNSUPPORTED", "INVALID_JSON"}:
                layer = "schema"
            else:
                layer = "handler"
        err["recoverable"] = bool(self.detail.get("recoverable", True))
        err["error_layer"] = layer
        structured = (
            "invalid_arg", "expected", "received", "received_type",
            "available_values", "did_you_mean", "required_any_of",
            "mutually_exclusive", "requires", "correct_example",
            "missing_name", "missing_resource", "next_actions",
            "cause_code", "schema_path",
        )
        for key in structured:
            if key in self.detail and self.detail[key] is not None:
                err[key] = self.detail[key]
        if "invalid_arg" not in err and isinstance(self.detail.get("path"), str):
            path = self.detail["path"]
            arg = path[2:] if path.startswith("$.") else path
            if arg and arg != "$":
                err["invalid_arg"] = arg
        if isinstance(self.detail.get("expected"), str):
            err["expected"] = self.detail["expected"]
        for key, value in self.detail.items():
            err[f"detail.{key}"] = value
        return err


def error_response(action: str, request_id: str, code: str, message: str,
                   **detail: Any) -> Json:
    err = XcovError(code, message, **detail)
    response_action = action if action else "error"
    return {
        "ok": False,
        "api_version": "xcov.v1",
        "request_id": request_id,
        "action": response_action,
        "summary": {
            "total_count": 0,
            "returned_count": 0,
            "response_truncated": False,
            "scan_complete": False,
            "analysis_complete": False,
            "truncation_scopes": [],
        },
        "data": {},
        "error": err.to_json(),
        "warnings": [],
    }

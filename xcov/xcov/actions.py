from __future__ import annotations

from collections import defaultdict
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import tempfile
import time
from typing import Any, Dict, Iterable, List, Optional

from .backend import METRICS, _canonical_assertion_kind
from .coverage_contract import is_score_bearing_row
from .errors import XcovError, error_response
from .exclusions_csv import (
    ASSERTION_KINDS,
    FILE_NAMES,
    KINDS,
    ExclusionDocument,
    ExclusionGroup,
    _validate_row,
    exclusion_paths,
    format_document,
    format_directory,
    parse_document,
    parse_directory,
    resolve_documents,
)
from .logging import (log_action_event, request_summary_for_log,
                      response_summary_for_log, update_session_manifest)
from .limits import (
    MAX_ARTIFACT_BYTES,
    MAX_EXPORT_SCOPES,
    MAX_GAP_ROWS,
    enforce_count,
    enforce_response_budget,
)
from .protocol import (
    completeness_summary,
    normalize_request,
    ok_response,
    validate_action_token,
)
from .provenance import resource_sha256, validate_run_manifest
from .query import (apply_output, coverage_pct, filter_items, filters_summary,
                    query_args, resolve_artifact_path, sort_items)
from .schemas import (
    schema_actions,
    schema_for_action,
    validate_request as validate_action_request,
    validate_response as validate_action_response,
)
from .session import SessionManager

Json = Dict[str, Any]


@dataclass(frozen=True)
class ActionContract:
    name: str
    handler: str
    needs_session: bool
    use_when: str
    do_not_use_when: str

    def validate_request(self, req: Json) -> None:
        if req.get("action") != self.name:
            raise XcovError(
                "INTERNAL_CONTRACT_ERROR",
                "registry action does not match request action",
                registry_action=self.name,
            )
        validate_action_request(req)

    @property
    def request_schema(self) -> Json:
        return schema_for_action(self.name, "request")

    @property
    def response_schema(self) -> Json:
        return schema_for_action(self.name, "response")

    def validate_response(self, rsp: Json) -> None:
        validate_action_response(self.name, rsp)


ACTION_REGISTRY: Dict[str, ActionContract] = {
    "actions": ActionContract(
        "actions", "_actions", False,
        "Discover every canonical xcov.v1 action and its selection boundary.",
        "Do not use when the exact request or response schema for one known action is needed.",
    ),
    "schema": ActionContract(
        "schema", "_schema", False,
        "Read the strict request or response contract for one canonical action.",
        "Do not use to execute a coverage query.",
    ),
    "session.open": ActionContract(
        "session.open", "_session_open", False,
        "Open exactly one requested VDB in a new named coverage session.",
        "Do not use an existing session_id; close it explicitly before opening another VDB under that name.",
    ),
    "session.status": ActionContract(
        "session.status", "_session_status", False,
        "Inspect one live coverage session without scanning coverage objects.",
        "Do not use to query coverage scores or holes.",
    ),
    "session.close": ActionContract(
        "session.close", "_session_close", False,
        "Close one live coverage session and release its backend.",
        "Do not use before all queries against that session are complete.",
    ),
    "tests.list": ActionContract(
        "tests.list", "_tests_list", True,
        "List coverage tests present in the opened VDB.",
        "Do not use for hierarchy scopes or coverage metrics.",
    ),
    "metrics.list": ActionContract(
        "metrics.list", "_metrics_list", True,
        "Summarize merged coverage metrics for a scope.",
        "Do not use when hierarchy holes or individual source evidence are required.",
    ),
    "scope.summary": ActionContract(
        "scope.summary", "_scope", True,
        "Get the aggregate coverage score for one scope or top-level scopes.",
        "Do not use to enumerate child scopes or detailed uncovered objects.",
    ),
    "scope.children": ActionContract(
        "scope.children", "_scope", True,
        "Enumerate direct or recursive descendants of one hierarchy scope.",
        "Do not use for a name-pattern search across the selected subtree.",
    ),
    "scope.search": ActionContract(
        "scope.search", "_scope", True,
        "Find hierarchy scopes using query glob filters.",
        "Do not use when only direct children of a known scope are needed.",
    ),
    "code_coverage.summary": ActionContract(
        "code_coverage.summary", "_code_coverage", True,
        "Aggregate code-coverage scores by a declared grouping field.",
        "Do not use for per-instance uncovered holes or exported evidence artifacts.",
    ),
    "functional_coverage.summary": ActionContract(
        "functional_coverage.summary", "_functional", True,
        "Aggregate functional coverage at covergroup, coverpoint, cross, or bin level.",
        "Do not use when only uncovered functional items are required.",
    ),
    "assert.summary": ActionContract(
        "assert.summary", "_assert_report", True,
        "Summarize assertion attempts, successes, and basic coverage.",
        "Do not use for exported per-assertion evidence artifacts.",
    ),
    "export.code_coverage": ActionContract(
        "export.code_coverage", "_export", True,
        "Write strict per-instance code-coverage JSON and XOUT artifacts.",
        "Do not use for inline hierarchy summaries.",
    ),
    "export.functional_coverage": ActionContract(
        "export.functional_coverage", "_export", True,
        "Write uncovered functional-coverage holes to JSON and XOUT artifacts.",
        "Do not use for inline functional coverage rows.",
    ),
    "export.assert": ActionContract(
        "export.assert", "_export", True,
        "Write assertion coverage evidence to JSON and XOUT artifacts.",
        "Do not use for the compact assertion summary.",
    ),
    "exclude.load": ActionContract(
        "exclude.load", "_exclude_load", True,
        "Load one or more native EL files in order using pynpi union semantics.",
        "Do not concatenate or parse native EL text.",
    ),
    "exclude.add": ActionContract(
        "exclude.add", "_exclude_set", True,
        "Set report-time exclusion state for exact coverage references.",
        "Use export gap IDs for portable exclusions; coverage_ref is session-local.",
    ),
    "exclude.remove": ActionContract(
        "exclude.remove", "_exclude_set", True,
        "Clear report-time exclusion state for exact coverage references.",
        "Do not use to remove immutable compile-time exclusions.",
    ),
    "exclude.instance.add": ActionContract(
        "exclude.instance.add", "_exclude_container", True,
        "Atomically exclude exact or URG-XML-expanded instance targets.",
        "Do not use module definitions, wildcards, regex, or synthetic hierarchy scopes.",
    ),
    "exclude.instance.remove": ActionContract(
        "exclude.instance.remove", "_exclude_container", True,
        "Atomically remove owned exact instance exclusions.",
        "Recursive removal uses recorded exact ownership and never re-expands current XML.",
    ),
    "exclude.functional.add": ActionContract(
        "exclude.functional.add", "_exclude_container", True,
        "Atomically exclude exact covergroup, coverpoint, or cross containers.",
        "Do not use this action for functional bins.",
    ),
    "exclude.functional.remove": ActionContract(
        "exclude.functional.remove", "_exclude_container", True,
        "Atomically remove owned covergroup, coverpoint, or cross exclusions.",
        "Do not use this action for functional bins.",
    ),
    "export.exclude": ActionContract(
        "export.exclude", "_export_exclude", True,
        'Export current merged-test exclusions with save_exclude_file(path, "w").',
        "Do not request append or strict-save modes.",
    ),
    "exclude.unload_all": ActionContract(
        "exclude.unload_all", "_exclude_unload_all", True,
        "Clear all report-time exclusions after explicit confirmation.",
        "Do not use as an implementation of single-object removal.",
    ),
    "exclude.csv.validate": ActionContract(
        "exclude.csv.validate", "_exclude_csv_validate", True,
        "Validate CSV syntax, selector grammar, and VDB object existence row by row (up to 10 errors).",
        "Do not use to apply or compile exclusions.",
    ),
    "exclude.csv.apply": ActionContract(
        "exclude.csv.apply", "_exclude_csv_apply", True,
        "Resolve and apply all exactly matched CSV exclusions to the current session.",
        "Do not publish native EL artifacts.",
    ),
    "exclude.csv.compile": ActionContract(
        "exclude.csv.compile", "_exclude_csv_compile", True,
        "Validate, resolve, apply, and atomically publish three native EL files.",
        "Do not publish partial output when any selector fails.",
    ),
    "exclude.csv.format": ActionContract(
        "exclude.csv.format", "_exclude_csv_format", False,
        "Check stable grouped CSV ordering, or write it only with write=true.",
        "Do not change exclusion semantics.",
    ),
    "exclude.csv.export": ActionContract(
        "exclude.csv.export", "_exclude_csv_export", True,
        "Atomically merge reason-bearing session exclusions into portable CSV files.",
        "Does not persist exclusions that originated only from native EL files.",
    ),
}

if set(ACTION_REGISTRY) != set(schema_actions()):
    raise RuntimeError("xcov action registry and schema catalog are inconsistent")
if any(name != contract.name for name, contract in ACTION_REGISTRY.items()):
    raise RuntimeError("xcov action registry keys and bound contracts are inconsistent")

COVERAGE_READ_ACTIONS = {
    "session.status",
    "tests.list",
    "metrics.list",
    "scope.summary",
    "scope.children",
    "scope.search",
    "code_coverage.summary",
    "functional_coverage.summary",
    "assert.summary",
    "export.code_coverage",
    "export.functional_coverage",
    "export.assert",
}


def _safe_error_response(req: Json, exc: XcovError) -> Json:
    detail = dict(exc.detail)
    if "action" in detail:
        detail["requested_action"] = detail.pop("action")
    action = req.get("action")
    request_id = req.get("request_id")
    response_action = ""
    if isinstance(action, str):
        try:
            response_action = validate_action_token(action)
        except XcovError:
            response_action = ""
    is_syntax_error = exc.code in {
        "SCHEMA_INVALID",
        "INVALID_JSON",
        "API_VERSION_UNSUPPORTED",
        "UNKNOWN_ACTION",
    }
    if is_syntax_error and response_action and "correct_example" not in detail:
        try:
            example = schema_for_action(response_action, "request").get(
                "x-correct-example"
            )
        except Exception:
            example = None
        if isinstance(example, dict):
            detail["correct_example"] = example
    return error_response(
        response_action,
        request_id if isinstance(request_id, str) and request_id else "req-unknown",
        exc.code,
        exc.message,
        **detail,
    )


def _closest_action_name(value: str) -> str:
    def distance(a: str, b: str) -> int:
        prev = list(range(len(b) + 1))
        for i, ca in enumerate(a, 1):
            cur = [i]
            for j, cb in enumerate(b, 1):
                cur.append(min(prev[j] + 1, cur[j - 1] + 1,
                               prev[j - 1] + (ca != cb)))
            prev = cur
        return prev[-1]
    best = ""
    best_distance = 4
    for name in sorted(ACTION_REGISTRY):
        d = distance(value, name)
        if d < best_distance:
            best, best_distance = name, d
    return best


class Dispatcher:
    def __init__(self, sessions: SessionManager | None = None) -> None:
        self.sessions = sessions or SessionManager()

    def dispatch(self, req: Json) -> Json:
        start = time.monotonic()
        action = req.get("action", "")
        sid = _log_session_id(req)
        log_action_event("public", sid, action, "begin", True, 0,
                         {"request": request_summary_for_log(req)})
        try:
            validate_action_token(action)
            contract = ACTION_REGISTRY.get(str(action))
            if contract is None:
                extra: Json = {
                    "action": action,
                    "invalid_arg": "action",
                    "received": action,
                    "expected": "canonical xcov action name",
                    "next_actions": [
                        "Call actions to list all supported action names."
                    ],
                    "correct_example": {
                        "api_version": "xcov.v1",
                        "action": "actions",
                    },
                }
                suggestion = _closest_action_name(str(action))
                if suggestion:
                    extra["did_you_mean"] = suggestion
                raise XcovError("UNKNOWN_ACTION", "unknown action", **extra)
            contract.validate_request(req)
            normalized = normalize_request(req)
            action = normalized["action"]
            handler = getattr(self, contract.handler)
            if contract.needs_session:
                session = self._session(normalized)
                if action in COVERAGE_READ_ACTIONS:
                    session.prepare_coverage_read()
                rsp = handler(normalized, session)
            else:
                rsp = handler(normalized)
            enforce_response_budget(rsp)
            contract.validate_response(rsp)
            elapsed = int((time.monotonic() - start) * 1000)
            log_action_event("public", _response_log_session_id(normalized, rsp), action, "end",
                             bool(rsp.get("ok")), elapsed,
                             {"response": response_summary_for_log(rsp)})
            return rsp
        except XcovError as exc:
            rsp = _safe_error_response(req, exc)
            validate_action_response(str(action), rsp)
            elapsed = int((time.monotonic() - start) * 1000)
            log_action_event("public", sid, action, "end", False, elapsed,
                             {"response": response_summary_for_log(rsp)})
            return rsp
        except Exception as exc:
            raw_action = req.get("action")
            raw_request_id = req.get("request_id")
            rsp = error_response(
                raw_action if isinstance(raw_action, str) else "",
                raw_request_id
                if isinstance(raw_request_id, str) and raw_request_id
                else "req-unknown",
                "INTERNAL_ERROR",
                str(exc),
            )
            validate_action_response(str(action), rsp)
            elapsed = int((time.monotonic() - start) * 1000)
            log_action_event("public", sid, action, "end", False, elapsed,
                             {"response": response_summary_for_log(rsp)})
            return rsp

    def _session(self, req: Json):
        sid = req.get("target", {}).get("session_id")
        if not sid:
            raise XcovError(
                "SESSION_NOT_FOUND",
                "target.session_id is required",
                invalid_arg="target.session_id",
                expected="active session_id returned by session.open",
                received_type="missing",
                next_actions=[
                    "Call session.open to create a coverage session, "
                    "or pass an active target.session_id.",
                ],
            )
        return self.sessions.get(str(sid))

    def _actions(self, req: Json) -> Json:
        rows = [
            {
                "name": action,
                "use_when": contract.use_when,
                "do_not_use_when": contract.do_not_use_when,
            }
            for action, contract in ACTION_REGISTRY.items()
        ]
        return ok_response(
            req,
            completeness_summary(len(rows), len(rows)),
            {"items": rows},
        )

    def _schema(self, req: Json) -> Json:
        action = action_args(req).get("action")
        if action not in ACTION_REGISTRY:
            extra: Json = {
                "requested_action": action,
                "invalid_arg": "args.action",
                "received": action,
                "expected": "canonical xcov action name",
                "next_actions": ["Call actions to list all supported action names."],
                "correct_example": {"api_version": "xcov.v1", "action": "actions"},
            }
            suggestion = _closest_action_name(str(action))
            if suggestion:
                extra["did_you_mean"] = suggestion
            raise XcovError("UNKNOWN_ACTION", "schema action not found", **extra)
        kind = str(action_args(req).get("kind", "request"))
        try:
            schema = schema_for_action(str(action), kind)
        except KeyError:
            raise XcovError("UNKNOWN_ACTION", "schema action not found",
                            requested_action=action, kind=kind)
        return ok_response(
            req,
            completeness_summary(0, 0, include_counts=False),
            {"schema": schema},
        )

    def _session_open(self, req: Json) -> Json:
        target = req.get("target", {})
        args = action_args(req)
        vdb = target.get("vdb")
        if not vdb:
            raise XcovError("VDB_OPEN_FAILED", "target.vdb is required")
        self.sessions.require_available(args.get("name"))
        manifest_details = validate_run_manifest(target)
        manifest_digest = (
            resource_sha256(Path(target["run_manifest"]).resolve(strict=True))
            if target.get("run_manifest") else None
        )
        cache_dir = args.get("cache_dir") or target.get("cache_dir")
        sess = self.sessions.open(
            str(vdb),
            name=args.get("name"),
            exclusion_policy=str(args.get("exclusion_policy", "default")),
            cache_dir=str(cache_dir) if cache_dir else None,
            run_manifest_digest=manifest_digest,
        )
        session_json = sess.public_json()
        update_session_manifest(sess.session_id, session_json)
        data_payload: Json = {"session": session_json}
        if manifest_details is not None:
            data_payload["resource_snapshot"] = {
                "run_manifest": manifest_details,
            }
        return ok_response(
            req,
            completeness_summary(0, 0, include_counts=False),
            data_payload,
        )

    def _session_status(self, req: Json) -> Json:
        sess = self._session(req)
        return ok_response(
            req,
            completeness_summary(0, 0, include_counts=False),
            {"session": sess.public_json(), "cached_indexes": sess.cache_status()},
        )

    def _session_close(self, req: Json) -> Json:
        args = action_args(req)
        sid = req.get("target", {}).get("session_id")
        sess = self.sessions.get(str(sid))
        session_json = sess.public_json()
        self.sessions.close(
            str(sid),
            confirm_discard_reasons=bool(args.get("confirm_discard_reasons", False)),
        )
        session_json["state"] = "closed"
        update_session_manifest(sess.session_id, session_json)
        return ok_response(
            req,
            {
                **completeness_summary(0, 0, include_counts=False),
                "reasons_discarded": sess.last_discarded_reason_count > 0,
                "discarded_reason_count": sess.last_discarded_reason_count,
            },
            {"session_id": sess.session_id, "state": "closed"},
        )

    @staticmethod
    def _items_payload(query: Json, inline: List[Json]) -> Json:
        data: Json = {"items": inline}
        if query.get("include_patterns") or query.get("exclude_patterns"):
            data["filters"] = filters_summary(query)
        return data

    def _tests_list(self, req: Json, sess) -> Json:
        args = action_args(req)
        query = query_args("tests.list", args)
        rows = filter_items(sess.backend.tests(), query)
        summary, inline, warnings = apply_output("tests.list", args, rows)
        summary["session_id"] = sess.session_id
        return ok_response(req, summary, self._items_payload(query, inline), warnings)

    def _metrics_list(self, req: Json, sess) -> Json:
        args = action_args(req)
        scope_metrics = sess.backend.scope_metrics()
        scope_filter = args.get("scope")
        if scope_filter:
            sf = str(scope_filter)
            scope_metrics = {
                s: m for s, m in scope_metrics.items()
                if s == sf or s.startswith(sf + ".")
            }
        rows = _metrics_from_urg(scope_metrics)
        rows = _project_code_coverage_summary_rows(rows)
        summary, inline, warnings = apply_output("metrics.list", args, rows)
        summary.update({"session_id": sess.session_id, "scope": args.get("scope")})
        return ok_response(req, summary, {"items": inline}, warnings)

    def _scope(self, req: Json, sess) -> Json:
        action = req["action"]
        args = action_args(req)
        query = query_args(action, args)
        scopes = _indexed_scopes(sess.backend.scopes())
        metrics = _selector_or_default(args, "metrics", METRICS)

        urg_metrics = sess.backend.scope_metrics()
        coverage = _coverage_from_urg(urg_metrics, scopes, metrics)
        if action == "scope.summary":
            rows = _scope_summary_rows(scopes, coverage, args)
            rows = _project_scope_summary_rows(rows)
        elif action == "scope.children":
            rows = _scope_children_rows(scopes, coverage, args)
            rows = _project_scope_brief_rows(rows)
        else:
            rows = _scope_search_rows(scopes, coverage, args)
            rows = _project_scope_brief_rows(rows)
        rows = filter_items(rows, query)
        rows = sort_items(action, rows, args.get("sort"))
        summary, inline, warnings = apply_output(action, args, rows)
        summary.update({"session_id": sess.session_id, "scope": args.get("scope")})
        return ok_response(req, summary, self._items_payload(query, inline), warnings)

    def _code_coverage(self, req: Json, sess) -> Json:
        action = req["action"]
        args = action_args(req)
        metrics = _selector_or_default(args, "metrics", _code_metrics())
        group_by = str(args.get("group_by", "metric"))
        query_source = dict(args)
        query_source["query"] = dict(args.get("query") or {})
        query_source["query"].setdefault("match_field", group_by)
        query = query_args(action, query_source)
        scope_metrics = sess.backend.scope_metrics()
        scope_filter = args.get("scope")
        if scope_filter:
            sf = str(scope_filter)
            scope_metrics = {
                s: m for s, m in scope_metrics.items()
                if s == sf or s.startswith(sf + ".")
            }
        rows = _code_coverage_from_urg(scope_metrics, group_by, metrics)
        rows = filter_items(rows, query)
        rows = _project_code_coverage_summary_rows(rows)
        rows = sort_items(action, rows, args.get("sort"))
        summary, inline, warnings = apply_output(action, args, rows)
        summary.update({"session_id": sess.session_id, "scope": args.get("scope"),
                        "metrics": metrics})
        return ok_response(req, summary, self._items_payload(query, inline), warnings)

    def _functional(self, req: Json, sess) -> Json:
        action = req["action"]
        args = action_args(req)
        group_by = str(args.get("group_by", "covergroup"))
        query_source = dict(args)
        query_source["query"] = dict(args.get("query") or {})
        query_source["query"].setdefault("match_field", group_by)
        query = query_args(action, query_source)
        rows = sess.backend.scope_functional_from_urg()
        if args.get("scope"):
            selected_scope = str(args["scope"])
            rows = [
                row for row in rows
                if row.get("scope") == selected_scope
                or str(row.get("scope") or "").startswith(selected_scope + ".")
            ]
        rows = _functional_summary_rows(rows, group_by)
        rows = filter_items(rows, query)
        rows = _project_functional_coverage_summary_rows(rows, group_by)
        rows = sort_items(action, rows, args.get("sort"))
        summary, inline, warnings = apply_output(action, args, rows)
        summary.update({"session_id": sess.session_id})
        return ok_response(req, summary, self._items_payload(query, inline), warnings)

    def _assert_report(self, req: Json, sess) -> Json:
        args = action_args(req)
        query = query_args("assert.summary", args)
        rows = sess.backend.scope_assert_from_urg()
        if args.get("scope"):
            selected_scope = str(args["scope"])
            rows = [
                row for row in rows
                if row.get("scope") == selected_scope
                or str(row.get("scope") or "").startswith(selected_scope + ".")
            ]
        rows = _project_assert_summary_rows(rows)
        rows = filter_items(rows, query)
        rows = sort_items("assert.summary", rows, args.get("sort"))
        summary, inline, warnings = apply_output("assert.summary", args, rows)
        summary.update({"session_id": sess.session_id, "scope": args.get("scope")})
        return ok_response(req, summary, self._items_payload(query, inline), warnings)

    def _export(self, req: Json, sess) -> Json:
        action = req["action"]
        args = action_args(req)
        if action == "export.code_coverage":
            return self._export_code_coverage(req, sess, args)
        output_dir = Path(_export_output_path(args))
        _prepare_publish_parent(output_dir, args["output"])
        if os.path.lexists(output_dir):
            raise XcovError(
                "OUTPUT_ALREADY_EXISTS",
                "export output directory already exists",
                path=str(output_dir),
            )

        urgentric = {
            "export.code_coverage": "line+tgl+cond+branch+fsm",
            "export.functional_coverage": "group",
            "export.assert": "assert",
        }
        metric = urgentric.get(action)
        if metric is None:
            raise XcovError("UNKNOWN_ACTION", "unknown export action", action=action)

        stage_dir = Path(tempfile.mkdtemp(
            prefix=f".{output_dir.name}.xcov-stage-",
            dir=str(output_dir.parent),
        ))
        structured = None
        try:
            urg_args = [
                "urg", "-full64", "-dir", sess.vdb, "-report", str(stage_dir),
                "-format", "text", "-show", "brief", "-metric", metric,
            ]
            urg_args.extend(sess.el_file_arg)
            scope = args.get("scope")
            if scope:
                hier_file = stage_dir / ".xcov_hier.txt"
                hier_file.write_text(scope + "\n", encoding="utf-8")
                urg_args.extend(["-hier", str(hier_file)])

            from .urg_runner import UrgRunner
            result = UrgRunner(session_id=sess.session_id).run(urg_args, timeout=300)
            if result.returncode != 0:
                raise XcovError(
                    "URG_FAILED", f"URG export failed (exit {result.returncode})",
                    stderr=result.stderr[:500],
                    urg_execution=result.scheduler,
                )

            if action in {"export.assert", "export.functional_coverage"}:
                from .gap_export import (
                    build_gap_payload,
                    parse_urg_gap_report,
                    write_gap_artifacts,
                )
                structured_metric = "assert" if action == "export.assert" else "functional"
                report_name = "asserts.txt" if structured_metric == "assert" else "grpinfo.txt"
                report_path = stage_dir / report_name
                if not report_path.is_file():
                    raise XcovError(
                        "URG_ARTIFACT_MISSING",
                        f"URG did not produce {report_name}",
                    )
                _ensure_artifact_budget(report_path, f"urg_{structured_metric}_text")
                rows = parse_urg_gap_report(structured_metric, report_path)
                if scope:
                    rows = [
                        row for row in rows
                        if row.get("scope") == scope
                        or str(row.get("scope") or "").startswith(scope + ".")
                    ]
                enforce_count(
                    f"{structured_metric}_gap_rows", len(rows), MAX_GAP_ROWS,
                )
                payload = build_gap_payload(structured_metric, sess.vdb, rows)
                staged = write_gap_artifacts(str(stage_dir), structured_metric, payload)
                structured = {
                    **staged,
                    "json": str(output_dir / f"{structured_metric}.json"),
                    "xout": str(output_dir / f"{structured_metric}.xout"),
                }
            _fsync_tree(stage_dir)
            os.replace(stage_dir, output_dir)
            _fsync_directory(output_dir.parent)
        except Exception:
            shutil.rmtree(stage_dir, ignore_errors=True)
            raise

        summary: Json = {
            **completeness_summary(0, 0, include_counts=False),
            "session_id": sess.session_id,
            "scope": args.get("scope"),
            "output_mode": "file",
            "output_dir": str(output_dir),
            "artifact_format": "urg_text",
        }
        return ok_response(req, summary, {"structured": structured} if structured else {})

    def _export_code_coverage(self, req: Json, sess, args: Json) -> Json:
        import json
        import os
        import shutil
        import tempfile
        from datetime import datetime
        from pathlib import Path

        from .code_export import (
            CoverageExportParseError, PUBLIC_METRICS, URG_METRICS,
            navigation_payload, parse_metric_report, render_metric_xout,
            render_navigation_xout, write_json,
        )
        from .urg_runner import UrgRunner

        scopes = list(args["scopes"])
        metrics = list(args.get("metrics") or PUBLIC_METRICS)
        enforce_count("export_scopes", len(scopes), MAX_EXPORT_SCOPES)
        if len(set(scopes)) != len(scopes):
            raise XcovError("DUPLICATE_SCOPE", "scopes must not contain duplicates")
        if len(set(metrics)) != len(metrics):
            raise XcovError("DUPLICATE_METRIC", "metrics must not contain duplicates")
        output_root = Path(_export_output_path(args))
        _prepare_publish_parent(output_root, args["output"])
        output_root.mkdir(parents=True, exist_ok=True)
        output_root = Path(_export_output_path(args))
        if not output_root.is_dir():
            raise XcovError("OUTPUT_INVALID", "output.path is not a directory", path=str(output_root))

        scope_rows = sess.backend.scopes()
        known_scopes = {row["full_name"] for row in scope_rows}
        scope_metrics = sess.backend.scope_metrics()
        missing = [scope for scope in scopes if scope not in known_scopes or scope not in scope_metrics]
        if missing:
            raise XcovError(
                "SCOPE_NOT_FOUND",
                "scope is not an elaborated coverage instance",
                scopes=missing,
                invalid_arg="args.scopes",
                received=missing[0],
                expected="existing hierarchy scope name in the opened VDB",
                next_actions=[
                    "Call scope.summary without args.scope to list available top scopes.",
                ],
            )
        top_scopes = [row["full_name"] for row in sess.backend.top_scopes()]
        children = _selected_scope_children(scope_rows, scopes)

        # Build combined hier file: all scopes in one, no per-scope URG loop
        combined_hier_lines: list = [f"-tree {top}" for top in top_scopes]
        for scope in scopes:
            combined_hier_lines.append(f"+tree {scope}")
            for child in children.get(scope, []):
                combined_hier_lines.append(f"-tree {child}")
        combined_hier = "\n".join(combined_hier_lines) + "\n"
        combined_urg_metric = "+".join(URG_METRICS[m] for m in metrics)

        run_name = "xcov_code_coverage_" + datetime.now().strftime("%Y%m%d_%H%M%S")
        final_dir = output_root / run_name
        if final_dir.exists():
            raise XcovError("OUTPUT_RUN_DIR_EXISTS", "timestamped output directory already exists",
                            path=str(final_dir))
        stage_dir = Path(tempfile.mkdtemp(
            prefix=f".{run_name}.tmp-", dir=str(output_root),
        ))
        items: List[Json] = []
        try:
            # ── Single URG call for all scopes × all metrics ──
            with tempfile.TemporaryDirectory(
                prefix=".xcov-urg-export-", dir=stage_dir,
            ) as urg_dir:
                hier_path = Path(urg_dir) / "combined.hier"
                hier_path.write_text(combined_hier, encoding="utf-8")
                urg_args = [
                    "urg", "-full64", "-dir", sess.vdb, "-report", urg_dir,
                    "-format", "text", "-legacy", "-metric", combined_urg_metric,
                    "-hier", str(hier_path),
                ]
                urg_args.extend(sess.el_file_arg)
                result = UrgRunner(session_id=sess.session_id).run(urg_args, timeout=600)
                if result.returncode != 0:
                    raise XcovError(
                        "URG_FAILED", f"URG export failed (exit {result.returncode})",
                        stderr=result.stderr[:500],
                        urg_execution=result.scheduler,
                    )
                modinfo_path = Path(urg_dir) / "modinfo.txt"
                empty_selection = not modinfo_path.is_file()
                if empty_selection:
                    combined_text = ""
                else:
                    _ensure_artifact_budget(modinfo_path, "urg_modinfo_text")
                    combined_text = modinfo_path.read_text(encoding="utf-8", errors="replace")

            raw_dir = stage_dir / "raw"
            raw_dir.mkdir()
            shared_raw_name = "modinfo.urg.txt"
            (raw_dir / shared_raw_name).write_text(combined_text, encoding="utf-8")
            raw_reference = f"../raw/{shared_raw_name}"
            for scope_index, scope in enumerate(scopes, 1):
                instance_dir = stage_dir / f"instance-{scope_index:04d}"
                instance_dir.mkdir()
                navigation = navigation_payload(scope, scope_metrics, children[scope])
                write_json(instance_dir / "navigation.json", navigation)
                (instance_dir / "navigation.xout").write_text(
                    render_navigation_xout(navigation), encoding="utf-8"
                )
                metric_artifacts = []
                for metric in metrics:
                    try:
                        payload = parse_metric_report(
                            combined_text,
                            scope,
                            metric,
                            allow_empty_selection=empty_selection,
                        )
                        payload["exclusion_locator"] = {
                            "version": "xcov.urg_semantic.v1",
                            "vdb": os.path.realpath(sess.vdb),
                        }
                    except CoverageExportParseError as error:
                        raise XcovError(
                            "URG_DETAIL_PARSE_INCOMPLETE", error.reason,
                            scope=scope, metric=metric,
                        ) from error
                    enforce_count(
                        f"{metric}_gap_rows",
                        _nested_gap_count(payload),
                        MAX_GAP_ROWS,
                    )
                    json_name = f"{metric}.json"
                    xout_name = f"{metric}.xout"
                    write_json(instance_dir / json_name, payload)
                    (instance_dir / xout_name).write_text(
                        render_metric_xout(payload, raw_reference), encoding="utf-8"
                    )
                    metric_artifacts.append(metric)
                items.append({
                    "scope": scope,
                    "directory": f"instance-{scope_index:04d}",
                    "metrics": metric_artifacts,
                })
            _fsync_tree(stage_dir)
            os.replace(stage_dir, final_dir)
            _fsync_directory(output_root)
        except Exception:
            shutil.rmtree(stage_dir, ignore_errors=True)
            raise

        for item in items:
            item["directory"] = str(final_dir / item["directory"])
        summary: Json = {
            "session_id": sess.session_id,
            "scopes": scopes,
            "metrics": metrics,
            "output_mode": "file",
            "output_dir": str(final_dir),
            "artifact_format": "xcov_code_coverage_bundle.v2",
            **completeness_summary(len(items), len(items)),
        }
        return ok_response(req, summary, {"items": items})

    def _exclude_load(self, req: Json, sess) -> Json:
        args = action_args(req)
        _require_merged(args)
        paths = [_existing_input_path(item, args) for item in args["paths"]]
        with tempfile.TemporaryDirectory(prefix=".xcov-load-") as temporary:
            baseline = Path(temporary) / "baseline.el"
            sess.backend.save_exclusions(str(baseline), test="merged")
            try:
                rows = sess.backend.load_exclusions(paths, test="merged")
            except Exception:
                sess.backend.unload_exclusions(test="merged")
                sess.backend.load_exclusions([str(baseline)], test="merged")
                raise
        sess.set_el_path(None)  # EL paths loaded via NPI — re-export on next URG call
        sess.mark_exclusion_dirty()
        sess.loaded_el_without_reasons = True
        sess.loaded_el_file_count += len(paths)
        return ok_response(
            req,
            completeness_summary(len(rows), len(rows)),
            {"items": rows},
        )

    def _exclude_set(self, req: Json, sess) -> Json:
        args = action_args(req)
        _require_merged(args)
        ref_entries = args.get("coverage_refs") or []
        adding = req["action"] == "exclude.add"
        refs = [entry["coverage_ref"] for entry in ref_entries] if adding else list(ref_entries)
        ref_reasons = {
            entry["coverage_ref"]: _required_reason(entry["reason"])
            for entry in ref_entries
        } if adding else {}
        exports = args.get("exports") or []
        if exports:
            if req["action"] != "exclude.add" or refs:
                raise XcovError(
                    "SCHEMA_INVALID",
                    "exports 只允许用于 exclude.add，且不能与 coverage_refs 同时使用",
                    path="$.args",
                )
            return self._exclude_export_gaps(req, sess, exports)
        if not refs:
            raise XcovError(
                "SCHEMA_INVALID",
                "至少需要 coverage_refs 或 exports 之一",
                path="$.args",
            )
        excluded = adding
        rows: list = []

        with tempfile.TemporaryDirectory(prefix=".xcov-exclude-") as temporary:
            baseline = Path(temporary) / "baseline.el"
            try:
                sess.backend.save_exclusions(str(baseline), test="merged")
            except Exception as exc:
                raise XcovError(
                    "EXCLUSION_BASELINE_FAILED",
                    "无法建立排除事务基线，本次请求未生效任何条目",
                    atomic_result="none_applied", atomic=True, transaction_committed=False,
                    requested_count=len(refs), successful_count=0,
                    rollback_performed=False, cause=str(exc),
                ) from exc
            baseline_metadata = dict(sess.exclusion_records)
            staged_metadata = dict(baseline_metadata)
            failure = None
            try:
                for ref in refs:
                    result = sess.backend.set_exclusion(ref, excluded, test="merged")
                    csv_row = result.pop("_csv_row", None)
                    rows.append(result)
                    if result.get("status") not in {
                        "changed", "already_in_state", "immutable_compile_time"
                    }:
                        failure = result
                        break
                    key = "coverage_ref:" + ref
                    if excluded:
                        reason = ref_reasons[ref]
                        result["reason"] = reason
                        record = {
                            "reason": reason, "coverage_ref": ref, "csv_row": csv_row,
                        }
                        previous = staged_metadata.get(key)
                        result["metadata_status"] = (
                            "created" if previous is None
                            else "unchanged" if previous == record
                            else "updated"
                        )
                        staged_metadata[key] = record
                    else:
                        staged_metadata.pop(key, None)

            except Exception as exc:
                failure = {"status": "failed", "reason": "setter_exception", "message": str(exc)}

            if failure is not None:
                try:
                    sess.backend.unload_exclusions(test="merged")
                    sess.backend.load_exclusions([str(baseline)], test="merged")
                    sess.exclusion_records = baseline_metadata
                except Exception as rollback_exc:
                    raise XcovError(
                        "EXCLUSION_ROLLBACK_FAILED",
                        "排除应用失败且基线恢复失败，session 状态不再可信",
                        atomic_result="rollback_failed", atomic=True,
                        transaction_committed=False, failure=failure,
                        rollback_error=str(rollback_exc),
                    ) from rollback_exc
                raise XcovError(
                    "EXCLUSION_APPLY_FAILED",
                    "排除应用失败并已回滚，本次请求未生效任何条目",
                    atomic_result="none_applied", atomic=True, transaction_committed=False,
                    requested_count=len(refs), successful_count=0,
                    rollback_performed=True, failure=failure,
                )
            sess.exclusion_records = staged_metadata

        sess.mark_exclusion_dirty()
        if staged_metadata != baseline_metadata:
            sess.mark_reason_mutation()
        return ok_response(
            req,
            completeness_summary(len(rows), len(rows)),
            {"items": rows},
        )

    def _exclude_container(self, req: Json, sess) -> Json:
        args = action_args(req)
        _require_merged(args)
        action = req["action"]
        adding = action.endswith(".add")
        instance_action = ".instance." in action
        requested = args["items"]
        exact_rows: List[Json] = []
        if instance_action:
            if adding:
                for item in requested:
                    reason = _required_reason(item["reason"])
                    for scope in sess.backend.expand_xml_instances(
                        item["scope"], bool(item.get("recursive", False)),
                    ):
                        exact_rows.append({
                            "target_kind": "instance", "scope": scope,
                            "covergroup": "", "item": "",
                            "expansion_root": item["scope"], "reason": reason,
                        })
            else:
                roots = {item["scope"] for item in requested}
                for key, record in sess.exclusion_records.items():
                    row = record.get("csv_row") or {}
                    if (
                        row.get("coverage_kind") == "container"
                        and row.get("target_kind") == "instance"
                        and row.get("expansion_root") in roots
                    ):
                        exact_rows.append({**row, "reason": record["reason"], "_owner_key": key})
        else:
            for item in requested:
                candidate = {
                    "target_kind": item["target_kind"], "scope": item["scope"],
                    "covergroup": item["covergroup"], "item": item.get("item", ""),
                    "expansion_root": "", "reason": (
                        _required_reason(item["reason"]) if adding else "remove"
                    ),
                }
                if adding:
                    exact_rows.append(candidate)
                else:
                    identity = _container_identity(candidate)
                    for key, record in sess.exclusion_records.items():
                        row = record.get("csv_row") or {}
                        if (
                            row.get("coverage_kind") == "container"
                            and _container_identity(row) == identity
                        ):
                            exact_rows.append({
                                **row, "reason": record["reason"], "_owner_key": key,
                            })
        if not exact_rows:
            raise XcovError(
                "EXCLUSION_NOT_OWNED", "没有匹配的已记录容器排除目标",
                path="$.args.items", owned_count=0,
                next_actions=[
                    "Call metrics.list or scope summary to verify existing scopes.",
                    "Only remove instance exclusions recorded by this session.",
                ],
            )
        unique: Dict[tuple, Json] = {}
        for row in exact_rows:
            identity = _container_identity(row)
            previous = unique.get(identity)
            if previous is not None and (
                previous["reason"] != row["reason"]
                or previous["expansion_root"] != row["expansion_root"]
            ):
                raise XcovError("TARGET_OWNERSHIP_CONFLICT", "同一 exact target 存在不同 owner 或 reason")
            unique[identity] = row
        exact_rows = [unique[key] for key in sorted(unique)]
        if adding:
            for row in exact_rows:
                csv_row = {key: row[key] for key in (
                    "target_kind", "scope", "covergroup", "item", "expansion_root",
                )}
                csv_row.update({"coverage_kind": "container", "source_file": ""})
                candidate = {"reason": row["reason"], "csv_row": csv_row}
                for previous in sess.exclusion_records.values():
                    previous_row = previous.get("csv_row") or {}
                    if (
                        previous_row.get("coverage_kind") == "container"
                        and _container_identity(previous_row) == _container_identity(row)
                        and previous != candidate
                    ):
                        raise XcovError(
                            "TARGET_OWNERSHIP_CONFLICT",
                            "target 已由不同 reason 或 expansion root 持有",
                        )
        for line, row in enumerate(exact_rows, 1):
            row["_line_no"] = line
        resolutions = sess.backend.resolve_container_records(exact_rows, test="merged")
        failures = [row for row in resolutions if row["status"] != "matched"]
        if failures:
            raise XcovError(
                "EXCLUSION_RESOLVE_FAILED", "容器目标未全部唯一解析，本次请求未修改数据库",
                atomic_result="none_applied", failed_count=len(failures),
            )
        baseline_metadata = dict(sess.exclusion_records)
        staged_metadata = dict(baseline_metadata)
        outcomes: List[Json] = []
        with tempfile.TemporaryDirectory(prefix=".xcov-container-") as temporary:
            baseline = Path(temporary) / "baseline.el"
            sess.backend.save_exclusions(str(baseline), test="merged")
            try:
                for row, resolution in zip(exact_rows, resolutions):
                    result = sess.backend.set_exclusion_locator(
                        resolution["locators"][0], adding, test="merged",
                    )
                    if result.get("status") not in {"changed", "already_in_state"}:
                        raise XcovError("EXCLUSION_APPLY_FAILED", "容器 setter 失败")
                    public = {
                        "coverage_ref": "container:" + ":".join(_container_identity(row)),
                        **result,
                    }
                    csv_row = {key: row[key] for key in (
                        "target_kind", "scope", "covergroup", "item", "expansion_root",
                    )}
                    csv_row.update({"coverage_kind": "container", "source_file": ""})
                    key = "csv:" + json.dumps(csv_row, sort_keys=True, separators=(",", ":"))
                    if adding:
                        previous = staged_metadata.get(key)
                        record = {"reason": row["reason"], "csv_row": csv_row}
                        if previous is not None and previous != record:
                            raise XcovError("TARGET_OWNERSHIP_CONFLICT", "target 已由不同 reason 或 root 持有")
                        staged_metadata[key] = record
                        public["reason"] = row["reason"]
                    else:
                        staged_metadata.pop(row.get("_owner_key", key), None)
                    outcomes.append(public)
            except Exception:
                sess.backend.unload_exclusions(test="merged")
                sess.backend.load_exclusions([str(baseline)], test="merged")
                sess.exclusion_records = baseline_metadata
                raise
        sess.exclusion_records = staged_metadata
        sess.mark_exclusion_dirty()
        if staged_metadata != baseline_metadata:
            sess.mark_reason_mutation()
        summary = completeness_summary(len(outcomes), len(outcomes))
        summary.update({
            "atomic": True, "transaction_committed": True,
            "requested_count": len(requested), "expanded_target_count": len(exact_rows),
            "changed_count": sum(row["status"] == "changed" for row in outcomes),
            "already_in_state_count": sum(row["status"] == "already_in_state" for row in outcomes),
        })
        return ok_response(req, summary, {"items": outcomes})

    def _exclude_export_gaps(self, req: Json, sess, exports: List[Json]) -> Json:
        requested: List[Json] = []
        seen = set()
        preflight_errors = []
        known_scopes = {row["full_name"] for row in sess.backend.scopes()}
        for entry in exports:
            path = Path(entry["path"])
            if not path.is_absolute():
                preflight_errors.append({"code": "EXPORT_PATH_NOT_ABSOLUTE", "path": str(path)})
                continue
            if not path.is_file():
                preflight_errors.append({"code": "EXPORT_FILE_NOT_FOUND", "path": str(path)})
                continue
            try:
                payload = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError) as exc:
                preflight_errors.append({
                    "code": "EXPORT_FILE_INVALID", "path": str(path), "message": str(exc),
                })
                continue
            if not isinstance(payload, dict):
                preflight_errors.append({"code": "EXPORT_FILE_INVALID", "path": str(path)})
                continue
            metric = payload.get("metric")
            locator_meta = payload.get("exclusion_locator")
            if not isinstance(locator_meta, dict) \
                    or metric not in {"line", "condition", "branch", "toggle", "fsm", "assert", "functional"} \
                    or locator_meta.get("version") != "xcov.urg_semantic.v1":
                preflight_errors.append({"code": "EXPORT_FILE_INVALID", "path": str(path)})
                continue
            if os.path.realpath(str(locator_meta.get("vdb", ""))) != os.path.realpath(sess.backend.vdb):
                preflight_errors.append({"code": "EXPORT_VDB_MISMATCH", "path": str(path)})
                continue
            payload_scope = payload.get("scope")
            if metric in {"line", "condition", "branch", "toggle", "fsm"} \
                    and payload_scope not in known_scopes:
                preflight_errors.append({
                    "code": "EXPORT_SCOPE_NOT_FOUND",
                    "path": str(path),
                    "scope": payload_scope,
                })
                continue
            gap_rows = {}
            if metric == "line":
                groups = payload.get("line_groups", [])
            elif metric == "condition":
                groups = payload.get("condition_groups", [])
            elif metric == "branch":
                groups = payload.get("decision_groups", [])
            elif metric == "toggle":
                groups = [{"gaps": payload.get("gaps", [])}]
            elif metric in {"assert", "functional"}:
                groups = [{"gaps": payload.get("gaps", [])}]
            else:
                groups = payload.get("fsm_groups", [])
            if not isinstance(groups, list):
                preflight_errors.append({"code": "EXPORT_FILE_INVALID", "path": str(path)})
                continue
            malformed_group = False
            for group in groups:
                if not isinstance(group, dict):
                    malformed_group = True
                    break
                rows = group.get("uncovered", group.get("gaps", []))
                if not isinstance(rows, list):
                    malformed_group = True
                    break
                for gap in rows:
                    if not isinstance(gap, dict):
                        malformed_group = True
                        break
                    gap_rows[gap.get("gap_id")] = (gap, group)
                if malformed_group:
                    break
            if malformed_group:
                preflight_errors.append({"code": "EXPORT_FILE_INVALID", "path": str(path)})
                continue
            for gap_entry in entry["items"]:
                gap_id = gap_entry["gap_id"]
                reason = _required_reason(gap_entry["reason"])
                key = (str(path.resolve()), gap_id)
                if key in seen:
                    preflight_errors.append({"code": "DUPLICATE_EXPORT_GAP", "path": str(path), "gap_id": gap_id})
                    continue
                seen.add(key)
                gap_record = gap_rows.get(gap_id)
                if gap_record is None:
                    preflight_errors.append({"code": "EXPORT_GAP_ID_NOT_FOUND", "path": str(path), "gap_id": gap_id})
                    continue
                gap, group = gap_record
                candidate = {
                    "path": str(path.resolve()), "gap_id": gap_id, "metric": metric,
                    "targets": [], "payload": payload,
                    "preflight_error": gap.get("_exclude_error"), "reason": reason,
                    "source_files": payload.get("source_files") or [], "gap": gap,
                    "group": group, "scope": payload.get("scope"),
                }
                requested.append(candidate)
        if preflight_errors:
            raise XcovError(
                "EXCLUSION_EXPORT_PREFLIGHT_FAILED",
                "本次 exclude.add 请求未生效任何条目",
                atomic_result="none_applied", atomic=True, transaction_committed=False,
                requested_gap_count=sum(len(entry["items"]) for entry in exports),
                successful_gap_count=0, applied_gap_count=0, applied_target_count=0,
                rollback_performed=False, errors=preflight_errors,
            )
        with tempfile.TemporaryDirectory(prefix=".xcov-gap-exclude-") as temporary:
            baseline = Path(temporary) / "baseline.el"
            try:
                sess.backend.save_exclusions(str(baseline), test="merged")
            except Exception as exc:
                raise XcovError(
                    "EXCLUSION_BASELINE_FAILED",
                    "本次 exclude.add 请求未生效任何条目；无法建立回滚基线",
                    atomic_result="none_applied", atomic=True,
                    transaction_committed=False, requested_gap_count=len(requested),
                    successful_gap_count=0, applied_gap_count=0,
                    applied_target_count=0, rollback_performed=False,
                    cause_message=str(exc),
                ) from exc
            metadata_baseline = dict(sess.exclusion_records)
            staged_metadata = dict(metadata_baseline)
            item_rows = {}
            applied_targets = 0
            non_fsm_failure = None
            resolved_payloads: set[int] = set()
            resolve_errors = []
            for item in requested:
                payload = item["payload"]
                payload_key = id(payload)
                if payload_key not in resolved_payloads:
                    try:
                        sess.backend.resolve_gap_payload(payload, test="merged")
                    except Exception as exc:
                        resolve_errors.append({
                            "path": item["path"],
                            "code": "EXPORT_GAP_RESOLVE_FAILED",
                            "message": str(exc),
                        })
                    resolved_payloads.add(payload_key)
                targets = item["gap"].get("_exclude_targets")
                if not isinstance(targets, list) or not targets:
                    if item["metric"] != "fsm":
                        resolve_errors.append({
                            "path": item["path"],
                            "gap_id": item["gap_id"],
                            "code": "EXPORT_GAP_RESOLVE_MISSING",
                            "message": item["gap"].get("_exclude_error"),
                        })
                    continue
                item["targets"] = targets
                try:
                    item["csv_rows"] = _gap_csv_rows(item)
                except XcovError as exc:
                    resolve_errors.append({
                        "path": item["path"],
                        "gap_id": item["gap_id"],
                        "code": "EXCLUSION_CSV_IDENTITY_MISSING",
                        "message": str(exc),
                    })
            if resolve_errors:
                raise XcovError(
                    "EXCLUSION_EXPORT_RESOLVE_FAILED",
                    "URG 语义 gap 无法唯一解析为 NPI 排除目标，本次请求未修改数据库",
                    atomic_result="none_applied", atomic=True,
                    transaction_committed=False,
                    requested_gap_count=len(requested), successful_gap_count=0,
                    applied_gap_count=0, applied_target_count=0,
                    rollback_performed=False, errors=resolve_errors,
                )
            execution_order = sorted(
                enumerate(requested),
                key=lambda pair: (
                    str((pair[1]["targets"][0] if pair[1]["targets"] else {}).get("root") or "instance"),
                    str((pair[1]["targets"][0] if pair[1]["targets"] else {}).get("scope") or ""),
                    pair[1]["metric"],
                    tuple((pair[1]["targets"][0] if pair[1]["targets"] else {}).get("path") or []),
                ),
                reverse=True,
            )
            for request_index, item in execution_order:
                target_results = []
                for target in sorted(
                    item["targets"], key=lambda value: tuple(value.get("path") or []), reverse=True
                ):
                    try:
                        result = sess.backend.set_exclusion_locator(
                            target, True, test="merged"
                        )
                    except Exception as exc:
                        result = {
                            "status": "failed",
                            "reason": "setter_exception",
                            "message": str(exc),
                        }
                    target_results.append(result)
                    if result.get("status") in {"changed", "already_in_state"}:
                        applied_targets += 1
                    else:
                        break
                success = bool(item["targets"]) and all(
                    result.get("status") in {"changed", "already_in_state"}
                    for result in target_results
                )
                row = {
                    "coverage_ref": f"{item['path']}#{item['gap_id']}",
                    "gap_id": item["gap_id"], "metric": item["metric"],
                    "status": "changed" if success else "failed",
                    "target_count": len(item["targets"]),
                    "error": (
                        item["preflight_error"]
                        or next(
                            (
                                result.get("message") or result.get("reason")
                                for result in target_results
                                if result.get("status") not in {"changed", "already_in_state"}
                            ),
                            "NPI exclusion target failed",
                        )
                    ) if not success else None,
                }
                if success:
                    statuses = []
                    for csv_row in item["csv_rows"]:
                        key = "csv:" + json.dumps(csv_row, sort_keys=True, separators=(",", ":"))
                        record = {"reason": item["reason"], "csv_row": csv_row}
                        previous = staged_metadata.get(key)
                        statuses.append(
                            "created" if previous is None
                            else "unchanged" if previous == record
                            else "updated"
                        )
                        staged_metadata[key] = record
                    row["reason"] = item["reason"]
                    row["metadata_status"] = (
                        "updated" if "updated" in statuses else "created" if "created" in statuses else "unchanged"
                    )
                item_rows[request_index] = row
                if not success and item["metric"] != "fsm":
                    non_fsm_failure = row
                    break
            if non_fsm_failure is not None:
                try:
                    sess.backend.unload_exclusions(test="merged")
                    sess.backend.load_exclusions([str(baseline)], test="merged")
                    sess.exclusion_records = metadata_baseline
                except Exception as rollback_error:
                    # Rollback failure invalidates the session. This is an
                    # internal fail-closed teardown, not a user-requested
                    # graceful close, so retaining dirty reason metadata is no
                    # longer a recoverable option.
                    sess.close(confirm_discard_reasons=True)
                    raise XcovError(
                        "EXCLUSION_ROLLBACK_FAILED", "本次 exclude.add 请求未生效任何条目；session 已作废",
                        atomic_result="none_applied", transaction_committed=False,
                        rollback_performed=False, cause_message=str(rollback_error),
                    ) from rollback_error
                raise XcovError(
                    "EXCLUSION_APPLY_FAILED", "本次 exclude.add 请求未生效任何条目",
                    atomic_result="none_applied", atomic=True, transaction_committed=False,
                    requested_gap_count=len(requested), successful_gap_count=0,
                    applied_gap_count=0, applied_target_count=0, rollback_performed=True,
                    failed_item=non_fsm_failure,
                )
            sess.exclusion_records = staged_metadata
            items = [item_rows[index] for index in range(len(requested))]
        failed = [item for item in items if item["status"] == "failed"]
        successful = len(items) - len(failed)
        sess.mark_exclusion_dirty()
        if staged_metadata != metadata_baseline:
            sess.mark_reason_mutation()
        summary = completeness_summary(len(items), len(items))
        summary.update({
            "result": "partial_success" if failed else "success",
            "atomic": not bool(failed),
            "transaction_committed": True,
            "requested_gap_count": len(items),
            "successful_gap_count": successful,
            "failed_gap_count": len(failed),
            "applied_gap_count": successful,
            "applied_target_count": applied_targets,
        })
        return ok_response(req, summary, {"items": items})

    def _export_exclude(self, req: Json, sess) -> Json:
        args = action_args(req)
        _require_merged(args)
        path = _export_output_path(args)
        output = args["output"]
        destination = Path(path)
        _prepare_publish_parent(destination, output)
        with tempfile.TemporaryDirectory(
            prefix=f".{destination.name}.xcov-stage-",
            dir=str(destination.parent),
        ) as temporary:
            staged = Path(temporary) / destination.name
            sess.backend.save_exclusions(str(staged), test="merged")
            if not staged.is_file() or staged.is_symlink():
                raise XcovError(
                    "EXCLUSION_EXPORT_INCOMPLETE",
                    "vendor exclusion export did not produce a regular staged EL file",
                )
            _fsync_file(staged)
            os.replace(staged, destination)
            _fsync_directory(destination.parent)
        summary = completeness_summary(0, 0, include_counts=False)
        summary.update({
            "session_id": sess.session_id,
            "output_mode": "file",
            "output_path": path,
            "artifact_format": "el",
            "native_entry_count_known": False,
            "session_reason_record_count": len(sess.exclusion_records),
            "loaded_el_file_count": sess.loaded_el_file_count,
        })
        return ok_response(req, summary, {})

    def _exclude_unload_all(self, req: Json, sess) -> Json:
        args = action_args(req)
        _require_merged(args)
        if args.get("confirm") is not True:
            raise XcovError(
                "CONFIRMATION_REQUIRED",
                "exclude.unload_all requires confirm=true",
                path="$.args.confirm",
                expected="true",
                next_actions=["Set args.confirm=true to unload all exclusions."],
            )
        before = len(sess.exclusion_records)
        sess.backend.unload_exclusions(test="merged")
        sess.clear_exclusions()
        after = 0
        return ok_response(
            req,
            completeness_summary(1, 1),
            {"items": [{"before_count": before, "after_count": after, "status": "changed"}]},
        )

    def _exclude_csv_validate(self, req: Json, sess) -> Json:
        from xcov.backend import _VALID_METRICS, _SELECTOR_FIELDS, _selector_note

        documents = parse_directory(_csv_directory(req))
        # 先做 object 级解析（复用 _resolve_csv）
        _discard, resolutions = _resolve_csv(req, sess)

        # 按 source_file + csv_line 索引 resolution 结果
        resolved_map: dict[tuple, dict] = {}
        for r in resolutions:
            resolved_map[(r["coverage_kind"], r["source_file"], r["csv_line"])] = r

        all_errors: list = []
        stats = {"csv_format": 0, "selector_format": 0, "object_not_found": 0,
                  "total_rows": 0, "matched": 0}

        for doc in documents:
            for group in doc.groups:
                for i, row in enumerate(group.rows):
                    stats["total_rows"] += 1
                    kind = doc.kind
                    csv_line = int(row.get("_line_no") or (i + 1))

                    def _error_item(
                        error_type: str,
                        field: Optional[str],
                        message: str,
                        note: Optional[str] = None,
                    ) -> Json:
                        item: Json = {
                            "status": "error",
                            "row": csv_line,
                            "coverage_kind": kind,
                            "error_type": error_type,
                            "field": field,
                            "message": message,
                        }
                        if group.source_file:
                            item["source_file"] = group.source_file
                        if note:
                            item["note"] = note
                        return item

                    if kind == "container":
                        resolution = resolved_map.get((kind, group.source_file, csv_line))
                        if resolution is not None and resolution["status"] == "matched":
                            stats["matched"] += 1
                        else:
                            stats["object_not_found"] += 1
                            all_errors.append(_error_item(
                                "OBJECT_NOT_FOUND",
                                None,
                                "容器 CSV 行在 VDB 中未唯一匹配",
                                "instance 必须是 URG XML 真实 fullname；functional 容器必须精确匹配 group/point/cross。",
                            ))
                        continue

                    # Level 1: CSV format check
                    err = _check_csv_row_format(kind, row, csv_line, group.source_file)
                    if err:
                        all_errors.append(err)
                        stats["csv_format"] += 1
                        continue

                    # Level 2: Selector format check
                    metric = ""
                    if kind == "code":
                        metric = (row.get("metric") or "").strip()
                        if not metric:
                            all_errors.append(_error_item(
                                "CSV_FORMAT", "metric", "metric 列不能为空",
                            ))
                            stats["csv_format"] += 1
                            continue

                        if metric not in _VALID_METRICS:
                            all_errors.append(_error_item(
                                "SELECTOR_FORMAT",
                                "metric",
                                f"不支持的 metric: {metric}。合法值: {', '.join(sorted(_VALID_METRICS))}",
                            ))
                            stats["selector_format"] += 1
                            continue
                    elif kind == "functional":
                        metric = "functional"
                        if not (row.get("covergroup") or "").strip() or not (row.get("bin") or "").strip():
                            all_errors.append(_error_item(
                                "SELECTOR_FORMAT",
                                "covergroup",
                                "functional exclusion 必须填写 covergroup 和 bin",
                            ))
                            stats["selector_format"] += 1
                            continue
                        has_cp = bool((row.get("coverpoint") or "").strip())
                        has_cr = bool((row.get("cross") or "").strip())
                        if has_cp == has_cr:
                            all_errors.append(_error_item(
                                "SELECTOR_FORMAT",
                                "coverpoint",
                                "functional exclusion 必须且只能填写 coverpoint 或 cross 之一",
                            ))
                            stats["selector_format"] += 1
                            continue
                    elif kind == "assertion":
                        metric = "assert"
                        if not (row.get("assertion") or "").strip():
                            all_errors.append(_error_item(
                                "SELECTOR_FORMAT",
                                "assertion",
                                "assertion 列不能为空",
                            ))
                            stats["selector_format"] += 1
                            continue
                        akind = (row.get("assertion_kind") or "").strip()
                        if akind not in ASSERTION_KINDS:
                            all_errors.append(_error_item(
                                "SELECTOR_FORMAT",
                                "assertion_kind",
                                f"不支持的 assertion_kind: {akind}。合法值: {', '.join(ASSERTION_KINDS)}",
                            ))
                            stats["selector_format"] += 1
                            continue

                    # Level 3: Object existence (from resolutions)
                    key = (kind, group.source_file, csv_line)
                    resolution = resolved_map.get(key)
                    if resolution is None:
                        stats["object_not_found"] += 1
                        all_errors.append(_error_item(
                            "OBJECT_NOT_FOUND",
                            None,
                            "CSV 行在 VDB 中无匹配对象",
                        ))
                    elif resolution["status"] == "matched":
                        stats["matched"] += 1
                    else:
                        stats["object_not_found"] += 1
                        all_errors.append(_error_item(
                            "OBJECT_NOT_FOUND",
                            None,
                            f"解析状态: {resolution['status']} — {resolution.get('validity', resolution.get('reason', ''))}",
                        ))

        shown = all_errors[:10]
        return ok_response(
            req,
            completeness_summary(
                len(all_errors),
                len(shown),
                response_truncated=len(all_errors) > len(shown),
                truncation_scopes=(
                    ["data.items"] if len(all_errors) > len(shown) else []
                ),
            ),
            {"items": shown},
        )

    def _exclude_csv_apply(self, req: Json, sess) -> Json:
        documents, resolutions = _resolve_csv(req, sess)
        failures = [row for row in resolutions if row["status"] != "matched"]
        if failures:
            raise XcovError(
                "EXCLUSION_RESOLVE_FAILED",
                "every CSV record must resolve exactly once before apply",
                failed_count=len(failures),
            )
        rows = _apply_csv_refs_transactionally(sess, resolutions)
        _record_csv_documents(sess, documents)
        sess.mark_exclusion_dirty()
        return _items_ok(req, rows)

    def _exclude_csv_compile(self, req: Json, sess) -> Json:
        args = action_args(req)
        documents, resolutions = _resolve_csv(req, sess)
        failures = [row for row in resolutions if row["status"] != "matched"]
        if failures:
            raise XcovError(
                "EXCLUSION_RESOLVE_FAILED",
                "compile publishes nothing unless every CSV record resolves exactly once",
                failed_count=len(failures),
            )
        output_dir = _prepare_output_directory(
            str(args.get("output_directory", _csv_directory(req))),
            bool(args.get("allow_absolute_path", False)),
            invalid_arg="args.output_directory" if "output_directory" in args else "args.directory",
        )
        published: List[Json] = []
        with tempfile.TemporaryDirectory(
            prefix=".xcov-exclusions-",
            dir=str(output_dir),
        ) as temporary:
            temp_root = Path(temporary)
            temp_paths: Dict[str, Path] = {}
            baseline = temp_root / "baseline.el"
            sess.backend.save_exclusions(str(baseline), test="merged")
            try:
                sess.backend.unload_exclusions(test="merged")
                for document in documents:
                    kind_rows = [
                        row for row in resolutions
                        if row["coverage_kind"] == document.kind
                    ]
                    for row in kind_rows:
                        result = (
                            sess.backend.set_exclusion_locator(
                                row["locators"][0], True, test="merged",
                            )
                            if document.kind == "container"
                            else sess.backend.set_exclusion(
                                row["coverage_refs"][0], True, test="merged",
                            )
                        )
                        if result["status"] == "failed":
                            raise XcovError(
                                "EXCLUSION_APPLY_FAILED",
                                "compile setter failed; no artifacts were published",
                                coverage_kind=document.kind,
                            )
                    temp_path = temp_root / f"{document.kind}.el"
                    sess.backend.save_exclusions(str(temp_path), test="merged")
                    temp_paths[document.kind] = temp_path
                    sess.backend.unload_exclusions(test="merged")
                backups: Dict[str, Path] = {}
                replaced: List[str] = []
                baseline_records = dict(sess.exclusion_records)
                baseline_reason_revision = sess.reason_revision
                baseline_persisted_revision = sess.persisted_reason_revision
                baseline_loaded_without_reasons = sess.loaded_el_without_reasons
                baseline_loaded_file_count = sess.loaded_el_file_count
                try:
                    for kind in ("code", "functional", "assertion", "container"):
                        destination = output_dir / f"{kind}.el"
                        if destination.exists():
                            backup = temp_root / f"{kind}.previous.el"
                            os.replace(destination, backup)
                            backups[kind] = backup
                        os.replace(temp_paths[kind], destination)
                        _fsync_file(destination)
                        replaced.append(kind)
                        published.append({
                            "coverage_kind": kind,
                            "path": str(destination),
                            "status": "published",
                        })
                    _fsync_directory(output_dir)
                    sess.backend.load_exclusions(
                        [
                            str(output_dir / f"{kind}.el")
                            for kind in ("code", "functional", "assertion", "container")
                        ],
                        test="merged",
                    )
                    sess.exclusion_records.clear()
                    _record_csv_documents(sess, documents)
                    sess.mark_reasons_persisted()
                    sess.loaded_el_without_reasons = False
                    sess.loaded_el_file_count = 4
                except Exception:
                    sess.exclusion_records.clear()
                    sess.exclusion_records.update(baseline_records)
                    sess.reason_revision = baseline_reason_revision
                    sess.persisted_reason_revision = baseline_persisted_revision
                    sess.loaded_el_without_reasons = baseline_loaded_without_reasons
                    sess.loaded_el_file_count = baseline_loaded_file_count
                    for kind in reversed(("code", "functional", "assertion", "container")):
                        destination = output_dir / f"{kind}.el"
                        if kind in replaced and destination.exists():
                            destination.unlink()
                        if kind in backups:
                            os.replace(backups[kind], destination)
                    raise
            except Exception:
                sess.backend.unload_exclusions(test="merged")
                sess.backend.load_exclusions([str(baseline)], test="merged")
                raise
        sess.mark_exclusion_dirty()
        return _items_ok(req, published)

    def _exclude_csv_export(self, req: Json, sess) -> Json:
        args = action_args(req)
        directory = _prepare_output_directory(
            _csv_directory(req), bool(args.get("allow_absolute_path", False)),
        )

        documents = []
        paths = exclusion_paths(directory)
        for kind in KINDS:
            path = paths[kind]
            documents.append(
                parse_document(path, kind) if path.exists()
                else ExclusionDocument(kind, path, [])
            )

        exportable = [
            record for record in sess.exclusion_records.values()
            if isinstance(record.get("csv_row"), dict)
        ]
        unexportable_count = len(sess.exclusion_records) - len(exportable)
        by_kind = {document.kind: document for document in documents}
        identities: Dict[tuple, str] = {}
        for document in documents:
            for group in document.groups:
                for row in group.rows:
                    identity = _csv_row_identity(document.kind, group.source_file, row)
                    identities[identity] = row["reason"]

        added_count = 0
        for record in exportable:
            row = dict(record["csv_row"])
            kind = row.pop("coverage_kind")
            source_file = row.pop("source_file")
            row["reason"] = record["reason"]
            identity = _csv_row_identity(kind, source_file, row)
            previous_reason = identities.get(identity)
            if previous_reason is not None and previous_reason != row["reason"]:
                raise XcovError(
                    "EXCLUSION_REASON_CONFLICT",
                    "同一 exclusion 身份已有不同 reason；本次 CSV 导出未写入任何文件",
                    coverage_kind=kind, source_file=source_file,
                    existing_reason=previous_reason, requested_reason=row["reason"],
                    atomic_result="none_published",
                )
            if previous_reason is not None:
                continue
            document = by_kind[kind]
            _validate_row(document.path, 1, kind, row)
            group = next((item for item in document.groups if item.source_file == source_file), None)
            if group is None:
                group = ExclusionGroup(source_file, [])
                document.groups.append(group)
            group.rows.append(row)
            identities[identity] = row["reason"]
            added_count += 1

        formatted = {document.kind: format_document(document) for document in documents}
        directory.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".xcov-csv-export-", dir=str(directory)) as temporary:
            temp_root = Path(temporary)
            staged = {}
            backups = {}
            replaced = []
            try:
                for document in documents:
                    staged_path = temp_root / FILE_NAMES[document.kind]
                    staged_path.write_text(formatted[document.kind], encoding="utf-8")
                    _fsync_file(staged_path)
                    staged[document.kind] = staged_path
                for document in documents:
                    destination = document.path
                    if destination.exists():
                        backup = temp_root / (FILE_NAMES[document.kind] + ".previous")
                        os.replace(destination, backup)
                        backups[document.kind] = backup
                    os.replace(staged[document.kind], destination)
                    replaced.append(document.kind)
                _fsync_directory(directory)
            except Exception:
                for kind in reversed(KINDS):
                    destination = paths[kind]
                    if kind in replaced and destination.exists():
                        destination.unlink()
                    if kind in backups:
                        os.replace(backups[kind], destination)
                raise

        sess.mark_reasons_persisted()

        items = [{
            "coverage_kind": document.kind,
            "path": str(document.path),
            "status": "published",
            "group_count": len(document.groups),
            "record_count": document.row_count,
        } for document in documents]
        summary = completeness_summary(len(items), len(items))
        summary.update({
            "exported_session_record_count": len(exportable),
            "added_record_count": added_count,
            "unexportable_session_record_count": unexportable_count,
            "el_reason_unknown": sess.loaded_el_without_reasons,
        })
        warnings = []
        if sess.loaded_el_without_reasons:
            warnings.append("当前 session 从 EL 导入的 exclusion 没有 reason，未写入 CSV")
        if unexportable_count:
            warnings.append(f"{unexportable_count} 条 session exclusion 缺少可移植 CSV 身份，未写入 CSV")
        return ok_response(req, summary, {"items": items}, warnings=warnings)

    def _exclude_csv_format(self, req: Json) -> Json:
        args = action_args(req)
        directory = _csv_directory(req)
        if bool(args.get("write", False)):
            directory = str(_prepare_output_directory(
                directory, bool(args.get("allow_absolute_path", False)),
            ))
        rows = format_directory(
            directory,
            write=bool(args.get("write", False)),
        )
        return _items_ok(req, rows)


def action_args(req: Json) -> Json:
    return dict(req.get("args") or {})


def _items_ok(req: Json, rows: List[Json]) -> Json:
    return ok_response(
        req,
        completeness_summary(len(rows), len(rows)),
        {"items": rows},
    )


def _require_merged(args: Json) -> None:
    test = str(args.get("test", "merged"))
    if test != "merged":
        raise XcovError(
            "TEST_MODE_NOT_SUPPORTED",
            'exclusion management requires test="merged"',
            test=test,
        )


def _existing_input_path(path: str, args: Json) -> str:
    candidate = Path(path)
    if candidate.is_absolute() and not args.get("allow_absolute_path", False):
        raise XcovError(
            "ABSOLUTE_PATH_NOT_ALLOWED",
            "absolute exclusion input path requires allow_absolute_path=true",
            path=path,
        )
    resolved = candidate.resolve()
    if not resolved.is_file():
        raise XcovError(
            "EXCLUSION_FILE_NOT_FOUND",
            "native exclusion file does not exist",
            path=str(resolved),
        )
    return str(resolved)
def _csv_directory(req: Json) -> str:
    return str(action_args(req).get("directory", "coverage_exclusions"))


def _check_csv_row_format(
    kind: str,
    row: dict,
    csv_line: int,
    source_file: str = "",
) -> dict | None:
    """校验单行 CSV 格式。返回 error dict 或 None。"""
    src = source_file or row.get("_source_file") or ""

    def _err(field: str, message: str) -> dict:
        item: dict = {
            "status": "error", "row": csv_line, "coverage_kind": kind,
            "error_type": "CSV_FORMAT", "field": field,
            "message": message,
        }
        if src:
            item["source_file"] = src
        return item

    scope = (row.get("scope") or "").strip()
    if not scope:
        return _err("scope", "scope 列不能为空")
    line_val = row.get("line", "")
    if (line_val == "" or line_val is None) and not (
        kind == "code" and row.get("metric") == "toggle"
    ):
        return _err("line", "line 列不能为空")
    try:
        if line_val not in ("", None):
            int(line_val)
    except (ValueError, TypeError):
        return _err("line", f"line 列值 '{line_val}' 不是合法数字")
    return None


def _resolve_csv(req: Json, sess) -> tuple[List[Any], List[Json]]:
    args = action_args(req)
    _require_merged(args)
    documents = parse_directory(_csv_directory(req))
    leaf_documents = [document for document in documents if document.kind != "container"]
    rows: List[Json] = []
    exact_metrics: Dict[str, set[str]] = defaultdict(set)
    functional_groups: set[str] = set()
    for document in leaf_documents:
        for group in document.groups:
            for row in group.rows:
                if document.kind == "functional":
                    functional_groups.add(str(row["covergroup"]))
                else:
                    exact_metrics[str(row["scope"])].add(
                        "assert" if document.kind == "assertion" else str(row["metric"])
                    )
    for scope, metrics in sorted(exact_metrics.items()):
        rows.extend(sess.backend.exact_scope_items(sorted(metrics), scope, test="merged"))
    if functional_groups:
        rows.extend(sess.backend.functional_items_filtered(functional_groups, test="merged"))
    resolutions = resolve_documents(leaf_documents, rows)
    container = next(document for document in documents if document.kind == "container")
    container_records = [row for group in container.groups for row in group.rows]
    if container_records:
        resolutions.extend(sess.backend.resolve_container_records(container_records, test="merged"))
    return documents, resolutions


def _apply_csv_refs_transactionally(sess, resolutions: List[Json]) -> List[Json]:
    with tempfile.TemporaryDirectory(prefix=".xcov-apply-") as temporary:
        baseline = Path(temporary) / "baseline.el"
        sess.backend.save_exclusions(str(baseline), test="merged")
        rows: List[Json] = []
        try:
            for resolution in resolutions:
                if resolution["coverage_kind"] == "container":
                    locator = resolution["locators"][0]
                    result = sess.backend.set_exclusion_locator(
                        locator, True, test="merged",
                    )
                    # Container locators do not own a session coverage_ref;
                    # the response contract still requires a stable identity.
                    result.setdefault(
                        "coverage_ref",
                        "container:" + str(locator.get("scope") or ""),
                    )
                else:
                    result = sess.backend.set_exclusion(
                        resolution["coverage_refs"][0], True, test="merged",
                    )
                result.pop("_csv_row", None)
                rows.append(result)
                if result["status"] == "failed":
                    raise XcovError(
                        "EXCLUSION_APPLY_FAILED",
                        "one or more report-time exclusion setters failed",
                        failed_count=1,
                    )
        except Exception:
            sess.backend.unload_exclusions(test="merged")
            sess.backend.load_exclusions([str(baseline)], test="merged")
            raise
    return rows


def _required_reason(value: Any) -> str:
    reason = str(value).strip()
    if not reason:
        raise XcovError("SCHEMA_INVALID", "reason 不能为空", path="$.args")
    return reason


def _source_and_line(item: Json) -> tuple[str, int]:
    source_files = item.get("source_files") or []
    source_file = str(source_files[0]) if source_files else ""
    if source_file and Path(source_file).is_absolute():
        try:
            source_file = str(Path(source_file).resolve().relative_to(Path.cwd().resolve()))
        except ValueError:
            source_file = Path(source_file).name
    for target in item.get("targets") or []:
        target_line = target.get("csv_line")
        target_file = str(target.get("csv_source_file") or "")
        if isinstance(target_line, int) and target_line > 0:
            if target_file and Path(target_file).is_absolute():
                try:
                    target_file = str(Path(target_file).resolve().relative_to(Path.cwd().resolve()))
                except ValueError:
                    target_file = Path(target_file).name
            chosen_file = source_file or target_file
            if chosen_file:
                return chosen_file, target_line
    candidates = [item.get("gap") or {}, item.get("group") or {}]
    pending: List[Any] = list(candidates)
    while pending:
        candidate = pending.pop(0)
        if isinstance(candidate, dict):
            at = candidate.get("at")
            if isinstance(at, str) and ":" in at:
                file_name, line_text = at.rsplit(":", 1)
                if line_text.isdigit() and (source_file or file_name):
                    return source_file or file_name, int(line_text)
            line = candidate.get("line")
            if isinstance(line, int) and line > 0:
                candidate_file = str(candidate.get("file") or "")
                if candidate_file and Path(candidate_file).is_absolute():
                    try:
                        candidate_file = str(
                            Path(candidate_file).resolve().relative_to(Path.cwd().resolve())
                        )
                    except ValueError:
                        candidate_file = Path(candidate_file).name
                if source_file or candidate_file:
                    return source_file or candidate_file, line
            pending.extend(candidate.values())
        elif isinstance(candidate, list):
            pending.extend(candidate)
    if item.get("metric") == "toggle" and source_file:
        return source_file, 0
    raise XcovError(
        "EXCLUSION_CSV_IDENTITY_MISSING",
        "gap 缺少可持久化的源码文件或行号；本次 exclude.add 未生效任何条目",
        gap_id=item.get("gap_id"), atomic_result="none_applied",
    )


def _gap_csv_rows(item: Json) -> List[Json]:
    source_file, line = _source_and_line(item)
    metric = item["metric"]
    gap = item["gap"]
    if metric == "functional":
        return [{
            "coverage_kind": "functional", "source_file": source_file,
            "scope": str(gap.get("scope") or ""), "line": str(line),
            "covergroup": str(gap.get("covergroup") or ""),
            "coverpoint": str(gap.get("coverpoint") or ""),
            "cross": str(gap.get("cross") or ""), "bin": str(gap.get("bin") or ""),
        }]
    if metric == "assert":
        assertion_kind = _canonical_assertion_kind(
            gap.get("kind") or gap.get("assert_kind") or gap.get("type")
        )
        return [{
            "coverage_kind": "assertion", "source_file": source_file,
            "scope": str(gap.get("scope") or ""), "line": str(line),
            "assertion": str(gap.get("full_name") or gap.get("name") or ""),
            "assertion_kind": assertion_kind,
        }]
    rows = []
    for target in item["targets"]:
        obj = target.get("csv_object", "")
        bin_name = target.get("csv_bin", "")
        if metric != "line" and (not obj or not bin_name):
            raise XcovError(
                "EXCLUSION_CSV_IDENTITY_MISSING",
                "gap 的直接 NPI locator 缺少 CSV 身份；本次 exclude.add 未生效任何条目",
                gap_id=item.get("gap_id"), atomic_result="none_applied",
            )
        rows.append({
            "coverage_kind": "code", "source_file": source_file,
            "scope": item["scope"], "metric": metric,
            "line": "" if metric == "toggle" and line == 0 else str(line),
            "object": obj, "bin": bin_name,
        })
    return rows


def _record_csv_documents(sess, documents: List[Any]) -> None:
    for document in documents:
        for group in document.groups:
            for source_row in group.rows:
                row = {key: value for key, value in source_row.items() if not key.startswith("_") and key != "reason"}
                row.update({"coverage_kind": document.kind, "source_file": group.source_file})
                key = "csv:" + json.dumps(row, sort_keys=True, separators=(",", ":"))
                sess.record_exclusion(key, {"reason": source_row["reason"], "csv_row": row})
    sess.mark_reasons_persisted()


def _container_identity(row: Json) -> tuple[str, str, str, str]:
    return (
        str(row["target_kind"]), str(row["scope"]),
        str(row.get("covergroup") or ""), str(row.get("item") or ""),
    )


def _csv_row_identity(kind: str, source_file: str, row: Json) -> tuple:
    fields = {
        "code": ("scope", "metric", "line", "object", "bin"),
        "functional": ("scope", "line", "covergroup", "coverpoint", "cross", "bin"),
        "assertion": ("scope", "line", "assertion", "assertion_kind"),
        "container": ("target_kind", "scope", "covergroup", "item", "expansion_root"),
    }[kind]
    return (kind, source_file, *(str(row.get(field, "")) for field in fields))


def _selector_or_default(
    args: Json,
    field: str,
    default: Iterable[str],
) -> List[str]:
    if field not in args:
        return list(default)
    selected = args[field]
    if not isinstance(selected, list) or not selected:
        raise XcovError(
            "INVALID_SELECTOR",
            f"args.{field} must be a non-empty array when provided",
            field=f"args.{field}",
        )
    return list(selected)


def _log_session_id(req: Json) -> str:
    target = req.get("target") if isinstance(req.get("target"), dict) else {}
    args = req.get("args") if isinstance(req.get("args"), dict) else {}
    if target.get("session_id"):
        return str(target["session_id"])
    if req.get("action") == "session.open" and args.get("name"):
        return str(args["name"])
    return "adhoc"


def _response_log_session_id(req: Json, rsp: Json) -> str:
    data = rsp.get("data") if isinstance(rsp.get("data"), dict) else {}
    session = data.get("session") if isinstance(data.get("session"), dict) else {}
    if session.get("session_id"):
        return str(session["session_id"])
    return _log_session_id(req)


def _scope_parent(full_name: str) -> Optional[str]:
    if "." not in full_name:
        return None
    return full_name.rsplit(".", 1)[0]


def _selected_scope_children(
    scope_rows: List[Json],
    selected_scopes: List[str],
    operation_counter: Optional[Json] = None,
) -> Dict[str, List[str]]:
    adjacency: Dict[str, List[str]] = defaultdict(list)
    scans = 0
    for row in scope_rows:
        scans += 1
        parent = row.get("parent")
        if isinstance(parent, str):
            adjacency[parent].append(row["full_name"])
    result: Dict[str, List[str]] = {}
    for scope in selected_scopes:
        scans += 1
        result[scope] = sorted(adjacency.get(scope, []))
    if operation_counter is not None:
        operation_counter["scope_index_operations"] = scans
    return result


def _indexed_scopes(scopes: List[Json]) -> Dict[str, Json]:
    return {
        row["full_name"]: row
        for row in sorted(scopes, key=lambda item: (item["depth"], item["full_name"]))
    }


def _is_descendant(scope: str, root: str) -> bool:
    return scope == root or scope.startswith(root + ".")


def _is_direct_child(scope: str, parent: Optional[str]) -> bool:
    return _scope_parent(scope) == parent


def _scope_search_rows(scopes: Dict[str, Json], coverage: Dict[str, Json], args: Json) -> List[Json]:
    root = args.get("scope")
    rows = list(scopes.values())
    if root:
        rows = [r for r in rows if _is_descendant(r["full_name"], str(root))]
    return [_merge_scope_coverage(r, coverage.get(r["full_name"])) for r in rows]


def _scope_summary_rows(scopes: Dict[str, Json], coverage: Dict[str, Json], args: Json) -> List[Json]:
    root = args.get("scope")
    if root:
        full = str(root)
        if full not in scopes:
            raise XcovError(
                "SCOPE_NOT_FOUND",
                "coverage scope not found",
                scope=full,
                path="$.args.scope",
                received=full,
                expected="existing hierarchy scope name in the opened VDB",
                next_actions=[
                    "Call scope.summary without args.scope to list available top scopes.",
                ],
            )
        return [_merge_scope_coverage(scopes[full], coverage.get(full))]
    top_names = [name for name, row in scopes.items() if row["depth"] == 0]
    return [_merge_scope_coverage(scopes[name], coverage.get(name)) for name in top_names]


def _scope_children_rows(scopes: Dict[str, Json], coverage: Dict[str, Json], args: Json) -> List[Json]:
    root = args.get("scope")
    parent = str(root) if root else None
    recursive = bool(args.get("recursive", False))
    out = []
    for full, row in scopes.items():
        if root:
            selected = _is_descendant(full, parent) and full != parent if recursive else _is_direct_child(full, parent)
        else:
            selected = row["depth"] == 0
        if selected:
            out.append(_merge_scope_coverage(row, coverage.get(full)))
    return out


# Metrics available in the fixed URG summary contract.
_URG_METRICS = frozenset(METRICS)


def _coverage_from_urg(
    scope_metrics: Dict[str, Json],
    scopes: Dict[str, Json],
    metrics: List[str],
) -> Dict[str, Json]:
    """Build per-scope coverage directly from URG subtree metrics.

    Every instance row in ``session.xml`` already describes that instance's
    subtree.  Summing descendants here would double count and become O(N^2).
    """
    if not scope_metrics:
        return {}
    result: Dict[str, Json] = {}
    for scope_name, available in scope_metrics.items():
        metric_rows: List[Json] = []
        for mname in metrics:
            mt = available.get(mname)
            if mt is None:
                continue
            metric_rows.append({
                "metric": mname,
                "covered": mt["covered"],
                "coverable": mt["coverable"],
                "missing": mt["coverable"] - mt["covered"],
                "coverage_pct": mt.get(
                    "pct",
                    coverage_pct(mt["covered"], mt["coverable"]),
                ),
            })
        percentages = [
            row["coverage_pct"]
            for row in metric_rows
            if row["coverage_pct"] is not None
        ]
        row: Json = {
            "coverage_pct": (
                round(sum(percentages) / len(percentages), 4)
                if percentages else None
            ),
            "metrics": metric_rows,
        }
        if len(metric_rows) == 1:
            only = metric_rows[0]
            row.update({
                "covered": only["covered"],
                "coverable": only["coverable"],
                "missing": only["missing"],
            })
        if metric_rows or scope_name in scopes:
            result[scope_name] = row
    return result


def _code_coverage_from_urg(
    scope_metrics: Dict[str, Json],
    group_by: str,
    metrics: List[str],
) -> List[Json]:
    """Aggregate code coverage from URG scope_metrics by metric or scope."""
    if group_by == "metric":
        return _metrics_from_urg(scope_metrics, metrics)
    # group_by == "scope"
    rows: List[Json] = []
    for sname in sorted(scope_metrics):
        mets = scope_metrics[sname]
        selected = [mets[name] for name in metrics if name in mets]
        percentages = [
            value.get(
                "pct",
                coverage_pct(value["covered"], value["coverable"]),
            )
            for value in selected
        ]
        percentages = [value for value in percentages if value is not None]
        row: Json = {
            "scope": sname,
            "coverage_pct": (
                round(sum(percentages) / len(percentages), 4)
                if percentages else None
            ),
        }
        if len(selected) == 1:
            row.update({
                "covered": selected[0]["covered"],
                "coverable": selected[0]["coverable"],
                "missing": selected[0]["missing"],
            })
        rows.append(row)
    return rows


def _metrics_from_urg(
    scope_metrics: Dict[str, Json],
    metrics: Optional[List[str]] = None,
) -> List[Json]:
    """Aggregate only independent top-scope subtree metrics."""
    names = set(scope_metrics)
    roots = [
        name for name in names
        if "." not in name or name.rsplit(".", 1)[0] not in names
    ]
    wanted = metrics or sorted({metric for row in scope_metrics.values() for metric in row})
    totals: Dict[str, Dict[str, Any]] = {
        metric: {"covered": 0, "coverable": 0, "percentages": []}
        for metric in wanted
    }
    for scope_name in roots:
        mets = scope_metrics[scope_name]
        for mname, vals in mets.items():
            if mname not in totals:
                continue
            totals[mname]["covered"] += vals["covered"]
            totals[mname]["coverable"] += vals["coverable"]
            totals[mname]["percentages"].append(
                vals.get("pct", coverage_pct(vals["covered"], vals["coverable"]))
            )
    rows: List[Json] = []
    for mname in wanted:
        vals = totals[mname]
        if not vals["percentages"]:
            continue
        rows.append({
            "metric": mname,
            "covered": vals["covered"],
            "coverable": vals["coverable"],
            "missing": vals["coverable"] - vals["covered"],
            "coverage_pct": (
                vals["percentages"][0]
                if len(vals["percentages"]) == 1
                else coverage_pct(vals["covered"], vals["coverable"])
            ),
        })
    return rows


def _coverage_score_rows(items: List[Json]) -> List[Json]:
    """Rows that contribute to URG dashboard-style code coverage totals."""
    return [item for item in items if is_score_bearing_row(item)]


def _merge_scope_coverage(scope: Json, cov: Optional[Json]) -> Json:
    out = dict(scope)
    cov = cov or {"coverage_pct": None, "metrics": []}
    out["coverage_pct"] = cov.get("coverage_pct")
    for key in ("covered", "coverable", "missing"):
        if key in cov:
            out[key] = cov[key]
    metrics = cov.get("metrics") if isinstance(cov.get("metrics"), list) else []
    for metric in METRICS:
        row = next((m for m in metrics if m.get("metric") == metric), None)
        out[f"{metric}_pct"] = row.get("coverage_pct") if row else None
    return out


def _project_columns(row: Json, columns: List[str]) -> Json:
    return {key: row.get(key) for key in columns}


def _project_scope_brief_rows(rows: List[Json]) -> List[Json]:
    return [_project_columns(row, ["full_name", "coverage_pct"]) for row in rows]


def _project_scope_summary_rows(rows: List[Json]) -> List[Json]:
    pct_columns = (
        "line_pct", "toggle_pct", "branch_pct", "condition_pct",
        "fsm_pct", "assert_pct", "functional_pct",
    )
    projected: List[Json] = []
    for source in rows:
        target: Json = {
            "full_name": source.get("full_name"),
            "coverage_pct": source.get("coverage_pct"),
        }
        for key in pct_columns:
            value = source.get(key)
            if value is not None:
                target[key] = value
        for key in ("covered", "coverable", "missing"):
            if key in source:
                target[key] = source[key]
        projected.append(target)
    return projected


def _project_code_coverage_summary_rows(rows: List[Json]) -> List[Json]:
    forbidden = {"name", "full_name", "functional_pct"}
    return [{key: value for key, value in row.items() if key not in forbidden}
            for row in rows]


def _project_functional_coverage_summary_rows(rows: List[Json], group_by: str) -> List[Json]:
    columns = [
        group_by, "covered", "coverable", "missing",
        "coverage_pct",
    ]
    return [_project_columns(row, columns) for row in rows]


def _project_assert_summary_rows(rows: List[Json]) -> List[Json]:
    projected: List[Json] = []
    for row in rows:
        raw_status = row.get("status")
        if isinstance(raw_status, list):
            status = raw_status[0] if raw_status else "not_covered"
        else:
            status = str(raw_status or "not_covered")
        projected.append({
            "full_name": row.get("full_name"),
            "status": status,
            "attempts": row.get("attempts"),
            "real_successes": row.get("real_successes"),
        })
    return projected


def _code_metrics() -> List[str]:
    return [m for m in METRICS if m != "functional"]


def _summary_from_items(items: List[Json], group_by: str) -> List[Json]:
    groups: Dict[str, List[Json]] = defaultdict(list)
    for item in items:
        if group_by == "source_file":
            key = item["evidence"]["file"] or "<unknown>"
        elif group_by == "metric":
            key = item["metric"]
        elif group_by == "scope":
            key = item["scope"] or "<unknown>"
        elif group_by == "type":
            key = item["type"]
        elif group_by in {"covergroup", "coverpoint", "cross", "bin"}:
            key = item.get(group_by) or "<unknown>"
        else:
            raise XcovError(
                "INTERNAL_CONTRACT_ERROR",
                "unsupported coverage summary grouping",
                group_by=group_by,
            )
        groups[key].append(item)
    rows: List[Json] = []
    for key, subset in groups.items():
        coverable = sum(i["coverable"] for i in subset)
        covered = sum(i["covered"] for i in subset)
        rows.append({group_by: key, "covered": covered, "coverable": coverable,
                     "missing": coverable - covered,
                     "coverage_pct": coverage_pct(covered, coverable),
                     "metric": key if group_by == "metric" else "summary",
                     "name": key, "full_name": key})
    return rows


ASSERT_OBJECT_TYPES = {"npiCovAssert", "npiCovCoverProperty", "npiCovCoverSequence"}
ASSERT_BIN_TO_FIELD = {
    "npiCovAttemptBin": "attempts",
    "npiCovSuccessBin": "real_successes",
    "npiCovFailureBin": "failures",
    "npiCovIncompleteBin": "incomplete",
    "npiCovFirstmatchBin": "first_match",
}


def _assert_report_rows(items: List[Json], include_source: bool) -> tuple[List[Json], Json]:
    objects = [row for row in items if row["type"] in ASSERT_OBJECT_TYPES]
    bins_by_object: Dict[str, List[Json]] = defaultdict(list)
    for row in items:
        if row["type"] in ASSERT_BIN_TO_FIELD:
            bins_by_object[row["assert_object"]].append(row)
    rows: List[Json] = []
    for obj in objects:
        full = obj["assert_object"]
        counts = _assert_counts(bins_by_object.get(full, []))
        row: Json = {
            "kind": obj["assert_kind"],
            "name": obj["name"],
            "full_name": full,
            "category": obj.get("category"),
            "severity": obj.get("severity"),
            "covered": obj["covered"],
            "coverable": obj["coverable"],
            "missing": obj["missing"],
            "coverage_pct": obj["coverage_pct"],
            "status": obj["status"],
            **counts,
        }
        if include_source:
            row["evidence"] = obj["evidence"]
        rows.append(row)
    sections = {
        "category_summary": _count_by(rows, "category"),
        "severity_summary": _count_by(rows, "severity"),
        "assert_summary": _kind_summary(rows, "assertion"),
        "cover_property_summary": _kind_summary(rows, "cover_property"),
        "cover_sequence_summary": _kind_summary(rows, "cover_sequence"),
    }
    return rows, sections


def _assert_counts(rows: List[Json]) -> Json:
    counts: Json = {
        "attempts": 0,
        "real_successes": 0,
        "failures": 0,
        "incomplete": 0,
        "first_match": 0,
    }
    for row in rows:
        field = ASSERT_BIN_TO_FIELD.get(row["type"])
        if not field:
            continue
        counts[field] += row["count"]
    if counts["attempts"] == 0:
        counts["without_attempts"] = 1
    else:
        counts["without_attempts"] = 0
    return counts


def _count_by(rows: List[Json], field: str) -> List[Json]:
    grouped: Dict[str, int] = defaultdict(int)
    for row in rows:
        key = row.get(field)
        if key is None:
            key = "unknown"
        grouped[str(key)] += 1
    return [{field: key, "count": count} for key, count in sorted(grouped.items())]


def _kind_summary(rows: List[Json], kind: str) -> Json:
    subset = [row for row in rows if row.get("kind") == kind]
    return {
        "coverage_kind": kind,
        "total": len(subset),
        "success": sum(1 for row in subset if row["missing"] == 0),
        "failure": sum(1 for row in subset if row["failures"] > 0),
        "incomplete": sum(1 for row in subset if row["incomplete"] > 0),
        "without_attempts": sum(row["without_attempts"] for row in subset),
        "attempts": sum(row["attempts"] for row in subset),
        "real_successes": sum(row["real_successes"] for row in subset),
        "first_match": sum(row["first_match"] for row in subset),
    }


def _first_evidence(rows: List[Json]) -> Json:
    for row in rows:
        ev = row.get("evidence") if isinstance(row.get("evidence"), dict) else {}
        if ev.get("file") or ev.get("line") is not None:
            return dict(ev)
    return {}


def _fsync_file(path: Path) -> None:
    with path.open("rb") as stream:
        os.fsync(stream.fileno())


def _ensure_artifact_budget(path: Path, resource_kind: str) -> None:
    size = path.stat().st_size
    if size > MAX_ARTIFACT_BYTES:
        raise XcovError(
            "RESOURCE_BUDGET_EXCEEDED",
            "URG artifact exceeds the xcov byte budget",
            resource_kind=resource_kind,
            resource_count=size,
            max_resource_count=MAX_ARTIFACT_BYTES,
        )


def _nested_gap_count(value: Any) -> int:
    if isinstance(value, dict):
        total = 0
        for key, item in value.items():
            if key in {"gaps", "uncovered"} and isinstance(item, list):
                total += len(item)
            else:
                total += _nested_gap_count(item)
        return total
    if isinstance(value, list):
        return sum(_nested_gap_count(item) for item in value)
    return 0


def _fsync_directory(path: Path) -> None:
    descriptor = os.open(path, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def _fsync_tree(root: Path) -> None:
    directories = [root]
    for current, names, files in os.walk(root):
        current_path = Path(current)
        for name in names:
            child = current_path / name
            if child.is_symlink():
                raise XcovError(
                    "OUTPUT_ARTIFACT_UNSAFE",
                    "staged export must not contain symlinks",
                )
            directories.append(child)
        for name in files:
            child = current_path / name
            if child.is_symlink() or not child.is_file():
                raise XcovError(
                    "OUTPUT_ARTIFACT_UNSAFE",
                    "staged export must contain only regular files",
                )
            _fsync_file(child)
    for directory in reversed(directories):
        _fsync_directory(directory)


def _prepare_publish_parent(
    target: Path,
    output: Json,
    *,
    invalid_arg: str = "args.output.path",
) -> None:
    original = str(output.get("path") or target)
    allow_absolute = bool(output.get("allow_absolute_path", False))
    expected = Path(resolve_artifact_path(original, allow_absolute, invalid_arg=invalid_arg))
    if expected != target:
        raise XcovError("OUTPUT_PATH_UNSAFE", "output path changed during resolution",
                        invalid_arg=invalid_arg, path=original)
    target.parent.mkdir(parents=True, exist_ok=True)
    confirmed = Path(resolve_artifact_path(original, allow_absolute, invalid_arg=invalid_arg))
    if confirmed != target:
        raise XcovError("OUTPUT_PATH_UNSAFE", "output path changed while creating its parent",
                        invalid_arg=invalid_arg, path=original)


def _prepare_output_directory(
    path: str,
    allow_absolute_path: bool,
    *,
    invalid_arg: str = "args.directory",
) -> Path:
    target = Path(resolve_artifact_path(path, allow_absolute_path, invalid_arg=invalid_arg))
    _prepare_publish_parent(target, {
        "path": path,
        "allow_absolute_path": allow_absolute_path,
    }, invalid_arg=invalid_arg)
    target.mkdir(parents=True, exist_ok=True)
    confirmed = Path(resolve_artifact_path(path, allow_absolute_path, invalid_arg=invalid_arg))
    if confirmed != target or target.is_symlink() or not target.is_dir():
        raise XcovError("OUTPUT_PATH_UNSAFE", "output directory is not a safe directory",
                        invalid_arg=invalid_arg, path=path)
    return target


def _export_output_path(args: Json) -> str:
    output = args.get("output") if isinstance(args.get("output"), dict) else {}
    path = output.get("path")
    if not path:
        raise XcovError("OUTPUT_PATH_REQUIRED", "output.path is required")
    return resolve_artifact_path(
        str(path), bool(output.get("allow_absolute_path", False)),
    )


def _md(value: Any) -> str:
    text = "" if value is None else str(value)
    return text.replace("|", "\\|").replace("\n", " ")


def _yes_no_covered(value: Any, status: List[str] | None = None) -> str:
    if value is None:
        if status:
            for s in status:
                if s not in ("covered", "not_covered"):
                    return s
            if "not_covered" in status:
                return "no_collected"
            return status[0]
        return "no_collected"
    if not isinstance(value, int) or isinstance(value, bool):
        raise XcovError(
            "INTERNAL_CONTRACT_ERROR",
            "derived covered count is not an integer",
            field="covered",
        )
    return "yes" if value > 0 else "no"


def _code_item_label(row: Json) -> str:
    metric = row.get("metric")
    if metric == "branch":
        return " / ".join(str(v) for v in (row.get("branch"), row.get("branch_bin")) if v not in (None, ""))
    if metric == "condition":
        return " / ".join(str(v) for v in (row.get("condition"), row.get("condition_bin")) if v not in (None, ""))
    if metric == "fsm":
        return str(row.get("fsm_transition") or row.get("full_name") or row.get("name") or "")
    return str(row.get("full_name") or row.get("name") or "")


def _functional_summary_rows(rows: List[Json], group_by: str) -> List[Json]:
    if group_by == "covergroup":
        return _functional_covergroup_score_rows(rows)
    return _summary_from_items(_functional_summary_level_rows(rows, group_by), group_by)


def _functional_covergroup_score_rows(rows: List[Json]) -> List[Json]:
    by_cg: Dict[str, List[Json]] = defaultdict(list)
    for row in rows:
        cg = row.get("covergroup")
        if cg:
            by_cg[str(cg)].append(row)
    out: List[Json] = []
    for cg, subset in by_cg.items():
        direct = [row for row in subset if _functional_level(row) in {"coverpoint", "cross"}]
        raw = next((row for row in subset if _functional_level(row) == "covergroup"), None)
        score_rows = direct or ([raw] if raw else [])
        pct_values = [
            float(row["coverage_pct"]) for row in score_rows
            if row and row.get("coverage_pct") is not None
        ]
        score_pct = round(sum(pct_values) / len(pct_values), 4) if pct_values else None
        raw_covered = raw["covered"] if raw else None
        raw_coverable = raw["coverable"] if raw else None
        out_row = {
            "covergroup": cg,
            "metric": "summary",
            "name": cg,
            "full_name": cg,
            "coverage_pct": score_pct,
            "score_basis": "average_direct_coverpoint_cross_pct" if direct else "covergroup_raw_pct",
            "score_item_count": len(score_rows),
            "raw_covered": raw_covered,
            "raw_coverable": raw_coverable,
            "raw_missing": raw["missing"] if raw else None,
            "raw_coverage_pct": raw["coverage_pct"] if raw else None,
        }
        if raw:
            out_row.update({
                "covered": raw["covered"],
                "coverable": raw["coverable"],
                "missing": raw["missing"],
            })
        out.append(out_row)
    return out
def _functional_level(row: Json) -> str:
    typ = row["type"]
    type_to_level = {
        "npiCovCovergroup": "covergroup",
        "npiCovCoverpoint": "coverpoint",
        "npiCovCross": "cross",
        "npiCovCoverBin": "bin",
    }
    try:
        return type_to_level[typ]
    except KeyError as exc:
        raise XcovError(
            "INTERNAL_CONTRACT_ERROR",
            "functional row is not a canonical functional coverage type",
            coverage_type=typ,
        ) from exc


def _filter_functional_levels(rows: List[Json], levels: Any) -> List[Json]:
    if levels is None:
        return rows
    if not isinstance(levels, list) or not levels:
        raise XcovError(
            "INVALID_SELECTOR",
            "args.levels must be a non-empty array when provided",
            field="args.levels",
        )
    wanted = {str(level) for level in levels}
    return [row for row in rows if _functional_level(row) in wanted]


def _functional_summary_level_rows(rows: List[Json], group_by: str) -> List[Json]:
    if group_by not in {"covergroup", "coverpoint", "cross", "bin"}:
        return rows
    return [row for row in rows if _functional_level(row) == group_by]

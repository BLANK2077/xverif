"""Declarative semantic diagnostic rules for xdebug request validation.

The runtime request schema generator projects these rules into each action's
request schema as `x-error-rules`.  The runtime validator evaluates them only
after schema validation has already failed, so they refine the diagnostic
without bypassing schema constraints.
"""

from __future__ import annotations

from typing import Any


def _mutex(*paths: str, message: str | None = None) -> dict[str, Any]:
    rule: dict[str, Any] = {"kind": "mutually_exclusive", "paths": list(paths)}
    if message:
        rule["message"] = message
    return rule


def _any_of(*alternatives: list[str], message: str | None = None) -> dict[str, Any]:
    rule: dict[str, Any] = {
        "kind": "required_any_of",
        "alternatives": [list(group) for group in alternatives],
    }
    if message:
        rule["message"] = message
    return rule


def _requires(when_path: str, then_paths: list[str], *,
              equals: Any = None,
              not_equals: Any = None,
              message: str | None = None,
              when_absent: bool = False) -> dict[str, Any]:
    rule: dict[str, Any] = {
        "kind": "requires",
        "when": {"path": when_path, "then": list(then_paths)},
    }
    if when_absent:
        rule["when"]["present"] = False
    elif not_equals is not None:
        rule["when"]["not_equals"] = not_equals
    elif equals is not None:
        rule["when"]["equals"] = equals
    else:
        rule["when"]["present"] = True
    if message:
        rule["message"] = message
    return rule


def _forbidden(when_path: str, forbidden_paths: list[str], *,
               equals: Any = None,
               not_equals: Any = None,
               message: str | None = None) -> dict[str, Any]:
    rule: dict[str, Any] = {
        "kind": "forbidden",
        "when": {"path": when_path, "forbid": list(forbidden_paths)},
    }
    if equals is not None:
        rule["when"]["equals"] = equals
    elif not_equals is not None:
        rule["when"]["not_equals"] = not_equals
    else:
        rule["when"]["present"] = True
    if message:
        rule["message"] = message
    return rule


ERROR_RULES_BY_ACTION: dict[str, list[dict[str, Any]]] = {
    "event.config.list": [
        _mutex("args.name", "args.line_limit",
               message="args.name and args.line_limit are mutually exclusive; use one at a time."),
    ],
    "event.find": [
        _any_of(["args.name"], ["args.clock", "args.signals"],
                message="Provide args.name, or both args.clock and args.signals."),
        _mutex("args.name", "args.clock",
               message="args.name and args.clock/args.signals are mutually exclusive."),
        _mutex("args.name", "args.signals",
               message="args.name and args.clock/args.signals are mutually exclusive."),
        _forbidden("args.mode", ["args.line_limit"], equals="first",
                   message="args.line_limit is only valid when args.mode is all (not mode=first)."),
    ],
    "event.export": [
        _any_of(["args.name"], ["args.clock", "args.signals"],
                message="Provide args.name, or both args.clock and args.signals."),
        _mutex("args.name", "args.clock",
               message="args.name and args.clock/args.signals are mutually exclusive."),
        _mutex("args.name", "args.signals",
               message="args.name and args.clock/args.signals are mutually exclusive."),
        _mutex("args.output.path", "args.line_limit",
               message="args.output.path and args.line_limit are mutually exclusive."),
        _forbidden("args.aggregate.events", ["args.line_limit"], equals=False,
                   message="args.line_limit is not valid when args.aggregate.events is false."),
    ],
    "list.delete": [
        _any_of(["args.signal"], ["args.index"],
                message="Provide exactly one of args.signal or args.index."),
        _mutex("args.signal", "args.index",
               message="args.signal and args.index are mutually exclusive; provide exactly one."),
    ],
    "table.export": [
        _any_of(["args.signals"], ["args.list"], ["args.axi"], ["args.apb"], ["args.ahb"],
                message="Provide exactly one signal source: args.signals, args.list, args.axi, args.apb, or args.ahb."),
        _mutex("args.signals", "args.list", "args.axi", "args.apb", "args.ahb",
               message="Signal sources args.signals, args.list, args.axi, args.apb, and args.ahb are mutually exclusive."),
        _mutex("args.output.path", "args.line_limit",
               message="args.line_limit is only valid in preview mode (omit args.output.path)."),
        _requires("args.output.file_format", ["args.output.path"],
                  message="args.output.file_format requires a non-empty args.output.path."),
        _requires("args.sample.kind", ["args.sample.clock"], equals="clock_edge",
                  message="args.sample.kind=clock_edge requires args.sample.clock."),
        _forbidden("args.sample.kind", ["args.sample.period"], equals="clock_edge",
                   message="args.sample.period is not valid when args.sample.kind=clock_edge."),
        _requires("args.sample.kind", ["args.sample.period"], equals="period",
                  message="args.sample.kind=period requires a positive args.sample.period."),
        _forbidden("args.sample.kind", ["args.sample.clock", "args.sample.edge", "args.sample.sample_point"], equals="period",
                   message="clock/edge/sample_point are not valid when args.sample.kind=period."),
        _forbidden("args.sample.kind", ["args.sample.clock", "args.sample.edge", "args.sample.sample_point", "args.sample.period"], equals="raw",
                   message="clock/edge/sample_point/period are not valid when args.sample.kind=raw."),
        _forbidden("args.sample.edge", ["args.sample.sample_point"], equals="negedge",
                   message="args.sample.sample_point is not valid when args.sample.edge=negedge."),
    ],
    "expr.normalize": [
        _mutex("args.expr", "args.signal",
               message="args.expr and args.signal are mutually exclusive."),
        _any_of(["args.expr"], ["args.signal"],
                message="Provide args.expr, or args.signal with a design target."),
    ],
    "list.load": [
        _any_of(["args.config"], ["args.config_path"],
                message="Provide exactly one of args.config or args.config_path."),
        _mutex("args.config", "args.config_path",
               message="args.config and args.config_path are mutually exclusive."),
    ],
    "stream.config.load": [
        _any_of(["args.config"], ["args.config_path"],
                message="Provide exactly one of args.config or args.config_path."),
        _mutex("args.config", "args.config_path",
               message="args.config and args.config_path are mutually exclusive."),
    ],
    "ahb.config.load": [
        _any_of(["args.config"], ["args.config_path"],
                message="Provide exactly one of args.config or args.config_path."),
        _mutex("args.config", "args.config_path",
               message="args.config and args.config_path are mutually exclusive."),
    ],
    "apb.config.load": [
        _any_of(["args.config"], ["args.config_path"],
                message="Provide exactly one of args.config or args.config_path."),
        _mutex("args.config", "args.config_path",
               message="args.config and args.config_path are mutually exclusive."),
    ],
    "axi.config.load": [
        _any_of(["args.config"], ["args.config_path"],
                message="Provide exactly one of args.config or args.config_path."),
        _mutex("args.config", "args.config_path",
               message="args.config and args.config_path are mutually exclusive."),
    ],
    "ahb.query": [
        _mutex("args.last", "args.query",
               message="args.last and args.query are mutually exclusive."),
    ],
    "apb.query": [
        _mutex("args.last", "args.query",
               message="args.last and args.query are mutually exclusive."),
    ],
    "axi.query": [
        _mutex("args.last", "args.query",
               message="args.last and args.query are mutually exclusive."),
    ],
    "value.at": [
        _any_of(["args.time"], ["args.times"],
                message="Provide exactly one time form: args.time or args.times."),
        _mutex("args.signal", "args.list",
               message="args.signal and args.list are mutually exclusive."),
        _mutex("args.signal", "args.apb",
               message="args.signal and args.apb are mutually exclusive."),
        _mutex("args.signal", "args.stream",
               message="args.signal and args.stream are mutually exclusive."),
        _mutex("args.signal", "args.axi",
               message="args.signal and args.axi are mutually exclusive."),
        _mutex("args.time", "args.times",
               message="args.time and args.times are mutually exclusive."),
        _requires("args.slice_hint", ["args.signal"],
                  message="args.slice_hint requires args.signal."),
    ],
    "stream.export": [
        _requires("args.cache_scope", ["args.time_range"], equals="range",
                  message="args.cache_scope=range requires args.time_range."),
        _mutex("args.output.path", "args.line_limit",
               message="args.output.path and args.line_limit are mutually exclusive."),
        _requires("args.output.file_format", ["args.output.path"],
                  message="args.output.file_format requires args.output.path."),
    ],
    "stream.query": [
        _requires("args.cache_scope", ["args.time_range"], equals="range",
                  message="args.cache_scope=range requires args.time_range."),
    ],
    "stream.validate": [
        _forbidden("args.dynamic", ["args.cache_scope"], equals=False,
                   message="args.cache_scope is not valid when args.dynamic is false."),
        _requires("args.cache_scope", ["args.time_range"], equals="range",
                  message="args.cache_scope=range requires args.time_range."),
    ],
    "list.export": [
        _mutex("args.output.path", "args.line_limit",
               message="args.output.path and args.line_limit are mutually exclusive."),
        _requires("args.output.file_format", ["args.output.path"],
                  message="args.output.file_format requires args.output.path."),
    ],
    "signal.changes": [
        _forbidden("args.mode", ["args.line_limit"], equals="summary",
                   message="args.line_limit is not valid when args.mode=summary."),
    ],
    "signal.sampled_pulse.inspect": [
        _requires("args.rules", ["args.payloads"],
                  message="args.rules requires args.payloads."),
    ],
    "axi.analysis": [
        _forbidden("args.analysis", ["args.line_limit"],
                   not_equals="pending",
                   message="args.line_limit is only valid for analysis=pending."),
    ],
    "ahb.export": [
        _requires("args.output.file_format", ["args.output.path"],
                  message="args.output.file_format requires args.output.path."),
    ],
    "apb.export": [
        _requires("args.output.file_format", ["args.output.path"],
                  message="args.output.file_format requires args.output.path."),
    ],
    "axi.export": [
        _requires("args.output.file_format", ["args.output.path"],
                  message="args.output.file_format requires args.output.path."),
    ],
    "session.close": [
        _forbidden("args.mode", ["args.ownership_token"],
                   not_equals="force",
                   message="args.ownership_token requires args.mode=force."),
        _forbidden("args.mode", ["args.retire_unreachable"],
                   not_equals="force",
                   message="args.retire_unreachable requires args.mode=force."),
    ],
}

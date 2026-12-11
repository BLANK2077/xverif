"""Merged coverage semantics for both xcov backends.

The fixture builds three coverage families from one design:

* ``full`` - code metrics, a covergroup and an assertion;
* ``code`` - code metrics only (covergroup compiled out);
* ``func`` - covergroup only (compiled and run without ``-cm``).

Each family contains two disjoint test cases, a repeated same-case run, a
single-VDB multi-test database (xcov's internal merge) and an URG ``-dbname``
database (external merge).  The tests assert the merged selection, the union
semantics and the parity between the C++/UCAPI and Python/URG backends.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess

import pytest


ROOT = Path(__file__).resolve().parents[2]
CPP_BINARY = ROOT / "xcov" / "bin" / "xcov"
XCOV_ENTRY = ROOT / "tools" / "xcov"

BACKENDS = ("ucapi", "urg")

CODE_METRICS = ("line", "branch", "toggle", "assert")
UNION_METRICS = ("line", "branch", "toggle")

ALL_VDBS = (
    "full_case1",
    "full_case2",
    "full_case1_repeat",
    "full_combined",
    "full_merged",
    "full_merged_same",
    "code_case1",
    "code_case2",
    "code_combined",
    "code_merged",
    "code_merged_same",
    "func_case1",
    "func_case2",
    "func_combined",
    "func_merged",
    "func_merged_same",
    "mixed_merged",
)


class Loop:
    """One stdio-loop subprocess with a single opened session."""

    def __init__(self, backend: str, vdb: Path, log_dir: Path) -> None:
        env = os.environ.copy()
        env["XVERIF_HOME"] = str(ROOT)
        env["XVERIF_XCOV_BACKEND"] = backend
        env["XVERIF_XCOV_LOG_DIR"] = str(log_dir)
        self.proc = subprocess.Popen(
            [str(XCOV_ENTRY), "--stdio-loop"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            env=env,
            bufsize=1,
        )
        ready = self.proc.stdout.readline()
        assert ready.strip(), "stdio-loop did not emit a ready frame"
        opened = self.call(
            "session.open",
            {"name": "cov0"},
            target={"vdb": str(vdb)},
        )
        assert opened["ok"], json.dumps(opened)[:500]
        self.session = "cov0"
        self.info = opened["data"]["session"]

    def call(self, action: str, args=None, target=None):
        request = {
            "api_version": "xcov.v1",
            "request_id": action,
            "action": action,
            "target": target or {"session_id": self.session},
            "args": args or {},
        }
        self.proc.stdin.write(json.dumps(request) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        assert line.strip(), "stdio-loop closed without a response"
        response = json.loads(line)
        assert response["json"]["ok"], json.dumps(response["json"])[:500]
        return response["json"]

    def close(self) -> None:
        try:
            self.call(
                "session.close",
                {"confirm_discard_reasons": True},
            )
        finally:
            try:
                self.proc.stdin.write(
                    json.dumps({
                        "api_version": "xcov.v1",
                        "request_id": "quit",
                        "action": "stdio.quit",
                    }) + "\n"
                )
                self.proc.stdin.flush()
                self.proc.wait(timeout=30)
            except Exception:
                self.proc.kill()

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()


class Snapshot:
    __slots__ = ("test_count", "top_scopes", "tests", "code", "coverpoints", "crosses")

    def __init__(self, test_count, top_scopes, tests, code, coverpoints, crosses):
        self.test_count = test_count
        self.top_scopes = tuple(top_scopes)
        self.tests = tuple(sorted(tests))
        self.code = {
            name: (int(covered), int(coverable))
            for name, (covered, coverable) in code.items()
        }
        self.coverpoints = {
            name: (int(covered), int(coverable))
            for name, (covered, coverable) in coverpoints.items()
        }
        self.crosses = {
            name: (int(covered), int(coverable))
            for name, (covered, coverable) in crosses.items()
        }


_CACHE: dict[tuple[str, str], Snapshot] = {}


def snapshot(backend: str, vdb: Path, log_dir: Path) -> Snapshot:
    key = (backend, vdb.stem)
    if key in _CACHE:
        return _CACHE[key]
    with Loop(backend, vdb, log_dir) as loop:
        info = loop.info
        tests = loop.call(
            "tests.list", {"limits": {"max_items": 100}}
        )["data"]["items"]
        code_rows = loop.call(
            "code_coverage.summary", {"group_by": "metric"}
        )["data"]["items"]
        coverpoint_rows = loop.call(
            "functional_coverage.summary",
            {"group_by": "coverpoint", "limits": {"max_items": 100}},
        )["data"]["items"]
        cross_rows = loop.call(
            "functional_coverage.summary",
            {"group_by": "cross", "limits": {"max_items": 100}},
        )["data"]["items"]
    result = Snapshot(
        test_count=int(info["test_count"]),
        top_scopes=info["top_scopes"],
        tests=[row["name"] for row in tests],
        code={row["metric"]: (row["covered"], row["coverable"]) for row in code_rows},
        coverpoints={
            row["coverpoint"]: (row["covered"], row["coverable"])
            for row in coverpoint_rows
            if row.get("coverpoint")
        },
        crosses={
            row["cross"]: (row["covered"], row["coverable"])
            for row in cross_rows
            if row.get("cross")
        },
    )
    _CACHE[key] = result
    return result


@pytest.fixture(autouse=True)
def _require_cpp_binary():
    if not CPP_BINARY.is_file():
        pytest.skip(f"C++ binary not built: {CPP_BINARY}; run `make -C xcov`")


def _database(resources: Path, name: str) -> Path:
    return resources / f"{name}.vdb"


@pytest.mark.parametrize("backend", BACKENDS)
def test_full_family_merges_code_and_functional(
    xverif_fixture, tmp_path, backend
):
    resources = xverif_fixture("xcov.coverage_matrix")
    case1 = snapshot(backend, _database(resources, "full_case1"), tmp_path)
    case2 = snapshot(backend, _database(resources, "full_case2"), tmp_path)
    merged = snapshot(backend, _database(resources, "full_merged"), tmp_path)
    combined = snapshot(backend, _database(resources, "full_combined"), tmp_path)

    assert set(merged.code) == set(CODE_METRICS)
    assert set(case1.code) == set(CODE_METRICS)
    assert merged.code["assert"] == (1, 1)

    for metric in UNION_METRICS:
        assert merged.code[metric] == combined.code[metric]
        assert merged.code[metric][1] == case1.code[metric][1]
        assert merged.code[metric][1] == case2.code[metric][1]
        assert merged.code[metric][0] > max(
            case1.code[metric][0], case2.code[metric][0]
        )

    assert case1.coverpoints == {"cp_op": (2, 4), "cp_hi": (1, 2)}
    assert case2.coverpoints == {"cp_op": (2, 4), "cp_hi": (1, 2)}
    assert merged.coverpoints == {"cp_op": (4, 4), "cp_hi": (2, 2)}
    assert merged.coverpoints == combined.coverpoints
    assert merged.crosses == {"x_op_hi": (4, 8)}
    assert merged.crosses == combined.crosses

    assert merged.tests == ("test",)
    assert merged.test_count == 1
    assert combined.test_count == 3
    assert set(combined.tests) == {"case1", "case1_repeat", "case2"}


@pytest.mark.parametrize("backend", BACKENDS)
@pytest.mark.parametrize(
    "single,merged_same",
    (
        ("full_case1", "full_merged_same"),
        ("code_case1", "code_merged_same"),
        ("func_case1", "func_merged_same"),
    ),
)
def test_repeated_same_case_is_idempotent(
    xverif_fixture, tmp_path, backend, single, merged_same
):
    resources = xverif_fixture("xcov.coverage_matrix")
    baseline = snapshot(backend, _database(resources, single), tmp_path)
    merged = snapshot(backend, _database(resources, merged_same), tmp_path)

    assert merged.test_count == 1
    assert merged.tests == ("test",)
    assert merged.code == baseline.code
    assert merged.coverpoints == baseline.coverpoints
    assert merged.crosses == baseline.crosses


@pytest.mark.parametrize("backend", BACKENDS)
def test_code_only_family_has_no_functional_rows(
    xverif_fixture, tmp_path, backend
):
    resources = xverif_fixture("xcov.coverage_matrix")
    case1 = snapshot(backend, _database(resources, "code_case1"), tmp_path)
    case2 = snapshot(backend, _database(resources, "code_case2"), tmp_path)
    merged = snapshot(backend, _database(resources, "code_merged"), tmp_path)
    combined = snapshot(backend, _database(resources, "code_combined"), tmp_path)

    assert set(case1.code) == set(CODE_METRICS)
    assert case1.coverpoints == {} and case1.crosses == {}
    assert merged.coverpoints == {} and merged.crosses == {}
    for metric in UNION_METRICS:
        assert merged.code[metric] == combined.code[metric]
        assert merged.code[metric][0] > max(
            case1.code[metric][0], case2.code[metric][0]
        )
    assert merged.test_count == 1
    assert combined.test_count == 2
    assert set(combined.tests) == {"case1", "case2"}


@pytest.mark.parametrize("backend", BACKENDS)
def test_functional_only_family_has_no_code_rows(
    xverif_fixture, tmp_path, backend
):
    resources = xverif_fixture("xcov.coverage_matrix")
    case1 = snapshot(backend, _database(resources, "func_case1"), tmp_path)
    case2 = snapshot(backend, _database(resources, "func_case2"), tmp_path)
    merged = snapshot(backend, _database(resources, "func_merged"), tmp_path)
    combined = snapshot(backend, _database(resources, "func_combined"), tmp_path)

    assert case1.code == {}
    assert merged.code == {}
    assert case1.top_scopes == ()
    assert merged.top_scopes == ()
    assert case1.coverpoints == {"cp_op": (2, 4), "cp_hi": (1, 2)}
    assert case2.coverpoints == {"cp_op": (2, 4), "cp_hi": (1, 2)}
    assert merged.coverpoints == {"cp_op": (4, 4), "cp_hi": (2, 2)}
    assert merged.coverpoints == combined.coverpoints
    assert merged.crosses == {"x_op_hi": (4, 8)}
    assert merged.test_count == 1
    assert combined.test_count == 2


@pytest.mark.parametrize("backend", BACKENDS)
def test_mixed_merge_combines_code_and_functional(
    xverif_fixture, tmp_path, backend
):
    resources = xverif_fixture("xcov.coverage_matrix")
    code_only = snapshot(backend, _database(resources, "code_case1"), tmp_path)
    func_only = snapshot(backend, _database(resources, "func_case2"), tmp_path)
    mixed = snapshot(backend, _database(resources, "mixed_merged"), tmp_path)

    assert mixed.code == code_only.code
    assert mixed.coverpoints == func_only.coverpoints
    assert mixed.crosses == func_only.crosses
    assert mixed.top_scopes == ("top",)
    assert mixed.tests == ("test",)


@pytest.mark.parametrize("backend", BACKENDS)
@pytest.mark.parametrize(
    "merged_name,combined_name",
    (
        ("full_merged", "full_combined"),
        ("code_merged", "code_combined"),
        ("func_merged", "func_combined"),
    ),
)
def test_external_and_internal_merge_agree(
    xverif_fixture, tmp_path, backend, merged_name, combined_name
):
    resources = xverif_fixture("xcov.coverage_matrix")
    merged = snapshot(backend, _database(resources, merged_name), tmp_path)
    combined = snapshot(backend, _database(resources, combined_name), tmp_path)

    assert merged.code == combined.code
    assert merged.coverpoints == combined.coverpoints
    assert merged.crosses == combined.crosses
    assert merged.test_count == 1
    assert combined.test_count > 1


@pytest.mark.parametrize("vdb_name", ALL_VDBS)
def test_backends_agree_on_matrix(xverif_fixture, tmp_path, vdb_name):
    resources = xverif_fixture("xcov.coverage_matrix")
    vdb = _database(resources, vdb_name)
    ucapi = snapshot("ucapi", vdb, tmp_path)
    urg = snapshot("urg", vdb, tmp_path)

    assert ucapi.test_count == urg.test_count
    assert ucapi.top_scopes == urg.top_scopes
    assert ucapi.tests == urg.tests
    assert ucapi.code == urg.code
    assert ucapi.coverpoints == urg.coverpoints
    assert ucapi.crosses == urg.crosses

import json
import os
import sys
from pathlib import Path

from testinfra.xverif_test.fixtures import (
    FixtureOutput,
    FixtureRegistry,
    FixtureSpec,
    FixtureStore,
    _compatibility_identity,
)
from testinfra.xverif_test.interpreters import resolve_interpreter_argv


ROOT = Path(__file__).resolve().parents[2]


def make_store(root: Path) -> tuple[FixtureStore, FixtureSpec]:
    source = root / "fixture"
    source.mkdir()
    (source / "input.sv").write_text("module top; endmodule\n", encoding="utf-8")
    spec = FixtureSpec(
        id="demo.fixture",
        source_dir="fixture",
        inputs=("*.sv",),
        extra_inputs=(),
        builder={
            "argv": [
                "python3",
                "-c",
                (
                    "import pathlib; "
                    "p=pathlib.Path(r'{resources}/out.txt'); "
                    "p.parent.mkdir(parents=True, exist_ok=True); "
                    "p.write_text('ok')"
                ),
            ]
        },
        outputs=(FixtureOutput("text", "out.txt", "file", 1),),
        tool_env=(),
        build_capabilities=(),
    )
    return FixtureStore(root, FixtureRegistry("xverif-fixture-registry.v1", (spec,))), spec


def test_fingerprint_uses_content_not_mtime(tmp_path: Path) -> None:
    store, spec = make_store(tmp_path)
    first, _ = store.fingerprint(spec)
    input_path = tmp_path / "fixture/input.sv"
    os.utime(input_path, None)
    second, _ = store.fingerprint(spec)
    assert second == first
    input_path.write_text("module changed; endmodule\n", encoding="utf-8")
    third, _ = store.fingerprint(spec)
    assert third != first


def test_prepare_publishes_and_reuses_fixture(tmp_path: Path) -> None:
    store, spec = make_store(tmp_path)
    first = store.prepare(spec.id)
    assert (first / "out.txt").read_text(encoding="utf-8") == "ok"
    second = store.prepare(spec.id)
    assert second == first
    assert store.resolve(spec.id) == first


def make_interpreter_store(root: Path) -> tuple[FixtureStore, FixtureSpec]:
    source = root / "fixture"
    source.mkdir()
    (source / "input.sv").write_text("module top; endmodule\n", encoding="utf-8")
    record = (
        "import pathlib, sys; "
        "pathlib.Path(r'{resources}' + '/' + sys.argv[1]).write_text(sys.executable)"
    )
    spec = FixtureSpec(
        id="demo.interpreter",
        source_dir="fixture",
        inputs=("*.sv",),
        extra_inputs=(),
        builder={"argv": ["python3", "-c", record, "builder.txt"]},
        outputs=(FixtureOutput("record", "builder.txt", "file", 1),),
        tool_env=(),
        build_capabilities=(),
        probes=({"argv": ["python3", "-c", record, "probe.txt"]},),
    )
    return FixtureStore(root, FixtureRegistry("xverif-fixture-registry.v1", (spec,))), spec


def test_builder_and_probe_bind_the_python3_marker_to_the_running_suite(
    tmp_path: Path,
) -> None:
    """A `python3` marker must not be resolved through PATH.

    PATH can hold a system Python unrelated to the suite, which made the fixture
    semantic probes die with `SyntaxError: future feature annotations is not defined`.
    The builder and the probe must both run under the interpreter that owns the suite.
    """
    store, spec = make_interpreter_store(tmp_path)
    resources = store.prepare(spec.id)
    assert (resources / "builder.txt").read_text(encoding="utf-8") == sys.executable
    assert (resources / "probe.txt").read_text(encoding="utf-8") == sys.executable


def test_registry_keeps_the_python3_marker_and_execution_binds_it() -> None:
    registry = FixtureRegistry.load(
        ROOT / "testinfra/fixtures.v1.yaml",
        ROOT / "testinfra/schemas/fixtures.v1.schema.json",
    )
    spec = registry.by_id("xdebug.stream_differential_tool")
    assert spec.builder["argv"][0] == "make"
    assert spec.probes[0]["argv"][0] == "python3"
    assert resolve_interpreter_argv(spec.probes[0]["argv"])[0] == sys.executable


def test_concurrent_prepare_uses_one_atomic_claim(tmp_path: Path, monkeypatch) -> None:
    from concurrent.futures import ThreadPoolExecutor
    import threading

    store, spec = make_store(tmp_path)
    original = store._run_builder
    entered = threading.Event()
    release = threading.Event()
    guard = threading.Lock()
    calls = 0

    def blocking_builder(builder_spec, staging) -> None:
        nonlocal calls
        with guard:
            calls += 1
        entered.set()
        assert release.wait(timeout=5)
        original(builder_spec, staging)

    monkeypatch.setattr(store, "_run_builder", blocking_builder)
    with ThreadPoolExecutor(max_workers=2) as pool:
        first = pool.submit(store.prepare, spec.id)
        assert entered.wait(timeout=5)
        second = pool.submit(store.prepare, spec.id)
        release.set()
        first_path = first.result(timeout=5)
        second_path = second.result(timeout=5)

    assert calls == 1
    assert first_path == second_path


def test_prepare_reports_cache_and_rebuild_phases(tmp_path: Path) -> None:
    store, spec = make_store(tmp_path)
    rebuild_phases: list[str] = []
    store.prepare(spec.id, progress=rebuild_phases.append)
    assert rebuild_phases == [
        "fingerprint", "claim", "builder", "output_validation", "publish"
    ]

    cache_phases: list[str] = []
    store.prepare(spec.id, progress=cache_phases.append)
    assert cache_phases == ["fingerprint", "cache_validation"]


def test_prepare_cleans_staging_when_builder_is_interrupted(tmp_path: Path, monkeypatch) -> None:
    store, spec = make_store(tmp_path)

    def interrupt(_spec, _staging) -> None:
        raise KeyboardInterrupt

    monkeypatch.setattr(store, "_run_builder", interrupt)
    try:
        store.prepare(spec.id)
    except KeyboardInterrupt:
        pass
    else:
        raise AssertionError("expected KeyboardInterrupt")

    staging_root = store.root / spec.id / ".staging"
    assert list(staging_root.iterdir()) == []


def test_rebuild_atomically_switches_to_new_immutable_generation(tmp_path: Path) -> None:
    store, spec = make_store(tmp_path)
    first = store.prepare(spec.id)
    second = store.prepare(spec.id, rebuild=True)
    assert second != first
    assert (first / "out.txt").read_text(encoding="utf-8") == "ok"
    assert store.resolve(spec.id) == second


def test_tool_identity_uses_compatible_major_minor() -> None:
    assert _compatibility_identity("tools/verdi/V-2023.12-SP2") == "V-2023.12"
    assert _compatibility_identity("") == "unset"


def test_fingerprint_uses_effective_default_environment(tmp_path: Path, monkeypatch) -> None:
    store, spec = make_store(tmp_path)
    spec = FixtureSpec(**{**spec.__dict__, "builder": {
        **spec.builder, "default_env": {"VIP_ROOT": "{home}/vip"},
    }})
    first, _ = store.fingerprint(spec)
    monkeypatch.setenv("VIP_ROOT", "other-vip")
    second, _ = store.fingerprint(spec)
    assert second != first


def test_large_summary_fixture_fingerprints_generator_recipe_probe_and_tools() -> None:
    registry = FixtureRegistry.load(
        ROOT / "testinfra/fixtures.v1.yaml",
        ROOT / "testinfra/schemas/fixtures.v1.schema.json",
    )
    spec = registry.by_id("xcov.large_summary")
    store = FixtureStore(ROOT, registry)

    assert spec.inputs == (
        "Makefile", "generate_large_fixture.py", "probe_large_fixture.py",
    )
    assert spec.tool_env == ("VCS_HOME", "VERDI_HOME")
    assert spec.builder["argv"] == ["make", "fixture", "RUN_DIR={resources}"]
    assert spec.builder["timeout_sec"] == 3600
    assert spec.probes[0]["argv"] == [
        "python3", "{source}/probe_large_fixture.py",
        "--resources", "{resources}",
    ]
    source_names = {
        path.name for path in store._source_files(spec)  # private contract audit
    }
    assert source_names == {
        "Makefile", "generate_large_fixture.py", "probe_large_fixture.py",
    }
    fingerprint, tool_identity = store.fingerprint(spec)
    assert len(fingerprint) == 64
    assert set(tool_identity) == {"VCS_HOME", "VERDI_HOME"}


def test_xcov_edge_fixtures_share_rtl_but_publish_independent_vdbs() -> None:
    registry = FixtureRegistry.load(
        ROOT / "testinfra/fixtures.v1.yaml",
        ROOT / "testinfra/schemas/fixtures.v1.schema.json",
    )
    edge = registry.by_id("xcov.modinfo_edge_layouts")
    zero = registry.by_id("xcov.zero_coverable")

    assert edge.source_dir == zero.source_dir == "xcov/fixtures/edge_cases"
    assert edge.inputs == zero.inputs == ("Makefile", "design.sv")
    assert edge.builder["argv"][-1] == "VARIANT=edge"
    assert zero.builder["argv"][-1] == "VARIANT=zero"
    assert edge.outputs[0].path == "edge_cases.vdb"
    assert zero.outputs[0].path == "zero_coverable.vdb"
    assert edge.tool_env == zero.tool_env == ("VCS_HOME", "VERDI_HOME")


def test_apb_xamba_fixture_uses_checked_in_filelist_contract() -> None:
    registry = FixtureRegistry.load(
        ROOT / "testinfra/fixtures.v1.yaml",
        ROOT / "testinfra/schemas/fixtures.v1.schema.json",
    )
    spec = registry.by_id("xdebug.apb_xamba_vip")

    assert spec.source_dir == "xdebug/testdata/waveform/apb_xamba_vip_real"
    assert spec.builder["argv"] == [
        "make", "run", "OUTPUT_ROOT={resources}/out",
    ]
    assert spec.builder["default_env"] == {
        "XAMBA_UVM_VIP_ROOT": "{home}/work/xamba_uvm_vip",
        "XAMBA_UVM_VIP_REVISION":
            "5fcd0c28da22bd10939f152b18e0a927c1d54834",
    }
    makefile = (ROOT / spec.source_dir / "Makefile").read_text(encoding="utf-8")
    assert "FILELIST := filelists/xamba_apb5_vip.f" in makefile
    assert "TEST := xdebug_apb_xamba_fixture_test" in makefile
    assert "EXTRA_SOURCES := $(FIXTURE_PACKAGE) $(FIXTURE_TOP)" in makefile
    assert "! grep -q '/tb_clean/'" in makefile
    assert "xam_apb_compile_top" not in makefile
    assert "apb_vip_real" not in makefile


def test_axi_xamba_fixture_uses_checked_in_filelist_contract() -> None:
    registry = FixtureRegistry.load(
        ROOT / "testinfra/fixtures.v1.yaml",
        ROOT / "testinfra/schemas/fixtures.v1.schema.json",
    )
    spec = registry.by_id("xdebug.axi_xamba_vip")

    assert spec.source_dir == "xdebug/testdata/waveform/axi_xamba_vip_real"
    assert spec.builder["argv"] == [
        "make", "run", "OUTPUT_ROOT={resources}/out",
    ]
    assert spec.builder["default_env"] == {
        "XAMBA_UVM_VIP_ROOT": "{home}/work/xamba_uvm_vip",
        "XAMBA_UVM_VIP_REVISION":
            "5fcd0c28da22bd10939f152b18e0a927c1d54834",
    }
    makefile = (ROOT / spec.source_dir / "Makefile").read_text(encoding="utf-8")
    assert "FILELIST := filelists/xamba_axi4_vip.f" in makefile
    assert "TEST := xdebug_axi_xamba_fixture_test" in makefile
    assert "EXTRA_SOURCES := $(FIXTURE_PACKAGE) $(FIXTURE_TOP)" in makefile
    assert "! grep -q '/tb_clean/'" in makefile
    assert "xam_axi_compile_top" not in makefile
    assert "axi_vip_real" not in makefile


def test_design_hierarchy_fixture_preserves_validated_npi_experiment_recipe() -> None:
    registry = FixtureRegistry.load(
        ROOT / "testinfra/fixtures.v1.yaml",
        ROOT / "testinfra/schemas/fixtures.v1.schema.json",
    )
    spec = registry.by_id("xdebug.design_hierarchy")
    assert spec.source_dir == "xdebug/testdata/design/hierarchy_types"
    assert spec.inputs == ("hierarchy_types_fixture.sv",)
    assert spec.builder["argv"] == [
        "vcs",
        "-full64",
        "-sverilog",
        "-timescale=1ns/1ps",
        "-debug_access+all",
        "-kdb",
        "-lca",
        "{source}/hierarchy_types_fixture.sv",
        "-top",
        "hierarchy_types_top",
        "-o",
        "{resources}/simv",
    ]
    assert spec.outputs == (
        FixtureOutput("daidir", "simv.daidir", "dir", 1),
    )
    assert spec.tool_env == ("VERDI_HOME",)


def test_vip_waveform_fixtures_are_self_authored() -> None:
    """APB/AHB fixtures must describe their own testbench.

    They may reference the vendor installation only through environment
    variables at compile time; no installation content may be copied, expanded
    or materialised inside the repository.
    """

    root = ROOT
    forbidden_text = ("dw_vip_setup", "examples/sverilog", "amba_svt/")
    for source_dir in (
        "xdebug/testdata/waveform/apb_vip_real",
        "xdebug/testdata/waveform/ahb_vip_real",
    ):
        directory = root / source_dir
        assert not list(directory.rglob("*.svp")), source_dir
        for name in ("Makefile", "README.md", "manifest.json"):
            path = directory / name
            if not path.is_file():
                continue
            text = path.read_text(encoding="utf-8")
            for token in forbidden_text:
                assert token not in text, f"{source_dir}/{name} contains {token}"
        manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
        assert "environment_reference" not in manifest, source_dir
        assert "setup_reference" not in manifest, source_dir


def test_affected_fixture_ids_covers_every_source_and_registry_file() -> None:
    registry = FixtureRegistry.load(
        ROOT / "testinfra/fixtures.v1.yaml",
        ROOT / "testinfra/schemas/fixtures.v1.schema.json",
    )
    store = FixtureStore(ROOT, registry)
    all_ids = tuple(spec.id for spec in registry.fixtures)
    assert store.affected_fixture_ids(["testinfra/fixtures.v1.yaml"]) == all_ids
    assert store.affected_fixture_ids(["testinfra/xverif_test/interpreters.py"]) == all_ids

    missed: list[tuple[str, str]] = []
    for spec in registry.fixtures:
        for path in store._source_files(spec):
            rel = path.relative_to(ROOT).as_posix()
            if spec.id not in store.affected_fixture_ids([rel]):
                missed.append((spec.id, rel))
    assert missed == []


def test_prepare_reclaims_dead_pid_claim_and_wraps_builder_timeout(tmp_path: Path) -> None:
    import pytest
    from testinfra.xverif_test.fixtures import FixtureError

    store, spec = make_store(tmp_path)
    claim = store.root / spec.id / ".prepare.claim"
    claim.mkdir(parents=True)
    (claim / "owner.json").write_text(
        json.dumps({"pid": 99999999, "token": "dead-owner"}),
        encoding="utf-8",
    )
    resources = store.prepare(spec.id)
    assert (resources / "out.txt").read_text(encoding="utf-8") == "ok"

    slow_spec = FixtureSpec(
        id="demo.timeout",
        source_dir="fixture",
        inputs=("*.sv",),
        extra_inputs=(),
        builder={
            "argv": ["python3", "-c", "import time; time.sleep(30)"],
            "timeout_sec": 1,
        },
        outputs=(FixtureOutput("text", "out.txt", "file", 1),),
        tool_env=(),
        build_capabilities=(),
    )
    slow_store = FixtureStore(
        tmp_path, FixtureRegistry("xverif-fixture-registry.v1", (slow_spec,))
    )
    with pytest.raises(FixtureError, match="timed out"):
        slow_store.prepare(slow_spec.id)

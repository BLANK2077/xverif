#!/usr/bin/env python3
"""Collect Python and C++ code coverage for the xverif repository.

The script owns the complete lifecycle: prerequisite checks, C++ coverage
build, pytest execution, coverage combining/reporting, baseline update and
restoring the ordinary build.  It never prepares fixtures, switches gates or
falls back to another backend.
"""

from __future__ import annotations

import argparse
import fcntl
import json
import os
import shutil
import signal
import subprocess
import sys
import threading
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import coverage_report as report_lib  # noqa: E402


EXIT_OK = 0
EXIT_TESTS_FAILED = 1
EXIT_ENV_ERROR = 2
EXIT_LOCKED = 3
EXIT_BUILD_FAILED = 4
EXIT_REPORT_FAILED = 5
EXIT_RESTORE_FAILED = 6

ALL_COMPONENTS = ("python", "xdebug-cpp", "xcov-cpp")
PROFILE_GATE = {"fast": "fast", "full": "nightly"}
PROFILE_COMPONENTS = {
    "fast": ("python", "xdebug-cpp"),
    "full": ("python", "xdebug-cpp", "xcov-cpp"),
}

SITE_CUSTOMIZE = """\
import os

if os.environ.get("COVERAGE_PROCESS_START"):
    try:
        import coverage
    except Exception:
        pass
    else:
        coverage.process_startup()
"""

class CoverageError(RuntimeError):
    def __init__(self, code: int, message: str):
        super().__init__(message)
        self.code = code


def _utc_timestamp() -> str:
    return datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("fast", "full"), default="fast")
    parser.add_argument("--output", type=Path)
    parser.add_argument(
        "--components",
        help="comma separated: python,xdebug-cpp,xcov-cpp (default depends on profile)",
    )
    parser.add_argument("--no-cpp", action="store_true")
    parser.add_argument("--no-restore-build", action="store_true")
    parser.add_argument("--pytest-arg", action="append", default=[])
    parser.add_argument("--build-timeout", type=int, default=1800)
    parser.add_argument("--test-timeout", type=int, default=14400)
    parser.add_argument("--write-baseline", action="store_true")
    parser.add_argument("--fail-fast", action="store_true")
    return parser.parse_args(argv)


def _default_output() -> Path:
    return REPO / "tmp" / "code-coverage" / _utc_timestamp()


def resolve_components(args: argparse.Namespace) -> tuple[str, ...]:
    if args.components:
        requested = [item.strip() for item in args.components.split(",") if item.strip()]
        unknown = sorted(set(requested) - set(ALL_COMPONENTS))
        if unknown:
            raise CoverageError(
                EXIT_ENV_ERROR, f"unknown components: {', '.join(unknown)}"
            )
        components = tuple(dict.fromkeys(requested))
    else:
        components = PROFILE_COMPONENTS[args.profile]
    if args.no_cpp:
        components = tuple(item for item in components if item == "python")
    if not components:
        raise CoverageError(EXIT_ENV_ERROR, "no coverage components selected")
    return components


def _module_available(module: str) -> bool:
    result = subprocess.run(
        [sys.executable, "-m", module, "--version"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    return result.returncode == 0


def check_environment(components: tuple[str, ...]) -> None:
    problems: list[str] = []
    for module in ("coverage", "pytest"):
        if not _module_available(module):
            problems.append(f"Python module {module!r} is unavailable in {sys.executable}")
    if "xdebug-cpp" in components or "xcov-cpp" in components:
        for tool in ("make", "g++", "gcov"):
            if shutil.which(tool) is None:
                problems.append(f"required executable {tool!r} is not on PATH")
        if not _module_available("gcovr"):
            problems.append("gcovr is unavailable; install it into the repository environment")
    if "xdebug-cpp" in components and not os.environ.get("VERDI_HOME"):
        problems.append("VERDI_HOME must be set for the xdebug C++ build")
    if os.environ.get("XVERIF_TEST_EXECUTION_ENV") != "host":
        problems.append(
            "XVERIF_TEST_EXECUTION_ENV=host is required; fast and full coverage "
            "run on a licensed host, not inside the default sandbox"
        )
    if problems:
        raise CoverageError(EXIT_ENV_ERROR, "; ".join(problems))


def acquire_lock():
    lock_dir = REPO / "tmp" / "code-coverage"
    lock_dir.mkdir(parents=True, exist_ok=True)
    handle = (lock_dir / ".lock").open("a+", encoding="utf-8")
    try:
        fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError as exc:
        handle.close()
        raise CoverageError(
            EXIT_LOCKED, "another code coverage run already holds tmp/code-coverage/.lock"
        ) from exc
    return handle


def prepare_output(output: Path) -> None:
    if output.exists():
        raise CoverageError(EXIT_ENV_ERROR, f"output directory already exists: {output}")
    (output / "python").mkdir(parents=True)
    (output / "cpp").mkdir(parents=True)


def clean_stale_data() -> None:
    # Only remove coverage data files; ".coverage*" would also match the
    # checked-in .coveragerc configuration.
    for pattern in (".coverage", ".coverage.*"):
        for path in REPO.glob(pattern):
            if path.is_file() or path.is_symlink():
                path.unlink()


def run_logged(
    cmd: list[str],
    *,
    cwd: Path,
    env: dict[str, str],
    log_path: Path,
    timeout: int,
    label: str,
) -> int:
    printable = " ".join(str(part) for part in cmd)
    header = f"\n===== {label}\n$ {printable}\n"
    print(header, end="", flush=True)
    with log_path.open("a", encoding="utf-8") as log:
        log.write(header)
        log.flush()
        try:
            proc = subprocess.Popen(
                [str(part) for part in cmd],
                cwd=str(cwd),
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
                start_new_session=True,
            )
        except FileNotFoundError as exc:
            raise CoverageError(
                EXIT_ENV_ERROR, f"{label}: command not found: {cmd[0]}"
            ) from exc

        def reader() -> None:
            assert proc.stdout is not None
            for line in proc.stdout:
                print(line, end="", flush=True)
                log.write(line)
                log.flush()

        thread = threading.Thread(target=reader, daemon=True)
        thread.start()
        timed_out = False
        try:
            rc = proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            timed_out = True
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            rc = proc.wait()
        thread.join(timeout=5)
        if timed_out:
            raise CoverageError(
                EXIT_ENV_ERROR, f"{label}: timed out after {timeout}s"
            )
        return rc


def build_cpp(
    components: tuple[str, ...],
    built: list[str],
    log_path: Path,
    timeout: int,
) -> None:
    env = os.environ.copy()
    env["COVERAGE"] = "1"
    env["XVERIF_HOME"] = str(REPO)
    env["XVERIF_TEST_TMPDIR"] = str(REPO / "tmp")

    if "xdebug-cpp" in components:
        run_logged(
            ["make", "-C", "xdebug", "clean"],
            cwd=REPO,
            env=env,
            log_path=log_path,
            timeout=timeout,
            label="build xdebug clean",
        )
        rc = run_logged(
            ["make", "-C", "xdebug", "COVERAGE=1", "all", "cpp-unit-binaries"],
            cwd=REPO,
            env=env,
            log_path=log_path,
            timeout=timeout,
            label="build xdebug coverage",
        )
        if rc != 0:
            raise CoverageError(EXIT_BUILD_FAILED, f"xdebug coverage build failed (rc={rc})")
        built.append("xdebug")

    if "xcov-cpp" in components:
        run_logged(
            ["make", "-C", "xcov", "clean"],
            cwd=REPO,
            env=env,
            log_path=log_path,
            timeout=timeout,
            label="build xcov clean",
        )
        rc = run_logged(
            ["make", "-C", "xcov", "COVERAGE=1", "all"],
            cwd=REPO,
            env=env,
            log_path=log_path,
            timeout=timeout,
            label="build xcov coverage",
        )
        if rc != 0:
            raise CoverageError(EXIT_BUILD_FAILED, f"xcov coverage build failed (rc={rc})")
        built.append("xcov")

    for name in built:
        root = REPO / name / "build"
        if not root.exists() or not list(root.rglob("*.gcno")):
            raise CoverageError(
                EXIT_BUILD_FAILED,
                f"{name}: coverage build produced no .gcno files under {root}",
            )


def write_runtime_config(output: Path) -> Path:
    """Materialize a coverage config with absolute source paths.

    Subprocesses run with different working directories; relative ``source``
    entries would otherwise resolve against the child cwd and silently omit
    files such as ``xentry/src/xentry/cli.py``.
    """

    import configparser

    parser = configparser.ConfigParser()
    parser.read(REPO / ".coveragerc", encoding="utf-8")
    absolute_source = []
    for line in parser.get("run", "source").splitlines():
        value = line.strip()
        if value:
            absolute_source.append(str((REPO / value).resolve()))
    parser.set("run", "source", "\n".join(absolute_source))
    path = output / "coverage.rc"
    with path.open("w", encoding="utf-8") as handle:
        parser.write(handle)
    return path


def write_boot_sitecustomize(output: Path) -> Path:
    boot = output / "boot"
    boot.mkdir()
    (boot / "sitecustomize.py").write_text(SITE_CUSTOMIZE, encoding="utf-8")
    return boot


def run_tests(
    components: tuple[str, ...],
    gate: str,
    output: Path,
    log_path: Path,
    pytest_args: list[str],
    timeout: int,
) -> int:
    env = os.environ.copy()
    env["XVERIF_HOME"] = str(REPO)
    env["XVERIF_TEST_TMPDIR"] = str(REPO / "tmp")
    env["XVERIF_TEST_EXECUTION_ENV"] = "host"
    if "xdebug-cpp" in components or "xcov-cpp" in components:
        env["COVERAGE"] = "1"

    if "python" in components:
        rc_path = output / "coverage.rc"
        boot = write_boot_sitecustomize(output)
        existing_pythonpath = env.get("PYTHONPATH", "")
        env["PYTHONPATH"] = (
            str(boot) + (os.pathsep + existing_pythonpath if existing_pythonpath else "")
        )
        env["COVERAGE_PROCESS_START"] = str(rc_path)
        env["COVERAGE_FILE"] = str(output / "python" / ".coverage")
        cmd = [
            sys.executable,
            "-m",
            "coverage",
            "run",
            f"--rcfile={rc_path}",
            f"--data-file={output / 'python' / '.coverage'}",
            "-m",
            "pytest",
            "--xverif-gate",
            gate,
            *pytest_args,
        ]
    else:
        cmd = [sys.executable, "-m", "pytest", "--xverif-gate", gate, *pytest_args]

    return run_logged(
        cmd,
        cwd=REPO,
        env=env,
        log_path=log_path,
        timeout=timeout,
        label=f"pytest {gate}",
    )


def collect_python(output: Path, log_path: Path, timeout: int) -> None:
    data_file = output / "python" / ".coverage"
    rc_path = output / "coverage.rc"
    parallel = list((output / "python").glob(".coverage.*"))
    if not data_file.exists() and not parallel:
        raise CoverageError(EXIT_REPORT_FAILED, "pytest produced no Python coverage data")

    common = [sys.executable, "-m", "coverage"]
    rc_option = f"--rcfile={rc_path}"
    rc = run_logged(
        [
            *common,
            "combine",
            rc_option,
            f"--data-file={data_file}",
        ],
        cwd=REPO,
        env=os.environ.copy(),
        log_path=log_path,
        timeout=timeout,
        label="coverage combine",
    )
    if rc != 0:
        raise CoverageError(EXIT_REPORT_FAILED, f"coverage combine failed (rc={rc})")
    if not data_file.exists():
        raise CoverageError(EXIT_REPORT_FAILED, "coverage combine produced no data file")

    for label, extra in (
        ("coverage html", ["html", "-d", str(output / "python" / "html")]),
        ("coverage xml", ["xml", "-o", str(output / "python" / "coverage.xml")]),
        ("coverage json", ["json", "-o", str(output / "python" / "coverage.json")]),
    ):
        rc = run_logged(
            [
                *common,
                *extra,
                rc_option,
                f"--data-file={data_file}",
            ],
            cwd=REPO,
            env=os.environ.copy(),
            log_path=log_path,
            timeout=timeout,
            label=label,
        )
        if rc != 0:
            raise CoverageError(EXIT_REPORT_FAILED, f"{label} failed (rc={rc})")


def collect_cpp(
    components: tuple[str, ...], output: Path, log_path: Path, timeout: int
) -> dict[str, Path]:
    results: dict[str, Path] = {}
    for component, tool in (("xdebug-cpp", "xdebug"), ("xcov-cpp", "xcov")):
        if component not in components:
            continue
        build_root = REPO / tool
        json_path = output / "cpp" / f"{tool}.json"
        xml_path = output / "cpp" / f"{tool}.xml"
        html_dir = output / "cpp" / tool
        rc = run_logged(
            [
                sys.executable,
                "-m",
                "gcovr",
                "--root",
                ".",
                "--filter",
                "src/",
                "--gcov-ignore-parse-errors",
                "--json",
                str(json_path),
                "--xml",
                str(xml_path),
                "--html-details",
                str(html_dir),
            ],
            cwd=build_root,
            env=os.environ.copy(),
            log_path=log_path,
            timeout=timeout,
            label=f"gcovr {tool}",
        )
        if rc != 0:
            raise CoverageError(
                EXIT_REPORT_FAILED, f"gcovr {tool} failed (rc={rc})"
            )
        results[component] = json_path
    return results


def make_summary(
    *,
    profile: str,
    gate: str,
    components: tuple[str, ...],
    output: Path,
    test_rc: int,
) -> dict[str, Any]:
    collected: dict[str, report_lib.Component] = {}
    hotspots: list[dict[str, Any]] = []

    if "python" in components:
        coverage_json = report_lib.load_json(output / "python" / "coverage.json")
        collected["python"] = report_lib.python_component(coverage_json)
        hotspots.extend(report_lib.python_hotspots(coverage_json))

    for component, tool in (("xdebug-cpp", "xdebug"), ("xcov-cpp", "xcov")):
        if component not in components:
            continue
        cpp_json = report_lib.load_json(output / "cpp" / f"{tool}.json")
        collected[component] = report_lib.cpp_component(cpp_json)
        hotspots.extend(report_lib.cpp_hotspots(component, cpp_json))

    status = "ok" if test_rc == 0 else "tests_failed"
    return report_lib.build_summary(
        profile=profile,
        gate=gate,
        generated_at=datetime.now(timezone.utc).isoformat(),
        components=collected,
        status=status,
        hotspots=hotspots,
    )


def write_summary_files(output: Path, summary: dict[str, Any]) -> None:
    (output / "summary.json").write_text(
        json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    (output / "summary.md").write_text(
        report_lib.render_markdown(summary) + "\n", encoding="utf-8"
    )


def update_latest(output: Path) -> Path:
    latest_dir = REPO / "tmp" / "code-coverage"
    latest_dir.mkdir(parents=True, exist_ok=True)
    latest = latest_dir / "latest.json"
    temporary = latest.with_name(latest.name + ".tmp")
    temporary.write_text(
        (output / "summary.json").read_text(encoding="utf-8"), encoding="utf-8"
    )
    temporary.replace(latest)
    return latest


def write_baseline(profile: str, summary: dict[str, Any]) -> Path:
    if summary.get("status") != "ok":
        raise CoverageError(
            EXIT_REPORT_FAILED, "refusing to write baseline because tests failed"
        )
    for name in report_lib.PROFILE_REQUIRED_COMPONENTS[profile]:
        component = summary.get("components", {}).get(name)
        if not component or component.get("line", {}).get("percent") is None:
            raise CoverageError(
                EXIT_REPORT_FAILED,
                f"refusing to write baseline: missing required component {name!r}",
            )
    path = HERE / "baseline.json"
    existing = report_lib.load_json(path) if path.exists() else None
    merged = report_lib.merge_baseline(existing, profile=profile, summary=summary)
    path.write_text(
        json.dumps(merged, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    return path


def restore_builds(built: list[str], log_path: Path, timeout: int) -> bool:
    env = os.environ.copy()
    env.pop("COVERAGE", None)
    env["XVERIF_HOME"] = str(REPO)
    env["XVERIF_TEST_TMPDIR"] = str(REPO / "tmp")
    for name in built:
        rc = run_logged(
            ["make", "-C", name, "clean"],
            cwd=REPO,
            env=env,
            log_path=log_path,
            timeout=timeout,
            label=f"restore {name} clean",
        )
        if rc != 0:
            return False
        rc = run_logged(
            ["make", "-C", name],
            cwd=REPO,
            env=env,
            log_path=log_path,
            timeout=timeout,
            label=f"restore {name} build",
        )
        if rc != 0:
            return False
    return True


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    lock = None
    try:
        components = resolve_components(args)
        check_environment(components)
        output = (args.output or _default_output()).resolve()
        lock = acquire_lock()
        prepare_output(output)
    except CoverageError as exc:
        if lock is not None:
            lock.close()
        print(f"coverage: {exc}", file=sys.stderr)
        return exc.code

    log_path = output / "run.log"
    built: list[str] = []
    exit_code = EXIT_OK
    test_rc = 0
    try:
        print(f"coverage: profile={args.profile} components={','.join(components)}")
        print(f"coverage: output={output}")
        clean_stale_data()
        if "xdebug-cpp" in components or "xcov-cpp" in components:
            build_cpp(components, built, log_path, args.build_timeout)
        if "python" in components:
            write_runtime_config(output)
        test_rc = run_tests(
            components,
            PROFILE_GATE[args.profile],
            output,
            log_path,
            args.pytest_arg,
            args.test_timeout,
        )
        if test_rc != 0 and args.fail_fast:
            print(f"coverage: tests failed with rc={test_rc} (--fail-fast)", file=sys.stderr)
            exit_code = EXIT_TESTS_FAILED
        else:
            if "python" in components:
                collect_python(output, log_path, args.build_timeout)
            collect_cpp(components, output, log_path, args.build_timeout)
            summary = make_summary(
                profile=args.profile,
                gate=PROFILE_GATE[args.profile],
                components=components,
                output=output,
                test_rc=test_rc,
            )
            write_summary_files(output, summary)
            if summary["status"] == "ok":
                latest = update_latest(output)
                print(f"coverage: latest={latest}")
            else:
                print(
                    "coverage: latest was not updated because tests failed",
                    file=sys.stderr,
                )
            if args.write_baseline:
                if test_rc == 0:
                    baseline = write_baseline(args.profile, summary)
                    print(f"coverage: baseline={baseline}")
                else:
                    print(
                        "coverage: tests failed; baseline was not updated",
                        file=sys.stderr,
                    )
            exit_code = EXIT_OK if test_rc == 0 else EXIT_TESTS_FAILED
    except CoverageError as exc:
        print(f"coverage: {exc}", file=sys.stderr)
        exit_code = exc.code
    finally:
        try:
            if built and not args.no_restore_build:
                print("coverage: restoring ordinary build", flush=True)
                try:
                    restored = restore_builds(built, log_path, args.build_timeout)
                except CoverageError as exc:
                    print(f"coverage: restore failed: {exc}", file=sys.stderr)
                    restored = False
                if not restored:
                    print(
                        "coverage: failed to restore the ordinary build; check run.log",
                        file=sys.stderr,
                    )
                    exit_code = EXIT_RESTORE_FAILED
        finally:
            lock.close()
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())

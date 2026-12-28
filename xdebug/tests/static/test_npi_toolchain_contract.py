from __future__ import annotations

import importlib.util
import json
import os
import re
import subprocess
import sys
from pathlib import Path


XDEBUG = Path(__file__).resolve().parents[2]
REPO_ROOT = XDEBUG.parent


def _toolchain_module():
    path = XDEBUG / "tools" / "check_npi_toolchain.py"
    spec = importlib.util.spec_from_file_location(
        "xdebug_check_npi_toolchain", path
    )
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_fixed_width_integer_headers_include_cstdint_directly() -> None:
    fixed_width_type = re.compile(
        r"\b(?:u?int(?:8|16|32|64)_t|std::u?int(?:8|16|32|64)_t)\b"
    )
    missing: list[str] = []
    for header in sorted((XDEBUG / "src").rglob("*.h")):
        text = header.read_text(encoding="utf-8")
        if fixed_width_type.search(text) and "#include <cstdint>" not in text:
            missing.append(str(header.relative_to(XDEBUG)))
    assert missing == []


def test_npi_toolchain_probe_reports_compiler_dual_abi() -> None:
    module = _toolchain_module()
    assert module.extract_dual_abi(
        "#define __GLIBCXX__ 20250101\n"
        "#define _GLIBCXX_USE_CXX11_ABI 1\n"
    ) == "1"
    assert module.extract_dual_abi("#define SOMETHING_ELSE 1\n") == "unknown"


def test_npi_toolchain_probe_classifies_l1_string_abi_link_failure() -> None:
    module = _toolchain_module()
    hint = module.abi_failure_hint(
        "undefined reference to `npi_fsdb_sig_value_at(void*, char const*, "
        "unsigned long long, std::string&, npiFsdbValType)'",
        "0",
    )
    assert hint is not None
    assert "libstdc++ dual ABI" in hint
    assert "_GLIBCXX_USE_CXX11_ABI=0" in hint
    assert module.abi_failure_hint("cannot find -lz", "1") is None


def test_internal_engine_runs_npi_toolchain_check_first() -> None:
    makefile = (XDEBUG / "Makefile").read_text(encoding="utf-8")
    assert "npi-toolchain-check:" in makefile
    assert re.search(
        r"^internal-engines:\s+npi-toolchain-check\s+"
        r"\$\(LIBEXEC\)/xdebug-engine$",
        makefile,
        re.MULTILINE,
    )
    assert "--cxxflags \"$(CXXFLAGS)\"" in makefile
    assert "--ldflags \"$(LDFLAGS)\"" in makefile


def test_engine_ldflags_emit_dt_runpath_instead_of_dt_rpath() -> None:
    makefile = (XDEBUG / "Makefile").read_text(encoding="utf-8")
    assert re.search(
        r"^LDFLAGS\s*=.*-Xlinker\s+--enable-new-dtags\s+-Xlinker\s+-rpath\s+-Xlinker\s+\$\(NPI_LIB\)",
        makefile,
        re.MULTILINE,
    ), "xdebug/Makefile LDFLAGS must emit DT_RUNPATH (--enable-new-dtags) so LD_LIBRARY_PATH can switch VERDI_HOME"


def test_ast_extractor_keeps_three_argument_decompile() -> None:
    source = (
        XDEBUG / "src" / "design" / "ast" / "ast_extractor.cpp"
    ).read_text(encoding="utf-8")
    calls = re.findall(r"decomp\.decompile\s*\(([^;]*)\)", source)
    assert calls, "expected npi_util_decompile_t::decompile call in ast_extractor.cpp"
    for arg_list in calls:
        parts = [part.strip() for part in arg_list.split(",") if part.strip()]
        assert len(parts) == 3, (
            f"npi_util_decompile_t::decompile must stay 3-arg for older Verdi headers, got: ({arg_list})"
        )


def _minimal_env(extra: dict[str, str]) -> dict[str, str]:
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    env.update(extra)
    return env


def _run_xdebug_configure_verdi_env(
    extra_env: dict[str, str],
) -> subprocess.CompletedProcess[str]:
    wrapper = REPO_ROOT / "tools" / "xdebug"
    dump_code = (
        "import json, os; print(json.dumps({"
        "'VERDI_HOME': os.environ.get('VERDI_HOME'),"
        "'NOVAS_HOME': os.environ.get('NOVAS_HOME'),"
        "'LD_LIBRARY_PATH': os.environ.get('LD_LIBRARY_PATH'),"
        "}))"
    )
    return subprocess.run(
        [
            "bash",
            "-c",
            'source "$1" && xdebug_configure_verdi_env && "$2" -c "$3"',
            "_",
            str(wrapper),
            sys.executable,
            dump_code,
        ],
        env=_minimal_env(extra_env),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )


def test_tools_xdebug_aligns_novas_home_and_prepends_qt5_ssl_paths(
    tmp_path: Path,
) -> None:
    verdi = tmp_path / "verdi-2024"
    npi_lib = verdi / "share" / "NPI" / "lib" / "LINUX64"
    qt5_lib = verdi / "platform" / "linux64" / "lib" / "Qt5" / "lib"
    qt5_ssl = qt5_lib / "depends" / "ssl"
    for directory in (npi_lib, qt5_lib, qt5_ssl):
        directory.mkdir(parents=True)

    proc = _run_xdebug_configure_verdi_env(
        {
            "VERDI_HOME": str(verdi),
            "NOVAS_HOME": str(tmp_path / "stale-verdi-2022"),
            "LD_LIBRARY_PATH": "/existing/lib/a:/existing/lib/b",
        }
    )
    assert proc.returncode == 0, proc.stderr
    assert proc.stderr == ""
    observed = json.loads(proc.stdout)
    assert observed["VERDI_HOME"] == str(verdi)
    assert observed["NOVAS_HOME"] == str(verdi)
    assert observed["LD_LIBRARY_PATH"].split(":") == [
        str(npi_lib),
        str(qt5_lib),
        str(qt5_ssl),
        "/existing/lib/a",
        "/existing/lib/b",
    ]


def test_tools_xdebug_skips_missing_qt5_dirs_and_supports_lowercase_linux64(
    tmp_path: Path,
) -> None:
    verdi = tmp_path / "verdi-2022"
    npi_lib = verdi / "share" / "NPI" / "lib" / "linux64"
    npi_lib.mkdir(parents=True)

    proc = _run_xdebug_configure_verdi_env({"VERDI_HOME": str(verdi)})
    assert proc.returncode == 0, proc.stderr
    assert proc.stderr == ""
    observed = json.loads(proc.stdout)
    assert observed["VERDI_HOME"] == str(verdi)
    assert observed["NOVAS_HOME"] == str(verdi)
    assert observed["LD_LIBRARY_PATH"] == str(npi_lib)


def test_tools_xdebug_requires_verdi_home_without_novas_home_fallback(
    tmp_path: Path,
) -> None:
    wrapper = REPO_ROOT / "tools" / "xdebug"
    verdi = tmp_path / "verdi-legacy-novas"
    (verdi / "share" / "NPI" / "lib" / "LINUX64").mkdir(parents=True)

    proc = subprocess.run(
        [str(wrapper), "-"],
        env=_minimal_env({"NOVAS_HOME": str(verdi)}),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    assert proc.returncode == 1
    assert proc.stdout == ""
    assert "VERDI_HOME environment variable is not set" in proc.stderr

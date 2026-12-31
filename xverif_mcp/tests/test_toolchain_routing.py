"""Unit tests for multi-version VCS/Verdi toolchain config, detection, routing, and env isolation."""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys

import pytest

from xverif_loop.env_config import (
    ENV_FINGERPRINT_ENV,
    ENV_KEYS_ENV,
    observed_environment_fingerprint,
)
from xverif_loop.toolchains import (
    CONFIG_ENV,
    DIST_DIR_ENV,
    SCHEMA_VERSION,
    ToolchainConfigError,
    ToolchainResolutionError,
    build_toolchain_env,
    detect_daidir_version,
    detect_fsdb_version,
    detect_vdb_version,
    load_toolchains_config,
    normalize_version,
    prepare_lsf_session_env,
    resolve_toolchain_for_one_shot,
    resolve_toolchain_for_session,
    toolchains_config_fingerprint,
)
from xverif_loop.toolchains.doctor import run_doctor

ROOT = Path(__file__).resolve().parents[2]


def _make_executable(path: Path, content: str = "#!/usr/bin/env bash\nexit 0\n") -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    path.chmod(0o755)
    return path


def _write_sample_fsdb(
    path: Path,
    *,
    vcs_ver: str | None = "X-2025.06-SP1_Full64",
    verdi_ver: str | None = "Verdi_X-2025.06-SP1",
    include_dumper_banner: bool = True,
) -> Path:
    buf = bytearray(8192)
    buf[0:12] = b"\x00\x00\x00\x00\x1c>\xd9H\x04\x03\x02\x01"
    if vcs_ver:
        sim = f"Chronologic Simulation VCS Release {vcs_ver}\x00".encode("ascii")
        buf[0x80 : 0x80 + len(sim)] = sim
    else:
        buf[0x80 : 0x88] = b"unknown\x00"
    if verdi_ver:
        rel = f"{verdi_ver}\x00".encode("ascii")
        buf[0x1362 : 0x1362 + len(rel)] = rel
        if include_dumper_banner:
            banner = (
                f"FSDB Dumper for VCS, Release {verdi_ver}, Linux x86_64/64bit, 09/06/2025\x00"
            ).encode("ascii")
            buf[0x1380 : 0x1380 + len(banner)] = banner
        else:
            buf[0x1380 : 0x138C] = b"unspecified\x00"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(buf))
    return path


def _write_sample_daidir(
    path: Path,
    *,
    vcs_ver: str | None = "X-2025.06-SP1_Full64",
    verdi_ver: str | None = "Verdi_X-2025.06-SP1",
    kdb_name: str | None = "simv.kdb",
    vcs_home_path: str | None = None,
    verdi_home_path: str | None = None,
    include_timestamp_only: bool = False,
) -> Path:
    path.mkdir(parents=True, exist_ok=True)
    if include_timestamp_only:
        lines = []
        if vcs_home_path:
            lines.append(f"-Mcfl= -I{vcs_home_path}/include")
        if verdi_home_path:
            lines.append(f"-Msyslibs={verdi_home_path}/share/PLI/VCS/LINUX64/pli.a")
        (path / ".vcs.timestamp").write_text("\n".join(lines) + "\n", encoding="utf-8")
        return path
    if vcs_ver:
        (path / "debug_dump").mkdir(parents=True, exist_ok=True)
        (path / "debug_dump" / ".version").write_text(
            f"{vcs_ver}\nBuild Date = Sep 02 2025\n", encoding="utf-8"
        )
    if verdi_ver:
        (path / "kdbresolverLog").mkdir(parents=True, exist_ok=True)
        (path / "kdbresolverLog" / "compiler.log").write_text(
            f"*design* DebussyLib (btIdent {verdi_ver})\n", encoding="utf-8"
        )
    if kdb_name:
        kdb_lines = ["rc file Version 1.0", "", "[Design]"]
        if vcs_home_path:
            kdb_lines.append(f"VCS_HOME={vcs_home_path}")
        if verdi_home_path:
            kdb_lines.append(f"VERDI_HOME={verdi_home_path}")
        (path / kdb_name).write_text("\n".join(kdb_lines) + "\n", encoding="utf-8")
    return path


def _write_sample_vdb(
    path: Path,
    *,
    vdb_version: str | None = "X-2025.06-SP1",
    vcm_patch_str: str | None = None,
    compress_zstd: bool = False,
) -> Path:
    path.mkdir(parents=True, exist_ok=True)
    if vdb_version is not None:
        (path / ".vdb_version").write_text(f"{vdb_version}\n", encoding="utf-8")
    if vcm_patch_str is not None:
        aux = path / "snps" / "coverage" / "db" / "auxiliary"
        aux.mkdir(parents=True, exist_ok=True)
        xml = (
            '<?xml version="1.0"?>\n<vcm_args>\n'
            f'  <ucapi_version major_ver="13" minor_ver="1" patch_str="{vcm_patch_str}" />\n'
            "</vcm_args>\n"
        ).encode("utf-8")
        if compress_zstd:
            zstd_bin = shutil.which("zstd")
            assert zstd_bin is not None
            proc = subprocess.run(
                [zstd_bin, "-c"],
                input=xml,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=True,
            )
            (aux / "vcmArguments.xml").write_bytes(proc.stdout)
        else:
            (aux / "vcmArguments.xml").write_bytes(xml)
    return path


def _sample_config_dict(tmp_path: Path) -> dict:
    dist_root = tmp_path / "dist"
    for key in ("V-2023.12-SP2", "X-2025.06-SP1", "V-2023.12-SP2+W-2024.09-SP1"):
        _make_executable(dist_root / key / "xdebug")
        _make_executable(dist_root / key / "xcov")
    return {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(dist_root),
        "default": "X-2025.06-SP1",
        "toolchains": {
            "V-2023.12-SP2": {
                "env": {
                    "VCS_HOME": str(tmp_path / "eda/vcs/V-2023.12-SP2"),
                    "VERDI_HOME": str(tmp_path / "eda/verdi/V-2023.12-SP2"),
                }
            },
            "X-2025.06-SP1": {
                "env": {
                    "VCS_HOME": str(tmp_path / "eda/vcs/X-2025.06-SP1"),
                    "VERDI_HOME": str(tmp_path / "eda/verdi/X-2025.06-SP1"),
                }
            },
            "V-2023.12-SP2+W-2024.09-SP1": {
                "vcs_version": "V-2023.12-SP2",
                "verdi_version": "W-2024.09-SP1",
                "env": {
                    "VCS_HOME": str(tmp_path / "eda/vcs/V-2023.12-SP2"),
                    "VERDI_HOME": str(tmp_path / "eda/verdi/W-2024.09-SP1"),
                },
                "build": {
                    "cxx": "g++",
                    "cxxflags": "-DXDEBUG_TEST_FLAG=1",
                },
            },
        },
    }


def test_normalize_version_handles_synopsys_variants() -> None:
    assert normalize_version("X-2025.06-SP1_Full64") == "X-2025.06-SP1"
    assert normalize_version("Verdi_X-2025.06-SP1") == "X-2025.06-SP1"
    assert normalize_version("VCS_V-2023.12-SP2_64") == "V-2023.12-SP2"
    assert normalize_version("unknown") is None
    assert normalize_version("unspecified") is None
    assert normalize_version("   ") is None
    assert normalize_version(None) is None


def test_load_toolchains_config_unset_returns_none() -> None:
    assert load_toolchains_config({}) is None
    assert toolchains_config_fingerprint({}) is None


def test_load_toolchains_config_file_and_inline_and_validation(tmp_path: Path) -> None:
    doc = _sample_config_dict(tmp_path)
    cfg_path = tmp_path / "toolchains.json"
    cfg_path.write_text(json.dumps(doc), encoding="utf-8")

    cfg_file = load_toolchains_config({CONFIG_ENV: str(cfg_path)})
    assert cfg_file is not None
    assert cfg_file.default == "X-2025.06-SP1"
    assert cfg_file.toolchains["X-2025.06-SP1"].vcs_version == "X-2025.06-SP1"
    assert cfg_file.toolchains["X-2025.06-SP1"].verdi_version == "X-2025.06-SP1"
    assert cfg_file.toolchains["V-2023.12-SP2+W-2024.09-SP1"].vcs_version == "V-2023.12-SP2"
    assert cfg_file.toolchains["V-2023.12-SP2+W-2024.09-SP1"].verdi_version == "W-2024.09-SP1"
    assert cfg_file.toolchains["V-2023.12-SP2+W-2024.09-SP1"].build is not None

    cfg_inline = load_toolchains_config({CONFIG_ENV: json.dumps(doc)})
    assert cfg_inline is not None
    assert cfg_inline.source == "<inline>"

    override_dist = tmp_path / "alt_dist"
    cfg_dist = load_toolchains_config(
        {CONFIG_ENV: str(cfg_path), DIST_DIR_ENV: str(override_dist)}
    )
    assert cfg_dist is not None
    assert cfg_dist.dist_root == str(override_dist)
    assert cfg_dist.toolchains["X-2025.06-SP1"].xdebug_bin == str(
        override_dist / "X-2025.06-SP1" / "xdebug"
    )

    with pytest.raises(ToolchainConfigError):
        load_toolchains_config({CONFIG_ENV: ""})
    with pytest.raises(ToolchainConfigError):
        load_toolchains_config({CONFIG_ENV: str(tmp_path / "missing.json")})
    with pytest.raises(ToolchainConfigError, match="duplicate JSON key"):
        load_toolchains_config({CONFIG_ENV: '{"schema_version":"xverif-toolchains.v1","schema_version":"xverif-toolchains.v1"}'})
    with pytest.raises(ToolchainConfigError, match="reserved variable"):
        bad = json.loads(json.dumps(doc))
        bad["toolchains"]["X-2025.06-SP1"]["env"]["XVERIF_LOOP_BACKEND"] = "direct"
        load_toolchains_config({CONFIG_ENV: json.dumps(bad)})
    with pytest.raises(ToolchainConfigError, match="invalid toolchain key"):
        bad = json.loads(json.dumps(doc))
        bad["toolchains"]["../escape"] = bad["toolchains"].pop("X-2025.06-SP1")
        bad["default"] = "../escape"
        load_toolchains_config({CONFIG_ENV: json.dumps(bad)})


def test_detect_daidir_variants(tmp_path: Path) -> None:
    d1 = _write_sample_daidir(
        tmp_path / "simv.daidir",
        vcs_ver="V-2023.12-SP2_Full64",
        verdi_ver="Verdi_W-2024.09-SP1",
        vcs_home_path=str(tmp_path / "synopsys/vcs/V-2023.12-SP2"),
        verdi_home_path=str(tmp_path / "synopsys/verdi/W-2024.09-SP1"),
    )
    info1 = detect_daidir_version(d1)
    assert info1.vcs_version == "V-2023.12-SP2"
    assert info1.verdi_version == "W-2024.09-SP1"
    assert info1.vcs_source == "debug_dump/.version"
    assert info1.verdi_source == "kdbresolverLog/compiler.log"

    # Custom .kdb name without debug_dump/.version or compiler.log
    d2 = _write_sample_daidir(
        tmp_path / "custom.daidir",
        vcs_ver=None,
        verdi_ver=None,
        kdb_name="my_sim.kdb",
        vcs_home_path=str(tmp_path / "synopsys/vcs/X-2025.06-SP1"),
        verdi_home_path=str(tmp_path / "synopsys/verdi/X-2025.06-SP1"),
    )
    info2 = detect_daidir_version(d2)
    assert info2.vcs_version == "X-2025.06-SP1"
    assert info2.verdi_version == "X-2025.06-SP1"
    assert info2.vcs_source == "my_sim.kdb:VCS_HOME"

    # Non-KDB daidir with only .vcs.timestamp
    d3 = _write_sample_daidir(
        tmp_path / "nokdb.daidir",
        include_timestamp_only=True,
        vcs_home_path=str(tmp_path / "synopsys/vcs/V-2023.12-SP2"),
        verdi_home_path=str(tmp_path / "synopsys/verdi/V-2023.12-SP2"),
    )
    info3 = detect_daidir_version(d3)
    assert info3.vcs_version == "V-2023.12-SP2"
    assert info3.verdi_version == "V-2023.12-SP2"
    assert info3.vcs_source == ".vcs.timestamp"


def test_detect_fsdb_and_vf_variants(tmp_path: Path) -> None:
    f1 = _write_sample_fsdb(
        tmp_path / "waves.fsdb",
        vcs_ver="V-2023.12-SP2_Full64",
        verdi_ver="Verdi_V-2023.12-SP2",
    )
    info1 = detect_fsdb_version(f1)
    assert info1.source_kind == "fsdb"
    assert info1.vcs_version == "V-2023.12-SP2"
    assert info1.verdi_version == "V-2023.12-SP2"

    # vcd2fsdb-style waveform (no VCS simulator version, only Verdi release)
    f2 = _write_sample_fsdb(
        tmp_path / "vcd_conv.fsdb",
        vcs_ver=None,
        verdi_ver="Verdi_X-2025.06-SP1",
        include_dumper_banner=False,
    )
    info2 = detect_fsdb_version(f2)
    assert info2.vcs_version is None
    assert info2.verdi_version == "X-2025.06-SP1"
    assert info2.verdi_source == "fsdb_header:release"

    # Virtual FSDB (.vf) referencing relative FSDB
    vf = tmp_path / "waves.vf"
    vf.write_text(
        "@FSDB rc file Version 1.0\n[VRTL_FILE_HEADER]\nVersion = 1\n"
        "[VRTL_FILE_SOURCE]\nFileType = switch\nFile1 = missing_000.fsdb\nFile2 = waves.fsdb\n",
        encoding="utf-8",
    )
    info_vf = detect_fsdb_version(vf)
    assert info_vf.source_kind == "vf"
    assert info_vf.vcs_version == "V-2023.12-SP2"
    assert info_vf.verdi_version == "V-2023.12-SP2"
    assert info_vf.resolved_fsdb_path == str(f1)


def test_detect_vdb_variants(tmp_path: Path) -> None:
    v1 = _write_sample_vdb(tmp_path / "code.vdb", vdb_version="X-2025.06-SP1")
    i1 = detect_vdb_version(v1)
    assert i1.vcs_version == "X-2025.06-SP1"
    assert i1.vcs_source == ".vdb_version"

    v2 = _write_sample_vdb(tmp_path / "xml.vdb", vdb_version=None, vcm_patch_str="V-2023.12-SP2")
    i2 = detect_vdb_version(v2)
    assert i2.vcs_version == "V-2023.12-SP2"
    assert i2.vcs_source == "vcmArguments.xml"

    if shutil.which("zstd"):
        v3 = _write_sample_vdb(
            tmp_path / "zstd.vdb",
            vdb_version=None,
            vcm_patch_str="W-2024.09-SP1",
            compress_zstd=True,
        )
        i3 = detect_vdb_version(v3)
        assert i3.vcs_version == "W-2024.09-SP1"
        assert i3.vcs_source == "vcmArguments.xml"

    v_func = _write_sample_vdb(tmp_path / "func.vdb", vdb_version=None, vcm_patch_str=None)
    i_func = detect_vdb_version(v_func)
    assert i_func.vcs_version is None
    assert "vdb_version_missing" in i_func.notes


def test_resolver_pair_match_vcs_fallback_daidir_priority_and_warnings(tmp_path: Path) -> None:
    cfg = load_toolchains_config({CONFIG_ENV: json.dumps(_sample_config_dict(tmp_path))})
    assert cfg is not None

    # 1. Exact pair match (no warning)
    fsdb_x25 = _write_sample_fsdb(
        tmp_path / "x25.fsdb", vcs_ver="X-2025.06-SP1_Full64", verdi_ver="Verdi_X-2025.06-SP1"
    )
    r1 = resolve_toolchain_for_session(config=cfg, backend="xdebug", fsdb=str(fsdb_x25))
    assert r1.key == "X-2025.06-SP1"
    assert r1.match_mode == "exact_pair"
    assert r1.warnings == ()

    # 2. Exact mixed pair match (V-2023.12-SP2 + W-2024.09-SP1)
    daidir_mixed = _write_sample_daidir(
        tmp_path / "mixed.daidir",
        vcs_ver="V-2023.12-SP2_Full64",
        verdi_ver="Verdi_W-2024.09-SP1",
    )
    r2 = resolve_toolchain_for_session(config=cfg, backend="xdebug", daidir=str(daidir_mixed))
    assert r2.key == "V-2023.12-SP2+W-2024.09-SP1"
    assert r2.match_mode == "exact_pair"
    assert r2.warnings == ()

    # 3. Unconfigured (vcs, verdi) pair -> warning + fallback to VCS version
    daidir_unpaired = _write_sample_daidir(
        tmp_path / "unpaired.daidir",
        vcs_ver="X-2025.06-SP1_Full64",
        verdi_ver="Verdi_Y-2026.03-SP1",
    )
    r3 = resolve_toolchain_for_session(config=cfg, backend="xdebug", daidir=str(daidir_unpaired))
    assert r3.key == "X-2025.06-SP1"
    assert r3.match_mode == "vcs_fallback"
    assert any("not configured" in w and "X-2025.06-SP1" in w for w in r3.warnings)

    # 4. Both daidir and fsdb provided -> daidir wins, fsdb mismatch emits warning
    daidir_v23 = _write_sample_daidir(
        tmp_path / "v23.daidir",
        vcs_ver="V-2023.12-SP2_Full64",
        verdi_ver="Verdi_V-2023.12-SP2",
    )
    r4 = resolve_toolchain_for_session(
        config=cfg, backend="xdebug", daidir=str(daidir_v23), fsdb=str(fsdb_x25)
    )
    assert r4.key == "V-2023.12-SP2"
    assert r4.match_mode == "exact_pair"
    assert any("differs from fsdb" in w for w in r4.warnings)

    # 5. Pure functional VDB without version -> warning + default fallback
    v_func = _write_sample_vdb(tmp_path / "func_only.vdb", vdb_version=None)
    r5 = resolve_toolchain_for_session(config=cfg, backend="xcov", vdb=str(v_func))
    assert r5.key == "X-2025.06-SP1"
    assert r5.match_mode == "default_fallback"
    assert any("Could not detect" in w for w in r5.warnings)

    # 6. Unknown version fails closed
    fsdb_unknown = _write_sample_fsdb(
        tmp_path / "old.fsdb", vcs_ver="T-2022.06-SP1_Full64", verdi_ver="Verdi_T-2022.06-SP1"
    )
    with pytest.raises(ToolchainResolutionError) as caught:
        resolve_toolchain_for_session(config=cfg, backend="xdebug", fsdb=str(fsdb_unknown))
    assert caught.value.code == "TOOLCHAIN_NOT_FOUND"
    assert caught.value.details["warnings"]

    # 7. Explicit toolchain override
    r7 = resolve_toolchain_for_session(
        config=cfg, backend="xdebug", fsdb=str(fsdb_unknown), explicit_toolchain="V-2023.12-SP2"
    )
    assert r7.key == "V-2023.12-SP2"
    assert r7.match_mode == "explicit"

    # 8. One-shot uses default
    r8 = resolve_toolchain_for_one_shot(config=cfg, backend="xdebug")
    assert r8.key == "X-2025.06-SP1"
    assert r8.match_mode == "default_one_shot"


def test_resolver_tolerates_cross_branch_dirty_build_manifest_and_checks_elf_engine(
    tmp_path: Path,
) -> None:
    doc = _sample_config_dict(tmp_path)
    dist_dir = tmp_path / "dist" / "X-2025.06-SP1"
    (dist_dir / "build_manifest.json").write_text(
        json.dumps(
            {
                "schema_version": "xverif-toolchain-build.v1",
                "toolchain_id": "X-2025.06-SP1",
                "git_revision": "deadbeef1234",
                "git_dirty": True,
                "patch_sha256": "abc123",
            }
        ),
        encoding="utf-8",
    )
    cfg = load_toolchains_config({CONFIG_ENV: json.dumps(doc)})
    assert cfg is not None
    fsdb = _write_sample_fsdb(tmp_path / "w.fsdb")
    resolved = resolve_toolchain_for_session(config=cfg, backend="xdebug", fsdb=str(fsdb))
    assert resolved.build_manifest is not None
    assert resolved.build_manifest["git_dirty"] is True
    assert resolved.build_manifest["patch_sha256"] == "abc123"

    # ELF xdebug without libexec/xdebug-engine must fail preflight fast
    elf_xdebug = dist_dir / "xdebug"
    elf_xdebug.write_bytes(b"\x7fELF\x02\x01\x01\x00" + b"\x00" * 32)
    elf_xdebug.chmod(0o755)
    with pytest.raises(ToolchainResolutionError) as caught:
        resolve_toolchain_for_session(config=cfg, backend="xdebug", fsdb=str(fsdb))
    assert caught.value.code == "TOOLCHAIN_BINARY_MISSING"
    assert "xdebug-engine" in caught.value.message


def test_env_builder_strips_stale_eda_paths_and_prepares_lsf_fingerprint(tmp_path: Path) -> None:
    doc = _sample_config_dict(tmp_path)
    cfg = load_toolchains_config({CONFIG_ENV: json.dumps(doc)})
    assert cfg is not None

    verdi_target = Path(cfg.toolchains["X-2025.06-SP1"].env["VERDI_HOME"])
    (verdi_target / "share/NPI/lib/LINUX64").mkdir(parents=True, exist_ok=True)
    (verdi_target / "platform/linux64/lib/Qt5/lib").mkdir(parents=True, exist_ok=True)

    poisoned_base = {
        "VERDI_HOME": "/stale/verdi/OLD",
        "VCS_HOME": "/stale/vcs/OLD",
        "NOVAS_HOME": "/stale/verdi/OLD",
        "LD_LIBRARY_PATH": (
            f"/stale/verdi/OLD/share/NPI/lib/LINUX64:"
            f"{tmp_path / 'eda/verdi/V-2023.12-SP2/share/NPI/lib/LINUX64'}:"
            "/usr/local/lib"
        ),
        "PATH": f"/stale/vcs/OLD/bin:{tmp_path / 'eda/vcs/V-2023.12-SP2/bin'}:/usr/bin:/bin",
        "XVERIF_HOME": str(ROOT),
    }

    child = build_toolchain_env(
        cfg.toolchains["X-2025.06-SP1"],
        base_env=poisoned_base,
        all_entries=cfg.toolchains.values(),
        repo_root_path=str(ROOT),
    )
    assert child["VERDI_HOME"] == str(verdi_target)
    assert child["NOVAS_HOME"] == str(verdi_target)
    assert "/stale/verdi/OLD" not in child["LD_LIBRARY_PATH"]
    assert "V-2023.12-SP2" not in child["LD_LIBRARY_PATH"]
    assert child["LD_LIBRARY_PATH"].startswith(str(verdi_target / "share/NPI/lib/LINUX64"))
    assert str(verdi_target / "platform/linux64/lib/Qt5/lib") in child["LD_LIBRARY_PATH"]
    assert "/usr/local/lib" in child["LD_LIBRARY_PATH"]
    assert "/stale/vcs/OLD" not in child["PATH"]
    assert "V-2023.12-SP2" not in child["PATH"]
    assert str(verdi_target / "bin") in child["PATH"]

    lsf_env, fp = prepare_lsf_session_env(
        child, cfg.toolchains["X-2025.06-SP1"], base_keys=("XVERIF_HOME",)
    )
    assert lsf_env[ENV_FINGERPRINT_ENV] == fp
    keys = tuple(k for k in lsf_env[ENV_KEYS_ENV].split(",") if k)
    assert observed_environment_fingerprint(keys, lsf_env) == fp


def test_ucapi_abi_checker_passes_on_matching_header_and_fails_on_drift(tmp_path: Path) -> None:
    if not shutil.which("g++"):
        pytest.skip("g++ not available")
    sys.path.insert(0, str(ROOT / "xcov" / "tools"))
    import check_ucapi_abi

    # Build a minimal valid mock covdb_user.h from xcov/src/coverage/ucapi_abi.h
    abi_text = (ROOT / "xcov/src/coverage/ucapi_abi.h").read_text(encoding="utf-8")
    values: dict[str, int] = {}
    for line in abi_text.splitlines():
        line = line.strip()
        if line.startswith("constexpr int k") and "=" in line:
            lhs, rhs = line.split("=", 1)
            name = lhs.split()[-1]
            val = int(rhs.split(";")[0].strip())
            values[name] = val

    header_lines = ["enum {"]
    for abi_name, vendor_name in check_ucapi_abi.CONSTANTS:
        header_lines.append(f"    {vendor_name} = {values[abi_name]},")
    header_lines.append("};")
    good_header = tmp_path / "good" / "covdb_user.h"
    good_header.parent.mkdir(parents=True, exist_ok=True)
    good_header.write_text("\n".join(header_lines) + "\n", encoding="utf-8")

    ok, msg = check_ucapi_abi.check_ucapi_abi(cxx="g++", header_path=good_header)
    assert ok is True, msg
    assert "UCAPI_ABI_OK" in msg

    # Now tamper one enum constant and confirm detection
    bad_header = tmp_path / "bad" / "covdb_user.h"
    bad_header.parent.mkdir(parents=True, exist_ok=True)
    bad_header.write_text(
        good_header.read_text(encoding="utf-8").replace("covdbCovered = 17,", "covdbCovered = 999,"),
        encoding="utf-8",
    )
    ok_bad, msg_bad = check_ucapi_abi.check_ucapi_abi(cxx="g++", header_path=bad_header)
    assert ok_bad is False
    assert "MISMATCH kCovered vs covdbCovered" in msg_bad


def test_doctor_and_build_toolchains_dry_run(tmp_path: Path) -> None:
    doc = _sample_config_dict(tmp_path)
    for entry in doc["toolchains"].values():
        Path(entry["env"]["VCS_HOME"]).mkdir(parents=True, exist_ok=True)
        Path(entry["env"]["VERDI_HOME"]).mkdir(parents=True, exist_ok=True)
    patch_file = tmp_path / "compat.patch"
    patch_file.write_text("--- a/README.md\n+++ b/README.md\n", encoding="utf-8")
    doc["toolchains"]["V-2023.12-SP2+W-2024.09-SP1"]["build"]["patch"] = str(patch_file)

    cfg_path = tmp_path / "toolchains.json"
    cfg_path.write_text(json.dumps(doc), encoding="utf-8")
    fsdb = _write_sample_fsdb(tmp_path / "sample.fsdb")

    ok, report = run_doctor(config_arg=str(cfg_path), probes=[str(fsdb)], check_abi=False)
    assert ok is True
    assert report["probes"][0]["routing"]["selected"] == "X-2025.06-SP1"

    proc = subprocess.run(
        [
            sys.executable,
            str(ROOT / "tools" / "build_toolchains.py"),
            "--config",
            str(cfg_path),
            "--only",
            "V-2023.12-SP2+W-2024.09-SP1",
            "--dry-run",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    assert proc.returncode == 0, proc.stderr
    assert "DRY-RUN: stage" in proc.stdout
    assert "EXTRA_CXXFLAGS=-DXDEBUG_TEST_FLAG=1" in proc.stdout


def test_prepare_lsf_session_env_skips_forced_path_and_stripped_eda_vars(tmp_path: Path) -> None:
    doc = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(tmp_path / "dist"),
        "toolchains": {
            "V-2023.12-SP2": {
                "env": {
                    "VCS_HOME": str(tmp_path / "vcs"),
                    "CUSTOM_FLAG": "on",
                }
            }
        },
    }
    cfg = load_toolchains_config(config_value=json.dumps(doc), repo_root_path=str(ROOT))
    assert cfg is not None
    entry = cfg.toolchains["V-2023.12-SP2"]
    child = build_toolchain_env(
        entry,
        base_env={
            "VERDI_HOME": str(tmp_path / "stale_verdi"),
            "XVERIF_XCOV_UCAPI_LIB": str(tmp_path / "stale_ucapi.so"),
            "PATH": "/usr/bin:/bin",
            "LD_LIBRARY_PATH": "/usr/lib64",
        },
        all_entries=cfg.toolchains.values(),
        repo_root_path=str(ROOT),
    )
    assert "VERDI_HOME" not in child
    assert "XVERIF_XCOV_UCAPI_LIB" not in child
    lsf_env, fp = prepare_lsf_session_env(
        child,
        entry,
        base_keys=("VERDI_HOME", "XVERIF_XCOV_UCAPI_LIB", "SITE_TAG"),
    )
    keys = set(lsf_env[ENV_KEYS_ENV].split(","))
    assert "VERDI_HOME" not in keys
    assert "XVERIF_XCOV_UCAPI_LIB" not in keys
    assert "PATH" not in keys
    assert "LD_LIBRARY_PATH" not in keys
    assert {"VCS_HOME", "CUSTOM_FLAG", "SITE_TAG", "XVERIF_HOME"}.issubset(keys)
    assert observed_environment_fingerprint(tuple(sorted(keys)), lsf_env) == fp


def test_env_config_excludes_and_reserves_toolchains_vars(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from xverif_loop.env_config import (
        EnvironmentConfigError,
        capture_variables,
        load_environment_config,
    )

    captured = capture_variables({
        "PATH": "/usr/bin",
        "XVERIF_SITE": "ok",
        CONFIG_ENV: str(tmp_path / "tc.json"),
        "XVERIF_DIST_DIR": str(tmp_path / "dist"),
    })
    assert CONFIG_ENV not in captured
    assert "XVERIF_DIST_DIR" not in captured

    bad_cfg = tmp_path / "lsf.env.json"
    bad_cfg.write_text(
        json.dumps({
            "schema_version": "xverif-lsf-env.v1",
            "variables": {CONFIG_ENV: str(tmp_path / "old.json")},
        }),
        encoding="utf-8",
    )
    bad_cfg.chmod(0o600)
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG", str(bad_cfg))
    with pytest.raises(EnvironmentConfigError, match="reserved"):
        load_environment_config(environ={})


def test_mcp_ssh_blocks_sensitive_inline_toolchains_and_oversized_argv(tmp_path: Path) -> None:
    from mcp_ssh.config import ConfigError, build_env_frame, build_ssh_argv, load_config

    inline_sensitive = json.dumps({
        "schema_version": SCHEMA_VERSION,
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {
                    "VERDI_HOME": str(tmp_path / "verdi"),
                    "SITE_API_TOKEN": "should-not-leak-over-argv",
                }
            }
        },
    })
    with pytest.raises(ConfigError, match="sensitive variable name"):
        build_env_frame(
            {CONFIG_ENV: inline_sensitive},
            frozenset(),
            str(tmp_path / "remote_repo"),
        )

    inline_huge = json.dumps({
        "schema_version": SCHEMA_VERSION,
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {
                    "VERDI_HOME": str(tmp_path / "verdi"),
                    "BIG_PAYLOAD": "x" * 100_000,
                }
            }
        },
    })
    _, frame_b64 = build_env_frame(
        {CONFIG_ENV: inline_huge},
        frozenset(),
        str(tmp_path / "remote_repo"),
    )
    cfg = load_config({
        "XVERIF_MCP_SSH_HOST": "eda-host",
        "XVERIF_MCP_SSH_REMOTE_ROOT": str(tmp_path / "remote_repo"),
    })
    with pytest.raises(ConfigError, match="MAX_ARG_STRLEN"):
        build_ssh_argv(cfg, frame_b64)


def test_xverif_tools_guide_preserves_toolchain_error_code() -> None:
    from xverif_mcp.server import _xdebug_action_guide

    with pytest.raises(RuntimeError, match="TOOLCHAIN_DEFAULT_REQUIRED"):
        _xdebug_action_guide({
            "ok": False,
            "error": {
                "code": "TOOLCHAIN_DEFAULT_REQUIRED",
                "message": "multiple toolchains configured without default",
            },
        })


def test_detector_handles_underscore_prefixed_dirs_noisy_logs_large_compiler_log_and_vf_fallback(
    tmp_path: Path,
) -> None:
    # 1. Synopsys underscore-prefixed install paths must retain letter prefix (X-, V-, W-)
    assert normalize_version("Verdi_X-2025.06-SP1_linux64") == "X-2025.06-SP1"
    assert normalize_version("V-2023.12-SP2_Full64_amd64") == "V-2023.12-SP2"

    d_under = _write_sample_daidir(
        tmp_path / "underscore.daidir",
        vcs_ver=None,
        verdi_ver=None,
        vcs_home_path=str(tmp_path / "synopsys/vcs_V-2023.12-SP2"),
        verdi_home_path=str(tmp_path / "synopsys/Verdi_W-2024.09-SP1"),
    )
    info_under = detect_daidir_version(d_under)
    assert info_under.vcs_version == "V-2023.12-SP2"
    assert info_under.verdi_version == "W-2024.09-SP1"

    # 2. Noisy .vcs.timestamp paths (/vcs/tb, /verdi/current) must not be misparsed as versions
    d_noisy = tmp_path / "noisy.daidir"
    d_noisy.mkdir()
    (d_noisy / ".vcs.timestamp").write_text(
        f"-I{tmp_path}/chip/vcs/tb/include -L{tmp_path}/site/verdi/current/lib "
        f"{tmp_path}/VCS/V-2023.12-SP2/bin/vcs {tmp_path}/Verdi_X-2025.06-SP1/bin/verdi\n",
        encoding="utf-8",
    )
    info_noisy = detect_daidir_version(d_noisy)
    assert info_noisy.vcs_version == "V-2023.12-SP2"
    assert info_noisy.verdi_version == "X-2025.06-SP1"

    # 3. Commented debug_dump/.version + compiler.log past 16 KiB
    d_big = tmp_path / "big.daidir"
    (d_big / "debug_dump").mkdir(parents=True)
    (d_big / "debug_dump" / ".version").write_text(
        "# generated by vcs\nVersion: X-2025.06-SP1_Full64\n",
        encoding="utf-8",
    )
    (d_big / "kdbresolverLog").mkdir(parents=True)
    (d_big / "kdbresolverLog" / "compiler.log").write_text(
        (" -I/inc/path" * 3000) + "\n*design* DebussyLib (btIdent Verdi_W-2024.09-SP1)\n",
        encoding="utf-8",
    )
    info_big = detect_daidir_version(d_big)
    assert info_big.vcs_version == "X-2025.06-SP1"
    assert info_big.verdi_version == "W-2024.09-SP1"

    # 4. .vf: case-insensitive file1, trailing comment, skip headerless first member, handle symlink loop
    empty_member = tmp_path / "empty.fsdb"
    empty_member.write_bytes(b"\x00" * 64)
    good_member = _write_sample_fsdb(
        tmp_path / "good.fsdb",
        vcs_ver="X-2025.06-SP1_Full64",
        verdi_ver="Verdi_X-2025.06-SP1",
    )
    vf = tmp_path / "multi.vf"
    vf.write_text(
        "@FSDB rc file Version 1.0\n[VRTL_FILE_SOURCE]\n"
        "file1 = empty.fsdb # corrupt or headerless slice\n"
        "FILE2 = good.fsdb # valid slice\n",
        encoding="utf-8",
    )
    info_vf = detect_fsdb_version(vf)
    assert info_vf.vcs_version == "X-2025.06-SP1"
    assert info_vf.verdi_version == "X-2025.06-SP1"
    assert info_vf.resolved_fsdb_path == str(good_member)

    loop_a = tmp_path / "loop_a.vf"
    loop_b = tmp_path / "loop_b.vf"
    loop_a.symlink_to(loop_b)
    loop_b.symlink_to(loop_a)
    info_loop = detect_fsdb_version(loop_a)
    assert info_loop.vcs_version is None


def test_resolver_secondary_complement_urg_path_ambiguity_and_path_redaction(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    doc = _sample_config_dict(tmp_path)
    doc["toolchains"]["V-2023.12-SP2+W-2024.09-SP1"]["env"]["XVERIF_XCOV_BACKEND"] = "urg"
    cfg = load_toolchains_config({CONFIG_ENV: json.dumps(doc)}, repo_root_path=str(ROOT))
    assert cfg is not None

    # 1. Non-KDB daidir (VCS only) complemented by fsdb Verdi version -> matches mixed pair
    daidir_vcs_only = _write_sample_daidir(
        tmp_path / "vcs_only.daidir",
        vcs_ver="V-2023.12-SP2_Full64",
        verdi_ver=None,
        vcs_home_path=None,
        verdi_home_path=None,
    )
    fsdb_mixed = _write_sample_fsdb(
        tmp_path / "mixed.fsdb",
        vcs_ver="V-2023.12-SP2_Full64",
        verdi_ver="Verdi_W-2024.09-SP1",
    )
    res = resolve_toolchain_for_session(
        config=cfg,
        backend="xdebug",
        daidir=str(daidir_vcs_only),
        fsdb=str(fsdb_mixed),
    )
    assert res.key == "V-2023.12-SP2+W-2024.09-SP1"
    assert res.match_mode == "exact_pair"
    assert res.detected["complemented_from_secondary"] == {"verdi_version": "fsdb"}

    # 2. xcov urg backend ignores poisoned host XVERIF_XCOV_BIN and uses the repo xcov wrapper
    monkeypatch.setenv("XVERIF_XCOV_BIN", str(tmp_path / "stale_host_xcov"))
    res_urg = resolve_toolchain_for_session(
        config=cfg,
        backend="xcov",
        explicit_toolchain="V-2023.12-SP2+W-2024.09-SP1",
        repo_root_path=str(ROOT),
        check_binary=False,
    )
    assert res_urg.tool_bin == str(ROOT / "tools" / "xcov")

    # 3. Duplicate custom profiles sharing the same (vcs, verdi) fail closed even with default
    dup_doc = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(tmp_path / "dist"),
        "default": "proj_a",
        "toolchains": {
            "proj_a": {
                "vcs_version": "X-2025.06-SP1",
                "verdi_version": "X-2025.06-SP1",
                "env": {"VERDI_HOME": str(tmp_path / "v_a")},
            },
            "proj_b": {
                "vcs_version": "X-2025.06-SP1",
                "verdi_version": "X-2025.06-SP1",
                "env": {"VERDI_HOME": str(tmp_path / "v_b")},
            },
        },
    }
    dup_cfg = load_toolchains_config({CONFIG_ENV: json.dumps(dup_doc)}, repo_root_path=str(ROOT))
    assert dup_cfg is not None
    fsdb_x25 = _write_sample_fsdb(tmp_path / "dup.fsdb")
    with pytest.raises(ToolchainResolutionError) as amb:
        resolve_toolchain_for_session(
            config=dup_cfg, backend="xdebug", fsdb=str(fsdb_x25), check_binary=False
        )
    assert amb.value.code == "TOOLCHAIN_AMBIGUOUS"

    # 4. SDK-free hint omits 'specify toolchain explicitly' and RESOURCE_NOT_FOUND redacts full path
    no_def = dict(dup_doc)
    no_def.pop("default")
    no_def_cfg = load_toolchains_config({CONFIG_ENV: json.dumps(no_def)}, repo_root_path=str(ROOT))
    assert no_def_cfg is not None
    v_empty = _write_sample_vdb(tmp_path / "empty.vdb", vdb_version=None)
    with pytest.raises(ToolchainResolutionError) as undet:
        resolve_toolchain_for_session(
            config=no_def_cfg,
            backend="xcov",
            vdb=str(v_empty),
            allow_explicit_toolchain=False,
        )
    assert undet.value.code == "TOOLCHAIN_VERSION_UNDETECTED"
    assert "specify toolchain explicitly" not in undet.value.message

    missing_path = tmp_path / "secret_dir" / "missing.fsdb"
    with pytest.raises(ToolchainResolutionError) as not_found:
        resolve_toolchain_for_session(
            config=cfg, backend="xdebug", fsdb=str(missing_path)
        )
    assert not_found.value.code == "RESOURCE_NOT_FOUND"
    assert "secret_dir" not in not_found.value.message
    assert "missing.fsdb" in not_found.value.message


def test_env_builder_realpath_pythonpath_vcs_lib_precedence_and_source_dir_home(
    tmp_path: Path,
) -> None:
    real_old_verdi = tmp_path / "real_eda" / "verdi_old"
    (real_old_verdi / "share/NPI/lib/LINUX64").mkdir(parents=True)
    (real_old_verdi / "share/NPI/python").mkdir(parents=True)
    symlink_verdi = tmp_path / "verdi_current"
    symlink_verdi.symlink_to(real_old_verdi)

    new_verdi = tmp_path / "real_eda" / "verdi_new"
    (new_verdi / "share/NPI/lib/LINUX64").mkdir(parents=True)
    new_vcs = tmp_path / "real_eda" / "vcs_new"
    (new_vcs / "linux64/lib").mkdir(parents=True)
    custom_gcc_lib = tmp_path / "custom_gcc" / "lib64"
    custom_gcc_lib.mkdir(parents=True)

    alt_repo = tmp_path / "alt_branch_repo"
    (alt_repo / "xdebug/specs/actions").mkdir(parents=True)
    (alt_repo / "xdebug/specs/actions/actions.yaml").write_text("{}\n", encoding="utf-8")

    doc = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(tmp_path / "dist"),
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {
                    "VERDI_HOME": str(new_verdi),
                    "VCS_HOME": str(new_vcs),
                    "LD_LIBRARY_PATH": str(custom_gcc_lib),
                },
                "build": {
                    "source_dir": str(alt_repo),
                },
            }
        },
    }
    cfg = load_toolchains_config({CONFIG_ENV: json.dumps(doc)}, repo_root_path=str(ROOT))
    assert cfg is not None

    base = {
        "VERDI_HOME": str(symlink_verdi),
        "XVERIF_XCOV_VERDI_HOME": str(real_old_verdi),
        "LD_LIBRARY_PATH": f"{real_old_verdi / 'share/NPI/lib/LINUX64'}:/usr/local/lib",
        "PYTHONPATH": f"{real_old_verdi / 'share/NPI/python'}:{tmp_path / 'keep_py'}",
        "PATH": f"{real_old_verdi / 'bin'}:/usr/bin",
        "XVERIF_HOME": str(ROOT),
    }
    child = build_toolchain_env(
        cfg.toolchains["X-2025.06-SP1"],
        base_env=base,
        all_entries=cfg.toolchains.values(),
        repo_root_path=str(ROOT),
    )
    assert "XVERIF_XCOV_VERDI_HOME" not in child
    assert str(real_old_verdi) not in child["LD_LIBRARY_PATH"]
    assert str(real_old_verdi) not in child.get("PYTHONPATH", "")
    assert str(tmp_path / "keep_py") in child["PYTHONPATH"]
    # Explicit entry.env LD_LIBRARY_PATH precedes derived Verdi/VCS paths
    ld_parts = child["LD_LIBRARY_PATH"].split(os.pathsep)
    assert ld_parts[0] == str(custom_gcc_lib)
    assert str(new_verdi / "share/NPI/lib/LINUX64") in ld_parts
    assert str(new_vcs / "linux64/lib") in ld_parts
    # Cross-branch source_dir becomes XVERIF_HOME automatically when it has actions.yaml
    assert child["XVERIF_HOME"] == str(alt_repo)

    # Empty critical env var or invalid XVERIF_XCOV_BACKEND rejected at config parse time
    bad_empty = {
        "schema_version": SCHEMA_VERSION,
        "toolchains": {
            "X-2025.06-SP1": {"env": {"VERDI_HOME": str(new_verdi), "NOVAS_HOME": ""}}
        },
    }
    with pytest.raises(ToolchainConfigError, match="non-empty"):
        load_toolchains_config({CONFIG_ENV: json.dumps(bad_empty)})

    bad_backend = {
        "schema_version": SCHEMA_VERSION,
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {"VERDI_HOME": str(new_verdi), "XVERIF_XCOV_BACKEND": "pynpi"}
            }
        },
    }
    with pytest.raises(ToolchainConfigError, match="XVERIF_XCOV_BACKEND"):
        load_toolchains_config({CONFIG_ENV: json.dumps(bad_backend)})


def test_patch_staging_blocks_traversal_absolute_paths_and_symlinks(tmp_path: Path) -> None:
    from xverif_loop.toolchains.staging import (
        UnsafePatchError,
        apply_patch_safely,
        validate_patch_content,
    )

    for bad_patch in (
        "--- a/../escaped.txt\n+++ b/../escaped.txt\n@@ -1 +1 @@\n-a\n+b\n",
        "--- /etc/hosts\n+++ /etc/hosts\n@@ -1 +1 @@\n-a\n+b\n",
        "diff --git a/link b/link\nnew file mode 120000\n--- /dev/null\n+++ b/link\n",
        "rename from ok.txt\nrename to ../../evil.txt\n",
    ):
        with pytest.raises(UnsafePatchError):
            validate_patch_content(bad_patch)

    # Valid relative patch applies cleanly inside isolated dir without touching outer files
    stage = tmp_path / "stage"
    stage.mkdir()
    (stage / "hello.txt").write_text("before\n", encoding="utf-8")
    good_patch = tmp_path / "good.patch"
    good_patch.write_text(
        "--- a/hello.txt\n+++ b/hello.txt\n@@ -1 +1 @@\n-before\n+after\n",
        encoding="utf-8",
    )
    sha = apply_patch_safely(good_patch, stage)
    assert len(sha) == 64
    assert (stage / "hello.txt").read_text(encoding="utf-8") == "after\n"
    assert not (stage / ".git").exists()


def test_doctor_urg_entry_and_patched_ucapi_abi_probe(tmp_path: Path) -> None:
    if not shutil.which("g++"):
        pytest.skip("g++ not available")
    sys.path.insert(0, str(ROOT / "xcov" / "tools"))
    import check_ucapi_abi

    # Build a drifted covdb_user.h where covdbCovered = 999
    abi_text = (ROOT / "xcov/src/coverage/ucapi_abi.h").read_text(encoding="utf-8")
    values: dict[str, int] = {}
    for line in abi_text.splitlines():
        s = line.strip()
        if s.startswith("constexpr int k") and "=" in s:
            lhs, rhs = s.split("=", 1)
            values[lhs.split()[-1]] = int(rhs.split(";")[0].strip())

    vcs_dir = tmp_path / "vcs_old"
    header = vcs_dir / "linux64/include/covdb_user.h"
    header.parent.mkdir(parents=True)
    header_lines = ["enum {"]
    for abi_name, vendor_name in check_ucapi_abi.CONSTANTS:
        val = 999 if vendor_name == "covdbCovered" else values[abi_name]
        header_lines.append(f"    {vendor_name} = {val},")
    header_lines.append("};")
    header.write_text("\n".join(header_lines) + "\n", encoding="utf-8")

    # Patch xcov/src/coverage/ucapi_abi.h to adapt kCovered = 999
    patch_file = tmp_path / "adapt_ucapi.patch"
    patch_file.write_text(
        "--- a/xcov/src/coverage/ucapi_abi.h\n"
        "+++ b/xcov/src/coverage/ucapi_abi.h\n"
        "@@ -74,4 +74,4 @@\n"
        " constexpr int kCovStatus = 13;\n"
        " constexpr int kCovCount = 14;\n"
        "-constexpr int kCovered = 17;\n"
        "+constexpr int kCovered = 999;\n"
        " constexpr int kDeepCovered = 18;\n",
        encoding="utf-8",
    )
    xcov_bin_file = tmp_path / "dist/V-OLD/xcov"
    xcov_bin_file.parent.mkdir(parents=True)
    xcov_bin_file.write_text("#!/usr/bin/env bash\nexit 0\n", encoding="utf-8")
    xcov_bin_file.chmod(0o755)

    verdi_urg = tmp_path / "verdi_urg"
    verdi_urg.mkdir()
    xdebug_urg = tmp_path / "dist/URG-ONLY/xdebug"
    xdebug_urg.parent.mkdir(parents=True)
    xdebug_urg.write_text("#!/usr/bin/env bash\nexit 0\n", encoding="utf-8")
    xdebug_urg.chmod(0o755)

    cfg = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(tmp_path / "dist"),
        "toolchains": {
            "V-OLD": {
                "vcs_version": "V-2023.12-SP2",
                "verdi_version": "V-2023.12-SP2",
                "env": {"VCS_HOME": str(vcs_dir)},
                "build": {"patch": str(patch_file), "cxxflags": "-DXVERIF_ABI_TEST=1"},
            },
            "URG-ONLY": {
                "vcs_version": "X-2025.06-SP1",
                "verdi_version": "X-2025.06-SP1",
                "env": {
                    "VERDI_HOME": str(verdi_urg),
                    "XVERIF_XCOV_BACKEND": "urg",
                },
            },
        },
    }
    cfg_path = tmp_path / "doctor_abi.json"
    cfg_path.write_text(json.dumps(cfg), encoding="utf-8")

    ok, report = run_doctor(config_arg=str(cfg_path), check_abi=True)
    by_key = {item["key"]: item for item in report["toolchains"]}
    assert by_key["V-OLD"]["abi"]["ucapi"]["ok"] is True, by_key["V-OLD"]
    assert by_key["V-OLD"]["ok"] is True
    # URG-ONLY entry checks repo xcov wrapper instead of requiring C++ xcov_bin
    assert by_key["URG-ONLY"]["xcov_bin"]["backend"] == "urg"
    assert by_key["URG-ONLY"]["xcov_bin"]["executable"] is True


def test_build_toolchains_merges_manifest_targets(tmp_path: Path) -> None:
    sys.path.insert(0, str(ROOT / "tools"))
    import build_toolchains

    doc = _sample_config_dict(tmp_path)
    cfg = load_toolchains_config({CONFIG_ENV: json.dumps(doc)}, repo_root_path=str(ROOT))
    assert cfg is not None
    entry = cfg.toolchains["X-2025.06-SP1"]
    out_dir = tmp_path / "dist" / "X-2025.06-SP1"
    out_dir.mkdir(parents=True, exist_ok=True)
    build_toolchains._write_manifest(
        out_dir=out_dir,
        entry=entry,
        source_dir=ROOT,
        targets=("xdebug",),
        git_rev="abc123456789",
        git_dirty=False,
        patch_sha256=None,
    )
    build_toolchains._write_manifest(
        out_dir=out_dir,
        entry=entry,
        source_dir=ROOT,
        targets=("xcov",),
        git_rev="abc123456789",
        git_dirty=False,
        patch_sha256=None,
    )
    manifest = json.loads((out_dir / "build_manifest.json").read_text(encoding="utf-8"))
    assert manifest["targets"] == ["xcov", "xdebug"]


def test_build_toolchains_dist_root_override_redirects_default_outputs(tmp_path: Path) -> None:
    orig_dist = tmp_path / "orig_dist"
    override_dist = tmp_path / "override_dist"
    doc = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(orig_dist),
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {
                    "VERDI_HOME": str(tmp_path / "verdi"),
                    "VCS_HOME": str(tmp_path / "vcs"),
                }
            }
        },
    }
    proc = subprocess.run(
        [
            sys.executable,
            str(ROOT / "tools" / "build_toolchains.py"),
            "--config",
            json.dumps(doc),
            "--dist-root",
            str(override_dist),
            "--dry-run",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    assert proc.returncode == 0, proc.stderr
    assert f"OUT_DIR={override_dist / 'X-2025.06-SP1'}" in proc.stdout
    assert str(orig_dist) not in proc.stdout


def test_staging_ignores_outer_git_dir_env_and_allows_dash_lines_in_hunk_body(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from xverif_loop.toolchains.staging import apply_patch_safely

    outer = tmp_path / "outer_repo"
    outer.mkdir()
    subprocess.run(["git", "init", "-q"], cwd=str(outer), check=True)
    (outer / "sample.sql").write_text("-- original outer\n", encoding="utf-8")

    # Even when GIT_DIR/GIT_WORK_TREE point at an outer repository, staging must stay isolated.
    monkeypatch.setenv("GIT_DIR", str(outer / ".git"))
    monkeypatch.setenv("GIT_WORK_TREE", str(outer))

    stage = tmp_path / "stage_dir"
    stage.mkdir()
    (stage / "sample.sql").write_text("-- /old/comment\nselect 1;\n", encoding="utf-8")

    patch_file = tmp_path / "sql.patch"
    patch_file.write_text(
        "--- a/sample.sql\n"
        "+++ b/sample.sql\n"
        "@@ -1,2 +1,2 @@\n"
        "--- /old/comment\n"
        "+-- /new/comment\n"
        " select 1;\n",
        encoding="utf-8",
    )
    sha = apply_patch_safely(patch_file, stage)
    assert len(sha) == 64
    assert (stage / "sample.sql").read_text(encoding="utf-8") == "-- /new/comment\nselect 1;\n"
    assert (outer / "sample.sql").read_text(encoding="utf-8") == "-- original outer\n"


def test_mcp_ssh_rejects_malformed_inline_toolchains_json(tmp_path: Path) -> None:
    from mcp_ssh.config import ConfigError, build_env_frame

    bad_inline = '{"schema_version":"xverif-toolchains.v1", "API_TOKEN":"leak", }'
    with pytest.raises(ConfigError, match="not valid JSON"):
        build_env_frame(
            {CONFIG_ENV: bad_inline},
            frozenset(),
            str(tmp_path / "remote_repo"),
        )


def test_env_builder_strips_ambient_xcov_backend_and_abi_handles_bad_quotes(
    tmp_path: Path,
) -> None:
    sys.path.insert(0, str(ROOT / "xcov" / "tools"))
    import check_ucapi_abi

    verdi_dir = tmp_path / "verdi_q"
    (verdi_dir / "share/NPI/inc").mkdir(parents=True)
    (verdi_dir / "share/NPI/lib/LINUX64").mkdir(parents=True)
    vcs_dir = tmp_path / "vcs_q"
    (vcs_dir / "linux64/include").mkdir(parents=True)
    header = vcs_dir / "linux64/include/covdb_user.h"
    header.write_text("enum { covdbCovered = 17 };\n", encoding="utf-8")

    doc = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(tmp_path / "dist"),
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {"VERDI_HOME": str(verdi_dir), "VCS_HOME": str(vcs_dir)},
                "build": {"cxxflags": '-DUNCLOSED="oops'},
            }
        },
    }
    cfg = load_toolchains_config({CONFIG_ENV: json.dumps(doc)}, repo_root_path=str(ROOT))
    assert cfg is not None

    # Ambient host XVERIF_XCOV_BACKEND=urg must not leak into an entry that didn't configure it
    child = build_toolchain_env(
        cfg.toolchains["X-2025.06-SP1"],
        base_env={"XVERIF_XCOV_BACKEND": "urg"},
        all_entries=cfg.toolchains.values(),
        repo_root_path=str(ROOT),
    )
    assert "XVERIF_XCOV_BACKEND" not in child

    # Unbalanced quotes in cxxflags must fail cleanly instead of raising unhandled ValueError
    ok_abi, msg_abi = check_ucapi_abi.check_ucapi_abi(
        cxx="g++",
        header_path=header,
        cxxflags='-DUNCLOSED="oops',
    )
    assert ok_abi is False
    assert "invalid compiler/cxxflags syntax" in msg_abi

    ok_doc, report = run_doctor(config_arg=json.dumps(doc), check_abi=True)
    assert ok_doc is False
    assert report["toolchains"][0]["abi"]["npi"]["ok"] is False
    assert "invalid build cxxflags/ldflags syntax" in report["toolchains"][0]["abi"]["npi"]["message"]


def test_staging_blocks_octal_symlinks_git_config_escape_p1_abs_and_hunk_smuggling(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from xverif_loop.toolchains.staging import (
        UnsafePatchError,
        apply_patch_safely,
        validate_patch_content,
    )

    for bad_patch in (
        # Octal symlink variants (leading zero, non-zero perm bits, gitlink 160000)
        "diff --git a/lnk b/lnk\nnew file mode 0120000\n--- /dev/null\n+++ b/lnk\n",
        "diff --git a/lnk b/lnk\nnew file mode 120777\n--- /dev/null\n+++ b/lnk\n",
        "diff --git a/lnk b/lnk\nold mode 100644\nnew mode 0120000\n",
        "diff --git a/lnk b/lnk\nindex 0000000..e69de29 0120000\n",
        "diff --git a/sub b/sub\nnew file mode 160000\n",
        # Arbitrary -p1 prefix hiding absolute path
        "--- /dev/null\n+++ x//etc/passwd\n@@ -0,0 +1 @@\n+oops\n",
        # Hunk count smuggling: old_rem=0 must NOT swallow '--- /dev/null' / '+++ b/../../evil'
        "--- a/ok.txt\n+++ b/ok.txt\n@@ -0,0 +1,2 @@\n--- /dev/null\n+++ b/../../evil.txt\n",
    ):
        with pytest.raises(UnsafePatchError):
            validate_patch_content(bad_patch)

    # Space-containing regular file path in diff --git must be accepted cleanly
    validate_patch_content(
        "diff --git a/dir with space/file.txt b/dir with space/file.txt\n"
        "new file mode 100644\n"
        "--- /dev/null\n"
        "+++ b/dir with space/file.txt\n"
        "@@ -0,0 +1 @@\n"
        "+hello\n"
    )

    # GIT_CONFIG_COUNT / GIT_CONFIG_PARAMETERS attempting core.worktree escape must be stripped
    outside = tmp_path / "outside_target"
    outside.mkdir()
    (outside / "hello.txt").write_text("before\n", encoding="utf-8")
    monkeypatch.setenv("GIT_CONFIG_COUNT", "1")
    monkeypatch.setenv("GIT_CONFIG_KEY_0", "core.worktree")
    monkeypatch.setenv("GIT_CONFIG_VALUE_0", str(outside))
    monkeypatch.setenv("GIT_CONFIG_PARAMETERS", f"'core.worktree={outside}'")

    stage = tmp_path / "stage_git_cfg"
    stage.mkdir()
    (stage / "hello.txt").write_text("before\n", encoding="utf-8")
    patch_file = tmp_path / "ok.patch"
    patch_file.write_text(
        "--- a/hello.txt\n+++ b/hello.txt\n@@ -1 +1 @@\n-before\n+after\n",
        encoding="utf-8",
    )
    apply_patch_safely(patch_file, stage)
    assert (stage / "hello.txt").read_text(encoding="utf-8") == "after\n"
    assert (outside / "hello.txt").read_text(encoding="utf-8") == "before\n"


def test_mcp_ssh_blocks_recursive_sensitive_keys_in_nonstandard_inline_json(
    tmp_path: Path,
) -> None:
    from mcp_ssh.config import ConfigError, build_env_frame

    # Misspelled 'toolchain' list or top-level sensitive key must still be rejected
    for inline_doc in (
        {"schema_version": SCHEMA_VERSION, "API_TOKEN": "top-level-secret"},
        {"schema_version": SCHEMA_VERSION, "toolchain": [{"env": {"SITE_SECRET": "hidden"}}]},
        {"schema_version": SCHEMA_VERSION, "toolchains": ["not-a-dict"]},
    ):
        with pytest.raises(ConfigError):
            build_env_frame(
                {CONFIG_ENV: json.dumps(inline_doc)},
                frozenset(),
                str(tmp_path / "remote_repo"),
            )


def test_env_builder_isolates_python_schema_dir_ucapi_home_and_fingerprint_tracks_source_dir(
    tmp_path: Path,
) -> None:
    ucapi_dir = tmp_path / "ucapi_root"
    (ucapi_dir / "linux64/lib").mkdir(parents=True)
    alt_repo_a = tmp_path / "alt_a"
    alt_repo_b = tmp_path / "alt_b"
    for r in (alt_repo_a, alt_repo_b):
        (r / "xdebug/specs/actions").mkdir(parents=True)
        (r / "xdebug/specs/actions/actions.yaml").write_text("{}\n", encoding="utf-8")
        (r / "tools").mkdir(parents=True)
        w = r / "tools" / "xcov"
        w.write_text("#!/usr/bin/env bash\nexit 0\n", encoding="utf-8")
        w.chmod(0o755)

    doc_a = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(tmp_path / "dist"),
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {
                    "VERDI_HOME": str(tmp_path / "verdi"),
                    "XVERIF_XCOV_BACKEND": "urg",
                    "XVERIF_XCOV_PYTHON": str(tmp_path / "verdi_py311"),
                    "XVERIF_XCOV_UCAPI_HOME": str(ucapi_dir),
                },
                "build": {"source_dir": str(alt_repo_a)},
            }
        },
    }
    doc_b = json.loads(json.dumps(doc_a))
    doc_b["toolchains"]["X-2025.06-SP1"]["build"]["source_dir"] = str(alt_repo_b)

    cfg_a = load_toolchains_config({CONFIG_ENV: json.dumps(doc_a)}, repo_root_path=str(ROOT))
    cfg_b = load_toolchains_config({CONFIG_ENV: json.dumps(doc_b)}, repo_root_path=str(ROOT))
    assert cfg_a is not None and cfg_b is not None
    assert cfg_a.fingerprint != cfg_b.fingerprint

    child = build_toolchain_env(
        cfg_a.toolchains["X-2025.06-SP1"],
        base_env={
            "PYTHON": str(tmp_path / "host_py314"),
            "XVERIF_XCOV_PYTHON": str(tmp_path / "stale_py"),
            "XVERIF_XCOV_SCHEMA_DIR": str(tmp_path / "stale_schemas"),
            "LD_LIBRARY_PATH": "/usr/local/lib",
        },
        all_entries=cfg_a.toolchains.values(),
        repo_root_path=str(ROOT),
    )
    assert "PYTHON" not in child
    assert child["XVERIF_XCOV_PYTHON"] == str(tmp_path / "verdi_py311")
    assert "XVERIF_XCOV_SCHEMA_DIR" not in child
    assert str(ucapi_dir / "linux64/lib") in child["LD_LIBRARY_PATH"]

    # urg xcov wrapper resolves under entry XVERIF_HOME (alt_repo_a) consistently in resolver & doctor
    res = resolve_toolchain_for_session(
        config=cfg_a,
        backend="xcov",
        explicit_toolchain="X-2025.06-SP1",
        repo_root_path=str(ROOT),
        check_binary=True,
    )
    assert res.tool_bin == str(alt_repo_a / "tools" / "xcov")


def test_common_flags_local_mk_override_precedence(tmp_path: Path) -> None:
    mk_dir = tmp_path / "mk"
    sub_dir = tmp_path / "sub"
    xcov_like_dir = tmp_path / "xcov_like"
    mk_dir.mkdir()
    sub_dir.mkdir()
    xcov_like_dir.mkdir()

    shutil.copy2(ROOT / "mk" / "common_flags.mk", mk_dir / "common_flags.mk")
    (sub_dir / "Makefile").write_text(
        "TOP ?= ..\n"
        "include $(TOP)/mk/common_flags.mk\n"
        ".PHONY: show\n"
        "show:\n"
        "\t@printf 'CXX=%s CXXSTD=%s\\n' '$(CXX)' '$(CXXSTD)'\n",
        encoding="utf-8",
    )
    (xcov_like_dir / "Makefile").write_text(
        "TOP ?= ..\n"
        "CXXSTD := -std=c++17\n"
        "include $(TOP)/mk/common_flags.mk\n"
        ".PHONY: show\n"
        "show:\n"
        "\t@printf 'CXX=%s CXXSTD=%s\\n' '$(CXX)' '$(CXXSTD)'\n",
        encoding="utf-8",
    )
    (tmp_path / "Makefile").write_text(
        ".PHONY: sub\n"
        "sub:\n"
        "\t@$(MAKE) --no-print-directory -C sub show\n",
        encoding="utf-8",
    )

    def run_show(args: list[str], extra_env: dict[str, str] | None = None) -> str:
        env = {k: v for k, v in os.environ.items() if k not in {"CXX", "CXXSTD", "LOCAL_MK"}}
        if extra_env:
            env.update(extra_env)
        proc = subprocess.run(
            ["make", "--no-print-directory", *args],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        assert proc.returncode == 0, proc.stderr
        return proc.stdout.strip()

    # Without mk/local.mk: default g++ and env override work.
    assert run_show(["-C", str(sub_dir), "show"]) == "CXX=g++ CXXSTD=-std=c++11"
    assert run_show(["-C", str(sub_dir), "show"], {"CXX": "env-g++"}) == "CXX=env-g++ CXXSTD=-std=c++11"

    # With mk/local.mk using ?= : clears Make's built-in CXX default while preserving env/CLI/xcov CXXSTD.
    local_mk = mk_dir / "local.mk"
    local_mk.write_text("CXX ?= site-g++\nCXXSTD ?= -std=c++14\n", encoding="utf-8")
    assert run_show(["-C", str(sub_dir), "show"]) == "CXX=site-g++ CXXSTD=-std=c++14"
    assert run_show(["-C", str(tmp_path), "sub"]) == "CXX=site-g++ CXXSTD=-std=c++14"
    assert run_show(["-C", str(sub_dir), "show"], {"CXX": "env-g++"}) == "CXX=env-g++ CXXSTD=-std=c++14"
    assert run_show(["-C", str(sub_dir), "show", "CXX=cli-g++"]) == "CXX=cli-g++ CXXSTD=-std=c++14"
    assert run_show(["-C", str(sub_dir), "show", "LOCAL_MK="]) == "CXX=g++ CXXSTD=-std=c++11"
    assert run_show(["-C", str(sub_dir), "show"], {"LOCAL_MK": ""}) == "CXX=g++ CXXSTD=-std=c++11"
    assert run_show(["-C", str(xcov_like_dir), "show"]) == "CXX=site-g++ CXXSTD=-std=c++17"

    # With mk/local.mk using = : overrides env, still yields to CLI and LOCAL_MK= isolation.
    local_mk.write_text("CXX = site-g++\n", encoding="utf-8")
    assert run_show(["-C", str(sub_dir), "show"]) == "CXX=site-g++ CXXSTD=-std=c++11"
    assert run_show(["-C", str(sub_dir), "show"], {"CXX": "env-g++"}) == "CXX=site-g++ CXXSTD=-std=c++11"
    assert run_show(["-C", str(sub_dir), "show", "CXX=cli-g++"]) == "CXX=cli-g++ CXXSTD=-std=c++11"
    assert (
        run_show(["-C", str(sub_dir), "show", "LOCAL_MK="], {"CXX": "env-g++"})
        == "CXX=env-g++ CXXSTD=-std=c++11"
    )


def test_build_toolchains_disables_local_mk_override(tmp_path: Path) -> None:
    doc = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(tmp_path / "dist"),
        "toolchains": {
            "X-2025.06-SP1": {
                "env": {
                    "VERDI_HOME": str(tmp_path / "verdi"),
                    "VCS_HOME": str(tmp_path / "vcs"),
                }
            }
        },
    }
    proc = subprocess.run(
        [
            sys.executable,
            str(ROOT / "tools" / "build_toolchains.py"),
            "--config",
            json.dumps(doc),
            "--dry-run",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    assert proc.returncode == 0, proc.stderr
    make_lines = [line for line in proc.stdout.splitlines() if line.startswith("DRY-RUN: make ")]
    assert len(make_lines) == 2
    assert all("LOCAL_MK=" in line for line in make_lines), proc.stdout

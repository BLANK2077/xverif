#!/usr/bin/env python3
"""Verify that xcov's hard-coded UCAPI ABI constants match a VCS covdb_user.h."""

from __future__ import annotations

import argparse
import os
import shlex
import subprocess
import sys
from pathlib import Path
from typing import Sequence

CONSTANTS: tuple[tuple[str, str], ...] = (
    # covdbObjTypesT
    ("kNullHandle", "covdbNullHandle"),
    ("kInternal", "covdbInternal"),
    ("kDesignObj", "covdbDesign"),
    ("kIterator", "covdbIterator"),
    ("kContainer", "covdbContainer"),
    ("kMetricObj", "covdbMetric"),
    ("kSourceInstance", "covdbSourceInstance"),
    ("kSourceDefinition", "covdbSourceDefinition"),
    ("kBlock", "covdbBlock"),
    ("kIntegerValue", "covdbIntegerValue"),
    ("kScalarValue", "covdbScalarValue"),
    ("kVectorValue", "covdbVectorValue"),
    ("kIntervalValue", "covdbIntervalValue"),
    ("kBDDValue", "covdbBDDValue"),
    ("kCrossObj", "covdbCross"),
    ("kSequence", "covdbSequence"),
    ("kAnnotation", "covdbAnnotation"),
    ("kTestObj", "covdbTest"),
    ("kTestName", "covdbTestName"),
    ("kInterval", "covdbInterval"),
    ("kExcludeFile", "covdbExcludeFile"),
    ("kHierFile", "covdbHierFile"),
    ("kEditFile", "covdbEditFile"),
    ("kBDD", "covdbBDD"),
    ("kErrorObj", "covdbError"),
    ("kTable", "covdbTable"),
    ("kValueSet", "covdbValueSet"),
    ("kSBNRange", "covdbSBNRange"),
    ("kTestInfo", "covdbTestInfo"),
    ("kUnionMergedDesign", "covdbUnionMergedDesign"),
    ("kSdcPath", "covdbSdcPath"),
    ("kLastObjEntry", "covdbLastObjEntry"),
    # covdb1To1RelationsT
    ("kIdentity", "covdbIdentity"),
    ("kParent", "covdbParent"),
    ("kDefinition", "covdbDefinition"),
    # covdb1ToManyRelationsT
    ("kObjects", "covdbObjects"),
    ("kMetrics", "covdbMetrics"),
    ("kInstances", "covdbInstances"),
    ("kDefinitions", "covdbDefinitions"),
    ("kAvailableTests", "covdbAvailableTests"),
    ("kComponents", "covdbComponents"),
    # covdbPropertiesT
    ("kName", "covdbName"),
    ("kFullName", "covdbFullName"),
    ("kFileName", "covdbFileName"),
    ("kLineNo", "covdbLineNo"),
    ("kWeight", "covdbWeight"),
    ("kCoverable", "covdbCoverable"),
    ("kDeepCoverable", "covdbDeepCoverable"),
    ("kValue", "covdbValue"),
    ("kValueName", "covdbValueName"),
    ("kType", "covdbType"),
    ("kTypeStr", "covdbTypeStr"),
    ("kCovStatus", "covdbCovStatus"),
    ("kCovCount", "covdbCovCount"),
    ("kCovered", "covdbCovered"),
    ("kDeepCovered", "covdbDeepCovered"),
    ("kExcl", "covdbExcl"),
    ("kScopeName", "covdbScopeName"),
    ("kChecksum", "covdbChecksum"),
    # excludeObjectType
    ("kCovDbElementObject", "CovDbElementObject"),
    ("kBranchVectorObject", "BranchVectorObject"),
    ("kBranchSpecObject", "BranchSpecObject"),
    ("kCondCovContainerImplObject", "CondCovContainerImplObject"),
    ("kExprMonitoredObject", "ExprMonitoredObject"),
    ("kCondSpecDefaultObject", "CondSpecDefaultObject"),
    ("kCondSpecObject", "CondSpecObject"),
    ("kFsmObject", "FsmObject"),
    ("kFsmStateObject", "FsmStateObject"),
    ("kFsmTransitionObject", "FsmTransitionObject"),
    ("kLineStatementObject", "LineStatementObject"),
    ("kLineBasicBlockObject", "LineBasicBlockObject"),
    ("kTglNodeObject", "TglNodeObject"),
    ("kTglVectorObject", "TglVectorObject"),
    ("kTglArrayObject", "TglArrayObject"),
    ("kTglRangeObject", "TglRangeObject"),
    ("kTglRangeSequenceObject", "TglRangeSequenceObject"),
    ("kTglSequenceDynamicallyCreatedObject", "TglSequenceDynamicallyCreatedObject"),
    ("kTglBitDynamicallyCreatedObject", "TglBitDynamicallyCreatedObject"),
    ("kCoverGroupCovDefObject", "CoverGroupCovDefObject"),
    ("kCoverGroupCovInstObject", "CoverGroupCovInstObject"),
    ("kCoverPointCovDefObject", "CoverPointCovDefObject"),
    ("kCoverPointCovInstObject", "CoverPointCovInstObject"),
    ("kCrossPointCovDefObject", "CrossPointCovDefObject"),
    ("kCrossPointCovInstObject", "CrossPointCovInstObject"),
    # covdbCovStatusE
    ("kStatusUnreachable", "covdbStatusUnreachable"),
    ("kStatusIllegal", "covdbStatusIllegal"),
    ("kStatusExcludedAtCompileTime", "covdbStatusExcludedAtCompileTime"),
    ("kStatusCovered", "covdbStatusCovered"),
    ("kStatusCompileTimePruned", "covdbStatusCompileTimePruned"),
    ("kStatusProven", "covdbStatusProven"),
    ("kStatusExcludedAtReportTime", "covdbStatusExcludedAtReportTime"),
    ("kStatusAttempted", "covdbStatusAttempted"),
    ("kStatusPartiallyExcluded", "covdbStatusPartiallyExcluded"),
    ("kStatusPartiallyAttempted", "covdbStatusPartiallyAttempted"),
    # covdbConfigItemT & AssertionType
    ("kConfigExcludeMode", "covdbExcludeMode"),
    ("kAssertionTypeAssert", "ASSERTION_TYPE"),
    ("kAssertionTypeCoverProperty", "COVER_PROPERTY"),
    ("kAssertionTypeCoverSequence", "COVER_SEQUENCE"),
)


def _probe_source() -> str:
    lines = [
        '#include "covdb_user.h"',
        '#include "coverage/ucapi_abi.h"',
        "",
    ]
    for abi_name, vendor_name in CONSTANTS:
        lines.append(
            f'static_assert(xcov::ucapi::{abi_name} == static_cast<int>({vendor_name}), '
            f'"MISMATCH {abi_name} vs {vendor_name}");'
        )
    lines.append("")
    return "\n".join(lines)


def resolve_header_path(vcs_home: str | None, header: str | None) -> Path:
    if header:
        return Path(header)
    base = vcs_home or os.environ.get("VCS_HOME", "")
    if not base:
        raise ValueError("provide --header or --vcs-home (or set VCS_HOME)")
    return Path(base) / "linux64" / "include" / "covdb_user.h"


def check_ucapi_abi(
    *,
    cxx: str,
    header_path: Path,
    xcov_src_dir: Path | None = None,
    cxxflags: str | None = None,
    timeout_sec: float = 30.0,
) -> tuple[bool, str]:
    try:
        compiler = shlex.split(cxx)
        extra_flags = shlex.split(cxxflags) if cxxflags else []
    except ValueError as exc:
        return False, f"invalid compiler/cxxflags syntax: {exc}"
    if not compiler:
        raise ValueError("--cxx must not be empty")
    if not header_path.is_file():
        return False, f"UCAPI header not found: {header_path}"
    src_dir = (
        xcov_src_dir
        if xcov_src_dir is not None
        else Path(__file__).resolve().parents[1] / "src"
    )
    if not (src_dir / "coverage" / "ucapi_abi.h").is_file():
        return False, f"ucapi_abi.h not found under {src_dir}"

    # Compile-time static_assert check (-fsyntax-only) avoids emitting or executing
    # any temporary binary in /tmp, remaining safe on hardened noexec /tmp hosts.
    compile_cmd = [
        *compiler,
        "-std=c++17",
        *extra_flags,
        "-fsyntax-only",
        f"-I{header_path.parent}",
        f"-I{src_dir}",
        "-x",
        "c++",
        "-",
    ]
    try:
        comp = subprocess.run(
            compile_cmd,
            input=_probe_source(),
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
            timeout=timeout_sec,
        )
    except subprocess.TimeoutExpired:
        return False, f"UCAPI ABI compile-time probe timed out after {timeout_sec:g}s"
    except OSError as exc:
        return False, f"cannot execute compiler {compiler[0]!r}: {exc}"
    if comp.returncode == 0:
        return True, f"UCAPI_ABI_OK checked={len(CONSTANTS)}"
    details = "\n".join(
        part.strip() for part in (comp.stdout, comp.stderr) if part.strip()
    )
    if "MISMATCH " in details:
        return False, (
            f"UCAPI ABI constant mismatch against {header_path.name}. "
            "Adapt xcov/src/coverage/ucapi_abi.h (or provide a per-version patch/source_dir) "
            "before building xcov for this VCS version:\n"
            f"{details}"
        )
    return False, (
        f"UCAPI ABI probe failed to compile against {header_path.name}. "
        "Target VCS covdb_user.h may have renamed/removed enum symbols "
        "and requires source adaptation in xcov/src/coverage/ucapi_abi.h:\n"
        f"{details}"
    )


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Verify xcov/src/coverage/ucapi_abi.h constants against a VCS "
            "covdb_user.h at compile time without running EDA tools, acquiring a license, "
            "or executing binaries in /tmp."
        )
    )
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--cxxflags", default="")
    parser.add_argument("--vcs-home", default="")
    parser.add_argument("--header", default="")
    parser.add_argument("--xcov-src-dir", default="")
    ns = parser.parse_args(argv)
    try:
        header_path = resolve_header_path(ns.vcs_home or None, ns.header or None)
        ok, message = check_ucapi_abi(
            cxx=ns.cxx,
            header_path=header_path,
            xcov_src_dir=Path(ns.xcov_src_dir) if ns.xcov_src_dir else None,
            cxxflags=ns.cxxflags or None,
        )
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    print(message, file=(sys.stdout if ok else sys.stderr))
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())

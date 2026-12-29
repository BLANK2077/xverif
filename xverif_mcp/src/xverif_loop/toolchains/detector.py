"""Zero-EDA read-only version detection for daidir, FSDB/VF, and VDB inputs."""

from __future__ import annotations

from dataclasses import dataclass
import gzip
import os
from pathlib import Path
import re
import shutil
import subprocess
from typing import Any

_SYNOPSYS_VER_RE = re.compile(
    r"\b([A-Za-z]-20[0-9]{2}\.[0-9]{2}(?:-[A-Za-z0-9._-]+)?)\b"
)
_NUMERIC_VER_RE = re.compile(
    r"\b(20[0-9]{2}\.[0-9]{2}(?:-[A-Za-z0-9._-]+)?)\b"
)
_KDB_ASSIGN_RE = re.compile(r"^\s*(VCS_HOME|VERDI_HOME)\s*=\s*(.+?)\s*$")
_COMPILER_LOG_VERDI_RE = re.compile(r"btIdent\s+Verdi_([A-Za-z0-9._-]+)")
_FSDB_SIM_VCS_RE = re.compile(
    rb"Chronologic Simulation VCS Release\s+([A-Za-z0-9._-]+)"
)
_FSDB_DUMPER_VERDI_RE = re.compile(
    rb"FSDB Dumper[^\x00\r\n]{0,160}?Release\s+Verdi_([A-Za-z0-9._-]+)"
)
_FSDB_HEADER_VERDI_RE = re.compile(
    rb"(?:^|\x00)Verdi_([A-Za-z0-9._-]+)(?:\x00|$)"
)
_FSDB_PATH_VCS_RE = re.compile(r"/vcs/([^/\s\"']+)")
_FSDB_PATH_VERDI_RE = re.compile(r"/verdi/([^/\s\"']+)")
_VF_FILE_LINE_RE = re.compile(r"^\s*File\d+\s*=\s*(.+?)\s*$")
_VCM_UCAPI_PATCH_RE = re.compile(
    r"<ucapi_version\b[^>]*\bpatch_str\s*=\s*\"([^\"]+)\""
)

_FSDB_HEADER_READ_BYTES = 16384
_MAX_KDB_FILE_BYTES = 65536
_MAX_TEXT_SCAN_BYTES = 524288
_MAX_VF_DEPTH = 4
_UNKNOWN_TOKENS = frozenset({"unknown", "unspecified", "none", "null", "n/a"})


@dataclass(frozen=True)
class DetectedVersionInfo:
    source_kind: str
    path: str | None
    vcs_version: str | None = None
    verdi_version: str | None = None
    vcs_source: str | None = None
    verdi_source: str | None = None
    resolved_fsdb_path: str | None = None
    embedded_vcs_home: str | None = None
    embedded_verdi_home: str | None = None
    exists: bool = True
    notes: tuple[str, ...] = ()

    def to_public_dict(self) -> dict[str, Any]:
        out: dict[str, Any] = {
            "source_kind": self.source_kind,
            "vcs_version": self.vcs_version,
            "verdi_version": self.verdi_version,
        }
        if self.vcs_source:
            out["vcs_source"] = self.vcs_source
        if self.verdi_source:
            out["verdi_source"] = self.verdi_source
        if self.resolved_fsdb_path:
            out["resolved_fsdb_name"] = os.path.basename(self.resolved_fsdb_path)
        if self.notes:
            out["notes"] = list(self.notes)
        return out


def normalize_version(raw: str | None) -> str | None:
    """Normalize Synopsys release tags (strip Verdi_ prefix and _Full64 suffix)."""
    if raw is None:
        return None
    text = raw.strip()
    if not text or text.lower() in _UNKNOWN_TOKENS:
        return None
    text = re.sub(r"^(?:Verdi_|verdi_|VCS_|vcs_)", "", text)
    text = re.sub(r"(?:_Full64|_full64|_64|_32)$", "", text)
    text = text.strip(" ,;:\r\n\t")
    if not text or text.lower() in _UNKNOWN_TOKENS:
        return None
    return text


def _version_from_install_path(path_text: str | None) -> str | None:
    if not path_text:
        return None
    cleaned = path_text.strip().rstrip("/")
    match = _SYNOPSYS_VER_RE.search(cleaned)
    if match:
        return normalize_version(match.group(1))
    num = _NUMERIC_VER_RE.search(cleaned)
    if num:
        return normalize_version(num.group(1))
    return None


def _read_bounded_text(path: Path, max_bytes: int = _MAX_TEXT_SCAN_BYTES) -> str | None:
    try:
        with path.open("rb") as fh:
            data = fh.read(max_bytes)
        return data.decode("utf-8", errors="replace")
    except OSError:
        return None


def detect_daidir_version(daidir: str | os.PathLike[str]) -> DetectedVersionInfo:
    """Extract VCS and Verdi versions from a VCS daidir directory without EDA tools."""
    root = Path(os.path.abspath(os.path.expanduser(os.fspath(daidir))))
    if not root.exists():
        return DetectedVersionInfo(
            source_kind="daidir",
            path=str(root),
            exists=False,
            notes=("daidir_not_found",),
        )
    if not root.is_dir():
        return DetectedVersionInfo(
            source_kind="daidir",
            path=str(root),
            exists=True,
            notes=("daidir_not_directory",),
        )

    vcs_version: str | None = None
    vcs_source: str | None = None
    verdi_version: str | None = None
    verdi_source: str | None = None
    embedded_vcs_home: str | None = None
    embedded_verdi_home: str | None = None
    notes: list[str] = []

    # 1. debug_dump/.version -> authoritative VCS release string
    debug_version_file = root / "debug_dump" / ".version"
    if debug_version_file.is_file():
        text = _read_bounded_text(debug_version_file, 4096)
        if text:
            for line in text.splitlines():
                candidate = normalize_version(line)
                if candidate:
                    vcs_version = candidate
                    vcs_source = "debug_dump/.version"
                    break

    # 2. kdbresolverLog/compiler.log -> authoritative Verdi KDB resolver release string
    compiler_log = root / "kdbresolverLog" / "compiler.log"
    if compiler_log.is_file():
        text = _read_bounded_text(compiler_log, 16384)
        if text:
            match = _COMPILER_LOG_VERDI_RE.search(text)
            if match:
                candidate = normalize_version(match.group(1))
                if candidate:
                    verdi_version = candidate
                    verdi_source = "kdbresolverLog/compiler.log"

    # 3. <daidir>/*.kdb -> plain-text INI with VCS_HOME and VERDI_HOME
    try:
        kdb_files = sorted(
            p for p in root.glob("*.kdb") if p.is_file()
        )
    except OSError:
        kdb_files = []
    for kdb_path in kdb_files:
        text = _read_bounded_text(kdb_path, _MAX_KDB_FILE_BYTES)
        if not text:
            continue
        for line in text.splitlines():
            m = _KDB_ASSIGN_RE.match(line)
            if not m:
                continue
            key, val = m.group(1), m.group(2).strip()
            if key == "VCS_HOME" and not embedded_vcs_home:
                embedded_vcs_home = val
                if not vcs_version:
                    cand = _version_from_install_path(val)
                    if cand:
                        vcs_version = cand
                        vcs_source = f"{kdb_path.name}:VCS_HOME"
            elif key == "VERDI_HOME" and not embedded_verdi_home:
                embedded_verdi_home = val
                if not verdi_version:
                    cand = _version_from_install_path(val)
                    if cand:
                        verdi_version = cand
                        verdi_source = f"{kdb_path.name}:VERDI_HOME"
        if vcs_version and verdi_version:
            break

    # 4. Fallbacks for non-KDB daidirs (.vcs.timestamp, turbo.log, external_functions)
    if not vcs_version or not verdi_version:
        for rel in (".vcs.timestamp", "kdbresolverLog/turbo.log", "external_functions"):
            probe = root / rel
            if not probe.is_file():
                continue
            text = _read_bounded_text(probe, _MAX_TEXT_SCAN_BYTES)
            if not text:
                continue
            if not vcs_version:
                m = _FSDB_PATH_VCS_RE.search(text)
                if m:
                    cand = _version_from_install_path(m.group(1)) or normalize_version(
                        m.group(1)
                    )
                    if cand:
                        vcs_version = cand
                        vcs_source = rel
            if not verdi_version:
                m = _FSDB_PATH_VERDI_RE.search(text)
                if m:
                    cand = _version_from_install_path(m.group(1)) or normalize_version(
                        m.group(1)
                    )
                    if cand:
                        verdi_version = cand
                        verdi_source = rel
            if vcs_version and verdi_version:
                break

    if not vcs_version and not verdi_version:
        notes.append("daidir_version_not_found")

    return DetectedVersionInfo(
        source_kind="daidir",
        path=str(root),
        vcs_version=vcs_version,
        verdi_version=verdi_version,
        vcs_source=vcs_source,
        verdi_source=verdi_source,
        embedded_vcs_home=embedded_vcs_home,
        embedded_verdi_home=embedded_verdi_home,
        exists=True,
        notes=tuple(notes),
    )


def _is_vf_file(path: Path, head: bytes) -> bool:
    if path.suffix.lower() == ".vf":
        return True
    prefix = head[:128]
    return b"@FSDB rc file" in prefix or b"[VRTL_FILE_HEADER]" in prefix


def _resolve_first_vf_member(
    vf_path: Path,
    *,
    depth: int = 0,
    visited: set[Path] | None = None,
) -> tuple[Path | None, list[str]]:
    notes: list[str] = []
    if depth > _MAX_VF_DEPTH:
        return None, ["vf_max_depth_exceeded"]
    seen = set() if visited is None else set(visited)
    real_vf = vf_path.resolve()
    if real_vf in seen:
        return None, ["vf_cycle_detected"]
    seen.add(real_vf)
    text = _read_bounded_text(vf_path, 65536)
    if not text:
        return None, ["vf_unreadable"]
    candidates: list[Path] = []
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        m = _VF_FILE_LINE_RE.match(stripped)
        if not m:
            continue
        raw_target = m.group(1).strip().strip('"').strip("'")
        if not raw_target:
            continue
        candidate = Path(os.path.expanduser(raw_target))
        if not candidate.is_absolute():
            candidate = vf_path.parent / candidate
        candidates.append(candidate)
    if not candidates:
        return None, ["vf_no_member_files"]
    for candidate in candidates:
        if not candidate.is_file():
            continue
        try:
            with candidate.open("rb") as fh:
                head = fh.read(128)
        except OSError:
            continue
        if _is_vf_file(candidate, head):
            resolved, sub_notes = _resolve_first_vf_member(
                candidate,
                depth=depth + 1,
                visited=seen,
            )
            notes.extend(sub_notes)
            if resolved is not None:
                return resolved, notes
            continue
        return candidate, notes
    return None, ["vf_members_missing"]


def detect_fsdb_version(fsdb_or_vf: str | os.PathLike[str]) -> DetectedVersionInfo:
    """Extract VCS and Verdi versions from an FSDB or virtual FSDB (.vf) header."""
    target = Path(os.path.abspath(os.path.expanduser(os.fspath(fsdb_or_vf))))
    if not target.exists():
        return DetectedVersionInfo(
            source_kind="vf" if target.suffix.lower() == ".vf" else "fsdb",
            path=str(target),
            exists=False,
            notes=("fsdb_not_found",),
        )
    if not target.is_file():
        return DetectedVersionInfo(
            source_kind="vf" if target.suffix.lower() == ".vf" else "fsdb",
            path=str(target),
            exists=True,
            notes=("fsdb_not_file",),
        )

    try:
        with target.open("rb") as fh:
            head = fh.read(_FSDB_HEADER_READ_BYTES)
    except OSError:
        return DetectedVersionInfo(
            source_kind="fsdb",
            path=str(target),
            exists=True,
            notes=("fsdb_unreadable",),
        )

    source_kind = "fsdb"
    resolved_fsdb: Path = target
    notes: list[str] = []

    if _is_vf_file(target, head):
        source_kind = "vf"
        member, vf_notes = _resolve_first_vf_member(target)
        notes.extend(vf_notes)
        if member is None:
            return DetectedVersionInfo(
                source_kind="vf",
                path=str(target),
                exists=True,
                notes=tuple(notes),
            )
        resolved_fsdb = member
        try:
            with resolved_fsdb.open("rb") as fh:
                head = fh.read(_FSDB_HEADER_READ_BYTES)
        except OSError:
            notes.append("vf_member_unreadable")
            return DetectedVersionInfo(
                source_kind="vf",
                path=str(target),
                resolved_fsdb_path=str(resolved_fsdb),
                exists=True,
                notes=tuple(notes),
            )

    vcs_version: str | None = None
    vcs_source: str | None = None
    verdi_version: str | None = None
    verdi_source: str | None = None

    sim_match = _FSDB_SIM_VCS_RE.search(head)
    if sim_match:
        cand = normalize_version(sim_match.group(1).decode("ascii", errors="ignore"))
        if cand:
            vcs_version = cand
            vcs_source = "fsdb_header:simulator"

    dumper_match = _FSDB_DUMPER_VERDI_RE.search(head)
    if dumper_match:
        cand = normalize_version(dumper_match.group(1).decode("ascii", errors="ignore"))
        if cand:
            verdi_version = cand
            verdi_source = "fsdb_header:dumper"

    if not verdi_version:
        rel_match = _FSDB_HEADER_VERDI_RE.search(head)
        if rel_match:
            cand = normalize_version(rel_match.group(1).decode("ascii", errors="ignore"))
            if cand:
                verdi_version = cand
                verdi_source = "fsdb_header:release"

    if not vcs_version and not verdi_version:
        notes.append("fsdb_version_not_found")

    return DetectedVersionInfo(
        source_kind=source_kind,
        path=str(target),
        vcs_version=vcs_version,
        verdi_version=verdi_version,
        vcs_source=vcs_source,
        verdi_source=verdi_source,
        resolved_fsdb_path=str(resolved_fsdb) if source_kind == "vf" else None,
        exists=True,
        notes=tuple(notes),
    )


def _decompress_vdb_xml(raw: bytes) -> str | None:
    if not raw:
        return None
    if raw[:4] == b"\x28\xb5\x2f\xfd":
        try:
            from compression import zstd as stdlib_zstd  # type: ignore[import-not-found]

            return stdlib_zstd.decompress(raw).decode("utf-8", errors="replace")
        except Exception:
            pass
        try:
            import zstandard  # type: ignore[import-not-found]

            return zstandard.ZstdDecompressor().decompress(raw).decode(
                "utf-8", errors="replace"
            )
        except Exception:
            pass
        zstd_bin = shutil.which("zstd")
        if zstd_bin:
            proc = subprocess.run(
                [zstd_bin, "-dc"],
                input=raw,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
                timeout=5.0,
            )
            if proc.returncode == 0:
                return proc.stdout.decode("utf-8", errors="replace")
        return None
    if raw[:2] == b"\x1f\x8b":
        try:
            return gzip.decompress(raw).decode("utf-8", errors="replace")
        except OSError:
            return None
    return raw.decode("utf-8", errors="replace")


def detect_vdb_version(vdb: str | os.PathLike[str]) -> DetectedVersionInfo:
    """Extract VCS version from a VDB directory without calling UCAPI/URG."""
    root = Path(os.path.abspath(os.path.expanduser(os.fspath(vdb))))
    if not root.exists():
        return DetectedVersionInfo(
            source_kind="vdb",
            path=str(root),
            exists=False,
            notes=("vdb_not_found",),
        )
    if not root.is_dir():
        return DetectedVersionInfo(
            source_kind="vdb",
            path=str(root),
            exists=True,
            notes=("vdb_not_directory",),
        )

    vcs_version: str | None = None
    vcs_source: str | None = None
    notes: list[str] = []

    vdb_ver_file = root / ".vdb_version"
    if vdb_ver_file.is_file():
        text = _read_bounded_text(vdb_ver_file, 1024)
        if text:
            for line in text.splitlines():
                cand = normalize_version(line)
                if cand:
                    vcs_version = cand
                    vcs_source = ".vdb_version"
                    break

    if not vcs_version:
        vcm_args = root / "snps" / "coverage" / "db" / "auxiliary" / "vcmArguments.xml"
        if vcm_args.is_file():
            try:
                raw = vcm_args.read_bytes()[: 2 * 1024 * 1024]
            except OSError:
                raw = b""
            xml_text = _decompress_vdb_xml(raw)
            if xml_text:
                m = _VCM_UCAPI_PATCH_RE.search(xml_text)
                if m:
                    cand = normalize_version(m.group(1))
                    if cand:
                        vcs_version = cand
                        vcs_source = "vcmArguments.xml"
            else:
                notes.append("vcm_arguments_decompress_unavailable")

    if not vcs_version:
        notes.append("vdb_version_missing")

    return DetectedVersionInfo(
        source_kind="vdb",
        path=str(root),
        vcs_version=vcs_version,
        verdi_version=None,
        vcs_source=vcs_source,
        verdi_source=None,
        exists=True,
        notes=tuple(notes),
    )

"""Zero-EDA read-only version detection for daidir, FSDB/VF, and VDB inputs."""

from __future__ import annotations

from dataclasses import dataclass
import gzip
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
from typing import Any

_SYNOPSYS_VER_RE = re.compile(
    r"(?<![A-Za-z0-9])([A-Za-z]-20[0-9]{2}\.[0-9]{2}(?:-[A-Za-z0-9._-]+)?)(?![A-Za-z0-9])"
)
_NUMERIC_VER_RE = re.compile(
    r"(?<![A-Za-z0-9])(20[0-9]{2}\.[0-9]{2}(?:-[A-Za-z0-9._-]+)?)(?![A-Za-z0-9])"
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
_PATH_VCS_PATTERNS = (
    re.compile(r"/vcs(?:[-_]?mx)?/([^/\s\"']+)", re.IGNORECASE),
    re.compile(r"/vcs(?:[-_]?mx)?[-_]([^/\s\"']+)", re.IGNORECASE),
)
_PATH_VERDI_PATTERNS = (
    re.compile(r"/verdi\d*/([^/\s\"']+)", re.IGNORECASE),
    re.compile(r"/verdi\d*[-_]([^/\s\"']+)", re.IGNORECASE),
)
_VF_FILE_LINE_RE = re.compile(r"^\s*File\d+\s*=\s*(.+?)\s*$", re.IGNORECASE)
_VCM_UCAPI_PATCH_RE = re.compile(
    r"<ucapi_version\b[^>]*\bpatch_str\s*=\s*\"([^\"]+)\""
)

_FSDB_HEADER_READ_BYTES = 32768
_MAX_KDB_FILE_BYTES = 65536
_MAX_VF_FILE_BYTES = 262144
_MAX_VF_CANDIDATES = 16
_MAX_TEXT_SCAN_BYTES = 524288
_MAX_VCM_RAW_BYTES = 2 * 1024 * 1024
_MAX_VCM_DECOMPRESSED_BYTES = 8 * 1024 * 1024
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
    """Normalize Synopsys release tags (strip Verdi_/VCS_ prefix and platform suffixes)."""
    if raw is None:
        return None
    text = raw.strip()
    if not text or text.lower() in _UNKNOWN_TOKENS:
        return None
    text = re.sub(r"^(?:Verdi_|verdi_|VCS_|vcs_)", "", text)
    text = re.sub(
        r"(?:_(?:full64|linux64|amd64|x86_64|64|32))+$",
        "",
        text,
        flags=re.IGNORECASE,
    )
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


def _version_from_version_file_line(line: str) -> str | None:
    """Extract a validated Synopsys version from a .version / .vdb_version line."""
    stripped = line.strip()
    if not stripped or stripped.startswith("#"):
        return None
    stripped = re.sub(r"^(?:version|release)\s*[:=]\s*", "", stripped, flags=re.IGNORECASE)
    extracted = _version_from_install_path(stripped)
    if extracted:
        return extracted
    return None


def _version_from_log_paths(text: str, patterns: tuple[re.Pattern[str], ...]) -> str | None:
    for pattern in patterns:
        for match in pattern.finditer(text):
            cand = _version_from_install_path(match.group(1))
            if cand:
                return cand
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
                candidate = _version_from_version_file_line(line)
                if candidate:
                    vcs_version = candidate
                    vcs_source = "debug_dump/.version"
                    break

    # 2. kdbresolverLog/compiler.log -> authoritative Verdi KDB resolver release string
    compiler_log = root / "kdbresolverLog" / "compiler.log"
    if compiler_log.is_file():
        text = _read_bounded_text(compiler_log, _MAX_TEXT_SCAN_BYTES)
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
                cand = _version_from_log_paths(text, _PATH_VCS_PATTERNS)
                if cand:
                    vcs_version = cand
                    vcs_source = rel
            if not verdi_version:
                cand = _version_from_log_paths(text, _PATH_VERDI_PATTERNS)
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


def _strip_vf_target(raw: str) -> str:
    text = raw.strip()
    if text.startswith('"'):
        end = text.find('"', 1)
        if end != -1:
            return text[1:end].strip()
    if text.startswith("'"):
        end = text.find("'", 1)
        if end != -1:
            return text[1:end].strip()
    # Strip trailing unquoted '#' comment
    if "#" in text:
        text = text.split("#", 1)[0].strip()
    return text.strip('"').strip("'")


def _resolve_vf_members(
    vf_path: Path,
    *,
    depth: int = 0,
    visited: set[Path] | None = None,
    limit: int = _MAX_VF_CANDIDATES,
) -> tuple[list[Path], list[str]]:
    notes: list[str] = []
    if depth > _MAX_VF_DEPTH:
        return [], ["vf_max_depth_exceeded"]
    seen = set() if visited is None else set(visited)
    try:
        real_vf = vf_path.resolve(strict=True)
    except (OSError, RuntimeError):
        return [], ["vf_unresolvable"]
    if real_vf in seen:
        return [], ["vf_cycle_detected"]
    seen.add(real_vf)
    text = _read_bounded_text(vf_path, _MAX_VF_FILE_BYTES)
    if not text:
        return [], ["vf_unreadable"]
    candidates: list[Path] = []
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        m = _VF_FILE_LINE_RE.match(stripped)
        if not m:
            continue
        raw_target = _strip_vf_target(m.group(1))
        if not raw_target:
            continue
        candidate = Path(os.path.expanduser(raw_target))
        if not candidate.is_absolute():
            candidate = vf_path.parent / candidate
        candidates.append(candidate)
    if not candidates:
        return [], ["vf_no_member_files"]

    leaves: list[Path] = []
    for candidate in candidates:
        if len(leaves) >= limit:
            break
        if not candidate.is_file():
            continue
        try:
            with candidate.open("rb") as fh:
                head = fh.read(128)
        except OSError:
            continue
        if _is_vf_file(candidate, head):
            sub_leaves, sub_notes = _resolve_vf_members(
                candidate,
                depth=depth + 1,
                visited=seen,
                limit=limit - len(leaves),
            )
            notes.extend(sub_notes)
            leaves.extend(sub_leaves)
            continue
        leaves.append(candidate)
    if not leaves:
        if not notes:
            notes.append("vf_members_missing")
        return [], notes
    return leaves, notes


def _parse_fsdb_header_versions(
    head: bytes,
) -> tuple[str | None, str | None, str | None, str | None]:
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

    return vcs_version, vcs_source, verdi_version, verdi_source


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
    vcs_version: str | None = None
    vcs_source: str | None = None
    verdi_version: str | None = None
    verdi_source: str | None = None

    if _is_vf_file(target, head):
        source_kind = "vf"
        members, vf_notes = _resolve_vf_members(target)
        notes.extend(vf_notes)
        if not members:
            return DetectedVersionInfo(
                source_kind="vf",
                path=str(target),
                exists=True,
                notes=tuple(notes),
            )
        first_readable: Path | None = None
        for member in members:
            try:
                with member.open("rb") as fh:
                    member_head = fh.read(_FSDB_HEADER_READ_BYTES)
            except OSError:
                continue
            if first_readable is None:
                first_readable = member
            mvcs, mvcs_src, mverdi, mverdi_src = _parse_fsdb_header_versions(member_head)
            if mvcs or mverdi:
                resolved_fsdb = member
                vcs_version, vcs_source = mvcs, mvcs_src
                verdi_version, verdi_source = mverdi, mverdi_src
                break
        if first_readable is None:
            notes.append("vf_member_unreadable")
            return DetectedVersionInfo(
                source_kind="vf",
                path=str(target),
                resolved_fsdb_path=str(members[0]),
                exists=True,
                notes=tuple(notes),
            )
        if not vcs_version and not verdi_version:
            resolved_fsdb = first_readable
    else:
        vcs_version, vcs_source, verdi_version, verdi_source = _parse_fsdb_header_versions(head)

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


def _run_bounded_zstd_cli(zstd_bin: str, raw: bytes) -> str | None:
    """Decompress zstd via CLI while bounding output bytes to avoid RAM amplification."""
    try:
        proc = subprocess.Popen(
            [zstd_bin, "-dc"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        )
    except OSError:
        return None
    assert proc.stdin is not None and proc.stdout is not None
    chunks: list[bytes] = []
    remaining = _MAX_VCM_DECOMPRESSED_BYTES
    truncated = False
    try:
        # Feed input in a helper thread so large outputs cannot deadlock the pipe.
        import threading

        def _writer() -> None:
            try:
                proc.stdin.write(raw)
                proc.stdin.close()
            except OSError:
                pass

        writer_thread = threading.Thread(target=_writer, daemon=True)
        writer_thread.start()
        while remaining > 0:
            chunk = proc.stdout.read(min(65536, remaining))
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        if remaining == 0:
            extra = proc.stdout.read(1)
            if extra:
                truncated = True
        proc.stdout.close()
        if truncated:
            proc.terminate()
            try:
                proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=2.0)
        else:
            proc.wait(timeout=5.0)
        writer_thread.join(timeout=1.0)
    except (OSError, subprocess.SubprocessError):
        try:
            proc.kill()
            proc.wait(timeout=2.0)
        except (OSError, subprocess.SubprocessError):
            pass
        return None
    if not truncated and proc.returncode != 0:
        return None
    return b"".join(chunks).decode("utf-8", errors="replace")


def _decompress_vdb_xml(raw: bytes) -> str | None:
    if not raw:
        return None
    if raw[:4] == b"\x28\xb5\x2f\xfd":
        try:
            from compression import zstd as stdlib_zstd  # type: ignore[import-not-found]

            data = stdlib_zstd.ZstdDecompressor().decompress(
                raw, max_length=_MAX_VCM_DECOMPRESSED_BYTES
            )
            return data.decode("utf-8", errors="replace")
        except Exception:
            pass
        try:
            import zstandard  # type: ignore[import-not-found]

            with zstandard.ZstdDecompressor().stream_reader(io.BytesIO(raw)) as reader:
                data = reader.read(_MAX_VCM_DECOMPRESSED_BYTES)
            return data.decode("utf-8", errors="replace")
        except Exception:
            pass
        zstd_bin = shutil.which("zstd")
        if zstd_bin:
            return _run_bounded_zstd_cli(zstd_bin, raw)
        return None
    if raw[:2] == b"\x1f\x8b":
        try:
            with gzip.GzipFile(fileobj=io.BytesIO(raw)) as gz:
                data = gz.read(_MAX_VCM_DECOMPRESSED_BYTES)
            return data.decode("utf-8", errors="replace")
        except (OSError, EOFError):
            return None
    return raw[:_MAX_VCM_DECOMPRESSED_BYTES].decode("utf-8", errors="replace")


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
                cand = _version_from_version_file_line(line)
                if cand:
                    vcs_version = cand
                    vcs_source = ".vdb_version"
                    break

    if not vcs_version:
        vcm_args = root / "snps" / "coverage" / "db" / "auxiliary" / "vcmArguments.xml"
        if vcm_args.is_file():
            raw: bytes | None = None
            try:
                size = vcm_args.stat().st_size
                if size > _MAX_VCM_RAW_BYTES:
                    notes.append("vcm_arguments_too_large")
                else:
                    with vcm_args.open("rb") as fh:
                        raw = fh.read(_MAX_VCM_RAW_BYTES)
            except OSError:
                raw = None
            if raw is not None:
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

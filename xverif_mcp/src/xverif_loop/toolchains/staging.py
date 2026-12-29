"""Safe isolated source staging and patch application for multi-version builds."""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
from typing import Iterable

_PATCH_HEADER_RE = re.compile(r"^(?:---|\+\+\+)\s+(.+?)(?:\t.*)?$")
_DIFF_GIT_PREFIX = "diff --git "
_RENAME_COPY_RE = re.compile(r"^(?:rename|copy)\s+(?:from|to)\s+(.+)$")
_HUNK_HEADER_RE = re.compile(
    r"^@@\s+-\d+(?:,(\d+))?\s+\+\d+(?:,(\d+))?\s+@@"
)
_MODE_HEADER_RE = re.compile(
    r"^(?:new file mode|deleted file mode|old mode|new mode)\s+([0-7]+)\s*$"
)
_INDEX_MODE_RE = re.compile(
    r"^index\s+[0-9a-fA-F]+\.\.[0-9a-fA-F]+\s+([0-7]+)\s*$"
)

_TOP_LEVEL_COPY_DIRS = ("mk", "xdebug", "xcov")
_TOP_LEVEL_OPTIONAL_DIRS = ("tools",)
_SKIP_DIR_NAMES = frozenset({
    ".git",
    ".pytest_cache",
    "__pycache__",
    "testdata",
    "fixtures",
})
_SKIP_SUFFIXES = (".o", ".d", ".gcda", ".gcno", ".pyc")
_SKIP_REL_PATHS = frozenset({
    "xdebug/xdebug",
    "xdebug/libexec",
    "xdebug/build",
    "xdebug/tmp",
    "xcov/bin",
    "xcov/build",
    "xcov/tmp",
})


class UnsafePatchError(ValueError):
    """Raised when a patch file attempts path traversal, absolute paths, or symlink tricks."""


def _unquote_patch_token(raw: str) -> str:
    token = raw.strip()
    if len(token) >= 2 and token[0] == '"' and token[-1] == '"':
        token = token[1:-1]
    return token


def _validate_octal_mode(raw_mode: str, line: str) -> None:
    try:
        mode = int(raw_mode, 8)
    except ValueError as exc:
        raise UnsafePatchError(f"patch contains invalid file mode: {line!r}") from exc
    file_type = mode & 0o170000
    # Only regular files (S_IFREG = 0100000) are permitted; block symlinks (0120000),
    # gitlinks/submodules (0160000), and any special modes regardless of leading zeros.
    if file_type != 0o100000:
        raise UnsafePatchError(
            f"patch must only touch regular files (mode 100xxx), rejected mode {raw_mode!r}"
        )


def _split_diff_git_paths(line: str) -> tuple[str, str]:
    rest = line[len(_DIFF_GIT_PREFIX):].strip()
    if rest.startswith('"'):
        end_a = rest.find('"', 1)
        while end_a != -1 and rest[end_a - 1] == "\\":
            end_a = rest.find('"', end_a + 1)
        if end_a == -1:
            raise UnsafePatchError(f"malformed quoted diff --git header: {line!r}")
        return rest[: end_a + 1], rest[end_a + 1 :].strip()
    if " b/" in rest:
        idx = rest.rfind(" b/")
        return rest[:idx], rest[idx + 1 :]
    parts = rest.split()
    if len(parts) < 2:
        raise UnsafePatchError(f"malformed diff --git header: {line!r}")
    return parts[0], parts[1]


def _validate_single_patch_path(raw_path: str, *, strip_p1: bool) -> None:
    token = _unquote_patch_token(raw_path)
    if not token or token == "/dev/null":
        return
    if "\x00" in token:
        raise UnsafePatchError("patch contains NUL byte in file path")
    if "\\" in token:
        raise UnsafePatchError(f"patch path must not contain backslashes: {token!r}")
    if token.startswith("/"):
        raise UnsafePatchError(f"patch must not use absolute paths: {token!r}")
    candidates = [token]
    if strip_p1 and "/" in token:
        # git apply default -p1 strips ANY first path component (not just a/ or b/).
        candidates.append(token.split("/", 1)[1])
    for cand in candidates:
        if not cand:
            raise UnsafePatchError(f"patch path is empty after -p1 strip: {raw_path!r}")
        if cand.startswith("/"):
            raise UnsafePatchError(f"patch must not resolve to an absolute path: {raw_path!r}")
        if any(part == ".." for part in cand.split("/")):
            raise UnsafePatchError(f"patch must not contain '..' path traversal: {raw_path!r}")


def validate_patch_content(patch_text: str) -> None:
    """Validate that a unified/git diff touches only regular relative files inside staging root."""
    old_rem = 0
    new_rem = 0
    for line in patch_text.splitlines():
        if old_rem > 0 or new_rem > 0:
            if (line.startswith(" ") or line == "") and old_rem > 0 and new_rem > 0:
                old_rem -= 1
                new_rem -= 1
                continue
            if line.startswith("-") and old_rem > 0:
                old_rem -= 1
                continue
            if line.startswith("+") and new_rem > 0:
                new_rem -= 1
                continue
            if line.startswith("\\"):
                continue
            # Line does not match remaining hunk counts -> exit hunk and validate as header.
            old_rem = 0
            new_rem = 0

        m_hunk = _HUNK_HEADER_RE.match(line)
        if m_hunk:
            old_rem = int(m_hunk.group(1)) if m_hunk.group(1) is not None else 1
            new_rem = int(m_hunk.group(2)) if m_hunk.group(2) is not None else 1
            continue
        m_mode = _MODE_HEADER_RE.match(line) or _INDEX_MODE_RE.match(line)
        if m_mode:
            _validate_octal_mode(m_mode.group(1), line)
            continue
        if line.startswith(_DIFF_GIT_PREFIX):
            a_path, b_path = _split_diff_git_paths(line)
            _validate_single_patch_path(a_path, strip_p1=True)
            _validate_single_patch_path(b_path, strip_p1=True)
            continue
        m_hdr = _PATCH_HEADER_RE.match(line)
        if m_hdr:
            _validate_single_patch_path(m_hdr.group(1), strip_p1=True)
            continue
        m_rc = _RENAME_COPY_RE.match(line)
        if m_rc:
            _validate_single_patch_path(m_rc.group(1), strip_p1=False)
            continue


def _make_ignore_func(source_root: Path):
    root_resolved = source_root.resolve()

    def _ignore(directory: str, names: list[str]) -> set[str]:
        ignored: set[str] = set()
        dir_path = Path(directory).resolve()
        try:
            rel_dir = dir_path.relative_to(root_resolved)
        except ValueError:
            rel_dir = Path(".")
        for name in names:
            if name in _SKIP_DIR_NAMES or any(name.endswith(s) for s in _SKIP_SUFFIXES):
                ignored.add(name)
                continue
            rel = (rel_dir / name).as_posix()
            if rel.startswith("./"):
                rel = rel[2:]
            if rel in _SKIP_REL_PATHS:
                ignored.add(name)
        return ignored

    return _ignore


def copy_staging_tree(
    source_dir: Path,
    dest_dir: Path,
    *,
    dirs: Iterable[str] = (*_TOP_LEVEL_COPY_DIRS, *_TOP_LEVEL_OPTIONAL_DIRS),
) -> None:
    """Copy buildable source directories into an isolated staging root without build artifacts."""
    dest_dir.mkdir(parents=True, exist_ok=True)
    makefile = source_dir / "Makefile"
    if makefile.is_file():
        shutil.copy2(makefile, dest_dir / "Makefile")
    ignore_fn = _make_ignore_func(source_dir)
    for rel_dir in dirs:
        src = source_dir / rel_dir
        if src.is_dir():
            shutil.copytree(src, dest_dir / rel_dir, ignore=ignore_fn, symlinks=True)


def _collect_symlinks(root: Path) -> set[str]:
    found: set[str] = set()
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        for name in (*dirnames, *filenames):
            full = Path(dirpath) / name
            if full.is_symlink():
                try:
                    found.add(full.relative_to(root).as_posix())
                except ValueError:
                    found.add(str(full))
    return found


def apply_patch_safely(patch_file: Path, dest_dir: Path) -> str:
    """Validate and apply a patch strictly inside dest_dir without --unsafe-paths."""
    if not patch_file.is_file():
        raise RuntimeError(f"patch file not found: {patch_file}")
    patch_bytes = patch_file.read_bytes()
    patch_sha256 = hashlib.sha256(patch_bytes).hexdigest()
    patch_text = patch_bytes.decode("utf-8", errors="replace")
    validate_patch_content(patch_text)

    git_bin = shutil.which("git")
    if not git_bin:
        raise RuntimeError("git binary is required to safely apply toolchain patches")

    dest_resolved = dest_dir.resolve()
    pre_symlinks = _collect_symlinks(dest_resolved)

    # Strip ALL GIT_* env vars (including GIT_DIR, GIT_WORK_TREE, GIT_CONFIG_*,
    # GIT_TEMPLATE_DIR) and ignore global/system gitconfig so caller Git settings
    # can never redirect or alter staging patch application.
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    env["GIT_CEILING_DIRECTORIES"] = str(dest_resolved.parent)
    env["GIT_CONFIG_NOSYSTEM"] = "1"
    env["GIT_CONFIG_GLOBAL"] = os.devnull

    init_proc = subprocess.run(
        [git_bin, "init", "-q", "--template="],
        cwd=str(dest_resolved),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if init_proc.returncode != 0:
        raise RuntimeError(
            f"failed to initialize isolated git boundary in staging dir: "
            f"{(init_proc.stderr or init_proc.stdout).strip()}"
        )
    try:
        proc = subprocess.run(
            [git_bin, "apply", "--check", str(patch_file.resolve())],
            cwd=str(dest_resolved),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"patch pre-check failed for {patch_file.name}: "
                f"{(proc.stderr or proc.stdout).strip()}"
            )
        apply_proc = subprocess.run(
            [git_bin, "apply", str(patch_file.resolve())],
            cwd=str(dest_resolved),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        if apply_proc.returncode != 0:
            raise RuntimeError(
                f"git apply failed for {patch_file.name}: "
                f"{(apply_proc.stderr or apply_proc.stdout).strip()}"
            )
    finally:
        git_dir = dest_resolved / ".git"
        if git_dir.exists():
            shutil.rmtree(git_dir, ignore_errors=True)

    post_symlinks = _collect_symlinks(dest_resolved)
    added_symlinks = sorted(post_symlinks - pre_symlinks)
    if added_symlinks:
        raise UnsafePatchError(
            f"patch introduced unexpected symlink(s) in staging dir: {', '.join(added_symlinks)}"
        )
    return patch_sha256


def stage_source_with_patch(
    source_dir: Path,
    patch_file: Path,
    dest_dir: Path,
    *,
    dirs: Iterable[str] = (*_TOP_LEVEL_COPY_DIRS, *_TOP_LEVEL_OPTIONAL_DIRS),
) -> str:
    """Copy source tree into dest_dir and safely apply patch_file without touching source_dir."""
    copy_staging_tree(source_dir, dest_dir, dirs=dirs)
    return apply_patch_safely(patch_file, dest_dir)

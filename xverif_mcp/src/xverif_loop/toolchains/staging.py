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
_DIFF_GIT_RE = re.compile(r"^diff --git\s+(.+?)\s+(.+)$")
_RENAME_COPY_RE = re.compile(r"^(?:rename|copy)\s+(?:from|to)\s+(.+)$")
_HUNK_HEADER_RE = re.compile(
    r"^@@\s+-\d+(?:,(\d+))?\s+\+\d+(?:,(\d+))?\s+@@"
)
_SYMLINK_MODE_RE = re.compile(
    r"^(?:new file mode|old mode|new mode)\s+120000\b|^index\s+[0-9a-f]+\.\.[0-9a-f]+\s+120000\b"
)
_GIT_REPO_ENV_VARS = (
    "GIT_DIR",
    "GIT_WORK_TREE",
    "GIT_INDEX_FILE",
    "GIT_COMMON_DIR",
    "GIT_OBJECT_DIRECTORY",
    "GIT_ALTERNATE_OBJECT_DIRECTORIES",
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


def _validate_single_patch_path(raw_path: str, *, strip_ab: bool) -> None:
    token = _unquote_patch_token(raw_path)
    if not token or token == "/dev/null":
        return
    if "\x00" in token:
        raise UnsafePatchError("patch contains NUL byte in file path")
    if "\\" in token:
        raise UnsafePatchError(f"patch path must not contain backslashes: {token!r}")
    if token.startswith("/"):
        raise UnsafePatchError(f"patch must not use absolute paths: {token!r}")
    if strip_ab and (token.startswith("a/") or token.startswith("b/")):
        token = token[2:]
    if not token:
        raise UnsafePatchError(f"patch path is empty after stripping prefix: {raw_path!r}")
    if token.startswith("/"):
        raise UnsafePatchError(f"patch must not use absolute paths: {raw_path!r}")
    parts = token.split("/")
    if any(part == ".." for part in parts):
        raise UnsafePatchError(f"patch must not contain '..' path traversal: {raw_path!r}")


def validate_patch_content(patch_text: str) -> None:
    """Validate that a unified/git diff touches only relative paths inside the staging root."""
    old_rem = 0
    new_rem = 0
    for line in patch_text.splitlines():
        if old_rem > 0 or new_rem > 0:
            if line.startswith(" ") or line == "":
                old_rem = max(0, old_rem - 1)
                new_rem = max(0, new_rem - 1)
                continue
            if line.startswith("-"):
                old_rem = max(0, old_rem - 1)
                continue
            if line.startswith("+"):
                new_rem = max(0, new_rem - 1)
                continue
            if line.startswith("\\"):
                continue
            # Unexpected non-hunk line terminates hunk state and is validated as header.
            old_rem = 0
            new_rem = 0

        m_hunk = _HUNK_HEADER_RE.match(line)
        if m_hunk:
            old_rem = int(m_hunk.group(1)) if m_hunk.group(1) is not None else 1
            new_rem = int(m_hunk.group(2)) if m_hunk.group(2) is not None else 1
            continue
        if _SYMLINK_MODE_RE.match(line):
            raise UnsafePatchError("patch must not create or modify symlinks (mode 120000)")
        m_diff = _DIFF_GIT_RE.match(line)
        if m_diff:
            _validate_single_patch_path(m_diff.group(1), strip_ab=True)
            _validate_single_patch_path(m_diff.group(2), strip_ab=True)
            continue
        m_hdr = _PATCH_HEADER_RE.match(line)
        if m_hdr:
            _validate_single_patch_path(m_hdr.group(1), strip_ab=True)
            continue
        m_rc = _RENAME_COPY_RE.match(line)
        if m_rc:
            _validate_single_patch_path(m_rc.group(1), strip_ab=False)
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
    env = dict(os.environ)
    for git_var in _GIT_REPO_ENV_VARS:
        env.pop(git_var, None)
    env["GIT_CEILING_DIRECTORIES"] = str(dest_resolved.parent)
    # Initialize an isolated temporary .git boundary inside dest_dir so git apply
    # never discovers an outer repository (even if TMPDIR lives inside the repo)
    # and strictly enforces working-tree containment without --unsafe-paths.
    init_proc = subprocess.run(
        [git_bin, "init", "-q"],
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

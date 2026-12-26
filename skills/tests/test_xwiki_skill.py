from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

from skill_test_utils import assert_markdown_links


ROOT = Path(__file__).resolve().parents[2]
SKILL = ROOT / "skills" / "xwiki"


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def test_xwiki_links_and_prompt_sets() -> None:
    assert_markdown_links(SKILL)
    expected = {"bt", "it", "st", "soc"}
    actual = {path.name for path in (SKILL / "references/prompts").iterdir() if path.is_dir()}
    assert actual == expected
    assert all(list((SKILL / "references/prompts" / level / "prompts").glob("*.md"))
               for level in expected)


def test_xwiki_initializer_and_validator_round_trip(tmp_path: Path) -> None:
    init = _load("xwiki_init", SKILL / "scripts/init_xwiki.py")
    validate = _load("xwiki_validate", SKILL / "scripts/validate_xwiki.py")
    wiki = tmp_path / "wiki"
    assert init.main(["--wiki-dir", str(wiki), "--format", "json"]) == 0
    assert validate.validate_wiki(wiki) == []
    sentinel = wiki / "dv/index.md"
    original = sentinel.read_text(encoding="utf-8")
    assert init.main(["--wiki-dir", str(wiki), "--format", "json"]) == 0
    assert sentinel.read_text(encoding="utf-8") == original


def test_xwiki_validator_reports_schema_link_and_log_errors(tmp_path: Path) -> None:
    init = _load("xwiki_init_bad", SKILL / "scripts/init_xwiki.py")
    validate = _load("xwiki_validate_bad", SKILL / "scripts/validate_xwiki.py")
    wiki = tmp_path / "wiki"
    assert init.main(["--wiki-dir", str(wiki)]) == 0
    page = wiki / "dv/bad.md"
    page.write_text(
        "---\ntype: Topic\ntitle: Bad\ndescription: bad\nobject_type: wrong\n---\n"
        "[missing](missing.md)\n",
        encoding="utf-8",
    )
    log = wiki / "dv/log.md"
    log.write_text(log.read_text(encoding="utf-8") + "\n## not-a-date\n", encoding="utf-8")
    codes = {finding.code for finding in validate.validate_wiki(wiki)}
    assert {"OBJECT_TYPE_INVALID", "LINK_BROKEN", "LOG_DATE_HEADING_INVALID"} <= codes


def test_xwiki_dry_run_does_not_create_directory(tmp_path: Path) -> None:
    init = _load("xwiki_init_dry", SKILL / "scripts/init_xwiki.py")
    wiki = tmp_path / "dry"
    assert init.main(["--wiki-dir", str(wiki), "--dry-run", "--format", "json"]) == 0
    assert not wiki.exists()


def _issue_page(object_type: str, rtl_revisions: str) -> str:
    return (
        "---\n"
        "type: Verification Issue\n"
        "title: Issue\n"
        "description: Issue found during debug.\n"
        f"object_type: {object_type}\n"
        f"{rtl_revisions}"
        "---\n"
        "# Issue\n"
    )


def test_xwiki_validator_accepts_issue_rtl_revisions(tmp_path: Path) -> None:
    init = _load("xwiki_init_revisions", SKILL / "scripts/init_xwiki.py")
    validate = _load("xwiki_validate_revisions", SKILL / "scripts/validate_xwiki.py")
    wiki = tmp_path / "wiki"
    assert init.main(["--wiki-dir", str(wiki)]) == 0

    (wiki / "dv_issue/env.md").write_text(
        _issue_page(
            "dv_issue",
            "rtl_revisions:\n"
            "  - repository: rtl\n"
            "    commit: \"0123456789abcdef0123456789abcdef01234567\"\n"
            "    tags: [\"v1.2.0\"]\n"
            "    dirty: false\n"
            "  - repository: rtl-submodule\n"
            "    commit: \"89abcdef0123456789abcdef0123456789abcdef\"\n"
            "    tags: []\n"
            "    dirty: true\n",
        ),
        encoding="utf-8",
    )
    (wiki / "de_issue/rtl/bug.md").write_text(
        _issue_page("de_issue", "rtl_revisions: []\n"),
        encoding="utf-8",
    )
    (wiki / "de_issue/spec/ambiguity.md").write_text(
        _issue_page(
            "de_issue",
            'rtl_revisions: [{"repository":"rtl","commit":"0123456789abcdef0123456789abcdef01234567",'
            '"tags":["release"],"dirty":false}]\n',
        ),
        encoding="utf-8",
    )

    assert validate.validate_wiki(wiki) == []


def test_xwiki_validator_requires_and_checks_issue_rtl_revisions(tmp_path: Path) -> None:
    init = _load("xwiki_init_bad_revisions", SKILL / "scripts/init_xwiki.py")
    validate = _load("xwiki_validate_bad_revisions", SKILL / "scripts/validate_xwiki.py")
    wiki = tmp_path / "wiki"
    assert init.main(["--wiki-dir", str(wiki)]) == 0

    (wiki / "dv_issue/missing.md").write_text(
        _issue_page("dv_issue", ""),
        encoding="utf-8",
    )
    (wiki / "de_issue/rtl/invalid.md").write_text(
        _issue_page(
            "de_issue",
            "rtl_revisions:\n"
            "  - repository: rtl\n"
            "    commit: deadbeef\n"
            "    tags: [v1, v1]\n"
            "    dirty: unknown\n"
            "  - repository: rtl\n"
            "    commit: \"0123456789abcdef0123456789abcdef01234567\"\n"
            "    tags: []\n"
            "    dirty: false\n"
            "  - repository: /local/rtl\n"
            "    commit: \"0123456789abcdef0123456789abcdef01234567\"\n"
            "    tags: []\n"
            "    dirty: false\n",
        ),
        encoding="utf-8",
    )
    codes = {finding.code for finding in validate.validate_wiki(wiki)}
    assert {
        "RTL_REVISIONS_MISSING",
        "RTL_COMMIT_INVALID",
        "RTL_TAGS_DUPLICATE",
        "RTL_DIRTY_INVALID",
        "RTL_REPOSITORY_DUPLICATE",
        "RTL_REPOSITORY_ABSOLUTE",
    } <= codes


def test_xwiki_ignores_hidden_git_dir_handles_crlf_and_code_blocks(tmp_path: Path) -> None:
    init = _load("xwiki_init_git", SKILL / "scripts/init_xwiki.py")
    validate = _load("xwiki_validate_git", SKILL / "scripts/validate_xwiki.py")
    wiki = tmp_path / "wiki"
    assert init.main(["--wiki-dir", str(wiki)]) == 0

    # Verify de/log.md and dv/log.md have matching object_type
    assert "object_type: de\n" in (wiki / "de/log.md").read_text(encoding="utf-8")
    assert "object_type: dv\n" in (wiki / "dv/log.md").read_text(encoding="utf-8")

    # Simulate a .git repository directory inside wiki
    (wiki / ".git/objects/ab").mkdir(parents=True)
    (wiki / ".git/README.md").write_text("unformatted internal git note\n", encoding="utf-8")

    # Add a CRLF page with fenced and inline code containing example links
    crlf_page = (
        "---\r\n"
        "type: Topic\r\n"
        "title: Code Example\r\n"
        "description: Page with code block examples.\r\n"
        "object_type: dv\r\n"
        "---\r\n"
        "Inline `[not a link](missing_inline.md)`.\r\n"
        "```markdown\r\n"
        "[not a link](missing_fenced.md)\r\n"
        "```\r\n"
    )
    (wiki / "dv/code_example.md").write_bytes(crlf_page.encode("utf-8"))

    # Add fenced example heading to log.md
    log_path = wiki / "dv/log.md"
    log_path.write_text(
        log_path.read_text(encoding="utf-8")
        + "\n```markdown\n## not-a-date-inside-fence\n```\n",
        encoding="utf-8",
    )

    assert validate.validate_wiki(wiki) == []

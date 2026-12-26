# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/ci/clang_tidy_changes.sh: which commit the pull request's changed lines are taken against."""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "ci" / "clang_tidy_changes.sh"

pytestmark = pytest.mark.skipif(
    shutil.which("git") is None or shutil.which("bash") is None,
    reason="git/bash missing",
)


def _git(repo: Path, *args: str) -> str:
    env = {
        "GIT_AUTHOR_NAME": "t",
        "GIT_AUTHOR_EMAIL": "t@example.com",
        "GIT_COMMITTER_NAME": "t",
        "GIT_COMMITTER_EMAIL": "t@example.com",
        "PATH": "/usr/bin:/bin:/usr/local/bin",
        "HOME": str(repo),
    }
    out = subprocess.run(
        ["git", "-c", "commit.gpgsign=false", *args],
        cwd=repo,
        check=True,
        capture_output=True,
        text=True,
        env=env,
    )
    return out.stdout.strip()


def _commit(repo: Path, name: str, text: str) -> str:
    path = repo / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    _git(repo, "add", name)
    _git(repo, "commit", "-q", "-m", name)
    return _git(repo, "rev-parse", "HEAD")


def _run(repo: Path, base: str) -> tuple[str, str]:
    out = repo / "pr.diff"
    res = subprocess.run(
        ["bash", str(SCRIPT), base, str(out)],
        cwd=repo,
        check=True,
        capture_output=True,
        text=True,
        env={"OVT_DIRS": "core app", "PATH": "/usr/bin:/bin:/usr/local/bin"},
    )
    return res.stdout.strip(), out.read_text()


@pytest.fixture
def repo(tmp_path: Path) -> Path:
    _git(tmp_path, "init", "-q", "-b", "main")
    _commit(tmp_path, "core/a.cpp", "int a;\n")
    return tmp_path


def test_plain_commit_uses_the_base_sha(repo: Path) -> None:
    base = _git(repo, "rev-parse", "HEAD")
    _commit(repo, "core/b.cpp", "int b;\n")
    run, diff = _run(repo, base)
    assert run == "run=true"
    assert "core/b.cpp" in diff


def test_no_cpp_change_skips(repo: Path) -> None:
    base = _git(repo, "rev-parse", "HEAD")
    _commit(repo, "docs/x.md", "x\n")
    assert _run(repo, base)[0] == "run=false"


def test_merge_commit_ignores_a_stale_base_sha(repo: Path) -> None:
    stale = _git(repo, "rev-parse", "HEAD")  # base.sha of the event
    _git(repo, "checkout", "-q", "-b", "pr")
    _commit(repo, "core/pr.cpp", "int pr;\n")
    _git(repo, "checkout", "-q", "main")
    _commit(repo, "core/main_only.cpp", "int m;\n")  # main moved on after the event
    _git(repo, "checkout", "-q", "--detach")
    _git(repo, "merge", "-q", "--no-ff", "-m", "merge", "pr")  # what refs/pull/N/merge is
    run, diff = _run(repo, stale)
    assert run == "run=true"
    assert "core/pr.cpp" in diff
    assert "core/main_only.cpp" not in diff


def test_comment_only_change_skips(repo: Path) -> None:
    base = _git(repo, "rev-parse", "HEAD")
    _commit(repo, "core/a.cpp", "// why a exists\nint a;\n")
    run, diff = _run(repo, base)
    assert run == "run=false"
    assert diff == ""


def test_comment_only_file_leaves_the_diff_and_code_file_stays(repo: Path) -> None:
    _commit(repo, "core/b.cpp", "int b;\n")
    base = _git(repo, "rev-parse", "HEAD")
    (repo / "core/a.cpp").write_text("// note\nint a;\n")
    (repo / "core/b.cpp").write_text("int b = 2;\n")
    _git(repo, "add", "-A")
    _git(repo, "commit", "-q", "-m", "both")
    run, diff = _run(repo, base)
    assert run == "run=true"
    assert "core/b.cpp" in diff
    assert "core/a.cpp" not in diff


def test_nolint_comment_is_linted(repo: Path) -> None:
    base = _git(repo, "rev-parse", "HEAD")
    _commit(repo, "core/a.cpp", "int a; // NOLINT(misc-x)\n")
    run, diff = _run(repo, base)
    assert run == "run=true"
    assert "core/a.cpp" in diff


def test_new_file_with_only_comments_is_linted(repo: Path) -> None:
    base = _git(repo, "rev-parse", "HEAD")
    _commit(repo, "core/c.h", "// header\n")
    assert _run(repo, base)[0] == "run=true"

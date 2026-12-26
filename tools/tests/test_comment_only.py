# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/ci/comment_only.py: when a C/C++ change touches only comments."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "ci"))
import comment_only

SCRIPT = Path(__file__).resolve().parents[1] / "ci" / "comment_only.py"


def code(old: str, new: str) -> int:
    return comment_only.classify(old.encode(), new.encode())[0]


@pytest.mark.parametrize(
    ("old", "new"),
    [
        ("int a; // old\n", "int a; // new words\n"),
        ("/* a */ int a;\n", "/* a much\n   longer block */ int a;\n"),
        ("int a;\n", "// added\nint a;\n"),
        ("int a; // gone\n", "int a;\n"),
        ("int  a ;\n", "int a; /* x */\n"),
        # A comment inside a macro body and on a directive line.
        ("#define X 1 // one\n", "#define X 1 // the value one\n"),
        ("#define F(x) ((x) /* a */ + 1)\n", "#define F(x) ((x) /* b */ + 1)\n"),
        # A comment after a line splice in a macro.
        ("#define G(x) \\\n  (x) // c1\n", "#define G(x) \\\n  (x) // c2\n"),
        ('int s = sizeof("a"); // q\n', 'int s = sizeof("a"); // r\n'),
        ('auto r = R"(x)"; // a\n', 'auto r = R"(x)"; // b\n'),
        ("int n = 1'000; // a\n", "int n = 1'000; // b\n"),
    ],
)
def test_comment_only(old: str, new: str) -> None:
    assert code(old, new) == 0


@pytest.mark.parametrize(
    ("old", "new"),
    [
        ("int a;\n", "int b;\n"),
        ("int a = 1;\n", "int a = 2;\n"),
        # Comment-like text inside a string literal is code.
        ('const char* s = "/* a */";\n', 'const char* s = "/* b */";\n'),
        ('const char* s = "// a";\n', 'const char* s = "// b";\n'),
        ('auto r = R"x(/* a */)x";\n', 'auto r = R"x(/* b */)x";\n'),
        ("char c = '/';\n", "char c = '*';\n"),
        # A comment that joins or splits tokens.
        ("int a/**/b;\n", "int ab;\n"),
        # A comment between a macro name and its parenthesis turns a function-like macro into an object-like one.
        ("#define F(x) x\n", "#define F/**/(x) x\n"),
        # Code that a comment change moves into or out of a directive.
        ("#define A 1\nint b;\n", "#define A 1 /*\n*/ int b;\n"),
        # A macro body that changes behind a comment edit.
        ("#define X 1 // one\n", "#define X 2 // two\n"),
        ("// int a;\nint b;\n", "int a;\nint b;\n"),
    ],
)
def test_code_change(old: str, new: str) -> None:
    assert code(old, new) == 1


@pytest.mark.parametrize(
    ("old", "new"),
    [
        ("int a;\n", "int a; // NOLINT\n"),
        ("int a; // NOLINT(bugprone-x)\n", "int a; // NOLINT(bugprone-y)\n"),
        ("// NOLINTNEXTLINE(misc)\nint a;\n", "int a;\n"),
        ("int a;\n", "// clang-format off\nint a;\n// clang-format on\n"),
        ("int a;\n", "/* NOLINTBEGIN */ int a; /* NOLINTEND */\n"),
        ("int a;\n", "int a; // cppcheck-suppress unusedVariable\n"),
        ("int a; // nolint lowercase\n", "int a;\n"),
        # A pragma is a directive, so it is code even beside an edited comment.
        ("// a\nint a;\n", '// b\n#pragma clang diagnostic ignored "-Wshadow"\nint a;\n'),
        ("int a;\n", "int a; // IWYU pragma: keep\n"),
    ],
)
def test_directive_comment_counts_as_change(old: str, new: str) -> None:
    assert code(old, new) == 1


def test_unchanged_directive_comment_does_not_count() -> None:
    old = "int a; // NOLINT(misc)\n// old note\n"
    new = "int a; // NOLINT(misc)\n// new note\n"
    assert code(old, new) == 0


@pytest.mark.parametrize(
    ("old", "new"),
    [
        ("int a; /* open\n", "int a; /* open more\n"),
        ('const char* s = "open;\n', 'const char* s = "open; // x\n'),
        ('auto r = R"x(never closed;\n', 'auto r = R"x(never closed; // y\n'),
        ("int a;\n", "int a;\0\n"),
    ],
)
def test_unsure_input(old: str, new: str) -> None:
    assert code(old, new) == 2


def test_not_utf8_is_unsure() -> None:
    assert comment_only.classify(b"int a;\n", b"int a; // \xff\n")[0] == 2


def test_crlf_and_lf_compare_equal() -> None:
    assert code("int a; // x\r\nint b;\r\n", "int a; // y\nint b;\n") == 0


def test_cli_exit_codes(tmp_path: Path) -> None:
    old, new = tmp_path / "old.cpp", tmp_path / "new.cpp"
    old.write_text("int a; // a\n")
    new.write_text("int a; // b\n")
    run = subprocess.run(
        [sys.executable, "-I", str(SCRIPT), str(old), str(new)], capture_output=True, text=True, check=False
    )
    assert run.returncode == 0
    new.write_text("int b;\n")
    assert subprocess.run([sys.executable, "-I", str(SCRIPT), str(old), str(new)], check=False).returncode == 1
    assert subprocess.run([sys.executable, "-I", str(SCRIPT), str(old)], check=False).returncode == 2

#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Does a C/C++ source change touch only comments?

    comment_only.py OLD NEW

Exit 0: OLD and NEW have the same token stream once comments are removed, and no comment that differs between them
holds a directive (NOLINT, a clang-tidy or clang-format switch, a suppression). Exit 1: the code changed, or a
directive comment did. Exit 2: the files cannot be read with certainty (not UTF-8, an unterminated comment, string or
raw string, a NUL byte), which the caller treats like a change.

tools/ci/clang_tidy_changes.sh drops comment-only files from the pull-request clang-tidy diff: clang-tidy checks code,
and a comment-only pull request (#1659: comments in 109 files) otherwise waits for a hosted macOS build and lints every
file it touched.

The lexer follows the C++ translation phases that matter here: line splices (backslash-newline) are removed first, then
comments, string and character literals (with encoding prefixes), raw strings and the other tokens are read. Tokens are
compared without their spelling of whitespace, with two exceptions where whitespace or a comment changes meaning:
inside a preprocessor directive, a token records whether whitespace (a comment counts as whitespace) came before it
(`#define F(x)` versus `#define F (x)`), and each directive ends with an end-of-line token. Only the standard library is
used.
"""

from __future__ import annotations

import collections
import sys
from pathlib import Path

# A differing comment that holds one of these words keeps the file in the clang-tidy diff. Case-insensitive.
DIRECTIVE_WORDS = (
    "nolint",  # NOLINT, NOLINTNEXTLINE, NOLINTBEGIN/END
    "clang-tidy",
    "clang-format",  # clang-format off/on
    "clang diagnostic",
    "cppcheck-suppress",
    "coverity",
    "lcov_excl",
    "iwyu pragma",
    "suppress",  # any other suppression
    "lint",  # lint: / NOLINT spellings
)

IDENT_START = set("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_$")
IDENT = IDENT_START | set("0123456789")
# Longest first, so that maximal munch picks `<<=` before `<<` before `<`.
PUNCT = sorted(
    [
        "<=>",
        "->*",
        "...",
        "<<=",
        ">>=",
        "##",
        "->",
        "++",
        "--",
        "<<",
        ">>",
        "<=",
        ">=",
        "==",
        "!=",
        "&&",
        "||",
        "+=",
        "-=",
        "*=",
        "/=",
        "%=",
        "&=",
        "|=",
        "^=",
        "::",
        ".*",
        "#",
        "{",
        "}",
        "[",
        "]",
        "(",
        ")",
        ";",
        ":",
        "?",
        ".",
        "+",
        "-",
        "*",
        "/",
        "%",
        "^",
        "&",
        "|",
        "~",
        "!",
        "=",
        "<",
        ">",
        ",",
        "@",
    ]
    + ["\\"],
    key=len,
    reverse=True,
)
STRING_PREFIXES = ("u8", "u", "U", "L", "")


class Unsure(Exception):
    """The input cannot be lexed with certainty."""


def splice(text: str) -> str:
    """Translation phase 2: drop every backslash-newline (also with \\r\\n)."""
    return text.replace("\\\r\n", "").replace("\\\n", "")


def lex(text: str) -> tuple[list[tuple], list[str]]:
    """Return (tokens, comments). A token is (kind, spelling, in_directive, space_before) for directive tokens and
    (kind, spelling) otherwise."""
    if "\0" in text:
        raise Unsure("NUL byte")
    s = splice(text.replace("\r\n", "\n"))
    tokens: list[tuple] = []
    comments: list[str] = []
    i, n = 0, len(s)
    line_start = True  # only whitespace or comments so far on this logical line
    in_directive = False
    space = False

    def emit(kind: str, spelling: str) -> None:
        nonlocal space, line_start, in_directive
        if line_start and spelling == "#":
            in_directive = True
        if in_directive:
            tokens.append((kind, spelling, True, space))
        else:
            tokens.append((kind, spelling))
        space = False
        line_start = False

    while i < n:
        c = s[i]
        if c == "\n":
            if in_directive:
                tokens.append(("eol", "", True, False))
            in_directive = False
            line_start = True
            space = False
            i += 1
            continue
        if c in " \t\f\v":
            space = True
            i += 1
            continue
        if s.startswith("//", i):
            j = s.find("\n", i)
            j = n if j < 0 else j
            comments.append(s[i:j])
            space = True
            i = j
            continue
        if s.startswith("/*", i):
            j = s.find("*/", i + 2)
            if j < 0:
                raise Unsure("unterminated block comment")
            comments.append(s[i : j + 2])
            space = True
            i = j + 2
            continue
        # Raw strings: prefix R"delim( ... )delim"
        raw = _raw_string_at(s, i)
        if raw is not None:
            emit("str", s[i:raw])
            i = raw
            continue
        lit = _quoted_at(s, i)
        if lit is not None:
            emit("str", s[i:lit])
            i = lit
            continue
        if c.isdigit() or (c == "." and i + 1 < n and s[i + 1].isdigit()):
            # pp-number: digits, letters, _, ., ', and e+/e-/p+/p- signs.
            j = i + 1
            while j < n:
                d = s[j]
                if d in "eEpP" and j + 1 < n and s[j + 1] in "+-":
                    j += 2
                elif d.isalnum() or d in "_.'":
                    j += 1
                else:
                    break
            emit("num", s[i:j])
            i = j
            continue
        if c in IDENT_START or ord(c) > 127:
            j = i + 1
            while j < n and (s[j] in IDENT or ord(s[j]) > 127):
                j += 1
            emit("id", s[i:j])
            i = j
            continue
        for p in PUNCT:
            if s.startswith(p, i):
                emit("punct", p)
                i += len(p)
                break
        else:
            emit("other", c)
            i += 1
    if in_directive:
        tokens.append(("eol", "", True, False))
    return tokens, comments


def _quoted_at(s: str, i: int) -> int | None:
    """End index of a string or character literal (with an optional encoding prefix) starting at i, else None."""
    for p in STRING_PREFIXES:
        if s.startswith(p, i) and i + len(p) < len(s) and s[i + len(p)] in "\"'":
            # An identifier that ends in u/U/L/u8 right before a quote is still a prefix only at a token start.
            if p and i > 0 and (s[i - 1] in IDENT or ord(s[i - 1]) > 127):
                continue
            q = s[i + len(p)]
            j = i + len(p) + 1
            while j < len(s):
                if s[j] == "\\":
                    j += 2
                    continue
                if s[j] == q:
                    return j + 1
                if s[j] == "\n":
                    break
                j += 1
            if q == "'":
                return None  # a digit separator or a stray quote: not a literal
            raise Unsure("unterminated string literal")
    return None


def _raw_string_at(s: str, i: int) -> int | None:
    for p in STRING_PREFIXES:
        start = p + 'R"'
        if not s.startswith(start, i):
            continue
        if i > 0 and (s[i - 1] in IDENT or ord(s[i - 1]) > 127):
            return None
        k = i + len(start)
        paren = s.find("(", k)
        if paren < 0 or paren - k > 16 or any(ch in s[k:paren] for ch in ' ()\\\t\v\f\n"'):
            raise Unsure("malformed raw string")
        close = ")" + s[k:paren] + '"'
        end = s.find(close, paren + 1)
        if end < 0:
            raise Unsure("unterminated raw string")
        return end + len(close)
    return None


def is_directive(comment: str) -> bool:
    low = comment.lower()
    return any(w in low for w in DIRECTIVE_WORDS)


def classify(old: bytes, new: bytes) -> tuple[int, str]:
    try:
        old_text, new_text = old.decode("utf-8"), new.decode("utf-8")
        old_tokens, old_comments = lex(old_text)
        new_tokens, new_comments = lex(new_text)
    except (UnicodeDecodeError, Unsure) as e:
        return 2, f"cannot lex: {e}"
    if old_tokens != new_tokens:
        return 1, "code changed"
    removed = collections.Counter(old_comments) - collections.Counter(new_comments)
    added = collections.Counter(new_comments) - collections.Counter(old_comments)
    for c in list(removed) + list(added):
        if is_directive(c):
            return 1, f"directive comment changed: {c.strip()[:80]}"
    return 0, "comments only"


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("usage: comment_only.py OLD NEW", file=sys.stderr)
        return 2
    try:
        old, new = Path(argv[0]).read_bytes(), Path(argv[1]).read_bytes()
    except OSError as e:
        print(f"comment_only: {e}", file=sys.stderr)
        return 2
    code, why = classify(old, new)
    print(f"comment_only: {why}", file=sys.stderr)
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

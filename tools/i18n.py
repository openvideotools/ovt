# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Translation catalogues of OVT Studio (WI-1.476, FR-GUI-023, chapter 11 section 11.6 rule 8).

    python3 tools/i18n.py update [--lupdate PATH]   rewrite app/i18n/ovt-studio_{en,pseudo}.ts
    python3 tools/i18n.py check                     static check, needs no Qt (the pre-commit hook)
    python3 tools/i18n.py check --lupdate PATH      the same plus a full lupdate run (the CTest entry)

`update` runs Qt's `lupdate` over app/qml and app/src into fresh files (so an entry whose source string
disappeared is dropped), fills the English catalogue with the source text and the pseudo-locale catalogue with the
pseudo-localised text (accented letters, brackets and padding; %1, %n, markup and entities stay as they are).
No locations are written, so the files do not change with every edit that moves a line.

`check` fails when a catalogue has an unfinished or obsolete entry, when the two catalogues disagree, when a pseudo
text does not match what `update` would write, or when a plain `qsTr("literal")` in app/qml has no entry. With
`--lupdate` it also compares the catalogues with what lupdate finds in the tree now, so a context or a
disambiguation comment that is missing fails too. It does not change any file.
"""

from __future__ import annotations

import argparse
import html
import math
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent
I18N_DIR = ROOT / "app" / "i18n"
SCAN_DIRS = ("app/qml", "app/src")
LOCALES = ("en", "pseudo")
UPDATE_COMMAND = "python3 tools/i18n.py update"  # in the failure messages and docs/dev/translations.md

_PSEUDO_MAP = str.maketrans(
    "AEIOUYaeiouycnsxzCNSXZ",
    "ÀÉÎÕÜÝàéîõüýçñšẍžÇÑŠẌŽ",
)
# Kept as they are: %1, %L1, %n, markup tags, entities. A "&" mnemonic marker stays, its letter is mapped.
_KEEP = re.compile(r"%L?\d+|%n|<[^>]+>|&[A-Za-z]+;|&#\d+;")


def pseudo(text: str) -> str:
    """The pseudo-localised form of `text`: [accented text ~~~], about 30 % longer."""
    out: list[str] = []
    pos = 0
    letters = 0
    for m in _KEEP.finditer(text):
        chunk = text[pos : m.start()]
        out.append(chunk.translate(_PSEUDO_MAP))
        letters += len(chunk)
        out.append(m.group(0))
        pos = m.end()
    tail = text[pos:]
    out.append(tail.translate(_PSEUDO_MAP))
    letters += len(tail)
    padding = "~" * math.ceil(letters * 0.3)
    return "[" + "".join(out) + (" " + padding if padding else "") + "]"


def _escape(text: str) -> str:
    return text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def _unescape(text: str) -> str:
    return html.unescape(text)


_MESSAGE = re.compile(r"<message[^>]*>.*?</message>", re.DOTALL)
_SOURCE = re.compile(r"<source>(.*?)</source>", re.DOTALL)
_UNFINISHED_PLAIN = re.compile(r'<translation type="unfinished"></translation>')
_UNFINISHED_NUMERUS = re.compile(r'<translation type="unfinished">(.*?)</translation>', re.DOTALL)


def fill(ts_text: str, locale: str) -> str:
    """Give every entry of lupdate's output its translation (English: the source; pseudo: pseudo(source))."""

    def one(m: re.Match[str]) -> str:
        block = m.group(0)
        src = _SOURCE.search(block)
        assert src is not None, block
        source = _unescape(src.group(1))
        translated = _escape(source if locale == "en" else pseudo(source))
        block = _UNFINISHED_PLAIN.sub(lambda _: f"<translation>{translated}</translation>", block)
        return _UNFINISHED_NUMERUS.sub(
            lambda t: "<translation>"
            + t.group(1).replace("<numerusform></numerusform>", f"<numerusform>{translated}</numerusform>")
            + "</translation>",
            block,
        )

    return _MESSAGE.sub(one, ts_text)


def run_lupdate(lupdate: str, ts_path: Path) -> None:
    ts_path.unlink(missing_ok=True)
    cmd = [
        lupdate,
        *(str(ROOT / d) for d in SCAN_DIRS),
        "-no-obsolete",
        "-locations",
        "none",
        "-source-language",
        "en",
        "-target-language",
        "en",
        "-ts",
        str(ts_path),
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, cwd=ROOT)


def generate(lupdate: str, out_dir: Path) -> dict[str, Path]:
    paths: dict[str, Path] = {}
    for locale in LOCALES:
        path = out_dir / f"ovt-studio_{locale}.ts"
        run_lupdate(lupdate, path)
        path.write_text(fill(path.read_text(encoding="utf-8"), locale), encoding="utf-8")
        paths[locale] = path
    return paths


def find_lupdate(explicit: str | None) -> str | None:
    if explicit:
        return explicit
    for name in ("lupdate", "lupdate6", "lupdate-qt6"):
        found = shutil.which(name)
        if found:
            return found
    for guess in ("/usr/lib/qt6/bin/lupdate", "/usr/lib/qt6/libexec/lupdate"):
        if Path(guess).exists():
            return guess
    return None


Entry = tuple[str, str, str]  # (context, source, disambiguation comment)


def read_entries(path: Path, problems: list[str]) -> dict[Entry, list[str]]:
    """The catalogue as {(context, source, comment): [translation forms]}; unfinished entries are reported."""
    entries: dict[Entry, list[str]] = {}
    try:
        root = ET.parse(path).getroot()
    except ET.ParseError as err:  # typically merge-conflict markers
        problems.append(f"{path.name} is not well-formed XML ({err}); resolve a merge conflict by regenerating it")
        return entries
    for context in root.findall("context"):
        name = context.findtext("name", "")
        for msg in context.findall("message"):
            source = msg.findtext("source", "")
            key = (name, source, msg.findtext("comment", ""))
            tr = msg.find("translation")
            kind = tr.get("type") if tr is not None else "unfinished"
            if kind is not None:
                problems.append(f"{path.name}: {kind} entry in {name}: {source!r}")
            forms = [f.text or "" for f in tr.findall("numerusform")] if tr is not None else []
            if tr is not None and not forms:
                forms = [tr.text or ""]
            entries[key] = forms
    return entries


_QSTR = re.compile(r"""\bqsTr\(\s*(?P<q>["'])(?P<text>(?:\\.|(?!(?P=q)).)*)(?P=q)\s*[,)]""")
_ESCAPES = {"n": "\n", "t": "\t", '"': '"', "'": "'", "\\": "\\"}


def literal_sources() -> set[str]:
    """The source text of every plain qsTr("literal"...) call in app/qml (concatenations and variables skipped)."""
    found: set[str] = set()
    for path in sorted((ROOT / "app" / "qml").rglob("*.qml")):
        for m in _QSTR.finditer(path.read_text(encoding="utf-8")):
            text = re.sub(r"\\(.)", lambda e: _ESCAPES.get(e.group(1), "\\" + e.group(1)), m.group("text"))
            found.add(text)
    return found


def check(lupdate: str | None) -> list[str]:
    problems: list[str] = []
    entries: dict[str, dict[Entry, list[str]]] = {}
    for locale in LOCALES:
        path = I18N_DIR / f"ovt-studio_{locale}.ts"
        if not path.exists():
            problems.append(f"{path.relative_to(ROOT)} is missing")
            continue
        entries[locale] = read_entries(path, problems)
    if len(entries) != len(LOCALES):
        return problems
    if entries["en"].keys() != entries["pseudo"].keys():
        problems.append("ovt-studio_en.ts and ovt-studio_pseudo.ts have different entries")
    for key, forms in entries["pseudo"].items():
        if any(f != pseudo(key[1]) for f in forms):
            problems.append(f"pseudo text of {key[0]}: {key[1]!r} is not the generated one")
    known = {key[1] for key in entries["en"]}
    for text in sorted(literal_sources() - known):
        problems.append(f"no catalogue entry for qsTr({text!r})")
    if lupdate is not None:
        with tempfile.TemporaryDirectory() as tmp:
            fresh = read_entries(generate(lupdate, Path(tmp))["en"], [])
        for key in sorted(fresh.keys() - entries["en"].keys()):
            problems.append(f"missing entry in {key[0]}: {key[1]!r}")
        for key in sorted(entries["en"].keys() - fresh.keys()):
            problems.append(f"obsolete entry in {key[0]}: {key[1]!r}")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("mode", choices=("update", "check"))
    parser.add_argument("--lupdate", help="path of Qt's lupdate (default: PATH, then /usr/lib/qt6/bin)")
    args = parser.parse_args()
    if args.mode == "update":
        lupdate = find_lupdate(args.lupdate)
        if lupdate is None:
            print("i18n: lupdate not found; pass --lupdate <path> or put Qt's bin directory on PATH", file=sys.stderr)
            return 2
        I18N_DIR.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory() as tmp:
            for path in generate(lupdate, Path(tmp)).values():
                shutil.copyfile(path, I18N_DIR / path.name)
                print(f"i18n: wrote app/i18n/{path.name}")
        return 0
    problems = check(args.lupdate)
    if not problems:
        return 0
    shown = problems[:20]
    print("i18n: the translation catalogues are out of date:", file=sys.stderr)
    for p in shown:
        print(f"  {p}", file=sys.stderr)
    if len(problems) > len(shown):
        print(f"  ... and {len(problems) - len(shown)} more", file=sys.stderr)
    print(
        f"i18n: update them with `{UPDATE_COMMAND}` (needs Qt's lupdate on PATH or --lupdate <path>) and commit "
        "app/i18n/. See docs/dev/translations.md.",
        file=sys.stderr,
    )
    return 1


if __name__ == "__main__":
    sys.exit(main())

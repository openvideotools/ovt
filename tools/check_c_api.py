#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check the exported symbol set of libovt_core against the C API headers (chapter 12 §12.3.2, WI-1.511).

    check_c_api.py [--source-dir .] [--library <libovt_core.so|dylib>] [--nm nm] [--write]
    check_c_api.py --sources [--source-dir .]
    check_c_api.py --spec [--source-dir .]

Three lists must name the same functions, and nothing else may leave the library:

1. the `OVT_API` function declarations of the C11 headers `core/include/ovt/*.h` (the plugin ABI headers
   `ovt/abi/*.h` declare plugin entry points, not library symbols, and are not read);
2. the Linux/Android linker version script `core/ovt_core.map`;
3. the macOS exported-symbols list `core/ovt_core.exports` (the same names with the Mach-O leading underscore).

With `--library`, the dynamic symbol table of a built `libovt_core` (read with `nm`) must consist of exactly
those functions: every exported symbol begins with `ovt_` (WI-1.511 acceptance test 1) and every declared
function is exported. `--write` regenerates the two lists from the headers instead of checking them, for the
work item that adds a function; the lists stay sorted, one symbol per line.

`--sources` checks the boundary rule of §12.3.1 rule 8 instead (WI-1.511b, #882): every `OVT_API` declaration
ends with `OVT_NOEXCEPT`, and every definition of a declared function under `core/src/` is spelled `noexcept` and
is either trivial or guarded:

- trivial (only for a function that does not return `ovt_status`: one that can fail must clear the last error):
  the body allocates nothing (`new`), throws nothing, has no `try`, and calls nothing but argument-less
  member functions of the handle (`h->x.size()`, accessors) and the helpers of `ovt::api::` (the last-error slot);
  `delete` of a handle is trivial (destructors are noexcept);
- guarded: the first statement enters the boundary guard of `core/src/api/last_error.hpp`, either
  `return <...>guarded<...>(...)` / `(void)<...>guarded<...>(...)` (ovt::api::guarded, ovt::api::guarded_or or a
  file-local wrapper of them), or `ovt::api::clear_last_error();` followed by a trivial rest or by a guard that
  converts exceptions: a call to `<...>guarded<...>(`, the job boundary `jobs::run(` (WI-1.512), or a `catch (...)`
  handler calling `record_current_exception` / `status_of_current_exception`.

`--spec` closes the other side, spec => owner (WI-1.513, #1362): every function declared in a ```c block of
chapter 12 §12.3 (`docs/spec/12-cli-and-api.md`, §12.3.2 to §12.3.14; the §12.3.15 example calls functions, it
declares none) is either declared `OVT_API` in `core/include/ovt/*.h` or named by a `### WI-` work-item block
somewhere under `docs/spec/`, the item that will add it. A function that is reserved for a later item lives in
prose, not in the code block. SPEC-ASSUMPTION(#1615): "that §16.4 row is not Done" is not checked, since §16.4
has no Done column (Done lives in the tracker); a Done item has its function in a header, so the header check
covers it. Finding: `12-cli-and-api.md:<line>: ovt_name: declared in §12.3.x, no header, no owning work item`.

Each finding is printed as `path:line: ovt_name: reason`.

Exit 0 when the lists agree (or were written), 1 naming every difference, 2 when an input cannot be read.
Run with `python -I`; the standard library only.
"""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

HEADER_DIR = Path("core/include/ovt")
MAP_FILE = Path("core/ovt_core.map")
EXPORTS_FILE = Path("core/ovt_core.exports")
VERSION_HEADER = HEADER_DIR / "version.h"

# `OVT_API <return type> ovt_name(`; the return type never contains parentheses, the parameters may span lines.
_DECL = re.compile(r"^OVT_API\s+[^()]*?\b(ovt_[a-z0-9_]+)\s*\(", re.MULTILINE)
_MAP_NODE = re.compile(r"^OVT_(\d+)\.(\d+)\s*\{", re.MULTILINE)
_API_VERSION = re.compile(r"^#define OVT_API_VERSION_(MAJOR|MINOR) (\d+)$", re.MULTILINE)

MAP_HEADER = """/* SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Linker version script of libovt_core (chapter 12 §12.3.2, WI-1.511; applied by cmake/OvtExport.cmake on ELF
 * platforms). The C API of core/include/ovt/*.h is the whole export set: every other symbol, the C++ modules
 * and the statically linked third-party code included, stays local. The version node is the C API version of
 * ovt/version.h; a minor release that adds functions appends a node OVT_<major>.<minor> { ... } OVT_<major>.<prev>;
 * (a function never moves between nodes). One symbol per line, sorted, so that a work item adding a function
 * produces a one-line diff. tools/check_c_api.py keeps this file, core/ovt_core.exports and the headers equal
 * (`--write` regenerates both lists). */
"""

EXPORTS_HEADER = """# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Exported-symbols list of libovt_core for Apple ld (-exported_symbols_list; chapter 12 §12.3.2, WI-1.511), the
# macOS counterpart of core/ovt_core.map: the same C API, with the Mach-O leading underscore. Sorted, one symbol
# per line; regenerated by `tools/check_c_api.py --write`, which also checks the three lists against each other.
"""


def declared_functions(source_dir: Path) -> set[str]:
    """Every OVT_API function declared in the C11 headers (ovt/*.h; not ovt/abi, not ovt/cxx)."""
    names: set[str] = set()
    for header in sorted((source_dir / HEADER_DIR).glob("*.h")):
        names.update(_DECL.findall(header.read_text(encoding="utf-8")))
    return names


def read_list(path: Path, strip_underscore: bool) -> set[str]:
    """Symbol names from a version script or an exported-symbols list (comments and keywords skipped)."""
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    names: set[str] = set()
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip().rstrip(";")
        if not line or line in {"global:", "local:", "*", "{", "}"} or line.endswith("{") or line.startswith("}"):
            continue
        if strip_underscore and line.startswith("_"):
            line = line[1:]
        names.add(line)
    return names


def api_version(source_dir: Path) -> tuple[int, int]:
    found = dict(_API_VERSION.findall((source_dir / VERSION_HEADER).read_text(encoding="utf-8")))
    return int(found["MAJOR"]), int(found["MINOR"])


def render_map(names: set[str], version: tuple[int, int]) -> str:
    body = "".join(f"    {n};\n" for n in sorted(names))
    return f"{MAP_HEADER}OVT_{version[0]}.{version[1]} {{\n  global:\n{body}  local:\n    *;\n}};\n"


def render_exports(names: set[str]) -> str:
    return EXPORTS_HEADER + "".join(f"_{n}\n" for n in sorted(names))


def library_symbols(library: Path, nm: str) -> set[str]:
    """Defined symbols of the dynamic symbol table (Linux: nm -D; macOS: nm -g on the dylib)."""
    is_macho = library.suffix == ".dylib" or ".dylib." in library.name
    args = [nm, "-g", "--defined-only", str(library)] if is_macho else [nm, "-D", "--defined-only", str(library)]
    out = subprocess.run(args, check=True, capture_output=True, text=True).stdout
    names: set[str] = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        kind, name = parts[-2], parts[-1].split("@", 1)[0]  # nm -D prints the version as name@@OVT_1.0
        if kind == "A":  # the version node itself (OVT_1.0) is an absolute symbol
            continue
        names.add(name[1:] if is_macho and name.startswith("_") else name)
    return names


def report(label: str, names: set[str]) -> int:
    for n in sorted(names):
        print(f"{label}: {n}")
    return len(names)


# --sources (WI-1.511b): definitions of the declared functions and the shape of their bodies.
_DEF = re.compile(r"^[^\n;{}()#/]*?\b(ovt_[a-z0-9_]+)\s*\(", re.MULTILINE)
_STRIP = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.DOTALL)
_CALL = re.compile(r"(\.|->|::)?\s*\b([A-Za-z_]\w*)\s*\(")
_NOT_CALLS = {"if", "for", "while", "switch", "return", "sizeof", "alignof", "decltype", "noexcept", "catch", "delete"}
_GUARD_CALL = re.compile(r"\b(?:\w*guarded\w*|jobs::run)\s*\(")
_ENTRY = re.compile(
    r"^(?:return\s+|\(void\)\s*)(?:[\w:]+::)?\w*guarded\w*\s*\(|^(?:ovt::)?api::clear_last_error\(\)\s*;"
)
_CATCH_ALL = re.compile(
    r"catch\s*\(\s*\.\.\.\s*\)\s*\{[^{}]*\b(?:record_current_exception|status_of_current_exception)\s*\("
)
_DECL_END = re.compile(r"^OVT_API\s[^()]*?\b(ovt_[a-z0-9_]+)\s*\(", re.MULTILINE)


def _blank(match: re.Match[str]) -> str:
    """Comments and literals replaced by spaces, newlines kept, so offsets and line numbers stay valid."""
    return "".join(ch if ch == "\n" else " " for ch in match.group(0))


def _close(text: str, start: int, open_ch: str, close_ch: str) -> int:
    """Index just past the bracket that closes the one opened before `start`."""
    depth, i = 1, start
    while depth and i < len(text):
        depth += text[i] == open_ch
        depth -= text[i] == close_ch
        i += 1
    return i


def _is_trivial(body: str) -> bool:
    if re.search(r"\b(new|throw|try)\b", body):
        return False
    for m in _CALL.finditer(body):
        prefix, name = m.group(1), m.group(2)
        if name in _NOT_CALLS or name.endswith("_cast"):
            continue
        if prefix in {".", "->"} and re.match(r"\s*\)", body[m.end() :]):
            continue  # an argument-less accessor of the handle
        before = body[max(0, m.start(2) - 12) : m.start(2)]
        if before.endswith(("ovt::api::", " api::")):
            continue
        return False
    return True


def _is_guarded(body: str) -> bool:
    first = body.strip()
    if not _ENTRY.match(first):
        return False
    if first.startswith(("return", "(void)")):
        return True
    rest = first[first.index(";") + 1 :]
    return bool(_GUARD_CALL.search(rest) or _CATCH_ALL.search(rest) or _is_trivial(rest))


def check_sources(source_dir: Path, declared: set[str]) -> list[str]:
    """Findings of the rule 8 lint, `path:line: name: reason`, in file order."""
    findings: list[str] = []
    for header in sorted((source_dir / HEADER_DIR).glob("*.h")):
        text = header.read_text(encoding="utf-8")
        for m in _DECL_END.finditer(text):
            end = _close(text, m.end(), "(", ")")
            if not re.match(r"\s*OVT_NOEXCEPT\s*;", text[end:]):
                line = text.count("\n", 0, m.start()) + 1
                rel = header.relative_to(source_dir)
                findings.append(f"{rel}:{line}: {m.group(1)}: declaration does not end with OVT_NOEXCEPT")
    defined: set[str] = set()
    for src in sorted((source_dir / "core" / "src").rglob("*.cpp")):
        text = _STRIP.sub(_blank, src.read_text(encoding="utf-8"))
        rel = src.relative_to(source_dir)
        for m in _DEF.finditer(text):
            name = m.group(1)
            if name not in declared:
                continue
            params_end = _close(text, m.end(), "(", ")")
            spec = re.match(r"\s*(noexcept\b)?\s*([{;])", text[params_end:])
            if spec is None or spec.group(2) == ";":
                continue  # a call or a declaration, not a definition
            defined.add(name)
            line = text.count("\n", 0, m.start()) + 1
            if spec.group(1) is None:
                findings.append(f"{rel}:{line}: {name}: definition is not noexcept")
                continue
            body_start = params_end + spec.end()
            body = text[body_start : _close(text, body_start, "{", "}") - 1]
            returns_status = re.search(r"\bovt_status\b", m.group(0)) is not None
            if (returns_status or not _is_trivial(body)) and not _is_guarded(body):
                findings.append(
                    f"{rel}:{line}: {name}: neither trivial nor guarded (first statement must enter "
                    "ovt::api::guarded() or call ovt::api::clear_last_error(), see --help)"
                )
    for name in sorted(declared - defined):
        findings.append(f"{HEADER_DIR}: {name}: declared but no definition found under core/src/")
    return findings


# --spec (WI-1.513): the §12.3 code blocks of chapter 12 against the headers and the work-item blocks.
SPEC_DIR = Path("docs/spec")
SPEC_API_DOC = "12-cli-and-api.md"
# A C declaration at the start of a line: a return type (words, `*`, spaces), then `ovt_name(`. Calls in the
# §12.3.15 example are indented or follow `if (`, and `typedef void (*ovt_log_fn)(` has no return-type word.
_SPEC_DECL = re.compile(r"^(?:[A-Za-z_]\w*[\s*]+)+(ovt_[a-z0-9_]+)\s*\(")
_SPEC_BLOCK_HEADING = re.compile(r"^### (WI-[0-9A]\.\d{3}[a-z]?)\b")
_SPEC_SECTION = re.compile(r"^### (12\.3\.\d+)\b")


def spec_declarations(spec_dir: Path) -> list[tuple[int, str, str]]:
    """(line, section, name) of every function declared in a §12.3 ```c block, in document order."""
    out: list[tuple[int, str, str]] = []
    in_section, in_code, section = False, False, ""
    for n, raw in enumerate((spec_dir / SPEC_API_DOC).read_text(encoding="utf-8").splitlines(), start=1):
        if raw.startswith("## "):
            in_section = raw.startswith("## 12.3 ")
            in_code = False
            continue
        if not in_section:
            continue
        if m := _SPEC_SECTION.match(raw):
            section = m.group(1)
            continue
        if raw.startswith("```"):
            in_code = raw.startswith("```c") and not in_code
            continue
        if not in_code or section == "12.3.15":
            continue
        line = re.sub(r"/\*.*?\*/", " ", raw)  # comments on the same line
        for statement in line.split(";"):  # §12.3.12 puts three declarations on one line
            statement = statement.strip()
            m = _SPEC_DECL.match(statement)
            if m is None:
                continue
            out.append((n, section, m.group(1)))
            # `const char* ovt_a(uint8_t), *ovt_b(uint8_t)`: the further declarators of the statement. The parameter
            # lists are removed first, so that a parameter named ovt_* is not taken for a function.
            flat = statement
            while (shorter := re.sub(r"\([^()]*\)", "", flat)) != flat:
                flat = shorter
            out.extend(
                (n, section, name) for name in re.findall(r"\b(ovt_[a-z0-9_]+)\s*(?=,|$)", flat) if name != m.group(1)
            )
    return out


def work_item_block_names(spec_dir: Path) -> set[str]:
    """Every ovt_ identifier mentioned inside a `### WI-` block of any spec chapter."""
    names: set[str] = set()
    for path in sorted(spec_dir.glob("*.md")):
        in_block = False
        for raw in path.read_text(encoding="utf-8").splitlines():
            if _SPEC_BLOCK_HEADING.match(raw):
                in_block = True
            elif raw.startswith("#"):
                in_block = False
            elif in_block:
                names.update(re.findall(r"\b(ovt_[a-z0-9_]+)\b", raw))
    return names


def check_spec(source_dir: Path, declared: set[str]) -> tuple[list[str], int]:
    """Findings of the spec => owner check and the number of §12.3 declarations read."""
    spec_dir = source_dir / SPEC_DIR
    decls = spec_declarations(spec_dir)
    owned = work_item_block_names(spec_dir)
    findings = [
        f"{SPEC_API_DOC}:{line}: {name}: declared in §{section}, no header, no owning work item"
        for line, section, name in decls
        if name not in declared and name not in owned
    ]
    return findings, len(decls)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", maxsplit=1)[0])
    parser.add_argument("--source-dir", type=Path, default=Path("."))
    parser.add_argument("--library", type=Path, help="a built libovt_core to compare with the headers")
    parser.add_argument("--nm", default=shutil.which("nm") or "nm")
    parser.add_argument("--write", action="store_true", help="regenerate ovt_core.map and ovt_core.exports")
    parser.add_argument("--sources", action="store_true", help="check rule 8 (noexcept, guard) on core/src/")
    parser.add_argument("--spec", action="store_true", help="every §12.3 declaration has a header or an owning WI")
    args = parser.parse_args(argv)
    src: Path = args.source_dir
    try:
        declared = declared_functions(src)
        version = api_version(src)
        if not declared:
            print(f"no OVT_API declaration found under {src / HEADER_DIR}", file=sys.stderr)
            return 2
        if args.sources:
            findings = check_sources(src, declared)
            for f in findings:
                print(f)
            if findings:
                return 1
            print(f"{len(declared)} C API definitions: noexcept, and trivial or guarded")
            return 0
        if args.spec:
            findings, count = check_spec(src, declared)
            for f in findings:
                print(f)
            if findings:
                return 1
            print(f"{count} §12.3 declarations: each in a header or named by a work-item block")
            return 0
        if args.write:
            (src / MAP_FILE).write_text(render_map(declared, version), encoding="utf-8")
            (src / EXPORTS_FILE).write_text(render_exports(declared), encoding="utf-8")
            print(f"wrote {len(declared)} symbols to {MAP_FILE} and {EXPORTS_FILE}")
            return 0
        in_map = read_list(src / MAP_FILE, strip_underscore=False)
        in_exports = read_list(src / EXPORTS_FILE, strip_underscore=True)
    except (OSError, KeyError) as e:
        print(f"cannot read the C API inputs: {e}", file=sys.stderr)
        return 2

    bad = report("not an ovt_ name", {n for n in declared | in_map | in_exports if not n.startswith("ovt_")})
    bad += report("declared in a header but missing from ovt_core.map", declared - in_map)
    bad += report("in ovt_core.map but declared in no header", in_map - declared)
    bad += report("declared in a header but missing from ovt_core.exports", declared - in_exports)
    bad += report("in ovt_core.exports but declared in no header", in_exports - declared)
    map_text = (src / MAP_FILE).read_text(encoding="utf-8")
    nodes = {(int(a), int(b)) for a, b in _MAP_NODE.findall(map_text)}
    if nodes and max(nodes) != version:
        print(f"ovt_core.map newest node OVT_{max(nodes)[0]}.{max(nodes)[1]} differs from OVT_API_VERSION {version}")
        bad += 1
    if (src / MAP_FILE).read_text(encoding="utf-8") != render_map(in_map, version):
        print("ovt_core.map is not in canonical form (run tools/check_c_api.py --write)")
        bad += 1
    if (src / EXPORTS_FILE).read_text(encoding="utf-8") != render_exports(in_exports):
        print("ovt_core.exports is not in canonical form (run tools/check_c_api.py --write)")
        bad += 1

    if args.library is not None:
        try:
            exported = library_symbols(args.library, args.nm)
        except (OSError, subprocess.CalledProcessError) as e:
            print(f"cannot read the symbols of {args.library}: {e}", file=sys.stderr)
            return 2
        bad += report(
            "exported by the library but not an ovt_ symbol", {n for n in exported if not n.startswith("ovt_")}
        )
        bad += report("exported by the library but declared in no header", exported - declared)
        bad += report("declared in a header but not exported by the library", declared - exported)
        if bad == 0:
            print(f"{len(exported)} exported symbols, all declared in core/include/ovt/*.h")
    if bad == 0:
        print(f"{len(declared)} C API functions: headers, ovt_core.map and ovt_core.exports agree")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""CLI golden-test harness and determinism check (chapter 12 §12.6, WI-1.510, FR-CLI-004 / FR-CLI-104).

Drives the built `ovt` executable over the cases of `cases.toml`. For every case it

  1. runs the command twice, each time in a fresh scratch directory with the inputs staged under their own names,
     and requires the two runs to agree byte for byte on stdout, the exit status and every declared output file
     (the determinism loop, §0.7 rule 5);
  2. compares stdout and the output files with the golden files under `golden/cases/` (JSON is compared after the
     normalisation of §12.1.4, everything else byte for byte);
  3. with `--update` (or OVT_UPDATE_GOLDEN=1) rewrites the golden files instead of comparing.

Only the standard library is used (Python 3.11+, `tomllib`): there is no pytest to be missing and no import that
can turn the run into a silent skip. A case that cannot run exits 77 (CTest skip) only when its input is a corpus
file that is not in the cache, and OVT_REQUIRE_CORPORA=1 turns that into a failure (chapter 14 §14.2.4).

Usage (CTest registers one test per case, `cli_golden.<id>`; see cli/tests/CMakeLists.txt):

  golden_runner.py --list                         ids of all cases, one per line
  golden_runner.py --check                        integrity of cases.toml and the golden directory
  golden_runner.py --self-test                    the harness against stub commands (AT2: a timestamp fails)
  golden_runner.py version --ovt <ovt>            `ovt -V` reports a well-formed SemVer version
  golden_runner.py run <id>... --ovt <ovt>        run cases (`run --all` for every case)
  golden_runner.py run <id>... --ovt <ovt> --update

Case fields (cases.toml, see docs/dev/cli-testing.md):
  id        unique, [a-z0-9_]+                          args        argv after the executable
  inputs    ["data:<path under core/tests/data>", "seed:<index_builder seed>=<name>", "corpus:<id>"], optionally
            "=<name>" to choose the staged file name (default: the base name)
  pre       commands run before `args` in the same scratch directory (cache warm-up); not compared
  exit      expected exit status (default 0)            golden     false: determinism only (default true)
  compare   "json" | "bytes" (default: json when stdout parses as JSON, else bytes)
  outputs   files the command writes, compared like stdout (golden `<id>.<name>`)
  timestamps true: the output holds ISO-8601 timestamps and `elapsed_ms`, which are masked in both checks
  tolerance  opt-in float tolerance of a JSON golden comparison (chapter 14 §14.4: the case id ends in `_tol<N>e-<M>`,
            e.g. `_tol1e-6`, and `tolerance` is that number); 0 (default) = exact
  mask_cache_dir true: the output names the cache directory, which is replaced by `@CACHE_DIR@`
  env       extra environment variables
"""

from __future__ import annotations

import argparse
import difflib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CASES = HERE / "cases.toml"
GOLDEN_DIR = HERE / "golden" / "cases"
DATA_DIR = ROOT / "core" / "tests" / "data"
SEEDS_DIR = ROOT / "core" / "tests" / "fuzz" / "corpus" / "index_builder"
SKIP = 77
TIMEOUT_S = 120
VERSION_PLACEHOLDER = "@OVT_VERSION@"
CACHE_DIR_PLACEHOLDER = "@CACHE_DIR@"
SEMVER_RE = re.compile(
    r"(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?(\+[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?"
)
MASK = "<masked>"
TIMESTAMP_RE = re.compile(rb"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d+)?Z")
ELAPSED_RE = re.compile(rb'("elapsed_ms"\s*:\s*)[-+0-9.eE]+')
# The command families of §12.2 that this WI closes (the phase-1 CLI set); `--check` demands a case for each.
FAMILIES = ("info", "probe", "syntax", "index", "frames", "dump", "extract", "cache")
# At least this many cases must run without any corpus file, so that a run in which every corpus case is skipped
# still exercises the CLI (and `ctest -R cli_golden` can never pass with nothing run).
MIN_UNCONDITIONAL_CASES = 12


@dataclass(frozen=True)
class Case:
    id: str
    args: list[str]
    inputs: list[str] = field(default_factory=list)
    pre: list[list[str]] = field(default_factory=list)
    exit: int = 0
    golden: bool = True
    compare: str = ""
    outputs: list[str] = field(default_factory=list)
    timestamps: bool = False
    mask_cache_dir: bool = False
    tolerance: float = 0.0
    env: dict[str, str] = field(default_factory=dict)

    @property
    def needs_corpus(self) -> bool:
        return any(i.startswith("corpus:") for i in self.inputs)

    @property
    def family(self) -> str:
        return self.args[0] if self.args else ""


@dataclass
class Result:
    status: int
    stdout: bytes
    stderr: bytes
    files: dict[str, bytes]


class CaseError(Exception):
    """A case failed; the message is the report."""


class Skip(Exception):
    """A case cannot run here (exit 77)."""


def load_cases(path: Path = CASES) -> list[Case]:
    raw = tomllib.loads(path.read_text(encoding="utf-8"))
    unknown = set(raw) - {"case"}
    if unknown:
        raise CaseError(f"{path}: unknown top-level keys {sorted(unknown)}")
    cases = []
    allowed = set(Case.__dataclass_fields__)
    for entry in raw.get("case", []):
        bad = set(entry) - allowed
        if bad:
            raise CaseError(f"{path}: case {entry.get('id')!r}: unknown keys {sorted(bad)}")
        cases.append(Case(**entry))
    return cases


# ---- Staging inputs ---------------------------------------------------------------------------------------


def corpus_file(corpus_id: str) -> Path | None:
    """The verified file of a corpus cache entry, as core/tests/test_support/corpus.cpp finds it."""
    cache = Path(
        os.environ.get("OVT_CORPORA_DIR") or os.environ.get("OVT_CORPORA_DIR_DEFAULT") or ROOT / "build" / "corpora"
    )
    entry = cache / corpus_id
    ok = entry / ".ok"
    if not ok.is_file():
        return None
    text = ok.read_text(encoding="utf-8").strip()
    primary = None
    if text:
        try:
            primary = json.loads(text).get("primary")
        except (json.JSONDecodeError, AttributeError):
            primary = None
    if primary:
        found = entry / primary
        return found if found.is_file() else None
    files = [p for p in entry.iterdir() if p.is_file() and p.name != ".ok"]
    return files[0] if len(files) == 1 else None


# StreamIndex.source_hash covers the file's mtime_ns (§6.2.8), so the staged copies get one fixed modification time.
FIXED_MTIME_NS = 1_577_836_800 * 1_000_000_000  # 2020-01-01T00:00:00Z


def stage_inputs(case: Case, work: Path) -> None:
    stage_files(case, work)
    for staged in work.iterdir():
        os.utime(staged, ns=(FIXED_MTIME_NS, FIXED_MTIME_NS))


def stage_files(case: Case, work: Path) -> None:
    for spec in case.inputs:
        source, _, name = spec.partition("=")
        kind, _, ref = source.partition(":")
        if kind == "data":
            src = DATA_DIR / ref
            if not src.is_file():
                raise CaseError(f"{case.id}: input {spec}: {src} does not exist")
            shutil.copyfile(src, work / (name or src.name))
        elif kind == "seed":
            src = SEEDS_DIR / f"seed_s_{ref}.bin"
            if not src.is_file():
                raise CaseError(f"{case.id}: input {spec}: {src} does not exist")
            if not name:
                raise CaseError(f"{case.id}: input {spec}: a seed needs =<name> (the extension tells the format)")
            (work / name).write_bytes(src.read_bytes()[1:])  # one selector byte of the fuzz target in front
        elif kind == "corpus":
            src = corpus_file(ref)
            if src is None:
                if os.environ.get("OVT_REQUIRE_CORPORA") == "1":
                    raise CaseError(f"{case.id}: corpus file {ref} is missing and OVT_REQUIRE_CORPORA=1")
                raise Skip(f"corpus file {ref} is not in the cache")
            shutil.copyfile(src, work / (name or src.name))
        else:
            raise CaseError(f"{case.id}: input {spec}: unknown kind {kind!r} (data, seed, corpus)")


# ---- Running ----------------------------------------------------------------------------------------------


def run_once(ovt: Path, case: Case) -> Result:
    """One run of `case` in a fresh scratch directory (the command sees only relative paths)."""
    with tempfile.TemporaryDirectory(prefix="ovt_golden_") as tmp:
        work = Path(tmp)
        stage_inputs(case, work)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("OVT_", "LC_", "LANG"))}
        env.update({"LC_ALL": "C", "OVT_CACHE_DIR": str(work / "cache"), "OVT_THREADS": "1", "NO_COLOR": "1"})
        env.update(case.env)
        for pre in case.pre:
            done = subprocess.run([str(ovt), *pre], cwd=work, env=env, capture_output=True, timeout=TIMEOUT_S)
            if done.returncode != 0:
                raise CaseError(
                    f"{case.id}: pre command {pre} exited {done.returncode}: {done.stderr.decode(errors='replace')}"
                )
        done = subprocess.run(
            [str(ovt), *case.args], cwd=work, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=TIMEOUT_S
        )
        files = {}
        for name in case.outputs:
            path = work / name
            if not path.is_file():
                raise CaseError(f"{case.id}: declared output {name} was not written (exit {done.returncode})")
            files[name] = path.read_bytes()
        stdout = done.stdout
        if case.mask_cache_dir:
            # FR-CLI-104 forbids absolute cache paths, §12.2.13 prints the directory (#1292).
            stdout = stdout.replace(str(work / "cache").encode(), CACHE_DIR_PLACEHOLDER.encode())
        return Result(done.returncode, stdout, done.stderr, files)


def mask_timestamps(data: bytes) -> bytes:
    return ELAPSED_RE.sub(rb"\g<1>0", TIMESTAMP_RE.sub(MASK.encode(), data))


def comparable(case: Case, data: bytes) -> bytes:
    return mask_timestamps(data) if case.timestamps else data


def first_difference(a: bytes, b: bytes) -> str:
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            lo = max(0, i - 24)
            return f"first difference at byte {i}: {a[lo:i + 24]!r} != {b[lo:i + 24]!r}"
    return f"one output is a prefix of the other ({len(a)} vs {len(b)} bytes)"


def check_determinism(case: Case, ovt: Path) -> Result:
    first = run_once(ovt, case)
    second = run_once(ovt, case)
    problems = []
    if first.status != second.status:
        problems.append(f"exit status differs between two runs: {first.status} vs {second.status}")
    if comparable(case, first.stdout) != comparable(case, second.stdout):
        problems.append(
            "stdout differs between two runs (FR-CLI-104): "
            + first_difference(comparable(case, first.stdout), comparable(case, second.stdout))
        )
    for name in case.outputs:
        if comparable(case, first.files[name]) != comparable(case, second.files[name]):
            problems.append(
                f"output file {name} differs between two runs: "
                + first_difference(first.files[name], second.files[name])
            )
    if problems:
        raise CaseError(f"{case.id}: not deterministic:\n  " + "\n  ".join(problems))
    return first


# ---- Golden comparison ------------------------------------------------------------------------------------


def ovt_version(ovt: Path) -> str:
    done = subprocess.run([str(ovt), "-V"], capture_output=True, timeout=TIMEOUT_S, check=True)
    version = str(json.loads(done.stdout)["ovt"])
    if not SEMVER_RE.fullmatch(version):
        raise CaseError(f"`ovt -V` reports {version!r}, which is not a SemVer 2.0.0 version (needed to mask it)")
    return version


def mask_version(data: bytes, version: str) -> bytes:
    """The release number is not part of the golden: `"ovt_version":"<v>"` becomes `@OVT_VERSION@`.

    Without this every release bump would change every golden (#1290)."""
    pattern = re.compile(rb'("ovt_version"\s*:\s*)"' + re.escape(version.encode()) + rb'"')
    return pattern.sub(rb'\g<1>"' + VERSION_PLACEHOLDER.encode() + rb'"', data)


def normalise_json(value):
    """§12.1.4: `(u)long` members are strings above 2^53 (compare as integers); floats compare as the doubles that
    their shortest round-trip spellings denote, whatever the spelling."""
    if isinstance(value, dict):
        return {k: normalise_json(v) for k, v in value.items()}
    if isinstance(value, list):
        return [normalise_json(v) for v in value]
    if isinstance(value, str) and re.fullmatch(r"-?[0-9]{16,}", value) and abs(int(value)) > 2**53:
        return int(value)
    return value


def parse_json(data: bytes):
    return normalise_json(json.loads(data.decode("utf-8"), parse_float=lambda s: float(s)))


def _is_number(v) -> bool:
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def equal_within(a, b, tol: float) -> bool:
    """Structural equality where two floats may differ by `tol` (absolute, or relative to the larger magnitude).

    Integers, strings, booleans, null, keys and array lengths stay exact. Without a tolerance a float and an integer
    never match; with one, a number the writer printed without a fraction (`2`) matches a float next to it (`2.0000001`).

    SPEC-ASSUMPTION(#1338): §14.4 names the tolerance in the test name but not its meaning; this is the combined rule."""
    if tol > 0 and _is_number(a) and _is_number(b) and (isinstance(a, float) or isinstance(b, float)):
        return abs(a - b) <= tol * max(1.0, abs(a), abs(b))
    if isinstance(a, float) and isinstance(b, float):
        return abs(a - b) <= tol * max(1.0, abs(a), abs(b))
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(equal_within(a[k], b[k], tol) for k in a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(equal_within(x, y, tol) for x, y in zip(a, b))
    return type(a) is type(b) and a == b


TOL_SUFFIX_RE = re.compile(r"_tol([0-9]+(?:\.[0-9]+)?e-[0-9]+)$")


def is_json(data: bytes) -> bool:
    try:
        parse_json(data)
        return True
    except (ValueError, UnicodeDecodeError):
        return False


def render_diff(name: str, want: bytes, got: bytes, as_json: bool) -> str:
    try:
        if as_json:
            a = json.dumps(parse_json(want), indent=1, sort_keys=True).splitlines()
            b = json.dumps(parse_json(got), indent=1, sort_keys=True).splitlines()
        else:
            a = want.decode("utf-8").splitlines()
            b = got.decode("utf-8").splitlines()
    except (ValueError, UnicodeDecodeError):
        return first_difference(want, got)
    lines = list(difflib.unified_diff(a, b, f"golden/{name}", f"actual/{name}", lineterm="", n=2))
    return "\n".join(lines[:60]) + ("\n..." if len(lines) > 60 else "")


def golden_path(case: Case, name: str | None, golden_dir: Path) -> Path:
    return golden_dir / (case.id + (f".{name}" if name else ".stdout"))


def compare_one(case: Case, name: str | None, actual: bytes, golden_dir: Path, update: bool) -> str | None:
    path = golden_path(case, name, golden_dir)
    actual = comparable(case, actual)
    as_json = case.compare == "json" or (case.compare == "" and name is None and is_json(actual))
    if update:
        golden_dir.mkdir(parents=True, exist_ok=True)
        path.write_bytes(actual)
        return None
    if not path.is_file():
        return f"golden file {path} is missing (run with --update and review the new file)"
    want = path.read_bytes()
    if as_json:
        try:
            if equal_within(parse_json(want), parse_json(actual), case.tolerance):
                return None
        except ValueError:
            pass
    elif want == actual:
        return None
    return f"{path.name} differs:\n{render_diff(path.name, want, actual, as_json)}"


def run_case(case: Case, ovt: Path, *, update: bool, golden_dir: Path = GOLDEN_DIR) -> None:
    """Raises CaseError (failure) or Skip."""
    result = check_determinism(case, ovt)
    if result.status != case.exit:
        raise CaseError(
            f"{case.id}: exit status {result.status}, expected {case.exit}\nstderr: {result.stderr.decode(errors='replace')[:2000]}"
        )
    if not case.golden:
        return
    version = ovt_version(ovt)
    problems = []
    outputs: list[tuple[str | None, bytes]] = [(None, mask_version(result.stdout, version))]
    outputs += [(n, mask_version(d, version)) for n, d in result.files.items()]
    for name, data in outputs:
        problem = compare_one(case, name, data, golden_dir, update)
        if problem:
            problems.append(problem)
    if problems:
        raise CaseError(f"{case.id}: " + "\n".join(problems))


# ---- Integrity check --------------------------------------------------------------------------------------


def check_cases(cases: list[Case], golden_dir: Path = GOLDEN_DIR) -> list[str]:
    problems = []
    seen = set()
    for c in cases:
        if not re.fullmatch(r"[a-z0-9_]+", c.id):
            problems.append(f"case id {c.id!r} must match [a-z0-9_]+")
        if c.id in seen:
            problems.append(f"duplicate case id {c.id}")
        seen.add(c.id)
        if not c.args:
            problems.append(f"{c.id}: empty args")
        if c.compare not in ("", "json", "bytes"):
            problems.append(f"{c.id}: compare must be json or bytes")
        tol_suffix = TOL_SUFFIX_RE.search(c.id)
        if c.tolerance < 0:
            problems.append(f"{c.id}: tolerance must not be negative")
        elif c.tolerance > 0 and not (tol_suffix and float(tol_suffix.group(1)) == c.tolerance):
            problems.append(
                f"{c.id}: tolerance {c.tolerance:g} must be stated in the id as `_tol{c.tolerance:g}` (§14.4)"
            )
        elif c.tolerance == 0 and tol_suffix:
            problems.append(f"{c.id}: the id states a tolerance but `tolerance` is not set")
        if c.tolerance > 0 and (not c.golden or c.compare == "bytes"):
            problems.append(f"{c.id}: tolerance applies to JSON goldens only")
    families = {c.family for c in cases}
    for f in FAMILIES:
        if f not in families:
            problems.append(f"no case for `ovt {f}` (§12.2)")
    unconditional = [c for c in cases if not c.needs_corpus]
    if len(unconditional) < MIN_UNCONDITIONAL_CASES:
        problems.append(
            f"only {len(unconditional)} cases run without a corpus file, need {MIN_UNCONDITIONAL_CASES} so that a run "
            "with every corpus case skipped still checks the CLI"
        )
    expected = set()
    for c in cases:
        if c.golden:
            expected.add(golden_path(c, None, golden_dir).name)
            expected.update(golden_path(c, n, golden_dir).name for n in c.outputs)
    present = {p.name for p in golden_dir.glob("*") if p.is_file()} if golden_dir.is_dir() else set()
    problems += [f"golden file {n} has no case" for n in sorted(present - expected)]
    problems += [f"golden file {n} is missing" for n in sorted(expected - present)]
    return problems


# ---- Self test (acceptance test 2: a timestamp fails the determinism loop) ----------------------------------

_STUB = """\
import sys, time
if sys.argv[1:] == ["-V"]:
    print('{"ovt": "9.9.9"}')
elif sys.argv[1:2] == ["stamp"]:
    print('{"ovt_version":"9.9.9","t":%d}' % time.time_ns())
elif sys.argv[1:2] == ["stamp_masked"]:
    print('{"t":"%s","elapsed_ms":%d}' % (time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), time.time_ns()))
else:
    print('{"ovt_version":"9.9.9","value":18446744073709551615,"f":0.1}')
"""


class SelfTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ovt_golden_self_"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        script = self.tmp / "stub.py"
        script.write_text(_STUB)
        wrapper = self.tmp / "ovt"
        wrapper.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{script}" "$@"\n')
        wrapper.chmod(0o755)
        self.ovt = wrapper
        self.golden = self.tmp / "golden"

    def test_timestamp_fails_determinism(self):
        with self.assertRaisesRegex(CaseError, "not deterministic"):
            run_case(Case(id="stamp", args=["stamp"]), self.ovt, update=True, golden_dir=self.golden)

    def test_masked_timestamps_pass_when_declared(self):
        case = Case(id="stamp_masked", args=["stamp_masked"], timestamps=True)
        run_case(case, self.ovt, update=True, golden_dir=self.golden)
        run_case(case, self.ovt, update=False, golden_dir=self.golden)

    def test_undeclared_timestamps_are_not_masked(self):
        with self.assertRaisesRegex(CaseError, "not deterministic"):
            run_case(Case(id="stamp_masked", args=["stamp_masked"]), self.ovt, update=True, golden_dir=self.golden)

    def test_golden_round_trip_and_mismatch(self):
        case = Case(id="stable", args=["stable"])
        with self.assertRaisesRegex(CaseError, "missing"):
            run_case(case, self.ovt, update=False, golden_dir=self.golden)
        run_case(case, self.ovt, update=True, golden_dir=self.golden)
        run_case(case, self.ovt, update=False, golden_dir=self.golden)
        self.assertIn(VERSION_PLACEHOLDER, (self.golden / "stable.stdout").read_text())
        (self.golden / "stable.stdout").write_text('{"ovt_version":"@OVT_VERSION@","value":1,"f":0.1}')
        with self.assertRaisesRegex(CaseError, "differs"):
            run_case(case, self.ovt, update=False, golden_dir=self.golden)

    def test_json_normalisation(self):
        self.assertEqual(parse_json(b'{"a":"18446744073709551615"}'), parse_json(b'{"a": 18446744073709551615}'))
        self.assertEqual(parse_json(b"[0.1]"), parse_json(b"[0.10]"))
        self.assertNotEqual(parse_json(b'{"a":"12"}'), parse_json(b'{"a":12}'))

    def test_version_must_be_semver(self):
        self.assertEqual(ovt_version(self.ovt), "9.9.9")
        for bad in ("1.2", "v1.2.3", "01.2.3", "1.2.3.4", "dev"):
            self.assertIsNone(SEMVER_RE.fullmatch(bad), bad)
        for good in ("0.1.0", "1.0.0-rc.1", "1.2.3+build.5", "1.0.0-rc113+g1a2b"):
            self.assertIsNotNone(SEMVER_RE.fullmatch(good), good)

    def test_tolerance_is_opt_in_and_floats_only(self):
        a, b = parse_json(b'{"x":[0.26088741,3],"s":"a"}'), parse_json(b'{"x":[0.26088747,3],"s":"a"}')
        self.assertFalse(equal_within(a, b, 0.0))
        self.assertFalse(equal_within(a, b, 1e-9))
        self.assertTrue(equal_within(a, b, 1e-6))
        self.assertFalse(equal_within(parse_json(b"[3]"), parse_json(b"[4]"), 1e-6))
        self.assertFalse(equal_within(parse_json(b"[1.0]"), parse_json(b"[1]"), 0.0))
        # the writer prints a whole-number double without a fraction: 2 on one machine, 2.0000001 on another
        self.assertTrue(equal_within(parse_json(b"[2]"), parse_json(b"[2.0000001]"), 1e-6))
        self.assertFalse(equal_within(parse_json(b"[2]"), parse_json(b"[2.1]"), 1e-6))
        self.assertFalse(equal_within(parse_json(b"[true]"), parse_json(b"[1.0]"), 1e-6))
        self.assertFalse(equal_within(parse_json(b'{"a":1.0}'), parse_json(b'{"b":1.0}'), 1e-6))

    def test_tolerance_case_end_to_end(self):
        stable = Case(id="stable_tol1e-6", args=["stable"], tolerance=1e-6)
        run_case(stable, self.ovt, update=True, golden_dir=self.golden)
        path = self.golden / "stable_tol1e-6.stdout"
        path.write_text('{"ovt_version":"@OVT_VERSION@","value":18446744073709551615,"f":0.1000004}')
        run_case(stable, self.ovt, update=False, golden_dir=self.golden)
        path.write_text('{"ovt_version":"@OVT_VERSION@","value":18446744073709551615,"f":0.1001}')
        with self.assertRaisesRegex(CaseError, "differs"):
            run_case(stable, self.ovt, update=False, golden_dir=self.golden)
        exact = Case(id="stable", args=["stable"])
        run_case(exact, self.ovt, update=True, golden_dir=self.golden)
        (self.golden / "stable.stdout").write_text(
            '{"ovt_version":"@OVT_VERSION@","value":18446744073709551615,"f":0.1000004}'
        )
        with self.assertRaisesRegex(CaseError, "differs"):
            run_case(exact, self.ovt, update=False, golden_dir=self.golden)

    def test_check_ties_tolerance_to_the_id(self):
        base = [Case(id=f"c{i}", args=[FAMILIES[i % len(FAMILIES)]]) for i in range(40)]
        for bad in (
            Case(id="x", args=["info"], tolerance=1e-6),
            Case(id="x_tol1e-6", args=["info"]),
            Case(id="x_tol1e-5", args=["info"], tolerance=1e-6),
            Case(id="x_tol1e-6", args=["info"], tolerance=1e-6, golden=False),
        ):
            self.assertTrue(any("tolerance" in p for p in check_cases(base + [bad], self.golden)), bad)
        good = check_cases(base + [Case(id="x_tol1e-6", args=["info"], tolerance=1e-6)], self.golden)
        self.assertFalse(any("tolerance" in p for p in good), good)

    def test_exit_status_is_checked(self):
        with self.assertRaisesRegex(CaseError, "exit status 0, expected 3"):
            run_case(Case(id="stable", args=["stable"], exit=3), self.ovt, update=True, golden_dir=self.golden)

    def test_missing_corpus_skips_or_fails(self):
        case = Case(id="c", args=["stable"], inputs=["corpus:does_not_exist"])
        saved = os.environ.pop("OVT_REQUIRE_CORPORA", None)
        try:
            with self.assertRaises(Skip):
                run_case(case, self.ovt, update=False, golden_dir=self.golden)
            os.environ["OVT_REQUIRE_CORPORA"] = "1"
            with self.assertRaisesRegex(CaseError, "OVT_REQUIRE_CORPORA"):
                run_case(case, self.ovt, update=False, golden_dir=self.golden)
        finally:
            os.environ.pop("OVT_REQUIRE_CORPORA", None)
            if saved is not None:
                os.environ["OVT_REQUIRE_CORPORA"] = saved

    def test_check_flags_a_run_that_could_skip_everything(self):
        cases = [
            Case(id=f"c{i}", args=[f for f in FAMILIES][i % len(FAMILIES) :][:1], inputs=["corpus:x"])
            for i in range(20)
        ]
        problems = check_cases(cases, self.golden)
        self.assertTrue(any("without a corpus file" in p for p in problems), problems)


# ---- Main -------------------------------------------------------------------------------------------------


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--list", action="store_true", help="print the case ids")
    parser.add_argument("--check", action="store_true", help="check cases.toml and the golden directory")
    parser.add_argument("--self-test", action="store_true", help="run the harness against stub commands")
    sub = parser.add_subparsers(dest="command")
    ver = sub.add_parser("version", help="check that `ovt -V` is well-formed SemVer")
    ver.add_argument("--ovt", default=os.environ.get("OVT_CLI", ""))
    run = sub.add_parser("run", help="run cases")
    run.add_argument("ids", nargs="*")
    run.add_argument("--all", action="store_true")
    run.add_argument("--ovt", default=os.environ.get("OVT_CLI", ""), help="the ovt executable (default: $OVT_CLI)")
    run.add_argument("--update", action="store_true", default=os.environ.get("OVT_UPDATE_GOLDEN") == "1")
    args = parser.parse_args(argv)

    if args.self_test:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(SelfTest)
        outcome = unittest.TextTestRunner(verbosity=1).run(suite)
        # A run that executed no test must not pass.
        return 0 if outcome.wasSuccessful() and outcome.testsRun > 0 else 1
    try:
        cases = load_cases()
    except (CaseError, tomllib.TOMLDecodeError, TypeError) as err:
        print(f"error: {err}", file=sys.stderr)
        return 1
    if args.list:
        print("\n".join(c.id for c in cases))
        return 0
    if args.check:
        problems = check_cases(cases)
        for p in problems:
            print(f"error: {p}", file=sys.stderr)
        if not problems:
            print(f"ok: {len(cases)} cases, {sum(1 for c in cases if not c.needs_corpus)} without a corpus file")
        return 1 if problems else 0
    if args.command not in ("run", "version"):
        parser.print_help()
        return 2
    ovt = Path(args.ovt)
    if not ovt.is_file() or not os.access(ovt, os.X_OK):
        print(f"error: --ovt (or OVT_CLI) must name the built ovt executable, got {args.ovt!r}", file=sys.stderr)
        return 2
    if args.command == "version":
        try:
            print(f"ok: ovt -V reports {ovt_version(ovt)}")
            return 0
        except (CaseError, ValueError, KeyError, subprocess.SubprocessError) as err:
            print(f"FAIL: {err}", file=sys.stderr)
            return 1
    by_id = {c.id: c for c in cases}
    wanted = list(by_id) if args.all else args.ids
    if not wanted:
        print("error: name at least one case or pass --all", file=sys.stderr)
        return 2
    skipped = failed = 0
    for cid in wanted:
        if cid not in by_id:
            print(f"error: no case {cid!r}", file=sys.stderr)
            return 2
        try:
            run_case(by_id[cid], ovt, update=args.update)
            print(f"{'updated' if args.update else 'pass'}: {cid}")
        except Skip as why:
            skipped += 1
            print(f"skip: {cid}: {why}")
        except CaseError as err:
            failed += 1
            print(f"FAIL: {err}", file=sys.stderr)
        except subprocess.TimeoutExpired:
            failed += 1
            print(f"FAIL: {cid}: timed out after {TIMEOUT_S} s", file=sys.stderr)
    if failed:
        return 1
    return SKIP if skipped == len(wanted) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

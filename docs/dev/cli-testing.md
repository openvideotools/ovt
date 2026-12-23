<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->

# CLI golden tests

How the `ovt` command line is tested end to end (chapter 12 §12.6, FR-CLI-004, FR-CLI-104; WI-1.510). The harness
drives the built `ovt` executable, so it checks what a user sees: stdout, the exit status and the files a command
writes. Library behaviour stays with the Catch2 tests under `cli/tests/test_*.cpp` and `core/tests/`.

| File | Role |
|---|---|
| `cli/tests/cases.toml` | One `[[case]]` per command line: arguments, inputs, expected exit status, output files |
| `cli/tests/golden_runner.py` | The runner (standard library only, Python 3.11+); also `--list`, `--check`, `--self-test` |
| `cli/tests/golden/cases/<id>.stdout`, `<id>.<file>` | Golden stdout and golden output files |
| `cli/tests/CMakeLists.txt` | Registers `cli_golden.<id>` for every case, plus `cli_golden.cases_check` and `cli_golden.self_test` |

## Running

```sh
ctest --preset linux-x64-debug -R cli_golden        # all cases (labels fast;golden;cli, so `-L golden` and `pr` run them)
ctest --preset linux-x64-debug -R cli_golden.probe_h264_mp4_json --output-on-failure
python3 -I cli/tests/golden_runner.py run --all --ovt build/linux-x64-debug/cli/ovt    # without CTest
```

## What one case does

1. The inputs are copied into a fresh scratch directory under their own names and their modification time is set to a
   fixed value (`StreamIndex.source_hash` covers `mtime_ns`, chapter 06 §6.2.8). The command runs there with relative
   paths, so `input.path` of the JSON envelope is the same on every machine, and with `LC_ALL=C`, one thread and a
   cache directory inside the scratch directory.
2. It runs a second time in another fresh scratch directory. Exit status, stdout and every declared output file must be
   **byte-identical** to the first run. This is the determinism check of FR-CLI-104: a timestamp, an absolute path, a
   pointer or a thread id in the output fails it, and so does an `elapsed_ms` member.
3. The first run's stdout and output files are compared with the golden files. JSON is compared after the normalisation of
   §12.1.4 (a `(u)long` above 2^53 written as a string equals the same integer; floats equal when they denote the same
   double), so a change of spelling does not matter, a change of value does. Everything else is compared byte for byte.
   `"ovt_version":"<release>"` is replaced by `@OVT_VERSION@` before storing and comparing, so a release bump does not
   touch every golden (#1290).

A case may opt in to a float tolerance, because the last bits of a computed float differ between arm64 and x86-64.
`tolerance = 1e-6` and an id ending in `_tol1e-6` (chapter 14 §14.4 states the tolerance in the test name; `--check`
fails when the two disagree). Two floats then match when they differ by at most `tolerance` times the larger of 1 and their
magnitudes (SPEC-ASSUMPTION(#1338): §14.4 names the tolerance in the test name but not its meaning; the per-path
tolerance files of the C++ golden harness stay absolute). Integers (including `(u)long` strings), strings, keys and
array lengths stay exact, and so does every case
without the field: exact comparison is the default. It applies to JSON goldens only; the determinism loop is always exact,
since one machine must reproduce itself bit for bit.

The JSON writer prints a double in its shortest round-trip form (`fmt` `{}`), so a whole-number double is printed
without a fraction (`2`, never `2.0`) on every platform, and a value just next to a whole number prints with its
digits (`2.0000001`). Two machines can therefore print `2` and `2.0000001` for the same member. With a tolerance, a
number written without a fraction therefore matches a float next to it; without one it never does.

A case sets `mask_cache_dir = true` when the command prints the cache directory (`cache stats`, `cache path`): the runner
fixes `OVT_CACHE_DIR` inside the scratch directory and replaces that path by `@CACHE_DIR@` before the byte-identity
check (FR-CLI-104 forbids absolute cache paths, §12.2.13 prints one; #1292).

`cli_golden.version` checks that `ovt -V` reports a well-formed SemVer 2.0.0 version, because that string is what the
`@OVT_VERSION@` mask relies on (#1290).

A case sets `timestamps = true` only when the command legitimately prints timestamps (today: `cache list`, whose
`created` and `last_used` come from cache metadata, §12.2.13). The runner then masks ISO-8601 timestamps and
`elapsed_ms` in both checks, and nothing else. `golden = false` makes a case determinism-only; it is used for `-f fb`
output, which embeds the release number in a binary envelope.

## Adding or changing a case

1. Add the `[[case]]` to `cases.toml`. Inputs are `data:<path under core/tests/data>`,
   `seed:<index_builder seed>=<name>` (the fuzz seed without its selector byte; the extension of `<name>` tells the
   format) or `corpus:<manifest id>`; add `=<name>` to choose the staged file name. Use committed inputs wherever
   possible: a `corpus:` case is skipped (CTest "Not Run") when the file is not in the cache, and fails when
   `OVT_REQUIRE_CORPORA=1` (chapter 14 §14.2.4).
2. Generate the golden file and **read it**: `OVT_UPDATE_GOLDEN=1 python3 -I cli/tests/golden_runner.py run <id> --ovt <ovt>`
   (or pass `--update`; add `OVT_CORPORA_DIR=<cache>` for corpus cases).
3. Run the case without `--update`; it must pass twice over.
4. `golden_runner.py --check` (test `cli_golden.cases_check`) fails when a golden file has no case, a case has no golden
   file, a command family of the phase-1 set (`info probe syntax index frames dump extract cache`) has no case, or fewer
   than 12 cases run without a corpus file.

A golden file changes only in a PR that explains why the output changed; the diff of the golden file is the review.

## Why a missing tool or a skipped run cannot pass silently

- The runner needs no pytest. If no Python 3.11 is found at configure time, a CI build (`CI=true`) stops with an
  error; elsewhere CMake prints a warning that the tests are **not** registered.
- `cli_golden.cases_check` fails if fewer than 12 cases are independent of the corpus, so a run in which every corpus case
  is skipped still ran the CLI.
- `cli_golden.self_test` runs the harness against stub commands, including the deliberately broken one of acceptance test
  2 (a command that prints a timestamp must fail the determinism check) and the missing-corpus rule.

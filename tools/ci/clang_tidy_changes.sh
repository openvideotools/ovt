#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Which lines the pull-request clang-tidy job checks (.github/workflows/static-analysis.yml). Used twice with the same
# rule: by the small `clang-tidy-changes` job, which decides whether the macOS clang-tidy job is needed at all (so a
# pull request with no C/C++ or CMake change does not wait for a hosted macOS slot just to skip), and by the clang-tidy
# job itself, which needs the diff.
#
#   tools/ci/clang_tidy_changes.sh <base sha> <diff output file>
#
# What a pull request changes is HEAD against the base branch tip it was merged into. On a pull_request event the
# checkout is GitHub's merge commit (refs/pull/N/merge), whose first parent is that tip. The event's base.sha can lag
# behind that parent (the branch moved on after the event), and diffing against it would add every file main changed
# in between. So the first parent is the base when HEAD is a merge commit; otherwise <base sha> is used.
#
# Writes the -U0 diff of the OVT C/C++ sources (OVT_DIRS), less the files whose change touches only comments, to
# <diff output file> and prints `run=true` when that diff is not empty or a CMakeLists.txt, cmake/, CMakePresets.json
# or tools/check_ovt_flags.py changed, `run=false` otherwise.
# Bash 3.2 compatible (the Mini's /bin/bash).
set -euo pipefail

base="${1:?usage: clang_tidy_changes.sh <base sha> <diff output file>}"
out="${2:?usage: clang_tidy_changes.sh <base sha> <diff output file>}"
dirs="${OVT_DIRS:?OVT_DIRS must name the OVT source directories}"

if git rev-parse --verify --quiet 'HEAD^2' > /dev/null; then base="$(git rev-parse 'HEAD^1')"; fi

specs=()
for d in $dirs; do
  for ext in cpp cc h hpp; do specs+=(":(glob)$d/**/*.$ext"); done
done
# A file whose change touches only comments (tools/ci/comment_only.py: same token stream, no directive comment such
# as NOLINT or clang-format off among the comments that differ) leaves the diff: clang-tidy checks code. Added, deleted
# and renamed files, a file the lexer cannot read with certainty, and every file when python3 is missing stay in.
keep=()
dropped=0
py="$(command -v python3 || true)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
while IFS= read -r -d '' status && IFS= read -r -d '' path; do
  if [ "$status" = M ] && [ -n "$py" ] \
    && git show "$base:$path" > "$tmp/old" 2> /dev/null && git show "HEAD:$path" > "$tmp/new" 2> /dev/null \
    && "$py" -I "$(dirname "$0")/comment_only.py" "$tmp/old" "$tmp/new" 2> /dev/null; then
    echo "clang_tidy_changes: comments only, not linted: $path" >&2
    dropped=$((dropped + 1))
  else
    keep+=(":(literal)$path")
  fi
done < <(git diff --no-renames --name-status -z "$base" HEAD -- "${specs[@]}")
if [ ${#keep[@]} -gt 0 ]; then
  git diff -U0 --no-renames "$base" HEAD -- "${keep[@]}" > "$out"
else
  : > "$out"
fi
if [ "$dropped" -gt 0 ]; then echo "clang_tidy_changes: $dropped file(s) with comment-only changes left out" >&2; fi
cmake_changed="$(git diff --name-only "$base" HEAD -- ':(glob)**/CMakeLists.txt' 'cmake' CMakePresets.json tools/check_ovt_flags.py | wc -l)"
if [ -s "$out" ] || [ "$cmake_changed" -gt 0 ]; then
  echo "run=true"
else
  echo "run=false"
fi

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
# Writes the -U0 diff of the OVT C/C++ sources (OVT_DIRS) to <diff output file> and prints `run=true` when that diff is
# not empty or a CMakeLists.txt, cmake/, CMakePresets.json or tools/check_ovt_flags.py changed, `run=false` otherwise.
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
git diff -U0 "$base" HEAD -- "${specs[@]}" > "$out"
cmake_changed="$(git diff --name-only "$base" HEAD -- ':(glob)**/CMakeLists.txt' 'cmake' CMakePresets.json tools/check_ovt_flags.py | wc -l)"
if [ -s "$out" ] || [ "$cmake_changed" -gt 0 ]; then
  echo "run=true"
else
  echo "run=false"
fi

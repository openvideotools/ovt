#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-0.606b acceptance test 1 (rename_dry_run): the real tree reports zero hard-coded names (exit 0), and a
# fixture repository with one hard-coded product name in cli/ is reported (exit 1, file:line, --name preview).
# Usage: test_rename_dry_run.sh <repo-root> <work-dir>
set -euo pipefail
root="$1"
work="$2"

"$root/tools/rename_dry_run.sh" >/dev/null

rm -rf "$work"
mkdir -p "$work/tools" "$work/cmake" "$work/cli/src" "$work/app/tests"
cp "$root/tools/rename_dry_run.sh" "$work/tools/"
cp "$root/cmake/OvtBranding.cmake" "$work/cmake/"
printf '// comment mentioning OVT Studio is fine\nconst char* kName = "OVT Studio";\n' >"$work/cli/src/a.cpp"
printf 'title: "OVT Studio"\n' >"$work/app/tests/t.qml"
git -C "$work" init -q
git -C "$work" add -A

set +e
out="$("$work/tools/rename_dry_run.sh" --name Foo 2>&1)"
rc=$?
set -e
[ "$rc" -eq 1 ] || { echo "expected exit 1, got $rc: $out"; exit 1; }
case "$out" in *"cli/src/a.cpp:2:"*) ;; *) echo "occurrence not reported: $out"; exit 1 ;; esac
case "$out" in *"cli/src/a.cpp:1:"*) echo "comment line was reported: $out"; exit 1 ;; esac
case "$out" in *"app/tests"*) echo "test fixture was reported: $out"; exit 1 ;; esac
case "$out" in *'const char* kName = "Foo";'*) ;; *) echo "--name preview missing: $out"; exit 1 ;; esac

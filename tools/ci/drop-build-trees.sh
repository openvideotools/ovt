#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The last step of a self-hosted Mac job: delete this job's build trees under build/ now, instead of leaving them
# until the next job's actions/checkout (`git clean -ffdx`) on this runner. The runners share one disk, and a tree
# left behind kept its space from the other runners' jobs: on 2026-12-29 coverage left 12.8 GB (macos-arm64-debug
# 9.1 GB, coverage 3.7 GB), and build-macos-arm64 then waited 20 minutes for space and failed (#1898). Nothing is
# reused between jobs today (checkout deletes it), so no build gets slower. Files deleted before the next hourly
# local snapshot give their space back at once; blocks a snapshot already holds stay until it is thinned.
#
# Kept: build/vcpkg-archives and build/third_party, which actions/cache saves in its post step after the job's last
# step. Usage: tools/ci/drop-build-trees.sh [workspace]   (default: $GITHUB_WORKSPACE). Only ever touches build/.
# Always exits 0: a deletion that fails prints a ::warning:: instead, so clean-up trouble never turns a job red (the
# next checkout deletes what is left).
set -uo pipefail

root="${1:-${GITHUB_WORKSPACE:-}}"
if [ -z "$root" ] || [ ! -d "$root" ]; then
  echo "::warning::drop-build-trees: no workspace ('$root'), nothing deleted"
  exit 0
fi
build="$root/build"
if [ ! -d "$build" ] || [ -L "$build" ]; then
  echo "drop-build-trees: no build folder in $root"
  exit 0
fi

freed_kb=0 failed=0
for d in "$build"/* "$build"/.[!.]*; do
  [ -e "$d" ] || [ -L "$d" ] || continue
  case "${d##*/}" in vcpkg-archives | third_party) continue ;; esac
  kb="$(du -sk "$d" 2>/dev/null | awk '{ print $1 }')" || kb=0
  case "$kb" in '' | *[!0-9]*) kb=0 ;; esac
  if err="$(rm -rf -- "$d" 2>&1)"; then
    freed_kb=$((freed_kb + kb))
    echo "drop-build-trees: deleted ${d#"$root"/} (${kb} KiB)"
  else
    failed=$((failed + 1))
    echo "::warning::drop-build-trees: could not delete ${d#"$root"/}: ${err:-rm failed}"
  fi
done
echo "drop-build-trees: deleted $((freed_kb / 1024)) MiB under build/ (${failed} failed), kept vcpkg-archives and third_party"
exit 0

#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Fail a self-hosted job at once when its runner's disk is nearly full, with one clear message, instead of letting
# it die later in configure, the build or a cache restore with "No space left on device". setup-ovt runs it first,
# after actions/checkout, whose `git clean -ffdx` has already removed the previous job's build tree on this runner:
# the free space measured here is what this job really has.
#
# Usage: tools/ci/disk-guard.sh [path]   (default: $GITHUB_WORKSPACE, else .)
# OVT_RUNNER_MIN_FREE_GB: fail below this many GB free (default 10). Only reads; deletes nothing, needs no admin rights.
set -euo pipefail

path="${1:-${GITHUB_WORKSPACE:-.}}"
min_gb="${OVT_RUNNER_MIN_FREE_GB:-10}"
case "$min_gb" in '' | *[!0-9]*) echo "::error::OVT_RUNNER_MIN_FREE_GB must be a whole number of GB, got '$min_gb'"; exit 2 ;; esac

# POSIX df output (-P, 1024-byte blocks) is the same on macOS and Linux: the 4th field of line 2 is the free space.
mount="" free_kb=""
read -r mount free_kb < <(df -Pk "$path" 2>/dev/null | awk 'NR == 2 { print $6, $4 }') || true
case "${free_kb:-}" in '' | *[!0-9]*) echo "::error::disk-guard: df gave no free space for $path"; exit 2 ;; esac
free_gb=$((free_kb / 1024 / 1024))
runner="${RUNNER_NAME:-this runner}"

if [ "$free_gb" -lt "$min_gb" ]; then
  echo "::error title=runner disk full::runner disk full: ${free_gb} GB free on ${mount} (${runner}); this job needs at least ${min_gb} GB. Free space on the runner, then re-run."
  exit 1
fi
echo "disk-guard: ${free_gb} GB free on ${mount} (${runner}); need ${min_gb} GB"

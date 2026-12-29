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
# OVT_RUNNER_MIN_FREE_GB: fail below this many GB free. Default: OVT_RUNNER_BASE_GB (5) + this job's own
# OVT_RUNNER_JOB_GB (15 when unset; the Mini jobs set theirs) + OVT_RUNNER_PER_JOB_GB (12) for each job on this machine
# that started before it (Runner.Worker processes, by start time, ties by pid) and less than OVT_RUNNER_FRESH_S seconds
# (1800) ago: an older job has written most of its tree already, so df shows it. So coverage alone needs 20 GB, a PR
# build (10) alone 15 and beside one earlier job 27. The runners of one machine share its disk: on 2026-12-29 three
# Mini jobs took about 25 GB in 20 minutes, and macos-asan beside coverage took it from 21 GB to 2 GB in 6 minutes
# (build trees rewritten in place, with hourly local snapshots keeping the old blocks), although each had passed the
# old flat 10 GB guard (#1898). While too little is free, it looks again every OVT_RUNNER_POLL_S seconds (60) for up
# to OVT_RUNNER_WAIT_S seconds (1200), so a job waits for the jobs before it instead of failing at once.
# Only reads; deletes nothing, needs no admin rights.
set -euo pipefail

path="${1:-${GITHUB_WORKSPACE:-.}}"
base_gb="${OVT_RUNNER_BASE_GB:-5}"
job_gb="${OVT_RUNNER_JOB_GB:-15}"
per_job_gb="${OVT_RUNNER_PER_JOB_GB:-12}"
fresh_s="${OVT_RUNNER_FRESH_S:-1800}"
wait_s="${OVT_RUNNER_WAIT_S:-1200}"
poll_s="${OVT_RUNNER_POLL_S:-60}"
for v in "$base_gb" "$job_gb" "$per_job_gb" "$fresh_s" "${OVT_RUNNER_MIN_FREE_GB:-0}" "$wait_s" "$poll_s"; do
  case "$v" in '' | *[!0-9]*) echo "::error::disk-guard: settings must be whole numbers, got '$v'"; exit 2 ;; esac
done
[ "$poll_s" -gt 0 ] || poll_s=1
runner="${RUNNER_NAME:-this runner}"

# Prints how many Runner.Worker processes started before this job's own (larger elapsed time, ties by lower pid) and
# less than fresh_s seconds ago.
# Without a Runner.Worker among this script's ancestors, every worker counts as earlier.
# OVT_DISK_GUARD_SELF_PID stands in for this script's pid in tests.
workers_before_me() {
  ps -A -o pid= -o ppid= -o etime= -o comm= 2>/dev/null | awk -v me="${OVT_DISK_GUARD_SELF_PID:-$$}" -v fresh="$fresh_s" '
    function secs(t, parts, n, k, d, sum) {
      d = 0
      if (index(t, "-")) { split(t, parts, "-"); d = parts[1]; t = parts[2] }
      n = split(t, parts, ":"); sum = 0
      for (k = 1; k <= n; k++) sum = sum * 60 + parts[k]
      return d * 86400 + sum
    }
    {
      c = $4; for (k = 5; k <= NF; k++) c = c " " $k
      sub(/.*\//, "", c)
      parent[$1] = $2; age[$1] = secs($3); worker[$1] = (c == "Runner.Worker")
    }
    END {
      w = me
      while ((w in parent) && !worker[w] && w > 1) w = parent[w]
      own = (w in worker) && worker[w]
      n = 0
      for (p in worker)
        if (worker[p] && p != w && age[p] < fresh + 0 && (!own || age[p] > age[w] || (age[p] == age[w] && p + 0 < w + 0))) n++
      print n
    }'
}

waited=0
while :; do
  if [ -n "${OVT_RUNNER_MIN_FREE_GB:-}" ]; then
    min_gb="$OVT_RUNNER_MIN_FREE_GB" why="OVT_RUNNER_MIN_FREE_GB"
  else
    before="$(workers_before_me)" || before=0
    case "$before" in '' | *[!0-9]*) before=0 ;; esac
    min_gb=$((base_gb + job_gb + per_job_gb * before))
    why="${base_gb} GB + ${job_gb} GB for this job + ${per_job_gb} GB for each of ${before} Runner.Worker process(es) started before it on this machine in the last ${fresh_s} s"
  fi

  # POSIX df output (-P, 1024-byte blocks) is the same on macOS and Linux: the 4th field of line 2 is the free space.
  mount="" free_kb=""
  read -r mount free_kb < <(df -Pk "$path" 2>/dev/null | awk 'NR == 2 { print $6, $4 }') || true
  case "${free_kb:-}" in '' | *[!0-9]*) echo "::error::disk-guard: df gave no free space for $path"; exit 2 ;; esac
  free_gb=$((free_kb / 1024 / 1024))

  if [ "$free_gb" -ge "$min_gb" ]; then
    echo "disk-guard: found ${free_gb} GB free on ${mount} (${runner}); need ${min_gb} GB (${why})"
    exit 0
  fi
  if [ "$waited" -ge "$wait_s" ]; then
    echo "::error title=runner disk full::runner disk full: found ${free_gb} GB free on ${mount} (${runner}); needed ${min_gb} GB (${why}); waited ${waited} s. Free space on the runner, then re-run."
    exit 1
  fi
  echo "disk-guard: found ${free_gb} GB free on ${mount} (${runner}); need ${min_gb} GB (${why}); looking again in ${poll_s} s (waited ${waited} of ${wait_s} s)"
  sleep "$poll_s"
  waited=$((waited + poll_s))
done

#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Point TMPDIR at the runner's own temp folder (RUNNER_TEMP), which the runner empties at the start of every job, so
# that whatever a job leaves in its temp folder goes with the next job on that runner. On the self-hosted Mac,
# TMPDIR was the user's /var/folders/…/T/, shared by all runners and never emptied: on 2026-12-29 it held 8.4 GB,
# mostly tmpXXXXXXXX folders of 0.4-0.7 GB (most likely aqt's Qt archive downloads: aqt keeps them in a bare
# TemporaryDirectory, which a SIGTERM or SIGKILL leaves behind) and pytest-of-<user>.
#
# Unix socket paths (sun_path) hold 104 bytes on macOS, and the test IPC sockets live under TMPDIR, so the move is
# made only when RUNNER_TEMP is not longer than the current TMPDIR; otherwise TMPDIR stays and a warning says why.
# Usage: tools/ci/runner-tmpdir.sh >> "$GITHUB_ENV"   (prints TMPDIR=<dir> or nothing; messages go to stderr)
set -euo pipefail

new="${RUNNER_TEMP:-}"
old="${TMPDIR:-/tmp}"
old="${old%/}"
if [ -z "$new" ] || [ ! -d "$new" ]; then
  echo "::warning::runner-tmpdir: RUNNER_TEMP is not a folder ('$new'); TMPDIR stays $old" >&2
  exit 0
fi
if [ "${#new}" -gt "${#old}" ]; then
  echo "::warning::runner-tmpdir: RUNNER_TEMP ($new, ${#new} chars) is longer than TMPDIR ($old, ${#old} chars);" \
    "TMPDIR stays, so Unix socket paths do not grow" >&2
  exit 0
fi
echo "runner-tmpdir: TMPDIR=$new (was $old)" >&2
echo "TMPDIR=$new"

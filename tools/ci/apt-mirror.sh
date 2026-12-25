#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Puts the fastest Ubuntu archive mirror first for apt on a GitHub-hosted Ubuntu runner (.github/actions/setup-ovt,
# before any apt-get). The runner image lists azure.archive.ubuntu.com first in /etc/apt/apt-mirrors.txt, and apt's
# mirror method leaves a mirror only when it fails, not when it is slow: on 2026-12-23 from about 13:45Z to 14:45Z
# that mirror served 25 kB/s, so apt-get spent up to 54 minutes on its 90 MB and a job timed out before compiling.
#
#   tools/ci/apt-mirror.sh
#
# Each candidate mirror serves the first 512 KiB of jammy-updates' Packages.xz in at most 10 s; the fastest one goes
# first in the mirror list, and the others stay behind it, in their order, as apt's fallbacks. Nothing changes when
# the image's first mirror is fast enough (OVT_APT_MIN_SPEED bytes/s, default 1 MB/s) or no candidate is faster.
# Never fails the job: a probe or rewrite problem leaves the image's configuration as it was.
#
# OVT_APT_MIRRORS_FILE (default /etc/apt/apt-mirrors.txt) and OVT_APT_SUDO (default sudo) exist for testing.
set -uo pipefail

file="${OVT_APT_MIRRORS_FILE:-/etc/apt/apt-mirrors.txt}"
sudo_cmd="${OVT_APT_SUDO-sudo}"
min_speed="${OVT_APT_MIN_SPEED:-1000000}"
fallbacks=(http://archive.ubuntu.com/ubuntu/ http://us.archive.ubuntu.com/ubuntu/)
log() { echo "apt-mirror: $*"; }

[ -f "$file" ] || {
  log "no $file; leaving apt as configured"
  exit 0
}
# shellcheck source=/dev/null
. /etc/os-release 2>/dev/null || true
codename="${VERSION_CODENAME:-jammy}"

speed() { # bytes/s for the first 512 KiB of the mirror's Packages index, 0 on any error
  local s
  s=$(curl -s -r 0-524287 --max-time 10 -o /dev/null -w '%{speed_download}' \
    "${1%/}/dists/${codename}-updates/main/binary-amd64/Packages.xz" 2>/dev/null) || s=0
  printf '%.0f\n' "${s:-0}" 2>/dev/null || echo 0
}

# The archive mirrors of the file. security.ubuntu.com serves a separate suite, so it is never probed or moved first;
# like every other line it stays in the file, in its order, and is renumbered behind the chosen mirror.
listed=()
while IFS= read -r m; do listed+=("$m"); done < <(awk '{print $1}' "$file" | grep -E '^https?://' |
  grep -v 'security\.ubuntu\.com')
[ "${#listed[@]}" -gt 0 ] || {
  log "no archive mirror in $file; leaving it"
  exit 0
}
first="${listed[0]}"
first_speed=$(speed "$first")
log "$first: ${first_speed} B/s"
if [ "$first_speed" -ge "$min_speed" ]; then
  exit 0
fi

best="$first"
best_speed="$first_speed"
for m in "${listed[@]:1}" "${fallbacks[@]}"; do
  [ "$m" = "$first" ] && continue
  s=$(speed "$m")
  log "$m: ${s} B/s"
  if [ "$s" -gt "$best_speed" ]; then
    best="$m"
    best_speed="$s"
  fi
done
if [ "$best" = "$first" ]; then
  log "no mirror is faster than $first; leaving $file"
  exit 0
fi

echo "::warning::apt-mirror: $first serves ${first_speed} B/s; apt uses $best (${best_speed} B/s) first"
tmp=$(mktemp)
# The best mirror gets priority 1, keeping its other attributes when it is in the file, and every other line keeps
# its place and attributes behind it, renumbered from 2 (apt tries lower priorities first and shuffles equal ones).
awk -v best="$best" '
  function prio(line, p) {
    if (line ~ /priority:[0-9]+/) sub(/priority:[0-9]+/, "priority:" p, line)
    else line = line "\tpriority:" p
    return line
  }
  NF && $1 == best && !seen { seen = 1; first = prio($0, 1); next }
  NF { rest[++n] = $0 }
  END {
    print (seen ? first : best "\tpriority:1")
    for (i = 1; i <= n; i++) print prio(rest[i], i + 1)
  }' "$file" >"$tmp" || : >"$tmp"
if [ ! -s "$tmp" ]; then
  log "could not build the new list; leaving $file"
elif ! $sudo_cmd cp "$tmp" "$file"; then
  log "could not rewrite $file; leaving it"
fi
rm -f "$tmp"
exit 0

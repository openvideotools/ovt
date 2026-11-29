#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# apt-get install inside the ffmpeg container build (tools/ci/ffmpeg-container/Dockerfile), resilient to an Ubuntu
# mirror outage. On 2026-11-29 archive.ubuntu.com and security.ubuntu.com answered HTTP 520 and timed out for hours,
# and the single `apt-get update && apt-get install` of the image failed every hosted Linux job.
#
#   apt-install.sh <package>...      (mirrors in $UBUNTU_MIRRORS, space separated, tried in order)
#
# Up to three rounds over the mirrors, 20 s then 60 s apart. Each try points both stanzas of ubuntu.sources (the
# release pockets and noble-security) at one mirror; every Ubuntu mirror carries all four pockets of the same
# archive, so the packages are the same whichever mirror answers. `--error-on=any` makes apt-get update fail when
# one index fails, instead of exiting 0 with a warning and installing from a half-updated list.
set -eu

sources=/etc/apt/sources.list.d/ubuntu.sources
mirrors="${UBUNTU_MIRRORS:-http://archive.ubuntu.com/ubuntu}"
opts="-q -o Acquire::Retries=3 -o Acquire::http::Timeout=30"
cp "$sources" "$sources.orig"

delay=20
round=1
while [ "$round" -le 3 ]; do
  for mirror in $mirrors; do
    echo "apt-install: round $round, mirror $mirror"
    sed -E "s#^URIs: .*#URIs: ${mirror%/}/#" "$sources.orig" > "$sources"
    # shellcheck disable=SC2086 # $opts is a list of options
    if apt-get update $opts --error-on=any && apt-get install -y $opts --no-install-recommends "$@"; then
      mv "$sources.orig" "$sources"
      apt-get clean
      rm -rf /var/lib/apt/lists/*
      exit 0
    fi
  done
  if [ "$round" -lt 3 ]; then
    echo "apt-install: every mirror failed; next round in ${delay} s"
    sleep "$delay"
    delay=$((delay * 3))
  fi
  round=$((round + 1))
done
echo "apt-install: could not install $* from any of: $mirrors" >&2
exit 1

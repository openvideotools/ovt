#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Where setup-ovt installs Qt on a self-hosted Mac runner: a directory kept between jobs, so the ~1.5 GB Qt cache
# entry no longer has to be restored from (and saved to) the 10 GB GitHub cache on every Mini job.
#
# Usage: tools/ci/qt_dir.sh <base> <key> <need-gb> <fallback>
#   base      per-runner parent, e.g. "$(dirname "$RUNNER_WORKSPACE")/.ovt-qt"
#   key       64 hex digits naming the Qt version, modules and installer pin (sha256 of tools/install_qt.py)
#   need-gb   free GB required on base's disk to keep a kit there
#   fallback  the directory to use otherwise (today's ${RUNNER_TEMP}/Qt, restored from the GitHub cache)
# Prints `dest=<dir>` and `persistent=true|false` (for $GITHUB_OUTPUT). A complete kit already in <base>/<key> is
# always used, since it needs no new space. Otherwise, with too little free space, it prints the fallback and
# persistent=false, so the job behaves as before instead of failing. tools/install_qt.py skips a kit
# whose completion marker (written last) matches, and installs again a kit without one.
#
# Cleanup deletes only inside <base>, and only sibling directories whose names are 64 hex digits (older keys). A
# release, signing or publishing job must never use this directory: setup-ovt reads it only with qt-persistent: true,
# which only test jobs set. Bash 3.2 (the Mini's /bin/bash). OVT_QT_DIR_FREE_GB replaces the measured free space
# (tests only). Run on its own, it only creates <base>/<key> and removes older keyed directories in <base>.
set -euo pipefail

if [ "$#" -ne 4 ]; then
  echo "usage: qt_dir.sh <base> <key> <need-gb> <fallback>" >&2
  exit 2
fi
base="$1" key="$2" need_gb="$3" fallback="$4"
# Digits spelled out: in a macOS locale the range a-f also matches upper-case letters (#1793 CI).
case "$key" in *[!0123456789abcdef]* | '') echo "::error::qt_dir: key must be lower-case hex, got '$key'" >&2; exit 2 ;; esac
if [ "${#key}" -ne 64 ]; then
  echo "::error::qt_dir: key must be 64 hex digits, got ${#key}" >&2
  exit 2
fi
case "$need_gb" in '' | *[!0-9]*) echo "::error::qt_dir: need-gb must be a whole number" >&2; exit 2 ;; esac

mkdir -p "$base"
# Free space. On macOS, df leaves out what the system can purge on demand (Time Machine's local snapshots): on the
# Mini it read 12 GB while Finder offered about 620 GB (2026-12-27). So on macOS ask Foundation for the volume's
# "available capacity for important usage" (NSURLVolumeAvailableCapacityForImportantUsageKey, the figure Finder
# shows; osascript's JavaScript bridge is part of every macOS), and use df only if that gives no number.
important_bytes() {
  osascript -l JavaScript - "$1" 2>/dev/null <<'JXA' || true
ObjC.import("Foundation");
function run(argv) {
  const key = "NSURLVolumeAvailableCapacityForImportantUsageKey";
  const values = $.NSURL.fileURLWithPath(argv[0]).resourceValuesForKeysError($([key]), null);
  const n = values.isNil() ? null : values.objectForKey(key);
  return n === undefined || n === null || n.isNil() ? "" : String(ObjC.unwrap(n));
}
JXA
}
free_gb="${OVT_QT_DIR_FREE_GB:-}"
how="override"
if [ -z "$free_gb" ]; then
  free_kb=$(df -Pk "$base" 2>/dev/null | awk 'NR == 2 { print $4 }') || free_kb=""
  case "${free_kb:-}" in '' | *[!0-9]*) free_kb=0 ;; esac
  free_gb=$((free_kb / 1024 / 1024))
  how="df"
  if [ "$(uname -s)" = "Darwin" ] && command -v osascript > /dev/null 2>&1; then
    bytes=$(important_bytes "$base")
    case "${bytes:-}" in
      '' | *[!0-9]*) echo "qt_dir: no important-usage figure from osascript; using df (${free_gb} GB)" >&2 ;;
      *) important_gb=$((bytes / 1073741824))
         echo "qt_dir: df ${free_gb} GB, available for important usage ${important_gb} GB" >&2
         # df is a lower bound of what can be written. In a CI job (no desktop login) Foundation answered 0 while df
         # read 39 GB (#1793), so the larger figure counts.
         if [ "$important_gb" -gt "$free_gb" ]; then free_gb=$important_gb how="important usage"; fi ;;
    esac
  fi
fi

# Older keys first: their space counts as free for this decision.
for d in "$base"/*; do
  [ -d "$d" ] || continue
  name=$(basename "$d")
  [ "$name" = "$key" ] && continue
  case "$name" in *[!0123456789abcdef]*) continue ;; esac
  [ "${#name}" -eq 64 ] || continue
  echo "qt_dir: removing $d (an older Qt key)" >&2
  rm -rf "$d"
done

# A kit (<base>/<key>/<version>/<kit>) without the completion marker that tools/install_qt.py writes last, or with
# the marker but without mkspecs/ or QtCore, is a leftover of a stopped install: remove it, so that install_qt.py
# installs it into an empty folder. Only kit folders directly under this key's version folders are looked at.
# Never follow a symlink out of <base> (review of #1793): a linked key folder is an error, and a linked version or
# kit folder is skipped.
if [ -L "$base/$key" ]; then
  echo "::error::qt_dir: $base/$key is a symlink; remove it by hand" >&2
  exit 2
fi
complete=0
if [ -d "$base/$key" ]; then
  for kit in "$base/$key"/*/*; do
    [ -d "$kit" ] || continue
    if [ -L "$(dirname "$kit")" ] || [ -L "$kit" ]; then
      echo "qt_dir: skipping $kit (a symlink)" >&2
      continue
    fi
    reason=""
    if [ ! -f "$kit/.ovt-install-complete" ]; then
      reason="no completion marker"
    elif [ ! -d "$kit/mkspecs" ]; then
      reason="no mkspecs"
    elif [ ! -d "$kit/lib/QtCore.framework" ] && ! ls "$kit"/lib/libQt6Core.* > /dev/null 2>&1; then
      reason="no QtCore"
    fi
    if [ -n "$reason" ]; then
      echo "qt_dir: removing $kit ($reason: a stopped install)" >&2
      rm -rf "$kit"
    else
      complete=1
    fi
  done
fi

# The fallback puts the same kit on the same disk, so the only extra space is the kept kit between jobs (about
# 1.5 GB). An empty key folder (say, after a stopped install was removed) still needs the space.
if [ "$complete" = 1 ] || [ "$free_gb" -ge "$need_gb" ]; then
  mkdir -p "$base/$key"
  echo "qt_dir: $base/$key (${free_gb} GB free, ${how})" >&2
  echo "dest=$base/$key"
  echo "persistent=true"
else
  echo "::notice::qt_dir: only ${free_gb} GB free on the runner (${how}), ${need_gb} GB needed; Qt goes to $fallback from the GitHub cache as before" >&2
  echo "dest=$fallback"
  echo "persistent=false"
fi

#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Where setup-ovt installs Qt on a self-hosted Mac runner: one directory kept between jobs and shared by every runner
# of the machine, so the Qt cache entry (1.45 GB compressed) no longer has to be restored from, and saved to, the
# 10 GB GitHub cache on every Mini job. One kit is 5.6 GB on disk (2026-12-28), so the three Mini runners share one.
#
# Usage:
#   tools/ci/qt_dir.sh <base> <key> <need-gb> <fallback>
#     base      the machine's shared parent, e.g. "$HOME/.ovt-qt"
#     key       64 hex digits naming the Qt version, modules and installer pin (sha256 of tools/install_qt.py)
#     need-gb   free GB required on base's disk to install a kit there
#     fallback  the directory to use otherwise (${RUNNER_TEMP}/Qt, restored from the GitHub cache as before)
#   Prints, for $GITHUB_OUTPUT, `dest=<dir>`, `final=<dir or empty>` and `persistent=true|false`:
#     - <base>/<key> holds a complete kit: dest=<base>/<key>, final empty. No free space is needed.
#     - otherwise, with need-gb free: dest is a new staging folder <base>/.staging.XXXXXX and final=<base>/<key>.
#       tools/install_qt.py installs into dest, then `--publish` renames it into place.
#     - otherwise: dest=<fallback>, persistent=false, so the job behaves as before instead of failing.
#
#   tools/ci/qt_dir.sh --publish <staging> <final>
#     After install_qt.py succeeded: renames <staging> to <final> (one rename on one disk, so <final> either does not
#     exist or holds a whole kit whose completion marker install_qt.py wrote last). If another runner published the
#     same key first, <staging> is deleted and its kit is used. Prints the kit's root, <final>.
#
# A kit is complete when every <version>/<kit> folder has install_qt.py's marker (.ovt-install-complete), mkspecs/
# and QtCore. An interrupted install stays in its staging folder and never looks complete: staging folders older
# than the job limit (STAGING_MAX_MIN) are deleted. Each use touches <base>/<key>.last-used; another key's folder is
# deleted only when unused for KEEP_OLD_MIN (24 h), because a runner may still be running a PR on an older base.
# Deletion first renames the folder to <base>/.trash.XXXXXX, so no runner ever sees half a kit.
#
# Cleanup deletes only inside <base>: staging and trash folders, and folders whose names are 64 hex digits. Nothing is
# followed through a symlink. A release, signing or publishing job must never use this directory: setup-ovt reads it
# only with qt-persistent: true, which only test jobs set. Bash 3.2 (the Mini's /bin/bash). OVT_QT_DIR_FREE_GB
# replaces the measured free space (tests only). Needs python (the venv of setup-ovt) for the rename.
set -euo pipefail

STAGING_MAX_MIN=360 # build-macos-arm64 stops at 90 min; well past any job
KEEP_OLD_MIN=1440

is_key() {
  # Digits spelled out: in a macOS locale the range a-f also matches upper-case letters (#1793 CI).
  case "$1" in *[!0123456789abcdef]* | '') return 1 ;; esac
  [ "${#1}" -eq 64 ]
}

# A key folder is complete when it has at least one <version>/<kit> folder and every one is a finished install.
# A symlinked version or kit folder makes it incomplete; it is never followed.
complete() {
  local dir="$1" kit n=0
  [ -d "$dir" ] && [ ! -L "$dir" ] || return 1
  for kit in "$dir"/*/*; do
    [ -e "$kit" ] || [ -L "$kit" ] || continue
    if [ -L "$(dirname "$kit")" ] || [ -L "$kit" ]; then
      echo "qt_dir: $kit is a symlink" >&2
      return 1
    fi
    [ -f "$kit/.ovt-install-complete" ] || { echo "qt_dir: $kit has no completion marker" >&2; return 1; }
    [ -d "$kit/mkspecs" ] || { echo "qt_dir: $kit has no mkspecs" >&2; return 1; }
    if [ ! -d "$kit/lib/QtCore.framework" ] && ! ls "$kit"/lib/libQt6Core.* > /dev/null 2>&1; then
      echo "qt_dir: $kit has no QtCore" >&2
      return 1
    fi
    n=$((n + 1))
  done
  [ "$n" -gt 0 ]
}

# Renames $1 out of the way inside its parent, then deletes it. rm -rf removes symlinks, never what they point to.
discard() {
  local parent trash
  parent=$(dirname "$1")
  trash=$(mktemp -d "$parent/.trash.XXXXXX")
  mv "$1" "$trash/"
  rm -rf "$trash"
}

rename() {
  python -I -c 'import os, sys; os.rename(sys.argv[1], sys.argv[2])' "$1" "$2"
}

if [ "${1:-}" = "--publish" ]; then
  if [ "$#" -ne 3 ]; then
    echo "usage: qt_dir.sh --publish <staging> <final>" >&2
    exit 2
  fi
  staging="$2" final="$3"
  if ! complete "$staging"; then
    echo "::error::qt_dir: $staging holds no complete kit after tools/install_qt.py" >&2
    exit 1
  fi
  touch "$final.last-used" # before the rename, so no other runner's cleanup sees the new kit without a stamp
  if [ ! -e "$final" ] && [ ! -L "$final" ] && rename "$staging" "$final" 2> /dev/null; then
    echo "qt_dir: published $final" >&2
  elif complete "$final"; then
    echo "qt_dir: another runner published $final first; deleting $staging" >&2
    discard "$staging"
  else
    echo "::error::qt_dir: could not publish $staging as $final, which exists but holds no complete kit" >&2
    exit 1
  fi
  touch "$final.last-used" # again after the rename: the kit is never in place without a fresh stamp
  echo "$final"
  exit 0
fi

if [ "$#" -ne 4 ]; then
  echo "usage: qt_dir.sh <base> <key> <need-gb> <fallback>" >&2
  exit 2
fi
base="$1" key="$2" need_gb="$3" fallback="$4"
if ! is_key "$key"; then
  echo "::error::qt_dir: key must be 64 lower-case hex digits, got '$key'" >&2
  exit 2
fi
case "$need_gb" in '' | *[!0-9]*) echo "::error::qt_dir: need-gb must be a whole number" >&2; exit 2 ;; esac
if [ -L "$base" ]; then
  echo "::error::qt_dir: $base is a symlink; remove it by hand" >&2
  exit 2
fi
mkdir -p "$base"

# Leftovers: trash (a deletion that stopped), and staging folders of installs that stopped (older than any job).
for d in "$base"/.trash.*; do
  [ -e "$d" ] || continue
  rm -rf "$d" 2> /dev/null || true # another runner may be deleting it too
done
find "$base" -mindepth 1 -maxdepth 1 -name '.staging.*' -mmin +"$STAGING_MAX_MIN" -print 2> /dev/null |
  while IFS= read -r d; do
    echo "qt_dir: removing $d (an install that stopped)" >&2
    rm -rf "$d" 2> /dev/null || true
  done

# Other keys: kept while some runner used them in the last KEEP_OLD_MIN minutes.
for d in "$base"/*; do
  [ -e "$d" ] || [ -L "$d" ] || continue
  name=$(basename "$d")
  case "$name" in
    *.last-used)
      is_key "${name%.last-used}" || continue
      # A stamp whose kit is gone, and old enough not to belong to a --publish between its touch and its rename
      # (review of #1835).
      if [ ! -e "$base/${name%.last-used}" ] && [ -n "$(find "$d" -mmin +"$STAGING_MAX_MIN" 2> /dev/null)" ]; then
        rm -f "$d"
      fi
      continue ;;
  esac
  is_key "$name" || continue
  [ "$name" = "$key" ] && continue
  if [ -n "$(find "$base/$name.last-used" -mmin -"$KEEP_OLD_MIN" 2> /dev/null)" ]; then
    continue
  fi
  echo "qt_dir: removing $d (an older Qt key, unused for a day)" >&2
  discard "$d"
  rm -f "$base/$name.last-used"
done

if [ -L "$base/$key" ]; then
  echo "::error::qt_dir: $base/$key is a symlink; remove it by hand" >&2
  exit 2
fi
if complete "$base/$key"; then
  touch "$base/$key.last-used"
  echo "qt_dir: using the kit in $base/$key" >&2
  echo "dest=$base/$key"
  echo "final="
  echo "persistent=true"
  exit 0
fi
if [ -e "$base/$key" ]; then
  # Only --publish creates it, with a whole kit; anything else here is not ours to trust.
  echo "qt_dir: removing $base/$key (not a complete kit)" >&2
  discard "$base/$key"
fi

# Free space, needed only to install. On macOS, df leaves out what the system can purge on demand (Time Machine's
# local snapshots): on the Mini it read 12 GB while Finder offered about 620 GB (2026-12-27). So on macOS also ask
# Foundation for the volume's "available capacity for important usage"
# (NSURLVolumeAvailableCapacityForImportantUsageKey, through osascript's JavaScript bridge), and count the larger
# figure: in a CI job (no desktop login) Foundation answers 0 while df read 39 GB (#1793).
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
         if [ "$important_gb" -gt "$free_gb" ]; then free_gb=$important_gb how="important usage"; fi ;;
    esac
  fi
fi

if [ "$free_gb" -ge "$need_gb" ]; then
  staging=$(mktemp -d "$base/.staging.XXXXXX")
  echo "qt_dir: installing into $staging for $base/$key (${free_gb} GB free, ${how})" >&2
  echo "dest=$staging"
  echo "final=$base/$key"
  echo "persistent=true"
else
  echo "::notice::qt_dir: only ${free_gb} GB free on the runner (${how}), ${need_gb} GB needed; Qt goes to $fallback from the GitHub cache as before" >&2
  echo "dest=$fallback"
  echo "final="
  echo "persistent=false"
fi

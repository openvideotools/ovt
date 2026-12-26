#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# check_bundle_qml.sh [--probe] <OVT Studio.app> [qml tool]: WI-0.060. Loads the QtGraphs QML module that the
# Statistics panel uses (tools/mac/bundle_qml_check.qml) from the bundle's own Qt, and fails when anything of Qt
# resolves from outside the bundle or the module did not load. It needs no display and no click, and Studio gets no new
# option.
#
# Qt's own `qml` tool (QT_ROOT_DIR/macos/bin/qml, or on PATH, or argument 2) and the kit's offscreen platform plugin
# (the bundle ships only cocoa, which opens windows) are copied to a scratch folder, thinned to the host architecture,
# pointed at the bundle's Frameworks directory and signed ad hoc there. The bundle itself is not changed.
#
# What proves the check: once the QML file has run, while the process is still alive, the files it has mapped are read
# with lsof (-Fn, so paths with spaces stay whole) and with vmmap -w when that works. dyld's own DYLD_PRINT_LIBRARIES
# gives only bare names on current macOS, so it is not used. Every dylib or framework image must lie in the bundle,
# the scratch folder (the two copies above) or the system, and QtCore, QtGui, QtQml, QtGraphs and QtQuick3D must be among
# the bundle's. The pass line is printed only after that, and the process is stopped by its pid afterwards.
# --probe prints what each source gives (counts, the Qt lines) and never fails on the proof; it keeps the scratch folder.
# On any failure the output of qml is printed and the scratch folder is kept.
# The bundle must already be ad-hoc signed (bundle.sh step 9), as its plugins are loaded.
set -euo pipefail

keep=0
scratch=""
log=""
die() {
  keep=1
  echo "check_bundle_qml.sh: $*" >&2
  if [ -n "$log" ] && [ -f "$log" ]; then
    echo "--- output of qml ($log; first 60 and last 40 lines) ---" >&2
    { head -60 "$log"; echo '[...]'; tail -40 "$log"; } >&2
  fi
  exit 1
}
# lsof and vmmap do not agree on /private: the same file is /private/var/... in one and /var/... in the other (/var, /tmp and
# /etc are symlinks into /private). Every path is compared without a leading /private before those three.
norm() { sed -E 's#^/private(/(var|tmp|etc)(/|$))#\1#'; }
probe=0
if [ "${1:-}" = "--probe" ]; then probe=1; shift; fi
app=${1:?usage: check_bundle_qml.sh [--probe] <app> [qml tool]}
[ -d "$app/Contents/Frameworks" ] || die "$app is not an app bundle"
app=$(cd "$app" && pwd -P)
contents="$app/Contents"

qml_tool=${2:-}
if [ -z "$qml_tool" ] && [ -n "${QT_ROOT_DIR:-}" ] && [ -x "$QT_ROOT_DIR/macos/bin/qml" ]; then
  qml_tool="$QT_ROOT_DIR/macos/bin/qml"
fi
[ -n "$qml_tool" ] || qml_tool=$(command -v qml || true)
if [ -z "$qml_tool" ] || [ ! -x "$qml_tool" ]; then die "no qml tool: set QT_ROOT_DIR or pass its path"; fi
kit=$(cd "$(dirname "$qml_tool")/.." && pwd -P)
offscreen="$kit/plugins/platforms/libqoffscreen.dylib"
[ -f "$offscreen" ] || die "the Qt install has no offscreen platform plugin ($offscreen)"

here=$(cd "$(dirname "$0")" && pwd)
# pwd -P: lsof reports real paths, and /var/folders is a symlink to /private/var/folders.
scratch=$(cd "$(mktemp -d)" && pwd -P)
trap 'if [ "$keep" -eq 0 ] && [ "$probe" -eq 0 ]; then rm -rf "$scratch"; else echo "check_bundle_qml.sh: scratch folder kept: $scratch" >&2; fi' EXIT
mkdir -p "$scratch/platforms"

arch=$(uname -m)
case "$arch" in arm64 | x86_64) ;; *) die "unknown architecture $arch" ;; esac
bundle_archs=$(lipo -archs "$contents/MacOS/ovt")
case " $bundle_archs " in *" $arch "*) ;; *) die "the bundle has no $arch slice (it has: $bundle_archs)" ;; esac

# retarget <source> <destination>: a copy thinned to $arch whose rpaths are only the bundle's Frameworks directory.
# Each old rpath is removed once (sort -u; the path is the rest of the line, so spaces stay). install_name_tool
# invalidates the signature (an unsigned arm64 binary is killed), so the copy is signed again after the last edit.
retarget() {
  local src=$1 dst=$2 archs rp
  archs=$(lipo -archs "$src")
  case " $archs " in *" $arch "*) ;; *) die "$src has no $arch slice (it has: $archs)" ;; esac
  if [ "$archs" != "$arch" ]; then lipo -thin "$arch" "$src" -output "$dst"; else cp "$src" "$dst"; fi
  chmod u+w "$dst"
  while IFS= read -r rp; do
    [ -n "$rp" ] || continue
    install_name_tool -delete_rpath "$rp" "$dst" 2>/dev/null || die "cannot remove the rpath $rp from the copy of $src"
  done < <(otool -l "$dst" | awk '
    $1 == "cmd" && $2 == "LC_RPATH" { f = 1; next }
    f && $1 == "path" { sub(/^[ \t]*path /, ""); sub(/ \(offset [0-9]+\)$/, ""); print; f = 0 }' | sort -u)
  install_name_tool -add_rpath "$contents/Frameworks" "$dst" 2>/dev/null || die "cannot add the bundle's rpath to the copy of $src"
  codesign --force -s - "$dst" >/dev/null 2>&1 || die "cannot sign the copy of $src"
}
retarget "$qml_tool" "$scratch/qml"
retarget "$offscreen" "$scratch/platforms/libqoffscreen.dylib"

log="$scratch/run.log"
# The process runs in the background so that its mapped files can be read; the QML file only quits after 90 s, and
# perl's alarm (macOS has no timeout(1)) is the last stop. env -i keeps the caller's Qt variables and DYLD_* out.
env -i HOME="$scratch" PATH="/usr/bin:/bin" TMPDIR="$scratch" \
  QML_IMPORT_PATH="$contents/Resources/qml" QT_PLUGIN_PATH="$contents/PlugIns" \
  QT_QPA_PLATFORM_PLUGIN_PATH="$scratch/platforms" QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  QML_IMPORT_TRACE=1 \
  perl -e 'alarm 120; exec @ARGV' "$scratch/qml" --apptype gui "$here/bundle_qml_check.qml" >"$log" 2>&1 &
pid=$!
waited=0
until grep -q 'bundle_qml_check: ok' "$log" 2>/dev/null; do
  kill -0 "$pid" 2>/dev/null || die "qml ended before the QtGraphs QML file finished"
  [ "$waited" -lt 100 ] || die "the QtGraphs QML file did not finish in 50 s"
  sleep 0.5
  waited=$((waited + 1))
done

# Sample the live process: lsof -Fn prints one "n<path>" line per open or mapped file.
mapped="$scratch/mapped.txt"
lsof -p "$pid" -Fn 2>"$scratch/lsof.err" | sed -n 's/^n//p' >"$mapped" || true
if vmmap -w "$pid" >"$scratch/vmmap.txt" 2>"$scratch/vmmap.err"; then
  sed -nE 's/.* SM=[A-Za-z]+ +(\/.*)$/\1/p' "$scratch/vmmap.txt" >>"$mapped" || true
fi
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true
images="$scratch/images.txt"
grep -E '\.dylib$|\.framework/' "$mapped" | norm | sort -u >"$images" || true
contents_n=$(printf '%s' "$contents" | norm)
scratch_n=$(printf '%s' "$scratch" | norm)
kit_n=$(printf '%s' "$kit" | norm)

if [ "$probe" -eq 1 ]; then
  echo "probe: vmmap: $([ -s "$scratch/vmmap.txt" ] && echo "worked, $(wc -l <"$scratch/vmmap.txt" | tr -d ' ') lines" || echo "gave nothing: $(head -1 "$scratch/vmmap.err")")"
  echo "probe: files seen: $(wc -l <"$mapped" | tr -d ' '), dylib/framework images: $(wc -l <"$images" | tr -d ' ')"
  echo "probe: lsof stderr: $(head -2 "$scratch/lsof.err" | tr '\n' ' ')"
  echo "probe: images that are Qt or MoltenVK:"
  grep -E 'Qt|MoltenVK|graphs' "$images" | head -40
  echo "probe: images outside the bundle, the scratch folder and the system:"
  grep -Fv -e "$contents_n/" -e "$scratch_n/" "$images" | grep -Ev '^/usr/lib/|^/System/|^/Library/Apple/' || echo "(none)"
  exit 0
fi

grep -q 'bundle_qml_check: ok' "$log" || die "the QtGraphs QML file did not finish"
if grep -Eiq 'is not installed|plugin cannot be loaded|cannot load library|Library not loaded|failed to load' "$log"; then
  grep -Ei 'is not installed|plugin cannot be loaded|cannot load library|Library not loaded|failed to load' "$log" >&2
  die "a QML plugin or library could not be loaded from the bundle"
fi
[ -s "$images" ] || die "lsof and vmmap listed no dylib or framework of the process, so the check cannot show what was loaded (lsof: $(head -1 "$scratch/lsof.err"))"
outside=$(grep -Fv -e "$contents_n/" -e "$scratch_n/" "$images" | grep -Ev '^/usr/lib/|^/System/|^/Library/Apple/' || true)
if [ -n "$outside" ]; then
  echo "$outside" >&2
  die "the QtGraphs check loaded libraries from outside the bundle"
fi
for need in QtCore QtGui QtQml QtGraphs QtQuick3D; do
  grep -Fq "$contents_n/Frameworks/$need.framework/" "$images" || die "$need was not loaded from the bundle"
done
grep -Fq "/libgraphsplugin.dylib" "$images" || die "the QtGraphs QML plugin was not loaded"
# The import trace must not name a file of the Qt install either.
if grep -Fq -e "$kit/" -e "$kit_n/" "$log"; then
  grep -F -e "$kit/" -e "$kit_n/" "$log" | head -5 >&2
  die "the import trace names files of the Qt install ($kit)"
fi
echo "check_bundle_qml.sh: QtGraphs, GraphsView and the bar, pie and scatter series load from $app only"

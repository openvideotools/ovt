#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# check_bundle_qml.sh <OVT Studio.app> [qml tool]: WI-0.060. Loads the QtGraphs QML module that the Statistics panel
# uses (tools/mac/bundle_qml_check.qml) from the bundle's own Qt, and fails when anything of Qt resolves from outside
# the bundle or the module did not load. It needs no display and no click, and Studio gets no new option.
#
# Qt's own `qml` tool (QT_ROOT_DIR/macos/bin/qml, or on PATH, or argument 2) and the kit's offscreen platform plugin
# (the bundle ships only cocoa, which opens windows) are copied to a scratch folder, thinned to the host architecture,
# pointed at the bundle's Frameworks directory and signed ad hoc there. The bundle itself is not changed.
# What proves the check: DYLD_PRINT_LIBRARIES lists every image the run loaded, and each one must come from the bundle,
# the scratch folder (the two copies above) or the system; QtCore, QtGui, QtQml, QtGraphs and QtQuick3D must be among
# the bundle's. The pass line is printed only after that.
# The bundle must already be ad-hoc signed (bundle.sh step 9), as its plugins are loaded.
set -euo pipefail

die() { echo "check_bundle_qml.sh: $*" >&2; exit 1; }
app=${1:?usage: check_bundle_qml.sh <app> [qml tool]}
[ -d "$app/Contents/Frameworks" ] || die "$app is not an app bundle"
app=$(cd "$app" && pwd -P)
contents="$app/Contents"

qml_tool=${2:-}
if [ -z "$qml_tool" ] && [ -n "${QT_ROOT_DIR:-}" ] && [ -x "$QT_ROOT_DIR/macos/bin/qml" ]; then
  qml_tool="$QT_ROOT_DIR/macos/bin/qml"
fi
[ -n "$qml_tool" ] || qml_tool=$(command -v qml || true)
[ -n "$qml_tool" ] && [ -x "$qml_tool" ] || die "no qml tool: set QT_ROOT_DIR or pass its path"
kit=$(cd "$(dirname "$qml_tool")/.." && pwd -P)
offscreen="$kit/plugins/platforms/libqoffscreen.dylib"
[ -f "$offscreen" ] || die "the Qt install has no offscreen platform plugin ($offscreen)"

here=$(cd "$(dirname "$0")" && pwd)
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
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
set +e
# perl's alarm bounds the run: macOS has no timeout(1). env -i keeps the caller's Qt variables and DYLD_* out. perl
# and env are system programs, which dyld strips DYLD_* variables from, so DYLD_PRINT_LIBRARIES is set inside perl,
# just before it starts the copy of qml (which is not restricted: signed ad hoc, no hardened runtime).
# shellcheck disable=SC2016 # the perl program is meant to be single-quoted
env -i HOME="$scratch" PATH="/usr/bin:/bin" TMPDIR="$scratch" \
  QML_IMPORT_PATH="$contents/Resources/qml" QT_PLUGIN_PATH="$contents/PlugIns" \
  QT_QPA_PLATFORM_PLUGIN_PATH="$scratch/platforms" QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  QML_IMPORT_TRACE=1 \
  perl -e 'alarm 120; $ENV{DYLD_PRINT_LIBRARIES} = 1; exec @ARGV' "$scratch/qml" --apptype gui "$here/bundle_qml_check.qml" >"$log" 2>&1
rc=$?
set -e

fail() { sed -n '1,80p' "$log" >&2; die "$1"; }
[ "$rc" -eq 0 ] || fail "qml exited with rc=$rc"
grep -q 'bundle_qml_check: ok' "$log" || fail "the QtGraphs QML file did not finish"
if grep -Eiq 'is not installed|plugin cannot be loaded|cannot load library|Library not loaded|failed to load' "$log"; then
  grep -Ei 'is not installed|plugin cannot be loaded|cannot load library|Library not loaded|failed to load' "$log" >&2
  die "a QML plugin or library could not be loaded from the bundle"
fi

# Every image the run loaded: "dyld[pid]: <UUID> /path" (the path may hold spaces, "OVT Studio.app").
images="$scratch/images.txt"
grep -E '^dyld' "$log" | sed -E -e 's/^[^>]*> //' -e 's/^dyld[^ ]* loaded: //' | sort -u >"$images" || true
[ -s "$images" ] || fail "DYLD_PRINT_LIBRARIES listed no images, so the check cannot show what was loaded"
outside=$(grep -Fv -e "$contents/" -e "$scratch/" "$images" | grep -Ev '^/usr/lib/|^/System/|^/Library/Apple/' || true)
if [ -n "$outside" ]; then
  echo "$outside" >&2
  die "the QtGraphs check loaded libraries from outside the bundle"
fi
for need in QtCore QtGui QtQml QtGraphs QtQuick3D; do
  grep -Fq "$contents/Frameworks/$need.framework/" "$images" || fail "$need was not loaded from the bundle"
done
grep -Fq "$contents/PlugIns/quick/libgraphsplugin.dylib" "$images" || grep -Fq "libgraphsplugin.dylib" "$images" \
  || fail "the QtGraphs QML plugin was not loaded"
# The import trace must not name a file of the Qt install either.
if grep -Fq -e "$kit/" "$log"; then
  grep -F -e "$kit/" "$log" | head -5 >&2
  die "the import trace names files of the Qt install ($kit)"
fi
echo "check_bundle_qml.sh: QtGraphs, GraphsView and the bar, pie and scatter series load from $app only"

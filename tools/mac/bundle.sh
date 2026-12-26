#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Assemble "OVT Studio.app" from a built macOS preset (chapter 13 §13.5.2, WI-0.060).
#
#   tools/mac/bundle.sh <preset> [--out DIR] [--skip-notices-build]
#
#   <preset>   macos-arm64-release or macos-x86_64-release (any macos-* preset works; only *-release strips)
#   --out DIR  where the bundle is staged (default build/<preset>/bundle)
#   --skip-notices-build  do not build ovt_notices; use build/<preset>/THIRD_PARTY_NOTICES.md if it exists. If it
#              does not, the result is a local test bundle with Contents/Resources/NOT_FOR_DISTRIBUTION.txt in place of
#              the notices: shipping it would break the licences' notice obligations (chapter 15 §15.6).
#
# The preset must be configured and built first (`cmake --preset <p> && cmake --build --preset <p>`). Environment:
#   QT_ROOT_DIR               Qt install (macdeployqt is $QT_ROOT_DIR/macos/bin/macdeployqt); else macdeployqt on PATH
#   OVT_THIRD_PARTY_PREFIX    prefix of the third_party builds (default build/third_party/<preset>, as cmake/OvtOptions.cmake)
#   OVT_BUNDLE_ADHOC_SIGN     1 (default) signs ad hoc at the end, because an arm64 Mach-O must carry a signature to
#                             run at all. Real signing, entitlements and notarisation are WI-0.061.
#   OVT_BUNDLE_REQUIRE_GPU    1 makes a failed or skipped `ovt doctor --strict` (the GPU/MoltenVK probe) and a failed or
#                             skipped QtGraphs QML check (check_bundle_qml.sh) of the finished bundle fatal
#   PYTHON                    interpreter for fix_rpaths.py (default python3)
#
# Steps: (1) copy the built .app skeleton; (2) build the notices and `cmake --install` into Contents/; (3) move the
# install tree to the bundle layout; (4) add the licence notices, PATENTS and MoltenVK; (5) macdeployqt, with every
# plugin passed as -executable because macdeployqt does not see libraries that are only dlopen'ed; (6)
# fix_rpaths.py --fix; (7) strip.sh with the dSYM archive (release only); (8) fix_rpaths.py verification; (9) ad-hoc
# signature; (10) smoke test of both executables, `ovt doctor` and the QtGraphs QML check. Nothing here uploads or publishes anything.
# Written for the macOS system bash 3.2: no mapfile, no associative arrays.

set -euo pipefail

die() { echo "bundle.sh: $*" >&2; exit 1; }
usage() { sed -n "5,29p" "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }

preset=""
out=""
build_notices=1
while [ "$#" -gt 0 ]; do
  case "$1" in
    --out) [ "$#" -ge 2 ] || usage; out=$2; shift 2 ;;
    --skip-notices-build) build_notices=0; shift ;;
    -h|--help) usage ;;
    -*) echo "bundle.sh: unknown option $1" >&2; usage ;;
    *) [ -z "$preset" ] || usage; preset=$1; shift ;;
  esac
done
[ -n "$preset" ] || usage
case "$preset" in
  macos-arm64-*) arch=arm64 ;;
  macos-x86_64-*) arch=x86_64 ;;
  *) die "preset '$preset' is not a macos-arm64-* or macos-x86_64-* preset" ;;
esac
[ "$(uname -s)" = Darwin ] || die "this script runs on macOS only"

repo=$(cd "$(dirname "$0")/../.." && pwd)
build="$repo/build/$preset"
[ -f "$build/CMakeCache.txt" ] || die "$build is not configured: run cmake --preset $preset and build it first"
tp=${OVT_THIRD_PARTY_PREFIX:-$repo/build/third_party/$preset}
py=${PYTHON:-python3}
version=$(tr -d '[:space:]' < "$repo/VERSION")
[ -n "$out" ] || out="$build/bundle"
dsym_dir="$repo/build/dsym/$preset"

macdeployqt=""
if [ -n "${QT_ROOT_DIR:-}" ] && [ -x "$QT_ROOT_DIR/macos/bin/macdeployqt" ]; then
  macdeployqt="$QT_ROOT_DIR/macos/bin/macdeployqt"
elif command -v macdeployqt >/dev/null 2>&1; then
  macdeployqt=$(command -v macdeployqt)
else
  die "macdeployqt not found: set QT_ROOT_DIR (tools/install_qt.py) or put it on PATH"
fi

built_app=""
for candidate in "$build"/app/*.app; do
  [ -d "$candidate" ] && built_app=$candidate && break
done
[ -n "$built_app" ] || die "no .app under $build/app: build the ovt_studio target of $preset first"

# ---- (1) skeleton -------------------------------------------------------------------------------------------------
rm -rf "$out"
mkdir -p "$out"
app="$out/OVT Studio.app"
ditto "$built_app" "$app"
contents="$app/Contents"

# ---- (2) notices and install ------------------------------------------------------------------------------------
if [ "$build_notices" -eq 1 ]; then
  cmake --build "$build" --target ovt_notices
fi
notices="$build/THIRD_PARTY_NOTICES.md"
have_notices=1
if [ ! -f "$notices" ]; then
  [ "$build_notices" -eq 0 ] || die "$notices is missing after building ovt_notices"
  have_notices=0
  echo "bundle.sh: WARNING: $notices is missing (--skip-notices-build): this bundle is NOT for distribution" >&2
fi
cmake --install "$build" --prefix "$contents"

# ---- (3) install tree -> bundle layout ---------------------------------------------------------------------------
mkdir -p "$contents/MacOS" "$contents/Frameworks" "$contents/PlugIns/ovt" "$contents/Resources/ovt"
[ -x "$contents/bin/ovt" ] || die "cmake --install produced no bin/ovt: is ovt_cli part of preset $preset?"
mv "$contents/bin/ovt" "$contents/MacOS/ovt"
if [ -d "$contents/lib" ]; then
  find "$contents/lib" -maxdepth 1 \( -type f -o -type l \) -name '*.dylib' -exec mv {} "$contents/Frameworks/" \;
  if [ -d "$contents/lib/ovt/plugins" ]; then
    find "$contents/lib/ovt/plugins" -maxdepth 1 -name '*.dylib' -exec mv {} "$contents/PlugIns/ovt/" \;
  fi
fi
if [ -d "$contents/share/ovt" ]; then
  cp -R "$contents/share/ovt/." "$contents/Resources/ovt/"
fi
rm -rf "${contents:?}/bin" "${contents:?}/lib" "${contents:?}/include" "${contents:?}/share"

# ---- (4) notices, PATENTS, MoltenVK ------------------------------------------------------------------------------
if [ "$have_notices" -eq 1 ]; then
  cp "$notices" "$contents/Resources/THIRD_PARTY_NOTICES.md"
else
  printf '%s\n' "Test bundle built with --skip-notices-build and without THIRD_PARTY_NOTICES.md." \
    "It lacks the third-party notices its licences require: do not distribute it." \
    > "$contents/Resources/NOT_FOR_DISTRIBUTION.txt"
fi
if [ -f "$build/PATENT_NOTICE.md" ]; then cp "$build/PATENT_NOTICE.md" "$contents/Resources/"; fi
mkdir -p "$contents/Resources/LICENSES"
cp "$repo"/LICENSES/*.txt "$contents/Resources/LICENSES/"
if [ -e "$contents/PlugIns/ovt/libovt_plugin_aom.dylib" ]; then
  cp "$repo/LICENSES/LicenseRef-AOM-Patent-License-1.0.txt" "$contents/Resources/PATENTS"
fi
if [ ! -e "$contents/Frameworks/libMoltenVK.dylib" ] && [ -f "$tp/moltenvk/lib/libMoltenVK.dylib" ]; then
  cp "$tp/moltenvk/lib/libMoltenVK.dylib" "$contents/Frameworks/"
fi

# ---- (5) macdeployqt ----------------------------------------------------------------------------------------------
dq_args=("$app" "-qmldir=$repo/app/qml" "-executable=$contents/MacOS/ovt" -always-overwrite -verbose=1)
for lib_dir in "$tp"/*/lib; do
  [ -d "$lib_dir" ] && dq_args+=("-libpath=$lib_dir")
done
for plugin in "$contents"/PlugIns/ovt/*.dylib; do
  [ -e "$plugin" ] && dq_args+=("-executable=$plugin")
done
"$macdeployqt" "${dq_args[@]}"
# macdeployqt copies Qt's SQL driver plugins, which link client libraries outside the bundle (Postgres.app's libpq,
# libiodbc, libmimerapi). OVT does not use QtSql, so they go before fix_rpaths.py checks the bundle.
rm -rf "$contents/PlugIns/sqldrivers"
# QtGraphs imports QtQuick3D, and macdeployqt copies the whole QtQuick3D QML directory with it, including the
# QtQuick3D.AssetUtils module (RuntimeLoader, which loads 3D assets at run time; OVT never imports it): its QML plugin
# (PlugIns/quick/libqtquick3dassetutilsplugin.dylib, and the copy under Resources/qml) and its framework. AssetUtils
# links QtQuickTimeline, a separate Qt add-on (GPL-3.0-only or commercial) that tools/install_qt.py does not install
# and the bundle does not need, so everything of it goes before fix_rpaths.py checks the bundle. The name is matched
# in any letter case, and no_assetutils fails the build if fix_rpaths.py copies a framework back in.
find "$contents" -iname '*assetutils*' -prune -exec rm -rf {} +
no_assetutils() {
  local left
  left=$(find "$contents" -iname '*assetutils*' -o -iname '*quicktimeline*')
  [ -z "$left" ] || die "AssetUtils or QuickTimeline is still in the bundle ($1): $left"
}

# Bundle icon: best effort, from app/resources/icons/ovt-studio.svg (a bundle without it shows the generic icon).
if command -v rsvg-convert >/dev/null 2>&1 && command -v iconutil >/dev/null 2>&1; then
  iconset="$out/ovt-studio.iconset"
  mkdir -p "$iconset"
  for size in 16 32 128 256 512; do
    rsvg-convert -w "$size" -h "$size" "$repo/app/resources/icons/ovt-studio.svg" -o "$iconset/icon_${size}x${size}.png"
    rsvg-convert -w $((size * 2)) -h $((size * 2)) "$repo/app/resources/icons/ovt-studio.svg" -o "$iconset/icon_${size}x${size}@2x.png"
  done
  iconutil -c icns "$iconset" -o "$contents/Resources/ovt-studio.icns"
  rm -rf "$iconset"
else
  echo "bundle.sh: rsvg-convert or iconutil missing: no bundle icon" >&2
fi

# ---- (6) rpaths ---------------------------------------------------------------------------------------------------
# macdeployqt leaves out frameworks that Qt's own frameworks need in some cases (QtGraphs needs QtQuick3D, which the
# Mini run of 2026-12-25 did not get): --qt-lib copies what the bundle refers to as @rpath/X.framework and lacks, from
# Qt's lib directory next to macdeployqt. The notices name Qt as one component, whichever of its modules ship.
qt_lib=$(cd "$(dirname "$macdeployqt")/../lib" 2>/dev/null && pwd) || qt_lib=""
fix_args=(--fix)
if [ -n "$qt_lib" ] && [ -d "$qt_lib" ]; then fix_args+=(--qt-lib "$qt_lib"); fi
"$py" -I "$repo/tools/mac/fix_rpaths.py" "$app" "${fix_args[@]}"
no_assetutils "after fix_rpaths.py --fix"

# ---- (7) strip with dSYM archive (release only) ------------------------------------------------------------------
case "$preset" in
  *-release)
    rm -rf "$dsym_dir"
    "$repo/tools/mac/strip.sh" "$app" "$dsym_dir"
    # gzip -n and a sorted file list keep the archive free of timestamps and ordering noise.
    (cd "$dsym_dir" && find . -mindepth 1 | LC_ALL=C sort | tar -cf - -T - | gzip -n \
      > "$repo/build/dsym/OVT-Studio-$version-$arch.dSYM.tar.gz")
    ;;
  *) echo "bundle.sh: $preset is not a release preset: not stripping" ;;
esac

# ---- (8) verification: AT1 of WI-0.060 ----------------------------------------------------------------------------
"$py" -I "$repo/tools/mac/fix_rpaths.py" "$app"
no_assetutils "at verification"

# Licence notices must name what the bundle ships (FFmpeg, MoltenVK and Qt are the ones with obligations).
check_notice() { # <file in Frameworks> <grep -i pattern of the notices heading or name>
  [ "$have_notices" -eq 1 ] || return 0 # a test bundle without notices (--skip-notices-build)
  # shellcheck disable=SC2086 # the pattern argument is a glob on purpose
  if ls "$contents"/Frameworks/$1 >/dev/null 2>&1 && ! grep -qi "$2" "$contents/Resources/THIRD_PARTY_NOTICES.md"; then
    die "the bundle ships $1 but THIRD_PARTY_NOTICES.md does not mention $2"
  fi
}
check_notice 'libav*_ovt*.dylib' FFmpeg
check_notice 'libMoltenVK.dylib' MoltenVK
check_notice 'QtCore.framework' '^### Qt'

# ---- (9) ad-hoc signature (WI-0.061 replaces this with real signing) -----------------------------------------------
if [ "${OVT_BUNDLE_ADHOC_SIGN:-1}" = 1 ]; then
  sign() { codesign --force --sign - --timestamp=none "$@"; }
  while IFS= read -r -d '' f; do sign "$f"; done < <(find "$contents" -name '*.dylib' -type f -not -path '*.framework/*' -print0)
  while IFS= read -r -d '' f; do sign "$f"; done < <(find "$contents/Frameworks" -maxdepth 1 -name '*.framework' -print0)
  sign "$contents/MacOS/ovt"
  sign "$app"
  codesign --verify --strict "$app"
fi

# ---- (10) smoke test ----------------------------------------------------------------------------------------------
"$contents/MacOS/ovt" --version
"$contents/MacOS/OVT Studio" --version
# Vulkan from the finished bundle: `ovt doctor` probes MoltenVK and libplacebo in a child process (chapter 12 §12.2.16).
# A machine without a usable GPU (a hosted VM) must not fail the bundle, so a failed probe is only reported, unless
# OVT_BUNDLE_REQUIRE_GPU=1 (the Mini sets it) makes it fatal, and so is skipping it.
# The probe runs the bundle's own binary, which install_name_tool and strip left unsigned (an unsigned arm64 binary is
# killed, rc 137), so it needs the ad-hoc signature of step 9.
doctor_skip=""
if [ ! -e "$contents/Frameworks/libMoltenVK.dylib" ]; then
  doctor_skip="the bundle has no libMoltenVK.dylib"
elif [ "${OVT_BUNDLE_ADHOC_SIGN:-1}" != 1 ]; then
  doctor_skip="the bundle is not ad-hoc signed (OVT_BUNDLE_ADHOC_SIGN=${OVT_BUNDLE_ADHOC_SIGN:-1})"
fi
if [ -n "$doctor_skip" ]; then
  echo "bundle.sh: doctor skipped ($doctor_skip): Vulkan is not verified" >&2
  [ "${OVT_BUNDLE_REQUIRE_GPU:-0}" != 1 ] || die "ovt doctor skipped ($doctor_skip) and OVT_BUNDLE_REQUIRE_GPU=1"
else
  doctor_args=(doctor)
  [ "${OVT_BUNDLE_REQUIRE_GPU:-0}" = 1 ] && doctor_args+=(--strict)
  if ! "$contents/MacOS/ovt" "${doctor_args[@]}"; then
    [ "${OVT_BUNDLE_REQUIRE_GPU:-0}" != 1 ] || die "ovt doctor failed in the finished bundle (MoltenVK/GPU probe)"
    echo "bundle.sh: WARNING: ovt doctor failed: Vulkan is not verified on this machine" >&2
  fi
fi

# The Statistics panel's QtGraphs QML module, resolved from the bundle alone (tools/mac/check_bundle_qml.sh). It loads
# the bundle's plugins, so like doctor it needs the ad-hoc signature, and the Qt install's `qml` tool.
qml_skip=""
if [ "${OVT_BUNDLE_ADHOC_SIGN:-1}" != 1 ]; then
  qml_skip="the bundle is not ad-hoc signed"
elif [ ! -x "${QT_ROOT_DIR:-/nonexistent}/macos/bin/qml" ] && ! command -v qml >/dev/null 2>&1; then
  qml_skip="no qml tool: set QT_ROOT_DIR"
fi
if [ -n "$qml_skip" ]; then
  echo "bundle.sh: QtGraphs QML check skipped ($qml_skip)" >&2
  [ "${OVT_BUNDLE_REQUIRE_GPU:-0}" != 1 ] || die "QtGraphs QML check skipped ($qml_skip) and OVT_BUNDLE_REQUIRE_GPU=1"
else
  "$repo/tools/mac/check_bundle_qml.sh" "$app"
fi

echo "bundle.sh: $app ($arch, $version)"

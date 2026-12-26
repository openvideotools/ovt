#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# check_bundle_qml.sh <OVT Studio.app> [qml tool]: WI-0.060. Loads the QtGraphs QML module that the Statistics panel
# uses (tools/mac/bundle_qml_check.qml) with ONLY the bundle's own plugins and QML folder, and fails when anything
# resolves from outside the bundle or a plugin cannot be loaded. It needs no display and no click, and Studio gets no
# new option: Qt's own `qml` tool (QT_ROOT_DIR/macos/bin/qml, or on PATH, or argument 2) is copied to a scratch folder,
# pointed at the bundle's Frameworks directory and ad-hoc signed, so the bundle's files are not touched.
# The bundle must already be ad-hoc signed (bundle.sh step 9), as its plugins are loaded.
set -euo pipefail

app=${1:?usage: check_bundle_qml.sh <app> [qml tool]}
contents="$app/Contents"
die() { echo "check_bundle_qml.sh: $*" >&2; exit 1; }
[ -d "$contents/Frameworks" ] || die "$app is not an app bundle"

qml_tool=${2:-}
if [ -z "$qml_tool" ] && [ -n "${QT_ROOT_DIR:-}" ] && [ -x "$QT_ROOT_DIR/macos/bin/qml" ]; then
  qml_tool="$QT_ROOT_DIR/macos/bin/qml"
fi
[ -n "$qml_tool" ] || qml_tool=$(command -v qml || true)
[ -n "$qml_tool" ] && [ -x "$qml_tool" ] || die "no qml tool: set QT_ROOT_DIR or pass its path"

here=$(cd "$(dirname "$0")" && pwd)
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
cp "$qml_tool" "$scratch/qml"
# Resolve Qt's frameworks from the bundle, not from the Qt install the tool came from.
while IFS= read -r rp; do
  install_name_tool -delete_rpath "$rp" "$scratch/qml"
done < <(otool -l "$scratch/qml" | awk '$1 == "cmd" && $2 == "LC_RPATH" { f = 1 } f && $1 == "path" { print $2; f = 0 }')
install_name_tool -add_rpath "$contents/Frameworks" "$scratch/qml"
codesign --force -s - "$scratch/qml" >/dev/null 2>&1

log="$scratch/trace.log"
set +e
# perl's alarm bounds the run: macOS has no timeout(1).
env -i HOME="$scratch" PATH="/usr/bin:/bin" TMPDIR="$scratch" \
  QML_IMPORT_PATH="$contents/Resources/qml" QT_PLUGIN_PATH="$contents/PlugIns" \
  QML_IMPORT_TRACE=1 QT_DEBUG_PLUGINS=1 QT_QPA_PLATFORM=offscreen \
  perl -e 'alarm 120; exec @ARGV' "$scratch/qml" --apptype core "$here/bundle_qml_check.qml" >"$log" 2>&1
rc=$?
set -e

grep -q 'bundle_qml_check: ok' "$log" || { sed -n '1,60p' "$log" >&2; die "the QtGraphs check did not finish (rc=$rc)"; }
[ "$rc" -eq 0 ] || { sed -n '1,60p' "$log" >&2; die "qml exited with rc=$rc"; }
if grep -Eiq 'is not installed|plugin cannot be loaded|cannot load library|Library not loaded|failed to load' "$log"; then
  grep -Ei 'is not installed|plugin cannot be loaded|cannot load library|Library not loaded|failed to load' "$log" >&2
  die "a QML plugin or library could not be loaded from the bundle"
fi
# Every Qt file the trace names must lie inside the bundle (system libraries are fine).
outside=$(grep -Eo '/[^ "'"'"':]+\.(dylib|qml|qmltypes|framework)' "$log" | sort -u \
  | grep -Ev "^$contents/|^/usr/lib/|^/System/|^$scratch/" || true)
if [ -n "$outside" ]; then
  echo "$outside" >&2
  die "the QtGraphs check loaded files from outside the bundle"
fi
echo "check_bundle_qml.sh: QtGraphs, GraphsView and the bar, pie and scatter series load from $app only"

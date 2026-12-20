#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Rename dry run (WI-0.606b, chapter 15 §15.7.4): finds hard-coded occurrences of the placeholder product name
# and bundle-id prefix in app/, cli/, android/ and python/, outside the branding files. Names come from
# cmake/OvtBranding.cmake, so the script follows a renamed default.
#
# Usage: tools/rename_dry_run.sh [--name <New>]
#   exit 0  no hard-coded occurrences
#   exit 1  occurrences found (listed as file:line:text)
#   exit 2  usage error
# With --name the script also prints each occurrence as it would read after a rename to <New>. Nothing is modified.
#
# Not counted: comment lines, docs, test fixtures (app/tests, cli/tests, python/tests), the Flatpak/desktop ids
# under app/resources (§13.2.2: not derived), the generator template, and Kotlin/Android package names, which
# are code identifiers and not product text; android/gradle.properties is the Gradle side of the branding source
# (chapter 15 WI-0.606b Interface line, rc95, #1104).
set -euo pipefail

new_name=""
while [ $# -gt 0 ]; do
  case "$1" in
    --name)
      [ $# -ge 2 ] || { echo "usage: $0 [--name <New>]" >&2; exit 2; }
      new_name="$2"
      shift 2
      ;;
    -h | --help)
      awk 'NR > 1 && /^#/ { print; next } NR > 1 { exit }' "$0"
      exit 0
      ;;
    *)
      echo "usage: $0 [--name <New>]" >&2
      exit 2
      ;;
  esac
done

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"
branding=cmake/OvtBranding.cmake

default_of() { # <variable> -> default value in the branding module
  sed -nE "s/^set\\($1 \"([^\"]*)\".*/\\1/p" "$branding" | head -n 1
}
product="$(default_of OVT_PRODUCT_NAME)"
domain="$(default_of OVT_ORG_DOMAIN)"
if [ -z "$product" ] || [ -z "$domain" ]; then
  echo "rename_dry_run: cannot read the defaults from $branding" >&2
  exit 2
fi
prefix="$(printf '%s' "$domain" | awk -F. '{ for (i = NF; i > 0; i--) printf "%s%s", $i, (i > 1 ? "." : "") }')"

git rev-parse --is-inside-work-tree >/dev/null 2>&1 || {
  echo "rename_dry_run: needs a git work tree (it checks tracked files)" >&2
  exit 2
}

search_dirs=()
for d in app cli android python; do [ -d "$d" ] && search_dirs+=("$d"); done

found="$(mktemp)"
trap 'rm -f "$found"' EXIT

# Every tracked text file of the four directories (untracked build trees are ignored).
git ls-files -z -- "${search_dirs[@]}" |
  grep -zvE '^(app|cli|python)/tests/|/(test|androidTest)/|^app/resources/|^app/qml/Branding\.qml\.in$|^android/gradle\.properties$|^android/.*\.kt$' |
  xargs -0 grep -nIF -e "$product" -e "$prefix." /dev/null 2>/dev/null |
  # Comment lines and Android/Kotlin package and component names are not product text.
  grep -vE '^[^:]+:[0-9]+:[[:space:]]*(//|#|\*|/\*|<!--)' |
  grep -vE ':[0-9]+:[[:space:]]*package [a-z.]+$|android:name="'"$prefix"'\.|namespace = "'"$prefix"'\.|'"$prefix"'\.Studio' >"$found" || true

count=$(wc -l <"$found" | tr -d ' ')
if [ "$count" -eq 0 ]; then
  echo "rename_dry_run: 0 hard-coded occurrences of \"$product\" or \"$prefix.\" in ${search_dirs[*]}"
  exit 0
fi

echo "rename_dry_run: $count hard-coded occurrence(s) of \"$product\" or \"$prefix.\" (derive them from $branding):"
cat "$found"
if [ -n "$new_name" ]; then
  echo
  echo "After renaming the product to \"$new_name\" these lines would read:"
  sed "s/$(printf '%s' "$product" | sed 's/[][\.*^$/]/\\&/g')/$new_name/g" "$found"
fi
exit 1

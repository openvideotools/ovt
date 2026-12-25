#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# CIBW_REPAIR_WHEEL_COMMAND step of .github/workflows/wheels-build.yml, after auditwheel repair (Linux) or
# delocate-wheel (macOS). For each repaired wheel it prints what every shared object needs (readelf NEEDED, otool -L)
# and fails when:
#   - Linux: one needs the shared C++ runtime. The Linux wheels link libstdc++ and libgcc statically (LDFLAGS); a
#     dependency that put -lstdc++ back on the link line (zimg in #1217, fixed in #1357) mixed the system's
#     libstdc++.so.6 with the static runtime and aborted on the first C++ exception. cmake/OvtCxxRuntime.cmake guards
#     libovt-core's link items at configure time; this checks the shipped binaries.
#   - both: a shared library in the wheel is needed by nothing else in it (a Python extension module is loaded by the
#     interpreter and exempt). The repair tools graft libovt_core's dependencies under their own names, so a second
#     copy installed beside libovt_core is dead weight (the FFmpeg core libraries, #1413).
#
#   tools/ci/wheel-check-runtime.sh <dir with repaired wheels>
set -euo pipefail

dir="${1:?usage: wheel-check-runtime.sh <wheel dir>}"
py="$(command -v python3 || command -v python)" # cibuildwheel's build interpreter is on PATH
os="$(uname -s)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
status=0
shopt -s nullglob
wheels=("$dir"/*.whl)
if [ "${#wheels[@]}" -eq 0 ]; then
  echo "wheel-check-runtime: no wheel in $dir" >&2
  exit 1
fi

# The basenames of the libraries <file> loads, one per line.
deps_of() {
  if [ "$os" = Darwin ]; then
    local id
    id="$(otool -D "$1" | sed -n '2p')"
    otool -L "$1" | sed -n '2,$s/^[[:space:]]*\([^ ]*\) (.*/\1/p' | { grep -vxF -- "${id:-/nonexistent}" || true; } | sed 's|.*/||'
  else
    readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'
  fi
}

for whl in "${wheels[@]}"; do
  name="$(basename "$whl")"
  rm -rf "$work/x"
  mkdir "$work/x"
  "$py" -I -m zipfile -e "$whl" "$work/x"
  : >"$work/loaded"
  libs=()
  while IFS= read -r -d '' so; do
    rel="${so#"$work/x/"}"
    needed="$(deps_of "$so")"
    echo "$name: $rel NEEDED: $(echo "$needed" | tr '\n' ' ')"
    printf '%s\n' "$needed" >>"$work/loaded"
    if [ "$os" != Darwin ] && grep -qE '^(libstdc\+\+\.so|libgcc_s\.so)' <<<"$needed"; then
      echo "::error::$rel in $name needs the shared C++ runtime (see cmake/OvtCxxRuntime.cmake)" >&2
      status=1
    fi
    case "$(basename "$so")" in
      *.cpython-*.so | *.abi3.so) ;; # extension modules: loaded by the interpreter
      *) libs+=("$so") ;;
    esac
  done < <(find "$work/x" -type f \( -name '*.so' -o -name '*.so.*' -o -name '*.dylib' \) -print0)
  for so in ${libs[@]+"${libs[@]}"}; do # bash 3.2 (macOS) treats an empty "${libs[@]}" as unset
    if ! grep -qxF -- "$(basename "$so")" "$work/loaded"; then
      echo "::error::${so#"$work/x/"} in $name is needed by nothing in the wheel (an unused copy, see #1413)" >&2
      status=1
    fi
  done
done
exit "$status"

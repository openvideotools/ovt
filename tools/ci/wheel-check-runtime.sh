#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Linux CIBW_REPAIR_WHEEL_COMMAND step of .github/workflows/wheels.yml, after auditwheel repair: prints the NEEDED
# entries of every shared object in each repaired wheel (libovt_core and the ovt._core extension) and fails when one
# needs the shared C++ runtime. The Linux wheels link libstdc++ and libgcc statically (LDFLAGS); a dependency that
# put -lstdc++ back on the link line (zimg in #1217, fixed in #1357) mixed the system's libstdc++.so.6 with the static
# runtime and aborted on the first C++ exception. cmake/OvtCxxRuntime.cmake guards libovt-core's link items at
# configure time; this checks the shipped binaries.
#
#   tools/ci/wheel-check-runtime.sh <dir with repaired wheels>
set -euo pipefail

dir="${1:?usage: wheel-check-runtime.sh <wheel dir>}"
py="$(command -v python3 || command -v python)" # cibuildwheel's build interpreter is on PATH
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
status=0
shopt -s nullglob
wheels=("$dir"/*.whl)
if [ "${#wheels[@]}" -eq 0 ]; then
  echo "wheel-check-runtime: no wheel in $dir" >&2
  exit 1
fi
for whl in "${wheels[@]}"; do
  rm -rf "$work/x"
  mkdir "$work/x"
  "$py" -I -m zipfile -e "$whl" "$work/x"
  while IFS= read -r -d '' so; do
    needed="$(readelf -d "$so" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p')"
    echo "$(basename "$whl"): ${so#"$work/x/"} NEEDED: $(echo "$needed" | tr '\n' ' ')"
    if grep -qE '^(libstdc\+\+\.so|libgcc_s\.so)' <<<"$needed"; then
      echo "::error::${so#"$work/x/"} in $(basename "$whl") needs the shared C++ runtime (see cmake/OvtCxxRuntime.cmake)" >&2
      status=1
    fi
  done < <(find "$work/x" -name '*.so*' -type f -print0)
done
exit "$status"

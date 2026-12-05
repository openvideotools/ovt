#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Linux runtime dependency checker (chapter 13 §13.6.4, WI-0.073). POSIX sh; no `ldd` (missing in some minimal
# images, and it executes the binary's loader): ELF NEEDED entries come from `objdump -p`, falling back to
# `readelf -d`.
#
#   check_runtime_deps.sh [--probe]            probe the runtime libraries of §13.6.4 (the same list `ovt doctor` reports)
#   check_runtime_deps.sh --needed FILE... [--allow SONAME]...
#                                              fail naming every NEEDED entry of FILE that is not on the baseline
#
# --probe (default when no file is given): prints `ok|missing|optional  <soname>`; exit 1 when a required library
#   is missing. Required: libvulkan.so.1 (the loader is never bundled, §13.6.2). Everything else is needed by the
#   GUI only, or by one feature (VA-API), and is reported without failing.
# --needed: baseline is glibc (libc, libm, libdl, libpthread, librt, libutil, libresolv, the loader) plus
#   libstdc++.so.6 and libgcc_s.so.1 (§13.6.2 ships libstdc++ statically; both stay whitelisted so a dynamic
#   toolchain build is not a false alarm). --allow adds a SONAME, e.g. libvulkan.so.1 for libovt_render.
#   Exit 0 all on the baseline, 1 at least one other NEEDED entry (printed as `not-on-baseline: <soname> (<file>)`),
#   2 usage or tool error.

set -eu

# Required first, then optional. Keep in sync with §13.6.4 and `ovt doctor`.
REQUIRED_LIBS="libvulkan.so.1"
OPTIONAL_LIBS="libva.so.2 libwayland-client.so.0 libxkbcommon.so.0 libxcb.so.1 libGL.so.1 libEGL.so.1 libfontconfig.so.1 libfreetype.so.6 libglib-2.0.so.0 libdbus-1.so.3"
BASELINE="libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0 librt.so.1 libutil.so.1 libresolv.so.2 libstdc++.so.6 libgcc_s.so.1"

usage() { sed -n '5,19p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }

mode=probe
allow=""
files=""
while [ $# -gt 0 ]; do
  case "$1" in
    --probe) mode=probe ;;
    --needed) mode=needed ;;
    --allow) [ $# -ge 2 ] || usage; allow="$allow $2"; shift ;;
    -h | --help) usage ;;
    -*) echo "check_runtime_deps.sh: unknown option $1" >&2; usage ;;
    *) files="$files $1"; mode=needed ;;
  esac
  shift
done

have() { command -v "$1" >/dev/null 2>&1; }

has_lib() {
  # ldconfig lives in /sbin on some distributions and is not on a normal user's PATH.
  for ldc in ldconfig /sbin/ldconfig /usr/sbin/ldconfig; do
    if have "$ldc" && "$ldc" -p 2>/dev/null | grep -q "^[[:space:]]*$1[[:space:]]"; then return 0; fi
  done
  for d in /usr/lib /usr/lib64 /lib /lib64 /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu /usr/local/lib; do
    [ -e "$d/$1" ] && return 0
  done
  return 1
}

needed_of() {
  if have objdump; then
    objdump -p "$1" | sed -n 's/^[[:space:]]*NEEDED[[:space:]]*//p'
  elif have readelf; then
    readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p'
  else
    echo "check_runtime_deps.sh: neither objdump nor readelf is installed" >&2
    exit 2
  fi
}

in_list() { # in_list <word> <list...>
  w="$1"; shift
  for x in "$@"; do [ "$x" = "$w" ] && return 0; done
  return 1
}

if [ "$mode" = probe ]; then
  fail=0
  for l in $REQUIRED_LIBS; do
    if has_lib "$l"; then echo "ok        $l"; else echo "missing   $l"; fail=1; fi
  done
  for l in $OPTIONAL_LIBS; do
    if has_lib "$l"; then echo "ok        $l"; else echo "optional  $l"; fi
  done
  # A Vulkan loader without an ICD finds no device; name the ICD manifests so the report says why.
  icds=$(ls /usr/share/vulkan/icd.d/*.json /etc/vulkan/icd.d/*.json 2>/dev/null || true)
  if [ -z "$icds" ]; then echo "missing   vulkan-icd (install mesa-vulkan-drivers or a vendor driver)"; fail=1
  else echo "ok        vulkan-icd: $(echo "$icds" | xargs -n1 basename | tr '\n' ' ')"; fi
  exit "$fail"
fi

[ -n "$files" ] || usage
# shellcheck disable=SC2086
set -- $BASELINE $allow
status=0
for f in $files; do
  [ -f "$f" ] || { echo "check_runtime_deps.sh: no such file: $f" >&2; exit 2; }
  list=$(needed_of "$f") || exit 2
  for n in $list; do
    case "$n" in ld-linux*.so* | ld64.so*) continue ;; esac
    if ! in_list "$n" "$@"; then
      echo "not-on-baseline: $n ($f)"
      status=1
    fi
  done
done
exit "$status"

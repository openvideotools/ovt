#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Bootstraps third_party/vcpkg for .github/actions/setup-ovt and fetches the cmake and ninja that this vcpkg
# pins, so the configure step needs no GitHub release download of its own. CI only; tools/bootstrap.sh is unchanged.
#
#   tools/ci/vcpkg-bootstrap.sh
#
# On 2026-12-01 (from about 07:31Z) GitHub release downloads (github.com/<owner>/<repo>/releases/download/...)
# failed intermittently on hosted runners with HTTP 618: bootstrap-vcpkg.sh's vcpkg-glibc download and vcpkg's own
# cmake/ninja downloads, while other jobs a minute apart succeeded. Neither curl --retry nor vcpkg retries a 6xx
# status, so each such failure failed the job. This script retries each download with backoff (about 5 minutes in
# all) and prints the response status of a failed attempt. setup-ovt keeps the tool binary and the archives in the
# Actions cache (saved by main), so later runs need no download at all until the vcpkg submodule moves.
set -euo pipefail

root=third_party/vcpkg

# Prints the status and final host of a release download (any release asset: they share one download host) and the
# start of the body, without the signed query string of the redirect.
probe() {
  local url=$1 body err code
  body=$(mktemp)
  err=$(mktemp)
  code=$(curl -sSL --max-time 60 -o "$body" -w '%{http_code} %{url_effective}' "$url" 2>"$err") || true
  echo "  probe: HTTP ${code%%\?*} $(head -c 200 "$err")"
  echo "  body: $(head -c 300 "$body" | tr -c '[:print:]' ' ')"
  rm -f "$body" "$err"
}

# retry <description> <url to probe on failure> <command...>
retry() {
  local what=$1 url=$2 delay=20 attempt=1
  shift 2
  until "$@"; do
    echo "::warning::$what: attempt $attempt failed"
    probe "$url"
    if [ "$attempt" -ge 5 ]; then
      echo "::error::$what failed $attempt times"
      return 1
    fi
    sleep "$delay"
    attempt=$((attempt + 1))
    delay=$((delay * 2))
  done
}

# shellcheck source=/dev/null
. "$root/scripts/vcpkg-tool-metadata.txt"
release="https://github.com/microsoft/vcpkg-tool/releases/download/$VCPKG_TOOL_RELEASE_TAG"

# A tool restored from the cache that does not run (a truncated or wrong-platform entry) is bootstrapped again.
if [ -x "$root/vcpkg" ] && version=$("$root/vcpkg" version --disable-metrics 2>&1); then
  echo "vcpkg tool from the cache: $(echo "$version" | head -n 1)"
else
  rm -f "$root/vcpkg"
  retry "vcpkg bootstrap" "$release/vcpkg-glibc" "$root/bootstrap-vcpkg.sh" -disableMetrics
fi
# bootstrap-vcpkg.sh -disableMetrics writes this marker; a tool restored from the cache skipped it.
touch "$root/vcpkg.disable-metrics"

# vcpkg downloads these on first use when the runner's own are older than it requires (cmake 4.4.3 and ninja 1.13.2
# for the current submodule). A suitable system tool is used as is, with no download.
for tool in cmake ninja; do
  retry "vcpkg fetch $tool" "$release/vcpkg-glibc" "$root/vcpkg" fetch "$tool" --disable-metrics
done

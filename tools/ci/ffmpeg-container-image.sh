#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Makes the Docker image `ovt-ffmpeg-container` (tools/ci/ffmpeg-container: Ubuntu 24.04's ffmpeg 6.1) available on a
# GitHub-hosted Linux runner, for .github/actions/setup-ovt input `ffmpeg-container`. CI only.
#
#   tools/ci/ffmpeg-container-image.sh <image cache dir>
#
#   0. <image cache dir>/image.tar.zst, saved there by an earlier run (setup-ovt keeps the directory in the Actions
#      cache; only main saves it): `docker load`, no network. The image is the exact one that run built.
#   1. Otherwise `docker build`, up to three tries 60 s then 120 s apart (Docker Hub and the Ubuntu mirrors can both
#      fail; the Dockerfile's apt step has its own mirror fallback). Then the image is written to
#      <image cache dir>/image.tar.zst and a file `complete` beside it.
#
# OVT_UBUNTU_MIRRORS overrides the mirror list passed to the build (default: the hosted runners' Azure mirror, then
# archive.ubuntu.com). The image is never pushed or uploaded anywhere but this repository's Actions cache.
# Exit 0 when the image is loaded or built, non-zero otherwise.
set -euo pipefail

cache_dir="${1:?usage: ffmpeg-container-image.sh <image cache dir>}"
image=ovt-ffmpeg-container
context="$(cd "$(dirname "$0")" && pwd)/ffmpeg-container"
tarball="${cache_dir}/image.tar.zst"
mirrors="${OVT_UBUNTU_MIRRORS:-http://azure.archive.ubuntu.com/ubuntu http://archive.ubuntu.com/ubuntu}"

log() { echo "ffmpeg-container-image: $*"; }

if [ -f "${cache_dir}/complete" ] && [ -f "$tarball" ]; then
  if zstd -dc "$tarball" | docker load; then
    log "loaded the cached image (${tarball})"
    exit 0
  fi
  log "the cached image did not load; building it"
fi

delay=60
for attempt in 1 2 3; do
  log "docker build, try ${attempt} of 3"
  if docker build --build-arg "UBUNTU_MIRRORS=${mirrors}" -t "$image" "$context"; then
    break
  fi
  if [ "$attempt" -eq 3 ]; then
    echo "::error::docker build of ${image} failed three times (Docker Hub or every Ubuntu mirror unreachable)"
    exit 1
  fi
  log "docker build failed; next try in ${delay} s"
  sleep "$delay"
  delay=$((delay * 2))
done

rm -rf "$cache_dir"
mkdir -p "$cache_dir"
docker save "$image" | zstd -q -T0 -3 -o "$tarball"
touch "${cache_dir}/complete"
log "built the image and wrote $(du -h "$tarball" | cut -f1) to ${tarball}"

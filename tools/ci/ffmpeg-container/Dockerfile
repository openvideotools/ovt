# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# ffmpeg 6.1 with libx265 3.5 for the hosted ubuntu-22.04 CI jobs (setup-ovt input `ffmpeg-container`). The committed
# pattern streams (tests/corpora/patterns, tools/gen_hdr_patterns.py) were muxed by ffmpeg 6.x, and the byte-exact
# `gen_hdr_patterns.py --check` of tools/tests cannot pass with 22.04's ffmpeg 4.4, whose MP4 muxer writes other
# bytes. The x265 pin in encoder.json (3.5+1-f0c1022b6) is Ubuntu's own x265, so only a distro build of the same
# series fits; a static third-party build would carry another x265 and make the check skip. The image is built in
# the CI job and used only through a wrapper on PATH; it is never uploaded or shipped (the base is pinned by digest (ubuntu 24.04 as of 2026-11-13); ffmpeg is GPL-2.0-or-later
# in this build; nothing of it enters an OVT artefact).
#
# The apt step tries several mirrors with backoff (apt-install.sh); CI passes the runner's own Azure mirror first. CI
# also keeps the built image in the Actions cache (tools/ci/ffmpeg-container-image.sh), so a cached run needs neither
# Docker Hub nor an Ubuntu mirror, and its ffmpeg is byte-for-byte the one of the main run that filled the cache.
FROM ubuntu:24.04@sha256:2198e4c65076e9cb0b3d695219df667c0e3b0072da64ca3c2648aca17dcecaf5
ARG UBUNTU_MIRRORS="http://archive.ubuntu.com/ubuntu http://azure.archive.ubuntu.com/ubuntu"
COPY apt-install.sh /usr/local/sbin/ovt-apt-install
RUN ovt-apt-install ffmpeg

# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The oracle image ghcr.io/openvideotools/ovt-oracles:<yyyymmdd> (chapter 14 §14.2.6, WI-0.554).
# Build context: tests/oracles/.   docker build -t ovt-oracles tests/oracles
#
# Stages: toolchain (pinned Ubuntu snapshot) -> one build stage per source-built oracle -> `oracles`, the
# final image. Every tool is installed into /opt/ovt-oracles and on PATH; `oracle-versions` prints the
# version table of ORACLE_VERSIONS.md and `oracle-smoke-test` runs the §14.4 commands once.
# The in-house oracle programs are added to the `oracles` stage by WI-0.562, WI-0.563, WI-0.565 and WI-1.575.
# Pins live in the build scripts and the ARGs below; ORACLE_VERSIONS.md records every one of them.

FROM ubuntu:24.04@sha256:fe81560990fae86dc4743202b2cb4d3df98d0bcf949173cecef15ce1127ef852 AS toolchain

# Every apt package comes from one dated archive snapshot, so a rebuild installs the same versions.
ARG UBUNTU_SNAPSHOT="20261101T000000Z"
ENV DEBIAN_FRONTEND=noninteractive \
    OVT_ORACLES_PREFIX=/opt/ovt-oracles \
    OVT_ORACLES_STAMPS=/opt/ovt-oracles/share/ovt-oracles/stamps \
    PKG_CONFIG_PATH=/opt/ovt-oracles/lib/pkgconfig \
    NODE_PATH=/opt/ovt-oracles/node/node_modules \
    PATH=/opt/ovt-oracles/bin:/opt/ovt-oracles/venv/bin:/opt/node/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

# ca-certificates first (snapshot.ubuntu.com is HTTPS-only); everything after that is the snapshot.
# libgstreamer-plugins-bad1.0-dev is unpacked, not installed: as a package it depends on the -dev package of
# every bad plugin (OpenCV, VTK, GDAL, Qt 5, MPI: about 2 GB). The codecparsers headers, .pc file and .so
# link need only the GStreamer core and base -dev packages and the bad runtime library installed above.
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates \
 && printf 'APT::Snapshot "%s";\n' "${UBUNTU_SNAPSHOT}" > /etc/apt/apt.conf.d/50ovt-snapshot \
 && apt-get update \
 && apt-get install -y --no-install-recommends \
      build-essential pkg-config git curl unzip xz-utils xxd cmake ninja-build meson nasm \
      autoconf automake libtool python3 python3-dev python3-venv \
      golang-go \
      libnuma-dev zlib1g-dev libssl-dev libogg-dev libopus-dev libpng-dev libjpeg-dev \
      libvulkan-dev libshaderc-dev liblcms2-dev libass-dev \
      libx11-dev libxext-dev libxrandr-dev libxpresent-dev libxss-dev libxinerama-dev libxkbcommon-dev \
      mesa-vulkan-drivers xvfb \
      mediainfo mkvtoolnix \
      libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev libgstreamer-plugins-bad1.0-0 \
 && cd /tmp && apt-get download libgstreamer-plugins-bad1.0-dev \
 && dpkg-deb -x libgstreamer-plugins-bad1.0-dev_*.deb / && rm libgstreamer-plugins-bad1.0-dev_*.deb \
 && rm -rf /var/lib/apt/lists/* \
 && echo /opt/ovt-oracles/lib > /etc/ld.so.conf.d/ovt-oracles.conf

# --- libaom, x264, x265, dav1d, libvmaf/vmaf, FFmpeg ------------------------------------------------------
FROM toolchain AS codecs
COPY lib.sh build_libaom_inspect.sh /src/
RUN bash /src/build_libaom_inspect.sh && ldconfig
COPY build_ffmpeg_oracle.sh ffmpeg_mvs.c /src/
RUN bash /src/build_ffmpeg_oracle.sh && ldconfig

# --- libplacebo + mpv (links the FFmpeg above) -----------------------------------------------------------
FROM codecs AS mpv
COPY build_extra.sh /src/
RUN bash /src/build_extra.sh mpv

# --- independent oracles ----------------------------------------------------------------------------------
FROM toolchain AS gpac
COPY lib.sh build_extra.sh /src/
RUN bash /src/build_extra.sh gpac

FROM toolchain AS bento4
COPY lib.sh build_extra.sh /src/
RUN bash /src/build_extra.sh bento4

FROM toolchain AS daala
COPY lib.sh build_extra.sh /src/
RUN bash /src/build_extra.sh daala

FROM toolchain AS jm
COPY lib.sh build_jm.sh /src/
RUN bash /src/build_jm.sh

FROM toolchain AS hm
COPY lib.sh build_hm.sh hm_cu_dump.cpp hm_rps_dump.cpp /src/
RUN bash /src/build_hm.sh

FROM toolchain AS mp4ff
ARG MP4FF_VERSION="v0.48.0"
# GOTOOLCHAIN=local: never download another Go; the module checksums come from sum.golang.org.
RUN GOTOOLCHAIN=local GOFLAGS=-trimpath GOBIN=/opt/ovt-oracles/bin GOPATH=/tmp/go \
      go install "github.com/Eyevinn/mp4ff/cmd/mp4ff-info@${MP4FF_VERSION}" \
 && rm -rf /tmp/go
# The senc dump of tests/golden/cenc (WI-1.221, #1376): the same mp4ff module, pinned by mp4ff_senc/go.sum
# (-mod=readonly fails on any module go.sum does not list). Oracle-only: nothing shipped links it.
COPY lib.sh /src/lib.sh
COPY mp4ff_senc/ /src/mp4ff_senc/
RUN cd /src/mp4ff_senc \
 && export GOTOOLCHAIN=local GOFLAGS="-trimpath -mod=readonly" GOPATH=/tmp/go \
 && go build -o /opt/ovt-oracles/bin/mp4ff_senc . \
 && bash -c 'source /src/lib.sh && ovt_stamp mp4ff_senc "mp4ff_senc (OVT tests/oracles) on $(go list -m github.com/Eyevinn/mp4ff)"' \
 && rm -rf /tmp/go

# --- the oracle image -------------------------------------------------------------------------------------
# The in-house GStreamer codecparsers oracle (WI-0.562): tests/oracles/gst_parse_oracle.c, gst_fields.h generated by
# tools/gen_gst_fields.py and committed. Built on the toolchain stage, which has the codecparsers dev files.
FROM toolchain AS gst_oracle
COPY lib.sh CMakeLists.txt gst_parse_oracle.c gst_fields.h /src/gst/
RUN bash -c 'source /src/gst/lib.sh \
 && cmake -S /src/gst -B /tmp/gst-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="${OVT_ORACLES_PREFIX}" \
 && cmake --build /tmp/gst-build && cmake --install /tmp/gst-build \
 && ovt_stamp gst_parse_oracle "gst_parse_oracle (OVT tests/oracles) on gstreamer-codecparsers $(pkg-config --modversion gstreamer-codecparsers-1.0)"'

# The vendored x264 SSIM kernel (WI-0.565, chapter 14 §14.4.12): tests/oracles/x264_ssim, GPL-2.0-or-later, oracle-only.
FROM toolchain AS x264_ssim
COPY lib.sh /src/lib.sh
COPY x264_ssim/ /src/x264_ssim/
RUN bash -c 'source /src/lib.sh \
 && cmake -S /src/x264_ssim -B /tmp/x264_ssim-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="${OVT_ORACLES_PREFIX}" \
 && cmake --build /tmp/x264_ssim-build && cmake --install /tmp/x264_ssim-build \
 && ovt_stamp x264_ssim "x264_ssim (OVT tests/oracles) on x264 r3191"'

FROM toolchain AS oracles
COPY --from=mpv /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=gpac /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=bento4 /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=daala /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=jm /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=hm /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=mp4ff /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=gst_oracle /opt/ovt-oracles/ /opt/ovt-oracles/
COPY --from=x264_ssim /opt/ovt-oracles/ /opt/ovt-oracles/
RUN ldconfig

COPY lib.sh install_tsduck.sh /src/
RUN apt-get update && bash /src/install_tsduck.sh && rm -rf /var/lib/apt/lists/*

# hdr10plus_tool (MIT), the upstream static release binary: the HDR10+ inject of the hdr_hdr10plus_dv81 corpus post
# step (tools/fetch_corpora.py mp4box_dv_remux, #769, #1026). Test-only: nothing shipped runs or links it.
ARG HDR10PLUS_TOOL_VERSION="1.7.2"
ARG HDR10PLUS_TOOL_SHA256="06385f37a639d61ba21d4be3150c863846933bc3b58110e094d8fc8f1c2249f2"
RUN bash -c 'source /src/lib.sh \
 && ovt_download "https://github.com/quietvoid/hdr10plus_tool/releases/download/${HDR10PLUS_TOOL_VERSION}/hdr10plus_tool-${HDR10PLUS_TOOL_VERSION}-x86_64-unknown-linux-musl.tar.gz" "${HDR10PLUS_TOOL_SHA256}" /tmp/hdr10plus_tool.tar.gz \
 && tar xzf /tmp/hdr10plus_tool.tar.gz -C /opt/ovt-oracles/bin ./hdr10plus_tool && rm /tmp/hdr10plus_tool.tar.gz \
 && chmod 0755 /opt/ovt-oracles/bin/hdr10plus_tool'

ARG NODE_VERSION="v20.20.2"
ARG NODE_SHA256="df770b2a6f130ed8627c9782c988fda9669fa23898329a61a871e32f965e007d"
RUN bash -c 'source /src/lib.sh \
 && ovt_download "https://nodejs.org/dist/${NODE_VERSION}/node-${NODE_VERSION}-linux-x64.tar.xz" "${NODE_SHA256}" /tmp/node.tar.xz \
 && mkdir -p /opt/node && tar xJf /tmp/node.tar.xz -C /opt/node --strip-components=1 && rm /tmp/node.tar.xz'
COPY package.json package-lock.json /opt/ovt-oracles/node/
RUN cd /opt/ovt-oracles/node && npm ci --ignore-scripts --no-audit --no-fund

COPY requirements.txt /src/
RUN python3 -m venv /opt/ovt-oracles/venv \
 && pip install --no-cache-dir --require-hashes --no-deps -r /src/requirements.txt

# SPEC-ASSUMPTION(#47): google/uvq at a PyTorch revision; the reference CLI is
# `uvq_inference.py --model_version 1.5` (Karl's answer on #47; D11 is revised at the next amendment pass).
# The PyTorch checkpoints are part of the repository; the TensorFlow SavedModels under models/ are dropped.
ARG UVQ_COMMIT="c204ecc04f093e90c941cb126c7ac3d5beca0414"
RUN bash -c 'source /src/lib.sh \
 && ovt_git_fetch https://github.com/google/uvq.git "${UVQ_COMMIT}" "${UVQ_COMMIT}" /opt/ovt-oracles/uvq \
 && rm -rf /opt/ovt-oracles/uvq/.git /opt/ovt-oracles/uvq/models && ovt_stamp uvq "google/uvq ${UVQ_COMMIT}"'

COPY ORACLE_VERSIONS.md oracle_versions.py smoke_test.sh recipe_tools.py recipe_tools.json mpv_capture.py \
     /opt/ovt-oracles/share/ovt-oracles/
RUN ln -s ../share/ovt-oracles/oracle_versions.py /opt/ovt-oracles/bin/oracle-versions \
 && ln -s ../share/ovt-oracles/smoke_test.sh /opt/ovt-oracles/bin/oracle-smoke-test \
 && ln -s ../share/ovt-oracles/recipe_tools.py /opt/ovt-oracles/bin/oracle-recipe-tools \
 && ln -s ../share/ovt-oracles/mpv_capture.py /opt/ovt-oracles/bin/mpv_capture.py \
 && chmod 0755 /opt/ovt-oracles/share/ovt-oracles/*.py /opt/ovt-oracles/share/ovt-oracles/*.sh \
 && bash -c 'source /src/lib.sh && ovt_stamp mpv_capture "mpv_capture.py (OVT tests/oracles) on $(mpv --no-config --version | head -n 1 | cut -d" " -f1,2)"'

WORKDIR /work
CMD ["oracle-versions"]

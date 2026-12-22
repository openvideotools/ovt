#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# CIBW_BEFORE_ALL of .github/workflows/wheels.yml (chapter 13 §13.7.1 python-wheels, WI-4.540): runs once per platform
# before cibuildwheel builds the cp311/cp312/cp313 wheels, from the project root. Installs the host tools the vcpkg
# ports and the third_party Meson/autotools builds need (FFmpeg core flavour, dav1d, libvmaf) and bootstraps vcpkg.
# The wheels then share one CMake build tree (SKBUILD_BUILD_DIR), so libovt_core compiles once per platform and only
# ovt._core is rebuilt per interpreter.
#
#   tools/ci/wheel-before-all.sh
set -euo pipefail

case "$(uname -s)" in
  Linux)
    # manylinux_2_28 (AlmaLinux 8): gcc-toolset is preinstalled; nasm lives in EPEL / powertools. `perl` is the full
    # distribution (FindBin, IPC::Cmd, Time::Piece for the OpenSSL port); EL8 has no separate perl-FindBin package.
    # vim-common provides xxd (libvmaf compiles its built-in models with it).
    dnf install -y -q epel-release || true
    dnf config-manager --set-enabled powertools 2>/dev/null || dnf config-manager --set-enabled crb 2>/dev/null || true
    dnf install -y -q zip unzip tar git curl perl nasm pkgconf-pkg-config vim-common \
      autoconf automake libtool
    py=/opt/python/cp312-cp312/bin/python
    ;;
  Darwin)
    # Homebrew for the C tools (cmake is preinstalled on the runner images). Not brew's meson: it depends on
    # brew's newest Python, which macos-15-intel (Homebrew Tier 3) builds from source for 10+ minutes and then fails
    # to link over the image's python.org framework. meson goes into build/hosttools instead (pip, pinned), which
    # wheels.yml puts first on PATH through CIBW_ENVIRONMENT_MACOS.
    brew install nasm pkg-config autoconf automake libtool ninja
    # Only the meson entry point is linked into build/hosttools/bin, so the venv's python never shadows the
    # interpreter cibuildwheel builds for.
    python3 -m venv build/hosttools/venv
    build/hosttools/venv/bin/python -m pip install --quiet "$(grep -E '^meson==' tools/requirements.txt)"
    mkdir -p build/hosttools/bin
    ln -sf "$PWD/build/hosttools/venv/bin/meson" build/hosttools/bin/meson
    py=
    ;;
  *)
    echo "wheel-before-all.sh: unsupported host $(uname -s)" >&2
    exit 1
    ;;
esac

# Linux: meson for the third_party Meson builds (pinned in tools/requirements.txt), cmake/ninja for vcpkg and the build.
if [ -n "$py" ]; then
  "$py" -m pip install --quiet "$(grep -E '^meson==' tools/requirements.txt)" cmake==3.31.6 ninja==1.11.1.4
  bindir=$("$py" -c 'import sysconfig; print(sysconfig.get_path("scripts"))')
  for tool in meson cmake ninja; do
    ln -sf "$bindir/$tool" "/usr/local/bin/$tool"
  done
fi

# wheels.yml checks out the submodule on the host before cibuildwheel copies the project.
tools/ci/vcpkg-bootstrap.sh

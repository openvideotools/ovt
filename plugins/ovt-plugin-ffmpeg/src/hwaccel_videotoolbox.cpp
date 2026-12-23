// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The VideoToolbox path of the playback decoder (chapter 07 §7.6.3 platform table, WI-2.171d; macOS): libavcodec's
// native h264 / hevc decoders with the videotoolbox hwaccel over a VideoToolbox device context. Frames come back as
// AV_PIX_FMT_VIDEOTOOLBOX surfaces that playback.cpp copies to CPU memory (NV12 / P010, semi-planar). AV1 has no
// VideoToolbox hwaccel at the FFmpeg pin and stays on libdav1d. Output order follows the frames' pts, never their
// arrival (libavcodec reorders them; the host trusts the packet tag in `opaque`).

#include <array>
#include <span>
#include <string>

#include "playback_hw.hpp"

#include "ovt/abi/playback_decoder_v1.h"

namespace ovt::playback {

namespace {

bool prepare_videotoolbox(AVCodecID codec_id, void* /*java_vm*/, HwOpenResult* out, std::string* why) {
  return prepare_device_path(codec_id, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, "videotoolbox", out, why);
}

constexpr std::array<HwPath, 1> kPaths{{{OVT_PLAYBACK_HW_VIDEOTOOLBOX, "videotoolbox", &prepare_videotoolbox}}};

}  // namespace

std::span<const HwPath> hw_paths() noexcept {
  return kPaths;
}

}  // namespace ovt::playback

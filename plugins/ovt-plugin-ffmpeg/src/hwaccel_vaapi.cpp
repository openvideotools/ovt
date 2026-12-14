// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The VA-API path of the playback decoder (chapter 07 §7.6.3 platform table, WI-2.171d; Linux): libavcodec's native
// decoders with the vaapi hwaccel over a VA-API device context (the default DRM render node, else the X11 display).
// Frames come back as AV_PIX_FMT_VAAPI surfaces that playback.cpp copies to CPU memory with av_hwframe_transfer_data
// (NV12 / P010, semi-planar). A machine without a VA driver has no device and the software decoder takes over.

#include <array>
#include <span>
#include <string>

#include "playback_hw.hpp"

#include "ovt/abi/playback_decoder_v1.h"

namespace ovt::playback {

namespace {

bool prepare_vaapi(AVCodecID codec_id, void* /*java_vm*/, HwOpenResult* out, std::string* why) {
  return prepare_device_path(codec_id, AV_HWDEVICE_TYPE_VAAPI, "vaapi", out, why);
}

constexpr std::array<HwPath, 1> kPaths{{{OVT_PLAYBACK_HW_VAAPI, "vaapi", &prepare_vaapi}}};

}  // namespace

std::span<const HwPath> hw_paths() noexcept {
  return kPaths;
}

}  // namespace ovt::playback

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MediaCodec path of the playback decoder (chapter 07 §7.6.3 platform table, WI-2.171d; Android): libavcodec's
// dedicated <codec>_mediacodec decoders in buffer mode, which hand out CPU frames (NV12, semi-planar) without a device
// context; the surface path (display-only 10-bit) is WI-4.460 with the GPU-resident frames. MediaCodec needs the
// JavaVM before avcodec_open2: the host passes it in ovt_PlaybackOpen.java_vm (the Android shell's JNI_OnLoad sets it
// as well); without one the path is unavailable and the software decoder takes over.

#include <array>
#include <span>
#include <string>

#include "playback_hw.hpp"

extern "C" {
#include <libavcodec/jni.h>
}

#include "ovt/abi/playback_decoder_v1.h"

namespace ovt::playback {

namespace {

const char* mediacodec_decoder_name(AVCodecID codec_id) noexcept {
  switch (codec_id) {
    case AV_CODEC_ID_H264:
      return "h264_mediacodec";
    case AV_CODEC_ID_HEVC:
      return "hevc_mediacodec";
    case AV_CODEC_ID_AV1:
      return "av1_mediacodec";
    case AV_CODEC_ID_VP9:
      return "vp9_mediacodec";
    case AV_CODEC_ID_MPEG2VIDEO:
      return "mpeg2_mediacodec";
    default:
      return nullptr;
  }
}

bool prepare_mediacodec(AVCodecID codec_id, void* java_vm, HwOpenResult* out, std::string* why) {
  const char* name = mediacodec_decoder_name(codec_id);
  if (name == nullptr) {
    *why = std::string("no MediaCodec decoder for ") + avcodec_get_name(codec_id);
    return false;
  }
  const AVCodec* codec = avcodec_find_decoder_by_name(name);
  if (codec == nullptr) {
    *why = std::string(name) + " is not in this libavcodec";
    return false;
  }
  if (java_vm != nullptr) {
    if (const int rc = av_jni_set_java_vm(java_vm, nullptr); rc < 0) {
      *why = "av_jni_set_java_vm failed (" + std::to_string(rc) + ")";
      return false;
    }
  } else if (av_jni_get_java_vm(nullptr) == nullptr) {
    *why = "no JavaVM: set ovt_PlaybackOpen.java_vm";
    return false;
  }
  out->codec = codec;
  out->device = nullptr;  // buffer mode: CPU frames, no device context
  out->hw_pix_fmt = AV_PIX_FMT_NONE;
  out->name = "mediacodec";
  return true;
}

constexpr std::array<HwPath, 1> kPaths{{{OVT_PLAYBACK_HW_MEDIACODEC, "mediacodec", &prepare_mediacodec}}};

}  // namespace

std::span<const HwPath> hw_paths() noexcept {
  return kPaths;
}

}  // namespace ovt::playback

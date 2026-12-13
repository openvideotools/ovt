// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// fuzz_plugin_playback_ffmpeg (WI-2.171, chapter 7 §7.6.3, chapter 14 §14.7.1): push()/next() of the playback decoder
// table (ovt_playback_decoder_v1) of ovt-plugin-ffmpeg, software path. Input byte 0 picks the codec (bit 0: 0 = H.264
// with the canned I_PCM parameter sets of tests/h264_synth.hpp pushed first, 1 = HEVC with nothing pushed first), the
// thread count (bits 1..2, 1..4) and whether the input is pushed as one packet per Annex B unit (bit 3 clear) or
// whole (bit 3 set). Every status must be OVT_OK or OVT_E_CORRUPT, next() must hand out frames whose plane pointers
// and strides agree with the geometry it reports, and frame_release() must take every frame; anything else, like a
// crash or a sanitizer report, is a finding. Work per input is bounded as in fuzz_plugin_push_ffmpeg: the fuzzing
// build limits a picture to 921 600 luma samples, and once the frames handed out reach kSampleBudget samples no
// further unit is pushed and the decoder is closed without a flush. A crash inside FFmpeg itself is reported
// upstream and the input kept under core/tests/fuzz/regressions/plugin_playback_ffmpeg/ with the replay marked
// [xfail-upstream] (§14.7.1).
// Seeds: core/tests/fuzz/corpus/plugin_playback_ffmpeg/ (the plugin_push_ffmpeg seeds: I_PCM pictures and two x264
// clips).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "../h264_synth.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"

namespace {

constexpr uint8_t kCodecH264 = 1;  // ovt.fb.Codec.H264
constexpr uint8_t kCodecH265 = 2;  // ovt.fb.Codec.H265
// Luma samples of the frames handed out after which an input stops: 16 pictures of the fuzzing build's largest size.
constexpr uint64_t kSampleBudget = uint64_t{16} * 3600 * 256;
constexpr std::array<uint8_t, 4> kStartCode{0, 0, 0, 1};

// A finding that is not a crash of the decoder: the plugin broke its own contract.
[[noreturn]] void contract_violation() {
  std::abort();
}

const ovt_PlaybackDecoderApi& playback_api() {
  static ovt::analysis::PluginRegistry registry(
      ovt::analysis::PluginRegistry::Options{std::string(OVT_FFMPEG_PLUGIN_DIR), std::vector<std::string>{}});
  const ovt::analysis::LoadedPlugin* plugin = registry.find("ffmpeg");
  if (plugin == nullptr || plugin->playback == nullptr) {
    contract_violation();  // a misconfigured fuzz target must not pass silently
  }
  return *plugin->playback;
}

void expect_ok_or_corrupt(ovt_status st) {
  if (st != OVT_OK && st != OVT_E_CORRUPT) {
    contract_violation();
  }
}

// Takes every ready frame, checks its geometry and releases it; adds the luma samples of each to *samples.
void drain(const ovt_PlaybackDecoderApi& api, ovt_PlaybackDecoder* dec, uint64_t* samples) {
  for (;;) {
    ovt_PlaybackFrame frame{};
    frame.struct_size = sizeof(frame);
    if (api.next(dec, &frame) != OVT_OK) {
      contract_violation();
    }
    if (frame.ref == nullptr) {
      return;
    }
    if (frame.width == 0 || frame.height == 0 || frame.data[0] == nullptr || frame.stride[0] <= 0 ||
        frame.sample_bytes == 0 || frame.bit_depth < 8 || frame.bit_depth > 16) {
      contract_violation();
    }
    const int planes = frame.chroma_format == 0 ? 1 : (frame.semi_planar != 0 ? 2 : 3);
    for (int p = 0; p < planes; ++p) {
      if (frame.data[p] == nullptr || frame.stride[p] <= 0) {  // NOLINT(*-pro-bounds-constant-array-index)
        contract_violation();
      }
    }
    if (frame.crop_left + frame.crop_right >= frame.width || frame.crop_top + frame.crop_bottom >= frame.height) {
      contract_violation();
    }
    // Touch the last luma sample of the picture: an undersized buffer is what a sanitizer would catch here.
    const size_t last = static_cast<size_t>(frame.stride[0]) * (frame.height - 1) +
                        static_cast<size_t>(frame.width) * frame.sample_bytes - 1;
    const volatile uint8_t sink = frame.data[0][last];  // NOLINT(*-pro-bounds-pointer-arithmetic)
    (void)sink;
    *samples += static_cast<uint64_t>(frame.width) * frame.height;
    api.frame_release(frame.ref);
  }
}

// Offsets of the units after each 00 00 01 (a 4-byte start code's leading zero is not part of the previous unit).
void split_units(const uint8_t* data, size_t size, std::vector<std::pair<size_t, size_t>>* units) {
  size_t start = SIZE_MAX;
  for (size_t i = 0; i + 3 <= size; ++i) {
    if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {  // NOLINT(*-pro-bounds-pointer-arithmetic)
      if (start != SIZE_MAX) {
        size_t end = i;
        while (end > start && data[end - 1] == 0) {  // NOLINT(*-pro-bounds-pointer-arithmetic)
          --end;
        }
        units->emplace_back(start, end - start);
      }
      start = i + 3;
      i += 2;
    }
  }
  if (start == SIZE_MAX) {
    units->emplace_back(0, size);
  } else if (start < size) {
    units->emplace_back(start, size - start);
  }
}

// One Annex B packet: start code + unit.
std::vector<uint8_t> packet(const uint8_t* unit, size_t length) {
  std::vector<uint8_t> out(kStartCode.begin(), kStartCode.end());
  out.insert(out.end(), unit, unit + length);  // NOLINT(*-pro-bounds-pointer-arithmetic)
  return out;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2) {
    return 0;
  }
  const ovt_PlaybackDecoderApi& api = playback_api();
  const bool hevc = (data[0] & 1U) != 0;
  const bool whole = (data[0] & 8U) != 0;
  ovt_PlaybackOpen open{};
  open.struct_size = sizeof(open);
  open.codec = hevc ? kCodecH265 : kCodecH264;
  open.prefer_hw = OVT_PLAYBACK_SOFTWARE;
  open.hw_mask = 0;
  open.threads = 1 + ((data[0] >> 1) & 3);
  ovt_PlaybackDecoder* dec = nullptr;
  if (api.open(&open, &dec) != OVT_OK || dec == nullptr) {
    contract_violation();  // H.264 and HEVC software decoders are always linked
  }
  int64_t ordinal = 0;
  if (!hevc) {
    const std::vector<uint8_t> sps = packet(ovt_ffmpeg_test::pcm_sps().data(), ovt_ffmpeg_test::pcm_sps().size());
    const std::vector<uint8_t> pps = packet(ovt_ffmpeg_test::pcm_pps().data(), ovt_ffmpeg_test::pcm_pps().size());
    expect_ok_or_corrupt(api.push(dec, sps.data(), sps.size(), ordinal, ordinal, ordinal, 0));
    expect_ok_or_corrupt(api.push(dec, pps.data(), pps.size(), ordinal, ordinal, ordinal, 0));
  }

  const uint8_t* body = data + 1;  // NOLINT(*-pro-bounds-pointer-arithmetic)
  const size_t body_size = size - 1;
  std::vector<std::pair<size_t, size_t>> units;
  if (whole) {
    units.emplace_back(0, body_size);
  } else {
    split_units(body, body_size, &units);
  }
  uint64_t samples = 0;
  for (const auto& [offset, length] : units) {
    if (samples >= kSampleBudget) {
      api.close(dec);  // the frames libavcodec still holds are already decoded: skip the flush
      return 0;
    }
    if (length == 0) {
      continue;
    }
    ++ordinal;
    const uint8_t* unit = body + offset;  // NOLINT(*-pro-bounds-pointer-arithmetic)
    if (whole) {
      expect_ok_or_corrupt(api.push(dec, unit, length, ordinal, ordinal, ordinal, OVT_PLAYBACK_PKT_KEY));
    } else {
      const std::vector<uint8_t> pkt = packet(unit, length);
      expect_ok_or_corrupt(api.push(dec, pkt.data(), pkt.size(), ordinal, ordinal, ordinal, 0));
    }
    drain(api, dec, &samples);
  }
  expect_ok_or_corrupt(api.flush(dec));
  drain(api, dec, &samples);
  // A second flush and a push after the flush are allowed to fail, never to crash.
  (void)api.flush(dec);
  (void)api.push(dec, kStartCode.data(), kStartCode.size(), 0, 0, 0, 0);
  expect_ok_or_corrupt(api.reset(dec));
  api.close(dec);
  return 0;
}

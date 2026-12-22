// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Decoded-picture hashing shared by the decode tests (chapter 14 §14.5.3, WI-1.574): the bytes a picture hash covers
// (planar Y then U then V, cropped, 8-bit samples as 1 byte, deeper samples as 2-byte little-endian), for an
// ovt_Picture and for a libavcodec AVFrame, and the in-process FFmpeg reference (`ffmpeg -i <in> -f framemd5`:
// libavformat demuxes the file, libavcodec decodes it single-threaded with the exact crop).
#ifndef OVT_CORE_TESTS_DECODE_MD5_SUPPORT_HPP
#define OVT_CORE_TESTS_DECODE_MD5_SUPPORT_HPP

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "ovt/decode.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/md5.h>
}

namespace ovt::test::decode {

using Bytes = std::vector<uint8_t>;

/// One cropped plane of a picture, rows tightly packed.
struct Plane {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t sample_bytes = 1;
  Bytes samples;
};

/// The planes a hash covers: 1 for 4:0:0, else 3.
using Planes = std::vector<Plane>;

/// The cropped planes of a playback picture (crop_* applied, §6.6.1 rule 2 sample encoding).
Planes picture_planes(const ovt_Picture& pic);
/// The cropped planes of a decoded AVFrame (its width/height already cropped by libavcodec).
Planes frame_planes(const AVFrame& frame);

/// Lowercase hex MD5 of the planes packed back to back.
std::string planes_md5(const Planes& planes);

/// Incremental whole-sequence MD5 (`aomdec --md5`, `ffmpeg -f md5`, the JCT-VC `*_yuv.md5` of the whole YUV file).
class SequenceMd5 {
 public:
  SequenceMd5();
  ~SequenceMd5();
  SequenceMd5(const SequenceMd5&) = delete;
  SequenceMd5& operator=(const SequenceMd5&) = delete;
  SequenceMd5(SequenceMd5&&) = delete;
  SequenceMd5& operator=(SequenceMd5&&) = delete;
  void add(const Planes& planes);
  /// The digest of everything added; call once, last.
  std::string finish();

 private:
  struct AVMD5* md5_;  // libavutil declares no typedef for it
};

/// Decodes @p path with libavformat + libavcodec (the FFmpeg reference) and calls @p on_frame with every output frame
/// in output order. Returns false, with @p why set, when FFmpeg cannot open or decode the file.
/// @p export_side_data is OR-ed into AVCodecContext.export_side_data (AV_CODEC_EXPORT_DATA_FILM_GRAIN leaves AV1 film
/// grain unapplied: the chapter 14 §14.5.3 grain-less reference, WI-1.507d).
bool ffmpeg_decode(const std::filesystem::path& path, const std::function<void(const AVFrame&)>& on_frame,
                   std::string* why, int export_side_data = 0);

/// The first sample where @p a and @p b differ: plane, x, y and the two values; `found` is false when they are equal.
struct FirstDiff {
  bool found = false;
  int plane = 0;
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t a = 0;
  uint32_t b = 0;
  std::string why;  // set instead of a position when the planes' shapes differ
};
FirstDiff first_difference(const Planes& a, const Planes& b);

/// Luma PSNR in dB of @p test against @p ref (peak (1 << bit_depth) - 1); +infinity when they are equal.
double luma_psnr(const Planes& ref, const Planes& test, int bit_depth);

}  // namespace ovt::test::decode

#endif  // OVT_CORE_TESTS_DECODE_MD5_SUPPORT_HPP

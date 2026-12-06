// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand-made H.264 units for the tests of ovt-plugin-ffmpeg (no host dependency): a bit writer, a 32x16 Constrained
// Baseline SPS / PPS and IDR pictures of two I_PCM macroblocks whose samples are known.
#ifndef OVT_PLUGIN_FFMPEG_TESTS_H264_SYNTH_HPP
#define OVT_PLUGIN_FFMPEG_TESTS_H264_SYNTH_HPP

#include <cstdint>
#include <utility>
#include <vector>

namespace ovt_ffmpeg_test {

class BitWriter {
 public:
  BitWriter& bits(uint32_t value, int n) {
    for (int i = n - 1; i >= 0; --i) {
      bit((value >> i) & 1U);
    }
    return *this;
  }
  BitWriter& ue(uint32_t v) {  // Exp-Golomb, H.264 9.1
    const uint32_t x = v + 1;
    int len = 0;
    while ((x >> len) > 1) {
      ++len;
    }
    return bits(0, len).bits(x, len + 1);
  }
  BitWriter& align_zero() {
    while (n_ != 0) {
      bit(0);
    }
    return *this;
  }
  BitWriter& trailing() { return bits(1, 1).align_zero(); }  // rbsp_trailing_bits
  BitWriter& se(int v) { return ue(v > 0 ? (2U * static_cast<uint32_t>(v)) - 1U : 2U * static_cast<uint32_t>(-v)); }
  void byte(uint8_t b) { bits(b, 8); }
  std::vector<uint8_t> take() { return std::move(out_); }

 private:
  void bit(uint32_t b) {
    cur_ = static_cast<uint8_t>((static_cast<uint32_t>(cur_) << 1U) | b);
    if (++n_ == 8) {
      out_.push_back(cur_);
      cur_ = 0;
      n_ = 0;
    }
  }
  std::vector<uint8_t> out_;
  uint8_t cur_ = 0;
  int n_ = 0;
};

// Constrained Baseline, level 1.0, 32x16 luma (two macroblocks), POC type 2, no VUI. Other sizes (in macroblocks)
// are for the picture-size limit; the caller checks that they need no emulation prevention.
inline std::vector<uint8_t> pcm_sps(uint32_t width_mbs = 2, uint32_t height_mbs = 1) {
  BitWriter w;
  w.bits(0x6742C00AU, 32);    // SPS NAL (nal_ref_idc 3), profile_idc 66, constraint_set0/1, level_idc 10
  w.ue(0).ue(0).ue(2).ue(1);  // sps id, log2_max_frame_num_minus4, pic_order_cnt_type 2, max_num_ref_frames
  w.bits(0, 1).ue(width_mbs - 1).ue(height_mbs - 1);  // no frame_num gaps; picture size in macroblocks
  w.bits(0b1100, 4).trailing();                       // frame_mbs_only, direct_8x8_inference, no cropping, no VUI
  return w.take();
}

inline std::vector<uint8_t> pcm_pps() {
  BitWriter w;
  w.bits(0x68, 8).ue(0).ue(0);  // PPS NAL, pps id, sps id
  w.bits(0, 2).ue(0);           // CAVLC, no bottom_field_pic_order_in_frame_present, one slice group
  w.ue(0).ue(0).bits(0, 3);     // one reference per list, no weighted prediction
  w.ue(0).ue(0).ue(0);          // pic_init_qp_minus26, pic_init_qs_minus26, chroma_qp_index_offset: se(0)
  w.bits(0b100, 3).trailing();  // deblocking_filter_control_present; no constrained intra, no redundant_pic_cnt
  return w.take();
}

// The sample value of picture @p pic at (x, y) of plane @p c; never 0, so no emulation prevention is needed.
inline uint8_t pcm_sample(int pic, int c, int x, int y) {
  return static_cast<uint8_t>(16 + ((pic * 37 + c * 61 + x * 5 + y * 11) % 224));
}

// An IDR picture of two I_PCM macroblocks whose samples are pcm_sample(pic, ...).
inline std::vector<uint8_t> pcm_idr(int pic) {
  BitWriter w;
  w.bits(0x65, 8).ue(0).ue(7).ue(0);  // IDR NAL (nal_ref_idc 3), first_mb_in_slice 0, slice_type I (all), pps id
  w.bits(0, 4).ue(static_cast<uint32_t>(pic % 2));  // frame_num; idr_pic_id differs between consecutive IDRs
  w.bits(0, 2).ue(0).ue(1);  // no_output_of_prior_pics, not long-term, slice_qp_delta se(0), deblocking off
  for (int mb = 0; mb < 2; ++mb) {
    w.ue(25).align_zero();  // mb_type I_PCM, pcm_alignment_zero_bit
    for (int c = 0; c < 3; ++c) {
      const int n = c == 0 ? 16 : 8;
      for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
          w.byte(pcm_sample(pic, c, (mb * n) + x, y));
        }
      }
    }
  }
  w.trailing();
  return w.take();
}

inline std::vector<uint8_t> pcm_plane(int pic, int c) {
  const int w = c == 0 ? 32 : 16;
  const int h = c == 0 ? 16 : 8;
  std::vector<uint8_t> out;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      out.push_back(pcm_sample(pic, c, x, y));
    }
  }
  return out;
}

}  // namespace ovt_ffmpeg_test

#endif  // OVT_PLUGIN_FFMPEG_TESTS_H264_SYNTH_HPP

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// bench_index_*: ovt_stream_build_index() over a container-backed stream (chapter 7 §7.4, chapter 14 §14.9.3,
// WI-1.573b). The build is the header-only pass: slice headers are parsed for every frame, the slice data is never
// read, and frames beyond the first 10 000 get no header tree (§7.4.5). Opening the file, the container and the stream
// is not timed.
//
//   bench_index_h264_1h_1080p     recipe 27 `syn_h264_1h_1080p` (one hour, 108 000 frames); without the corpus file a
//                                 stand-in MP4 of the same shape: 108 000 one-slice samples with a real 1080p SPS and
//                                 PPS and valid slice headers (IDR every 30th frame) and no slice data. The stand-in
//                                 checks the harness and the frame count; the budget is judged on the corpus file only
//                                 (`corpus` counter 1).
//   bench_index_h264_1h_1080p_nocopy  the same input built without the caller's copy of the index (out_index NULL,
//                                 the index read from the stream's own buffer, as `ovt index` does; #2072)
//   bench_index_h265_10min_1080p  recipe 27 `syn_h265_10min_1080p` (corpus file only: skipped without it)
//   bench_index_av1_10min_1080p   recipe 27 `syn_av1_10min_1080p` (corpus file only: skipped without it)
//
// OVT_REQUIRE_CORPORA=1 turns a missing corpus file into an error for all three.

#include <benchmark/benchmark.h>

#include <unistd.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "mp4_stand_in.hpp"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"
#include "ovt_perf.hpp"

namespace {

namespace fs = std::filesystem;
using ovt::perf::mp4::box;
using ovt::perf::mp4::Bytes;
using ovt::perf::mp4::cat;
using ovt::perf::mp4::put;
using ovt::perf::mp4::put32;
using ovt::perf::mp4::table;

constexpr uint32_t kFrames = 108000;  // one hour at 30 fps
constexpr uint32_t kGop = 30;
constexpr uint32_t kTimescale = 30000;
constexpr uint32_t kSampleDuration = 1000;
constexpr uint32_t kSampleBytes = 24;  // 4-byte length + 1-byte NAL header + slice header + filler

// ---- the stand-in's H.264 bytes ------------------------------------------------------------------------------------

class BitWriter {
 public:
  void bit(unsigned v) {
    cur_ = static_cast<uint8_t>((static_cast<unsigned>(cur_) << 1U) | (v & 1U));
    if (++n_ == 8) {
      out_.push_back(cur_);
      cur_ = 0;
      n_ = 0;
    }
  }
  void u(unsigned bits, uint32_t v) {
    for (unsigned i = bits; i > 0; --i) {
      bit((v >> (i - 1U)) & 1U);
    }
  }
  void ue(uint32_t v) {
    const uint32_t x = v + 1;
    unsigned len = 0;
    while ((x >> (len + 1U)) != 0) {
      ++len;
    }
    u(len, 0);
    u(len + 1U, x);
  }
  void se(int32_t v) { ue(v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * v)); }
  void trailing() {
    bit(1);
    while (n_ != 0) {
      bit(0);
    }
  }
  [[nodiscard]] const Bytes& bytes() const { return out_; }

 private:
  Bytes out_;
  uint8_t cur_ = 0;
  unsigned n_ = 0;
};

// NAL unit bytes: header, RBSP with emulation prevention.
Bytes nal(uint8_t header, const Bytes& rbsp) {
  Bytes out{header};
  unsigned zeros = 0;
  for (const uint8_t b : rbsp) {
    if (zeros >= 2 && b <= 3) {
      out.push_back(3);
      zeros = 0;
    }
    out.push_back(b);
    zeros = b == 0 ? zeros + 1 : 0;
  }
  return out;
}

// Baseline profile, level 4.0, 1920x1080 (cropped from 1088), POC type 2 (no B frames), log2_max_frame_num 8.
Bytes sps_nal() {
  BitWriter w;
  w.u(8, 66);
  w.u(8, 0);
  w.u(8, 40);
  w.ue(0);    // seq_parameter_set_id
  w.ue(4);    // log2_max_frame_num_minus4
  w.ue(2);    // pic_order_cnt_type
  w.ue(1);    // max_num_ref_frames
  w.u(1, 0);  // gaps_in_frame_num_value_allowed_flag
  w.ue(119);  // pic_width_in_mbs_minus1
  w.ue(67);   // pic_height_in_map_units_minus1
  w.u(1, 1);  // frame_mbs_only_flag
  w.u(1, 1);  // direct_8x8_inference_flag
  w.u(1, 1);  // frame_cropping_flag
  w.ue(0);
  w.ue(0);
  w.ue(0);
  w.ue(4);    // crop_bottom (4 * 2 luma rows)
  w.u(1, 0);  // vui_parameters_present_flag
  w.trailing();
  return nal(0x67, w.bytes());
}

Bytes pps_nal() {
  BitWriter w;
  w.ue(0);    // pic_parameter_set_id
  w.ue(0);    // seq_parameter_set_id
  w.u(1, 0);  // entropy_coding_mode_flag
  w.u(1, 0);  // bottom_field_pic_order_in_frame_present_flag
  w.ue(0);    // num_slice_groups_minus1
  w.ue(0);    // num_ref_idx_l0_default_active_minus1
  w.ue(0);    // num_ref_idx_l1_default_active_minus1
  w.u(1, 0);  // weighted_pred_flag
  w.u(2, 0);  // weighted_bipred_idc
  w.se(0);    // pic_init_qp_minus26
  w.se(0);    // pic_init_qs_minus26
  w.se(0);    // chroma_qp_index_offset
  w.u(1, 0);  // deblocking_filter_control_present_flag
  w.u(1, 0);  // constrained_intra_pred_flag
  w.u(1, 0);  // redundant_pic_cnt_present_flag
  w.trailing();
  return nal(0x68, w.bytes());
}

// One length-prefixed sample of `kSampleBytes` bytes: an IDR slice (frame 0 of a GOP) or a P slice, no slice data
// beyond 0xAA filler (which is never read).
Bytes sample(uint32_t frame) {
  const bool idr = frame % kGop == 0;
  BitWriter w;
  w.ue(0);               // first_mb_in_slice
  w.ue(idr ? 7U : 5U);   // slice_type: I / P (all slices)
  w.ue(0);               // pic_parameter_set_id
  w.u(8, frame % kGop);  // frame_num
  if (idr) {
    w.ue(0);    // idr_pic_id
    w.u(1, 0);  // no_output_of_prior_pics_flag
    w.u(1, 0);  // long_term_reference_flag
  } else {
    w.u(1, 0);  // num_ref_idx_active_override_flag
    w.u(1, 0);  // ref_pic_list_modification_flag_l0
    w.u(1, 0);  // adaptive_ref_pic_marking_mode_flag
  }
  w.se(0);  // slice_qp_delta
  w.trailing();
  Bytes body = nal(idr ? 0x65 : 0x41, w.bytes());
  while (body.size() < kSampleBytes - 4U) {
    body.push_back(0xAA);
  }
  Bytes out;
  put32(out, static_cast<uint32_t>(body.size()));
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

void put16(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v >> 8U));
  b.push_back(static_cast<uint8_t>(v));
}
void zeros(Bytes& b, size_t n) {
  b.insert(b.end(), n, 0);
}

Bytes moov(uint32_t mdat_offset) {
  Bytes tkhd;
  for (const uint32_t w : {3U, 0U, 0U, 1U, 0U, kFrames * kSampleDuration}) {
    put32(tkhd, w);
  }
  zeros(tkhd, 16);
  for (const uint32_t w : {0x00010000U, 0U, 0U, 0U, 0x00010000U, 0U, 0U, 0U, 0x40000000U, 1920U << 16U, 1080U << 16U}) {
    put32(tkhd, w);
  }
  Bytes mdhd;
  for (const uint32_t w : {0U, 0U, 0U, kTimescale, kFrames * kSampleDuration}) {
    put32(mdhd, w);
  }
  put16(mdhd, 0x55C4);
  put16(mdhd, 0);
  Bytes hdlr;
  put32(hdlr, 0);
  put32(hdlr, 0);
  put(hdlr, "vide");
  zeros(hdlr, 13);

  const Bytes sps = sps_nal();
  const Bytes pps = pps_nal();
  Bytes avcc{1, 66, 0, 40, 0xFF, 0xE1};
  put16(avcc, static_cast<uint32_t>(sps.size()));
  avcc.insert(avcc.end(), sps.begin(), sps.end());
  avcc.push_back(1);
  put16(avcc, static_cast<uint32_t>(pps.size()));
  avcc.insert(avcc.end(), pps.begin(), pps.end());
  Bytes avc1;
  zeros(avc1, 6);
  put16(avc1, 1);
  zeros(avc1, 16);
  put32(avc1, (1920U << 16U) | 1080U);
  for (const uint32_t w : {0x00480000U, 0x00480000U, 0U}) {
    put32(avc1, w);
  }
  put16(avc1, 1);
  zeros(avc1, 32);
  put16(avc1, 0x0018);
  put16(avc1, 0xFFFF);
  avc1 = cat({avc1, box("avcC", avcc)});
  Bytes stsd;
  put32(stsd, 0);
  put32(stsd, 1);
  stsd = cat({stsd, box("avc1", avc1)});

  Bytes vmhd;
  put32(vmhd, 1);
  zeros(vmhd, 8);
  Bytes url;
  put32(url, 1);
  Bytes dref;
  put32(dref, 0);
  put32(dref, 1);
  dref = cat({dref, box("url ", url)});
  Bytes stsz;  // constant sample_size
  put32(stsz, 0);
  put32(stsz, kSampleBytes);
  put32(stsz, kFrames);
  Bytes stss;  // sync samples: the IDR of every GOP (1-based)
  put32(stss, 0);
  put32(stss, (kFrames + kGop - 1) / kGop);
  for (uint32_t f = 0; f < kFrames; f += kGop) {
    put32(stss, f + 1);
  }
  const Bytes stbl =
      box("stbl", cat({box("stsd", stsd), table("stts", {1, kFrames, kSampleDuration}), box("stss", stss),
                       table("stsc", {1, 1, kFrames, 1}), box("stsz", stsz), table("stco", {1, mdat_offset})}));
  const Bytes minf = box("minf", cat({box("vmhd", vmhd), box("dinf", box("dref", dref)), stbl}));
  const Bytes mdia = box("mdia", cat({box("mdhd", mdhd), box("hdlr", hdlr), minf}));
  return box("moov", box("trak", cat({box("tkhd", tkhd), mdia})));
}

// A stand-in MP4 in the temp directory; returns its path, or an empty string when it cannot be created.
std::string stand_in_file() {
  const Bytes ftyp = box("ftyp", Bytes{'i', 's', 'o', 'm', 0, 0, 2, 0, 'i', 's', 'o', 'm', 'a', 'v', 'c', '1'});
  const size_t moov_size = moov(0).size();  // the box size does not depend on the offset value
  const auto mdat_offset = static_cast<uint32_t>(ftyp.size() + moov_size + 8);
  Bytes mdat_header;
  put32(mdat_header, static_cast<uint32_t>(8 + uint64_t{kFrames} * kSampleBytes));
  put(mdat_header, "mdat");
  const fs::path path = fs::temp_directory_path() / ("ovt_bench_index_h264_1h_" + std::to_string(::getpid()) + ".mp4");
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  const auto write = [&out](const Bytes& b) {
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
  };
  write(ftyp);
  write(moov(mdat_offset));
  write(mdat_header);
  for (uint32_t f = 0; f < kFrames; ++f) {
    write(sample(f));
  }
  out.close();
  return out.fail() ? std::string{} : path.string();
}

// ---- the benchmark -------------------------------------------------------------------------------------------------

// Times ovt_stream_build_index() on track 0 of `path`; opening the file, container and stream is outside the timing.
// `expected_frames` > 0 is checked against the index (the stand-in).
void run(benchmark::State& state, const std::string& path, uint32_t expected_frames, bool caller_copy = true) {
  size_t frames = 0;
  for (auto _ : state) {  // NOLINT(clang-analyzer-deadcode.DeadStores): the idiom of Google Benchmark
    state.PauseTiming();
    ovt_File* file = nullptr;
    ovt_Container* container = nullptr;
    ovt_Stream* stream = nullptr;
    if (ovt_file_open(path.c_str(), &file) != OVT_OK || ovt_container_open(file, &container) != OVT_OK ||
        ovt_stream_open(container, 0, &stream) != OVT_OK) {
      ovt_container_close(container);
      ovt_file_close(file);
      state.SkipWithError("cannot open the input as a stream");
      return;
    }
    state.ResumeTiming();
    ovt_Buffer index{nullptr, 0};
    // caller_copy == false is what `ovt index` does (#2072): the index is read from the stream's own buffer.
    const ovt_status status = ovt_stream_build_index(stream, nullptr, caller_copy ? &index : nullptr);
    state.PauseTiming();
    const ovt_Buffer kept = caller_copy ? index : ovt_stream_index(stream);
    if (status != OVT_OK || kept.data == nullptr) {
      state.SkipWithError("ovt_stream_build_index failed");
      ovt_stream_close(stream);
      ovt_container_close(container);
      ovt_file_close(file);
      return;
    }
    frames = flatbuffers::GetRoot<ovt::fb::StreamIndex>(kept.data)->frames()->size();
    const std::unique_ptr<const uint8_t[]> owner(
        index.data);  // NOLINT(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays): new[]
                      // (core/src/api/buffer.cpp); null without a caller copy
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(file);
    state.ResumeTiming();
  }
  if (expected_frames != 0 && frames != expected_frames) {
    state.SkipWithError("the index of the stand-in has an unexpected frame count");
    return;
  }
  state.counters["frames"] = static_cast<double>(frames);
  state.counters["frames_per_s"] =
      benchmark::Counter(static_cast<double>(frames), benchmark::Counter::kIsIterationInvariantRate);
}

// Corpus file only: nothing to fall back to.
void run_corpus(benchmark::State& state, std::string_view id) {
  const auto path = ovt::perf::mp4::corpus_path(id);
  if (!path) {
    const std::string why = "corpus entry " + std::string(id) + " not fetched (no stand-in for this codec)";
    if (ovt::perf::mp4::require_corpora()) {
      state.SkipWithError(why.c_str());
    } else {
      state.SkipWithMessage(why.c_str());
    }
    return;
  }
  state.counters["corpus"] = 1.0;
  run(state, *path, 0);
}

void bench_index_h264_1h_1080p(benchmark::State& state) {
  static const ovt::perf::mp4::Input input = ovt::perf::mp4::make_input("syn_h264_1h_1080p", stand_in_file);
  if (!input.error.empty()) {
    state.SkipWithError(input.error.c_str());
    return;
  }
  state.counters["corpus"] = input.corpus ? 1.0 : 0.0;  // 0: a stand-in, not the budget input
  run(state, input.path, input.corpus ? 0 : kFrames);
}

// The same build without the caller's copy of the index (#2072): what `ovt index` does. No budget key yet: moving the
// 350 MB budget of bench_index_h264_1h_1080p onto this series needs the owner's OK.
void bench_index_h264_1h_1080p_nocopy(benchmark::State& state) {
  static const ovt::perf::mp4::Input input = ovt::perf::mp4::make_input("syn_h264_1h_1080p", stand_in_file);
  if (!input.error.empty()) {
    state.SkipWithError(input.error.c_str());
    return;
  }
  state.counters["corpus"] = input.corpus ? 1.0 : 0.0;
  run(state, input.path, input.corpus ? 0 : kFrames, false);
}

void bench_index_h265_10min_1080p(benchmark::State& state) {
  run_corpus(state, "syn_h265_10min_1080p");
}

void bench_index_av1_10min_1080p(benchmark::State& state) {
  run_corpus(state, "syn_av1_10min_1080p");
}

}  // namespace

OVT_BENCHMARK(bench_index_h264_1h_1080p);
OVT_BENCHMARK(bench_index_h264_1h_1080p_nocopy);
OVT_BENCHMARK(bench_index_h265_10min_1080p);
OVT_BENCHMARK(bench_index_av1_10min_1080p);

BENCHMARK_MAIN();

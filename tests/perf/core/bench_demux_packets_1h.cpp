// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// bench_demux_packets_1h: packets per second delivered by ovt::demux::Demuxer (libavformat `av_read_frame` over the
// custom AVIOContext, §8.7.2, WI-1.230) over every packet of a one-hour MP4 in file order, no decode (chapter 14
// §14.9.3, WI-1.239). The open is not timed. The input is the corpus file `syn_h264_1h_1080p.mp4` (recipe 27) when it
// is in $OVT_CORPORA_DIR; otherwise a sparse stand-in of the same shape: a `moov`-first MP4 with one `avc1` track of
// 108 000 samples (1 000 bytes each, one chunk) and a never-written `mdat`. The stand-in checks the harness and the
// packet count; the budget is judged on the corpus file only (its packets are real access units).

#include <benchmark/benchmark.h>

#include <unistd.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

extern "C" {
#include <libavutil/log.h>
}

#include "demux/demuxer.h"
#include "mp4_stand_in.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt_perf.hpp"

namespace {

namespace fs = std::filesystem;
using ovt::perf::mp4::box;
using ovt::perf::mp4::Bytes;
using ovt::perf::mp4::cat;
using ovt::perf::mp4::put;
using ovt::perf::mp4::put32;
using ovt::perf::mp4::table;

constexpr uint32_t kFrames = 108000;  // recipe 27: one hour at 30 fps
constexpr uint32_t kSampleBytes = 1000;
constexpr uint32_t kTimescale = 30000;
constexpr uint32_t kSampleDuration = 1000;

void zeros(Bytes& b, size_t n) {
  b.insert(b.end(), n, 0);
}
void put16(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v >> 8U));
  b.push_back(static_cast<uint8_t>(v));
}

// moov with one avc1 track; `mdat_offset` is the file offset of the first sample.
Bytes moov(uint32_t mdat_offset) {
  Bytes tkhd;
  for (const uint32_t w : {3U, 0U, 0U, 1U, 0U, kFrames * kSampleDuration}) {
    put32(tkhd, w);
  }
  zeros(tkhd, 16);
  for (const uint32_t w : {0x00010000U, 0U, 0U, 0U, 0x00010000U, 0U, 0U, 0U, 0x40000000U, 64U << 16U, 64U << 16U}) {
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

  Bytes avcc;  // version 1, profile 66, level 30, 4-byte lengths, one pseudo SPS and PPS
  put(avcc, std::string_view("\x01\x42\x00\x1e\xff\xe1\x00\x04\x67\x42\x00\x1e\x01\x00\x02\x68\xce", 17));
  Bytes avc1;
  zeros(avc1, 6);
  put16(avc1, 1);
  zeros(avc1, 16);
  put32(avc1, 0x00400040);  // 64 x 64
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
  const Bytes stbl =
      box("stbl", cat({box("stsd", stsd), table("stts", {1, kFrames, kSampleDuration}),
                       table("stsc", {1, 1, kFrames, 1}), box("stsz", stsz), table("stco", {1, mdat_offset})}));
  const Bytes minf = box("minf", cat({box("vmhd", vmhd), box("dinf", box("dref", dref)), stbl}));
  const Bytes mdia = box("mdia", cat({box("mdhd", mdhd), box("hdlr", hdlr), minf}));
  return box("moov", box("trak", cat({box("tkhd", tkhd), mdia})));
}

// A sparse stand-in file; returns its path, or an empty string when it cannot be created.
std::string synthetic_file() {
  const Bytes ftyp = box("ftyp", Bytes{'i', 's', 'o', 'm', 0, 0, 2, 0, 'i', 's', 'o', 'm', 'a', 'v', 'c', '1'});
  const size_t moov_size = moov(0).size();  // the box size does not depend on the offset value
  const auto mdat_offset = static_cast<uint32_t>(ftyp.size() + moov_size + 8);
  const Bytes head = cat({ftyp, moov(mdat_offset)});
  const uint64_t mdat_payload = uint64_t{kFrames} * kSampleBytes;
  const fs::path path =
      fs::temp_directory_path() / ("ovt_bench_demux_packets_1h_" + std::to_string(::getpid()) + ".mp4");
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
    Bytes mdat_header;
    put32(mdat_header, static_cast<uint32_t>(8 + mdat_payload));
    put(mdat_header, "mdat");
    out.write(reinterpret_cast<const char*>(mdat_header.data()), static_cast<std::streamsize>(mdat_header.size()));
    if (!out) {
      return {};
    }
  }
  std::error_code ec;
  fs::resize_file(path, head.size() + 8 + mdat_payload, ec);
  return ec ? std::string{} : path.string();
}

void bench_demux_packets_1h(benchmark::State& state) {
  static const ovt::perf::mp4::Input input = ovt::perf::mp4::make_input("syn_h264_1h_1080p", synthetic_file);
  if (!input.error.empty()) {
    state.SkipWithError(input.error.c_str());
    return;
  }
  const std::string& path = input.path;
  state.counters["corpus"] = input.corpus ? 1.0 : 0.0;  // 0: a stand-in, not the budget input
  const std::shared_ptr<ovt::io::RandomAccessFile> file = ovt::io::RandomAccessFile::open(path);
  if (!file) {
    state.SkipWithError("cannot open the input file");
    return;
  }
  av_log_set_level(AV_LOG_QUIET);  // the stand-in's zero-filled samples make the stream probe log decode errors
  uint64_t packets = 0;
  for (auto _ : state) {  // NOLINT(clang-analyzer-deadcode.DeadStores): the idiom of Google Benchmark
    state.PauseTiming();  // a fresh demuxer each time: open and stream probing are not what is measured
    auto opened = ovt::demux::Demuxer::open(file, "");
    if (!opened.has_value()) {
      state.SkipWithError("Demuxer::open failed");
      break;
    }
    std::unique_ptr<ovt::demux::Demuxer> demuxer = std::move(opened).value();
    state.ResumeTiming();
    uint64_t count = 0;
    for (;;) {
      auto packet = demuxer->read_packet();
      if (!packet.has_value()) {
        state.SkipWithError("read_packet failed");
        return;
      }
      if (!packet.value()) {
        break;
      }
      benchmark::DoNotOptimize(packet.value()->data.data());
      ++count;
    }
    packets = count;
    state.PauseTiming();  // closing the demuxer is not what is measured
    demuxer.reset();
    state.ResumeTiming();
  }
  state.counters["packets"] = static_cast<double>(packets);
  state.counters["packets_per_s"] =
      benchmark::Counter(static_cast<double>(packets), benchmark::Counter::kIsIterationInvariantRate);
}

}  // namespace

OVT_BENCHMARK(bench_demux_packets_1h);

BENCHMARK_MAIN();

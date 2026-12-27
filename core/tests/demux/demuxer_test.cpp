// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of ovt::demux::Demuxer (chapter 08 §8.7, WI-1.230). The fast cases build their inputs in memory
// (Y4M, IVF and a minimal ISOBMFF file with known sample offsets), so they need neither corpora nor FFmpeg
// tools. The ffprobe parity cases (acceptance test 1) run when ffprobe is on PATH: over the synthetic files
// always, over the corpus files that are present in the corpus cache otherwise skipped.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include <libavutil/opt.h>
}

#include "demux/demuxer.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "mp4_fixture.h"
#include "ovt/container.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "test_support/corpus.h"

namespace {

using ovt::demux::Demuxer;
using ovt::demux::Packet;
using ovt::demux::StreamInfo;
using Bytes = std::vector<uint8_t>;

// ---- builders ----------------------------------------------------------------------------------------------------

using ovt::test::demux_fixture::make_mp4;
using ovt::test::demux_fixture::Mp4;
using ovt::test::demux_fixture::put;
using ovt::test::demux_fixture::put32le;

// A 16x16 4:2:0 8-bit Y4M at `fps` frames per second (1/1 time base for fps == 1). Every frame is a key frame.
struct Y4m {
  Bytes bytes;
  std::vector<uint64_t> frame_offsets;  // offset of each "FRAME" marker
};
Y4m make_y4m(int frames, int fps = 1) {
  Y4m y;
  put(y.bytes, "YUV4MPEG2 W16 H16 F" + std::to_string(fps) + ":1 Ip A1:1 C420jpeg\n");
  for (int i = 0; i < frames; ++i) {
    y.frame_offsets.push_back(y.bytes.size());
    put(y.bytes, "FRAME\n");
    y.bytes.insert(y.bytes.end(), size_t{16 * 16 * 3 / 2}, static_cast<uint8_t>(i));
  }
  return y;
}

// An IVF file with fourcc VP80 and `frames` frames of arbitrary payload (libavformat does not decode to demux).
struct Ivf {
  Bytes bytes;
  std::vector<uint64_t> header_offsets;  // offset of each 12-byte frame header
  std::vector<uint32_t> sizes;
};
Ivf make_ivf(int frames) {
  Ivf v;
  // "DKIF", version 0, header size 32, "VP80", 16x16, rate 30, scale 1 (little-endian).
  put(v.bytes, std::string_view("DKIF\0\0\x20\0VP80\x10\0\x10\0\x1e\0\0\0\x01\0\0\0", 24));
  put32le(v.bytes, static_cast<uint32_t>(frames));
  put32le(v.bytes, 0);
  for (int i = 0; i < frames; ++i) {
    const auto size = static_cast<uint32_t>(10 + i);
    v.header_offsets.push_back(v.bytes.size());
    v.sizes.push_back(size);
    put32le(v.bytes, size);
    put32le(v.bytes, static_cast<uint32_t>(i));  // pts low
    put32le(v.bytes, 0);                         // pts high
    v.bytes.insert(v.bytes.end(), size, static_cast<uint8_t>(0xA0 + i));
  }
  return v;
}

// ---- helpers -----------------------------------------------------------------------------------------------------

std::shared_ptr<ovt::io::RandomAccessFile> memory(const Bytes& b, const std::string& name = "memory") {
  return std::make_shared<ovt::io::MemoryFile>(b, name);
}

std::unique_ptr<Demuxer> open_ok(std::shared_ptr<ovt::io::RandomAccessFile> f, std::string_view hint) {
  auto r = Demuxer::open(std::move(f), hint);
  INFO("open: " << r.message());
  REQUIRE(r.has_value());
  return std::move(r).value();
}

struct Read {
  int avstream_index;
  int64_t pts;
  int64_t file_pos;
  bool keyframe;
  Bytes data;
  int64_t dts = AV_NOPTS_VALUE;
};

std::vector<Read> read_all(Demuxer& d) {
  std::vector<Read> out;
  for (;;) {
    auto r = d.read_packet();
    INFO("read_packet: " << r.message());
    REQUIRE(r.has_value());
    if (!r.value()) {
      return out;
    }
    const Packet& p = *r.value();
    out.push_back({p.avstream_index, p.pts, p.file_pos, p.keyframe, Bytes(p.data.begin(), p.data.end())});
  }
}

// A scratch file that is removed at scope exit.
struct TempFile {
  std::filesystem::path path;
  TempFile(const Bytes& b, std::string_view ext) {
    static int counter = 0;
    path = std::filesystem::temp_directory_path() /
           ("ovt_demux_test_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + std::string(ext));
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));  // NOLINT
  }
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  TempFile(TempFile&&) = delete;
  TempFile& operator=(TempFile&&) = delete;
};

// One ffprobe packet line: stream index and pos (-1 for N/A).
struct ProbePacket {
  int stream_index;
  int64_t pos;
};

// The standard output of a shell command ("" when it cannot run).
std::string run(const std::string& cmd) {
  // NOLINTNEXTLINE(cert-env33-c): test-only; fixed commands, paths come from the test
  std::unique_ptr<FILE, int (*)(FILE*)> pipe(popen(cmd.c_str(), "r"), pclose);
  std::string out;
  std::array<char, 4096> chunk{};
  while (pipe && fgets(chunk.data(), static_cast<int>(chunk.size()), pipe.get()) != nullptr) {
    out += chunk.data();
  }
  return out;
}

// Runs ffprobe with the demuxer options the Demuxer passes for `hint` (§8.7.2 rule 4), so both sides demux the
// same way. std::nullopt when ffprobe is missing or rejects the file.
std::string probe_options(std::string_view hint) {
  return hint == "isobmff" ? "-advanced_editlist 0 -export_all 1 " : hint == "mpegts" ? "-fflags +genpts " : "";
}

std::optional<std::vector<ProbePacket>> ffprobe_packets(const std::filesystem::path& path, std::string_view hint) {
  std::istringstream lines(run("ffprobe -v error " + probe_options(hint) +
                               "-show_entries packet=stream_index,pos -of csv=p=0 '" + path.string() +
                               "' 2>/dev/null; echo \"rc=$?\""));
  std::vector<ProbePacket> packets;
  std::string line;
  bool ok = false;
  while (std::getline(lines, line)) {
    const size_t comma = line.find(',');
    if (line.starts_with("rc=") || comma == std::string::npos) {
      ok = ok || line == "rc=0";
      continue;
    }
    // "<stream_index>,<pos>", sometimes followed by ",<side data>"; pos is "N/A" when unknown.
    std::string pos = line.substr(comma + 1);
    pos = pos.substr(0, pos.find(','));
    const bool numeric = !pos.empty() && pos.find_first_not_of("0123456789") == std::string::npos;
    packets.push_back({std::stoi(line.substr(0, comma)), numeric ? std::stoll(pos) : -1});
  }
  return ok ? std::optional(packets) : std::nullopt;
}

bool have_ffprobe() {
  return run("ffprobe -version 2>/dev/null").starts_with("ffprobe version");
}

// The libavformat version of a `-version` banner ("libavformat    61.  7.100 / 61.  7.100" → "61.7.100"), or "?".
std::string banner_libavformat(std::string banner) {
  std::erase(banner, ' ');
  const size_t at = banner.find("libavformat");
  if (at == std::string::npos) {
    return "?";
  }
  const size_t from = at + std::string_view("libavformat").size();
  return banner.substr(from, banner.find('/', from) - from);
}

// The libavformat the Demuxer links, as "61.7.100".
std::string our_libavformat() {
  const unsigned v = avformat_version();
  return std::to_string(v >> 16U) + "." + std::to_string((v >> 8U) & 0xFFU) + "." + std::to_string(v & 0xFFU);
}

// The libavformat ffprobe runs.
std::string ffprobe_libavformat() {
  return banner_libavformat(run("ffprobe -version 2>/dev/null"));
}

// Our side of acceptance test 1 for one file: every packet read, and why the file was rejected ("" when it was not).
// Never aborts the test, so the corpus loop goes on to the next entry.
struct Demuxed {
  std::vector<StreamInfo> streams;
  std::vector<Read> packets;
  std::string error;
  bool read_error = false;     // the error came from read_packet (after a successful open)
  ovt_status status = OVT_OK;  // its class
};

// A manifest `expected.demux` (#558): the pinned libavformat stops this file after `packets` packets with `error`.
struct ExpectedDemux {
  size_t packets;
  ovt_status error;
  std::string error_name;  // as the manifest spells it
};

std::optional<ExpectedDemux> expected_demux(const nlohmann::json& entry) {
  const auto expected = entry.value("expected", nlohmann::json::object());
  if (!expected.contains("demux")) {
    return std::nullopt;
  }
  const auto& d = expected.at("demux");
  const std::string error = d.at("error");
  const ovt_status status = error == "corrupt" ? OVT_E_CORRUPT : error == "io" ? OVT_E_IO : OVT_E_UNSUPPORTED;
  return ExpectedDemux{d.at("packets").get<size_t>(), status, error};
}

// A manifest `expected.demux_unprobed` (#1750): ffprobe fails on this file outside libavformat (a decoder it cannot
// open, a pixel format it refuses) while the pinned libavformat reads it to the end.
// SPEC-ASSUMPTION(#1750): WI-1.230 acceptance test 1 then compares the packets with the file's own sample tables.
struct ExpectedUnprobed {
  std::string reason;                      // in ffprobe's stderr
  size_t streams = 0;                      // the Demuxer's stream count
  std::vector<size_t> packets_per_stream;  // by avstream_index
};

std::optional<ExpectedUnprobed> expected_unprobed(const nlohmann::json& entry) {
  const auto expected = entry.value("expected", nlohmann::json::object());
  if (!expected.contains("demux_unprobed")) {
    return std::nullopt;
  }
  REQUIRE_FALSE(expected.contains("demux"));  // one shape or the other, never both (#1750)
  const auto& u = expected.at("demux_unprobed");
  return ExpectedUnprobed{u.at("reason").get<std::string>(), u.at("streams").get<size_t>(),
                          u.at("packets_per_stream").get<std::vector<size_t>>()};
}

// Role A's view of one ISOBMFF track for check_unprobed(): its SampleTable and the decode-time shift libavformat
// applies from its edit list with advanced_editlist off.
struct RoleATrack {
  std::unique_ptr<ovt::fb::SampleTableT> table;
  int64_t time_offset = 0;  // track timescale; the Demuxer's dts is table->dts[i] - time_offset
};

// mov.c mov_build_index() with advanced_editlist off: only the first edit of the list (after one leading empty edit)
// counts, and the dts start at -(media_time - empty duration), the empty duration rescaled from the movie timescale.
// From the file's own elst (Role A's EditList and TrackInfo), so the comparison stays an oracle independent of
// libavformat's tables.
int64_t edit_time_offset(const ovt::fb::EditListT& edits, const ovt::fb::TrackInfoT& track) {
  if (edits.segments.empty()) {
    return 0;
  }
  size_t first = 0;
  int64_t empty = 0;
  if (edits.segments[0]->media_time == -1) {
    empty = static_cast<int64_t>(edits.segments[0]->segment_duration);
    first = 1;
  }
  const int64_t start =
      first < edits.segments.size() && edits.segments[first]->media_time >= 0 ? edits.segments[first]->media_time : 0;
  if ((empty == 0 && start == 0) || track.movie_timescale == 0) {
    return 0;
  }
  return start - av_rescale(empty, track.timescale, track.movie_timescale);
}

// Role A of every track of an ISOBMFF file, by track_ID, through the C API.
std::map<int64_t, RoleATrack> role_a_tracks(const std::filesystem::path& path) {
  ovt_File handle{ovt::io::RandomAccessFile::open(path.string())};
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(&handle, &c) == OVT_OK);
  std::map<int64_t, RoleATrack> out;
  const int n = ovt_container_track_count(c);
  for (int i = 0; i < n; ++i) {
    // NOLINTBEGIN(cppcoreguidelines-owning-memory): ovt_buffer_free() is in the shared library; rule 3a buffers are
    // new[]
    ovt_Buffer ti{};
    REQUIRE(ovt_container_track_info(c, i, &ti) == OVT_OK);
    const auto track =
        std::unique_ptr<ovt::fb::TrackInfoT>(flatbuffers::GetRoot<ovt::fb::TrackInfo>(ti.data)->UnPack());
    delete[] ti.data;
    ovt_Buffer st{};
    REQUIRE(ovt_container_sample_table(c, i, 0, 0, &st) == OVT_OK);
    RoleATrack t;
    t.table.reset(flatbuffers::GetRoot<ovt::fb::SampleTable>(st.data)->UnPack());
    delete[] st.data;
    ovt_Buffer el{};
    REQUIRE(ovt_container_edit_list(c, i, nullptr, &el) == OVT_OK);
    const auto edits = std::unique_ptr<ovt::fb::EditListT>(flatbuffers::GetRoot<ovt::fb::EditList>(el.data)->UnPack());
    delete[] el.data;
    // NOLINTEND(cppcoreguidelines-owning-memory)
    t.time_offset = edit_time_offset(*edits, *track);
    out.emplace(static_cast<int64_t>(track->track_id), std::move(t));
  }
  ovt_container_close(c);
  return out;
}

Demuxed demux_all(const std::filesystem::path& path, std::string_view hint) {
  Demuxed out;
  std::shared_ptr<ovt::io::RandomAccessFile> file;
  try {
    file = ovt::io::RandomAccessFile::open(path.string());
  } catch (const std::exception& e) {
    out.error = std::string("RandomAccessFile::open: ") + e.what();
    return out;
  }
  auto d = Demuxer::open(std::move(file), hint);
  if (!d.has_value()) {
    out.error = "Demuxer::open: " + std::string(d.message());
    return out;
  }
  out.streams = d.value()->streams();
  for (;;) {
    auto r = d.value()->read_packet();
    if (!r.has_value()) {
      out.error = "read_packet after " + std::to_string(out.packets.size()) + " packets: " + std::string(r.message());
      out.read_error = true;
      out.status = r.status();
      return out;
    }
    if (!r.value()) {
      return out;
    }
    const Packet& p = *r.value();
    out.packets.push_back(
        {p.avstream_index, p.pts, p.file_pos, p.keyframe, Bytes(p.data.begin(), p.data.end()), p.dts});
  }
}

// For an entry with `expected.demux` (#558): the Demuxer must open the file, deliver exactly the expected number of
// packets and then fail with the expected error class. True when it does; the packets are then compared with
// ffprobe's, which stops at the same read error.
bool check_expected_stop(const Demuxed& got, const ExpectedDemux& expect) {
  INFO("expected.demux: " << expect.packets << " packets, then " << expect.error_name << "; got " << got.packets.size()
                          << " packets, error '" << got.error << "'");
  const bool ok = got.read_error && got.status == expect.error && got.packets.size() == expect.packets;
  CHECK(ok);  // when libavformat reads further (or fails earlier), update the manifest entry
  return ok;
}

// For an entry with `expected.demux_unprobed` (#1750), both sides: ffprobe still fails with the recorded reason, and
// the Demuxer reads the file to the end with the recorded shape, every packet at the file_pos and dts of its sample in
// the track's own sample table (stsz/stz2, stco/co64 + stsc, stts), the dts shifted by the track's first edit as
// libavformat does with advanced_editlist off (edit_time_offset()).
bool check_unprobed(const std::filesystem::path& path, std::string_view hint, const Demuxed& got,
                    const ExpectedUnprobed& expect) {
  // -v warning: ffprobe reports a decoder it cannot open ("Could not open codec for input stream N") at that level.
  const std::string probe_err =
      run("ffprobe -v warning " + probe_options(hint) + "-show_entries packet=stream_index,pos -of csv=p=0 '" +
          path.string() + "' 2>&1 >/dev/null; echo \"rc=$?\"");
  INFO("ffprobe: " << probe_err);
  bool ok = probe_err.find("rc=0") == std::string::npos && probe_err.find(expect.reason) != std::string::npos;
  CHECK(ok);  // a later FFmpeg that opens the file: the entry goes back to plain parity
  INFO("the Demuxer: " << got.packets.size() << " packets, error '" << got.error << "'");
  CHECK(got.error.empty());
  CHECK(got.streams.size() == expect.streams);
  std::vector<size_t> counts(got.streams.size(), 0);
  for (const Read& p : got.packets) {
    REQUIRE(p.avstream_index >= 0);
    REQUIRE(static_cast<size_t>(p.avstream_index) < counts.size());
    ++counts[static_cast<size_t>(p.avstream_index)];
  }
  CHECK(counts == expect.packets_per_stream);
  ok = ok && got.error.empty() && got.streams.size() == expect.streams && counts == expect.packets_per_stream;
  const auto tracks = role_a_tracks(path);
  for (const StreamInfo& s : got.streams) {
    const auto t = tracks.find(s.container_track_id);
    REQUIRE(t != tracks.end());
    const ovt::fb::SampleTableT& table = *t->second.table;
    const int64_t shift = t->second.time_offset;
    INFO("stream " << s.avstream_index << ", track_ID " << s.container_track_id << ", edit shift " << shift);
    CHECK(s.time_base.num == 1);
    CHECK(s.time_base.den == static_cast<int>(table.timescale));
    CHECK(counts[static_cast<size_t>(s.avstream_index)] == table.offset.size());
    size_t i = 0;
    for (const Read& p : got.packets) {
      if (p.avstream_index != s.avstream_index || i >= table.offset.size()) {
        continue;
      }
      INFO("sample " << i);
      const bool same = p.file_pos == static_cast<int64_t>(table.offset[i]) && p.dts == table.dts[i] - shift;
      CHECK(p.file_pos == static_cast<int64_t>(table.offset[i]));
      CHECK(p.dts == table.dts[i] - shift);
      ok = ok && same;
      ++i;
    }
  }
  return ok;
}

// Acceptance test 1 for one file: packet counts per stream equal ffprobe's, and so does every file_pos.
// `tolerant`: MPEG-TS / Annex B, where ±1 packet is accepted and positions are compared only on equal counts
// (§8.7.1 "Oracle parity"). The open outcome is part of the parity: a file ffprobe reads must open and read to the
// end here, and a file ffprobe rejects must be rejected here too when both run the same libavformat (a different
// libavformat may parse boxes the other one does not know, e.g. FFmpeg ≥ 5.1 rejects a 'kind' box that has no
// value string, which 4.4 skips). Uses CHECK only; returns false when any check failed.
bool check_parity(const std::filesystem::path& path, std::string_view hint, bool tolerant,
                  const std::optional<ExpectedDemux>& expect = std::nullopt,
                  const std::optional<ExpectedUnprobed>& unprobed = std::nullopt) {
  static const std::string ours = our_libavformat();
  static const std::string theirs = ffprobe_libavformat();
  const bool same_lavf = ours == theirs;
  INFO("libavformat: ours " << ours << ", ffprobe's " << theirs);
  const auto probe = ffprobe_packets(path, hint);
  const auto got = demux_all(path, hint);
  if (!probe) {
    if (!same_lavf) {
      WARN("ffprobe rejected " << path << "; not compared (ffprobe runs another libavformat)");
      return true;
    }
    if (unprobed) {
      return check_unprobed(path, hint, got, *unprobed);
    }
    INFO("ffprobe rejected " << path << "; the Demuxer read " << got.packets.size() << " packets");
    CHECK_FALSE(got.error.empty());
    return !got.error.empty();
  }
  if (unprobed && same_lavf) {
    FAIL_CHECK("ffprobe now reads " << path << ": give the entry plain parity instead of expected.demux_unprobed");
    return false;
  }
  if (expect && !check_expected_stop(got, *expect)) {
    return false;
  }
  if (!got.error.empty() && !expect) {
    FAIL_CHECK("ffprobe read " << probe->size() << " packets from " << path
                               << " but the Demuxer failed: " << got.error);
    return false;
  }
  const auto& packets = got.packets;
  const auto diff = static_cast<int64_t>(packets.size()) - static_cast<int64_t>(probe->size());
  bool ok = tolerant ? (diff >= -1 && diff <= 1) : diff == 0;
  INFO("packets: Demuxer " << packets.size() << ", ffprobe " << probe->size());
  CHECK(ok);
  // Positions only on equal counts (otherwise every packet after the first difference would fail). Annex B
  // positions come from the codec parser, whose start-code accounting changed between FFmpeg releases (one byte off
  // on some HEVC streams), so they are compared only against the same libavformat.
  if (diff == 0 && (!tolerant || same_lavf)) {
    for (size_t i = 0; i < packets.size(); ++i) {
      INFO("packet " << i);
      const bool same = packets[i].avstream_index == (*probe)[i].stream_index && packets[i].file_pos == (*probe)[i].pos;
      CHECK(packets[i].avstream_index == (*probe)[i].stream_index);
      CHECK(packets[i].file_pos == (*probe)[i].pos);
      ok = ok && same;
    }
  }
  return ok;
}

// The Demuxer hint for a corpus entry's single container, or std::nullopt when the parity set leaves it out.
std::optional<std::string> parity_hint(const std::string& container) {
  if (container == "isobmff" || container == "mp4") {
    return "isobmff";
  }
  if (container == "ivf" || container == "y4m" || container == "annexb" || container == "mpegts") {
    return container;
  }
  if (container == "obu") {
    return "";  // Section 5 ("obu") or Annex B ("av1"): libavformat probes, as ffprobe does
  }
  return std::nullopt;
}

// "a, b, c".
std::string join(const std::vector<std::string>& items) {
  std::string out;
  for (const auto& item : items) {
    out += (out.empty() ? "" : ", ") + item;
  }
  return out;
}

// A RandomAccessFile whose reads throw IoError past `limit` bytes.
class FailingFile final : public ovt::io::RandomAccessFile {
 public:
  FailingFile(Bytes b, uint64_t limit)
      : RandomAccessFile(ovt::io::FileInfo{b.size(), 0, "failing"}), inner_(b), limit_(limit) {}
  size_t read(uint64_t offset, size_t len, uint8_t* dst) const override {
    if (offset + len > limit_) {
      throw ovt::io::IoError(OVT_E_IO, 5, "injected failure");
    }
    return inner_.read(offset, len, dst);
  }
  [[nodiscard]] Holder view(uint64_t offset, size_t len) const override { return inner_.view(offset, len); }
  void advise(uint64_t /*offset*/, uint64_t /*len*/, Access /*access*/) const noexcept override {}
  [[nodiscard]] bool is_mapped() const noexcept override { return false; }

 private:
  ovt::io::MemoryFile inner_;
  uint64_t limit_;
};

}  // namespace

// ---- mapping tables ------------------------------------------------------------------------------------------------

TEST_CASE("demux: AVCodecID maps to ovt::fb::Codec", "[demux][fast]") {
  using ovt::demux::codec_from_av;
  using ovt::fb::Codec;
  CHECK(codec_from_av(AV_CODEC_ID_H264) == Codec::H264);
  CHECK(codec_from_av(AV_CODEC_ID_HEVC) == Codec::H265);
  CHECK(codec_from_av(AV_CODEC_ID_AV1) == Codec::AV1);
  CHECK(codec_from_av(AV_CODEC_ID_VP9) == Codec::VP9);
  CHECK(codec_from_av(AV_CODEC_ID_VVC) == Codec::H266);
  CHECK(codec_from_av(AV_CODEC_ID_MPEG2VIDEO) == Codec::MPEG2);
  CHECK(codec_from_av(AV_CODEC_ID_VP8) == Codec::Unknown);
  CHECK(codec_from_av(AV_CODEC_ID_AAC) == Codec::Unknown);
}

TEST_CASE("demux: hint_format maps to the libavformat demuxer names", "[demux][fast]") {
  using ovt::demux::libavformat_name;
  CHECK(libavformat_name("isobmff") == "mov,mp4,m4a,3gp,3g2,mj2");
  CHECK(libavformat_name("ivf") == "ivf");
  CHECK(libavformat_name("y4m") == "yuv4mpegpipe");
  CHECK(libavformat_name("obu") == "obu");
  CHECK(libavformat_name("av1") == "av1");
  CHECK(libavformat_name("ebml") == "matroska,webm");
  CHECK(libavformat_name("mpegts") == "mpegts");
  CHECK(libavformat_name("annexb") == "");
  CHECK(libavformat_name("") == "");
  CHECK_FALSE(libavformat_name("raw").has_value());
  CHECK_FALSE(libavformat_name("bogus").has_value());
}

// ---- open / streams / read_packet ----------------------------------------------------------------------------------

TEST_CASE("demux: ISOBMFF packets carry the sample offsets, bytes and sync flags", "[demux][fast]") {
  const Mp4 m = make_mp4();
  for (const std::string_view hint : {"isobmff", ""}) {
    INFO("hint '" << hint << "'");
    auto d = open_ok(memory(m.bytes), hint);
    REQUIRE(d->streams().size() == 1);
    const auto& s = d->streams()[0];
    CHECK(s.avstream_index == 0);
    CHECK(s.container_track_id == static_cast<int>(Mp4::kTrackId));
    CHECK(s.codec == ovt::fb::Codec::H264);
    CHECK(s.media_type == AVMEDIA_TYPE_VIDEO);
    CHECK(s.time_base.num == 1);
    CHECK(s.time_base.den == static_cast<int>(Mp4::kTimescale));
    CHECK(s.nb_frames == static_cast<int64_t>(m.sizes.size()));
    CHECK(s.codec_private_fourcc == "avcC");
    CHECK(s.codec_private == m.avcc);
    CHECK(s.nal_length_size == 4);
    CHECK(s.length_prefixed);

    const auto got = read_all(*d);
    REQUIRE(got.size() == m.sizes.size());
    for (size_t i = 0; i < got.size(); ++i) {
      INFO("sample " << i);
      CHECK(got[i].file_pos == static_cast<int64_t>(m.offsets[i]));
      CHECK(got[i].keyframe == m.sync.contains(i));
      // The container's bytes, unchanged: no bitstream filter (§8.7.3).
      const Bytes expected(m.bytes.begin() + static_cast<std::ptrdiff_t>(m.offsets[i]),
                           m.bytes.begin() + static_cast<std::ptrdiff_t>(m.offsets[i] + m.sizes[i]));
      CHECK(got[i].data == expected);
    }
    CHECK(d->raw() != nullptr);
  }
}

TEST_CASE("demux: IVF packets are the frame payloads, positioned at the frame headers", "[demux][fast]") {
  const Ivf v = make_ivf(8);
  auto d = open_ok(memory(v.bytes), "ivf");
  REQUIRE(d->streams().size() == 1);
  CHECK(d->streams()[0].codec_private_fourcc == "none");
  CHECK(d->streams()[0].container_track_id == -1);
  const auto got = read_all(*d);
  REQUIRE(got.size() == v.sizes.size());
  for (size_t i = 0; i < got.size(); ++i) {
    INFO("frame " << i);
    // libavformat's ivfdec reports pos as the offset of the 12-byte frame header.
    CHECK(got[i].file_pos == static_cast<int64_t>(v.header_offsets[i]));
    CHECK(got[i].pts == static_cast<int64_t>(i));
    CHECK(got[i].data == Bytes(v.sizes[i], static_cast<uint8_t>(0xA0 + i)));
  }
}

TEST_CASE("demux: Y4M frames are key-frame packets", "[demux][fast]") {
  const Y4m y = make_y4m(5);
  auto d = open_ok(memory(y.bytes), "y4m");
  REQUIRE(d->streams().size() == 1);
  CHECK(d->streams()[0].codec == ovt::fb::Codec::Unknown);
  const auto got = read_all(*d);
  REQUIRE(got.size() == 5);
  for (size_t i = 0; i < got.size(); ++i) {
    INFO("frame " << i);
    CHECK(got[i].keyframe);
    CHECK(got[i].data.size() == size_t{16 * 16 * 3 / 2});
    CHECK(got[i].data.front() == static_cast<uint8_t>(i));
  }
}

TEST_CASE("demux: select_streams discards the unselected streams", "[demux][fast]") {
  const Mp4 m = make_mp4();
  auto d = open_ok(memory(m.bytes), "isobmff");
  d->select_streams({});
  CHECK(read_all(*d).empty());

  auto d2 = open_ok(memory(m.bytes), "isobmff");
  const std::array<int, 3> sel{0, 5, -1};  // out-of-range indices are ignored
  d2->select_streams(sel);
  CHECK(read_all(*d2).size() == m.sizes.size());
}

// ---- seek_to_time (acceptance test 2) ------------------------------------------------------------------------------

TEST_CASE("demux: seek_to_time(30 s, backward) lands on a key frame at or before 30 s", "[demux][fast]") {
  const Y4m y = make_y4m(60, 1);  // time base 1/1: pts == seconds
  auto d = open_ok(memory(y.bytes), "y4m");
  REQUIRE(d->streams()[0].time_base.num == 1);
  REQUIRE(d->streams()[0].time_base.den == 1);
  // Read a little first so the seek really moves backwards in the file.
  for (int i = 0; i < 45; ++i) {
    REQUIRE(d->read_packet().has_value());
  }
  const auto st = d->seek_to_time(0, 30, true);
  INFO(st.message());
  REQUIRE(st.has_value());
  auto r = d->read_packet();
  REQUIRE(r.has_value());
  REQUIRE(r.value().has_value());
  CHECK(r.value()->keyframe);
  CHECK(r.value()->pts <= 30);
  // libavformat's yuv4_read_seek steps one frame back for AVSEEK_FLAG_BACKWARD, so 29 is what it returns.
  CHECK(r.value()->pts >= 29);
  CHECK(r.value()->data.front() == static_cast<uint8_t>(r.value()->pts));

  CHECK(d->seek_to_time(3, 0).status() == OVT_E_INVALID_ARG);
  CHECK(d->seek_to_time(-1, 0).status() == OVT_E_INVALID_ARG);
}

TEST_CASE("demux: seek_to_time backward on ISOBMFF returns the preceding sync sample", "[demux][fast]") {
  const Mp4 m = make_mp4();
  auto d = open_ok(memory(m.bytes), "isobmff");
  REQUIRE(d->seek_to_time(0, 8, true).has_value());  // samples 5..9 follow the sync sample 5
  auto r = d->read_packet();
  REQUIRE(r.has_value());
  REQUIRE(r.value().has_value());
  CHECK(r.value()->keyframe);
  CHECK(r.value()->pts == 5);
  CHECK(r.value()->file_pos == static_cast<int64_t>(m.offsets[5]));
}

// ---- errors (acceptance test 3) ------------------------------------------------------------------------------------

TEST_CASE("demux: a 0-byte file is rejected without leaking", "[demux][fast]") {
  // LSan (linux-x64-asan-ubsan) checks the leak half of acceptance test 3.
  for (const std::string_view hint : {"", "isobmff", "ivf", "y4m", "annexb", "mpegts", "obu", "ebml", "h264", "av1"}) {
    INFO("hint '" << hint << "'");
    const auto r = Demuxer::open(memory({}), hint);
    REQUIRE_FALSE(r.has_value());
    CHECK((r.status() == OVT_E_CORRUPT || r.status() == OVT_E_UNSUPPORTED));
  }
}

TEST_CASE("demux: bad arguments and truncated or garbage input fail cleanly", "[demux][fast]") {
  CHECK(Demuxer::open(nullptr, "").status() == OVT_E_INVALID_ARG);
  CHECK(Demuxer::open(memory(make_y4m(1).bytes), "bogus").status() == OVT_E_INVALID_ARG);
  CHECK(Demuxer::open(memory(make_y4m(1).bytes), "raw").status() == OVT_E_UNSUPPORTED);

  Bytes garbage(4096);
  for (size_t i = 0; i < garbage.size(); ++i) {
    garbage[i] = static_cast<uint8_t>((i * 7919U) >> 3U);
  }
  const auto g = Demuxer::open(memory(garbage), "isobmff");
  CHECK_FALSE(g.has_value());

  // An ISOBMFF file cut inside moov.
  Mp4 m = make_mp4();
  m.bytes.resize(m.bytes.size() - 40);
  const auto t = Demuxer::open(memory(m.bytes), "isobmff");
  CHECK_FALSE(t.has_value());
}

TEST_CASE("demux: a probe that picks a demuxer outside §8.7.2 rule 5 is OVT_E_UNSUPPORTED", "[demux][fast]") {
  // A PS3 MSF audio header (codec 0, 1 channel, 48 kHz) and 1 KiB of payload: libavformat's msf probe scores it 66.
  // The fuzz target found msf and vpk hangs and a division by zero behind the "annexb" hint (nightly 2026-11-18..21).
  Bytes msf = {'M', 'S', 'F', 0x30, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0x10, 0, 0, 0, 0xBB, 0x80};
  msf.resize(64, 0);
  for (int i = 0; i < 1024; ++i) {
    msf.push_back(static_cast<uint8_t>(i));
  }
  for (const std::string_view hint : {"", "annexb"}) {
    INFO("hint '" << hint << "'");
    const auto r = Demuxer::open(memory(msf), hint);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.status() == OVT_E_UNSUPPORTED);
  }
}

TEST_CASE("demux: a probed ISOBMFF demuxer gets the §8.7.2 rule 4 options", "[demux][fast]") {
  // With hint "" the demuxer comes from the probe; the options must match what the explicit hint gets.
  const Mp4 m = make_mp4();
  for (const std::string_view hint : {"isobmff", ""}) {
    INFO("hint '" << hint << "'");
    auto d = open_ok(memory(m.bytes), hint);
    int64_t v = -1;
    REQUIRE(av_opt_get_int(d->raw()->priv_data, "advanced_editlist", 0, &v) >= 0);
    CHECK(v == 0);
    REQUIRE(av_opt_get_int(d->raw()->priv_data, "export_all", 0, &v) >= 0);
    CHECK(v == 1);
    CHECK(d->raw()->probesize == int64_t{5} << 20U);
  }
}

TEST_CASE("demux: a failing RandomAccessFile maps to OVT_E_IO", "[demux][fast]") {
  // 4000 frames of 390 bytes: larger than the 256 KiB AVIO buffer, so a late failure happens after open.
  const Y4m y = make_y4m(4000);
  // Fails while libavformat reads the header.
  const auto r = Demuxer::open(std::make_shared<FailingFile>(y.bytes, 4), "y4m");
  CHECK(r.status() == OVT_E_IO);
  // Fails while packets are read.
  auto d = open_ok(std::make_shared<FailingFile>(y.bytes, y.frame_offsets[3000]), "y4m");
  ovt_status last = OVT_OK;
  for (int i = 0; i < 4001 && last == OVT_OK; ++i) {
    auto p = d->read_packet();
    last = p.status();
    REQUIRE((last != OVT_OK || p.value().has_value()));
  }
  CHECK(last == OVT_E_IO);
}

// ---- Android-style pread wrapper (step 5)
// ----------------------------------------------------------------------------

TEST_CASE("demux: the pread backend and an adopted descriptor demux identically", "[demux][fast]") {
  const Mp4 m = make_mp4();
  const TempFile tmp(m.bytes, ".mp4");
  const auto expected = [&] {
    auto d = open_ok(memory(m.bytes), "isobmff");
    return read_all(*d);
  }();

  std::shared_ptr<ovt::io::RandomAccessFile> by_path =
      ovt::io::RandomAccessFile::open(tmp.path.string(), ovt::io::OpenMode::Pread);
  REQUIRE_FALSE(by_path->is_mapped());
  auto d1 = open_ok(by_path, "isobmff");
  const auto got1 = read_all(*d1);

  // What Android does with a ParcelFileDescriptor: adopt the fd, read through pread(2) (§8.7.2 rule 6).
  const int fd = ::open(tmp.path.c_str(), O_RDONLY | O_CLOEXEC);  // NOLINT(cppcoreguidelines-pro-type-vararg)
  REQUIRE(fd >= 0);
  std::shared_ptr<ovt::io::RandomAccessFile> by_fd =
      ovt::io::RandomAccessFile::open_fd(fd, m.bytes.size(), true, "fd:test", ovt::io::OpenMode::Pread);
  auto d2 = open_ok(by_fd, "");
  const auto got2 = read_all(*d2);

  REQUIRE(got1.size() == expected.size());
  REQUIRE(got2.size() == expected.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    CHECK(got1[i].file_pos == expected[i].file_pos);
    CHECK(got1[i].data == expected[i].data);
    CHECK(got2[i].file_pos == expected[i].file_pos);
    CHECK(got2[i].data == expected[i].data);
  }
}

// ---- ffprobe parity (acceptance test 1)
// ------------------------------------------------------------------------------

TEST_CASE("demux: packet counts and positions equal ffprobe on the synthetic files", "[demux][ffprobe][fast]") {
  if (!have_ffprobe()) {
    SKIP("ffprobe is not on PATH");
  }
  SECTION("isobmff") {
    const TempFile f(make_mp4().bytes, ".mp4");
    check_parity(f.path, "isobmff", false);
  }
  SECTION("ivf") {
    const TempFile f(make_ivf(8).bytes, ".ivf");
    check_parity(f.path, "ivf", false);
  }
  SECTION("y4m") {
    const TempFile f(make_y4m(12).bytes, ".y4m");
    check_parity(f.path, "y4m", false);
  }
}

TEST_CASE("demux: packet counts and positions equal ffprobe on every corpus MP4/IVF/ES/Y4M",
          "[demux][ffprobe][needs-corpus]") {
  if (!have_ffprobe()) {
    SKIP("ffprobe is not on PATH");
  }
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/corpora/manifest.json");
  REQUIRE(in);
  const auto manifest = nlohmann::json::parse(in);
  int compared = 0;
  // Every entry is checked, also after one fails, and the failures are listed once at the end.
  std::vector<std::string> failed;
  for (const auto& entry : manifest.at("entries")) {
    const auto containers = entry.value("containers", std::vector<std::string>{});
    if (containers.size() != 1) {
      continue;
    }
    const std::string& c = containers.front();
    const auto hint = parity_hint(c);
    if (!hint) {
      continue;
    }
    const std::string id = entry.at("id");
    // A sweep covers what tools/fetch_corpora.py can deliver (chapter 14 §14.2.4, #517): unverified placeholders are
    // skipped, and a maintainer-recorded file (manual_download) is swept when present and skipped when absent, also
    // under OVT_REQUIRE_CORPORA=1. A test that names such an id still fails there.
    if (entry.value("unverified", false)) {
      continue;
    }
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      if (!entry.value("manual_download", false)) {
        CHECK_FALSE(ovt::test::require_corpora());
      }
      continue;
    }
    // Files the manifest marks as broken on purpose are not part of the parity set.
    if (id.find("_broken_") != std::string::npos) {
      continue;
    }
    INFO("corpus " << id);
    if (!check_parity(*path, *hint, c == "annexb" || c == "mpegts", expected_demux(entry), expected_unprobed(entry))) {
      failed.push_back(id);
    }
    ++compared;
  }
  if (!failed.empty()) {
    WARN(failed.size() << " of " << compared << " corpus files differ from ffprobe: " << join(failed));
  }
  if (compared == 0) {
    SKIP("no corpus MP4/IVF/ES/Y4M file is present");
  }
}

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.508: `ovt extract` (chapter 12 §12.2.7), run in-process through ovt::cli::run() over the committed encoder-made
// seeds of the index_builder fuzz target (a seed is the stream with one selector byte in front) and the container
// fixtures of core/tests/data/container_stream/. The extracted streams are checked by running `ovt syntax --list`,
// `ovt index` and `ovt dump --md5` over them: acceptance test 1 compares the min-CVS chain's last decoded picture
// with the target's MD5 from the full stream (the ffmpeg half of the line is cli/tests/extract_min_cvs_vs_ffmpeg.sh),
// acceptance test 2 reads the IVF header's frame_count back.

#include <unistd.h>

#include <fmt/format.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "completions.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using nlohmann::json;

constexpr const char* kAvc = "h264_baseline";                  // Annex B, IPPP
constexpr const char* kAvcPyramid = "h264_high_bpyramid";      // Annex B with reordering
constexpr const char* kHevcBframes = "h265_main_bframes";      // Annex B with reordering
constexpr const char* kHevcHdr = "h265_main10_hdr10";          // Annex B with SEI
constexpr const char* kHevcOpenGop = "h265_open_gop_cra_eos";  // CRA pictures with RASL leading pictures
constexpr const char* kHevcLayers = "h265_md5_temporal_layers";
constexpr const char* kAv1 = "av1_aom_420";  // IVF
constexpr std::string_view kStartCode("\x00\x00\x00\x01", 4);

Bytes read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_file(const fs::path& p, const Bytes& b) {
  std::ofstream f(p, std::ios::binary);
  f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

// A scratch directory holding one input stream.
struct Scratch {
  fs::path dir;
  fs::path file;
  explicit Scratch(const char* seed) : Scratch(seed, nullptr) {}
  Scratch(const char* seed, const char* fixture) {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_extract_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
    if (fixture != nullptr) {
      file = dir / fixture;
      write_file(file, read_file(fs::path(OVT_CLI_TEST_CORE_DATA_DIR) / "container_stream" / fixture));
      return;
    }
    file = dir / "s.bin";
    const Bytes b = read_file(fs::path(OVT_CLI_TEST_SEEDS_DIR) / (std::string("seed_s_") + seed + ".bin"));
    REQUIRE(b.size() > 1);
    write_file(file, Bytes(std::next(b.begin()), b.end()));
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  Scratch(Scratch&&) = delete;
  Scratch& operator=(Scratch&&) = delete;
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  [[nodiscard]] std::string at(const char* name) const { return (dir / name).string(); }
};

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

// `ovt <command> <file> <extra...>` in-process; --no-cache keeps the tests off the user's cache.
Result run_ovt(const std::string& command, const std::string& file, std::vector<std::string> extra) {
  std::vector<std::string> args = {command, file, "--no-cache"};
  args.insert(args.end(), extra.begin(), extra.end());
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  Result r;
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

Result extract(const Scratch& s, std::vector<std::string> extra) {
  return run_ovt("extract", s.file.string(), std::move(extra));
}

// The ExtractManifest of a successful json run.
json manifest(const Result& r) {
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json env = json::parse(r.out);
  return env.at("result");
}

// `ovt syntax --list -f json`: the type names of every unit of `file`, in index order.
std::vector<std::string> unit_types(const std::string& file) {
  const Result r = run_ovt("syntax", file, {"--list", "-f", "json"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json env = json::parse(r.out);
  std::vector<std::string> types;
  for (const json& u : env.at("result").at("units")) {
    types.push_back(u.at("type_name").get<std::string>());
  }
  return types;
}

std::vector<json> units_of(const std::string& file) {
  const Result r = run_ovt("syntax", file, {"--list", "-f", "json"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json env = json::parse(r.out);
  const json& units = env.at("result").at("units");
  return {units.begin(), units.end()};
}

// `ovt index -f json`: the frames of `file`.
json frames_of(const std::string& file) {
  const Result r = run_ovt("index", file, {"-f", "json"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json env = json::parse(r.out);
  return env.at("result").at("frames");
}

// One `ovt dump --md5` line: display index, decode index, md5.
struct Md5Line {
  int display = 0;
  int decode = 0;
  std::string md5;
};

std::vector<Md5Line> md5_lines(const std::string& file) {
  const Result r = run_ovt("dump", file, {"--md5", "-f", "text"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  std::vector<Md5Line> v;
  std::istringstream in(r.out);
  for (std::string l; std::getline(in, l);) {
    if (l.starts_with("sequence,") || l.empty()) {
      continue;
    }
    const std::size_t a = l.find(',');
    const std::size_t b = l.find(',', a + 1);
    REQUIRE(b != std::string::npos);
    v.push_back({std::stoi(l.substr(0, a)), std::stoi(l.substr(a + 1, b - a - 1)), l.substr(b + 1)});
  }
  return v;
}

// A target for acceptance test 1 whose chain decodes to it as the last picture in display order: the first decoded
// frame k >= 1 whose display index is the largest among the frames decoded up to it.
Md5Line last_in_order_target(const std::vector<Md5Line>& lines) {
  std::vector<Md5Line> by_decode = lines;
  std::sort(by_decode.begin(), by_decode.end(), [](const Md5Line& a, const Md5Line& b) { return a.decode < b.decode; });
  int max_display = -1;
  for (const Md5Line& l : by_decode) {
    max_display = std::max(max_display, l.display);
    if (l.decode >= 1 && l.display == max_display) {
      return l;
    }
  }
  FAIL("no suitable target");
  return {};
}

std::uint32_t le32(const Bytes& b, std::size_t at) {
  return static_cast<std::uint32_t>(b.at(at)) | (static_cast<std::uint32_t>(b.at(at + 1)) << 8U) |
         (static_cast<std::uint32_t>(b.at(at + 2)) << 16U) | (static_cast<std::uint32_t>(b.at(at + 3)) << 24U);
}

}  // namespace

TEST_CASE("ovt extract --units writes exactly these units behind 4-byte start codes", "[cli][extract][fast]") {
  const Scratch s(kAvc);
  const std::vector<std::string> original = unit_types(s.file.string());
  REQUIRE(original.size() > 6);
  const json m = manifest(extract(s, {"--units", "0-3", "-o", s.at("head.264"), "-f", "json"}));
  CHECK(m.at("units") == json({0, 1, 2, 3}));
  CHECK(m.at("format") == "annexb");
  CHECK(m.at("path") == s.at("head.264"));
  CHECK(m.at("decode_chain_length") == 0);
  const Bytes out = read_file(s.dir / "head.264");
  CHECK(m.at("bytes") == out.size());
  CHECK(std::string_view(reinterpret_cast<const char*>(out.data()), 4) == kStartCode);
  const std::vector<std::string> got = unit_types(s.at("head.264"));
  CHECK(got == std::vector<std::string>(original.begin(), original.begin() + 4));
  // The alias, a union of two selectors and a selector past the last unit.
  CHECK(manifest(extract(s, {"--unit", "1", "--units", "3", "-o", s.at("u.264"), "-f", "json"})).at("units") ==
        json({1, 3}));
  const Result bad = extract(s, {"--units", fmt::format("{}", original.size() + 5), "-o", s.at("x.264")});
  CHECK(bad.code == 2);
  CHECK(bad.err.find("CLI-0003") != std::string::npos);
}

TEST_CASE("ovt extract --frames min-CVS decodes to the target picture (AT1 on the seeds)", "[cli][extract][fast]") {
  for (const char* seed : {kHevcBframes, kAvcPyramid, kHevcHdr, kAv1}) {
    DYNAMIC_SECTION(seed) {
      const Scratch s(seed);
      const std::vector<Md5Line> full = md5_lines(s.file.string());
      const Md5Line target = last_in_order_target(full);
      const std::string ext = std::string(seed).starts_with("av1") ? "chain.obu" : "chain.bin";
      const json m =
          manifest(extract(s, {"--frames", std::to_string(target.display), "-o", s.at(ext.c_str()), "-f", "json"}));
      CHECK(m.at("decode_chain_length") == target.decode + 1);  // the RAP of these streams is frame 0
      CHECK(m.at("frames").size() >= static_cast<std::size_t>(target.decode) + 1);
      const std::vector<Md5Line> chain = md5_lines(s.at(ext.c_str()));
      REQUIRE_FALSE(chain.empty());
      CHECK(chain.back().md5 == target.md5);
      // Every picture the chain outputs is a picture of the full stream (the chain's own display indices are
      // renumbered, since frames decoded after the target are not in it).
      std::set<std::string> full_md5;
      for (const Md5Line& l : full) {
        full_md5.insert(l.md5);
      }
      for (const Md5Line& l : chain) {
        CHECK(full_md5.contains(l.md5));
      }
    }
  }
}

TEST_CASE("ovt extract --frames on an open GOP: a RASL target takes the previous RAP", "[cli][extract][fast]") {
  const Scratch s(kHevcOpenGop);
  const std::vector<Md5Line> full = md5_lines(s.file.string());
  const json frames = frames_of(s.file.string());
  std::vector<int> raps;
  for (const json& f : frames) {
    if (f.at("is_rap") == true) {
      raps.push_back(f.at("id").at("decode_index").get<int>());
    }
  }
  REQUIRE(raps.size() >= 2);
  // Every shown picture decodes bit-exactly from its own min-CVS chain, the leading pictures of the later CRAs
  // included (their chain starts at the RAP before).
  for (const Md5Line& target : full) {
    DYNAMIC_SECTION("display " << target.display) {
      const json m =
          manifest(extract(s, {"--frames", std::to_string(target.display), "-o", s.at("c.bin"), "-f", "json"}));
      CHECK(m.at("decode_chain_length").get<int>() >= 1);
      const std::vector<Md5Line> chain = md5_lines(s.at("c.bin"));
      bool found = false;
      for (const Md5Line& l : chain) {
        found = found || l.md5 == target.md5;
      }
      CHECK(found);
    }
  }
  // --frames rap --no-min-cvs: the RAPs' own units; --raps adds the parameter sets they need.
  const json r = manifest(extract(s, {"--raps", "-o", s.at("raps.bin"), "-f", "json"}));
  CHECK(r.at("frames").size() == raps.size());
  CHECK(r.at("decode_chain_length") == 0);
  const json out_frames = frames_of(s.at("raps.bin"));
  REQUIRE(out_frames.size() == raps.size());
  for (const json& f : out_frames) {
    CHECK(f.at("is_rap") == true);
  }
  CHECK(md5_lines(s.at("raps.bin")).size() == raps.size());
}

// The Annex B NAL units of `b` (start code included), split on three- and four-byte start codes.
std::vector<Bytes> split_annex_b(const Bytes& b) {
  std::vector<std::size_t> starts;  // offset of the first byte of each start code
  for (std::size_t i = 0; i + 3 <= b.size(); ++i) {
    if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
      starts.push_back(i > 0 && b[i - 1] == 0 ? i - 1 : i);
    }
  }
  std::vector<Bytes> nals;
  for (std::size_t k = 0; k < starts.size(); ++k) {
    const std::size_t end = k + 1 < starts.size() ? starts[k + 1] : b.size();
    nals.emplace_back(b.begin() + static_cast<std::ptrdiff_t>(starts[k]), b.begin() + static_cast<std::ptrdiff_t>(end));
  }
  return nals;
}

// The H.265 nal_unit_type of a NAL unit that starts with a 3- or 4-byte start code.
unsigned hevc_nal_type(const Bytes& nal) {
  const std::size_t at = nal.at(2) == 1 ? 3 : 4;
  return (nal.at(at) >> 1U) & 0x3FU;
}

// Regression for #1235: a parameter set re-sent between two RAPs, with the next RAP carrying its own copy, is
// written once (the RAP's own), not twice.
TEST_CASE("ovt extract --raps writes a parameter set once when the RAP carries its own copy", "[cli][extract][fast]") {
  constexpr unsigned kCra = 21;
  constexpr unsigned kSps = 33;
  constexpr unsigned kPps = 34;
  const Scratch s(kHevcOpenGop);
  const std::vector<Bytes> nals = split_annex_b(read_file(s.file));
  std::size_t first_cra = nals.size();
  std::size_t sps = nals.size();
  std::size_t pps = nals.size();
  for (std::size_t i = 0; i < nals.size(); ++i) {
    const unsigned t = hevc_nal_type(nals[i]);
    if (t == kCra && first_cra == nals.size()) {
      first_cra = i;
    }
    if (t == kSps && sps == nals.size()) {
      sps = i;
    }
    if (t == kPps && pps == nals.size()) {
      pps = i;
    }
  }
  REQUIRE(first_cra < nals.size());
  REQUIRE(sps < nals.size());
  REQUIRE(pps < nals.size());
  // Re-insert the first SPS and PPS before the first VCL unit after the first CRA (the next picture).
  std::size_t next_vcl = first_cra + 1;
  while (next_vcl < nals.size() && hevc_nal_type(nals[next_vcl]) > 31) {
    ++next_vcl;
  }
  REQUIRE(next_vcl < nals.size());
  Bytes resent;
  for (std::size_t i = 0; i < nals.size(); ++i) {
    if (i == next_vcl) {
      resent.insert(resent.end(), nals[sps].begin(), nals[sps].end());
      resent.insert(resent.end(), nals[pps].begin(), nals[pps].end());
    }
    resent.insert(resent.end(), nals[i].begin(), nals[i].end());
  }
  write_file(s.dir / "og_resent.265", resent);

  const std::string in = (s.dir / "og_resent.265").string();
  const json frames = frames_of(in);
  std::size_t raps = 0;
  for (const json& f : frames) {
    if (f.at("is_rap") == true) {
      ++raps;
    }
  }
  REQUIRE(raps >= 2);
  const Result r = run_ovt("extract", in, {"--raps", "-o", s.at("raps.265"), "-f", "json"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  std::size_t sps_count = 0;
  std::size_t pps_count = 0;
  for (const std::string& t : unit_types(s.at("raps.265"))) {
    if (t == "SPS_NUT") {
      ++sps_count;
    }
    if (t == "PPS_NUT") {
      ++pps_count;
    }
  }
  // Each RAP of the seed carries its own SPS and PPS: exactly one of each per RAP, none re-sent.
  CHECK(sps_count == raps);
  CHECK(pps_count == raps);
}

TEST_CASE("ovt extract --units --to ivf: the header's frame_count equals the temporal units written (AT2)",
          "[cli][extract][fast]") {
  const Scratch s(kAv1);
  const std::vector<std::string> types = unit_types(s.file.string());
  REQUIRE(types.size() > 21);
  const json m = manifest(extract(s, {"--units", "0-20", "--to", "ivf", "-o", s.at("head.ivf"), "-f", "json"}));
  CHECK(m.at("format") == "ivf");
  const Bytes ivf = read_file(s.dir / "head.ivf");
  REQUIRE(ivf.size() > 32);
  CHECK(std::string(ivf.begin(), ivf.begin() + 4) == "DKIF");
  CHECK(std::string(ivf.begin() + 8, ivf.begin() + 12) == "AV01");
  CHECK((le32(ivf, 12) & 0xFFFFU) == 96);  // width
  const std::uint32_t frame_count = le32(ivf, 24);
  std::size_t temporal_units = 0;
  for (std::size_t at = 32; at < ivf.size(); ++temporal_units) {
    at += 12 + le32(ivf, at);
    REQUIRE(at <= ivf.size());
  }
  CHECK(frame_count == temporal_units);
  CHECK(frame_count ==
        static_cast<std::uint32_t>(std::count(types.begin(), types.begin() + 21, "OBU_TEMPORAL_DELIMITER")));
  // The IVF re-indexes to the same units.
  CHECK(unit_types(s.at("head.ivf")) == std::vector<std::string>(types.begin(), types.begin() + 21));
  // obu (the AV1 default) is the Section 5 stream: a temporal delimiter first, decodable.
  const json o = manifest(extract(s, {"--frames", "0-3", "-o", s.at("c.obu"), "-f", "json"}));
  CHECK(o.at("format") == "obu");
  const Bytes obu = read_file(s.dir / "c.obu");
  REQUIRE(obu.size() > 2);
  CHECK((obu[0] == 0x12 && obu[1] == 0x00));
  CHECK(md5_lines(s.at("c.obu")).size() == 4);
}

TEST_CASE("ovt extract --temporal-id and --no-sei filter the units", "[cli][extract][fast]") {
  SECTION("temporal sub-stream") {
    const Scratch s(kHevcLayers);
    const std::vector<json> all = units_of(s.file.string());
    std::size_t base = 0;
    for (const json& u : all) {
      base += u.at("temporal_id") == 0 ? 1U : 0U;
    }
    REQUIRE(base < all.size());
    const json m = manifest(extract(s, {"--temporal-id", "0", "-o", s.at("base.bin"), "-f", "json"}));
    CHECK(m.at("units").size() == base);
    for (const json& u : units_of(s.at("base.bin"))) {
      CHECK(u.at("temporal_id") == 0);
    }
    CHECK(md5_lines(s.at("base.bin")).size() == frames_of(s.at("base.bin")).size());
    CHECK(frames_of(s.at("base.bin")).size() < frames_of(s.file.string()).size());
  }
  SECTION("SEI dropped") {
    const Scratch s(kHevcHdr);
    const auto has_sei = [](const std::vector<std::string>& types) {
      return std::any_of(types.begin(), types.end(), [](const std::string& t) { return t.ends_with("SEI_NUT"); });
    };
    REQUIRE(has_sei(unit_types(s.file.string())));
    manifest(extract(s, {"--frames", "0-2", "-o", s.at("with.bin"), "-f", "json"}));
    manifest(extract(s, {"--frames", "0-2", "--no-sei", "-o", s.at("without.bin"), "-f", "json"}));
    CHECK(has_sei(unit_types(s.at("with.bin"))));
    CHECK_FALSE(has_sei(unit_types(s.at("without.bin"))));
    // Dropping SEI changes no decoded picture.
    const std::vector<Md5Line> with = md5_lines(s.at("with.bin"));
    const std::vector<Md5Line> without = md5_lines(s.at("without.bin"));
    REQUIRE(without.size() == with.size());
    for (std::size_t i = 0; i < with.size(); ++i) {
      CHECK(without[i].md5 == with[i].md5);
    }
  }
}

TEST_CASE("ovt extract from containers: whole track, --samples, Role B packets", "[cli][extract][fast]") {
  for (const char* fixture : {"h264.mp4", "hevc.mp4", "h264.mkv", "h264.mpegts", "av1.mp4"}) {
    DYNAMIC_SECTION(fixture) {
      const Scratch s(nullptr, fixture);
      const std::vector<std::string> types = unit_types(s.file.string());
      REQUIRE_FALSE(types.empty());
      const char* out = std::string(fixture).starts_with("av1") ? "track.obu" : "track.bin";
      const json m = manifest(extract(s, {"-o", s.at(out), "-f", "json"}));
      CHECK(m.at("units").size() == types.size());
      // The elementary stream re-indexes to the same unit sequence (temporal delimiters restored for AV1 samples).
      std::vector<std::string> got = unit_types(s.at(out));
      std::erase(got, "OBU_TEMPORAL_DELIMITER");
      std::vector<std::string> want = types;
      std::erase(want, "OBU_TEMPORAL_DELIMITER");
      CHECK(got == want);
      CHECK(md5_lines(s.at(out)).size() == md5_lines(s.file.string()).size());
      // --samples 0: the first sample's units (the parameter sets of an avc1/hvc1 track travel with it).
      const json one = manifest(extract(s, {"--samples", "0", "-o", s.at("s0.bin"), "-f", "json"}));
      CHECK(one.at("frames").size() == 1);
      CHECK_FALSE(one.at("units").empty());
    }
  }
  const Scratch s(kAvc);
  const Result bad = extract(s, {"--samples", "0", "-o", s.at("x.bin")});
  CHECK(bad.code == 2);
  CHECK(bad.err.find("CLI-0003") != std::string::npos);
}

TEST_CASE("ovt extract -o - writes the stream to stdout and the envelope to stderr; text and fb manifests",
          "[cli][extract][fast]") {
  const Scratch s(kAvc);
  const Result r = extract(s, {"--units", "0-1"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  CHECK(r.out.starts_with(kStartCode));
  REQUIRE(r.err.find('\n') == r.err.size() - 1);  // one line
  const json env = json::parse(r.err);
  CHECK(env.at("command") == "extract");
  CHECK(env.at("result").at("path") == "-");
  CHECK(env.at("result").at("bytes") == r.out.size());

  const Result text = extract(s, {"--units", "0-1", "-o", s.at("t.264"), "-f", "text"});
  CHECK(text.code == 0);
  CHECK(text.out == fmt::format("wrote 2 units ({} bytes, 1 frames) to {}\n", r.out.size(), s.at("t.264")));
  const Result fb = extract(s, {"--units", "0-1", "-o", s.at("f.264"), "-f", "fb"});
  REQUIRE(fb.code == 0);
  CHECK(fb.out.starts_with(std::string_view("OVTFBS\x01\x00", 8)));
  const Result timed = extract(s, {"--units", "0-1", "-o", s.at("x.264"), "-f", "json", "--time"});
  REQUIRE(timed.code == 0);
  const json timed_env = json::parse(timed.out);
  for (const char* k : {"index_ms", "extract_ms", "wall_ms"}) {
    CHECK(timed_env.at("timing").contains(k));
  }
  // Determinism (§0.7.5): the same invocation writes the same bytes.
  CHECK(read_file(s.dir / "t.264") == read_file(s.dir / "f.264"));
}

TEST_CASE("ovt extract --decode hands the selected frames to dump", "[cli][extract][fast]") {
  const Scratch s(kHevcBframes);
  const Result d = extract(s, {"--frames", "3", "--decode", "-o", s.at("f3.y4m"), "-f", "json"});
  INFO(d.err);
  REQUIRE(d.code == 0);
  const json env = json::parse(d.out);
  const json& m = env.at("result");
  CHECK(m.at("outputs").at(0).at("frames_written") == 1);
  const Result ref = run_ovt("dump", s.file.string(), {"--frames", "3", "-o", s.at("ref.y4m")});
  REQUIRE(ref.code == 0);
  CHECK(read_file(s.dir / "f3.y4m") == read_file(s.dir / "ref.y4m"));
}

TEST_CASE("ovt extract usage errors and unavailable formats", "[cli][extract][fast]") {
  const Scratch avc(kAvc);
  const Scratch av1(kAv1);
  const auto code_of = [](const Scratch& s, std::vector<std::string> extra, const char* code) {
    const Result r = extract(s, std::move(extra));
    INFO(r.err);
    CHECK(r.err.find(code) != std::string::npos);
    return r.code;
  };
  CHECK(code_of(avc, {"--frames", "x", "-o", "-"}, "CLI-0003") == 2);
  CHECK(code_of(avc, {"--frames", "500", "-o", "-"}, "CLI-0003") == 2);
  CHECK(code_of(avc, {"--decode", "--to", "obu", "-o", "-"}, "CLI-0006") == 2);
  CHECK(code_of(avc, {"--units", "0", "-f", "csv", "-o", "-"}, "CLI-0002") == 2);
  CHECK(code_of(avc, {"--units", "0", "-f", "fb"}, "CLI-0006") == 2);
  CHECK(code_of(avc, {"--units", "0", "--to", "ivf", "-o", "-"}, "CLI-0012") == 4);
  CHECK(code_of(avc, {"--units", "0", "--to", "mp4", "-o", "-"}, "CLI-0012") == 4);
  CHECK(code_of(av1, {"--units", "0", "--to", "annexb", "-o", "-"}, "CLI-0012") == 4);
  const Result missing = extract(avc, {"-o", "-"});
  CHECK(missing.code == 0);  // no selector: the whole track
  const Result nofile = run_ovt("extract", avc.at("none.264"), {"-o", "-"});
  CHECK(nofile.code == 3);
  CHECK(nofile.err.find("CLI-0009") != std::string::npos);
}

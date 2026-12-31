// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.507: `ovt dump` (chapter 12 §12.2.6), run in-process through ovt::cli::run() over the committed encoder-made
// seeds of the index_builder fuzz target (a seed is the stream with one selector byte in front). The MD5 reference is
// cli/tests/golden/dump/<seed>.framemd5: `ffmpeg -f framemd5` and `ffmpeg -f md5` of the same stream (acceptance test 1
// on these streams; the corpus file of the acceptance line is cli/tests/dump_md5_vs_ffmpeg.sh).

#include <unistd.h>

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
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "completions.h"
#include "output/framemd5.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "test_env.hpp"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using nlohmann::json;

constexpr const char* kMain10 = "h265_main10_hdr10";              // 96x64 4:2:0 10-bit, 12 frames
constexpr const char* kCropped422 = "h265_422_10_intra_cropped";  // 70x46 of 72x48, 4:2:2 10-bit
constexpr const char* kMono = "av1_aom_mono_sb128";               // 96x64 4:0:0 8-bit AV1
constexpr const char* kBframes = "h265_main_bframes";             // 96x64 4:2:0 8-bit with reordering
constexpr const char* kFilmGrain = "av1_aom_film_grain";          // 96x64 4:2:0 8-bit AV1 with film grain
constexpr std::size_t kFrames = 12;
constexpr std::size_t kPixels = std::size_t{96} * 64;  // the 96x64 seeds

Bytes read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A scratch directory holding the stream of one seed.
struct Scratch {
  fs::path dir;
  fs::path file;
  explicit Scratch(const char* seed) {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_dump_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
    file = dir / "s.bin";
    const Bytes b = read_file(fs::path(OVT_CLI_TEST_SEEDS_DIR) / (std::string("seed_s_") + seed + ".bin"));
    REQUIRE(b.size() > 1);
    std::ofstream f(file, std::ios::binary);
    f.write(reinterpret_cast<const char*>(std::next(b.data())), static_cast<std::streamsize>(b.size() - 1));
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

Result dump(const Scratch& s, std::vector<std::string> extra, const char* command = "dump") {
  std::vector<std::string> args = {command, s.file.string()};
  args.insert(args.end(), extra.begin(), extra.end());
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = ovt::cli::testing::isolated_getenv;
  Result r;
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

std::vector<std::string> lines(const std::string& text) {
  std::vector<std::string> v;
  std::istringstream in(text);
  for (std::string l; std::getline(in, l);) {
    if (!l.empty() && l.front() != '#') {
      v.push_back(l);
    }
  }
  return v;
}

std::string golden(const char* seed) {
  const Bytes b = read_file(fs::path(OVT_CLI_TEST_GOLDEN_DIR) / "dump" / (std::string(seed) + ".framemd5"));
  return {b.begin(), b.end()};
}

// "<display>,<decode>,<md5>" -> "<display>,<md5>", the golden's "<ffmpeg frame>,<md5>"; the sequence line is kept.
std::vector<std::string> without_decode_index(const std::vector<std::string>& v) {
  std::vector<std::string> out;
  for (const std::string& l : v) {
    const std::size_t a = l.find(',');
    const std::size_t b = l.find(',', a + 1);
    out.push_back(l.starts_with("sequence,") || b == std::string::npos ? l : l.substr(0, a) + l.substr(b));
  }
  return out;
}

// A Y4M file split into its header line and frame payloads.
struct Y4m {
  std::string header;
  std::vector<Bytes> frames;
};

Y4m parse_y4m(const Bytes& b, std::size_t frame_size) {
  Y4m y;
  const auto nl = std::find(b.begin(), b.end(), std::uint8_t{'\n'});
  REQUIRE(nl != b.end());
  y.header.assign(b.begin(), nl);
  for (auto it = std::next(nl); it != b.end();) {
    REQUIRE(std::string(it, std::next(it, 6)) == "FRAME\n");
    it = std::next(it, 6);
    REQUIRE(static_cast<std::size_t>(std::distance(it, b.end())) >= frame_size);
    y.frames.emplace_back(it, std::next(it, static_cast<std::ptrdiff_t>(frame_size)));
    it = std::next(it, static_cast<std::ptrdiff_t>(frame_size));
  }
  return y;
}

}  // namespace

TEST_CASE("ovt dump --md5 equals ffmpeg -f framemd5 and -f md5 (AT1 on the seeds)", "[cli][dump][fast]") {
  for (const char* seed : {kMain10, kCropped422, kMono, kBframes, "h264_baseline", "h265_444_tskip"}) {
    DYNAMIC_SECTION(seed) {
      const Scratch s(seed);
      const Result r = dump(s, {"--md5", "-f", "text"});
      INFO(r.err);
      REQUIRE(r.code == 0);
      const std::vector<std::string> got = lines(r.out);
      REQUIRE(got.size() == kFrames + 1);
      CHECK(without_decode_index(got) == lines(golden(seed)));
    }
  }
}

// WI-1.507d (#1207): --no-film-grain is OVT_FILM_GRAIN_SKIP through ovt_decoder_open_ex. AT1: the per-frame MD5s equal
// the grain-less reference (`ffmpeg -export_side_data film_grain`, golden *_nograin.framemd5) and without the flag the
// grain-applied ones (the libaom behaviour, golden *.framemd5). AT2: a playback table without the capability is exit 4
// with one Error CLI-0012; the CI libavcodec has libdav1d, so that arm runs only on a libaom-only libavcodec (the
// host-side refusal is tested at the C API in core/tests/decode).
TEST_CASE("ovt dump --no-film-grain: grain-less MD5s on AV1, no-op elsewhere (WI-1.507d AT1, AT2)",
          "[cli][dump][fast]") {
  const Scratch s(kFilmGrain);
  const std::vector<std::string> with_grain = lines(golden(kFilmGrain));
  const std::vector<std::string> without_grain = lines(golden("av1_aom_film_grain_nograin"));
  REQUIRE(with_grain.size() == kFrames + 1);
  REQUIRE(with_grain != without_grain);
  const Result plain = dump(s, {"--md5", "-f", "text"});
  INFO(plain.err);
  REQUIRE(plain.code == 0);
  CHECK(without_decode_index(lines(plain.out)) == with_grain);
  const Result skip = dump(s, {"--md5", "-f", "text", "--no-film-grain"});
  INFO(skip.err);
  if (skip.code == 4) {  // AT2: this libavcodec's AV1 software decoder cannot disable grain
    CHECK(skip.out.empty());
    CHECK(skip.err.find("CLI-0012") != std::string::npos);
    CHECK(skip.err.find("film-grain control is not available: ") != std::string::npos);
    CHECK(skip.err.find(" cannot disable film grain") != std::string::npos);
    return;
  }
  REQUIRE(skip.code == 0);
  CHECK(without_decode_index(lines(skip.out)) == without_grain);
  SECTION("with --hw the AV1 path is software: same hashes, no device-dependence warning") {
    const Result hw = dump(s, {"--md5", "-f", "text", "--no-film-grain", "--hw"});
    INFO(hw.err);
    REQUIRE(hw.code == 0);
    CHECK(without_decode_index(lines(hw.out)) == without_grain);
    CHECK(hw.err.find("may differ between devices") == std::string::npos);
    const Result hw_grain = dump(s, {"--md5", "-f", "text", "--hw"});
    CHECK(hw_grain.err.find("may differ between devices") != std::string::npos);
  }
  SECTION("on an H.265 stream the flag changes nothing") {
    const Scratch h(kMain10);
    const Result r = dump(h, {"--md5", "-f", "text", "--no-film-grain"});
    INFO(r.err);
    REQUIRE(r.code == 0);
    CHECK(without_decode_index(lines(r.out)) == lines(golden(kMain10)));
  }
}

TEST_CASE("ovt decode is the dump alias and -o writes <output>.md5 with the same lines", "[cli][dump][fast]") {
  const Scratch s(kBframes);
  const Result r = dump(s, {"-o", s.at("o.y4m"), "--md5", "-f", "text"}, "decode");
  INFO(r.err);
  REQUIRE(r.code == 0);
  const Bytes md5 = read_file(s.dir / "o.y4m.md5");
  CHECK(std::string(md5.begin(), md5.end()) == r.out);
  // Decode order differs from display order in this stream: the decode index column says so.
  bool reordered = false;
  for (const std::string& l : lines(r.out)) {
    reordered = reordered || (!l.starts_with("sequence") &&
                              l.substr(0, l.find(',')) != l.substr(l.find(',') + 1, l.rfind(',') - l.find(',') - 1));
  }
  CHECK(reordered);
}

TEST_CASE("ovt dump Y4M header and frames; the MD5 covers the bytes written", "[cli][dump][fast]") {
  struct Case {
    const char* seed;
    std::vector<std::string> extra;
    std::string header;
    std::size_t frame_size;
  };
  const std::vector<Case> cases = {
      {kMain10, {}, "YUV4MPEG2 W96 H64 F25:1 Ip A0:0 C420p10 XCOLORRANGE=LIMITED", kPixels * 3},
      {kMono, {}, "YUV4MPEG2 W96 H64 F", kPixels},
      {kCropped422, {}, "YUV4MPEG2 W70 H46 F", std::size_t{70} * 46 * 2 * 2},
      {kCropped422, {"--no-crop"}, "YUV4MPEG2 W72 H48 F", std::size_t{72} * 48 * 2 * 2},
      {kCropped422, {"--coded-size", "--bitdepth", "8"}, "YUV4MPEG2 W72 H48 F", std::size_t{72} * 48 * 2},
  };
  for (const Case& c : cases) {
    DYNAMIC_SECTION(c.seed << " " << c.extra.size()) {
      const Scratch s(c.seed);
      std::vector<std::string> args = {"-o", s.at("o.y4m"), "--md5", "-f", "json"};
      args.insert(args.end(), c.extra.begin(), c.extra.end());
      const Result r = dump(s, args);
      INFO(r.err);
      REQUIRE(r.code == 0);
      const Y4m y = parse_y4m(read_file(s.dir / "o.y4m"), c.frame_size);
      CHECK(y.header.starts_with(c.header));
      CHECK(y.frames.size() == kFrames);
      const json m = json::parse(r.out).at("result");
      const json& md5 = m.at("outputs").at(0).at("md5");
      REQUIRE(md5.size() == y.frames.size());
      ovt::cli::FrameMd5 hasher;
      for (std::size_t i = 0; i < y.frames.size(); ++i) {
        CHECK(md5.at(i).at("md5") == hasher.frame(y.frames[i]));
      }
      CHECK(m.at("outputs").at(0).at("sequence_md5") == hasher.sequence());
    }
  }
  SECTION("mono is Cmono") {
    const Scratch s(kMono);
    REQUIRE(dump(s, {"-o", s.at("o.y4m")}).code == 0);
    CHECK(parse_y4m(read_file(s.dir / "o.y4m"), kPixels).header.find(" Cmono ") != std::string::npos);
  }
}

TEST_CASE("ovt dump --bitdepth 8 on 10-bit writes C420jpeg and half the bytes (AT2)", "[cli][dump][fast]") {
  const Scratch s(kMain10);
  REQUIRE(dump(s, {"-o", s.at("ten.y4m")}).code == 0);
  REQUIRE(dump(s, {"-o", s.at("eight.y4m"), "--bitdepth", "8"}).code == 0);
  const Bytes ten = read_file(s.dir / "ten.y4m");
  const Bytes eight = read_file(s.dir / "eight.y4m");
  const Y4m y10 = parse_y4m(ten, kPixels * 3);
  const Y4m y8 = parse_y4m(eight, kPixels * 3 / 2);
  CHECK(y10.header.find(" C420p10 ") != std::string::npos);
  CHECK(y8.header.find(" C420jpeg ") != std::string::npos);
  // Payload = file - header line - one FRAME line per frame.
  CHECK(ten.size() - y10.header.size() - 1 - (kFrames * 6) ==
        2 * (eight.size() - y8.header.size() - 1 - (kFrames * 6)));
  // Reduction is a rounding right shift: 10-bit v -> (v + 2) >> 2.
  const Bytes& a = y10.frames.front();
  const Bytes& b = y8.frames.front();
  for (std::size_t i = 0; i < b.size(); i += 97) {
    const unsigned v = a[2 * i] | (static_cast<unsigned>(a[(2 * i) + 1]) << 8U);
    CHECK(b[i] == std::min((v + 2U) >> 2U, 255U));
  }
  SECTION("promotion to 16 bits doubles an 8-bit dump and is a left shift") {
    const Scratch s8(kBframes);
    REQUIRE(dump(s8, {"-o", s8.at("a.yuv"), "--raw"}).code == 0);
    REQUIRE(dump(s8, {"-o", s8.at("b.yuv"), "--container", "yuv", "--bitdepth", "16"}).code == 0);
    const Bytes x = read_file(s8.dir / "a.yuv");
    const Bytes y = read_file(s8.dir / "b.yuv");
    REQUIRE(y.size() == 2 * x.size());
    CHECK((y[0] == 0 && y[1] == x[0]));
  }
}

// WI-2.488b acceptance test 2 (#1238, #1315): the one-frame Y4M of ovt_picture_export_plane(plane = -1) is byte for
// byte `ovt dump --frames <i> --container y4m -o` of that frame, both written by the core builder. The seed carries
// no timing, so both headers say F25:1 (#1315 point 1). The PGM of plane 0 is the same luma, big-endian.
TEST_CASE("ovt_picture_export_plane y4m equals ovt dump --frames <i> --container y4m (WI-2.488b AT2)",
          "[cli][dump][export][fast]") {
  const Scratch s(kMain10);
  constexpr int kFrame = 3;
  const Result r = dump(s, {"--frames", std::to_string(kFrame), "--container", "y4m", "-o", s.at("dump.y4m")});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const Bytes want = read_file(s.dir / "dump.y4m");

  ovt_File* file = nullptr;
  REQUIRE(ovt_file_open(s.file.string().c_str(), &file) == OVT_OK);
  ovt_Container* container = nullptr;
  REQUIRE(ovt_container_open(file, &container) == OVT_OK);
  ovt_Stream* stream = nullptr;
  REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
  ovt_Buffer index{nullptr, 0};
  REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
  ovt_buffer_free(&index);
  ovt_Decoder* decoder = nullptr;
  REQUIRE(ovt_decoder_open(stream, 0, &decoder) == OVT_OK);
  ovt_Picture* pic = nullptr;
  REQUIRE(ovt_decoder_frame(decoder, kFrame, &pic) == OVT_OK);
  REQUIRE(pic != nullptr);
  REQUIRE(pic->id.display_index == kFrame);

  REQUIRE(ovt_picture_export_plane(pic, -1, "y4m", s.at("plane.y4m").c_str()) == OVT_OK);
  const Bytes got = read_file(s.dir / "plane.y4m");
  REQUIRE(got.size() == want.size());
  CHECK(got == want);
  const Y4m y = parse_y4m(got, kPixels * 3);
  CHECK(y.header.starts_with("YUV4MPEG2 W96 H64 F25:1 Ip A0:0 C420p10 XCOLORRANGE=LIMITED"));
  REQUIRE(y.frames.size() == 1);

  // AT1 on the same frame: P5, maxval 1023, the luma of the Y4M frame with each 16-bit word byte-swapped.
  REQUIRE(ovt_picture_export_plane(pic, 0, "pgm", s.at("y.pgm").c_str()) == OVT_OK);
  const Bytes pgm = read_file(s.dir / "y.pgm");
  const std::string header = "P5\n96 64\n1023\n";
  REQUIRE(pgm.size() == header.size() + (kPixels * 2));
  CHECK(std::string(pgm.begin(), pgm.begin() + static_cast<std::ptrdiff_t>(header.size())) == header);
  bool same = true;
  for (std::size_t i = 0; i < kPixels * 2; i += 2) {
    same = same && pgm[header.size() + i] == y.frames[0][i + 1] && pgm[header.size() + i + 1] == y.frames[0][i];
  }
  CHECK(same);

  ovt_picture_release(pic);
  ovt_decoder_close(decoder);
  ovt_stream_close(stream);
  ovt_container_close(container);
  ovt_file_close(file);
}

TEST_CASE("ovt dump --frames, --seek, --plane and the JSON manifest", "[cli][dump][fast]") {
  const Scratch s(kMain10);
  SECTION("--frames 3-5 writes three frames in display order") {
    const std::vector<std::string> got = lines(dump(s, {"--md5", "--frames", "3-5", "-f", "text"}).out);
    REQUIRE(got.size() == 4);
    const std::vector<std::string> ref = lines(golden(kMain10));
    CHECK(without_decode_index(got) == std::vector<std::string>{ref[3], ref[4], ref[5], got[3]});
  }
  SECTION("--frames 1,7 unions; every:4") {
    CHECK(lines(dump(s, {"--md5", "--frames", "1", "--frames", "7", "-f", "text"}).out).size() == 3);
    CHECK(lines(dump(s, {"--md5", "--frames", "every:4", "-f", "text"}).out).size() == 4);
  }
  SECTION("--seek 4 is one frame plus timing") {
    const Result r = dump(s, {"--md5", "--seek", "4", "-f", "json"});
    INFO(r.err);
    REQUIRE(r.code == 0);
    const json env = json::parse(r.out);
    const json& out = env.at("result").at("outputs").at(0);
    CHECK(out.at("frames_written") == 1);
    CHECK(out.at("md5").at(0).at("frame").at("display_index") == 4);
    for (const char* k : {"seek_ms", "first_frame_ms", "decode_ms_per_frame", "wall_ms"}) {
      CHECK(env.at("timing").contains(k));
    }
  }
  SECTION("manifest members") {
    const Result r = dump(s, {"-o", s.at("y.yuv"), "--raw", "--plane", "y", "-f", "json"});
    INFO(r.err);
    REQUIRE(r.code == 0);
    CHECK(fs::file_size(s.dir / "y.yuv") == std::uintmax_t{96} * 64 * 2 * kFrames);
    const json m = json::parse(r.out).at("result");
    CHECK(m.at("decoder_id").get<std::string>().starts_with("ffmpeg:hevc"));
    CHECK(m.at("order") == "display");
    CHECK(m.at("crop") == true);
    const json& o = m.at("outputs").at(0);
    CHECK(o.at("container") == "yuv");
    CHECK(o.at("path") == s.at("y.yuv"));
    CHECK(o.at("frames_written") == kFrames);
    CHECK((o.at("width") == 96 && o.at("height") == 64 && o.at("bit_depth") == 10 && o.at("chroma_format") == 1));
    CHECK(!o.contains("md5"));
  }
}

TEST_CASE("ovt dump -o - writes Y4M to stdout and the envelope to stderr; fb manifest", "[cli][dump][fast]") {
  const Scratch s(kMono);
  const Result r = dump(s, {"-o", "-", "--md5", "-f", "text"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  CHECK(r.out.starts_with("YUV4MPEG2 W96 H64 "));
  CHECK(r.out.size() > kFrames * kPixels);
  REQUIRE(r.err.find('\n') == r.err.size() - 1);  // one line
  const json env = json::parse(r.err);
  CHECK(env.at("command") == "dump");
  CHECK(env.at("result").at("outputs").at(0).at("path") == "-");

  const Result fb = dump(s, {"--md5", "-f", "fb"});
  REQUIRE(fb.code == 0);
  CHECK(fb.out.starts_with(std::string_view("OVTFBS\x01\x00", 8)));
}

TEST_CASE("ovt dump usage errors and unavailable stages", "[cli][dump][fast]") {
  const Scratch s(kMain10);
  const auto code_of = [&](std::vector<std::string> extra, const char* code) {
    const Result r = dump(s, std::move(extra));
    CHECK(r.err.find(code) != std::string::npos);
    return r.code;
  };
  CHECK(code_of({}, "CLI-0006") == 2);  // neither -o nor --md5
  CHECK(code_of({"--md5", "--hw", "--sw"}, "CLI-0006") == 2);
  CHECK(code_of({"-o", s.at("o.y4m"), "--plane", "u"}, "CLI-0006") == 2);
  CHECK(code_of({"-o", "-", "-f", "fb"}, "CLI-0006") == 2);
  CHECK(code_of({"--md5", "--bitdepth", "7"}, "CLI-0001") == 2);
  CHECK(code_of({"--md5", "--frames", "12"}, "CLI-0003") == 2);
  CHECK(code_of({"--md5", "--frames", "x-"}, "CLI-0003") == 2);
  CHECK(code_of({"--md5", "-f", "csv"}, "CLI-0002") == 2);
  CHECK(code_of({"--md5", "--stage", "pred"}, "CLI-0012") == 4);
  CHECK(code_of({"--md5", "--plane-stage", "residual"}, "CLI-0012") == 4);
  CHECK(!fs::exists(s.dir / "o.y4m"));
}

// WI-1.132 acceptance test 1, CLI half (chapter 07 §7.6.3 step 0): a Y4M input is decoded by the library's raw path
// without an index. --md5 hashes the generating frame bytes (the sequence MD5 is `ffmpeg -f rawvideo -f md5`'s, which
// cli_dump_md5_y4m_vs_ffmpeg checks against ffmpeg itself), -o writes them back with the input's rate, --seek works.
TEST_CASE("ovt dump of a Y4M: the raw decoder, MD5s of the frame payloads, rate kept", "[cli][dump][raw][fast]") {
  constexpr std::size_t kW = 64;
  constexpr std::size_t kH = 36;
  constexpr std::size_t kFrameBytes = ((kW * kH) + (2 * (kW / 2) * (kH / 2))) * 2;
  constexpr std::size_t kCount = 6;
  Scratch s(kMain10);
  s.file = s.dir / "clip.y4m";
  std::vector<Bytes> payloads;
  {
    std::ofstream f(s.file, std::ios::binary);
    f << "YUV4MPEG2 W64 H36 F30000:1001 Ip A1:1 C420p10 XCOLORRANGE=FULL\n";
    for (std::size_t n = 0; n < kCount; ++n) {
      Bytes b(kFrameBytes);
      for (std::size_t i = 0; i < b.size(); ++i) {
        b[i] = static_cast<std::uint8_t>(((n * 37U) + (i * 11U) + ((i >> 8U) * 5U)) & (i % 2 == 1 ? 0x03U : 0xFFU));
      }
      f << "FRAME\n";
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to an ostream
      f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
      payloads.push_back(std::move(b));
    }
    REQUIRE(f.good());
  }
  const Result r = dump(s, {"--md5", "-f", "json"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json m = json::parse(r.out).at("result");
  CHECK(m.at("decoder_id") == "raw");
  const json& md5 = m.at("outputs").at(0).at("md5");
  REQUIRE(md5.size() == kCount);
  ovt::cli::FrameMd5 hasher;
  for (std::size_t i = 0; i < kCount; ++i) {
    CHECK(md5.at(i).at("md5") == hasher.frame(payloads[i]));
  }
  CHECK(m.at("outputs").at(0).at("sequence_md5") == hasher.sequence());

  REQUIRE(dump(s, {"-o", s.at("o.y4m"), "--seek", "4"}).code == 0);
  const Y4m y = parse_y4m(read_file(s.dir / "o.y4m"), kFrameBytes);
  CHECK(y.header.starts_with("YUV4MPEG2 W64 H36 F30000:1001 "));
  CHECK(y.header.find(" C420p10 ") != std::string::npos);
  REQUIRE(y.frames.size() == 1);  // --seek alone selects one frame (§12.2.6)
  CHECK(y.frames[0] == payloads[4]);
}

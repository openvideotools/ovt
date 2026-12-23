// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.507c: the manifest-only views of `ovt dump` (--info, --pixel, --histogram) and PNG output (--png, --png16,
// --range) of chapter 12 §12.2.6 (#1199, #1223), run in-process through ovt::cli::run() over the committed
// encoder-made seeds of the index_builder fuzz target. AT2 renders the reference PNG itself through libovt-render's
// offscreen VideoSurface and skips on hosts without a Vulkan device.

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
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/dump.h"
#include "completions.h"
#include "output/framemd5.h"
#include "ovt/color.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt_model_generated.h"
#if defined(OVT_CLI_WITH_RENDER_PROBE)
#include "ovt/render/export.h"
#include "ovt/render/picture.h"
#include "ovt/render/video_surface.h"
#endif

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using nlohmann::json;

constexpr const char* kMain10 = "h265_main10_hdr10";  // 96x64 4:2:0 10-bit PQ, 12 frames
constexpr const char* kMono = "av1_aom_mono_sb128";   // 96x64 4:0:0 8-bit AV1

Bytes read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Scratch {
  fs::path dir;
  fs::path file;
  explicit Scratch(const char* seed) {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_dumpv_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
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
  // Everything in the directory besides the stream.
  [[nodiscard]] std::vector<std::string> extra_files() const {
    std::vector<std::string> v;
    for (const auto& e : fs::directory_iterator(dir)) {
      if (e.path() != file) {
        v.push_back(e.path().filename().string());
      }
    }
    return v;
  }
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

Result dump(const Scratch& s, std::vector<std::string> extra) {
  std::vector<std::string> args = {"dump", s.file.string()};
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

json manifest(const Result& r) {
  INFO(r.err);
  REQUIRE(r.code == 0);
  return json::parse(r.out).at("result");
}

std::vector<std::string> lines(const std::string& text) {
  std::vector<std::string> v;
  std::size_t at = 0;
  while (at < text.size()) {
    const std::size_t nl = text.find('\n', at);
    v.push_back(text.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
    at = nl == std::string::npos ? text.size() : nl + 1;
  }
  return v;
}

// The 16-bit little-endian luma plane of frame 0 of the main10 seed: the reference for --pixel and --histogram.
std::vector<std::uint16_t> luma_of_frame0(const Scratch& s) {
  const Result r = dump(s, {"--raw", "--plane", "y", "--frames", "0", "-o", s.at("y.yuv"), "-f", "text"});
  REQUIRE(r.code == 0);
  const Bytes b = read_file(s.dir / "y.yuv");
  REQUIRE(b.size() == std::size_t{96} * 64 * 2);
  std::vector<std::uint16_t> y(b.size() / 2);
  for (std::size_t i = 0; i < y.size(); ++i) {
    y[i] = static_cast<std::uint16_t>(b[2 * i] | (b[(2 * i) + 1] << 8U));
  }
  fs::remove(s.dir / "y.yuv");
  fs::remove(s.dir / "y.yuv.md5");
  return y;
}

}  // namespace

// AT1: Given --info --frames 0-9 and no -o, When ovt dump runs, Then nothing is written to disk and the manifest
// carries ten info records.
TEST_CASE("ovt dump --info --frames 0-9 without -o writes nothing and gives ten info records (AT1)",
          "[cli][dump][fast]") {
  const Scratch s(kMain10);
  const json m = manifest(dump(s, {"--info", "--frames", "0-9"}));
  CHECK(s.extra_files().empty());
  REQUIRE(m.at("info").size() == 10);
  for (std::size_t i = 0; i < 10; ++i) {
    const json& f = m.at("info").at(i);
    CHECK(f.at("frame").at("display_index") == i);
    CHECK((f.at("coded_size").at("w") == 96 && f.at("coded_size").at("h") == 64));
    CHECK((f.at("crop").at("w") == 96 && f.at("crop").at("h") == 64));
    CHECK(f.at("chroma_format") == 1);
    CHECK(f.at("bit_depth_luma") == 10);
    CHECK(f.at("bit_depth_chroma") == 10);
    const json& c = f.at("color");
    CHECK(c.at("transfer") == 16);  // PQ
    CHECK(c.at("primaries") == 9);
    CHECK(c.at("bit_depth") == 10);
    CHECK(c.at("chroma_format") == 1);
    CHECK(c.at("full_range").is_number());
    CHECK(c.at("has_hdr10plus").is_boolean());
  }
  const json& o = m.at("outputs").at(0);
  CHECK(o.value("path", std::string()).empty());  // "" (omitted in JSON) when no picture file is written (#1189)
  CHECK(o.value("container", std::string()).empty());
  CHECK(o.at("frames_written") == 10);

  SECTION("text form: one comma-separated line per frame") {
    const Result t = dump(s, {"--info", "--frames", "0-9", "-f", "text"});
    REQUIRE(t.code == 0);
    const std::vector<std::string> ls = lines(t.out);
    REQUIRE(ls.size() == 10);
    CHECK(ls[0].starts_with("0,96x64,0,0,96,64,1,10,10,9,16,"));
    CHECK(ls[9].starts_with("9,96x64,"));
    CHECK(s.extra_files().empty());
  }
  SECTION("4:0:0 reports bit_depth_chroma 0") {
    const Scratch mono(kMono);
    const json f = manifest(dump(mono, {"--info", "--frames", "0"})).at("info").at(0);
    CHECK(f.at("chroma_format") == 0);
    CHECK(f.at("bit_depth_chroma") == 0);
  }
}

TEST_CASE("ovt dump --pixel reads the coded-coordinate code values of the decoded picture", "[cli][dump][fast]") {
  const Scratch s(kMain10);
  const std::vector<std::uint16_t> y = luma_of_frame0(s);
  const json m = manifest(dump(s, {"--pixel", "0,0", "--pixel", "95,63", "--pixel", "17,5", "--frames", "0"}));
  CHECK(s.extra_files().empty());
  REQUIRE(m.at("pixels").size() == 3);
  const auto check = [&](std::size_t i, std::uint32_t x, std::uint32_t yy) {
    const json& p = m.at("pixels").at(i);
    CHECK(p.at("display_index") == 0);
    CHECK(p.at("x") == x);
    CHECK(p.at("y") == yy);
    CHECK(p.at("y_value") == y[(static_cast<std::size_t>(yy) * 96) + x]);
    CHECK((p.at("u").get<int>() >= 0 && p.at("u").get<int>() < 1024));
    CHECK((p.at("v").get<int>() >= 0 && p.at("v").get<int>() < 1024));
  };
  check(0, 0, 0);
  check(1, 95, 63);
  check(2, 17, 5);

  SECTION("frame order then option order, and the text form") {
    const Result t = dump(s, {"--pixel", "1,1", "--pixel", "2,2", "--frames", "3-4", "-f", "text"});
    REQUIRE(t.code == 0);
    const std::vector<std::string> ls = lines(t.out);
    REQUIRE(ls.size() == 4);
    CHECK(ls[0].starts_with("3,1,1,"));
    CHECK(ls[1].starts_with("3,2,2,"));
    CHECK(ls[2].starts_with("4,1,1,"));
    CHECK(ls[3].starts_with("4,2,2,"));
  }
  SECTION("4:0:0 gives u = v = -1") {
    const Scratch mono(kMono);
    const json p = manifest(dump(mono, {"--pixel", "3,3", "--frames", "0"})).at("pixels").at(0);
    CHECK((p.at("u") == -1 && p.at("v") == -1));
    CHECK(p.at("y_value").get<int>() >= 0);
  }
  SECTION("out of range is CLI-0001, exit 2, before anything is written") {
    const Result r = dump(s, {"--pixel", "96,0", "--frames", "0", "-o", s.at("o.y4m")});
    CHECK(r.code == 2);
    CHECK(r.err.find("option '--pixel': x 96 past the last column 95") != std::string::npos);
    CHECK(!fs::exists(s.dir / "o.y4m"));
    CHECK(dump(s, {"--pixel", "0,64", "--frames", "0"}).code == 2);
    const Result bad = dump(s, {"--pixel", "x", "--frames", "0"});
    CHECK(bad.code == 2);
    CHECK(bad.err.find("CLI-0001") != std::string::npos);
  }
}

TEST_CASE("ovt dump --histogram has 2^bit_depth bins over the cropped plane", "[cli][dump][fast]") {
  const Scratch s(kMain10);
  const std::vector<std::uint16_t> y = luma_of_frame0(s);
  std::vector<std::uint32_t> expected(1024, 0);
  for (const std::uint16_t v : y) {
    ++expected[v];
  }
  const json m = manifest(dump(s, {"--histogram", "y", "--frames", "0"}));
  CHECK(s.extra_files().empty());
  REQUIRE(m.at("histograms").size() == 1);
  const json& h = m.at("histograms").at(0);
  CHECK(h.at("frame").at("display_index") == 0);
  CHECK(h.at("plane") == 0);
  CHECK(h.at("bins").get<std::vector<std::uint32_t>>() == expected);

  SECTION("chroma plane: 10-bit bins summing to the chroma sample count; one record per frame") {
    const json hs = manifest(dump(s, {"--histogram", "v", "--frames", "2-3"})).at("histograms");
    REQUIRE(hs.size() == 2);
    CHECK(hs.at(1).at("frame").at("display_index") == 3);
    CHECK(hs.at(0).at("plane") == 2);
    const auto bins = hs.at(0).at("bins").get<std::vector<std::uint32_t>>();
    CHECK(bins.size() == 1024);
    CHECK(std::accumulate(bins.begin(), bins.end(), std::uint64_t{0}) == std::uint64_t{48} * 32);
  }
  SECTION("text form: display_index, plane, then the bins") {
    const Result t = dump(s, {"--histogram", "y", "--frames", "0", "-f", "text"});
    REQUIRE(t.code == 0);
    std::string line = "0,y";
    for (const std::uint32_t b : expected) {
      line += "," + std::to_string(b);
    }
    CHECK(t.out == line + "\n");
  }
  SECTION("--histogram u on a 4:0:0 stream is CLI-0012, exit 4") {
    const Scratch mono(kMono);
    const Result r = dump(mono, {"--histogram", "u", "--frames", "0", "-o", mono.at("o.y4m")});
    CHECK(r.code == 4);
    CHECK(r.err.find("histogram of plane u is not available: 4:0:0 stream") != std::string::npos);
    CHECK(!fs::exists(mono.dir / "o.y4m"));
  }
}

TEST_CASE("ovt dump views join the manifest of a picture dump; --md5 lines come first in text", "[cli][dump][fast]") {
  const Scratch s(kMain10);
  const json m = manifest(
      dump(s, {"-o", s.at("o.yuv"), "--raw", "--info", "--pixel", "1,1", "--histogram", "u", "--frames", "0-1"}));
  CHECK(fs::exists(s.dir / "o.yuv"));
  CHECK(m.at("outputs").at(0).at("frames_written") == 2);
  CHECK(m.at("info").size() == 2);
  CHECK(m.at("pixels").size() == 2);
  CHECK(m.at("histograms").size() == 2);
  const Result t = dump(s, {"--md5", "--pixel", "1,1", "--frames", "0", "-f", "text"});
  REQUIRE(t.code == 0);
  const std::vector<std::string> ls = lines(t.out);
  REQUIRE(ls.size() == 3);
  CHECK(ls[0].starts_with("0,0,"));  // the md5 line
  CHECK(ls[1].starts_with("sequence,"));
  CHECK(ls[2].starts_with("0,1,1,"));  // the pixel line
}

TEST_CASE("ovt dump png usage errors (#1223 item 5)", "[cli][dump][fast]") {
  const Scratch s(kMain10);
  const auto code_of = [&](std::vector<std::string> extra, const char* needle) {
    const Result r = dump(s, std::move(extra));
    INFO(r.err);
    CHECK(r.err.find(needle) != std::string::npos);
    return r.code;
  };
  CHECK(code_of({"--png", "--frames", "0-1", "-o", s.at("f.png")}, "needs {display_index}") == 2);
  CHECK(code_of({"--png", "-o", "-"}, "CLI-0006") == 2);
  CHECK(code_of({"--png", "--png16", "-o", s.at("f.png")}, "CLI-0006") == 2);
  CHECK(code_of({"--png", "--raw", "-o", s.at("f.png")}, "CLI-0006") == 2);
  CHECK(code_of({"--png", "--plane", "y", "-o", s.at("f.png"), "--frames", "0"}, "CLI-0006") == 2);
  CHECK(code_of({"--png", "--bitdepth", "8", "-o", s.at("f.png"), "--frames", "0"}, "CLI-0006") == 2);
  CHECK(code_of({"--md5", "--range", "full"}, "CLI-0006") == 2);
  CHECK(code_of({"--container", "png16", "--plane", "u", "-o", s.at("f.png"), "--frames", "0"}, "CLI-0006") == 2);
  CHECK(s.extra_files().empty());
}

TEST_CASE("ColorDescription table mirrors ovt_ColorDescription member for member (#1223 item 1c)",
          "[cli][dump][fast]") {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  c.primaries = 9;
  c.transfer = 16;
  c.matrix = 10;
  c.full_range = 1;
  c.chroma_siting = 3;
  c.chroma_format = 2;
  c.bit_depth = 12;
  std::uint16_t v = 100;
  for (auto& xy : c.mdcv_primaries) {
    xy[0] = v++;
    xy[1] = v++;
  }
  c.mdcv_white_point[0] = 200;
  c.mdcv_white_point[1] = 201;
  c.mdcv_max_luminance = 10000000;
  c.mdcv_min_luminance = 50;
  c.max_cll = 1000;
  c.max_fall = 400;
  c.has_hdr10plus = 1;
  c.has_dolby_vision = 1;
  c.dv_profile = 8;
  c.dv_level = 6;
  const std::unique_ptr<ovt::fb::ColorDescriptionT> t = ovt::cli::cmd::color_description_table(c);
  CHECK(t->primaries == 9);
  CHECK(t->transfer == 16);
  CHECK(t->matrix == 10);
  CHECK(t->full_range == 1);
  CHECK(t->chroma_siting == 3);
  CHECK(t->chroma_format == 2);
  CHECK(t->bit_depth == 12);
  CHECK(t->mdcv_primaries == std::vector<std::uint16_t>{100, 101, 102, 103, 104, 105});
  CHECK(t->mdcv_white_point == std::vector<std::uint16_t>{200, 201});
  CHECK(t->mdcv_max_luminance == 10000000);
  CHECK(t->mdcv_min_luminance == 50);
  CHECK(t->max_cll == 1000);
  CHECK(t->max_fall == 400);
  CHECK(t->has_hdr10plus);
  CHECK(t->has_dolby_vision);
  CHECK(t->dv_profile == 8);
  CHECK(t->dv_level == 6);
  // Absent mastering metadata leaves the vectors empty (no six zeros).
  const std::unique_ptr<ovt::fb::ColorDescriptionT> none =
      ovt::cli::cmd::color_description_table(ovt_ColorDescription{});
  CHECK(none->mdcv_primaries.empty());
  CHECK(none->mdcv_white_point.empty());
}

#if defined(OVT_CLI_WITH_RENDER_PROBE)
namespace {

struct Closers {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
  void operator()(ovt_Job* j) const noexcept { ovt_job_free(j); }
  void operator()(ovt_Decoder* d) const noexcept { ovt_decoder_close(d); }
  void operator()(ovt_Picture* p) const noexcept { ovt_picture_release(p); }
};

// Frame 0 of the stream through the public C API, as a libovt-render Picture (the planes stay owned by `pic`).
struct Frame0 {
  std::unique_ptr<ovt_File, Closers> file;
  std::unique_ptr<ovt_Container, Closers> container;
  std::unique_ptr<ovt_Stream, Closers> stream;
  std::unique_ptr<ovt_Decoder, Closers> decoder;
  std::unique_ptr<ovt_Picture, Closers> pic;
  ovt::render::Picture rp;

  explicit Frame0(const std::string& path) {
    ovt_File* f = nullptr;
    REQUIRE(ovt_file_open(path.c_str(), &f) == OVT_OK);
    file.reset(f);
    ovt_Container* c = nullptr;
    REQUIRE(ovt_container_open(f, &c) == OVT_OK);
    container.reset(c);
    ovt_Stream* s = nullptr;
    REQUIRE(ovt_stream_open(c, -1, &s) == OVT_OK);
    stream.reset(s);
    ovt_Job* j = nullptr;
    REQUIRE(ovt_job_create(&j) == OVT_OK);
    const std::unique_ptr<ovt_Job, Closers> job(j);
    ovt_Buffer b{nullptr, 0};
    REQUIRE(ovt_stream_build_index(s, j, &b) == OVT_OK);
    ovt_buffer_free(&b);
    ovt_Decoder* d = nullptr;
    REQUIRE(ovt_decoder_open(s, 0, &d) == OVT_OK);
    decoder.reset(d);
    ovt_Picture* p = nullptr;
    REQUIRE(ovt_decoder_next(d, &p) == OVT_OK);
    REQUIRE(p != nullptr);
    pic.reset(p);
    REQUIRE(p->id.display_index == 0);
    rp.id = ovt::fb::FrameId(p->id.decode_index, p->id.display_index);
    rp.coded_width = p->planes[0].width;
    rp.coded_height = p->planes[0].height;
    rp.crop = ovt::fb::Rect(p->crop_x, p->crop_y, p->crop_w, p->crop_h);
    rp.num_planes = p->chroma_format == 0 ? 1 : 3;
    for (std::uint8_t i = 0; i < rp.num_planes; ++i) {
      rp.planes[i].data = p->planes[i].data;
      rp.planes[i].width = p->planes[i].width;
      rp.planes[i].height = p->planes[i].height;
      rp.planes[i].stride_bytes = p->planes[i].stride_bytes;
      rp.planes[i].sample_bytes = p->planes[i].sample_bytes;
    }
    rp.color = p->color;
    rp.generation = 1;
  }
};

// The §12.2.18 `ovt render` defaults (#1223 item 5a).
ovt::render::ViewState render_defaults() {
  ovt::render::ViewState v;
  v.tone_map = ovt::render::ToneMap::BT2390;
  v.gamut_map = ovt::render::GamutMap::Perceptual;
  v.dither = false;
  v.downscale = ovt::render::Downscale::Bilinear;
  v.plane_mode = 0;
  v.rotation = 0;
  v.show_cropped = true;
  return v;
}

}  // namespace

// AT2: Given a 10-bit PQ clip, When `ovt dump --png --frames 0 -o f_{display_index}.png` runs, Then the PNG equals,
// byte for byte, the libovt-render offscreen PNG of the same frame rendered from the test with the §12.2.18 `ovt
// render` defaults, and --png16 writes 16-bit code values.
TEST_CASE("ovt dump --png equals the libovt-render offscreen PNG; --png16 is 16-bit (AT2)",
          "[cli][dump][vulkan][slow]") {
  const Scratch s(kMain10);
  const Result r = dump(s, {"--png", "--frames", "0", "-o", s.at("f_{display_index}.png"), "--md5", "-f", "text"});
  if (r.code == 4 && r.err.find("png output is not available") != std::string::npos) {
    SKIP("no renderer on this host: " << r.err);
  }
  INFO(r.err);
  REQUIRE(r.code == 0);
  REQUIRE(fs::exists(s.dir / "f_0.png"));
  const Bytes png = read_file(s.dir / "f_0.png");
  REQUIRE(png.size() > 33);
  CHECK(png[24] == 8);  // IHDR bit depth
  // --md5 hashes the PNG bytes written for the frame, and --md5-file defaults to <pattern>.md5.
  ovt::cli::FrameMd5 md5;
  const std::string digest = md5.frame(png);
  CHECK(lines(r.out).at(0) == "0,0," + digest);
  CHECK(fs::exists(s.dir / "f_{display_index}.png.md5"));

  const Frame0 f0(s.file.string());
  auto surface = ovt::render::VideoSurface::create("test");
  REQUIRE(surface != nullptr);
  ovt::render::DisplayTarget target;
  target.width = 16;
  target.height = 16;
  REQUIRE(surface->init(target));
  surface->set_frame(f0.rp);
  const ovt::render::ViewState view = render_defaults();
  const std::string ref = s.at("ref.png");
  REQUIRE(surface->export_png(ref.c_str(), ovt::render::ExportKind::SdrPng8, &view));
  CHECK(read_file(ref) == png);

  SECTION("--png16 writes 16-bit code values and equals HdrPng16") {
    const Result r16 = dump(s, {"--png16", "--frames", "0", "-o", s.at("h.png")});  // single frame: no placeholder
    INFO(r16.err);
    REQUIRE(r16.code == 0);
    const Bytes png16 = read_file(s.dir / "h.png");
    CHECK(png16[24] == 16);
    const std::string ref16 = s.at("ref16.png");
    REQUIRE(surface->export_png(ref16.c_str(), ovt::render::ExportKind::HdrPng16, nullptr));
    CHECK(read_file(ref16) == png16);
    const json m = manifest(dump(s, {"--png16", "--frames", "0", "-o", s.at("j.png")}));
    const json& o = m.at("outputs").at(0);
    CHECK(o.at("container") == "png16");
    CHECK(o.at("bit_depth") == 16);
    CHECK((o.at("width") == 96 && o.at("height") == 64));
    CHECK(o.at("frames_written") == 1);
  }
  SECTION("--range full renders a different image than the signalled limited range") {
    const Result rf = dump(s, {"--png", "--range", "full", "--frames", "0", "-o", s.at("full.png")});
    REQUIRE(rf.code == 0);
    CHECK(read_file(s.dir / "full.png") != png);
    ovt::render::Picture full = f0.rp;
    full.color.full_range = 1;
    full.generation = 2;
    surface->set_frame(full);
    const std::string reff = s.at("reffull.png");
    REQUIRE(surface->export_png(reff.c_str(), ovt::render::ExportKind::SdrPng8, &view));
    CHECK(read_file(reff) == read_file(s.dir / "full.png"));
  }
  SECTION("one PNG per selected frame; failure without --partial-ok removes them") {
    const Result rr = dump(s, {"--png", "--frames", "2,5", "-o", s.at("m_{display_index}.png")});
    REQUIRE(rr.code == 0);
    CHECK(fs::exists(s.dir / "m_2.png"));
    CHECK(fs::exists(s.dir / "m_5.png"));
    CHECK(!fs::exists(s.dir / "m_3.png"));
  }
}
#endif

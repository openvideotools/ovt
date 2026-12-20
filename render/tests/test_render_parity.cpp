// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.575 (chapter 14 §14.4.15): libplacebo / mpv render parity and measure() parity. Each case decodes a real
// frame (OVT_PLAYBACK_SOFTWARE), exports it with export_png() and compares it with the mpv capture committed under
// tests/golden/render/ by ΔE_ITP (delta_e_itp.h): SdrPng8 p99 <= 1.0 and mean <= 0.3, HdrPng16 p99 <= 0.5.
// OVT_PARITY_OUT=<dir> keeps the exports for tools/imgdiff.py. A libplacebo of another major than the references'
// fails instead of widening tolerances.

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <libplacebo/config.h>
#include <libplacebo/vulkan.h>
#include <lodepng.h>

#include "delta_e_itp.h"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/render/video_surface.h"
#include "ovt/status.h"
#include "render_test_support.h"
#include "test_support/corpus.h"

namespace {

namespace fs = std::filesystem;
using ovt::render::ExportKind;
using ovt::render::GamutMap;
using ovt::render::Measurements;
using ovt::render::ToneMap;
using ovt::render::ViewState;
using ovt::render::test::ItpStats;
using ovt::render::test::SdrTransfer;
using ovt::render::test::surface_or_skip;

const fs::path kGoldenDir = OVT_RENDER_GOLDEN_DIR;
const fs::path kPatternsDir = OVT_PATTERNS_DIR;

nlohmann::json read_json(const fs::path& path) {
  std::ifstream in(path);
  INFO(path.string());
  REQUIRE(in.good());
  return nlohmann::json::parse(in);
}

void check(ovt_status status, const char* what) {
  INFO(what << " -> status " << static_cast<int>(status));
  REQUIRE(status == OVT_OK);
}

// A decoded frame and the render::Picture that points into its planes (valid while this object lives).
class DecodedFrame {
 public:
  DecodedFrame(const fs::path& path, int display_index) {
    check(ovt_file_open(path.string().c_str(), &file_), "ovt_file_open");
    check(ovt_container_open(file_, &container_), "ovt_container_open");
    check(ovt_stream_open(container_, 0, &stream_), "ovt_stream_open");
    ovt_Buffer index{nullptr, 0};
    check(ovt_stream_build_index(stream_, nullptr, &index), "ovt_stream_build_index");
    delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the test links the module objects
    check(ovt_decoder_open(stream_, OVT_PLAYBACK_SOFTWARE, &decoder_), "ovt_decoder_open");
    check(ovt_decoder_frame(decoder_, display_index, &picture_), "ovt_decoder_frame");
    REQUIRE(picture_ != nullptr);
    REQUIRE(picture_->id.display_index == display_index);
    REQUIRE(picture_->hw_decoded == 0);

    pic.id = ovt::fb::FrameId(picture_->id.decode_index, picture_->id.display_index);
    pic.coded_width = picture_->planes[0].width;
    pic.coded_height = picture_->planes[0].height;
    pic.color = picture_->color;
    pic.color.chroma_format = picture_->chroma_format;
    if (pic.color.bit_depth == 0) {
      pic.color.bit_depth = picture_->planes[0].bit_depth;
    }
    pic.num_planes = picture_->chroma_format == 0 ? 1 : 3;
    for (uint8_t i = 0; i < pic.num_planes; ++i) {
      const ovt_PlaneView& src = picture_->planes[i];
      pic.planes[i].data = src.data;
      pic.planes[i].width = src.width;
      pic.planes[i].height = src.height;
      pic.planes[i].stride_bytes = src.stride_bytes;
      pic.planes[i].sample_bytes = src.sample_bytes;
    }
    if (picture_->crop_w > 0 && picture_->crop_h > 0) {
      pic.crop = ovt::fb::Rect(picture_->crop_x, picture_->crop_y, picture_->crop_w, picture_->crop_h);
    }
    pic.generation = 1;
  }
  ~DecodedFrame() {
    ovt_picture_release(picture_);
    ovt_decoder_close(decoder_);
    ovt_stream_close(stream_);
    ovt_container_close(container_);
    ovt_file_close(file_);
  }
  DecodedFrame(const DecodedFrame&) = delete;
  DecodedFrame& operator=(const DecodedFrame&) = delete;
  DecodedFrame(DecodedFrame&&) = delete;
  DecodedFrame& operator=(DecodedFrame&&) = delete;

  ovt::render::Picture pic;

 private:
  ovt_File* file_ = nullptr;
  ovt_Container* container_ = nullptr;
  ovt_Stream* stream_ = nullptr;
  ovt_Decoder* decoder_ = nullptr;
  ovt_Picture* picture_ = nullptr;
};

struct Image {
  unsigned width = 0;
  unsigned height = 0;
  int depth = 8;
  SdrTransfer sdr = SdrTransfer::Bt1886;
  std::vector<uint16_t> rgb;  // interleaved R, G, B
};

// lodepng decode to interleaved RGB (alpha dropped) at the file's bit depth. The 8-bit transfer follows imgdiff.py:
// sRGB when the PNG carries an sRGB chunk or a cICP transfer of 13, else BT.1886.
// §14.4.15 (#1116): §14.4.15 says BT.1886 for every 8-bit input; SdrPng8 and the mpv capture are both sRGB.
Image read_png_rgb(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  const std::vector<unsigned char> png{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  LodePNGState state;
  lodepng_state_init(&state);
  unsigned w = 0;
  unsigned h = 0;
  REQUIRE(lodepng_inspect(&w, &h, &state, png.data(), png.size()) == 0);
  Image img;
  img.depth = state.info_png.color.bitdepth == 16 ? 16 : 8;
  state.info_raw.colortype = LCT_RGB;
  state.info_raw.bitdepth = static_cast<unsigned>(img.depth);
  unsigned char* out = nullptr;
  const unsigned err = lodepng_decode(&out, &img.width, &img.height, &state, png.data(), png.size());
  const std::unique_ptr<unsigned char, void (*)(void*)> owned(out, &std::free);
  const bool srgb = state.info_png.srgb_defined != 0 ||
                    (state.info_png.cicp_defined != 0 && state.info_png.cicp_transfer_function == 13);
  lodepng_state_cleanup(&state);
  INFO(path.string() << ": " << lodepng_error_text(err));
  REQUIRE(err == 0);
  img.sdr = srgb ? SdrTransfer::Srgb : SdrTransfer::Bt1886;
  const size_t n = size_t{img.width} * img.height * 3;
  const std::span<const unsigned char> raw(out, n * (img.depth == 16 ? 2U : 1U));
  img.rgb.resize(n);
  for (size_t i = 0; i < n; ++i) {
    img.rgb[i] = img.depth == 16 ? static_cast<uint16_t>((raw[2 * i] << 8U) | raw[(2 * i) + 1]) : raw[i];
  }
  return img;
}

// The rectangle [x, y, w, h] of `img`.
Image crop_image(const Image& img, const std::array<unsigned, 4>& r) {
  REQUIRE(r[0] + r[2] <= img.width);
  REQUIRE(r[1] + r[3] <= img.height);
  Image out = img;
  out.width = r[2];
  out.height = r[3];
  out.rgb.clear();
  for (unsigned y = r[1]; y < r[1] + r[3]; ++y) {
    const auto row = img.rgb.begin() + static_cast<std::ptrdiff_t>(((size_t{y} * img.width) + r[0]) * 3);
    out.rgb.insert(out.rgb.end(), row, row + static_cast<std::ptrdiff_t>(size_t{r[2]} * 3));
  }
  return out;
}

ItpStats compare(const Image& ovt, const Image& ref) {
  REQUIRE(ovt.width == ref.width);
  REQUIRE(ovt.height == ref.height);
  return ovt::render::test::delta_e_itp(std::span<const uint16_t>(ovt.rgb), 3, ovt.depth, ovt.sdr,
                                        std::span<const uint16_t>(ref.rgb), 3, ref.depth, ref.sdr);
}

struct Case {
  std::string golden;  // tests/golden/render/<golden>
  fs::path input;
  int frame = 0;
  bool hdr = false;
  bool device_bound = false;  // spatially varying frame: the reference holds only on its capture device (#1160)
};

ViewState parity_view(const DecodedFrame& f, bool hdr) {
  ViewState view;
  view.zoom = 1.0;
  view.pan_x = f.pic.coded_width / 2.0;
  view.pan_y = f.pic.coded_height / 2.0;
  view.tone_map = hdr ? ToneMap::Clip : ToneMap::BT2390;  // §14.4.15; HdrPng16 forces pass-through anyway (§10.8)
  view.gamut_map = GamutMap::Perceptual;
  view.dither = false;
  view.chroma_upscale = ovt::render::ChromaUpscale::Bilinear;
  view.downscale = ovt::render::Downscale::Bilinear;
  return view;
}

fs::path export_dir() {
  const char* env = std::getenv("OVT_PARITY_OUT");  // NOLINT(concurrency-mt-unsafe): read once per case
  if (env != nullptr && *env != '\0') {
    fs::create_directories(env);
    return env;
  }
  return fs::temp_directory_path();
}

// The libplacebo major the references were made with must be the one OVT renders with (§14.4.15).
nlohmann::json require_reference_major() {
  nlohmann::json idx = read_json(kGoldenDir / "render-parity.json");
  INFO("references made with libplacebo " << idx.at("libplacebo").get<std::string>() << ", OVT links major "
                                          << PL_MAJOR_VER << ": regenerate them with tools/goldens/gen_render.py");
  REQUIRE(idx.at("libplacebo_major").get<int>() == PL_MAJOR_VER);
  return idx;
}

// The Vulkan device libplacebo picks for the surface (the same pl_vulkan_create choice as video_surface_impl.cpp).
std::string render_device() {
  struct pl_vulkan_params params = pl_vulkan_default_params;
  params.allow_software = true;
  pl_vulkan vk = pl_vulkan_create(nullptr, &params);
  if (vk == nullptr) {
    return {};
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): vkGetInstanceProcAddr returns a generic pointer
  const auto props_fn = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      vk->get_proc_addr(vk->instance, "vkGetPhysicalDeviceProperties"));
  VkPhysicalDeviceProperties props{};
  props_fn(vk->phys_device, &props);
  pl_vulkan_destroy(&vk);
  return {static_cast<const char*>(props.deviceName)};
}

// §14.4.15 (#1160): texture-filter precision differs between Vulkan implementations, so a device-bound case uses the
// committed reference only on the device recorded in render-parity.json; elsewhere it compares with the mpv capture
// made on this machine (tests/oracles/mpv_capture.py) in OVT_PARITY_MPV_DIR, or skips. Thresholds never change.
fs::path reference_for(const Case& c, const nlohmann::json& idx, bool& use_crop) {
  use_crop = idx.at("goldens").at(c.golden).contains("crop");
  const std::string device = render_device();
  if (!c.device_bound || device == idx.at("vulkan_device").get<std::string>()) {
    return kGoldenDir / c.golden;
  }
  const char* dir = std::getenv("OVT_PARITY_MPV_DIR");  // NOLINT(concurrency-mt-unsafe): read once per case
  if (dir == nullptr || *dir == '\0') {
    SKIP("references were captured on '" << idx.at("vulkan_device").get<std::string>() << "', this device is '"
                                         << device << "': set OVT_PARITY_MPV_DIR to same-device mpv captures (#1160)");
  }
  use_crop = false;  // mpv_capture.py writes the whole frame
  return fs::path(dir) / c.golden;
}

ItpStats run_case(const Case& c) {
  const nlohmann::json idx = require_reference_major();
  const nlohmann::json entry = idx.at("goldens").at(c.golden);
  bool use_crop = false;
  const fs::path ref_path = reference_for(c, idx, use_crop);
  const DecodedFrame frame(c.input, c.frame);
  auto surface = surface_or_skip(64, 64);
  surface->set_frame(frame.pic);
  REQUIRE(std::string(surface->last_error()).empty());
  const ViewState view = parity_view(frame, c.hdr);
  const fs::path out = export_dir() / (c.golden.substr(0, c.golden.size() - 4) + ".ovt.png");
  REQUIRE(surface->export_png(out.string().c_str(), c.hdr ? ExportKind::HdrPng16 : ExportKind::SdrPng8, &view));
  INFO("export: " << surface->last_error());
  Image ovt_img = read_png_rgb(out);
  const Image ref = read_png_rgb(ref_path);
  CHECK(ovt_img.depth == (c.hdr ? 16 : 8));
  CHECK(ref.depth == ovt_img.depth);
  CHECK(ovt_img.width == entry.at("width").get<unsigned>());  // the full frame mpv captured
  CHECK(ovt_img.height == entry.at("height").get<unsigned>());
  // §14.4.15 (#1117): a reference over the 2 MB golden cap keeps only this rectangle of the capture.
  if (use_crop) {
    ovt_img = crop_image(ovt_img, entry.at("crop").get<std::array<unsigned, 4>>());
  }
  const ItpStats s = compare(ovt_img, ref);
  if (std::getenv("OVT_PARITY_OUT") == nullptr) {  // NOLINT(concurrency-mt-unsafe)
    fs::remove(out);
  }
  UNSCOPED_INFO(c.golden << ": mean dE_ITP " << s.mean << ", p99 " << s.p99 << ", max " << s.max);
  return s;
}

void check_sdr(const ItpStats& s) {
  CHECK(s.p99 <= 1.0);
  CHECK(s.mean <= 0.3);
}

void check_hdr(const ItpStats& s) {
  CHECK(s.p99 <= 0.5);
}

// tests/oracles/normalize/nits_reference.py writes a `scores` document: frames[0].<key>.
double first_frame_value(const nlohmann::json& doc, const char* key) {
  REQUIRE(doc.contains("frames"));
  REQUIRE_FALSE(doc.at("frames").empty());
  return doc.at("frames").at(0).at(key).get<double>();
}

bool same_frame(const ovt::fb::FrameId& a, const ovt::fb::FrameId& b) {
  return a.decode_index() == b.decode_index() && a.display_index() == b.display_index();
}

}  // namespace

// WI-1.412 AT2 (issue #637): the SdrPng8 export of pq_patches_1000 with BT.2390 against the mpv reference.
TEST_CASE("render_test_parity: SdrPng8 of pq_patches_1000 f0 matches mpv (WI-1.412 AT2)",
          "[fast][render][vulkan][parity]") {
  check_sdr(run_case({"syn_pat_pq_patches_1000_f0_sdr.png", kPatternsDir / "pq_patches_1000.mp4", 0, false}));
}

TEST_CASE("render_test_parity: HdrPng16 of pq_patches_1000 f0 matches mpv", "[fast][render][vulkan][parity]") {
  check_hdr(run_case({"syn_pat_pq_patches_1000_f0_hdr.png", kPatternsDir / "pq_patches_1000.mp4", 0, true}));
}

TEST_CASE("render_test_parity: AT1 syn_h265_main10_pq_hdr f10 SDR target matches mpv",
          "[render][vulkan][parity][needs-corpus]") {
  const fs::path in = ovt::test::corpus_or_skip("syn_h265_main10_pq_hdr");
  check_sdr(run_case({"syn_h265_main10_pq_hdr_f10_sdr.png", in, 10, false, true}));
}

TEST_CASE("render_test_parity: AT2 syn_h265_main10_pq_hdr f10 HDR (PQ) target matches mpv",
          "[render][vulkan][parity][needs-corpus]") {
  const fs::path in = ovt::test::corpus_or_skip("syn_h265_main10_pq_hdr");
  check_hdr(run_case({"syn_h265_main10_pq_hdr_f10_hdr.png", in, 10, true, true}));
}

// AT3: Given syn_pat_pq_patches_1000 frame 0, When measure() runs, Then MaxCLL and FALL are within 1 % of
// tests/oracles/normalize/nits_reference.py (its output for the committed pattern is the golden JSON).
TEST_CASE("render_test_parity: AT3 measure() of pq_patches_1000 f0 within 1 % of nits_reference.py",
          "[fast][render][vulkan][parity]") {
  const nlohmann::json ref = read_json(kGoldenDir / "syn_pat_pq_patches_1000_f0.nits.json");
  const double max_cll = first_frame_value(ref, "max_cll_nits");
  const double fall = first_frame_value(ref, "fall_nits");

  const DecodedFrame frame(kPatternsDir / "pq_patches_1000.mp4", 0);
  auto surface = surface_or_skip(16, 16);
  surface->set_frame(frame.pic);
  REQUIRE(std::string(surface->last_error()).empty());
  const ViewState view = parity_view(frame, true);

  // §10.7.9: measure() asks, render() measures, measure() returns once the readback for this frame is back.
  static_cast<void>(surface->measure());
  surface->render(view);
  REQUIRE(std::string(surface->last_error()).empty());
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  Measurements m = surface->measure();
  while (!(m.valid && same_frame(m.measured_frame, frame.pic.id)) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    m = surface->measure();
  }
  REQUIRE(m.valid);
  REQUIRE(same_frame(m.measured_frame, frame.pic.id));
  INFO("OVT MaxCLL " << m.max_cll_nits << " FALL " << m.fall_nits << "; reference " << max_cll << " / " << fall);
  CHECK(std::abs(static_cast<double>(m.max_cll_nits) - max_cll) <= 0.01 * max_cll);
  CHECK(std::abs(static_cast<double>(m.fall_nits) - fall) <= 0.01 * fall);
}

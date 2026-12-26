// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.433 (chapter 10 §10.11): the SDF glyph atlas, block labels (§10.5.5) and sample-value text (R-ZOOM-3,
// §10.6.2), drawn as overlay pass 11 (§10.5.6). Image goldens in tests/golden/render/ (OVT_UPDATE_GOLDEN=1 rewrites
// them, never on CI).

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "fonts/dejavu_sans_mono_sdf.h"
#include "overlay/label_text.h"
#include "overlay/overlay_set_impl.h"
#include "overlay/pass_labels.h"
#include "ovt/render/overlay_set.h"
#include "ovt/render/video_surface.h"
#include "ovt_model_generated.h"
#include "png_io.h"
#include "render_test_support.h"
#include "surface/output_download.h"

namespace {

namespace fb = ovt::fb;
using ovt::render::LabelContent;
using ovt::render::OverlayBuilder;
using ovt::render::OverlayConfig;
using ovt::render::OverlayLayer;
using ovt::render::VideoSurface;
using ovt::render::ViewState;
using ovt::render::detail::GlyphInstance;
using ovt::render::detail::LabelCodec;
using ovt::render::detail::LabelGeometry;
using ovt::render::detail::OutputPixels;
using ovt::render::test::OwnedPicture;
using ovt::render::test::RgbImage;
using ovt::render::test::surface_or_skip;

// A 32 x 32 HEVC-like picture: CTU 0 splits into three 16 x 16 CUs (ids 1-3) and a fourth (id 4) that splits into
// four 8 x 8 CUs (ids 5-8). Seven leaves; QP 20 + 4 x leaf rank.
constexpr int kPic = 32;
constexpr std::array<std::array<int, 4>, 9> kRects = {{{0, 0, 32, 32},
                                                       {0, 0, 16, 16},
                                                       {16, 0, 16, 16},
                                                       {0, 16, 16, 16},
                                                       {16, 16, 16, 16},
                                                       {16, 16, 8, 8},
                                                       {24, 16, 8, 8},
                                                       {16, 24, 8, 8},
                                                       {24, 24, 8, 8}}};
constexpr std::array<int, 9> kQp = {0, 20, 24, 28, 0, 32, 36, 40, 51};

uint32_t leaf_at(int x, int y) {
  for (uint32_t id = 8; id > 0; --id) {
    const auto& r = kRects.at(id);
    if (id != 4 && x >= r[0] && y >= r[1] && x < r[0] + r[2] && y < r[1] + r[3]) {
      return id;
    }
  }
  return 0;
}

std::unique_ptr<fb::CellGridT> make_labels_grid() {
  auto grid = std::make_unique<fb::CellGridT>();
  grid->cells_w = kPic / 4;
  grid->cells_h = kPic / 4;
  for (int cy = 0; cy < kPic / 4; ++cy) {
    for (int cx = 0; cx < kPic / 4; ++cx) {
      const uint32_t id = leaf_at(cx * 4, cy * 4);
      const bool intra = id == 3;
      grid->block_id.push_back(id);
      grid->qp.push_back(static_cast<int16_t>(kQp.at(id)));
      grid->pred.push_back(static_cast<uint8_t>(intra ? fb::PredKind::Intra : fb::PredKind::Inter));
      grid->intra_mode_y.push_back(static_cast<int16_t>(intra ? 26 : -1));
      grid->tx_type.push_back(static_cast<uint8_t>(intra ? 1 : 0));
      grid->ref0.push_back(static_cast<int8_t>(intra ? -1 : 0));
      grid->ref1.push_back(static_cast<int8_t>(id == 2 ? 1 : -1));
    }
  }
  return grid;
}

std::vector<uint8_t> make_labels_fixture() {
  auto fa = std::make_unique<fb::FrameAnalysisT>();
  fa->schema_version = 1;
  fa->plugin_id = "ovt.plugin.hm";
  fa->grid = make_labels_grid();
  for (uint32_t id = 0; id < kRects.size(); ++id) {
    auto b = std::make_unique<fb::BlockT>();
    b->id = id;
    b->parent = id == 0 ? -1 : (id <= 4 ? 0 : 4);
    if (id == 0) {
      b->children = {1, 2, 3, 4};
    } else if (id == 4) {
      b->children = {5, 6, 7, 8};
    }
    b->kind = id == 0 ? fb::BlockKind::CTU : fb::BlockKind::CU;
    const auto& r = kRects.at(id);
    b->rect = std::make_unique<fb::Rect>(r[0], r[1], r[2], r[3]);
    b->pred = id == 3 ? fb::PredKind::Intra : fb::PredKind::Inter;
    b->qp = static_cast<int16_t>(kQp.at(id));
    b->bits_x8 = 8 * 312;
    b->ext_type = "HevcCu";
    fa->blocks.push_back(std::move(b));
  }
  const auto add_mv = [&](uint32_t block, uint8_t list, int16_t x, int16_t y) {
    auto mv = std::make_unique<fb::MotionVectorT>();
    mv->block_id = block;
    mv->list = list;
    mv->mv_x = x;
    mv->mv_y = y;
    fa->mvs.push_back(std::move(mv));
  };
  add_mv(1, 0, -48, 12);  // 1/16 units: (-12, +3) in quarter samples
  add_mv(2, 0, 16, 0);
  add_mv(2, 1, -4, -8);  // floor(-4 / 4) = -1, floor(-8 / 4) = -2
  flatbuffers::FlatBufferBuilder fbb;
  fb::FinishFrameAnalysisBuffer(fbb, fb::FrameAnalysis::Pack(fbb, fa.get()));
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

constexpr uint32_t kLabels = static_cast<uint32_t>(OverlayLayer::Labels);

std::unique_ptr<ovt::render::OverlaySet> build_labels(VideoSurface* surface, LabelContent content) {
  const std::vector<uint8_t> fa = make_labels_fixture();
  OverlayConfig cfg;
  cfg.layers = kLabels;
  cfg.label = content;
  // OverlayBuilder only keeps the surface reference; the CPU build never touches it.
  std::unique_ptr<VideoSurface> dummy;
  if (surface == nullptr) {
    dummy = VideoSurface::create("labels-cpu");
    surface = dummy.get();
  }
  OverlayBuilder builder(*surface);
  auto set = builder.build(fa.data(), fa.size(), cfg);
  REQUIRE(set != nullptr);
  return set;
}

std::vector<std::string> texts(const ovt::render::OverlaySet& set) {
  std::vector<std::string> out;
  out.reserve(set.block_labels.size());
  for (const auto& l : set.block_labels) {
    out.push_back(l.text);
  }
  return out;
}

LabelGeometry geometry(float zoom, float w, float h) {
  LabelGeometry g;
  g.viewport_w = w;
  g.viewport_h = h;
  g.zoom = zoom;
  g.pan_x = kPic / 2.0F;
  g.pan_y = kPic / 2.0F;
  const float half = kPic * zoom / 2.0F;
  g.clip = {(w / 2.0F) - half, (h / 2.0F) - half, (w / 2.0F) + half, (h / 2.0F) + half};
  return g;
}

// §10.9.2 item 4 tolerance, as test_overlay_layer.cpp (SPEC-ASSUMPTION(#469)).
void check_golden(const OutputPixels& px, const std::string& name) {
  RgbImage actual;
  actual.width = px.width;
  actual.height = px.height;
  for (size_t i = 0; i + 3 < px.bytes.size(); i += 4) {
    actual.rgb.insert(actual.rgb.end(), px.bytes.begin() + static_cast<std::ptrdiff_t>(i),
                      px.bytes.begin() + static_cast<std::ptrdiff_t>(i + 3));
  }
  const std::string golden = std::string(OVT_RENDER_GOLDEN_DIR) + "/" + name;
  const char* update = std::getenv("OVT_UPDATE_GOLDEN");  // NOLINT(concurrency-mt-unsafe): test setup
  const char* ci = std::getenv("CI");                     // NOLINT(concurrency-mt-unsafe)
  if (update != nullptr && std::string(update) == "1" && (ci == nullptr || std::string(ci).empty())) {
    REQUIRE(ovt::render::test::write_png(golden, actual));
    WARN("rewrote golden " << golden);
    return;
  }
  const std::optional<RgbImage> read = ovt::render::test::read_png(golden);
  REQUIRE(read.has_value());
  const RgbImage expected = read.value_or(RgbImage{});
  REQUIRE(expected.width == actual.width);
  REQUIRE(expected.height == actual.height);
  size_t differing = 0;
  for (size_t p = 0; p < actual.rgb.size(); p += 3) {
    for (size_t c = 0; c < 3; ++c) {
      if (std::abs(int{actual.rgb.at(p + c)} - int{expected.rgb.at(p + c)}) > 2) {
        ++differing;
        break;
      }
    }
  }
  const size_t pixels = actual.rgb.size() / 3;
  if (differing * 1000 > pixels) {
    const std::string out = name.substr(0, name.size() - 4) + ".actual.png";
    static_cast<void>(ovt::render::test::write_png(out, actual));
    FAIL(differing << " of " << pixels << " pixels differ from " << golden << "; this render: " << out);
  }
}

// An 8-bit 4:2:0 picture whose luma steps through dark and light values (both text colours of R-ZOOM-3).
OwnedPicture ramp_picture(uint8_t bit_depth, uint8_t sample_bytes) {
  OwnedPicture op(kPic, kPic, bit_depth, 1, sample_bytes);
  const uint32_t max = (1U << bit_depth) - 1U;
  for (uint32_t y = 0; y < kPic; ++y) {
    for (uint32_t x = 0; x < kPic; ++x) {
      op.set(0, x, y, ((x * 37U) + (y * 101U)) % (max + 1U));
    }
  }
  for (uint8_t p = 1; p < 3; ++p) {
    for (uint32_t y = 0; y < kPic / 2; ++y) {
      for (uint32_t x = 0; x < kPic / 2; ++x) {
        op.set(p, x, y, p == 1 ? (x * 16U) % (max + 1U) : max - ((y * 16U) % (max + 1U)));
      }
    }
  }
  op.pic.generation = 1;
  return op;
}

OutputPixels render(VideoSurface& surface, const ViewState& view) {
  surface.render(view);
  REQUIRE(std::string(surface.last_error()).empty());
  OutputPixels px;
  REQUIRE(ovt::render::detail::download_output(surface, px));
  return px;
}

ViewState centred(double zoom) {
  ViewState v;
  v.zoom = zoom;
  v.pan_x = kPic / 2.0;
  v.pan_y = kPic / 2.0;
  v.dither = false;
  return v;
}

}  // namespace

TEST_CASE("render_test_labels: atlas layout (§10.5.1)", "[fast][render][overlay]") {
  namespace font = ovt::render::fonts;
  CHECK(font::kSdfFontPx == 48);
  CHECK(font::kSdfSpread == 8);
  CHECK(font::kSdfAtlasWidth == 1024);
  CHECK(font::kSdfGlyphCount == 95 + 6);
  CHECK(font::kSdfAtlas.size() == size_t{font::kSdfAtlasWidth} * font::kSdfAtlasHeight);
  CHECK(font::kSdfCellW * font::kSdfColumns <= font::kSdfAtlasWidth);
  CHECK(((font::kSdfGlyphCount + font::kSdfColumns - 1) / font::kSdfColumns) * font::kSdfCellH <=
        font::kSdfAtlasHeight);
  using ovt::render::detail::glyph_index;
  CHECK(glyph_index(U' ') == 0);
  CHECK(glyph_index(U'0') == 16);
  CHECK(glyph_index(U'~') == 94);
  CHECK(glyph_index(U'→') == 95);
  CHECK(glyph_index(U'−') == 99);
  CHECK(glyph_index(U'·') == 100);
  CHECK(glyph_index(U'é') == glyph_index(U'?'));
  // The space glyph is empty: no texel of its cell is inside the outline (byte > 127).
  bool inked = false;
  for (int y = 0; y < font::kSdfCellH; ++y) {
    for (int x = 0; x < font::kSdfCellW; ++x) {
      inked =
          inked || font::kSdfAtlas.at((static_cast<size_t>(y) * font::kSdfAtlasWidth) + static_cast<size_t>(x)) > 127;
    }
  }
  CHECK_FALSE(inked);
}

TEST_CASE("render_test_labels: label strings (§10.5.5)", "[fast][render][overlay]") {
  CHECK(texts(*build_labels(nullptr, LabelContent::QP)) ==
        std::vector<std::string>{"20", "24", "28", "32", "36", "40", "51"});
  CHECK(texts(*build_labels(nullptr, LabelContent::BlockSize)) ==
        std::vector<std::string>{"16x16", "16x16", "16x16", "8x8", "8x8", "8x8", "8x8"});
  CHECK(texts(*build_labels(nullptr, LabelContent::PredMode)) ==
        std::vector<std::string>{"P", "B", "I", "P", "P", "P", "P"});
  CHECK(texts(*build_labels(nullptr, LabelContent::Bits)).front() == "312b");
  CHECK(texts(*build_labels(nullptr, LabelContent::BlockId)).back() == "8");
  const auto mvs = texts(*build_labels(nullptr, LabelContent::MvValues));
  REQUIRE(mvs.size() == 2);
  CHECK(mvs[0] == "L0 −12,+3");
  CHECK(mvs[1] == "L0 +4,0\nL1 −1,−2");
  CHECK(texts(*build_labels(nullptr, LabelContent::IntraMode)) == std::vector<std::string>{"ANG 26"});
  CHECK(texts(*build_labels(nullptr, LabelContent::TxType)).at(2) == "DST7");
  CHECK(texts(*build_labels(nullptr, LabelContent::RefIdx)).at(1) == "L0[0]\nL1[1]");

  using ovt::render::detail::intra_mode_label;
  using ovt::render::detail::tx_type_label;
  CHECK(intra_mode_label(LabelCodec::H265, 0) == "PLANAR");
  CHECK(intra_mode_label(LabelCodec::H265, 1) == "DC");
  CHECK(intra_mode_label(LabelCodec::Av1, 3) == "D45_PRED");
  CHECK(intra_mode_label(LabelCodec::H264, 18) == "I16 DC");
  CHECK(intra_mode_label(LabelCodec::Unknown, 7) == "7");
  CHECK(tx_type_label(LabelCodec::H265, 0) == "DCT2");
  CHECK(tx_type_label(LabelCodec::Av1, 7) == "ADST_FLIPADST");
  CHECK(tx_type_label(LabelCodec::Av1, 99) == "99");
}

// Acceptance test 1 and the "one string per block" half of acceptance test 2.
TEST_CASE("render_test_labels: zoom threshold and layout (§10.5.5)", "[fast][render][overlay]") {
  const auto set = build_labels(nullptr, LabelContent::QP);
  std::vector<GlyphInstance> glyphs;
  SECTION("zoom 5 (cell = 20 px) is below label_zoom_threshold 24: zero glyphs") {
    ovt::render::detail::layout_block_labels(set->block_labels, 24.0F, geometry(5.0F, 256, 256), glyphs);
    CHECK(glyphs.empty());
  }
  SECTION("zoom 8: one string per block, centred in it") {
    const LabelGeometry g = geometry(8.0F, 256, 256);
    ovt::render::detail::layout_block_labels(set->block_labels, 24.0F, g, glyphs);
    REQUIRE(glyphs.size() == size_t{7} * 2);  // seven leaves, two digits each
    namespace font = ovt::render::fonts;
    const float scale = 16.0F / font::kSdfFontPx;  // clamp(32 / 2, 9, 18)
    for (size_t b = 0; b < 7; ++b) {
      const GlyphInstance& first = glyphs.at(b * 2);
      const GlyphInstance& second = glyphs.at((b * 2) + 1);
      CHECK(first.font_px == 16);
      CHECK(first.color_index == 19);
      CHECK(std::abs(second.x - first.x - (font::kSdfAdvance * scale)) < 0.001F);
      const auto& r = kRects.at(b < 3 ? b + 1 : b + 2);
      const float centre_x = (static_cast<float>(r[0]) + (static_cast<float>(r[2]) / 2.0F)) * 8.0F;
      const float text_centre = first.x + (font::kSdfSpread * scale) + (font::kSdfAdvance * scale);
      CHECK(std::abs(text_centre - centre_x) < 0.01F);
    }
  }
  SECTION("blocks off screen are culled; the threshold compares the cell size") {
    LabelGeometry g = geometry(8.0F, 256, 256);
    g.clip = {0, 0, 128, 128};  // only CU 1 (top-left 16 x 16) is inside
    ovt::render::detail::layout_block_labels(set->block_labels, 24.0F, g, glyphs);
    CHECK(glyphs.size() == 2);
    ovt::render::detail::layout_block_labels(set->block_labels, 32.0F, geometry(8.0F, 256, 256), glyphs);
    CHECK(glyphs.size() == size_t{7} * 2);  // cell = 32 px: at the threshold
    ovt::render::detail::layout_block_labels(set->block_labels, 33.0F, geometry(8.0F, 256, 256), glyphs);
    CHECK(glyphs.empty());
  }
}

// Acceptance test 2: QP labels at zoom 8 match labels_qp_zoom8.png, the same bytes twice.
TEST_CASE("render_test_labels_qp_zoom8 golden (§10.5.5)", "[fast][render][vulkan][gles][overlay]") {
  auto surface = surface_or_skip(kPic * 8, kPic * 8);
  OwnedPicture pic(kPic, kPic, 8, 1, 1);  // flat mid-grey: the golden shows the labels only
  pic.fill_plane(0, 126);
  pic.fill_plane(1, 128);
  pic.fill_plane(2, 128);
  pic.pic.generation = 1;
  surface->set_frame(pic.pic);
  surface->set_overlays(build_labels(surface.get(), LabelContent::QP));
  REQUIRE(std::string(surface->last_error()).empty());
  const ViewState view = centred(8.0);
  const OutputPixels first = render(*surface, view);
  CHECK(first.bytes == render(*surface, view).bytes);
  check_golden(first, "labels_qp_zoom8.png");
  surface->set_overlays(nullptr);
  CHECK(render(*surface, view).bytes != first.bytes);
}

// Acceptance test 3: sample values at zoom 32 on an 8-bit frame match labels_zoom32.png (OCR-free).
TEST_CASE("render_test_labels_zoom32 sample values golden (R-ZOOM-3)", "[fast][render][vulkan][gles][overlay]") {
  auto surface = surface_or_skip(256, 256);
  const OwnedPicture pic = ramp_picture(8, 1);
  surface->set_frame(pic.pic);
  REQUIRE(std::string(surface->last_error()).empty());
  const ViewState view = centred(32.0);  // 8 x 8 samples of the picture's centre
  const OutputPixels first = render(*surface, view);
  CHECK(first.bytes == render(*surface, view).bytes);
  check_golden(first, "labels_zoom32.png");

  ViewState off = view;
  off.show_sample_values = false;
  const OutputPixels plain = render(*surface, off);
  CHECK(plain.bytes != first.bytes);
  ViewState below = view;
  below.zoom = 23.0;
  below.show_sample_values = false;
  ViewState below_on = below;
  below_on.show_sample_values = true;
  CHECK(render(*surface, below_on).bytes == render(*surface, below).bytes);  // no text below zoom 24
}

TEST_CASE("render_test_labels sample values: Y/U/V lines at zoom 48 and 10-bit planes (R-ZOOM-3)",
          "[fast][render][vulkan][overlay]") {
  SECTION("8-bit YUV, three lines") {
    auto surface = surface_or_skip(192, 192);
    const OwnedPicture pic = ramp_picture(8, 1);
    surface->set_frame(pic.pic);
    const OutputPixels px = render(*surface, centred(48.0));
    check_golden(px, "labels_zoom48_yuv.png");
  }
  SECTION("10-bit V plane: one value per chroma sample") {
    auto surface = surface_or_skip(256, 256);
    const OwnedPicture pic = ramp_picture(10, 2);
    surface->set_frame(pic.pic);
    ViewState view = centred(32.0);
    view.plane_mode = 3;
    const OutputPixels px = render(*surface, view);
    view.show_sample_values = false;
    CHECK(render(*surface, view).bytes != px.bytes);
  }
}

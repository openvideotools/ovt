// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.481b acceptance tests (chapter 11 §11.3.2, chapter 10 §10.2.5): the Picture panel's overlay plumbing against a
// fake FrameAnalysis store and a VideoSurface that records set_overlays().
//
//   1. An analysed frame with F3: set_overlays receives a set whose OverlayConfig equals OverlayModes::config() with
//      the host's probe / selection merged.
//   2. A missing FrameAnalysis: no overlays, the store is asked once, the overlays appear on `arrived`.
//   3. Overlays shown, then a picture-only mode: set_overlays(nullptr) at once.
//
// Mode 11 ("Plain picture", §11.4.2) is the picture-only mode: the F1 of the WI text is "Coding flow / partitions" in
// the §11.4.2 table.

#include <catch2/catch_test_macros.hpp>

#include <QObject>
#include <QPoint>
#include <QRect>

#include <flatbuffers/flatbuffers.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dual_view_controller.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/qt_test_app.h"
#include "overlay/overlay_set_impl.h"
#include "overlay_modes.h"
#include "ovt/render/video_surface.h"
#include "picture_overlay_feed.h"
#include "picture_overlays.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::FrameAnalysisStore;
using ovt::app::FrameId;
using ovt::app::OverlayModes;
using ovt::app::PictureOverlayFeed;
using ovt::app::testing::spin_until;
using ovt::render::OverlayLayer;

constexpr std::uint32_t bit(OverlayLayer l) {
  return static_cast<std::uint32_t>(l);
}

FrameId frame(int decode_index) {
  FrameId id;
  id.decode_index = decode_index;
  id.display_index = decode_index;
  return id;
}

class CountingAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  std::atomic<int> calls{0};
  std::string tag;  // prefixes plugin_version, so two analyzers' FrameAnalyses can be told apart

  CountingAnalyzer() = default;
  explicit CountingAnalyzer(std::string tag_) : tag(std::move(tag_)) {}

  ovt_status analyse(int decode_index, ovt_Job* /*job*/, std::vector<std::uint8_t>& out) override {
    ++calls;
    ovt::fb::FrameAnalysisT analysis;
    analysis.schema_version = 1;
    analysis.plugin_version = tag + std::to_string(decode_index);
    flatbuffers::FlatBufferBuilder builder;
    ovt::fb::FinishFrameAnalysisBuffer(builder, ovt::fb::FrameAnalysis::Pack(builder, &analysis));  // with identifier
    const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
    out.assign(bytes.begin(), bytes.end());
    return OVT_OK;
  }
};

// Records what the host hands to the surface; nothing is drawn.
class RecordingSurface final : public ovt::render::VideoSurface {
 public:
  struct Call {
    bool empty = true;
    ovt::render::OverlayConfig config;
  };
  std::vector<Call> calls;

  bool init(const ovt::render::DisplayTarget& /*target*/) override { return true; }
  bool resize(int /*width*/, int /*height*/) override { return true; }
  void retarget(const ovt::render::DisplayTarget& /*target*/) override {}
  void set_frame(const ovt::render::Picture& /*a*/) override {}
  void set_compare(const ovt::render::Picture& /*b*/, const ovt::render::CompareMode& /*mode*/) override {}
  void set_overlays(std::unique_ptr<ovt::render::OverlaySet> set) override {
    Call call;
    call.empty = set == nullptr;
    if (set != nullptr) {
      call.config = set->config;
    }
    calls.push_back(call);
  }
  void render(const ovt::render::ViewState& /*view*/) override {}
  [[nodiscard]] ovt::render::ExternalTexture output_texture() const override { return {}; }
  [[nodiscard]] ovt::render::Pick pick(int /*px*/, int /*py*/) const override { return {}; }
  ovt::render::Measurements measure() override { return {}; }
  bool export_png(const char* /*path*/, ovt::render::ExportKind /*kind*/,
                  const ovt::render::ViewState* /*view*/) override {
    return false;
  }
  [[nodiscard]] ovt::render::DisplayTarget::OutputEncoding active_encoding() const override { return {}; }
  [[nodiscard]] const char* last_error() const override { return ""; }
  [[nodiscard]] ovt::render::RendererCaps caps() const override {
    ovt::render::RendererCaps caps;
    caps.measurements_available = true;
    return caps;
  }
  [[nodiscard]] const char* overlay_pass_error(ovt::render::OverlayPass /*pass*/) const override { return ""; }
  [[nodiscard]] const char* measurements_error() const override { return ""; }
};

bool idle(const ovt::app::JobsModel& jobs) {
  return jobs.activeCount() == 0;
}

}  // namespace

TEST_CASE("picture_overlays: F3 on an analysed frame reaches the surface with the host's fields merged",
          "[fast][gui][overlay]") {
  ovt::app::testing::qt_app();
  ovt::app::JobsModel jobs(2, nullptr);
  CountingAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.request(frame(4), true);
  REQUIRE(spin_until([&] { return store.contains(frame(4)); }, 3s));

  OverlayModes modes;
  modes.setMode(3);
  PictureOverlayFeed feed;
  feed.setModes(&modes);
  feed.setStore(&store);
  feed.setFrameDecodeIndex(4);

  RecordingSurface surface;
  const QPoint probe(10, 20);
  const QRect selection(8, 16, 32, 24);
  ovt::app::apply_overlays(surface, feed.overlay_snapshot(), probe, selection);

  REQUIRE(surface.calls.size() == 1);
  REQUIRE_FALSE(surface.calls[0].empty);
  const ovt::render::OverlayConfig got = surface.calls[0].config;
  const ovt::render::OverlayConfig want = modes.config();
  CHECK((got.layers & ~(bit(OverlayLayer::Probe) | bit(OverlayLayer::SelectionRect))) == want.layers);
  CHECK((got.layers & bit(OverlayLayer::Probe)) != 0);
  CHECK((got.layers & bit(OverlayLayer::SelectionRect)) != 0);
  CHECK(got.heatmap == want.heatmap);
  CHECK(got.label == want.label);
  CHECK(got.lut == want.lut);
  CHECK(got.heatmap_alpha == want.heatmap_alpha);
  CHECK(got.probe_x == 10);
  CHECK(got.probe_y == 20);
  CHECK(got.selection_rect.x() == 8);
  CHECK(got.selection_rect.w() == 32);
}

TEST_CASE("picture_overlays: a missing FrameAnalysis shows nothing, asks once and fills in on arrival",
          "[fast][gui][overlay]") {
  ovt::app::testing::qt_app();
  ovt::app::JobsModel jobs(2, nullptr);
  CountingAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);

  OverlayModes modes;
  modes.setMode(3);
  PictureOverlayFeed feed;
  int changes = 0;
  QObject::connect(&feed, &PictureOverlayFeed::snapshotChanged, &feed, [&] { ++changes; });
  feed.setModes(&modes);
  feed.setStore(&store);
  store.setCurrentFrame(frame(7));  // the frame on screen, as the Selection sets it: the band reports on it
  feed.setFrameDecodeIndex(7);

  // Pending: the §11.3.2 band shows (the store's pending flag) while the request is queued or running.
  CHECK(store.pending());
  // Pending: the picture stays, no block overlays, nothing but the host's own marks would draw.
  CHECK(feed.overlay_snapshot().analysis == nullptr);
  CHECK(feed.overlay_snapshot().config.layers == 0);
  RecordingSurface pending;
  ovt::app::apply_overlays(pending, feed.overlay_snapshot(), QPoint(-1, -1), QRect());
  REQUIRE(pending.calls.size() == 1);
  CHECK(pending.calls[0].empty);

  // Further input changes of the same frame do not ask again.
  modes.setHeatmapAlpha(0.4);
  modes.setMode(2);
  modes.setMode(3);
  REQUIRE(spin_until([&] { return store.contains(frame(7)); }, 3s));
  REQUIRE(spin_until([&] { return idle(jobs); }, 1s));
  CHECK(analyzer.calls.load() == 1);
  CHECK(store.jobsStarted() == 1);

  // Arrived: the band is gone and the overlays appear without a further user action.
  CHECK_FALSE(store.pending());
  CHECK(feed.overlay_snapshot().analysis != nullptr);
  CHECK(feed.overlay_snapshot().config.layers == modes.config().layers);
  CHECK(changes > 0);
  RecordingSurface shown;
  ovt::app::apply_overlays(shown, feed.overlay_snapshot(), QPoint(-1, -1), QRect());
  REQUIRE(shown.calls.size() == 1);
  CHECK_FALSE(shown.calls[0].empty);
}

TEST_CASE("picture_overlays: a picture-only mode clears the overlays at once", "[fast][gui][overlay]") {
  ovt::app::testing::qt_app();
  ovt::app::JobsModel jobs(2, nullptr);
  CountingAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.request(frame(2), true);
  REQUIRE(spin_until([&] { return store.contains(frame(2)); }, 3s));

  OverlayModes modes;
  modes.setMode(1);
  PictureOverlayFeed feed;
  feed.setModes(&modes);
  feed.setStore(&store);
  feed.setFrameDecodeIndex(2);

  RecordingSurface surface;
  ovt::app::apply_overlays(surface, feed.overlay_snapshot(), QPoint(-1, -1), QRect());
  REQUIRE(surface.calls.size() == 1);
  CHECK_FALSE(surface.calls[0].empty);

  modes.setMode(11);  // "Plain picture"
  ovt::app::apply_overlays(surface, feed.overlay_snapshot(), QPoint(-1, -1), QRect());
  REQUIRE(surface.calls.size() == 2);
  CHECK(surface.calls[1].empty);
}

// WI-2.489 AT2 (no GPU): with the overlay lock off, F3 on A and F5 on B give two surfaces that each draw from their own
// mode AND their own store. The feeds are wired as PictureView.qml wires them: A with the OverlayModes of the panel and
// the application's store, B with DualViewController::modesB and analysisB's store.
TEST_CASE("dual view: each surface's overlay feed reads its own mode and its own FrameAnalysis",
          "[fast][gui][overlay][dual]") {
  ovt::app::testing::qt_app();
  ovt::app::JobsModel jobs(2, nullptr);
  CountingAnalyzer analyzer_a("A");
  CountingAnalyzer analyzer_b("B");
  FrameAnalysisStore store_a(&jobs, &analyzer_a);
  FrameAnalysisStore store_b(&jobs, &analyzer_b);
  store_a.request(frame(4), true);
  store_b.request(frame(9), true);  // B shows another frame of its own stream
  REQUIRE(spin_until([&] { return store_a.contains(frame(4)) && store_b.contains(frame(9)); }, 3s));

  OverlayModes modes_a;
  ovt::app::DualViewController dual;
  dual.set_modes_a(&modes_a);
  dual.set_lock_overlay(false);
  dual.setOverlayA(3);  // F3 Motion vectors
  dual.setOverlayB(5);  // F5 QP map
  REQUIRE(modes_a.mode() == 3);
  REQUIRE(dual.modes_b()->mode() == 5);

  PictureOverlayFeed feed_a;
  feed_a.setModes(&modes_a);
  feed_a.setStore(&store_a);
  feed_a.setFrameDecodeIndex(4);
  PictureOverlayFeed feed_b;
  feed_b.setModes(dual.modes_b());
  feed_b.setStore(&store_b);
  feed_b.setFrameDecodeIndex(9);

  const ovt::app::OverlaySnapshot a = feed_a.overlay_snapshot();
  const ovt::app::OverlaySnapshot b = feed_b.overlay_snapshot();
  // Different overlays: A draws motion vectors and no heatmap, B the QP heatmap and no motion vectors.
  CHECK((a.config.layers & bit(OverlayLayer::MvL0)) != 0);
  CHECK(a.config.heatmap == ovt::render::HeatmapSource::None);
  CHECK((b.config.layers & bit(OverlayLayer::MvL0)) == 0);
  CHECK(b.config.heatmap == ovt::render::HeatmapSource::QP);
  // From their own FrameAnalysis: each snapshot carries the bytes of its own store, not the other's.
  REQUIRE(a.analysis != nullptr);
  REQUIRE(b.analysis != nullptr);
  CHECK(ovt::fb::GetFrameAnalysis(a.analysis->data())->plugin_version()->str() == "A4");
  CHECK(ovt::fb::GetFrameAnalysis(b.analysis->data())->plugin_version()->str() == "B9");
  CHECK(analyzer_a.calls == 1);
  CHECK(analyzer_b.calls == 1);
}

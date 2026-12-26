// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of OverlayModes (WI-2.481; chapter 11 §11.4.2, §11.3.3): the F1-F12 preset table against OverlayConfig, the
// letter toggles with per-mode persistence, the colour-blind switch, the "n/a (plugin)" modes, and the Legend data
// (QP gradient 0-51 for HEVC, 0-255 for AV1). "An analysed frame" is the `hasAnalysis` flag: the model never reads the
// FrameAnalysis itself, the Picture host does.

#include <catch2/catch_test_macros.hpp>

#include <QColor>
#include <QJsonObject>
#include <QSignalSpy>
#include <QVariantMap>

#include <QTemporaryDir>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

#include "models/analysis_host.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/qt_test_app.h"
#include "models/selection_model.h"
#include "overlay_modes.h"
#include "project.h"
#include "stream_session.h"
#include "test_support/corpus.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::OverlayModes;
using ovt::app::testing::spin_until;
using ovt::render::HeatmapSource;
using ovt::render::LabelContent;
using ovt::render::OverlayLayer;

constexpr std::uint32_t bit(OverlayLayer l) {
  return static_cast<std::uint32_t>(l);
}
constexpr std::uint32_t kMv = bit(OverlayLayer::MvL0) | bit(OverlayLayer::MvL1) | bit(OverlayLayer::MvBi);

}  // namespace

TEST_CASE("overlay_modes_presets: the table of §11.4.2 becomes OverlayConfig", "[fast][gui][overlay]") {
  OverlayModes m;
  m.setHasAnalysis(true);

  m.setMode(1);
  CHECK(m.config().layers == (bit(OverlayLayer::GridCTU) | bit(OverlayLayer::GridCU) |
                              bit(OverlayLayer::GridPartition) | bit(OverlayLayer::Labels)));
  CHECK(m.config().label == LabelContent::BlockSize);
  CHECK(m.config().heatmap == HeatmapSource::None);

  m.setMode(3);
  CHECK(m.config().layers == (bit(OverlayLayer::GridPU) | kMv | bit(OverlayLayer::Labels)));
  CHECK(m.config().label == LabelContent::MvValues);

  m.setMode(4);
  CHECK(m.config().heatmap == HeatmapSource::TxSize);
  CHECK(m.config().label == LabelContent::TxType);
  CHECK(m.stage() == static_cast<int>(ovt::app::ModeStage::Residual));

  m.setMode(5);
  CHECK(m.config().layers == (bit(OverlayLayer::GridCU) | bit(OverlayLayer::Heatmap) | bit(OverlayLayer::Labels)));
  CHECK(m.config().heatmap == HeatmapSource::QP);
  CHECK(m.config().label == LabelContent::QP);

  m.setMode(6);
  CHECK(m.config().heatmap == HeatmapSource::BitsX8);
  CHECK(m.config().label == LabelContent::Bits);

  m.setMode(7);
  CHECK((m.config().layers & bit(OverlayLayer::RefIdxFill)) != 0);
  CHECK(m.config().label == LabelContent::RefIdx);

  m.setMode(8);
  CHECK(m.config().layers ==
        (bit(OverlayLayer::GridCU) | bit(OverlayLayer::DeblockEdges) | bit(OverlayLayer::GridPartition)));
  CHECK(m.stage() == static_cast<int>(ovt::app::ModeStage::PreDeblock));

  m.setMode(9);
  CHECK(m.config().heatmap == HeatmapSource::FilterIdx);
  CHECK(m.stage() == static_cast<int>(ovt::app::ModeStage::PreSaoOrCdef));

  m.setMode(10);
  CHECK(m.config().heatmap == HeatmapSource::MetricMap);

  m.setMode(11);
  CHECK(m.config().layers == 0);
  CHECK_FALSE(m.falseColor());

  m.setMode(12);
  CHECK(m.config().layers == 0);
  CHECK(m.falseColor());

  CHECK(ovt::app::overlayPresets().size() == 12);
  m.setMode(99);  // clamped
  CHECK(m.mode() == 12);
}

TEST_CASE("overlay_modes_toggles (AT1): F3 then M clears the Mv bits, M again restores them", "[fast][gui][overlay]") {
  OverlayModes m;
  m.setHasAnalysis(true);
  REQUIRE(m.activate("overlays.mode.f3"));
  REQUIRE((m.config().layers & kMv) == kMv);

  REQUIRE(m.activate("overlays.motionVectors"));
  CHECK((m.config().layers & kMv) == 0);
  CHECK_FALSE(m.isChecked("overlays.motionVectors"));
  CHECK((m.config().layers & bit(OverlayLayer::GridPU)) != 0);  // only the Mv bits went

  REQUIRE(m.activate("overlays.motionVectors"));
  CHECK((m.config().layers & kMv) == kMv);
  CHECK(m.isChecked("overlays.motionVectors"));
}

TEST_CASE("overlay_modes_toggles: letters edit the active mode and persist per mode", "[fast][gui][overlay]") {
  OverlayModes m;
  m.setMode(2);
  REQUIRE(m.toggleGrid());
  CHECK((m.config().layers & (bit(OverlayLayer::GridCU) | bit(OverlayLayer::GridPU))) == 0);
  REQUIRE(m.toggleLabels());
  CHECK((m.config().layers & bit(OverlayLayer::Labels)) == 0);
  REQUIRE(m.toggleSkipHatch());
  CHECK((m.config().layers & bit(OverlayLayer::SkipHatch)) == 0);

  m.setMode(5);  // another mode keeps its own preset
  CHECK((m.config().layers & bit(OverlayLayer::GridCU)) != 0);
  CHECK((m.config().layers & bit(OverlayLayer::Labels)) != 0);
  REQUIRE(m.toggleHeatmap());
  CHECK((m.config().layers & bit(OverlayLayer::Heatmap)) == 0);

  m.setMode(2);  // and mode 2 still has what the user left
  CHECK((m.config().layers & bit(OverlayLayer::GridCU)) == 0);
  CHECK((m.config().layers & bit(OverlayLayer::Labels)) == 0);
  m.setMode(5);
  CHECK((m.config().layers & bit(OverlayLayer::Heatmap)) == 0);

  // Where the preset has no such layer, a toggle adds one; T needs a heatmap source.
  m.setMode(1);
  REQUIRE(m.toggleMotionVectors());
  CHECK((m.config().layers & kMv) == kMv);
  CHECK_FALSE(m.toggleHeatmap());
  CHECK((m.config().layers & bit(OverlayLayer::Heatmap)) == 0);
  REQUIRE(m.toggleDeblockEdges());
  CHECK((m.config().layers & bit(OverlayLayer::DeblockEdges)) != 0);
}

TEST_CASE("overlay_modes_toggles: P, L, H/D and K are global or per-mode as §11.4.2 says", "[fast][gui][overlay]") {
  OverlayModes m;
  CHECK(m.showPicture());
  REQUIRE(m.activate("overlays.picture"));
  CHECK_FALSE(m.showPicture());
  m.setMode(2);
  CHECK(m.showPicture());  // P is per mode
  m.setMode(1);
  CHECK_FALSE(m.showPicture());

  CHECK(m.legendVisible());
  REQUIRE(m.activate("overlays.legend"));
  CHECK_FALSE(m.legendVisible());
  m.setMode(4);
  CHECK_FALSE(m.legendVisible());  // L is global

  REQUIRE(m.activate("overlays.hex"));
  CHECK(m.hex());
  CHECK(m.isChecked("overlays.hex"));
  CHECK_FALSE(m.isChecked("overlays.dec"));
  REQUIRE(m.activate("overlays.dec"));
  CHECK_FALSE(m.hex());

  CHECK_FALSE(m.config().cvd_palette);
  REQUIRE(m.activate("overlays.colourBlindSafe"));
  CHECK(m.config().cvd_palette);  // K reaches OverlayConfig (and so the WI-2.437 cache key)
  m.setMode(7);
  CHECK(m.config().cvd_palette);

  CHECK_FALSE(m.activate("overlays.nope"));
  CHECK_FALSE(OverlayModes::handles("view.zoom.fit"));
  CHECK(OverlayModes::handles("overlays.mode.f12"));
}

TEST_CASE("overlay_modes_legend (AT2): F5 shows the QP gradient 0-51 for HEVC and 0-255 for AV1",
          "[fast][gui][overlay]") {
  OverlayModes m;
  m.setHasAnalysis(true);
  REQUIRE(m.activate("overlays.mode.f5"));
  CHECK(m.legendState() == "ready");

  m.setCodec("h265");
  QVariantMap g = m.gradient();
  CHECK(g.value("label").toString() == "QP");
  CHECK(g.value("min").toDouble() == 0.0);
  CHECK(g.value("max").toDouble() == 51.0);

  m.setCodec("av1");
  g = m.gradient();
  CHECK(g.value("min").toDouble() == 0.0);
  CHECK(g.value("max").toDouble() == 255.0);

  m.setHeatmapAuto(false);  // a fixed range replaces the codec's
  m.setHeatmapMin(10);
  m.setHeatmapMax(40);
  CHECK(m.gradient().value("max").toDouble() == 40.0);
  CHECK(m.config().heatmap_min == 10.0F);
  CHECK(m.config().heatmap_max == 40.0F);

  m.setMode(3);
  CHECK(m.gradient().isEmpty());  // no heatmap in this mode
  m.setMode(6);
  CHECK(m.gradient().value("log").toBool());
}

TEST_CASE("overlay_modes_legend: states and the n/a (plugin) rule", "[fast][gui][overlay]") {
  OverlayModes m;
  m.setMode(2);
  CHECK(m.legendState() == "pending");  // no FrameAnalysis yet
  m.setHasAnalysis(true);
  CHECK(m.legendState() == "ready");
  m.setMode(11);
  CHECK(m.legendState() == "hidden");
  m.setMode(12);
  CHECK(m.legendState() == "hidden");

  m.setUnavailableModes(1U << 3);  // F4
  CHECK_FALSE(m.modeAvailable(4));
  CHECK(m.modeText(4).endsWith("n/a (plugin)"));
  CHECK(m.modeText(3) == "Motion vectors");
  m.setMode(1);
  CHECK_FALSE(m.activate("overlays.mode.f4"));  // refused, not an empty picture
  CHECK(m.mode() == 1);
}

// WI-A.408a AT3 (SPEC-ASSUMPTION(#1530)): the one mode table of the renderer's pass groups.
TEST_CASE("overlay_modes_legend: the n/a (renderer) rule", "[fast][gui][overlay]") {
  using ovt::render::OverlayPass;
  OverlayModes m;
  m.setHasAnalysis(true);
  m.setMode(1);
  const QSignalSpy changed(&m, &OverlayModes::changed);
  m.setRendererCaps(static_cast<quint32>(OverlayPass::Fill), true);
  CHECK(changed.count() == 1);
  m.setRendererCaps(static_cast<quint32>(OverlayPass::Fill), true);  // the same caps at the next sync
  CHECK(changed.count() == 1);
  for (const int key : {2, 4, 5, 6, 7, 9, 10}) {  // the fill and heatmap modes
    CHECK_FALSE(m.modeAvailable(key));
  }
  CHECK(m.modeText(5) == "QP map — n/a (renderer)");
  CHECK(m.modeAccessibleName(5) == "QP map, unavailable");
  CHECK(m.modeAvailable(1));  // grid lines
  CHECK(m.modeAvailable(8));  // deblocking edges
  CHECK(m.modeAccessibleName(1) == "Coding flow / partitions");
  CHECK_FALSE(m.activate("overlays.mode.f5"));
  CHECK(m.mode() == 1);
  // The plugin's reason comes first when both apply.
  m.setUnavailableModes(1U << 4);
  CHECK(m.modeText(5).endsWith("n/a (plugin)"));

  // No measurement passes (#1534): the HDR false colour view, which they draw, is n/a; the overlays are not.
  m.setUnavailableModes(0);
  m.setRendererCaps(0, false);
  CHECK_FALSE(m.modeAvailable(12));
  CHECK(m.modeText(12).endsWith("n/a (renderer)"));
  CHECK(m.modeAvailable(5));
}

#if defined(OVT_HAVE_RENDER)
TEST_CASE("overlay_modes_legend: a layer the renderer cannot draw is listed as n/a (renderer)",
          "[fast][gui][overlay]") {
  using ovt::render::OverlayPass;
  OverlayModes m;
  m.setHasAnalysis(true);
  m.setMode(3);  // PU grid, motion vectors, labels
  m.setRendererCaps(static_cast<quint32>(OverlayPass::Arrows) | static_cast<quint32>(OverlayPass::Labels), true);
  bool arrow = false;
  bool line = false;
  for (const QVariant& e : m.legend()) {
    const QVariantMap entry = e.toMap();
    const QString shape = entry.value("shape").toString();
    if (shape == "arrow") {
      arrow = true;
      CHECK_FALSE(entry.value("available").toBool());
      CHECK(entry.value("name").toString().endsWith("n/a (renderer)"));
    } else if (shape == "line") {
      line = true;
      CHECK(entry.value("available").toBool());
    }
  }
  CHECK(arrow);
  CHECK(line);
}

TEST_CASE("overlay_modes_legend: entries come from ovt_render_legend and switch with K", "[fast][gui][overlay]") {
  OverlayModes m;
  m.setHasAnalysis(true);
  m.setMode(3);
  const QVariantList entries = m.legend();
  REQUIRE_FALSE(entries.isEmpty());
  QVariantMap l0;
  for (const QVariant& e : entries) {
    if (e.toMap().value("name").toString() == "Motion vector L0") {
      l0 = e.toMap();
    }
  }
  REQUIRE_FALSE(l0.isEmpty());
  CHECK(l0.value("shape").toString() == "arrow");
  CHECK(l0.value("enabled").toBool());
  const auto standard = l0.value("color").value<QColor>();

  // A clicked entry toggles its layer; the entry stays listed, dimmed, so another click turns it back on.
  REQUIRE(m.toggleLayer(l0.value("layer").toUInt()));
  CHECK((m.config().layers & bit(OverlayLayer::MvL0)) == 0);
  bool found = false;
  for (const QVariant& e : m.legend()) {
    if (e.toMap().value("name").toString() == "Motion vector L0") {
      found = true;
      CHECK_FALSE(e.toMap().value("enabled").toBool());
    }
  }
  CHECK(found);
  CHECK_FALSE(m.toggleLayer(bit(OverlayLayer::MvL0) | bit(OverlayLayer::MvL1)));  // exactly one layer
  CHECK_FALSE(m.toggleLayer(bit(OverlayLayer::Probe)));                           // not a mode layer
  m.toggleLayer(bit(OverlayLayer::MvL0));

  m.setCvdPalette(true);
  for (const QVariant& e : m.legend()) {
    if (e.toMap().value("name").toString() == "Motion vector L0") {
      CHECK(e.toMap().value("color").value<QColor>() != standard);  // the colour-blind-safe L0
    }
  }
}
#endif

TEST_CASE("overlay_modes_persistence: only what differs from the preset is written", "[fast][gui][overlay]") {
  OverlayModes m;
  const QJsonObject fresh = m.toJson();
  CHECK(fresh.value("modes").toObject().isEmpty());

  m.setMode(3);
  m.toggleMotionVectors();
  m.setShowPicture(false);
  m.setCvdPalette(true);
  m.setLut(1);
  const QJsonObject saved = m.toJson();
  CHECK(saved.value("modes").toObject().contains("f3"));
  CHECK_FALSE(saved.value("modes").toObject().contains("f1"));

  OverlayModes other;
  other.fromJson(saved);
  CHECK(other.mode() == 3);
  CHECK((other.config().layers & kMv) == 0);
  CHECK_FALSE(other.showPicture());
  CHECK(other.cvdPalette());
  CHECK(other.lut() == 1);
  other.setMode(2);
  CHECK((other.config().layers & kMv) != 0);  // mode 2 is untouched

  // A hostile file cannot select a mode outside 1-12 or a layer outside the mode layers.
  QJsonObject bad;
  bad.insert("mode", 77);
  QJsonObject f1;
  f1.insert("layers", 4294967295.0);
  QJsonObject modes;
  modes.insert("f1", f1);
  bad.insert("modes", modes);
  other.fromJson(bad);
  CHECK(other.mode() == 12);
  other.setMode(1);
  CHECK((other.config().layers &
         (bit(OverlayLayer::Selection) | bit(OverlayLayer::Probe) | bit(OverlayLayer::SelectionRect))) == 0);
}

TEST_CASE("overlay_modes_signals: one changed() per effective change", "[fast][gui][overlay]") {
  OverlayModes m;
  const QSignalSpy spy(&m, &OverlayModes::changed);
  m.setMode(1);  // already F1
  CHECK(spy.count() == 0);
  m.setMode(2);
  CHECK(spy.count() == 1);
  m.setCvdPalette(true);
  m.setCvdPalette(true);
  CHECK(spy.count() == 2);
  CHECK(m.highlightClass() == 0xFF);
  m.setHighlightClass(8);  // a §10.5.2 colour row
  CHECK(m.highlightClass() == 8);
  CHECK(m.config().highlight_class == 8);  // WI-2.431b: the hover reaches OverlayConfig
  m.setMode(3);                            // a mode switch drops the hover highlight
  CHECK(m.highlightClass() == 0xFF);
  CHECK(m.config().highlight_class == 0xFF);
}

namespace {

// Opens `clip_id` through the file-open chain (WI-2.490) with an OverlayModes bound to the application singletons, as
// Main.qml binds them, selects frame 0 and runs F5 once the frame is analysed. Skips without a corpus or a plugin.
void check_qp_legend(const char* clip_id, const QString& codec, double qp_max) {
  ovt::app::testing::qt_app();
  const std::filesystem::path clip = ovt::test::corpus_or_skip(clip_id);
  const QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  ovt::app::JobsModel jobs{2};
  ovt::app::AnalysisHost host{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions(ovt::app::coreStreamApi());
  sessions.bind(&project, &jobs, &host, &selection);
  OverlayModes modes;
  modes.bind(&host, &selection, &sessions);
  project.openFile(QString::fromStdString(clip.string()));
  auto* session = sessions.session(project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(spin_until([&] { return session->state() != ovt::app::StreamSession::State::Indexing; }, 60s));
  REQUIRE(session->state() == ovt::app::StreamSession::State::Ready);
  if (host.store() == nullptr) {
    SKIP("no analysis plugin for this codec in this build");
  }

  REQUIRE(modes.activate("overlays.mode.f5"));
  CHECK(modes.codec() == codec);
  selection.selectFrame(0, 0, QStringLiteral("test"));
  CHECK(modes.legendState() == "pending");  // the frame is not analysed yet
  // The mode needs block data, Auto-analyse is on: the model asked the store for the frame.
  REQUIRE(spin_until([&] { return modes.hasAnalysis(); }, 120s));
  CHECK(modes.legendState() == "ready");
  const QVariantMap g = modes.gradient();
  CHECK(g.value("label").toString() == "QP");
  CHECK(g.value("min").toDouble() == 0.0);
  CHECK(g.value("max").toDouble() == qp_max);
  project.closeAll();
}

}  // namespace

TEST_CASE("OverlayModes: AT2 on syn_h265_gop60_1080p through the file-open chain (QP 0-51)",
          "[gui][overlay][needs-corpus]") {
  check_qp_legend("syn_h265_gop60_1080p", QStringLiteral("h265"), 51.0);
}

TEST_CASE("OverlayModes: AT2 on syn_av1_tiles_cdef_lr through the file-open chain (QP 0-255)",
          "[gui][overlay][needs-corpus]") {
  check_qp_legend("syn_av1_tiles_cdef_lr", QStringLiteral("av1"), 255.0);
}

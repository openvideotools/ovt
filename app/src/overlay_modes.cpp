// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See overlay_modes.h (WI-2.481).

#include "overlay_modes.h"

#include "models/analysis_host.h"
#include "models/frame_analysis_store.h"
#include "models/selection_model.h"
#include "ovt/render/video_surface.h"
#include "stream_session.h"

#include <QColor>
#include <QCoreApplication>
#include <QJsonValue>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace ovt::app {

namespace {

using ovt::render::HeatmapSource;
using ovt::render::LabelContent;
using ovt::render::OverlayLayer;

constexpr std::uint32_t bit(OverlayLayer l) {
  return static_cast<std::uint32_t>(l);
}

constexpr std::uint32_t kGridBits = bit(OverlayLayer::GridTU) | bit(OverlayLayer::GridPU) | bit(OverlayLayer::GridCU) |
                                    bit(OverlayLayer::GridCTU) | bit(OverlayLayer::GridPartition);
constexpr std::uint32_t kMvBits = bit(OverlayLayer::MvL0) | bit(OverlayLayer::MvL1) | bit(OverlayLayer::MvBi);
// The layers the host draws without block data (the probe and the selection, §10.5.6 pass 12).
constexpr std::uint32_t kHostLayers = bit(OverlayLayer::Probe) | bit(OverlayLayer::SelectionRect);
// Layers a mode can own; Selection, Probe and SelectionRect belong to the Picture host (hover, click, Ctrl+click).
constexpr std::uint32_t kModeLayers =
    ~(bit(OverlayLayer::Selection) | bit(OverlayLayer::Probe) | bit(OverlayLayer::SelectionRect));

constexpr std::array<ModePreset, 12> kPresets = {{
    // clang-format off
    {1, "coding_flow", "Coding flow / partitions",
     bit(OverlayLayer::GridCTU) | bit(OverlayLayer::GridCU) | bit(OverlayLayer::GridPartition) | bit(OverlayLayer::Labels),
     HeatmapSource::None, LabelContent::BlockSize, ModeStage::Recon, false, true},
    {2, "prediction", "Prediction",
     bit(OverlayLayer::GridCU) | bit(OverlayLayer::GridPU) | bit(OverlayLayer::PredFill) | bit(OverlayLayer::SkipHatch) |
         bit(OverlayLayer::IntraDirs) | bit(OverlayLayer::MvL0) | bit(OverlayLayer::MvL1) | bit(OverlayLayer::Labels),
     HeatmapSource::None, LabelContent::PredMode, ModeStage::Recon, false, true},
    {3, "motion_vectors", "Motion vectors",
     bit(OverlayLayer::GridPU) | kMvBits | bit(OverlayLayer::Labels),
     HeatmapSource::None, LabelContent::MvValues, ModeStage::Recon, false, true},
    {4, "transform_residual", "Transform / residual",
     bit(OverlayLayer::GridCU) | bit(OverlayLayer::GridTU) | bit(OverlayLayer::Labels),
     HeatmapSource::TxSize, LabelContent::TxType, ModeStage::Residual, false, true},
    {5, "qp_map", "QP map",
     bit(OverlayLayer::GridCU) | bit(OverlayLayer::Heatmap) | bit(OverlayLayer::Labels),
     HeatmapSource::QP, LabelContent::QP, ModeStage::Recon, false, true},
    {6, "bits_heatmap", "Bits heatmap",
     bit(OverlayLayer::GridCU) | bit(OverlayLayer::Heatmap) | bit(OverlayLayer::Labels),
     HeatmapSource::BitsX8, LabelContent::Bits, ModeStage::Recon, false, true},
    {7, "reference_indices", "Reference indices",
     bit(OverlayLayer::GridPU) | bit(OverlayLayer::RefIdxFill) | bit(OverlayLayer::MvL0) | bit(OverlayLayer::MvL1) |
         bit(OverlayLayer::Labels),
     HeatmapSource::None, LabelContent::RefIdx, ModeStage::Recon, false, true},
    {8, "loop_filter", "Loop filter",
     bit(OverlayLayer::GridCU) | bit(OverlayLayer::DeblockEdges) | bit(OverlayLayer::GridPartition),
     HeatmapSource::None, LabelContent::None, ModeStage::PreDeblock, false, true},
    {9, "in_loop_filter", "In-loop filter params (SAO / CDEF / LR)",
     bit(OverlayLayer::GridCTU) | bit(OverlayLayer::Heatmap),
     HeatmapSource::FilterIdx, LabelContent::None, ModeStage::PreSaoOrCdef, false, true},
    {10, "metrics_heatmap", "Metrics heatmap",
     bit(OverlayLayer::GridCU) | bit(OverlayLayer::Heatmap),
     HeatmapSource::MetricMap, LabelContent::None, ModeStage::Recon, false, true},
    {11, "plain_picture", "Plain picture", 0, HeatmapSource::None, LabelContent::None, ModeStage::Recon, false, false},
    {12, "hdr_false_colour", "HDR false colour", 0, HeatmapSource::None, LabelContent::None, ModeStage::Recon, true,
     false},
    // clang-format on
}};

// Spec rc126 (#1530): the renderer pass group (ovt::render::OverlayPass, VideoSurface::caps()) that draws a layer.
std::uint32_t pass_of(std::uint32_t layer) {
  using ovt::render::OverlayPass;
  constexpr std::uint32_t kFill = bit(OverlayLayer::Heatmap) | bit(OverlayLayer::PredFill) |
                                  bit(OverlayLayer::SkipHatch) | bit(OverlayLayer::RefIdxFill);
  constexpr std::uint32_t kArrows = kMvBits | bit(OverlayLayer::IntraDirs);
  if ((layer & kFill) != 0) {
    return static_cast<std::uint32_t>(OverlayPass::Fill);
  }
  if ((layer & kGridBits) != 0) {
    return static_cast<std::uint32_t>(OverlayPass::Lines);
  }
  if ((layer & kArrows) != 0) {
    return static_cast<std::uint32_t>(OverlayPass::Arrows);
  }
  if ((layer & bit(OverlayLayer::Labels)) != 0) {
    return static_cast<std::uint32_t>(OverlayPass::Labels);
  }
  return static_cast<std::uint32_t>(OverlayPass::Misc);  // deblocking edges, selection, probe, rectangle
}

// The one mode table of #1530: the pass groups each mode exists to show (F1-F12). A mode is "n/a (renderer)" when one
// of them cannot run; its other layers (the grid under a heatmap, the labels) only drop out of the Legend. F12, the
// HDR false colour view, needs the measurement passes instead (§10.7.5).
constexpr std::array<std::uint32_t, 12> kModePasses = {{
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Lines),   // F1 coding flow / partitions
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Fill),    // F2 prediction
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Arrows),  // F3 motion vectors
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Fill),    // F4 transform / residual (TxSize heatmap)
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Fill),    // F5 QP map
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Fill),    // F6 bits heatmap
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Fill),    // F7 reference indices
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Misc),    // F8 loop filter (deblocking edges)
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Fill),    // F9 in-loop filter parameters
    static_cast<std::uint32_t>(ovt::render::OverlayPass::Fill),    // F10 metrics heatmap
    0,                                                             // F11 plain picture
    0,                                                             // F12 HDR false colour: measurements
}};
constexpr int kFalseColourMode = 12;

// Legend wording by translation key (the keys of render/src/overlay/overlay_colors.cpp).
struct KeyText {
  const char* key;
  const char* text;
};
constexpr std::array kLegendText = {
    KeyText{"legend.heatmap", QT_TRANSLATE_NOOP("Legend", "Heatmap")},
    KeyText{"legend.intra", QT_TRANSLATE_NOOP("Legend", "Intra")},
    KeyText{"legend.inter_l0", QT_TRANSLATE_NOOP("Legend", "Inter L0")},
    KeyText{"legend.inter_l1", QT_TRANSLATE_NOOP("Legend", "Inter L1")},
    KeyText{"legend.inter_bi", QT_TRANSLATE_NOOP("Legend", "Inter bi-pred")},
    KeyText{"legend.intra_bc", QT_TRANSLATE_NOOP("Legend", "Intra block copy")},
    KeyText{"legend.pcm", QT_TRANSLATE_NOOP("Legend", "PCM")},
    KeyText{"legend.palette", QT_TRANSLATE_NOOP("Legend", "Palette")},
    KeyText{"legend.ref_slot_0", QT_TRANSLATE_NOOP("Legend", "Reference 0")},
    KeyText{"legend.ref_slot_1", QT_TRANSLATE_NOOP("Legend", "Reference 1")},
    KeyText{"legend.ref_slot_2", QT_TRANSLATE_NOOP("Legend", "Reference 2")},
    KeyText{"legend.ref_slot_3", QT_TRANSLATE_NOOP("Legend", "Reference 3")},
    KeyText{"legend.ref_slot_4", QT_TRANSLATE_NOOP("Legend", "Reference 4")},
    KeyText{"legend.ref_slot_5", QT_TRANSLATE_NOOP("Legend", "Reference 5")},
    KeyText{"legend.ref_slot_6", QT_TRANSLATE_NOOP("Legend", "Reference 6")},
    KeyText{"legend.ref_slot_7", QT_TRANSLATE_NOOP("Legend", "Reference 7")},
    KeyText{"legend.skip", QT_TRANSLATE_NOOP("Legend", "Skip")},
    KeyText{"legend.grid_tu", QT_TRANSLATE_NOOP("Legend", "Transform block")},
    KeyText{"legend.grid_pu", QT_TRANSLATE_NOOP("Legend", "Prediction block")},
    KeyText{"legend.grid_cu", QT_TRANSLATE_NOOP("Legend", "Coding block")},
    KeyText{"legend.grid_ctu", QT_TRANSLATE_NOOP("Legend", "Superblock / CTU")},
    KeyText{"legend.slice_tile_boundary", QT_TRANSLATE_NOOP("Legend", "Slice / tile boundary")},
    KeyText{"legend.deblock_bs1", QT_TRANSLATE_NOOP("Legend", "Deblocking edge (weak)")},
    KeyText{"legend.deblock_bs2", QT_TRANSLATE_NOOP("Legend", "Deblocking edge (strong)")},
    KeyText{"legend.intra_direction", QT_TRANSLATE_NOOP("Legend", "Intra direction")},
    KeyText{"legend.mv_l1", QT_TRANSLATE_NOOP("Legend", "Motion vector L1")},
    KeyText{"legend.mv_l0", QT_TRANSLATE_NOOP("Legend", "Motion vector L0")},
    KeyText{"legend.mv_bi", QT_TRANSLATE_NOOP("Legend", "Motion vector bi-pred")},
    KeyText{"legend.hover", QT_TRANSLATE_NOOP("Legend", "Hover")},
    KeyText{"legend.selection", QT_TRANSLATE_NOOP("Legend", "Selection")},
    KeyText{"legend.labels", QT_TRANSLATE_NOOP("Legend", "Labels")},
    KeyText{"legend.probe", QT_TRANSLATE_NOOP("Legend", "Pixel probe")},
    KeyText{"legend.selection_rect", QT_TRANSLATE_NOOP("Legend", "Selection rectangle")},
};

QString legend_name(const char* key) {
  for (const KeyText& k : kLegendText) {
    if (QLatin1StringView(k.key) == QLatin1StringView(key)) {
      return QCoreApplication::translate("Legend", k.text);
    }
  }
  return QString::fromLatin1(key);
}

QString shape_name(ovt::render::LegendShape s) {
  switch (s) {
    case ovt::render::LegendShape::Fill:
      return QStringLiteral("fill");
    case ovt::render::LegendShape::Line:
      return QStringLiteral("line");
    case ovt::render::LegendShape::Arrow:
      return QStringLiteral("arrow");
    case ovt::render::LegendShape::Hatch:
      return QStringLiteral("hatch");
    case ovt::render::LegendShape::Gradient:
      return QStringLiteral("gradient");
    case ovt::render::LegendShape::Text:
      return QStringLiteral("text");
  }
  return QStringLiteral("fill");
}

QString mode_action_prefix() {
  return QStringLiteral("overlays.mode.f");
}

}  // namespace

const std::array<ModePreset, 12>& overlayPresets() {
  return kPresets;
}

std::array<OverlayModes::ModeState, 12> OverlayModes::initialStates() {
  std::array<ModeState, 12> s{};
  for (std::size_t i = 0; i < s.size(); ++i) {
    s.at(i).layers = kPresets.at(i).layers;
  }
  return s;
}

void OverlayModes::setMode(int key) {
  key = std::clamp(key, 1, 12);
  if (key == mode_) {
    return;
  }
  mode_ = key;
  highlight_class_ = 0xFFU;
  touch();
  refresh_bindings();  // the new mode may need block data
}

void OverlayModes::setShowPicture(bool on) {
  if (state().picture != on) {
    state().picture = on;
    touch();
  }
}

void OverlayModes::setLegendVisible(bool on) {
  if (legend_visible_ != on) {
    legend_visible_ = on;
    touch();
  }
}

void OverlayModes::setHex(bool on) {
  if (hex_ != on) {
    hex_ = on;
    touch();
  }
}

void OverlayModes::setCvdPalette(bool on) {
  if (cvd_ != on) {
    cvd_ = on;
    touch();
  }
}

bool OverlayModes::falseColor() const {
  return preset().false_color;
}

int OverlayModes::stage() const {
  return static_cast<int>(preset().stage);
}

void OverlayModes::setLut(int lut) {
  const auto v = static_cast<ovt::render::Lut>(std::clamp(lut, 0, 4));
  if (v != lut_) {
    lut_ = v;
    touch();
  }
}

void OverlayModes::setHeatmapAlpha(double alpha) {
  const auto v = static_cast<float>(std::clamp(alpha, 0.0, 1.0));
  if (v != heatmap_alpha_) {
    heatmap_alpha_ = v;
    touch();
  }
}

void OverlayModes::setHeatmapAuto(bool on) {
  if (heatmap_auto_ != on) {
    heatmap_auto_ = on;
    touch();
  }
}

void OverlayModes::setHeatmapMin(double v) {
  const auto f = static_cast<float>(v);
  if (std::isfinite(f) && f != heatmap_min_) {
    heatmap_min_ = f;
    touch();
  }
}

void OverlayModes::setHeatmapMax(double v) {
  const auto f = static_cast<float>(v);
  if (std::isfinite(f) && f != heatmap_max_) {
    heatmap_max_ = f;
    touch();
  }
}

void OverlayModes::setCodec(const QString& codec) {
  if (codec_ != codec) {
    codec_ = codec;
    touch();
  }
}

void OverlayModes::setHasAnalysis(bool on) {
  if (has_analysis_ != on) {
    has_analysis_ = on;
    touch();
  }
}

void OverlayModes::setHighlightClass(quint32 layer_bit) {
  if (highlight_class_ != layer_bit) {
    highlight_class_ = layer_bit;
    touch();
  }
}

void OverlayModes::bind(QObject* host, QObject* selection, QObject* sessions) {
  if (host_ != nullptr) {
    disconnect(host_, nullptr, this, nullptr);
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  host_ = qobject_cast<AnalysisHost*>(host);
  selection_ = qobject_cast<SelectionModel*>(selection);
  sessions_ = qobject_cast<StreamSessions*>(sessions);
  if (host_ != nullptr) {
    connect(host_, &AnalysisHost::storeChanged, this, [this] { connect_store(); });
  }
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, [this] { refresh_bindings(); });
  }
  if (sessions_ != nullptr) {
    connect(sessions_, &StreamSessions::activeChanged, this, [this] { refresh_bindings(); });
    connect(sessions_, &StreamSessions::analysisAvailabilityChanged, this, [this] { refresh_bindings(); });
  }
  connect_store();
}

void OverlayModes::connect_store() {
  if (store_ != nullptr) {
    disconnect(store_, nullptr, this, nullptr);
  }
  store_ = host_ != nullptr ? host_->store() : nullptr;
  if (store_ != nullptr) {
    connect(store_, &FrameAnalysisStore::arrived, this, [this] { refresh_bindings(); });
  }
  refresh_bindings();
}

// hasAnalysis: the frame on screen has a FrameAnalysis; codec: the open stream's. Also tells the store that an overlay
// mode needing block data is on (the "press A" band) and, with Auto-analyse on, asks for the frame (§11.4.2).
void OverlayModes::refresh_bindings() {
  if (sessions_ != nullptr) {
    switch (sessions_->activeCodec()) {  // ovt.fb.Codec
      case 1:
        setCodec(QStringLiteral("h264"));
        break;
      case 2:
        setCodec(QStringLiteral("h265"));
        break;
      case 3:
        setCodec(QStringLiteral("av1"));
        break;
      default:
        break;  // unknown: keep the last (the QP range is only known per codec)
    }
  }
  if (sessions_ != nullptr) {
    setAnalysisUnavailableReason(sessions_->analysisUnavailableReason());
  }
  const int frame_index = selection_ != nullptr ? selection_->frame_decode_index() : -1;
  const bool needs = preset().needs_analysis && no_plugin_reason_.isEmpty();
  if (store_ != nullptr) {
    store_->setOverlaysRequested(needs);
    if (needs && frame_index >= 0) {
      FrameId frame;
      frame.decode_index = frame_index;
      store_->requestIfAuto(frame);
    }
  }
  if (host_ != nullptr) {  // unbound (tests): the flag is the caller's
    setHasAnalysis(store_ != nullptr && frame_index >= 0 && store_->hasAnalysis(frame_index));
  }
}

QString OverlayModes::modeName() const {
  return QString::fromLatin1(preset().name);
}

QString OverlayModes::legendState() const {
  if (preset().layers == 0) {
    return QStringLiteral("hidden");
  }
  if (preset().needs_analysis && !no_plugin_reason_.isEmpty()) {
    return QStringLiteral("unavailable");  // Spec rc126 (#1623): no pending state, analysis can never arrive
  }
  if (preset().needs_analysis && !has_analysis_) {
    return QStringLiteral("pending");
  }
  return QStringLiteral("ready");
}

ovt::render::OverlayConfig OverlayModes::config() const {
  ovt::render::OverlayConfig cfg;
  cfg.layers = state().layers & kModeLayers;
  cfg.heatmap = preset().heatmap;
  cfg.label = preset().label;
  cfg.lut = lut_;
  cfg.heatmap_alpha = heatmap_alpha_;
  cfg.heatmap_min = heatmap_auto_ ? 0.0F : heatmap_min_;
  cfg.heatmap_max = heatmap_auto_ ? 0.0F : heatmap_max_;
  cfg.cvd_palette = cvd_;
  cfg.highlight_class = static_cast<std::uint8_t>(highlight_class_ & 0xFFU);
  return cfg;
}

bool OverlayModes::toggleGroup(std::uint32_t group, std::uint32_t fallback) {
  ModeState& s = state();
  if ((s.layers & group) != 0) {
    s.layers &= ~group;
  } else {
    const std::uint32_t restored = preset().layers & group;
    s.layers |= restored != 0 ? restored : fallback;
  }
  touch();
  return true;
}

bool OverlayModes::toggleLabels() {
  return toggleGroup(bit(OverlayLayer::Labels), bit(OverlayLayer::Labels));
}

bool OverlayModes::toggleGrid() {
  return toggleGroup(kGridBits, bit(OverlayLayer::GridCU));
}

bool OverlayModes::toggleMotionVectors() {
  return toggleGroup(kMvBits, kMvBits);
}

bool OverlayModes::toggleHeatmap() {
  if (preset().heatmap == HeatmapSource::None) {
    return false;  // nothing to colour: the bit alone would draw nothing
  }
  return toggleGroup(bit(OverlayLayer::Heatmap), bit(OverlayLayer::Heatmap));
}

bool OverlayModes::toggleDeblockEdges() {
  return toggleGroup(bit(OverlayLayer::DeblockEdges), bit(OverlayLayer::DeblockEdges));
}

bool OverlayModes::toggleSkipHatch() {
  return toggleGroup(bit(OverlayLayer::SkipHatch), bit(OverlayLayer::SkipHatch));
}

bool OverlayModes::toggleLayer(quint32 layer_bit) {
  if (layer_bit == 0 || (layer_bit & (layer_bit - 1)) != 0 || (layer_bit & kModeLayers) == 0) {
    return false;  // not exactly one mode layer
  }
  state().layers ^= layer_bit;
  touch();
  return true;
}

bool OverlayModes::handles(const QString& id) {
  static const QStringList kIds = {"overlays.picture",       "overlays.info",     "overlays.grid",
                                   "overlays.motionVectors", "overlays.heatmap",  "overlays.legend",
                                   "overlays.hex",           "overlays.dec",      "overlays.colourBlindSafe",
                                   "overlays.deblockEdges",  "overlays.skipHatch"};
  return id.startsWith(mode_action_prefix()) || kIds.contains(id);
}

bool OverlayModes::activate(const QString& id) {
  if (id.startsWith(mode_action_prefix())) {
    bool ok = false;
    const int key = id.mid(mode_action_prefix().size()).toInt(&ok);
    if (!ok || key < 1 || key > 12 || !modeAvailable(key)) {
      return false;
    }
    setMode(key);
    return true;
  }
  if (id == QLatin1String("overlays.picture")) {
    setShowPicture(!showPicture());
  } else if (id == QLatin1String("overlays.info")) {
    return toggleLabels();
  } else if (id == QLatin1String("overlays.grid")) {
    return toggleGrid();
  } else if (id == QLatin1String("overlays.motionVectors")) {
    return toggleMotionVectors();
  } else if (id == QLatin1String("overlays.heatmap")) {
    return toggleHeatmap();
  } else if (id == QLatin1String("overlays.legend")) {
    setLegendVisible(!legend_visible_);
  } else if (id == QLatin1String("overlays.hex")) {
    setHex(true);
  } else if (id == QLatin1String("overlays.dec")) {
    setHex(false);
  } else if (id == QLatin1String("overlays.colourBlindSafe")) {
    setCvdPalette(!cvd_);
  } else if (id == QLatin1String("overlays.deblockEdges")) {
    return toggleDeblockEdges();
  } else if (id == QLatin1String("overlays.skipHatch")) {
    return toggleSkipHatch();
  } else {
    return false;
  }
  return true;
}

bool OverlayModes::isChecked(const QString& id) const {
  if (id.startsWith(mode_action_prefix())) {
    return id.mid(mode_action_prefix().size()).toInt() == mode_;
  }
  const std::uint32_t layers = state().layers;
  if (id == QLatin1String("overlays.picture")) {
    return showPicture();
  }
  if (id == QLatin1String("overlays.info")) {
    return (layers & bit(OverlayLayer::Labels)) != 0;
  }
  if (id == QLatin1String("overlays.grid")) {
    return (layers & kGridBits) != 0;
  }
  if (id == QLatin1String("overlays.motionVectors")) {
    return (layers & kMvBits) != 0;
  }
  if (id == QLatin1String("overlays.heatmap")) {
    return (layers & bit(OverlayLayer::Heatmap)) != 0;
  }
  if (id == QLatin1String("overlays.legend")) {
    return legend_visible_;
  }
  if (id == QLatin1String("overlays.hex")) {
    return hex_;
  }
  if (id == QLatin1String("overlays.dec")) {
    return !hex_;
  }
  if (id == QLatin1String("overlays.colourBlindSafe")) {
    return cvd_;
  }
  if (id == QLatin1String("overlays.deblockEdges")) {
    return (layers & bit(OverlayLayer::DeblockEdges)) != 0;
  }
  if (id == QLatin1String("overlays.skipHatch")) {
    return (layers & bit(OverlayLayer::SkipHatch)) != 0;
  }
  return false;
}

void OverlayModes::setUnavailableModes(quint32 mask) {
  mask &= 0xFFFU;
  if (mask != unavailable_) {
    unavailable_ = mask;
    touch();
  }
}

void OverlayModes::setRendererCaps(quint32 unavailablePasses, bool measurementsAvailable) {
  if (unavailablePasses != renderer_passes_ || measurementsAvailable != renderer_measures_) {
    renderer_passes_ = unavailablePasses;
    renderer_measures_ = measurementsAvailable;
    touch();
  }
}

bool OverlayModes::renderer_can_draw(int key) const {
  if (key == kFalseColourMode) {
    return renderer_measures_;
  }
  return (renderer_passes_ & kModePasses.at(static_cast<std::size_t>(key - 1))) == 0;
}

bool OverlayModes::plugin_can_serve(int key) const {
  if ((unavailable_ & (1U << static_cast<unsigned>(key - 1))) != 0) {
    return false;
  }
  return no_plugin_reason_.isEmpty() || !kPresets.at(static_cast<std::size_t>(key - 1)).needs_analysis;
}

bool OverlayModes::modeAvailable(int key) const {
  return key >= 1 && key <= 12 && plugin_can_serve(key) && renderer_can_draw(key);
}

QString OverlayModes::modeReason(int key) const {
  if (key < 1 || key > 12 || no_plugin_reason_.isEmpty() ||
      !kPresets.at(static_cast<std::size_t>(key - 1)).needs_analysis) {
    return {};
  }
  return no_plugin_reason_;
}

void OverlayModes::setAnalysisUnavailableReason(const QString& reason) {
  if (reason == no_plugin_reason_) {
    return;
  }
  no_plugin_reason_ = reason;
  Q_EMIT changed();
}

QString OverlayModes::modeText(int key) const {
  if (key < 1 || key > 12) {
    return {};
  }
  QString name = QString::fromLatin1(kPresets.at(static_cast<std::size_t>(key - 1)).name);
  if (!plugin_can_serve(key)) {
    return name + QStringLiteral(" — ") + QCoreApplication::translate("Legend", "n/a (plugin)");
  }
  if (!renderer_can_draw(key)) {
    return name + QStringLiteral(" — ") + QCoreApplication::translate("Legend", "n/a (renderer)");
  }
  return name;
}

QString OverlayModes::modeAccessibleName(int key) const {
  if (key < 1 || key > 12) {
    return {};
  }
  const QString name = QString::fromLatin1(kPresets.at(static_cast<std::size_t>(key - 1)).name);
  return modeAvailable(key) ? name : name + QStringLiteral(", ") + QCoreApplication::translate("Legend", "unavailable");
}

QVariantList OverlayModes::legend() const {
  QVariantList out;
#if defined(OVT_HAVE_RENDER)
  ovt::render::OverlayConfig cfg;
  cfg.layers = (preset().layers | state().layers) & kModeLayers;
  std::array<ovt::render::LegendEntry, 40> buf{};
  const std::size_t n = std::min(ovt_render_legend(cfg, cvd_, buf.data(), buf.size()), buf.size());
  for (std::size_t i = 0; i < n; ++i) {
    const ovt::render::LegendEntry& e = buf.at(i);
    if (e.shape == ovt::render::LegendShape::Gradient) {
      continue;  // drawn from gradient()
    }
    const std::uint32_t rgba = e.rgba;
    QVariantMap m;
    // Spec rc126 (#1623): block data that can never arrive outranks a pass the renderer cannot run.
    const auto layer = static_cast<std::uint32_t>(e.layer);
    const bool served = no_plugin_reason_.isEmpty() || (layer & kHostLayers) != 0;
    const bool drawable = (renderer_passes_ & pass_of(layer)) == 0;
    QString name = legend_name(e.label_key);
    if (!served) {
      name += QStringLiteral(" — ") + QCoreApplication::translate("Legend", "n/a (plugin)");
    } else if (!drawable) {
      name += QStringLiteral(" — ") + QCoreApplication::translate("Legend", "n/a (renderer)");
    }
    m.insert(QStringLiteral("name"), name);
    m.insert(QStringLiteral("available"), served && drawable);
    m.insert(QStringLiteral("color"), QColor(static_cast<int>(rgba >> 24U), static_cast<int>((rgba >> 16U) & 0xFFU),
                                             static_cast<int>((rgba >> 8U) & 0xFFU), static_cast<int>(rgba & 0xFFU)));
    m.insert(QStringLiteral("shape"), shape_name(e.shape));
    m.insert(QStringLiteral("layer"), static_cast<quint32>(e.layer));
    m.insert(QStringLiteral("colorIndex"), static_cast<quint32>(e.color_index));  // §10.5.2 row; 0xFF = none
    m.insert(QStringLiteral("enabled"), (state().layers & static_cast<std::uint32_t>(e.layer)) != 0);
    out.push_back(m);
  }
#endif
  return out;
}

QVariantMap OverlayModes::gradient() const {
  const ModePreset& p = preset();
  if (p.heatmap == HeatmapSource::None || (state().layers & bit(OverlayLayer::Heatmap)) == 0) {
    return {};
  }
  QString label;
  QString unit;
  bool log_scale = false;
  double lo = 0;
  double hi = 0;
  bool known_range = false;
  switch (p.heatmap) {
    case HeatmapSource::QP:
      label = QCoreApplication::translate("Legend", "QP");
      lo = 0;
      hi = codec_ == QLatin1String("av1") ? 255 : 51;
      known_range = true;
      break;
    case HeatmapSource::BitsX8:
      label = QCoreApplication::translate("Legend", "bits");
      unit = QStringLiteral("bits");
      log_scale = true;
      break;
    case HeatmapSource::MvMagnitude:
      label = QCoreApplication::translate("Legend", "MV magnitude");
      unit = QStringLiteral("px");
      break;
    case HeatmapSource::TxSize:
      label = QCoreApplication::translate("Legend", "Transform size");
      break;
    case HeatmapSource::FilterIdx:
      label = QCoreApplication::translate("Legend", "Filter index");
      break;
    case HeatmapSource::RefIdx:
      label = QCoreApplication::translate("Legend", "Reference index");
      break;
    case HeatmapSource::IntraMode:
      label = QCoreApplication::translate("Legend", "Intra mode");
      break;
    case HeatmapSource::MetricMap:
    case HeatmapSource::Custom:
    case HeatmapSource::None:
      label = QCoreApplication::translate("Legend", "Metric");
      break;
  }
  if (!heatmap_auto_) {
    lo = static_cast<double>(heatmap_min_);
    hi = static_cast<double>(heatmap_max_);
    known_range = true;
  }
  QVariantMap m;
  m.insert(QStringLiteral("label"), label);
  m.insert(QStringLiteral("unit"), unit);
  m.insert(QStringLiteral("log"), log_scale);
  m.insert(QStringLiteral("auto"), heatmap_auto_);
  m.insert(QStringLiteral("hasRange"), known_range);
  m.insert(QStringLiteral("min"), lo);
  m.insert(QStringLiteral("max"), hi);
  return m;
}

QJsonObject OverlayModes::toJson() const {
  QJsonObject modes;
  for (std::size_t i = 0; i < states_.size(); ++i) {
    const ModeState& s = states_.at(i);
    QJsonObject o;
    if (s.layers != kPresets.at(i).layers) {
      o.insert(QStringLiteral("layers"), static_cast<double>(s.layers));
    }
    if (!s.picture) {
      o.insert(QStringLiteral("picture"), false);
    }
    if (!o.isEmpty()) {
      modes.insert(QStringLiteral("f%1").arg(i + 1), o);
    }
  }
  QJsonObject root;
  root.insert(QStringLiteral("mode"), mode_);
  root.insert(QStringLiteral("legend"), legend_visible_);
  root.insert(QStringLiteral("hex"), hex_);
  root.insert(QStringLiteral("cvd"), cvd_);
  root.insert(QStringLiteral("lut"), static_cast<int>(lut_));
  root.insert(QStringLiteral("modes"), modes);
  return root;
}

void OverlayModes::fromJson(const QJsonObject& obj) {
  states_ = initialStates();
  const QJsonObject modes = obj.value(QStringLiteral("modes")).toObject();
  for (std::size_t i = 0; i < states_.size(); ++i) {
    const QJsonObject o = modes.value(QStringLiteral("f%1").arg(i + 1)).toObject();
    if (o.contains(QStringLiteral("layers"))) {
      const double v = o.value(QStringLiteral("layers")).toDouble(-1);
      if (v >= 0 && v <= 4294967295.0) {
        states_.at(i).layers = static_cast<std::uint32_t>(v) & kModeLayers;
      }
    }
    states_.at(i).picture = o.value(QStringLiteral("picture")).toBool(true);
  }
  mode_ = std::clamp(obj.value(QStringLiteral("mode")).toInt(1), 1, 12);
  legend_visible_ = obj.value(QStringLiteral("legend")).toBool(true);
  hex_ = obj.value(QStringLiteral("hex")).toBool(false);
  cvd_ = obj.value(QStringLiteral("cvd")).toBool(false);
  lut_ = static_cast<ovt::render::Lut>(std::clamp(obj.value(QStringLiteral("lut")).toInt(0), 0, 4));
  touch();
}

}  // namespace ovt::app

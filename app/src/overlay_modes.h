// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Overlay modes F1-F12, the letter toggles and the Legend panel's data (chapter 11 §11.4.2, §11.3.3; WI-2.481).
//
// The §11.4.2 table is DATA (`overlayPresets()`), not code paths: a mode is a preset of OverlayConfig (chapter 10
// §10.2.5), the letter toggles edit the active mode's copy of it, and the copies persist per mode. OverlayModes is the
// QML singleton `OverlayModes`; the Picture host reads `config()` (C++) and the Legend panel binds `legend()` and
// `gradient()`, which come from `ovt_render_legend` (WI-2.439).
//
// `K` (colour-blind palette) sets OverlayConfig::cvd_palette (§10.2.5, 1.0-rc83), part of the WI-2.437 cache key.
// The Legend's hover highlight is `highlightClass`, the §10.5.2 colour-table row of the entry under the pointer
// (0xFF = none); config() writes it to OverlayConfig::highlight_class, a draw-time uniform (WI-2.431b, §11.3.3).

#ifndef OVT_APP_OVERLAY_MODES_H
#define OVT_APP_OVERLAY_MODES_H

#include <QtQml/qqmlregistration.h>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <cstdint>

#include "ovt/render/overlay_set.h"

namespace ovt::app {

class AnalysisHost;
class FrameAnalysisStore;
class SelectionModel;
class StreamSessions;

// The plane stage a mode shows (§11.4.2 "Stage"); Residual falls back to Recon where the plugin has no residual plane.
enum class ModeStage : std::uint8_t { Recon, Residual, PreDeblock, PreSaoOrCdef };

struct ModePreset {
  int key;               // 1..12 (F1..F12)
  const char* id;        // stable id, e.g. "coding_flow"
  const char* name;      // the spec wording of §11.4.2
  std::uint32_t layers;  // OverlayLayer bits
  ovt::render::HeatmapSource heatmap;
  ovt::render::LabelContent label;
  ModeStage stage;
  bool false_color;     // F12: ViewState.false_color = true
  bool needs_analysis;  // modes 1-10: a FrameAnalysis is required (§11.4.2)
};

// The §11.4.2 table, F1 first.
const std::array<ModePreset, 12>& overlayPresets();

class OverlayModes : public QObject {
  Q_OBJECT
  QML_NAMED_ELEMENT(OverlayModes)
  QML_SINGLETON
  Q_PROPERTY(int mode READ mode WRITE setMode NOTIFY changed)                              // 1..12
  Q_PROPERTY(bool showPicture READ showPicture WRITE setShowPicture NOTIFY changed)        // P
  Q_PROPERTY(bool legendVisible READ legendVisible WRITE setLegendVisible NOTIFY changed)  // L
  Q_PROPERTY(bool hex READ hex WRITE setHex NOTIFY changed)                                // H (D is !hex)
  Q_PROPERTY(bool cvdPalette READ cvdPalette WRITE setCvdPalette NOTIFY changed)           // K
  Q_PROPERTY(bool falseColor READ falseColor NOTIFY changed)                               // F12
  Q_PROPERTY(int stage READ stage NOTIFY changed)                                          // ModeStage
  Q_PROPERTY(int lut READ lut WRITE setLut NOTIFY changed)                                 // ovt::render::Lut
  Q_PROPERTY(double heatmapAlpha READ heatmapAlpha WRITE setHeatmapAlpha NOTIFY changed)
  Q_PROPERTY(bool heatmapAuto READ heatmapAuto WRITE setHeatmapAuto NOTIFY changed)
  Q_PROPERTY(double heatmapMin READ heatmapMin WRITE setHeatmapMin NOTIFY changed)
  Q_PROPERTY(double heatmapMax READ heatmapMax WRITE setHeatmapMax NOTIFY changed)
  Q_PROPERTY(QString codec READ codec WRITE setCodec NOTIFY changed)  // "h264", "h265", "av1"
  Q_PROPERTY(bool hasAnalysis READ hasAnalysis WRITE setHasAnalysis NOTIFY changed)
  Q_PROPERTY(quint32 highlightClass READ highlightClass WRITE setHighlightClass NOTIFY changed)
  Q_PROPERTY(QString modeName READ modeName NOTIFY changed)
  // legend() and gradient() as properties, so QML bindings re-evaluate when the mode, toggles or palette change.
  Q_PROPERTY(QVariantList legendEntries READ legend NOTIFY changed)
  Q_PROPERTY(QVariantMap heatmapGradient READ gradient NOTIFY changed)
  // Whether this build links libovt-render, i.e. whether legend() can list entries at all.
  Q_PROPERTY(bool hasRenderLegend READ hasRenderLegend CONSTANT)
  // "hidden" (no overlay in this mode), "pending" (the mode needs a FrameAnalysis that is missing) or "ready".
  Q_PROPERTY(QString legendState READ legendState NOTIFY changed)
  // SPEC-ASSUMPTION(#1623): why the open stream can never be analysed ("No analysis plugin for H.264 is installed"),
  // from StreamSessions when bound; empty while it can. Every mode that needs analysis then reads "n/a (plugin)".
  Q_PROPERTY(QString analysisUnavailableReason READ analysisUnavailableReason WRITE setAnalysisUnavailableReason NOTIFY
                 changed)

 public:
  OverlayModes() = default;

  [[nodiscard]] int mode() const noexcept { return mode_; }
  void setMode(int key);
  [[nodiscard]] bool showPicture() const { return state().picture; }
  void setShowPicture(bool on);
  [[nodiscard]] bool legendVisible() const noexcept { return legend_visible_; }
  void setLegendVisible(bool on);
  [[nodiscard]] bool hex() const noexcept { return hex_; }
  void setHex(bool on);
  [[nodiscard]] bool cvdPalette() const noexcept { return cvd_; }
  void setCvdPalette(bool on);
  [[nodiscard]] bool falseColor() const;
  [[nodiscard]] int stage() const;
  [[nodiscard]] int lut() const noexcept { return static_cast<int>(lut_); }
  void setLut(int lut);
  [[nodiscard]] double heatmapAlpha() const noexcept { return static_cast<double>(heatmap_alpha_); }
  void setHeatmapAlpha(double alpha);
  [[nodiscard]] bool heatmapAuto() const noexcept { return heatmap_auto_; }
  void setHeatmapAuto(bool on);
  [[nodiscard]] double heatmapMin() const noexcept { return static_cast<double>(heatmap_min_); }
  void setHeatmapMin(double v);
  [[nodiscard]] double heatmapMax() const noexcept { return static_cast<double>(heatmap_max_); }
  void setHeatmapMax(double v);
  [[nodiscard]] QString codec() const { return codec_; }
  void setCodec(const QString& codec);
  [[nodiscard]] bool hasAnalysis() const noexcept { return has_analysis_; }
  void setHasAnalysis(bool on);
  [[nodiscard]] quint32 highlightClass() const noexcept { return highlight_class_; }
  void setHighlightClass(quint32 layer_bit);
  [[nodiscard]] QString modeName() const;
  [[nodiscard]] QString legendState() const;
  [[nodiscard]] const QString& analysisUnavailableReason() const noexcept { return no_plugin_reason_; }
  void setAnalysisUnavailableReason(const QString& reason);
  [[nodiscard]] static constexpr bool hasRenderLegend() {
#if defined(OVT_HAVE_RENDER)
    return true;
#else
    return false;
#endif
  }

  // Connects the model to the application's singletons (Main.qml, after StreamSessions.bind): `hasAnalysis` follows the
  // FrameAnalysisStore of `host` for the frame `selection` names, `codec` follows the active track of `sessions`, and
  // a mode that needs block data asks the store for the frame (Preferences ▸ Decoding ▸ Auto-analyse, §11.4.2). Any
  // argument may be null.
  Q_INVOKABLE void bind(QObject* host, QObject* selection, QObject* sessions);

  // The OverlayConfig the Picture host passes to OverlayBuilder (selection, probe and hover are the host's).
  [[nodiscard]] ovt::render::OverlayConfig config() const;

  // Letter toggles of §11.4.2. Each edits the active mode's copy; a second press restores the preset's bits.
  // Returns whether the toggle changed anything (T on a mode without a heatmap source does not).
  Q_INVOKABLE bool toggleLabels();                  // I
  Q_INVOKABLE bool toggleGrid();                    // G: all Grid* bits
  Q_INVOKABLE bool toggleMotionVectors();           // M: all Mv* bits
  Q_INVOKABLE bool toggleHeatmap();                 // T
  Q_INVOKABLE bool toggleDeblockEdges();            // E
  Q_INVOKABLE bool toggleSkipHatch();               // S
  Q_INVOKABLE bool toggleLayer(quint32 layer_bit);  // a clicked Legend entry

  // The menu / shortcut action ids of Actions.qml and the Keymap ("overlays.mode.f3", "overlays.grid", ...).
  Q_INVOKABLE [[nodiscard]] static bool handles(const QString& action_id);
  Q_INVOKABLE bool activate(const QString& action_id);
  Q_INVOKABLE [[nodiscard]] bool isChecked(const QString& action_id) const;

  // Modes the plugin cannot serve (bit n-1 = F<n>): shown disabled as "n/a (plugin)", never as an empty picture.
  Q_INVOKABLE void setUnavailableModes(quint32 mask);
  // SPEC-ASSUMPTION(#1530): what the picture's renderer cannot draw (VideoSurface::caps(): OverlayPass bits, and
  // whether it measures). A mode that needs such a pass is shown disabled as "n/a (renderer)".
  Q_INVOKABLE void setRendererCaps(quint32 unavailablePasses, bool measurementsAvailable);
  Q_INVOKABLE [[nodiscard]] bool modeAvailable(int key) const;
  // "Prediction", "Motion vectors — n/a (plugin)" or "Prediction — n/a (renderer)".
  Q_INVOKABLE [[nodiscard]] QString modeText(int key) const;
  // The accessible name: "Prediction" or "Prediction, unavailable".
  Q_INVOKABLE [[nodiscard]] QString modeAccessibleName(int key) const;
  // The tooltip of mode `key` while it reads "n/a (plugin)" because no analysis can exist (#1623); "" otherwise.
  Q_INVOKABLE [[nodiscard]] QString modeReason(int key) const;

  // Legend panel: one entry per colour, {name, color (QColor), shape, layer, enabled, available, gradient}. A layer
  // the mode offers but the user turned off stays listed with enabled = false, so a click turns it back on. A layer
  // the renderer cannot draw has available = false and its name ends in "n/a (renderer)".
  Q_INVOKABLE [[nodiscard]] QVariantList legend() const;
  // The heatmap bar: {label, min, max, unit, log, auto}; empty without a heatmap. QP spans 0-51 (H.264, H.265) and
  // 0-255 (AV1) whatever the frame holds.
  Q_INVOKABLE [[nodiscard]] QVariantMap gradient() const;

  // Per-mode persistence (`panel_state`, §11.2.5): only what differs from the preset is written.
  [[nodiscard]] QJsonObject toJson() const;
  void fromJson(const QJsonObject& obj);

 Q_SIGNALS:
  void changed();

 private:
  struct ModeState {
    std::uint32_t layers = 0;
    bool picture = true;
  };
  [[nodiscard]] bool renderer_can_draw(int key) const;
  // The plugin cannot serve mode `key`: a field it lacks (unavailable_), or no analysis at all (#1623).
  [[nodiscard]] bool plugin_can_serve(int key) const;
  [[nodiscard]] const ModeState& state() const { return states_.at(static_cast<std::size_t>(mode_ - 1)); }
  ModeState& state() { return states_.at(static_cast<std::size_t>(mode_ - 1)); }
  [[nodiscard]] const ModePreset& preset() const { return overlayPresets().at(static_cast<std::size_t>(mode_ - 1)); }
  bool toggleGroup(std::uint32_t group, std::uint32_t fallback);
  void touch() { Q_EMIT changed(); }
  void refresh_bindings();
  void connect_store();

  int mode_ = 1;
  std::array<ModeState, 12> states_ = initialStates();
  static std::array<ModeState, 12> initialStates();
  bool legend_visible_ = true;
  bool hex_ = false;
  bool cvd_ = false;
  ovt::render::Lut lut_ = ovt::render::Lut::Viridis;
  float heatmap_alpha_ = 0.6F;
  bool heatmap_auto_ = true;
  float heatmap_min_ = 0;
  float heatmap_max_ = 0;
  QString codec_ = QStringLiteral("h265");
  bool has_analysis_ = false;
  std::uint32_t highlight_class_ = 0xFFU;  // OverlayConfig::highlight_class; 0xFF = none
  std::uint32_t unavailable_ = 0;
  QString no_plugin_reason_;
  std::uint32_t renderer_passes_ = 0;  // setRendererCaps(): OverlayPass bits the renderer cannot run
  bool renderer_measures_ = true;
  QPointer<AnalysisHost> host_;
  QPointer<SelectionModel> selection_;
  QPointer<StreamSessions> sessions_;
  QPointer<FrameAnalysisStore> store_;
};

}  // namespace ovt::app

#endif  // OVT_APP_OVERLAY_MODES_H

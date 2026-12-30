// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The models behind the HDR panel (chapter 11 §11.3.14) and the Display Capabilities panel (§11.3.15); WI-1.462.
//
//  - HdrMetadataModel (QML singleton `HdrMetadataModel`): the Metadata tab. One row per HDR/colour item with its value
//    and provenance (`container colr/mdcv/clli`, `SEI #unit`, `OBU #unit`, `DV RPU`), merged by the core into one
//    HdrMetadata table (chapter 8 §8.10, `ovt_container_hdr_metadata`), and one ⚠ row per Diagnostic the core attached
//    (e.g. `CNT-5001` when the container `colr` and the SPS VUI disagree, #1269). The model only displays: the
//    classification, the consistency check and the diagnostics all come from the core (FR-GUI-101).
//  - HdrViewSettings (QML singleton `HdrView`): the Display tab controls, i.e. the HDR fields of the Picture panel's
//    ViewState (§10.2.3: tone map, gamut map, clip nits, target peak override, false colour, gamut-clip overlay,
//    dither) plus the "HDR output" request and the macOS encoding choice that the NATIVE host (WI-1.463) acts on.
//  - DisplayCapsModel (QML singleton `DisplayCaps`): the §10.4.5 "Panel contents" table of display_probe() (WI-1.407),
//    re-probe, the test-pattern toggle, Copy report, and the status-bar text of FR-GUI-016.
//
// HdrMetadataModel follows the active file through bind(StreamSessions) (Main.qml, #1262): the open job reads
// the chosen track's table with ovt_container_hdr_metadata, the model shows it once the index is ready and clears it on
// switch and close. The Measurements tab shows declared values only (#682), and the test pattern is a property the
// Picture host draws once it can.
//
// None of the three needs a renderer: where libovt-render is not linked (distro Qt < 6.7, the model tests) the probe
// reports "none" with the reason, so the panels and the tests run everywhere.

#ifndef OVT_APP_MODELS_HDR_METADATA_MODEL_H
#define OVT_APP_MODELS_HDR_METADATA_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractListModel>
#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <vector>

#include "color_override.h"
#include "ovt/color.h"

namespace ovt::app {

// ---- Metadata ---------------------------------------------------------------------------------------------------

// The fields of ovt_ColorDescription (backbone §0.5.6) the Metadata tab shows, in the struct's units.
struct HdrColor {
  int primaries = 2;  // H.273 code points; 2 = unspecified
  int transfer = 2;
  int matrix = 2;
  int full_range = 0;
  std::array<std::array<int, 2>, 3> mdcv_primaries{};  // (x, y) in 0.00002 units, R, G, B (struct order)
  std::array<int, 2> mdcv_white_point{};
  std::uint32_t mdcv_max_luminance = 0;  // 0.0001 cd/m²
  std::uint32_t mdcv_min_luminance = 0;
  int max_cll = 0;  // cd/m²; 0 = absent
  int max_fall = 0;
  int chroma_siting = 0;  // 0 unknown, 1 left, 2 center, 3 top-left
};

// One place the core found or looked for HDR information (HdrSignal of ovt_container.fbs).
struct HdrSignalInfo {
  QString source;  // "colr", "mdcv", "clli", "dvcC", "dvvC", "av1C", "vpcC", "sps_vui", "sei_137", ...
  std::int64_t box_offset = -1;
  std::int64_t unit_index = -1;
  bool present = false;
  QString summary;
};

struct HdrDiagnostic {
  int severity = 1;  // Severity of ovt_model.fbs: 0 Info, 1 Warning, 2 Error, 3 Fatal
  QString code;
  QString message;
};

// The HdrMetadata table of one track, as the model needs it.
struct HdrInput {
  int kind = 0;  // HdrKind: 0 Unknown, 1 SDR, 2 HDR10, 3 HDR10Plus, 4 HLG, 5 DolbyVision, 6 PQ_NoStatic
  HdrColor color;
  int dv_profile = 0;
  int dv_level = 0;
  int dv_bl_compat_id = 0;
  bool dv_rpu_present = false;
  int hdr10plus_application_version = 0;
  int hdr10plus_num_windows = 0;
  std::vector<HdrSignalInfo> signal_list;
  bool box_vs_bitstream_mismatch = false;
  std::vector<HdrDiagnostic> diagnostics;
  // True when the input is the stream's own ovt_ColorDescription (ovt_stream_color, WI-1.240b), not an HdrMetadata
  // table: there is no classification, every row's source is the bitstream, and HDR10+ is known by presence only.
  bool bitstream_only = false;
  bool hdr10plus_present = false;
};

struct HdrRow {
  QString item;
  QString value;
  QString provenance;
  bool warning = false;  // ⚠: a core diagnostic, or a colour row the core found inconsistent
  QString code;          // the diagnostic code of a ⚠ row ("CNT-5001"), else empty
};

class HdrMetadataModel : public QAbstractListModel {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  Q_PROPERTY(bool hasMetadata READ has_metadata NOTIFY metadataChanged)
  // "HDR10", "HLG", "Dolby Vision", …; "SDR (BT.709)" for SDR content (§11.3.14 States).
  Q_PROPERTY(QString kindText READ kind_text NOTIFY metadataChanged)
  Q_PROPERTY(bool isSdr READ is_sdr NOTIFY metadataChanged)
  // The Display tab's Dolby label: "Dolby Vision profile 8.1, level 6"; empty without Dolby Vision.
  Q_PROPERTY(QString dolbyLabel READ dolby_label NOTIFY metadataChanged)
  // The status bar's HDR/DV label (§11.2.4, WI-1.474): "PQ BT.2020 · MaxCLL 1000", "HLG BT.2020", or the Dolby label;
  // empty for SDR and without a file.
  Q_PROPERTY(QString statusLabel READ status_label NOTIFY metadataChanged)
  // Declared CTA-861.3 values for the Measurements tab (0 = not declared).
  Q_PROPERTY(int declaredMaxCll READ declared_max_cll NOTIFY metadataChanged)
  Q_PROPERTY(int declaredMaxFall READ declared_max_fall NOTIFY metadataChanged)
  // The mastering display volume as the ISOBMFF `mdcv` box and the bitstream (SEI 137, AV1 metadata
  // type 2) declare it, in the core's summary text (§14.10.3 script 5); empty when that source is absent.
  Q_PROPERTY(QString mdcvFromBox READ mdcv_from_box NOTIFY metadataChanged)
  Q_PROPERTY(QString mdcvFromSei READ mdcv_from_sei NOTIFY metadataChanged)
  Q_PROPERTY(int warningCount READ warning_count NOTIFY metadataChanged)
  // What the Metadata tab says while there is no table: "No HDR metadata (open a file)." without a file, else why the
  // core has none for it.
  Q_PROPERTY(QString emptyText READ empty_text NOTIFY metadataChanged)

 public:
  enum Role { ItemRole = Qt::UserRole + 1, ValueRole, ProvenanceRole, WarningRole, CodeRole };
  Q_ENUM(Role)

  HdrMetadataModel() = default;

  // An HdrMetadata FlatBuffer (as ovt_container_hdr_metadata returns it). False, and the model cleared, when the
  // buffer does not verify.
  bool setHdrMetadata(const QByteArray& flatbuffer);
  // The same table in the FlatBuffers JSON shape (field names of ovt_container.fbs; `color` as the 44-byte struct
  // image or as an object with the ovt_ColorDescription field names). For the test harness and `ovt probe --hdr`
  // output; false when `kind` is missing.
  Q_INVOKABLE bool setFromJson(const QVariantMap& json);
  // The stream's own colour description where the file has no HdrMetadata table (elementary streams, MPEG-TS;
  // WI-1.240b): rows with the source "Bitstream" and no classification.
  void setStreamColor(const ovt_ColorDescription& color);
  void setInput(HdrInput input);
  Q_INVOKABLE void clear();

  // Follows the StreamSessions singleton: the model shows the active file's table (#1262). Main.qml calls bind() like
  // StreamSessions.bind(); a method, not a QObject* property, so the singleton is never handed back to QML.
  Q_INVOKABLE void bind(QObject* sessions) { setSessions(sessions); }
  [[nodiscard]] QObject* sessions() const { return sessions_; }
  void setSessions(QObject* sessions);
  [[nodiscard]] QString empty_text() const;

  // {item, value, provenance, warning, code} of `row`, for tests and Copy.
  [[nodiscard]] Q_INVOKABLE QVariantMap row(int row) const;
  // The `HdrMetadata` table the core returned, as JSON ("Copy as JSON", WI-2.488c); empty when the table on show did
  // not come from the core (the stream's own colour description, a hand-fed test table) or there is none.
  [[nodiscard]] Q_INVOKABLE QString metadataJson() const;
  // The ⚠ row of the core diagnostic `code`, or -1.
  [[nodiscard]] Q_INVOKABLE int findCode(const QString& code) const;

  [[nodiscard]] bool has_metadata() const noexcept { return has_; }
  [[nodiscard]] QString kind_text() const;
  [[nodiscard]] bool is_sdr() const noexcept { return has_ && input_.kind == 1; }
  [[nodiscard]] QString dolby_label() const;
  [[nodiscard]] QString status_label() const;
  [[nodiscard]] int declared_max_cll() const noexcept { return input_.color.max_cll; }
  [[nodiscard]] QString mdcv_from_box() const;
  [[nodiscard]] QString mdcv_from_sei() const;
  [[nodiscard]] int declared_max_fall() const noexcept { return input_.color.max_fall; }
  [[nodiscard]] int warning_count() const;
  [[nodiscard]] const std::vector<HdrRow>& rows() const noexcept { return rows_; }

  // Provenance label of a signal: "container colr", "SPS VUI", "SEI #12", "OBU #3", "DV RPU #40".
  [[nodiscard]] static QString provenance(const HdrSignalInfo& signal);

  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

 Q_SIGNALS:
  void metadataChanged();

 private:
  void on_sessions_changed();
  void rebuild();
  void rebuild_static_rows();
  // The first present signal among `sources`, or nullptr.
  [[nodiscard]] const HdrSignalInfo* first_present(std::initializer_list<const char*> sources) const;

  HdrInput input_;
  QByteArray hdr_bytes_;  // the HdrMetadata table behind input_ (empty when input_ did not come from one)
  bool has_ = false;
  std::vector<HdrRow> rows_;
  QPointer<QObject> sessions_;
  QPointer<QObject> shown_session_;  // the StreamSession whose table is shown (null: none, or hand-fed)
  QString unavailable_;              // why the shown session has no table
};

// ---- Display tab (ViewState HDR fields) ---------------------------------------------------------------------------

class HdrViewSettings : public QObject {
  Q_OBJECT
  QML_NAMED_ELEMENT(HdrView)
  QML_SINGLETON
  // ToneMap of §10.2.3: 0 Auto, 1 BT.2390, 2 BT.2446a, 3 Spline, 4 Clip, 5 None.
  Q_PROPERTY(int toneMap MEMBER tone_map_ NOTIFY changed)
  // GamutMap: 0 Perceptual, 1 Relative, 2 Saturation, 3 Absolute, 4 Desaturate, 5 Darken, 6 Clip, 7 Highlight.
  Q_PROPERTY(int gamutMap MEMBER gamut_map_ NOTIFY changed)
  Q_PROPERTY(double clipNits MEMBER clip_nits_ NOTIFY changed)                       // ToneMap Clip threshold
  Q_PROPERTY(double targetPeakOverride MEMBER target_peak_override_ NOTIFY changed)  // 0 = from the display
  Q_PROPERTY(bool falseColor MEMBER false_color_ NOTIFY changed)                     // F12, §10.7.5
  Q_PROPERTY(bool gamutClipOverlay MEMBER gamut_clip_overlay_ NOTIFY changed)        // §10.7.8
  Q_PROPERTY(bool dither MEMBER dither_ NOTIFY changed)
  // macOS NATIVE encoding (§11.2.5 HDR group): 0 scRGB (extended linear), 1 system PQ. Used by WI-1.463.
  Q_PROPERTY(int macEncoding MEMBER mac_encoding_ NOTIFY changed)
  // "HDR output" (§11.3.2, View ▸ HDR output): the user's request for NATIVE mode; only honoured when the display is
  // HDR capable (R-ARCH-2). The NATIVE host (WI-1.463) acts on it.
  Q_PROPERTY(bool hdrOutput MEMBER hdr_output_ NOTIFY changed)
  // Colour override (FR-HDR-005, WI-1.472a; color_override.h): H.273 codes that replace the picture's own for display,
  // -1 = from the file. Range: 0 limited, 1 full. A value the field does not offer is ignored.
  Q_PROPERTY(int matrixOverride READ matrix_override WRITE set_matrix_override NOTIFY changed)
  Q_PROPERTY(int rangeOverride READ range_override WRITE set_range_override NOTIFY changed)
  Q_PROPERTY(int primariesOverride READ primaries_override WRITE set_primaries_override NOTIFY changed)
  Q_PROPERTY(int transferOverride READ transfer_override WRITE set_transfer_override NOTIFY changed)
  // True while any field is overridden, and the badge text ("range full, matrix BT.601"; "" without).
  Q_PROPERTY(bool colorOverrideActive READ color_override_active NOTIFY changed)
  Q_PROPERTY(QString colorOverrideText READ color_override_text NOTIFY changed)

 public:
  HdrViewSettings() = default;
  // Back to the ViewState defaults of §10.2.3, without a colour override.
  Q_INVOKABLE void reset();
  // Every field back to "from the file" (the Display tab's Clear, and a change of the active file).
  Q_INVOKABLE void clearColorOverride();
  // The combo entries of `field` ("matrix", "range", "primaries", "transfer"): [{code, label}], without "From file".
  [[nodiscard]] Q_INVOKABLE QVariantList colorChoices(const QString& field) const;
  // The short label of a code of `field` ("BT.709", "full", "PQ (SMPTE ST 2084)", …).
  [[nodiscard]] Q_INVOKABLE QString colorLabel(const QString& field, int code) const;

  [[nodiscard]] ColorOverride color_override() const noexcept { return override_; }
  [[nodiscard]] int matrix_override() const noexcept { return override_.matrix; }
  void set_matrix_override(int code) { set_override(ColorField::Matrix, override_.matrix, code); }
  [[nodiscard]] int range_override() const noexcept { return override_.range; }
  void set_range_override(int code) { set_override(ColorField::Range, override_.range, code); }
  [[nodiscard]] int primaries_override() const noexcept { return override_.primaries; }
  void set_primaries_override(int code) { set_override(ColorField::Primaries, override_.primaries, code); }
  [[nodiscard]] int transfer_override() const noexcept { return override_.transfer; }
  void set_transfer_override(int code) { set_override(ColorField::Transfer, override_.transfer, code); }
  [[nodiscard]] bool color_override_active() const noexcept { return override_.active(); }
  [[nodiscard]] QString color_override_text() const { return color_override_summary(override_); }

 Q_SIGNALS:
  void changed();

 private:
  int tone_map_ = 0;
  int gamut_map_ = 0;
  double clip_nits_ = 1000.0;
  double target_peak_override_ = 0.0;
  bool false_color_ = false;
  bool gamut_clip_overlay_ = false;
  bool dither_ = true;
  int mac_encoding_ = 0;
  bool hdr_output_ = false;
  ColorOverride override_;

  void set_override(ColorField field, int& slot, int code);
};

// ---- Display Capabilities -----------------------------------------------------------------------------------------

// render::DisplayCaps (chapter 10 §10.4.5) without the render headers.
struct DisplayCapsInfo {
  bool hdr_capable = false;
  bool hdr_active = false;
  float headroom = 1.0F;
  float potential_headroom = 1.0F;
  float sdr_white_nits = 203.0F;  // NaN = "relative" (macOS)
  float max_nits = 0.0F;          // 0 = unknown
  float min_nits = 0.0F;
  float max_fall_nits = 0.0F;
  bool supports_pq = false;
  bool supports_hlg = false;
  bool supports_scrgb = false;
  bool wide_gamut = false;
  QString primaries_name = QStringLiteral("unknown");
  QString source = QStringLiteral("none");
  QString reason;
  QString platform_detail;
};

class DisplayCapsModel : public QAbstractListModel {
  Q_OBJECT
  QML_NAMED_ELEMENT(DisplayCaps)
  QML_SINGLETON
  Q_PROPERTY(bool hdrCapable READ hdr_capable NOTIFY capsChanged)
  Q_PROPERTY(bool hdrActive READ hdr_active NOTIFY capsChanged)
  // The current EDR headroom (§10.4.5 `headroom`, 1.0 = SDR): the NATIVE host's DisplayTarget.headroom (WI-1.463).
  Q_PROPERTY(double headroom READ headroom NOTIFY capsChanged)
  // Why the display is not HDR capable ("display has no EDR headroom", "X11 session", …); empty when capable.
  Q_PROPERTY(QString reason READ reason NOTIFY capsChanged)
  // FR-GUI-016 status-bar text: "SDR", "HDR headroom 4.0×" or "PQ pass-through".
  Q_PROPERTY(QString statusText READ status_text NOTIFY capsChanged)
  Q_PROPERTY(bool probing READ probing NOTIFY probingChanged)
  Q_PROPERTY(QDateTime lastProbe READ last_probe NOTIFY capsChanged)
  // Set by the panel from the Screen attached property of the window hosting the Picture.
  Q_PROPERTY(QString screenName READ screen_name WRITE set_screen_name NOTIFY capsChanged)
  // The surface's output encoding in use: "Srgb8" (EMBEDDED), "ScRgbLinear16F", "Pq10", "Hlg10"; set by the host.
  Q_PROPERTY(QString outputEncoding READ output_encoding WRITE set_output_encoding NOTIFY capsChanged)
  // libplacebo version and pl_gpu name, reported by the surface's host; empty = not reported yet.
  Q_PROPERTY(QString rendererInfo READ renderer_info WRITE set_renderer_info NOTIFY capsChanged)
  // "Show test pattern" (pq_patches_1000 into the surface; the Picture host draws it while this is on).
  Q_PROPERTY(bool testPattern READ test_pattern WRITE set_test_pattern NOTIFY testPatternChanged)

 public:
  enum Role { KeyRole = Qt::UserRole + 1, ValueRole, UnknownRole };
  Q_ENUM(Role)
  using Prober = std::function<DisplayCapsInfo()>;

  DisplayCapsModel();
  ~DisplayCapsModel() override;
  DisplayCapsModel(const DisplayCapsModel&) = delete;
  DisplayCapsModel& operator=(const DisplayCapsModel&) = delete;
  DisplayCapsModel(DisplayCapsModel&&) = delete;
  DisplayCapsModel& operator=(DisplayCapsModel&&) = delete;

  // Replaces display_probe() (tests). An empty function restores the default prober.
  void setProber(Prober prober);
  // Re-probe: `probing` goes true, the probe runs on the next event-loop turn, then the table updates.
  Q_INVOKABLE void reprobe();
  // Probes now (no spinner). QML: AndroidShell.qml's display test request (a later request must not be overwritten).
  Q_INVOKABLE void probeNow();
  // Shows `caps` as if probed (tests; the §10.4.5 field names, e.g. {"hdr_capable": false, "reason": "…"}).
  Q_INVOKABLE void setCaps(const QVariantMap& caps);
  void setInfo(const DisplayCapsInfo& info);
  // The table as "key: value" lines, and the same copied to the clipboard.
  [[nodiscard]] Q_INVOKABLE QString reportText() const;
  Q_INVOKABLE void copyReport() const;
  [[nodiscard]] Q_INVOKABLE QVariantMap row(int row) const;

  [[nodiscard]] bool hdr_capable() const noexcept { return info_.hdr_capable; }
  [[nodiscard]] bool hdr_active() const noexcept { return info_.hdr_active; }
  [[nodiscard]] double headroom() const noexcept { return static_cast<double>(info_.headroom); }
  [[nodiscard]] QString reason() const { return info_.hdr_capable ? QString() : info_.reason; }
  [[nodiscard]] QString status_text() const;
  [[nodiscard]] bool probing() const noexcept { return probing_; }
  [[nodiscard]] QDateTime last_probe() const { return last_probe_; }
  [[nodiscard]] QString screen_name() const { return screen_name_; }
  void set_screen_name(const QString& name);
  [[nodiscard]] QString output_encoding() const { return output_encoding_; }
  void set_output_encoding(const QString& encoding);
  [[nodiscard]] QString renderer_info() const { return renderer_info_; }
  void set_renderer_info(const QString& info);
  [[nodiscard]] bool test_pattern() const noexcept { return test_pattern_; }
  void set_test_pattern(bool on);

  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

 Q_SIGNALS:
  void capsChanged();
  void probingChanged();
  void testPatternChanged();

 private:
  struct Row {
    QString key;
    QString value;
    bool unknown = false;  // shown as "—" with the reason
  };
  void rebuild();
  static DisplayCapsInfo default_probe();

  Prober prober_;
  DisplayCapsInfo info_;
  std::vector<Row> rows_;
  QDateTime last_probe_;
  QString screen_name_;
  QString output_encoding_ = QStringLiteral("Srgb8");
  QString renderer_info_;
  bool probing_ = false;
  bool test_pattern_ = false;
  // Android (WI-4.458): libovt-render's re-probe hook, fed by Kotlin's display reports on the Android main thread.
  // Released first in the destructor, which waits for a callback in flight. Type-erased (a render::detail::
  // DisplayWatcher) so that builds without libovt-render need no render header here.
  std::shared_ptr<void> watcher_;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_HDR_METADATA_MODEL_H

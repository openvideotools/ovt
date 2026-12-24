// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// CompareController (chapter 11 §11.3.2, §11.4.1; WI-2.486). See compare_controller.h.

#include "compare_controller.h"

#include <QPoint>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

#include "project.h"
#include "stream_session.h"

namespace ovt::app {

namespace {

constexpr const char* kFindOrigin = "compare";

// CompareMode::Kind indices of chapter 10 §10.2.4: Single, SideBySide, Split, Overlay, Difference, Flicker.
constexpr std::array<int, CompareController::kModeCount> kKindOfMode = {0, 1, 2, 2, 3, 4, 5};

}  // namespace

CompareController::CompareController(QObject* parent) : QObject(parent) {}

CompareController::~CompareController() = default;

// ---- Mode ----------------------------------------------------------------------------------------------------------

QStringList CompareController::mode_names() {
  return {tr("Single"),  tr("Side by side"), tr("Split vertical"), tr("Split horizontal"),
          tr("Overlay"), tr("Difference"),   tr("Flicker")};
}

int CompareController::kind() const noexcept {
  return kKindOfMode[static_cast<std::size_t>(std::clamp(mode_, 0, kModeCount - 1))];
}

void CompareController::set_mode(int mode) {
  if (mode < 0 || mode >= kModeCount || mode == mode_) {
    return;
  }
  // A mode other than Single needs B, and compare is single-surface only (§11.3.2).
  if (mode != Single && (!has_b() || dual_view_)) {
    return;
  }
  mode_ = mode;
  Q_EMIT modeChanged();
}

void CompareController::nextMode() {
  if (!has_b() || dual_view_) {
    return;
  }
  set_mode((mode_ + 1) % kModeCount);
}

void CompareController::previousMode() {
  if (!has_b() || dual_view_) {
    return;
  }
  set_mode((mode_ + kModeCount - 1) % kModeCount);
}

void CompareController::swapAB() {
  if (!has_b() || dual_view_) {
    return;
  }
  swapped_ = !swapped_;
  Q_EMIT swapRequested();
  Q_EMIT bChanged();
}

void CompareController::gainUp() {
  set_diff_gain(diff_gain_ * 2);
}

void CompareController::gainDown() {
  set_diff_gain(diff_gain_ / 2);
}

void CompareController::toggleFalseColour() {
  set_diff_false_colour(!diff_false_colour_);
}

// ---- Parameters ----------------------------------------------------------------------------------------------------

void CompareController::set_split_position(double fraction) {
  const double v = std::clamp(std::isfinite(fraction) ? fraction : 0.5, 0.0, 1.0);
  if (v == split_position_) {
    return;
  }
  split_position_ = v;
  Q_EMIT paramsChanged();
}

void CompareController::dragDivider(double pos, double extent) {
  if (extent > 0) {
    set_split_position(pos / extent);
  }
}

void CompareController::set_overlay_alpha(double alpha) {
  const double v = std::clamp(std::isfinite(alpha) ? alpha : 0.5, 0.0, 1.0);
  if (v == overlay_alpha_) {
    return;
  }
  overlay_alpha_ = v;
  Q_EMIT paramsChanged();
}

void CompareController::set_diff_gain(int gain) {
  // The gain steps through 1, 2, 4, ... 64; any other value snaps down to the power of two at or below it.
  int g = kMinGain;
  while (g * 2 <= std::clamp(gain, kMinGain, kMaxGain)) {
    g *= 2;
  }
  if (g == diff_gain_) {
    return;
  }
  diff_gain_ = g;
  Q_EMIT paramsChanged();
}

void CompareController::set_diff_false_colour(bool on) {
  if (on == diff_false_colour_) {
    return;
  }
  diff_false_colour_ = on;
  Q_EMIT paramsChanged();
}

void CompareController::set_flicker_period_ms(int ms) {
  const int v = std::clamp(ms, 50, 5000);
  if (v == flicker_period_ms_) {
    return;
  }
  flicker_period_ms_ = v;
  Q_EMIT paramsChanged();
}

// ---- Slot B --------------------------------------------------------------------------------------------------------

QString CompareController::b_source() const {
  switch (b_source_) {
    case BSource::File:
      return QStringLiteral("file");
    case BSource::Memory:
      return QStringLiteral("memory");
    case BSource::None:
      break;
  }
  return QStringLiteral("none");
}

void CompareController::set_b(BSource source) {
  if (source == b_source_) {
    return;
  }
  b_source_ = source;
  if (source == BSource::None) {
    swapped_ = false;
    if (mode_ != Single) {
      mode_ = Single;
      Q_EMIT modeChanged();
    }
  }
  Q_EMIT bChanged();
  Q_EMIT selectionBChanged();
}

void CompareController::forget_b_file() {
  b_file_.clear();
  b_shares_a_ = false;
  b_explicit_ = false;
}

void CompareController::setFileB(int frames) {
  forget_b_file();
  b_frames_ = std::max(frames, 0);
  set_b(frames > 0 ? BSource::File : BSource::None);
  Q_EMIT bChanged();
  Q_EMIT selectionBChanged();
}

void CompareController::setFileB(const QString& file_id) {
  const ProjectFile* file = project_ != nullptr && !file_id.isEmpty() ? project_->file(file_id) : nullptr;
  if (file_id.isEmpty() || (project_ != nullptr && (file == nullptr || file->raw_format.has_value()))) {
    clearB();
    return;
  }
  b_file_ = file_id;
  b_shares_a_ = project_ != nullptr && file_id == project_->activeFile();
  b_explicit_ = b_shares_a_;  // chosen on purpose: B stays on the active file when other files open
  has_alignment_ = false;
  b_frames_ = 0;
  set_b(BSource::File);
  refresh_frame_counts();
  Q_EMIT bChanged();
  Q_EMIT selectionBChanged();
}

// A and B are the frame counts of the streams of the active file and of B's file; a stream whose index is not ready
// has none yet, so SelectionB is empty rather than guessing (§11.4.1).
void CompareController::refresh_frame_counts() {
  if (sessions_ == nullptr) {
    return;
  }
  const auto frames_of = [](const StreamSession* session) {
    return session != nullptr && session->state() == StreamSession::State::Ready && session->indexModel() != nullptr
               ? session->indexModel()->frame_count()
               : 0;
  };
  const int a = frames_of(sessions_->activeSession());
  const int b = b_source_ == BSource::File && !b_file_.isEmpty() ? frames_of(sessions_->session(b_file_)) : b_frames_;
  if (a != a_frames_ || b != b_frames_) {
    a_frames_ = a;
    b_frames_ = b;
    Q_EMIT selectionBChanged();
  }
}

void CompareController::bindProject(QObject* project) {
  auto* p = qobject_cast<Project*>(project);
  if (project_ == p) {
    return;
  }
  if (project_ != nullptr) {
    disconnect(project_, nullptr, this, nullptr);
  }
  project_ = p;
  if (project_ != nullptr) {
    connect(project_, &Project::filesChanged, this, [this] { on_files_changed(); });
  }
  on_files_changed();
}

void CompareController::bindSessions(QObject* sessions) {
  auto* s = qobject_cast<StreamSessions*>(sessions);
  if (sessions_ == s) {
    return;
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  sessions_ = s;
  if (sessions_ != nullptr) {
    connect(sessions_, &StreamSessions::indexReady, this, [this] { refresh_frame_counts(); });
    connect(sessions_, &StreamSessions::activeChanged, this, [this] { refresh_frame_counts(); });
  }
  refresh_frame_counts();
}

// The first file other than the active one, a reference/distorted file first; raw files have no stream. Empty when
// there is none.
QString CompareController::other_file() const {
  const QString active = project_->activeFile();
  QString chosen;
  for (const ProjectFile& f : project_->files()) {
    if (f.id == active || f.raw_format.has_value()) {
      continue;
    }
    if (f.role != FileRole::Single) {
      return f.id;
    }
    if (chosen.isEmpty()) {
      chosen = f.id;
    }
  }
  return chosen;
}

// The file that opened since the last change and may be B: a reference/distorted file other than the active one.
QString CompareController::opened_file() {
  const QString active = project_->activeFile();
  QString opened;
  QStringList ids;
  for (const ProjectFile& f : project_->files()) {
    ids.push_back(f.id);
    const bool candidate = f.id != active && f.role != FileRole::Single && !f.raw_format.has_value();
    if (opened.isEmpty() && candidate && !known_files_.contains(f.id)) {
      opened = f.id;
    }
  }
  known_files_ = ids;
  return opened;
}

// The active-file rule of §11.3.2 (as Dual view's slot B): when B's file closes or becomes the active file, B moves to
// the first other file, a reference/distorted one first, and shares A when none is left. A B that was set to the
// active file on purpose (it shares A) stays; the fallback share moves on when a second file opens.
void CompareController::on_files_changed() {
  if (project_ == nullptr) {
    return;
  }
  const QString active = project_->activeFile();
  const QString opened = opened_file();  // only a file that opens may make a B of its own: a clearB stays cleared
  if (b_source_ == BSource::None) {
    if (!opened.isEmpty()) {
      setFileB(opened);  // §11.3.2: Compare "requires B: a file with role reference/distorted"
    }
    return;
  }
  if (b_source_ != BSource::File || b_file_.isEmpty()) {
    return;
  }
  if (b_file_ != active) {
    b_explicit_ = false;  // an explicit "B is the active file" ends when another file becomes active
  }
  if (project_->file(b_file_) == nullptr || (b_file_ == active && !b_explicit_)) {
    QString chosen = other_file();
    if (chosen.isEmpty()) {  // none left: B shares A, by fallback and not by choice
      const ProjectFile* a = project_->file(active);
      chosen = a != nullptr && !a->raw_format.has_value() ? active : QString();
    }
    if (chosen.isEmpty()) {
      clearB();
      return;
    }
    if (chosen != b_file_) {
      b_file_ = chosen;
      has_alignment_ = false;
    }
  }
  b_shares_a_ = b_file_ == active;
  refresh_frame_counts();
  Q_EMIT bChanged();
  Q_EMIT selectionBChanged();
}

void CompareController::setAsBFromMemory() {
  if (!dual_view_) {
    Q_EMIT snapshotRequested();
  }
}

void CompareController::snapshotTaken(bool ok) {
  if (!ok) {
    return;
  }
  // A snapshot is a single picture: B has one frame, which SelectionB shows for every A frame (index 0).
  forget_b_file();
  b_frames_ = 1;
  frame_offset_ = 0;
  has_alignment_ = false;
  set_b(BSource::Memory);
  Q_EMIT selectionBChanged();
}

void CompareController::clearB() {
  forget_b_file();
  set_b(BSource::None);
}

void CompareController::set_dual_view(bool on) {
  if (on == dual_view_) {
    return;
  }
  dual_view_ = on;
  if (on && mode_ != Single) {
    mode_ = Single;
    Q_EMIT modeChanged();
  }
  Q_EMIT dualViewChanged();
}

// ---- SelectionB ----------------------------------------------------------------------------------------------------

void CompareController::set_frame_offset(int offset) {
  if (offset == frame_offset_) {
    return;
  }
  frame_offset_ = offset;
  Q_EMIT selectionBChanged();
}

void CompareController::set_a_frame_count(int n) {
  if (n == a_frames_) {
    return;
  }
  a_frames_ = n;
  Q_EMIT selectionBChanged();
}

void CompareController::set_b_frame_count(int n) {
  if (n == b_frames_) {
    return;
  }
  b_frames_ = n;
  Q_EMIT selectionBChanged();
}

void CompareController::setAlignment(bool known, int offset) {
  if (known == has_alignment_ && (!known || offset == alignment_)) {
    return;
  }
  has_alignment_ = known;
  alignment_ = known ? offset : 0;
  Q_EMIT selectionBChanged();
}

int CompareController::selectionBFrame(int a_display_index) const {
  if (!has_b() || a_display_index < 0) {
    return -1;
  }
  int b = a_display_index;
  if (b_source_ == BSource::Memory) {
    b = 0;  // a snapshot has one picture
  } else if (frame_offset_ != 0) {
    b = a_display_index + frame_offset_;  // rule 1: the manual offset
  } else if (has_alignment_) {
    b = a_display_index + alignment_;  // rule 2: the metrics alignment
  }
  // Rules 1 to 3: outside B's frames, SelectionB is empty.
  return (b >= 0 && b < b_frames_) ? b : -1;
}

int CompareController::b_frame_index() const {
  return selectionBFrame(selection_ != nullptr ? selection_->frame_display_index() : -1);
}

// SPEC-ASSUMPTION(#1493): the pair-validity rule of the ruling on #1493 (8049512435), not yet in docs/spec/ §11.3.2:
// slot B holds exactly SelectionB's frame, or the modes show no B and Selection Info B reads "—".
bool CompareController::b_pair_exact() const {
  if (b_source_ != BSource::File || b_file_.isEmpty() || b_shares_a_) {
    return true;  // a bare frame count or a B that shares A's file (WI-2.486d) has no feed to wait for
  }
  const int b = b_frame_index();
  return b >= 0 && held_b_ == b;
}

void CompareController::setHeldB(int display_index) {
  if (held_b_ != display_index) {
    held_b_ = display_index;
    Q_EMIT selectionBChanged();
  }
}

// SPEC-ASSUMPTION(#1493): "—" until the pair is exact (see b_pair_exact).
QString CompareController::b_column_text() const {
  const int b = b_frame_index();
  return b < 0 || !b_pair_exact() ? QStringLiteral("—") : QString::number(b);
}

// ---- First mismatch ------------------------------------------------------------------------------------------------

void CompareController::setJobRunner(JobRunner runner) {
  runner_ = std::move(runner);
}

void CompareController::finish_find(const QString& status) {
  finding_ = false;
  find_status_ = status;
  Q_EMIT findingChanged();
}

// SPEC-ASSUMPTION(#729): no job runner until WI-3.450 (core compare job) and WI-2.171 (decoder) land.
bool CompareController::findFirstMismatch() {
  if (finding_) {
    return false;
  }
  if (!has_b()) {
    find_status_ = tr("Open a file as B (or Set as B from memory) first.");
    Q_EMIT findingChanged();
    return false;
  }
  if (!runner_.start) {
    find_status_ = tr("The compare job is not available in this build.");
    Q_EMIT findingChanged();
    return false;
  }
  finding_ = true;
  find_status_ = tr("Comparing A and B…");
  Q_EMIT findingChanged();
  runner_.start();
  return true;
}

void CompareController::cancelFirstMismatch() {
  if (!finding_) {
    return;
  }
  if (runner_.cancel) {
    runner_.cancel();
  }
  finish_find(tr("Cancelled."));
}

void CompareController::completeFirstMismatch(bool found, int display_index, int plane, int x, int y, int value_a,
                                              int value_b, int sub_x, int sub_y) {
  if (!finding_) {
    return;  // cancelled meanwhile
  }
  if (!found) {
    if (diagnostics_ != nullptr) {
      diagnostics_->removeSource(QString::fromLatin1(kFindOrigin));
    }
    finish_find(tr("A and B are identical."));
    return;
  }
  // The probe is in luma samples (§11.4.1); (x, y) is in the plane's own samples.
  const QPoint probe(x * std::max(sub_x, 1), y * std::max(sub_y, 1));
  const QString plane_name = QString::fromLatin1("YUV").mid(std::clamp(plane, 0, 2), 1);
  if (diagnostics_ != nullptr) {
    DiagnosticEntry entry;
    entry.severity = DiagSeverity::Info;
    entry.code = QStringLiteral("VQ-DIFF-0001");
    entry.message = QStringLiteral("first differing sample: frame %1, plane %2, (%3,%4): ref %5 dist %6")
                        .arg(display_index)
                        .arg(plane)
                        .arg(x)
                        .arg(y)
                        .arg(value_a)
                        .arg(value_b);
    entry.spec_ref = QStringLiteral("9.4.6");
    entry.location.kind = DiagnosticLocation::Kind::FrameProbe;
    entry.location.display_index = display_index;
    entry.location.probe = probe;
    std::vector<DiagnosticEntry> entries;
    entries.push_back(std::move(entry));
    diagnostics_->setSource(QString::fromLatin1(kFindOrigin), std::move(entries));
  }
  if (selection_ != nullptr) {
    // Jump to the frame (its decode index is filled by the SelectionModel's index) and pin the probe.
    selection_->selectFrame(-1, display_index, origin_);
    selection_->selectProbe(probe.x(), probe.y(), origin_);
  }
  finish_find(tr("First difference: frame %1, plane %2, (%3, %4): %5 vs %6")
                  .arg(display_index)
                  .arg(plane_name)
                  .arg(x)
                  .arg(y)
                  .arg(value_a)
                  .arg(value_b));
}

void CompareController::failFirstMismatch(const QString& message) {
  if (finding_) {
    finish_find(message);
  }
}

// ---- Actions -------------------------------------------------------------------------------------------------------

bool CompareController::handleAction(const QString& id) {
  struct ModeAction {
    const char* id;
    int mode;
  };
  static constexpr std::array<ModeAction, 7> kModes = {{{"compare.single", Single},
                                                        {"compare.sideBySide", SideBySide},
                                                        {"compare.splitVertical", SplitVertical},
                                                        {"compare.splitHorizontal", SplitHorizontal},
                                                        {"compare.overlay", Overlay},
                                                        {"compare.difference", Difference},
                                                        {"compare.flicker", Flicker}}};
  for (const auto& m : kModes) {
    if (id == QLatin1String(m.id)) {
      set_mode(m.mode);
      return true;
    }
  }
  if (id == QLatin1String("compare.nextMode")) {
    nextMode();
  } else if (id == QLatin1String("compare.previousMode")) {
    previousMode();
  } else if (id == QLatin1String("compare.swap")) {
    swapAB();
  } else if (id == QLatin1String("compare.gainUp")) {
    gainUp();
  } else if (id == QLatin1String("compare.gainDown")) {
    gainDown();
  } else if (id == QLatin1String("compare.falseColour")) {
    toggleFalseColour();
  } else if (id.startsWith(QLatin1String("compare.gain."))) {
    bool ok = false;
    const int gain = id.mid(13).toInt(&ok);
    if (!ok) {
      return false;
    }
    set_diff_gain(gain);
  } else if (id == QLatin1String("compare.findFirstMismatch")) {
    findFirstMismatch();
  } else if (id == QLatin1String("compare.setAsB")) {
    setAsBFromMemory();
  } else {
    return false;
  }
  return true;
}

// ---- Properties ----------------------------------------------------------------------------------------------------

void CompareController::set_selection(SelectionModel* selection) {
  if (selection == selection_.data()) {
    return;
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  selection_ = selection;
  if (selection_ != nullptr) {
    // SelectionB follows SelectionA's frame (§11.4.1).
    connect(selection_, &SelectionModel::changed, this, [this](int mask) {
      if ((static_cast<unsigned>(mask) & SelectionModel::ChangeFrame) != 0U) {
        Q_EMIT selectionBChanged();
      }
    });
  }
  Q_EMIT selectionChanged();
  Q_EMIT selectionBChanged();
}

void CompareController::set_diagnostics(DiagnosticsModel* diagnostics) {
  if (diagnostics == diagnostics_.data()) {
    return;
  }
  diagnostics_ = diagnostics;
  Q_EMIT selectionChanged();
}

void CompareController::set_origin(const QString& origin) {
  if (origin == origin_) {
    return;
  }
  origin_ = origin;
  Q_EMIT selectionChanged();
}

}  // namespace ovt::app

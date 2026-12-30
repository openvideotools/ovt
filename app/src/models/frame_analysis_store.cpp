// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/frame_analysis_store.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QModelIndex>
#include <QVariant>

#include <algorithm>
#include <ranges>
#include <span>
#include <utility>

#include "flatbuffers/flatbuffers.h"

namespace ovt::app {

namespace {

Q_LOGGING_CATEGORY(lcAnalysis, "ovt.analysis", QtWarningMsg)

bool verified(const std::vector<std::uint8_t>& bytes) {
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  return !bytes.empty() && verifier.VerifyBuffer<fb::FrameAnalysis>(nullptr);
}

}  // namespace

ovt_status CoreFrameAnalyzer::analyse(int decode_index, ovt_Job* job, std::vector<std::uint8_t>& out) {
  return analyse_with_planes(decode_index, plane_stage_mask_, job, out);
}

ovt_status CoreFrameAnalyzer::analyse_with_planes(int decode_index, std::uint32_t plane_stage_mask, ovt_Job* job,
                                                  std::vector<std::uint8_t>& out) {
  ovt_Buffer buffer{};
  const ovt_status status = ovt_analysis_frame(analysis_, decode_index, plane_stage_mask, job, &buffer);
  if (status != OVT_OK) {
    return status;
  }
  if (buffer.data != nullptr && buffer.size > 0) {
    const std::span<const std::uint8_t> bytes(buffer.data, buffer.size);
    out.assign(bytes.begin(), bytes.end());
  }
  ovt_buffer_free(&buffer);
  return out.empty() ? OVT_E_CORRUPT : OVT_OK;
}

ovt_status FrameAnalyzer::analyse_with_planes(int decode_index, std::uint32_t /*plane_stage_mask*/, ovt_Job* job,
                                              std::vector<std::uint8_t>& out) {
  return analyse(decode_index, job, out);
}

bool FrameAnalyzer::read_plane(const std::string& /*blob_id*/, std::vector<std::uint8_t>& /*out*/) {
  return false;
}

FrameAnalyzer::Error FrameAnalyzer::last_error() {
  return {};
}

FrameAnalyzer::Error CoreFrameAnalyzer::last_error() {
  const char* json = ovt_last_error_json();
  const QJsonObject error = QJsonDocument::fromJson(QByteArray(json != nullptr ? json : "null")).object();
  return {error.value(QStringLiteral("code")).toString().toStdString(),
          error.value(QStringLiteral("message")).toString().toStdString()};
}

bool CoreFrameAnalyzer::read_plane(const std::string& blob_id, std::vector<std::uint8_t>& out) {
  ovt_Buffer buffer{};
  if (ovt_analysis_plane_copy(analysis_, blob_id.c_str(), &buffer) != OVT_OK) {
    return false;
  }
  if (buffer.data != nullptr && buffer.size > 0) {
    const std::span<const std::uint8_t> bytes(buffer.data, buffer.size);
    out.assign(bytes.begin(), bytes.end());
  } else {
    out.clear();
  }
  ovt_buffer_free(&buffer);
  return true;
}

// Written by a job body, read on the GUI thread after jobFinished (the JobsModel orders the two).
struct FrameAnalysisStore::Result {
  int decode_index = -1;
  std::uint32_t mask = 0;
  std::vector<std::uint8_t> bytes;
  FrameAnalyzer::Error error;  // the analyzer's last_error() after a failing call
};

FrameAnalysisStore::FrameAnalysisStore(JobsModel* jobs, FrameAnalyzer* analyzer, QString owner, QObject* parent)
    : QObject(parent),
      jobs_(jobs),
      analyzer_(analyzer),
      owner_(std::move(owner)),
      analyzer_mutex_(std::make_shared<std::mutex>()) {
  coalesce_.setSingleShot(true);
  coalesce_.setInterval(kCoalesceMs);
  connect(&coalesce_, &QTimer::timeout, this, [this] { flush(); });
  connect(jobs_, &JobsModel::jobFinished, this, [this](quint64 id, int status) { on_job_finished(id, status); });
  connect(jobs_, &JobsModel::changed, this, [this] { refresh_progress(); });
}

FrameAnalysisStore::~FrameAnalysisStore() {
  // Running jobs hold the analyzer: stop them (the owner of the analyzer waits for them with
  // JobsModel::cancelOwner before it closes the session).
  for (const auto& [id, result] : running_) {
    jobs_->cancel(id);
  }
}

bool FrameAnalysisStore::contains(FrameId frame) const {
  return grids_.contains(frame.decode_index);
}

void FrameAnalysisStore::touch(Grid& grid) {
  lru_.splice(lru_.begin(), lru_, grid.lru);
}

const fb::FrameAnalysis* FrameAnalysisStore::get(FrameId frame) {
  const auto found = grids_.find(frame.decode_index);
  if (found == grids_.end()) {
    return nullptr;
  }
  touch(found->second);
  return flatbuffers::GetRoot<fb::FrameAnalysis>(found->second.bytes->data());
}

std::shared_ptr<const std::vector<std::uint8_t>> FrameAnalysisStore::bytes(FrameId frame) {
  const auto found = grids_.find(frame.decode_index);
  if (found == grids_.end()) {
    return nullptr;
  }
  touch(found->second);
  return found->second.bytes;
}

FrameAnalysisStore::PlaneRead FrameAnalysisStore::readPlane(const std::string& blob_id,
                                                            std::vector<std::uint8_t>& out) {
  const std::unique_lock<std::mutex> lock(*analyzer_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    return PlaneRead::Busy;
  }
  return analyzer_->read_plane(blob_id, out) ? PlaneRead::Ok : PlaneRead::Missing;
}

void FrameAnalysisStore::request(FrameId frame, bool immediate) {
  const int index = frame.decode_index;
  if (index < 0) {
    return;
  }
  if (failures_.erase(index) > 0) {  // an explicit request retries a failed frame: the badge goes
    refresh_progress();
  }
  if (const auto found = grids_.find(index); found != grids_.end()) {
    touch(found->second);
    if (!needs_analysis(index)) {
      return;
    }
  }
  if (running_frame_.contains(index)) {
    return;
  }
  std::erase(queued_, index);
  queued_.push_back(index);
  while (std::cmp_greater(queued_.size(), kMaxStarted)) {
    queued_.erase(queued_.begin());  // the older requests of a scrub are dropped
  }
  if (immediate) {
    coalesce_.stop();
    flush();
  } else {
    coalesce_.start();
  }
  refresh_progress();
}

void FrameAnalysisStore::requestIfAuto(FrameId frame) {
  if (auto_analyse_ && !hasFailed(frame)) {
    request(frame);
  }
}

void FrameAnalysisStore::flush() {
  // Newest first: the last frame requested is the one on screen, so its job is first in line for the analyzer.
  std::vector<int> batch;
  batch.swap(queued_);
  for (const int index : std::views::reverse(batch)) {
    if (needs_analysis(index) && !running_frame_.contains(index)) {
      start_job(index);
    }
  }
  refresh_progress();
}

void FrameAnalysisStore::start_job(int decode_index) {
  auto result = std::make_shared<Result>();
  result->decode_index = decode_index;
  result->mask = plane_stage_mask_;
  FrameAnalyzer* analyzer = analyzer_;
  const std::shared_ptr<std::mutex> mutex = analyzer_mutex_;
  const quint64 id = jobs_->enqueue(
      tr("Analysing frame %1").arg(decode_index),
      [analyzer, mutex, result](JobContext& ctx) {
        const std::lock_guard<std::mutex> lock(*mutex);
        if (ctx.cancelled()) {
          return OVT_E_CANCELLED;
        }
        const ovt_status status =
            analyzer->analyse_with_planes(result->decode_index, result->mask, ctx.handle(), result->bytes);
        if (status != OVT_OK && status != OVT_E_CANCELLED) {
          result->error = analyzer->last_error();  // thread-local in the core: read it on this thread
        }
        return status;
      },
      owner_);
  running_.emplace(id, std::move(result));
  running_frame_[decode_index] = id;
  ++jobs_started_;
}

void FrameAnalysisStore::on_job_finished(quint64 job_id, int status) {
  const auto found = running_.find(job_id);
  if (found == running_.end()) {
    return;
  }
  const std::shared_ptr<Result> result = found->second;
  running_.erase(found);
  running_frame_.erase(result->decode_index);
  FrameId frame;
  frame.decode_index = result->decode_index;
  if (status == OVT_OK && !verified(result->bytes)) {
    status = OVT_E_CORRUPT;  // a plugin must not hand the GUI a buffer that does not verify
  }
  if (status == OVT_OK) {
    failures_.erase(result->decode_index);
    insert(result->decode_index, std::move(result->bytes), result->mask);
    Q_EMIT arrived(frame);
  } else if (status != OVT_E_CANCELLED) {
    // Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): kept until a request retries it, so the Picture shows the badge, not
    // "press A".
    const QString code = QString::fromStdString(result->error.code);
    const QString message = QString::fromStdString(result->error.message);
    failures_[result->decode_index] = Failure{status, code, message};
    const QString of = owner_.isEmpty() ? QStringLiteral("failed:") : QStringLiteral("of %1 failed:").arg(owner_);
    const QString detail = code.isEmpty() ? QStringLiteral("(no detail)") : code + QStringLiteral(": ") + message;
    qCWarning(lcAnalysis).noquote() << "analysis of frame" << result->decode_index << of
                                    << ovt_status_string(static_cast<ovt_status>(status)) << detail;
    Q_EMIT failed(frame, status, code, message);
  }
  refresh_progress();
}

void FrameAnalysisStore::insert(int decode_index, std::vector<std::uint8_t> bytes, std::uint32_t mask) {
  if (const auto old = grids_.find(decode_index); old != grids_.end()) {
    lru_.erase(old->second.lru);  // a re-analysis replaces the record
  }
  lru_.push_front(decode_index);
  Grid grid;
  grid.bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes));
  grid.mask = mask;
  grid.lru = lru_.begin();
  grids_[decode_index] = std::move(grid);
  while (grids_.size() > kMaxGrids) {
    grids_.erase(lru_.back());
    lru_.pop_back();
  }
}

bool FrameAnalysisStore::needs_analysis(int decode_index) const {
  const auto found = grids_.find(decode_index);
  return found == grids_.end() || found->second.stale || (plane_stage_mask_ & ~found->second.mask) != 0;
}

void FrameAnalysisStore::setPlaneStageMask(std::uint32_t mask) {
  if (plane_stage_mask_ != mask) {
    plane_stage_mask_ = mask;
    Q_EMIT planeStageMaskChanged();
  }
}

void FrameAnalysisStore::reanalyse(FrameId frame, bool immediate) {
  const auto found = grids_.find(frame.decode_index);
  if (found == grids_.end()) {
    return;
  }
  found->second.stale = true;
  request(frame, immediate);
}

void FrameAnalysisStore::cancelAll() {
  coalesce_.stop();
  queued_.clear();
  for (const auto& [id, result] : running_) {
    jobs_->cancel(id);
  }
  refresh_progress();
}

void FrameAnalysisStore::clear() {
  cancelAll();
  grids_.clear();
  failures_.clear();
  lru_.clear();
  refresh_progress();
}

void FrameAnalysisStore::setCurrentFrame(FrameId frame) {
  current_ = frame;
  refresh_progress();
}

void FrameAnalysisStore::setCurrentDecodeIndex(int decode_index) {
  FrameId frame;
  frame.decode_index = decode_index;
  setCurrentFrame(frame);
}

QString FrameAnalysisStore::failedText() const {
  const auto found = failures_.find(current_.decode_index);
  if (found == failures_.end()) {
    return {};
  }
  const QString code = !found->second.code.isEmpty()
                           ? found->second.code
                           : QString::fromLatin1(ovt_status_string(static_cast<ovt_status>(found->second.status)));
  return tr("Analysis of frame %1 failed (%2)").arg(current_.decode_index).arg(code);
}

bool FrameAnalysisStore::pending() const {
  const int index = current_.decode_index;
  if (index < 0 || grids_.contains(index) || failures_.contains(index)) {
    return false;
  }
  return overlays_requested_ || running_frame_.contains(index) || std::ranges::find(queued_, index) != queued_.end();
}

void FrameAnalysisStore::setOverlaysRequested(bool on) {
  overlays_requested_ = on;
  refresh_progress();
}

void FrameAnalysisStore::setAutoAnalyse(bool on) {
  if (auto_analyse_ != on) {
    auto_analyse_ = on;
    Q_EMIT autoAnalyseChanged();
  }
}

// Progress and ETA of the job of the current frame, from the JobsModel rows (the model owns the ovt_Job).
void FrameAnalysisStore::refresh_progress() {
  double progress = -1.0;
  int eta = -1;
  QString text;
  const bool now_pending = pending();
  if (now_pending) {
    text = tr("Block data not analysed — press A");
    const auto job = running_frame_.find(current_.decode_index);
    if (job != running_frame_.end()) {
      for (int row = 0; row < jobs_->rowCount(); ++row) {
        const QModelIndex index = jobs_->index(row);
        if (jobs_->data(index, JobsModel::IdRole).toULongLong() == job->second) {
          progress = jobs_->data(index, JobsModel::ProgressRole).toDouble();
          eta = jobs_->data(index, JobsModel::EtaRole).toInt();
          break;
        }
      }
    }
  }
  const QString failed = failedText();
  if (now_pending != last_pending_ || progress != progress_ || eta != eta_seconds_ || text != text_ ||
      failed != failed_text_) {
    last_pending_ = now_pending;
    failed_text_ = failed;
    progress_ = progress;
    eta_seconds_ = eta;
    text_ = text;
    Q_EMIT pendingChanged();
  }
}

}  // namespace ovt::app

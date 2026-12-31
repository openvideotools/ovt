// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "picture_decode_feed.h"

#include <QByteArray>
#include <QDebug>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMetaObject>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include "models/jobs_model.h"
#include "models/stream_index_adapter.h"
#include "ovt/status.h"
#include "picture_controller.h"
#include "stream_session.h"
#ifdef OVT_HAVE_PICTURE_HOST
#include "picture_host.h"
#endif

namespace ovt::app {

namespace {

// The calling thread's last core error as "CODE: message".
QString last_core_error() {
  const char* json = ovt_last_error_json();
  const QJsonObject error = QJsonDocument::fromJson(QByteArray(json != nullptr ? json : "null")).object();
  const QString code = error.value(QStringLiteral("code")).toString();
  const QString message = error.value(QStringLiteral("message")).toString();
  return code.isEmpty() ? message : code + QStringLiteral(": ") + message;
}

// How many output pictures a decode may step over with ovt_decoder_next() before a seek (from the preceding RAP) is
// cheaper.
constexpr int kMaxSkippedPictures = 8;

// The per-50-picture timing lines (WI-1.470): off by default, QT_LOGGING_RULES="ovt.picture.stats.info=true" turns them
// on (test_playback.py does).
Q_LOGGING_CATEGORY(lcPictureStats, "ovt.picture.stats", QtWarningMsg)

}  // namespace

// ---- CoreFrameDecoder ---------------------------------------------------------------------------------------------

CoreFrameDecoder::~CoreFrameDecoder() {
  shut();
  // This waits for a decode in progress. It cannot protect a thread still waiting on the mutex: none can exist here,
  // because StreamSession::close() has already waited for every job of the session before its handles go.
  const std::scoped_lock lock(decode_mutex_);  // a decode in progress on another thread finishes first
  ovt_decoder_close(decoder_);
}

// The picture of `display_index` from the decoder's next output pictures (playback that fell behind steps over the ones
// before it, WI-1.470), or nullptr when a seek is needed: a failure, or the decoder is already past it.
ovt_Picture* CoreFrameDecoder::take_ahead(int display_index) {
  for (;;) {
    ovt_Picture* candidate = nullptr;
    if (ovt_decoder_next(decoder_, &candidate) != OVT_OK || candidate == nullptr) {
      ovt_picture_release(candidate);
      return nullptr;
    }
    next_display_ = candidate->id.display_index + 1;
    if (candidate->id.display_index == display_index) {
      return candidate;
    }
    const bool passed = candidate->id.display_index > display_index;
    ovt_picture_release(candidate);
    if (passed) {
      return nullptr;
    }
  }
}

// One line per 50 pictures: where the time of a decode goes (a playback that cannot keep its rate, WI-1.470).
void CoreFrameDecoder::report_stats() {
  constexpr int kEvery = 50;
  if (++decodes_ < kEvery) {
    return;
  }
  qCInfo(lcPictureStats,
         "OVT: picture decoder %s: %d pictures, %d seeks in all, %.1f ms each in the library, %.1f ms each copying",
         ovt_decoder_id(decoder_), decodes_, seeks_, static_cast<double>(decode_ns_) / 1e6 / decodes_,
         static_cast<double>(copy_ns_) / 1e6 / decodes_);
  decodes_ = 0;
  decode_ns_ = 0;
  copy_ns_ = 0;
}

QString CoreFrameDecoder::decoder_id() const {
  return decoder_ != nullptr ? QString::fromUtf8(ovt_decoder_id(decoder_)) : QString();
}

ovt_status CoreFrameDecoder::decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) {
  return decode_wanted(display_index, out, error, [] { return false; });
}

ovt_status CoreFrameDecoder::decode_wanted(int display_index, std::shared_ptr<PictureFrame>& out, QString& error,
                                           const std::function<bool()>& abandoned) {
  out = nullptr;
  std::unique_lock<std::timed_mutex> lock(decode_mutex_, std::defer_lock);
  if (!lock.try_lock()) {
    if (!serialised_.exchange(true)) {
      qDebug("OVT: two feeds share one picture decoder, so their decodes take turns (#1576)");
    }
    while (!lock.try_lock_for(std::chrono::milliseconds(50))) {
      if (closing_.load(std::memory_order_acquire)) {
        error = QStringLiteral("the decoder is closing");
        return OVT_E_CANCELLED;
      }
      if (abandoned()) {  // a newer request replaced this one while it waited: no picture, no error (#1576)
        return OVT_E_CANCELLED;
      }
    }
  }
  if (closing_.load(std::memory_order_acquire)) {
    error = QStringLiteral("the decoder is closing");
    return OVT_E_CANCELLED;
  }
  return decode_unguarded(display_index, out, error);
}

ovt_status CoreFrameDecoder::decode_unguarded(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) {
  out = nullptr;
  if (decoder_ == nullptr) {
    // Hardware first (§11.3.2 Performance: the playback path is the HW decoder), else the software fallback.
    std::unique_lock<std::timed_mutex> lock;
    if (stream_lock_) {
      lock = std::unique_lock<std::timed_mutex>(*stream_lock_);  // off the GUI thread: a blocking lock is fine
    }
    if (const ovt_status status = ovt_decoder_open(stream_, prefer_hw_, &decoder_); status != OVT_OK) {
      decoder_ = nullptr;
      error = last_core_error();
      return status;
    }
    next_display_ = -1;
    qInfo("OVT: picture decoder opened: %s", ovt_decoder_id(decoder_));
  }
  QElapsedTimer timer;
  timer.start();
  ovt_Picture* picture = nullptr;
  if (next_display_ >= 0 && display_index >= next_display_ && display_index - next_display_ <= kMaxSkippedPictures) {
    picture = take_ahead(display_index);
  }
  if (picture == nullptr) {
    ++seeks_;
    if (const ovt_status status = ovt_decoder_frame(decoder_, display_index, &picture); status != OVT_OK) {
      ovt_picture_release(picture);
      next_display_ = -1;
      error = last_core_error();
      return status;
    }
    if (picture == nullptr) {
      next_display_ = -1;
      error = QStringLiteral("the stream ended before display index %1").arg(display_index);
      return OVT_E_CORRUPT;
    }
  }
  next_display_ = picture->id.display_index + 1;
  last_hw_decoded_ = picture->hw_decoded;
  decode_ns_ += timer.nsecsElapsed();
  timer.restart();
  out = picture_frame_from(*picture);
  copy_ns_ += timer.nsecsElapsed();
  report_stats();
  ovt_picture_release(picture);
  if (out == nullptr) {
    error = QStringLiteral("the decoded picture has a sample format the Picture panel cannot show");
    return OVT_E_UNSUPPORTED;
  }
  return OVT_OK;
}

// ---- ovt_Picture -> PictureFrame ----------------------------------------------------------------------------------

std::shared_ptr<PictureFrame> picture_frame_from(const ovt_Picture& picture) {
  ovt_ColorDescription color = picture.color;
  color.chroma_format = picture.chroma_format;
  if (color.bit_depth == 0) {
    color.bit_depth = picture.planes[0].bit_depth;
  }
  std::shared_ptr<PictureFrame> frame = make_picture_frame(picture.planes[0].width, picture.planes[0].height, color);
  if (frame == nullptr) {
    return nullptr;
  }
  for (std::size_t i = 0; i < frame->picture.num_planes; ++i) {
    const ovt_PlaneView& src = picture.planes[i];
    const ovt::render::PlaneData& dst = frame->picture.planes[i];
    if (src.data == nullptr || src.sample_bytes != dst.sample_bytes) {
      return nullptr;
    }
    const std::size_t rows = std::min(src.height, dst.height);
    const std::size_t row_bytes = static_cast<std::size_t>(std::min(src.width, dst.width)) * dst.sample_bytes;
    if (rows == 0) {
      continue;
    }
    const std::span<const std::uint8_t> from(src.data, ((rows - 1) * src.stride_bytes) + row_bytes);
    const std::span<std::uint8_t> to(frame->planes.at(i));
    for (std::size_t y = 0; y < rows; ++y) {
      std::ranges::copy(from.subspan(y * src.stride_bytes, row_bytes), to.subspan(y * dst.stride_bytes).begin());
    }
  }
  frame->picture.id = ovt::fb::FrameId(picture.id.decode_index, picture.id.display_index);
  if (picture.crop_w > 0 && picture.crop_h > 0) {
    frame->picture.crop = ovt::fb::Rect(picture.crop_x, picture.crop_y, picture.crop_w, picture.crop_h);
  }
  return frame;
}

// ---- PictureDecodeFeed --------------------------------------------------------------------------------------------

// What a job hands back to the GUI thread (read after jobFinished, as StreamSession::Result).
struct PictureDecodeFeed::Result {
  int display_index = -1;
  std::shared_ptr<PictureFrame> frame;
  QString error;
  std::atomic<bool> outdated{false};  // a newer request replaced this one (set on the GUI thread, read by the job)
};

PictureDecodeFeed::PictureDecodeFeed(QObject* parent) : QObject(parent) {}

PictureDecodeFeed::~PictureDecodeFeed() = default;

void PictureDecodeFeed::set_controller(QObject* controller) {
  if (controller_ == controller) {
    return;
  }
  if (controller_ != nullptr) {
    disconnect(controller_, nullptr, this, nullptr);
  }
  controller_ = controller;
  if (auto* picture = qobject_cast<PictureController*>(controller); picture != nullptr) {
    connect(picture, &PictureController::frameWanted, this, &PictureDecodeFeed::request);
    // WI-1.475b: a pin or unpin and a change of order decide whether frame n−1 is wanted.
    if (picture->selection() != nullptr) {
      connect(picture->selection(), &SelectionModel::changed, this, [this](int mask) {
        if ((static_cast<unsigned>(mask) & (SelectionModel::ChangeProbe | SelectionModel::ChangeOrder)) != 0U) {
          update_previous();
        }
      });
    }
  }
  Q_EMIT bindingChanged();
}

void PictureDecodeFeed::set_sessions(QObject* sessions) {
  if (sessions_ == sessions) {
    return;
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  sessions_ = sessions;
  if (auto* streams = qobject_cast<StreamSessions*>(sessions); streams != nullptr) {
    connect(streams, &StreamSessions::activeChanged, this, &PictureDecodeFeed::update_source);
    connect(streams, &StreamSessions::indexReady, this, &PictureDecodeFeed::update_source);
    connect(streams, &StreamSessions::filesStateChanged, this, &PictureDecodeFeed::update_source);
  }
  update_source();
  Q_EMIT bindingChanged();
}

QObject* PictureDecodeFeed::jobs() const {
  return jobs_;
}

void PictureDecodeFeed::set_jobs(QObject* jobs) {
  auto* model = qobject_cast<JobsModel*>(jobs);
  if (jobs_ == model) {
    return;
  }
  if (jobs_ != nullptr) {
    disconnect(jobs_, nullptr, this, nullptr);
  }
  jobs_ = model;
  running_ = 0;  // a job of the old model is not ours to wait for
  if (jobs_ != nullptr) {
    connect(jobs_, &JobsModel::jobFinished, this, &PictureDecodeFeed::on_job_finished);
  }
  update_source();
  Q_EMIT bindingChanged();
  Q_EMIT loadingChanged();
}

void PictureDecodeFeed::set_host(QObject* host) {
  if (host_ != host) {
    host_ = host;
    Q_EMIT bindingChanged();
  }
}

void PictureDecodeFeed::set_file_id(const QString& id) {
  if (file_id_ != id) {
    file_id_ = id;
    update_source();
    Q_EMIT bindingChanged();
  }
}

void PictureDecodeFeed::set_second_decoder(bool second) {
  if (second_decoder_ != second) {
    second_decoder_ = second;
    update_source();
    Q_EMIT bindingChanged();
  }
}

void PictureDecodeFeed::update_source() {
  auto* streams = qobject_cast<StreamSessions*>(sessions_);
  StreamSession* session = nullptr;
  if (streams != nullptr) {
    session = file_id_.isEmpty() ? streams->activeSession() : streams->session(file_id_);
  }
  if (session == nullptr) {
    setSource(nullptr, QString());
  } else {
    setSource(second_decoder_ ? session->second_decoder() : session->decoder(), session->owner(), session->index());
  }
  // #1771: without a decoder the feed asks for nothing, so no job can fail and say why; the sessions know.
  const QString unavailable =
      streams != nullptr && decoder_ == nullptr ? streams->pictureUnavailable(file_id_) : QString();
  if (unavailable != unavailable_) {
    unavailable_ = unavailable;
    Q_EMIT unavailableChanged();
  }
}

void PictureDecodeFeed::setSource(FrameDecoder* decoder, const QString& owner,
                                  std::shared_ptr<const StreamIndexHandle> index) {
  if (decoder == decoder_ && owner == owner_) {
    return;
  }
  decoder_ = decoder;
  owner_ = owner;
  index_ = std::move(index);
  // Another file (or none): a Frame as PNG asked for on the previous file's picture must not get this file's frame,
  // and none is accepted until this file's first picture is shown (PictureHost::beginPictureSource, by name).
  if (host_ != nullptr) {
    QMetaObject::invokeMethod(host_.data(), "beginPictureSource", Qt::DirectConnection);
  }
  // A job of the previous stream finishes on its own (its session waits for it); its picture is not shown. So on a file
  // switch two jobs can run at once for a moment, each on its own stream's decoder: the one-in-flight rule is per
  // decoder (an ovt_Decoder is used by one thread at a time), not per feed.
  running_ = 0;
  result_.reset();
  if (previous_result_ != nullptr) {
    previous_result_->outdated.store(true, std::memory_order_release);
  }
  previous_running_ = 0;
  previous_result_.reset();
  previous_failed_ = -1;
  report_previous_pending(false);
  pending_ = -1;
  wanted_ = -1;
  shown_display_ = -1;
  shown_decode_ = -1;
  set_error(QString());
  if (decoder_ == nullptr) {
    deliver(nullptr);  // the file closed: the panel goes back to its empty state
    Q_EMIT loadingChanged();
    return;
  }
  // The file's first picture (§11.3.2 loading: the first frame decoding), or the frame already selected.
  int display = 0;
  int decode = -1;
  if (auto* picture = qobject_cast<PictureController*>(controller_);
      picture != nullptr && picture->selection() != nullptr && picture->selection()->frame_decode_index() >= 0) {
    decode = picture->selection()->frame_decode_index();
    display = picture->selection()->frame_display_index();
  }
  request(decode, display);
  Q_EMIT loadingChanged();
}

void PictureDecodeFeed::request(int decode_index, int display_index) {
  if (display_index < 0 && decode_index >= 0 && index_ != nullptr) {
    const auto* frames = index_->index().frames();
    if (frames != nullptr && std::cmp_less(decode_index, frames->size())) {
      const auto* id = frames->Get(static_cast<flatbuffers::uoffset_t>(decode_index))->id();
      display_index = id != nullptr ? id->display_index() : -1;
    }
  }
  if (display_index < 0 || decoder_ == nullptr || jobs_ == nullptr) {
    return;  // a frame that is never shown, or no stream to decode
  }
  wanted_ = display_index;
  if (previous_result_ != nullptr) {
    previous_result_->outdated.store(true, std::memory_order_release);  // the shown picture goes first
  }
  ++flow_requests_;
  const bool was_loading = loading();
  // One job in flight per decoder: a frame n−1 job that runs makes the shown picture's request wait for it, like a
  // running picture job does (its end starts the pending one).
  if (running_ != 0 || previous_running_ != 0) {
    if (pending_ >= 0) {
      ++flow_replaced_;
    } else {
      pending_clock_.start();
    }
    pending_ = display_index;  // supersedes the request that waited
    if (result_ != nullptr) {
      result_->outdated.store(true, std::memory_order_release);  // the running one gives up if it is still waiting
    }
  } else {
    start(display_index);
  }
  if (!was_loading) {
    Q_EMIT loadingChanged();
  }
}

void PictureDecodeFeed::start(int display_index) {
  auto result = std::make_shared<Result>();
  result->display_index = display_index;
  FrameDecoder* decoder = decoder_;  // alive until the jobs of owner_ have returned (StreamSession::close)
  running_ = jobs_->enqueue(
      tr("Decoding frame %1").arg(display_index),
      [decoder, result, stats = stats_](JobContext& ctx) {
        const int now = stats->in_flight.fetch_add(1) + 1;
        int seen = stats->max_in_flight.load();
        while (now > seen && !stats->max_in_flight.compare_exchange_weak(seen, now)) {
        }
        ovt_status status = OVT_E_CANCELLED;
        if (!ctx.cancelled()) {
          status = decoder->decode_wanted(result->display_index, result->frame, result->error, [&ctx, &result] {
            return ctx.cancelled() || result->outdated.load(std::memory_order_acquire);
          });
        }
        stats->in_flight.fetch_sub(1);
        return status;
      },
      owner_);
  result_ = std::move(result);
  ++jobs_started_;
  job_clock_.start();
}

void PictureDecodeFeed::on_job_finished(quint64 job_id, int status) {
  if (job_id == previous_running_ && previous_running_ != 0) {
    const std::shared_ptr<Result> result = std::move(previous_result_);
    previous_running_ = 0;
    report_previous_pending(false);
    if (status == OVT_OK && result != nullptr && result->frame != nullptr) {
      deliver_previous(result->frame);
    } else if (status != OVT_E_CANCELLED && result != nullptr) {
      previous_failed_ = result->display_index;  // the rows stay at their muted line; no retry loop
    }
    if (pending_ >= 0 && decoder_ != nullptr && jobs_ != nullptr) {
      const int next = pending_;
      pending_ = -1;
      flow_wait_ns_ += pending_clock_.nsecsElapsed();
      start(next);
      Q_EMIT loadingChanged();
      return;
    }
    update_previous();
    return;
  }
  if (job_id != running_ || running_ == 0) {
    return;
  }
  const std::shared_ptr<Result> result = std::move(result_);
  running_ = 0;
  flow_job_ns_ += job_clock_.nsecsElapsed();
  flow_max_job_ns_ = std::max<std::int64_t>(flow_max_job_ns_, job_clock_.nsecsElapsed());
  ++flow_jobs_;
  if (status == OVT_OK && result != nullptr && result->frame != nullptr) {
    set_error(QString());
    shown_display_ = result->display_index;
    shown_decode_ = result->frame->picture.id.decode_index();
    previous_failed_ = -1;
    deliver(result->frame);
    Q_EMIT shown(result->display_index);
  } else if (status != OVT_E_CANCELLED) {
    // §11.3.2 error state: the last decoded picture stays, the message says why. Before this file's first picture
    // the one shown is the previous file's: the panel clears instead (and the host's "still decoding" export
    // blocker goes with that picture; reviewer D on #1661).
    const QString detail = result != nullptr ? result->error : QString();
    set_error(detail.isEmpty() ? QString::fromUtf8(ovt_status_string(static_cast<ovt_status>(status))) : detail);
    if (shown_display_ < 0) {
      deliver(nullptr);
    }
  }
  if (pending_ >= 0 && decoder_ != nullptr && jobs_ != nullptr) {
    const int next = pending_;
    pending_ = -1;
    flow_wait_ns_ += pending_clock_.nsecsElapsed();
    start(next);
  }
  report_flow();
  update_previous();
  Q_EMIT loadingChanged();
}

// ---- Frame n−1 for the pinned probe (WI-1.475b, FR-PLN-004, #1947)
// ---------------------------------------------------

// The display index of the frame before the shown one in the current order, or -1 (the first frame, a frame that is
// never shown, or decode order without an index).
int PictureDecodeFeed::previous_target(bool display_order) const {
  if (display_order) {
    return shown_display_ > 0 ? shown_display_ - 1 : -1;
  }
  if (shown_decode_ < 1) {
    return -1;
  }
  if (display_of_decode_) {
    return display_of_decode_(shown_decode_ - 1);
  }
  if (index_ == nullptr) {
    return -1;
  }
  const auto* frames = index_->index().frames();
  if (frames == nullptr || std::cmp_greater_equal(shown_decode_ - 1, frames->size())) {
    return -1;
  }
  const auto* id = frames->Get(static_cast<flatbuffers::uoffset_t>(shown_decode_ - 1))->id();
  return id != nullptr ? id->display_index() : -1;
}

bool PictureDecodeFeed::previous_present(bool display_order) const {
  if (previous_hooks_.present) {
    return previous_hooks_.present(display_order);
  }
#ifdef OVT_HAVE_PICTURE_HOST
  if (const auto* host = qobject_cast<const PictureHost*>(host_.data()); host != nullptr) {
    return host->has_previous_for(display_order);
  }
#endif
  return false;
}

void PictureDecodeFeed::deliver_previous(std::shared_ptr<const PictureFrame> frame) const {
  if (previous_hooks_.deliver) {
    previous_hooks_.deliver(std::move(frame));
    return;
  }
#ifdef OVT_HAVE_PICTURE_HOST
  if (auto* host = qobject_cast<PictureHost*>(host_); host != nullptr) {
    host->set_previous_picture(std::move(frame));
  }
#endif
}

void PictureDecodeFeed::report_previous_pending(bool pending) {
  if (pending == previous_pending_reported_) {
    return;
  }
  previous_pending_reported_ = pending;
  if (previous_hooks_.pending) {
    previous_hooks_.pending(pending);
    return;
  }
#ifdef OVT_HAVE_PICTURE_HOST
  if (auto* host = qobject_cast<PictureHost*>(host_); host != nullptr) {
    host->set_previous_pending(pending);
  }
#endif
}

void PictureDecodeFeed::update_previous() {
  const auto* picture = qobject_cast<PictureController*>(controller_);
  const bool pinned = picture != nullptr && picture->probe().x() >= 0;
  const bool display_order =
      picture == nullptr || picture->selection() == nullptr || picture->selection()->display_order();
  const int target =
      pinned && decoder_ != nullptr && jobs_ != nullptr && shown_display_ >= 0 ? previous_target(display_order) : -1;
  if (target < 0 || previous_present(display_order)) {
    if (previous_result_ != nullptr) {
      previous_result_->outdated.store(true, std::memory_order_release);  // unpinned, or no longer wanted
    }
    if (previous_running_ == 0) {
      report_previous_pending(false);
    }
    return;
  }
  if (previous_running_ != 0) {
    if (previous_result_ != nullptr && previous_result_->display_index != target) {
      previous_result_->outdated.store(true, std::memory_order_release);  // restarted when it returns
    }
    return;
  }
  // The shown picture's request goes first: while one runs or waits, its end calls this again.
  if (running_ != 0 || pending_ >= 0 || wanted_ != shown_display_ || target == previous_failed_) {
    return;
  }
  start_previous(target);
}

void PictureDecodeFeed::start_previous(int display_index) {
  auto result = std::make_shared<Result>();
  result->display_index = display_index;
  FrameDecoder* decoder = decoder_;
  previous_running_ = jobs_->enqueue(
      tr("Decoding previous frame %1").arg(display_index),
      [decoder, result, stats = previous_stats_](JobContext& ctx) {
        stats->in_flight.fetch_add(1);
        ovt_status status = OVT_E_CANCELLED;
        if (!ctx.cancelled()) {
          status = decoder->decode_wanted(result->display_index, result->frame, result->error, [&ctx, &result] {
            return ctx.cancelled() || result->outdated.load(std::memory_order_acquire);
          });
        }
        stats->in_flight.fetch_sub(1);
        return status;
      },
      owner_);
  previous_result_ = std::move(result);
  ++previous_jobs_started_;
  report_previous_pending(true);
}

// One line per 50 jobs: how many requests were replaced while waiting, how long the rest waited for the job in flight
// and how long a job took from its enqueue until the GUI thread handled its end (decode time plus the thread hand-off).
void PictureDecodeFeed::report_flow() {
  constexpr int kEvery = 50;
  if (flow_jobs_ < kEvery) {
    return;
  }
  qCInfo(
      lcPictureStats,
      "OVT: picture feed: %d requests, %d replaced while waiting, %d jobs; a job took %.1f ms from enqueue to handled "
      "(%.1f ms at most), a waiting request waited %.1f ms",
      flow_requests_, flow_replaced_, flow_jobs_, static_cast<double>(flow_job_ns_) / 1e6 / flow_jobs_,
      static_cast<double>(flow_max_job_ns_) / 1e6, static_cast<double>(flow_wait_ns_) / 1e6 / flow_jobs_);
  flow_requests_ = flow_replaced_ = flow_jobs_ = 0;
  flow_wait_ns_ = flow_job_ns_ = flow_max_job_ns_ = 0;
}

void PictureDecodeFeed::deliver(std::shared_ptr<const PictureFrame> frame) {
  if (sink_) {
    sink_(std::move(frame));
    return;
  }
#ifdef OVT_HAVE_PICTURE_HOST
  if (auto* host = qobject_cast<PictureHost*>(host_); host != nullptr) {
    host->set_picture(std::move(frame));
  }
#endif
}

void PictureDecodeFeed::set_error(const QString& error) {
  if (error_ != error) {
    error_ = error;
    Q_EMIT errorChanged();
  }
}

}  // namespace ovt::app

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/hrd_model.h"

#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "flatbuffers/flatbuffers.h"

namespace ovt::app {

namespace {

constexpr double kTicksPerSecond = 90000.0;  // the 90 kHz clock of the trace (chapter 0 §0.7.5)

QString key(const char* text) {
  return QString::fromLatin1(text);
}

double seconds_between(std::int64_t from, std::int64_t to) {
  return static_cast<double>(to - from) / kTicksPerSecond;
}

}  // namespace

const QString HrdModel::kOrigin = QStringLiteral("buffer");

HrdModel::HrdModel(QObject* parent) : QObject(parent) {}

HrdModel::~HrdModel() {
  drop_diagnostics();
}

// ---- Wiring ----------------------------------------------------------------------------------------------------

void HrdModel::setSessions(QObject* sessions) {
  if (sessions_ == sessions) {
    return;
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  sessions_ = sessions;
  if (auto* streams = qobject_cast<StreamSessions*>(sessions_); streams != nullptr) {
    connect(streams, &StreamSessions::activeChanged, this, &HrdModel::on_sessions_changed);
    connect(streams, &StreamSessions::indexReady, this, &HrdModel::on_sessions_changed);
  }
  on_sessions_changed();
  Q_EMIT sessionsChanged();
}

void HrdModel::on_sessions_changed() {
  auto* streams = qobject_cast<StreamSessions*>(sessions_);
  setSession(streams != nullptr ? streams->activeSession() : nullptr);
}

void HrdModel::setSelection(SelectionModel* selection) {
  if (selection_ == selection) {
    return;
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  selection_ = selection;
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, [this](unsigned mask) {
      if ((mask & SelectionModel::ChangeFrame) != 0U) {
        update_cursor();
      }
    });
  }
  update_cursor();
  Q_EMIT selectionChanged();
}

void HrdModel::setDiagnostics(DiagnosticsModel* diagnostics) {
  if (diagnostics_ == diagnostics) {
    return;
  }
  drop_diagnostics();
  diagnostics_ = diagnostics;
  publish_diagnostics();
  Q_EMIT diagnosticsChanged();
}

void HrdModel::setSession(StreamSession* session) {
  if (session_ == session) {
    return;
  }
  if (session_ != nullptr) {
    disconnect(session_, nullptr, this, nullptr);
  }
  drop_diagnostics();
  session_ = session;
  cache_.clear();
  request_.reset();
  job_ = 0;
  clear_trace();
  if (session_ != nullptr) {
    connect(session_, &StreamSession::hrdTraceFinished, this, &HrdModel::on_trace_finished);
    diag_source_ = session_->owner() + QStringLiteral("/hrd");
  }
  refresh();
}

// ---- Options ---------------------------------------------------------------------------------------------------

void HrdModel::setSchedSelIdx(int index) {
  index = std::max(index, 0);
  if (sched_ == index) {
    return;
  }
  sched_ = index;
  Q_EMIT optionsChanged();
  refresh();
}

void HrdModel::setNalHrd(bool nal) {
  nal_chosen_ = true;
  if (nal_ == nal) {
    return;
  }
  nal_ = nal;
  Q_EMIT optionsChanged();
  refresh();
}

// ---- The trace job ---------------------------------------------------------------------------------------------

void HrdModel::refresh() {
  if (session_ == nullptr || session_->state() != StreamSession::State::Ready) {
    clear_trace();
    set_state(QStringLiteral("idle"), QString());
    return;
  }
  if (const auto hit = cache_.find({sched_, nal_}); hit != cache_.end()) {
    adopt(hit->second);
    return;
  }
  request_trace();
}

void HrdModel::request_trace() {
  request_ = std::make_shared<HrdTraceRequest>();
  request_->sched_sel_idx = sched_;
  request_->nal_hrd = nal_;
  job_ = session_->requestHrdTrace(request_);
  if (job_ == 0) {
    request_.reset();
    clear_trace();
    set_state(QStringLiteral("idle"), QString());
    return;
  }
  clear_trace();
  set_state(QStringLiteral("computing"), tr("Computing the HRD buffer trace…"));
}

void HrdModel::on_trace_finished(quint64 job_id, int status) {
  if (job_id != job_ || job_ == 0 || request_ == nullptr) {
    return;
  }
  const std::shared_ptr<HrdTraceRequest> request = std::move(request_);
  job_ = 0;
  if (status == OVT_E_CANCELLED || request->status == OVT_E_CANCELLED) {
    set_state(QStringLiteral("idle"), QString());
    return;
  }
  if (status == OVT_OK && request->status == OVT_OK) {
    auto trace = build(std::move(request->bytes));
    if (trace == nullptr) {
      set_state(QStringLiteral("error"), tr("The HRD trace does not verify."));
      return;
    }
    cache_[{request->sched_sel_idx, request->nal_hrd}] = trace;
    adopt(std::move(trace));
    return;
  }
  const QString detail = request->error;
  if (request->status == OVT_E_UNSUPPORTED) {
    const bool av1 = detail.contains(QStringLiteral("DEC-HRD-0001"));
    const bool none = detail.contains(QStringLiteral("SYN-HRD-0001")) || (detail.isEmpty() && sched_ == 0);
    if (av1) {
      set_state(QStringLiteral("empty"), tr("The HRD model is not implemented for AV1."));
      return;
    }
    // A stream with only a VCL HRD answers the default NAL request with "none": ask for the VCL one (§11.3.20 shows
    // only the types the stream signals), unless the user chose the type.
    if (none && nal_ && !nal_chosen_) {
      nal_ = false;
      Q_EMIT optionsChanged();
      refresh();
      return;
    }
    if (none) {
      set_state(QStringLiteral("empty"), tr("No HRD parameters in this stream"));
      return;
    }
  }
  set_state(QStringLiteral("error"),
            detail.isEmpty() ? QString::fromUtf8(ovt_status_string(static_cast<ovt_status>(request->status))) : detail);
}

std::shared_ptr<const HrdModel::Trace> HrdModel::build(std::vector<std::uint8_t> bytes) {
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  if (!verifier.VerifyBuffer<fb::HrdTrace>(nullptr)) {
    return nullptr;
  }
  auto trace = std::make_shared<Trace>();
  trace->bytes = std::move(bytes);
  trace->root = flatbuffers::GetRoot<fb::HrdTrace>(trace->bytes.data());
  const auto* frames = trace->root->frame();
  if (frames == nullptr || frames->empty()) {
    return trace;
  }
  trace->first_removal = static_cast<std::int64_t>(frames->Get(0)->removal_time_90k());
  trace->last_removal = trace->first_removal;
  std::uint32_t max_decode = 0;
  for (const fb::HrdPoint* point : *frames) {
    max_decode = std::max(max_decode, point->decode_index());
    trace->max_fullness = std::max(trace->max_fullness, point->cpb_fullness_bits());
    trace->last_removal = std::max(trace->last_removal, static_cast<std::int64_t>(point->removal_time_90k()));
    trace->first_removal = std::min(trace->first_removal, static_cast<std::int64_t>(point->removal_time_90k()));
  }
  trace->point_of_decode.assign(static_cast<std::size_t>(max_decode) + 1, -1);
  int position = 0;
  for (const fb::HrdPoint* point : *frames) {
    trace->point_of_decode[point->decode_index()] = position++;
  }
  return trace;
}

void HrdModel::adopt(std::shared_ptr<const Trace> trace) {
  trace_ = std::move(trace);
  duration_s_ = trace_ != nullptr ? seconds_between(trace_->first_removal, trace_->last_removal) : 0.0;
  axis_max_ = 1;
  events_.clear();
  if (trace_ != nullptr) {
    axis_max_ =
        static_cast<std::int64_t>(std::max<std::uint64_t>({trace_->root->cpb_size_bits(), trace_->max_fullness, 1}));
    const auto* frames = trace_->root->frame();
    int position = 0;
    for (const fb::HrdPoint* point : *frames) {
      if (point->overflow() || point->underflow()) {
        const bool under = point->underflow();
        const double at = seconds_between(trace_->first_removal, static_cast<std::int64_t>(point->removal_time_90k()));
        events_.push_back(QVariantMap{{key("point"), position},
                                      {key("decodeIndex"), static_cast<int>(point->decode_index())},
                                      {key("kind"), under ? key("underflow") : key("overflow")},
                                      {key("seconds"), at},
                                      {key("text"), tr("%1 at access unit %2 (t = %3 s)")
                                                        .arg(under ? tr("CPB underflow") : tr("CPB overflow"))
                                                        .arg(point->decode_index())
                                                        .arg(at, 0, 'f', 3)}});
      }
      ++position;
    }
  }
  publish_diagnostics();
  Q_EMIT traceChanged();
  set_state(QStringLiteral("ready"), QString());
  update_cursor();
}

void HrdModel::clear_trace() {
  if (trace_ == nullptr && events_.isEmpty()) {
    return;
  }
  trace_.reset();
  duration_s_ = 0.0;
  axis_max_ = 1;
  events_.clear();
  drop_diagnostics();
  Q_EMIT traceChanged();
  update_cursor();
}

void HrdModel::set_state(const QString& state, const QString& message) {
  if (state_ == state && message_ == message) {
    return;
  }
  state_ = state;
  message_ = message;
  Q_EMIT stateChanged();
}

void HrdModel::publish_diagnostics() {
  if (diagnostics_ == nullptr || diag_source_.isEmpty()) {
    return;
  }
  if (trace_ == nullptr || trace_->root->diagnostics() == nullptr) {
    diagnostics_->removeSource(diag_source_);
    return;
  }
  std::vector<DiagnosticEntry> entries;
  for (const fb::Diagnostic* d : *trace_->root->diagnostics()) {
    DiagnosticEntry entry;
    entry.severity = static_cast<DiagSeverity>(static_cast<int>(d->severity()));
    entry.code = d->code() != nullptr ? QString::fromUtf8(d->code()->c_str()) : QString();
    entry.message = d->message() != nullptr ? QString::fromUtf8(d->message()->c_str()) : QString();
    entry.spec_ref = d->spec_ref() != nullptr ? QString::fromUtf8(d->spec_ref()->c_str()) : QString();
    entries.push_back(std::move(entry));
  }
  diagnostics_->setSource(diag_source_, std::move(entries));
}

void HrdModel::drop_diagnostics() {
  if (diagnostics_ != nullptr && !diag_source_.isEmpty()) {
    diagnostics_->removeSource(diag_source_);
  }
}

// ---- Reading the trace -----------------------------------------------------------------------------------------

int HrdModel::pointCount() const {
  return trace_ != nullptr && trace_->root->frame() != nullptr ? static_cast<int>(trace_->root->frame()->size()) : 0;
}
qlonglong HrdModel::cpbSizeBits() const {
  return trace_ != nullptr ? static_cast<qlonglong>(trace_->root->cpb_size_bits()) : 0;
}
qlonglong HrdModel::bitRateBps() const {
  return trace_ != nullptr ? static_cast<qlonglong>(trace_->root->bit_rate_bps()) : 0;
}
bool HrdModel::cbr() const {
  return trace_ != nullptr && trace_->root->cbr();
}
bool HrdModel::lowDelay() const {
  return trace_ != nullptr && trace_->root->low_delay_hrd();
}
int HrdModel::conformanceType() const {
  return trace_ != nullptr ? static_cast<int>(trace_->root->conformance_type()) : 0;
}
int HrdModel::underflowCount() const {
  return trace_ != nullptr ? static_cast<int>(trace_->root->underflow_count()) : 0;
}
int HrdModel::overflowCount() const {
  return trace_ != nullptr ? static_cast<int>(trace_->root->overflow_count()) : 0;
}

qlonglong HrdModel::cursorFullnessBits() const {
  if (cursor_ < 0 || trace_ == nullptr) {
    return 0;
  }
  return static_cast<qlonglong>(
      trace_->root->frame()->Get(static_cast<flatbuffers::uoffset_t>(cursor_))->cpb_fullness_bits());
}

double HrdModel::cursorPercent() const {
  const qlonglong size = cpbSizeBits();
  if (cursor_ < 0 || size <= 0) {
    return 0.0;
  }
  return std::round(static_cast<double>(cursorFullnessBits()) * 1000.0 / static_cast<double>(size)) / 10.0;
}

QString HrdModel::cursorText() const {
  if (cursor_ < 0 || trace_ == nullptr) {
    return {};
  }
  return tr("Fullness %1 bits (%2 % of CpbSize)").arg(cursorFullnessBits()).arg(cursorPercent(), 0, 'f', 1);
}

void HrdModel::update_cursor() {
  int point = -1;
  if (trace_ != nullptr && selection_ != nullptr) {
    const int decode = selection_->frame_decode_index();
    if (decode >= 0 && std::cmp_less(decode, trace_->point_of_decode.size())) {
      point = trace_->point_of_decode[static_cast<std::size_t>(decode)];
    }
  }
  if (point != cursor_) {
    cursor_ = point;
    Q_EMIT cursorChanged();
  } else if (trace_ != nullptr) {
    Q_EMIT cursorChanged();  // same access unit, new trace: the numbers changed
  }
}

// ---- Geometry --------------------------------------------------------------------------------------------------

qreal HrdModel::x_of(const fb::HrdPoint& point, qreal width) const {
  if (trace_ == nullptr || trace_->last_removal <= trace_->first_removal) {
    return 0.0;
  }
  return width * seconds_between(trace_->first_removal, static_cast<std::int64_t>(point.removal_time_90k())) /
         seconds_between(trace_->first_removal, trace_->last_removal);
}

qreal HrdModel::yOfBits(qlonglong bits, qreal height) const {
  return height - (height * static_cast<double>(bits) / static_cast<double>(axis_max_));
}

QPointF HrdModel::position(int point, qreal width, qreal height) const {
  if (trace_ == nullptr || point < 0 || point >= pointCount()) {
    return {};
  }
  const fb::HrdPoint& p = *trace_->root->frame()->Get(static_cast<flatbuffers::uoffset_t>(point));
  return {x_of(p, width), yOfBits(static_cast<qlonglong>(p.cpb_fullness_bits()), height)};
}

QList<QPointF> HrdModel::curve(qreal width, qreal height) const {
  QList<QPointF> line;
  const int count = pointCount();
  if (count == 0 || width <= 0.0) {
    return line;
  }
  const auto* frames = trace_->root->frame();
  if (static_cast<double>(count) <= 2.0 * width) {
    line.reserve(count);
    for (int i = 0; i < count; ++i) {
      line.push_back(position(i, width, height));
    }
    return line;
  }
  // Per pixel column: its lowest and highest point, in time order.
  int column = -1;
  int low = 0;
  int high = 0;
  const auto flush = [&] {
    if (column < 0) {
      return;
    }
    const QPointF a = position(low, width, height);
    const QPointF b = position(high, width, height);
    if (low == high) {
      line.push_back(a);
    } else if (low < high) {
      line.push_back(a);
      line.push_back(b);
    } else {
      line.push_back(b);
      line.push_back(a);
    }
  };
  for (int i = 0; i < count; ++i) {
    const auto c = static_cast<int>(x_of(*frames->Get(static_cast<flatbuffers::uoffset_t>(i)), width));
    if (c != column) {
      flush();
      column = c;
      low = i;
      high = i;
      continue;
    }
    const auto bits = [&](int p) { return frames->Get(static_cast<flatbuffers::uoffset_t>(p))->cpb_fullness_bits(); };
    if (bits(i) < bits(low)) {
      low = i;
    }
    if (bits(i) > bits(high)) {
      high = i;
    }
  }
  flush();
  return line;
}

int HrdModel::nearestPoint(qreal x, qreal width) const {
  const int count = pointCount();
  if (count == 0) {
    return -1;
  }
  const auto* frames = trace_->root->frame();
  int best = 0;
  double best_distance = std::numeric_limits<double>::infinity();
  for (int i = 0; i < count; ++i) {
    const double distance = std::abs(x_of(*frames->Get(static_cast<flatbuffers::uoffset_t>(i)), width) - x);
    if (distance < best_distance) {
      best_distance = distance;
      best = i;
    }
  }
  return best;
}

void HrdModel::selectPoint(int point) {
  if (trace_ == nullptr || selection_ == nullptr || point < 0 || point >= pointCount()) {
    return;
  }
  const int decode =
      static_cast<int>(trace_->root->frame()->Get(static_cast<flatbuffers::uoffset_t>(point))->decode_index());
  selection_->selectFrame(decode, -1, kOrigin);
}

void HrdModel::activateEvent(int event_index) {
  if (event_index < 0 || event_index >= events_.size()) {
    return;
  }
  selectPoint(events_.at(event_index).toMap().value(key("point")).toInt());
}

}  // namespace ovt::app

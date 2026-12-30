// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "extract_actions.h"

#include <QFileInfo>
#include <QTemporaryFile>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <map>
#include <set>
#include <system_error>
#include <utility>

#include "export_actions.h"
#include "flatbuffers/flatbuffers.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "ovt/index.h"
#include "stream_session.h"

namespace ovt::app {

namespace {

constexpr std::uint8_t kAv1SequenceHeader = 1;  // OBU_SEQUENCE_HEADER

const QString kModeUnits = QStringLiteral("units");
const QString kModeFrames = QStringLiteral("frames");
const QString kModeRaps = QStringLiteral("raps");
const QString kModeTrack = QStringLiteral("track");

bool parse_uint(std::string_view s, std::uint64_t& out) {
  if (s.empty()) {
    return false;
  }
  const auto* end = s.data() + s.size();
  const auto [ptr, ec] = std::from_chars(s.data(), end, out);
  return ec == std::errc() && ptr == end;
}

std::optional<ExtractBy> mode_of(const QString& mode) {
  if (mode == kModeUnits) {
    return ExtractBy::Units;
  }
  if (mode == kModeFrames) {
    return ExtractBy::Frames;
  }
  if (mode == kModeRaps) {
    return ExtractBy::Raps;
  }
  if (mode == kModeTrack) {
    return ExtractBy::Track;
  }
  return std::nullopt;
}

// "index 500 > last frame 299" for a Range part past the end; "" when every Range part is in range.
QString range_error(const std::vector<SelectorPart>& parts, std::uint64_t count, const QString& what) {
  const std::uint64_t last = count == 0 ? 0 : count - 1;
  for (const SelectorPart& part : parts) {
    if (part.kind == SelectorPart::Kind::Range && (count == 0 || part.first > last)) {
      return QObject::tr("bad selector: index %1 > last %2 %3").arg(part.first).arg(what).arg(last);
    }
  }
  return {};
}

// The first id-like field of a parameter set's header tree (the rule of the analysis session and of
// cli/src/cmd/extract.cpp): vps / sps / pps ids of H.264 and H.265.
std::optional<std::uint64_t> header_ps_id(const fb::SyntaxNode* root) {
  static constexpr std::array<std::string_view, 5> kIdNames = {"vps_video_parameter_set_id", "seq_parameter_set_id",
                                                               "sps_seq_parameter_set_id", "pic_parameter_set_id",
                                                               "pps_pic_parameter_set_id"};
  std::vector<const fb::SyntaxNode*> stack;
  if (root != nullptr) {
    stack.push_back(root);
  }
  while (!stack.empty()) {
    const fb::SyntaxNode* node = stack.back();
    stack.pop_back();
    if (node->name() != nullptr && std::ranges::find(kIdNames, node->name()->string_view()) != kIdNames.end()) {
      return node->uvalue();
    }
    if (node->children() != nullptr) {
      for (std::uint32_t i = node->children()->size(); i > 0; --i) {
        stack.push_back(node->children()->Get(i - 1));
      }
    }
  }
  return std::nullopt;
}

// True for a unit that carries picture data: an H.264 slice (types 1 to 5), an H.265 VCL NAL (types 0 to 31) or an
// AV1 frame, frame header or tile group OBU (same rule as core/src/index/min_cvs.cpp).
bool is_vcl_unit(fb::Codec codec, std::uint32_t type) {
  switch (codec) {
    case fb::Codec::H264:
      return type >= 1 && type <= 5;
    case fb::Codec::H265:
      return type <= 31;
    case fb::Codec::AV1:
      return type == 3 || type == 4 || type == 6;
    default:
      return false;
  }
}

// --raps: the last parameter set of each (type, id) before the picture's first VCL unit (AV1: the last sequence
// header), as core/src/index/min_cvs.cpp does; only copies before the picture's first unit are added.
void add_parameter_sets_before(const fb::StreamIndex& idx, std::uint32_t first_unit, std::uint32_t first_vcl,
                               std::vector<char>& pick) {
  const auto* sets = idx.parameter_sets();
  if (sets == nullptr) {
    return;
  }
  const bool av1 = idx.codec() == fb::Codec::AV1;
  std::map<std::pair<std::uint8_t, std::int64_t>, std::uint32_t> last;
  for (const fb::Unit* u : *sets) {
    if (u->index() >= first_vcl || (av1 && u->type() != kAv1SequenceHeader)) {
      continue;
    }
    const auto id = av1 ? std::optional<std::uint64_t>{0} : header_ps_id(u->header());
    last[{u->type(), id ? static_cast<std::int64_t>(*id) : -1}] = u->index();
  }
  for (const auto& [key, unit] : last) {
    if (unit < first_unit) {
      pick[unit] = 1;
    }
  }
}

// The frame's own units without SEI when asked; `raps` adds the parameter sets they depend on.
void pick_own_units(const ExtractPlan& plan, const fb::StreamIndex& idx, const fb::FrameInfo& frame,
                    const std::set<std::uint32_t>& sei, std::vector<char>& pick) {
  if (frame.units() == nullptr) {
    return;
  }
  const auto n = static_cast<std::uint32_t>(pick.size());
  std::uint32_t first = n;
  std::uint32_t first_vcl = n;
  for (const std::uint32_t u : *frame.units()) {
    if (u < n && !sei.contains(u)) {
      pick[u] = 1;
    }
    first = std::min(first, u);
    if (u < n && is_vcl_unit(idx.codec(), idx.units()->Get(u)->type())) {
      first_vcl = std::min(first_vcl, u);
    }
  }
  if (plan.by == ExtractBy::Raps && first < n) {
    add_parameter_sets_before(idx, first, first_vcl == n ? first : first_vcl, pick);
  }
}

// The min-CVS chain of frame `t` into `pick`.
ovt_status pick_min_cvs(StreamCoreApi& api, ovt_Stream* stream, const fb::StreamIndex& idx, const ExtractPlan& plan,
                        std::int32_t t, std::vector<char>& pick) {
  std::vector<std::uint8_t> raw;
  const ovt_status st = api.min_cvs_units(stream, t, plan.with_sei, raw);
  if (st != OVT_OK) {
    return st;
  }
  flatbuffers::Verifier verifier(raw.data(), raw.size());
  if (!verifier.VerifyBuffer<fb::UIntList>(nullptr)) {
    return OVT_E_CORRUPT;
  }
  const auto* list = flatbuffers::GetRoot<fb::UIntList>(raw.data());
  if (list->values() != nullptr) {
    for (const std::uint32_t u : *list->values()) {
      if (u < pick.size() && idx.units() != nullptr) {
        pick[u] = 1;
      }
    }
  }
  return OVT_OK;
}

}  // namespace

std::optional<std::vector<SelectorPart>> parse_selector(std::string_view text) {
  std::vector<SelectorPart> parts;
  for (std::size_t at = 0; at <= text.size();) {
    const std::size_t comma = std::min(text.find(',', at), text.size());
    std::string_view p = text.substr(at, comma - at);
    at = comma + 1;
    SelectorPart part;
    if (p == "all") {
      parts.push_back(part);
      continue;
    }
    if (p == "rap") {
      part.kind = SelectorPart::Kind::Rap;
      parts.push_back(part);
      continue;
    }
    if (p.starts_with("every:")) {
      part.kind = SelectorPart::Kind::Every;
      if (!parse_uint(p.substr(6), part.step) || part.step == 0) {
        return std::nullopt;
      }
      parts.push_back(part);
      continue;
    }
    part.kind = SelectorPart::Kind::Range;
    if (const std::size_t slash = p.find('/'); slash != std::string_view::npos) {
      if (!parse_uint(p.substr(slash + 1), part.step) || part.step == 0) {
        return std::nullopt;
      }
      p = p.substr(0, slash);
    }
    const std::size_t dash = p.find('-');
    if (!parse_uint(p.substr(0, dash), part.first)) {
      return std::nullopt;
    }
    if (dash == std::string_view::npos) {
      part.last = part.first;
    } else if (dash + 1 < p.size() && (!parse_uint(p.substr(dash + 1), part.last) || part.last < part.first)) {
      return std::nullopt;
    }
    parts.push_back(part);
  }
  return parts;
}

bool selector_matches(const std::vector<SelectorPart>& parts, std::uint64_t i, bool sync) {
  return std::ranges::any_of(parts, [&](const SelectorPart& p) {
    switch (p.kind) {
      case SelectorPart::Kind::All:
        return true;
      case SelectorPart::Kind::Rap:
        return sync;
      case SelectorPart::Kind::Every:
        return i % p.step == 0;
      case SelectorPart::Kind::Range:
        return i >= p.first && i <= p.last && (i - p.first) % p.step == 0;
    }
    return false;
  });
}

const char* default_framing(std::uint8_t codec) {
  switch (static_cast<fb::Codec>(codec)) {
    case fb::Codec::H264:
    case fb::Codec::H265:
      return "annexb";
    case fb::Codec::AV1:
      return "obu";
    default:
      return "";
  }
}

QString framing_extension(std::uint8_t codec, const QString& to) {
  const QString framing = to.isEmpty() ? QString::fromLatin1(default_framing(codec)) : to;
  if (framing == QLatin1String("ivf")) {
    return QStringLiteral("ivf");
  }
  if (framing == QLatin1String("obu")) {
    return QStringLiteral("obu");
  }
  return static_cast<fb::Codec>(codec) == fb::Codec::H265 ? QStringLiteral("h265") : QStringLiteral("h264");
}

namespace {

// The framing check of plan_extract: "" when `plan.to` suits the codec.
QString framing_error(const fb::StreamIndex& index, const std::string& to) {
  const bool h26x = index.codec() == fb::Codec::H264 || index.codec() == fb::Codec::H265;
  if (to == "annexb" && !h26x) {
    return QObject::tr("Annex B framing applies to H.264 and H.265 streams (use OBU or IVF).");
  }
  if (to != "annexb" && (h26x || (to != "obu" && to != "ivf"))) {
    return QObject::tr("OBU and IVF framing apply to AV1 streams (use Annex B).");
  }
  return {};
}

// The selector of a Units or Frames plan: parsed into `plan.parts` and range-checked; "" when valid.
QString selector_error(const fb::StreamIndex& index, ExtractBy by, const QString& selector, ExtractPlan& plan) {
  const QString what = by == ExtractBy::Units ? QObject::tr("unit") : QObject::tr("frame");
  const auto parts = parse_selector(selector.trimmed().toStdString());
  if (selector.trimmed().isEmpty() || !parts) {
    return QObject::tr("bad selector '%1': not a %2 selector").arg(selector, what);
  }
  plan.parts = *parts;
  const auto size_of = [](const auto* v) { return v == nullptr ? std::uint64_t{0} : std::uint64_t{v->size()}; };
  const std::uint64_t count = by == ExtractBy::Units ? size_of(index.units()) : size_of(index.display_order());
  return range_error(plan.parts, count, what);
}

// The units of every frame the plan's selector picks, into `pick` (Frames and Raps plans).
ovt_status pick_frames(StreamCoreApi& api, ovt_Stream* stream, const fb::StreamIndex& index, const ExtractPlan& plan,
                       std::vector<char>& pick, QString& error) {
  const auto* frames = index.frames();
  const auto* order = index.display_order();
  const std::uint32_t shown = order == nullptr ? 0 : order->size();
  std::set<std::uint32_t> sei;
  if (!plan.with_sei && index.sei() != nullptr) {
    for (const fb::Unit* u : *index.sei()) {
      sei.insert(u->index());
    }
  }
  for (std::uint32_t d = 0; d < shown; ++d) {
    const std::int32_t t = order->Get(d);
    if (t < 0 || frames == nullptr || static_cast<std::uint32_t>(t) >= frames->size()) {
      continue;
    }
    const fb::FrameInfo& frame = *frames->Get(static_cast<std::uint32_t>(t));
    if (!selector_matches(plan.parts, d, frame.is_rap())) {
      continue;
    }
    if (!plan.min_cvs) {
      pick_own_units(plan, index, frame, sei, pick);
      continue;
    }
    if (const ovt_status st = pick_min_cvs(api, stream, index, plan, t, pick); st != OVT_OK) {
      error = QObject::tr("min-CVS of frame %1: %2").arg(t).arg(QString::fromUtf8(ovt_status_string(st)));
      return st;
    }
  }
  return OVT_OK;
}

}  // namespace

QString plan_extract(const fb::StreamIndex& index, ExtractBy by, const QString& selector, bool min_cvs, bool with_sei,
                     int temporal_id, const QString& to, ExtractPlan& plan) {
  const auto codec = static_cast<std::uint8_t>(index.codec());
  if (*default_framing(codec) == '\0') {
    return QObject::tr("Extract supports H.264, H.265 and AV1 streams.");
  }
  plan = ExtractPlan{};
  plan.by = by;
  plan.temporal_id = temporal_id;
  plan.min_cvs = by == ExtractBy::Raps ? false : min_cvs;
  plan.with_sei = by == ExtractBy::Raps ? true : with_sei;
  plan.to = to.isEmpty() ? default_framing(codec) : to.toStdString();
  if (const QString bad = framing_error(index, plan.to); !bad.isEmpty()) {
    return bad;
  }
  if (temporal_id < -1) {
    return QObject::tr("The temporal id must be 0 or more.");
  }
  if (by == ExtractBy::Units || by == ExtractBy::Frames) {
    return selector_error(index, by, selector, plan);
  }
  if (by == ExtractBy::Raps) {
    plan.parts.push_back(SelectorPart{SelectorPart::Kind::Rap, 0, UINT64_MAX, 1});
  }
  return {};
}

ovt_status resolve_extract_units(StreamCoreApi& api, ovt_Stream* stream, const fb::StreamIndex& index,
                                 const ExtractPlan& plan, std::vector<std::uint32_t>& units, QString& error) {
  units.clear();
  const auto* all = index.units();
  const std::uint32_t n = all == nullptr ? 0 : all->size();
  std::vector<char> pick(n, 0);
  if (plan.by == ExtractBy::Track) {
    std::ranges::fill(pick, 1);
  } else if (plan.by == ExtractBy::Units) {
    for (std::uint32_t i = 0; i < n; ++i) {
      pick[i] = selector_matches(plan.parts, i, false) ? 1 : 0;
    }
  } else if (const ovt_status st = pick_frames(api, stream, index, plan, pick, error); st != OVT_OK) {
    return st;
  }
  for (std::uint32_t i = 0; i < n; ++i) {
    if (pick[i] != 0 && (plan.temporal_id < 0 || all->Get(i)->temporal_id() <= plan.temporal_id)) {
      units.push_back(i);
    }
  }
  return OVT_OK;
}

ExtractActions::ExtractActions(QObject* parent) : QObject(parent) {}

ExtractActions::~ExtractActions() = default;

void ExtractActions::bind(QObject* sessions, QObject* selection) {
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  sessions_ = qobject_cast<StreamSessions*>(sessions);
  selection_ = qobject_cast<SelectionModel*>(selection);
  if (sessions_ != nullptr) {
    connect(sessions_, &StreamSessions::activeChanged, this, &ExtractActions::availabilityChanged);
  }
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, &ExtractActions::availabilityChanged);
  }
  Q_EMIT availabilityChanged();
}

void ExtractActions::setFixedSession(StreamSession* session) {
  fixed_session_ = session;
  Q_EMIT availabilityChanged();
}

StreamSession* ExtractActions::session() const {
  if (fixed_session_ != nullptr) {
    return fixed_session_->state() == StreamSession::State::Ready ? fixed_session_.data() : nullptr;
  }
  if (sessions_ == nullptr) {
    return nullptr;
  }
  if (selection_ != nullptr && !selection_->file_id().isEmpty()) {
    StreamSession* s = sessions_->session(selection_->file_id());
    return s != nullptr && s->state() == StreamSession::State::Ready ? s : nullptr;
  }
  return sessions_->activeSession();
}

QString ExtractActions::unavailableReason() const {
  const StreamSession* s = session();
  if (s == nullptr || !s->index()) {
    return tr("No indexed stream is open.");
  }
  if (*default_framing(s->codec()) == '\0') {
    return tr("Extract supports H.264, H.265 and AV1 streams.");
  }
  return {};
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
QVariantList ExtractActions::modes() const {
  const auto entry = [](const QString& value, const QString& text) {
    return QVariantMap{{QStringLiteral("value"), value}, {QStringLiteral("text"), text}};
  };
  return {entry(kModeFrames, tr("Frames (display indices) with what decodes them")),
          entry(kModeUnits, tr("Units (exactly these)")),
          entry(kModeRaps, tr("Every RAP picture with its parameter sets")), entry(kModeTrack, tr("The whole track"))};
}

QVariantList ExtractActions::framings() const {
  const StreamSession* s = session();
  const auto entry = [](const QString& value, const QString& text) {
    return QVariantMap{{QStringLiteral("value"), value}, {QStringLiteral("text"), text}};
  };
  QVariantList out;
  const auto codec = static_cast<fb::Codec>(s != nullptr ? s->codec() : 0);
  if (codec == fb::Codec::H264 || codec == fb::Codec::H265) {
    out.push_back(entry(QString(), tr("Annex B (default)")));
  } else if (codec == fb::Codec::AV1) {
    out.push_back(entry(QString(), tr("Low-overhead OBU (default)")));
    out.push_back(entry(QStringLiteral("ivf"), tr("IVF")));
  }
  return out;
}

QString ExtractActions::defaultSelector(const QString& mode) const {
  if (selection_ == nullptr) {
    return QStringLiteral("0");
  }
  if (mode == kModeUnits) {
    return QString::number(std::max(0, selection_->unit_index()));
  }
  if (mode == kModeFrames) {
    return QString::number(std::max(0, selection_->frame_display_index()));
  }
  return {};
}

QString ExtractActions::rangeHint() const {
  const StreamSession* s = session();
  if (s == nullptr || !s->index()) {
    return {};
  }
  const fb::StreamIndex& idx = s->index()->index();
  const auto units = idx.units() == nullptr ? 0U : idx.units()->size();
  const auto frames = idx.display_order() == nullptr ? 0U : idx.display_order()->size();
  return tr("Units 0-%1 · frames 0-%2 · selectors: N, A-B, A-B/S, A,B,C, rap, every:N, all")
      .arg(units == 0 ? 0 : units - 1)
      .arg(frames == 0 ? 0 : frames - 1);
}

QString ExtractActions::streamBaseName() const {
  const StreamSession* s = session();
  if (s != nullptr && !s->path().isEmpty()) {
    return QFileInfo(s->path()).completeBaseName();
  }
  return QStringLiteral("ovt");
}

QString ExtractActions::defaultFileName(const QString& mode, const QString& to) const {
  const StreamSession* s = session();
  return QStringLiteral("%1_%2.%3")
      .arg(streamBaseName(), mode.isEmpty() ? kModeFrames : mode, framing_extension(s != nullptr ? s->codec() : 0, to));
}

QString ExtractActions::check(const QString& mode, const QString& selector, bool minCvs, bool withSei, int temporalId,
                              const QString& to) const {
  const StreamSession* s = session();
  const auto by = mode_of(mode);
  if (s == nullptr || !s->index() || !by) {
    return unavailableReason();
  }
  ExtractPlan plan;
  return plan_extract(s->index()->index(), *by, selector, minCvs, withSei, temporalId, to, plan);
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
bool ExtractActions::exists(const QString& path) const {
  return !path.isEmpty() && QFileInfo::exists(path);
}

QString ExtractActions::start(const QString& mode, const QString& selector, bool minCvs, bool withSei, int temporalId,
                              const QString& to, const QString& path, bool replace) {
  StreamSession* s = session();
  if (const QString why = unavailableReason(); !why.isEmpty()) {
    return why;
  }
  const auto by = mode_of(mode);
  if (path.isEmpty() || !by) {
    return tr("Choose what to extract and a file.");
  }
  if (!replace && exists(path)) {
    return tr("%1 already exists.").arg(path);
  }
  auto plan = std::make_shared<ExtractPlan>();
  const std::shared_ptr<const StreamIndexHandle> index = s->index();
  if (const QString bad = plan_extract(index->index(), *by, selector, minCvs, withSei, temporalId, to, *plan);
      !bad.isEmpty()) {
    return bad;
  }
  auto request = std::make_shared<ExportCallRequest>();
  auto units = std::make_shared<int>(0);
  ExportCallRequest* raw = request.get();  // the job holds `request`, so it outlives the call
  request->call = [index, plan, units, raw](StreamCoreApi& api, ovt_Stream* stream, ovt_Container* /*container*/,
                                            std::vector<std::uint8_t>& out) {
    std::vector<std::uint32_t> picked;
    QString error;
    if (const ovt_status st = resolve_extract_units(api, stream, index->index(), *plan, picked, error); st != OVT_OK) {
      raw->error = error;
      return st;
    }
    if (picked.empty()) {
      raw->error = QObject::tr("The selection names no unit to write.");
      return OVT_E_INVALID_ARG;
    }
    *units = static_cast<int>(picked.size());
    return api.extract(stream, picked, plan->to.c_str(), out);
  };
  const quint64 job = s->requestExport(tr("Extract"), request);
  if (job == 0) {
    return tr("The file is not ready to extract from.");
  }
  connect(s, &StreamSession::exportFinished, this, &ExtractActions::on_session_export, Qt::UniqueConnection);
  // exportFinished() is not emitted once the session leaves Ready: closing or deleting it fails what is pending.
  connect(s, &StreamSession::closed, this, &ExtractActions::on_session_closed, Qt::UniqueConnection);
  connect(s, &QObject::destroyed, this, &ExtractActions::on_session_gone, Qt::UniqueConnection);
  pending_.insert(job, Pending{path, s, request, units});
  Q_EMIT busyChanged();
  return {};
}

void ExtractActions::on_session_export(quint64 job, int /*status*/) {
  if (!pending_.contains(job)) {
    return;  // another export's job (ExportActions listens to the same signal)
  }
  const Pending p = pending_.take(job);
  const ExportCallRequest& r = *p.request;
  if (r.status != OVT_OK) {
    complete(p.path,
             r.error.isEmpty() ? tr("The extraction failed (status %1).").arg(static_cast<int>(r.status)) : r.error);
    return;
  }
  if (r.bytes.empty()) {
    complete(p.path, tr("Nothing to extract."));
    return;
  }
  QTemporaryFile part(p.path + QStringLiteral(".XXXXXX.part"));
  if (!part.open()) {
    complete(p.path, tr("Cannot write %1: %2").arg(p.path, part.errorString()));
    return;
  }
  const auto size = static_cast<qint64>(r.bytes.size());
  if (part.write(reinterpret_cast<const char*>(r.bytes.data()), size) != size ||  // NOLINT(*-reinterpret-cast)
      !part.flush()) {
    complete(p.path, tr("Cannot write %1: %2").arg(p.path, part.errorString()));
    return;
  }
  part.close();
  const QString error = ExportActions::finish_part(part, p.path);
  complete(p.path, error, error.isEmpty() ? *p.units : 0, error.isEmpty() ? size : 0);
}

void ExtractActions::on_session_closed() {
  on_session_gone(sender());
}

void ExtractActions::on_session_gone(QObject* session) {
  std::vector<QString> gone;
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (it->session == session) {
      gone.push_back(it->path);
      it = pending_.erase(it);
    } else {
      ++it;
    }
  }
  for (const QString& path : gone) {
    complete(path, tr("The file was closed before the extraction finished."));
  }
}

void ExtractActions::complete(const QString& path, const QString& error, int units, qint64 bytes) {
  Q_EMIT busyChanged();
  Q_EMIT finished(path, error.isEmpty(), error, units, bytes);
}

}  // namespace ovt::app

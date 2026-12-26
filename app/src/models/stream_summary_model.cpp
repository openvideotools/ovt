// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/stream_summary_model.h"

#include <QClipboard>
#include <QGuiApplication>

#include <algorithm>

#include "flatbuffers/flatbuffers.h"
#include "models/hdr_metadata_model.h"
#include "models/stream_index_adapter.h"
#include "ovt_container_generated.h"
#include "stream_session.h"

namespace ovt::app {

namespace {

// The value of the Metadata row `item` of `hdr`, or empty.
QString hdr_row(const HdrMetadataModel& hdr, const QString& item) {
  const auto& rows = hdr.rows();
  const auto it = std::ranges::find(rows, item, &HdrRow::item);
  return it == rows.end() ? QString() : it->value;
}

}  // namespace

StreamSummaryModel::StreamSummaryModel(QObject* parent) : QObject(parent) {}

StreamSummaryModel::~StreamSummaryModel() = default;

void StreamSummaryModel::setStore(FrameAnalysisStore* store) {
  if (store_ == store) {
    return;
  }
  if (store_ != nullptr) {
    disconnect(store_, nullptr, this, nullptr);
  }
  store_ = store;
  if (store_ != nullptr) {
    connect(store_, &FrameAnalysisStore::arrived, this, &StreamSummaryModel::refresh);
  }
  Q_EMIT storeChanged();
  refresh();
}

void StreamSummaryModel::bind(QObject* sessions) {
  if (sessions_ == sessions) {
    return;
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  sessions_ = sessions;
  if (auto* streams = qobject_cast<StreamSessions*>(sessions_); streams != nullptr) {
    connect(streams, &StreamSessions::activeChanged, this, &StreamSummaryModel::refresh);
    connect(streams, &StreamSessions::indexReady, this, &StreamSummaryModel::refresh);
  }
  refresh();
}

QString StreamSummaryModel::emptyText() const {
  return state_ == QLatin1String("loading") ? tr("Indexing… values fill in when the index is ready.")
                                            : tr("No stream (open a file).");
}

void StreamSummaryModel::refresh() {
  auto* streams = qobject_cast<StreamSessions*>(sessions_);
  StreamSession* session = streams != nullptr ? streams->activeSession() : nullptr;
  if (hand_fed_ && session == nullptr) {
    return;  // a hand-fed table stays until a file takes over
  }
  hand_fed_ = false;
  groups_.clear();
  shown_ = session;
  if (session == nullptr || session->state() != StreamSession::State::Ready || !session->index()) {
    state_ = session != nullptr && session->state() == StreamSession::State::Indexing ? QStringLiteral("loading")
                                                                                      : QStringLiteral("empty");
    Q_EMIT summaryChanged();
    return;
  }
  const fb::TrackInfo* track = nullptr;
  const QByteArray& info = session->trackInfo();
  if (!info.isEmpty()) {
    const auto* data = reinterpret_cast<const std::uint8_t*>(info.constData());  // NOLINT(*-reinterpret-cast)
    flatbuffers::Verifier verifier(data, static_cast<std::size_t>(info.size()));
    if (verifier.VerifyBuffer<fb::TrackInfo>(nullptr)) {
      track = flatbuffers::GetRoot<fb::TrackInfo>(data);
    }
  }
  const StreamSummary summary = summarize_stream(session->index()->index(), track);
  ColourBrief colour;
  HdrMetadataModel hdr;
  bool described = hdr.setHdrMetadata(session->hdrMetadata());
  if (const auto& stream_color = session->streamColor(); !described && stream_color.has_value()) {
    hdr.setStreamColor(*stream_color);  // a raw stream: its own description, classified by the core (WI-1.240d)
    described = true;
  }
  if (described) {
    colour.valid = true;
    colour.primaries = hdr_row(hdr, QStringLiteral("Colour primaries"));
    colour.transfer = hdr_row(hdr, QStringLiteral("Transfer characteristics"));
    colour.matrix = hdr_row(hdr, QStringLiteral("Matrix coefficients"));
    colour.range = hdr_row(hdr, QStringLiteral("Range"));
    colour.hdr_format = hdr.kind_text();
    colour.dolby = hdr.dolby_label();
  }
  AnalysisBrief analysis;
  analysis.available = session->hasAnalysis();
  analysis.analysed_frames = store_ != nullptr ? static_cast<int>(store_->size()) : 0;
  groups_ = summary_groups(summary, track, session->containerBrief(), colour, analysis);
  state_ = QStringLiteral("ready");
  Q_EMIT summaryChanged();
}

void StreamSummaryModel::showGroups(const QVariantList& groups) {
  groups_.clear();
  for (const QVariant& g : groups) {
    const QVariantMap group = g.toMap();
    SummaryGroup out{group.value(QStringLiteral("title")).toString(), {}};
    for (const QVariant& r : group.value(QStringLiteral("rows")).toList()) {
      const QVariantMap row = r.toMap();
      out.rows.push_back({row.value(QStringLiteral("key")).toString(), row.value(QStringLiteral("value")).toString(),
                          row.value(QStringLiteral("link")).toString(), row.value(QStringLiteral("tip")).toString()});
    }
    groups_.push_back(std::move(out));
  }
  hand_fed_ = true;
  state_ = QStringLiteral("ready");
  Q_EMIT summaryChanged();
}

void StreamSummaryModel::copyText() const {
  if (QClipboard* clipboard = QGuiApplication::clipboard()) {
    clipboard->setText(text());
  }
}

void StreamSummaryModel::copyJson() const {
  if (QClipboard* clipboard = QGuiApplication::clipboard()) {
    clipboard->setText(json());
  }
}

QString StreamSummaryModel::value(const QString& group, const QString& key) const {
  for (const SummaryGroup& g : groups_) {
    if (g.title != group) {
      continue;
    }
    const auto it = std::ranges::find(g.rows, key, &SummaryRow::key);
    return it == g.rows.end() ? QString() : it->value;
  }
  return {};
}

}  // namespace ovt::app

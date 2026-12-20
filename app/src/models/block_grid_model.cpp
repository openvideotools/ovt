// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// BlockGridModel (chapter 11 §11.3.10; WI-2.483). See block_grid_model.h.

#include "models/block_grid_model.h"

#include <QFile>
#include <QLocale>
#include <QMetaObject>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <cstddef>
#include <set>
#include <span>
#include <string>

#include "models/selection_info_model.h"
#include "ovt_model_generated.h"

namespace ovt::app {

const QString BlockGridModel::kOrigin = QStringLiteral("block_samples");

namespace {

constexpr std::array<const char*, BlockGridModel::kStageCount> kStageNames = {
    "Reconstruction", "Prediction", "Residual", "PreDeblock", "PreSaoOrCdef", "PreLoopRestoration", "Coefficients"};

// How a side of the comparison failed to load.
enum class Side : std::uint8_t { Ok, Pending, Unavailable, Busy, Evicted };

[[nodiscard]] const fb::PlaneRef* find_plane(const fb::FrameAnalysis& a, int stage, int plane) {
  if (a.planes() == nullptr) {
    return nullptr;
  }
  for (const auto* ref : *a.planes()) {
    if (ref->stage() == static_cast<fb::PlaneStage>(stage) && ref->plane() == plane) {
      return ref;
    }
  }
  return nullptr;
}

[[nodiscard]] std::int64_t read_sample(std::span<const std::uint8_t> p, int bytes, bool is_signed) {
  std::uint64_t u = 0;
  for (std::size_t i = 0; i < static_cast<std::size_t>(bytes); ++i) {
    u |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  if (is_signed && bytes < 8) {
    const std::uint64_t sign = std::uint64_t{1} << ((8 * bytes) - 1);
    if ((u & sign) != 0) {
      return static_cast<std::int64_t>(u) - static_cast<std::int64_t>(sign << 1);
    }
  }
  return static_cast<std::int64_t>(u);
}

}  // namespace

BlockGridModel::BlockGridModel(QObject* parent) : QAbstractTableModel(parent) {}

BlockGridModel::~BlockGridModel() = default;

void BlockGridModel::setStore(FrameAnalysisStore* store) {
  if (store_ == store) {
    return;
  }
  if (store_ != nullptr) {
    disconnect(store_, nullptr, this, nullptr);
  }
  store_ = store;
  retried_a_.clear();
  if (store_ != nullptr) {
    connect(store_, &FrameAnalysisStore::arrived, this, [this](FrameId) { refresh(); });
    connect(store_, &FrameAnalysisStore::pendingChanged, this, [this] { refresh(); });
  }
  Q_EMIT storeChanged();
  refresh();
}

void BlockGridModel::setBStore(FrameAnalysisStore* store) {
  if (b_store_ == store) {
    return;
  }
  if (b_store_ != nullptr) {
    disconnect(b_store_, nullptr, this, nullptr);
  }
  b_store_ = store;
  retried_b_.clear();
  if (b_store_ != nullptr) {
    connect(b_store_, &FrameAnalysisStore::arrived, this, [this](FrameId) { refresh(); });
    connect(b_store_, &FrameAnalysisStore::pendingChanged, this, [this] { refresh(); });
  }
  Q_EMIT configChanged();
  refresh();
}

void BlockGridModel::setSelection(SelectionModel* selection) {
  if (selection_ == selection) {
    return;
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  selection_ = selection;
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, [this](int mask) {
      constexpr int kRelevant = SelectionModel::ChangeFrame | SelectionModel::ChangeBlock;
      if ((mask & kRelevant) != 0) {
        refresh();
      }
    });
  }
  Q_EMIT selectionChanged();
  refresh();
}

void BlockGridModel::setBDecodeIndex(int decode_index) {
  if (b_decode_index_ == decode_index) {
    return;
  }
  b_decode_index_ = decode_index;
  Q_EMIT configChanged();
  refresh();
}

void BlockGridModel::setSource(int source) {
  source = std::clamp<int>(source, SourceA, SourceDiff);
  if (source_ == source) {
    return;
  }
  source_ = source;
  Q_EMIT configChanged();
  refresh();
}

void BlockGridModel::setStage(int stage) {
  stage = std::clamp(stage, 0, kStageCount - 1);
  if (stage_ == stage) {
    return;
  }
  stage_ = stage;
  Q_EMIT configChanged();
  refresh();
}

void BlockGridModel::setPlane(int plane) {
  plane = std::clamp(plane, 0, 2);
  if (plane_ == plane) {
    return;
  }
  plane_ = plane;
  Q_EMIT configChanged();
  refresh();
}

void BlockGridModel::setHex(bool hex) {
  if (hex_ == hex) {
    return;
  }
  hex_ = hex;
  Q_EMIT configChanged();
  if (!values_.empty()) {
    Q_EMIT dataChanged(index(0, 0), index(height_ - 1, width_ - 1), {Qt::DisplayRole});
  }
  Q_EMIT gridChanged();
}

QString BlockGridModel::format(std::int64_t v) const {
  if (!hex_) {
    return QString::number(v);
  }
  const QString digits = QString::number(static_cast<qulonglong>(v < 0 ? -v : v), 16).toUpper();
  return (v < 0 ? QStringLiteral("-0x") : QStringLiteral("0x")) + digits;
}

QString BlockGridModel::statsText() const {
  if (values_.empty()) {
    return {};
  }
  const QLocale en(QLocale::English);
  return QStringLiteral("mean %1  min %2  max %3  energy %4")
      .arg(en.toString(mean_, 'f', 2), format(min_), format(max_), en.toString(energy_, 'f', 0));
}

std::int64_t BlockGridModel::value(int row, int column) const {
  if (row < 0 || column < 0 || row >= height_ || column >= width_) {
    return 0;
  }
  return values_[(static_cast<std::size_t>(row) * static_cast<std::size_t>(width_)) + static_cast<std::size_t>(column)];
}

int BlockGridModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : height_;
}

int BlockGridModel::columnCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : width_;
}

QVariant BlockGridModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() >= height_ || index.column() >= width_) {
    return {};
  }
  const std::int64_t v = value(index.row(), index.column());
  switch (role) {
    case Qt::DisplayRole:
      return format(v);
    case ValueRole:
      return static_cast<qlonglong>(v);
    case RampRole:
      return static_cast<double>(v) / static_cast<double>(ramp_span_);
    default:
      return {};
  }
}

QVariant BlockGridModel::headerData(int section, Qt::Orientation orientation, int role) const {
  if (role != Qt::DisplayRole || section < 0) {
    return {};
  }
  return orientation == Qt::Horizontal ? origin_x_ + section : origin_y_ + section;
}

QHash<int, QByteArray> BlockGridModel::roleNames() const {
  return {{Qt::DisplayRole, "display"}, {ValueRole, "value"}, {RampRole, "ramp"}};
}

void BlockGridModel::clear_grid() {
  values_.clear();
  width_ = 0;
  height_ = 0;
  origin_x_ = 0;
  origin_y_ = 0;
  mean_ = 0.0;
  min_ = 0;
  max_ = 0;
  energy_ = 0.0;
  ramp_span_ = 1;
  signed_ = false;
}

void BlockGridModel::compute_stats() {
  if (values_.empty()) {
    return;
  }
  min_ = values_.front();
  max_ = values_.front();
  double sum = 0.0;
  energy_ = 0.0;
  for (const std::int64_t v : values_) {
    min_ = std::min(min_, v);
    max_ = std::max(max_, v);
    sum += static_cast<double>(v);
    energy_ += static_cast<double>(v) * static_cast<double>(v);
  }
  mean_ = sum / static_cast<double>(values_.size());
  if (signed_) {
    ramp_span_ = std::max<std::int64_t>({std::int64_t{1}, min_ < 0 ? -min_ : min_, max_});
  } else {
    ramp_span_ = std::max<std::int64_t>(1, (std::int64_t{1} << std::min(bit_depth_, 32)) - 1);
  }
}

namespace {

struct Loaded {
  int x0 = 0;
  int y0 = 0;
  int w = 0;
  int h = 0;
  int sx = 1;
  int sy = 1;
  bool is_signed = false;
  int bit_depth = 8;
  std::vector<std::int64_t> v;
};

// Reads the block rect of `stage`/`plane` of one frame's analysis into `out`. The geometry of the plane comes from the
// PlaneRef; the luma rect is scaled by the plane's subsampling (coded size / plane size).
Side load_rect(FrameAnalysisStore* store, FrameId frame, const fb::Rect& rect, int stage, int plane, Loaded& out) {
  if (store == nullptr || frame.decode_index < 0) {
    return Side::Pending;
  }
  const fb::FrameAnalysis* a = store->get(frame);
  if (a == nullptr) {
    return Side::Pending;
  }
  const fb::PlaneRef* ref = find_plane(*a, stage, plane);
  if (ref == nullptr || ref->blob_id() == nullptr || ref->width() == 0 || ref->height() == 0) {
    return Side::Unavailable;
  }
  const int sb = ref->sample_bytes();
  if (sb != 1 && sb != 2 && sb != 4) {
    return Side::Unavailable;
  }
  const int pw = static_cast<int>(ref->width());
  const int ph = static_cast<int>(ref->height());
  int cw = pw;
  int ch = ph;
  if (a->frame() != nullptr && a->frame()->coded_size() != nullptr) {
    cw = a->frame()->coded_size()->w();
    ch = a->frame()->coded_size()->h();
  }
  out.sx = std::max(1, cw / pw);
  out.sy = std::max(1, ch / ph);
  out.x0 = std::max(0, rect.x() / out.sx);
  out.y0 = std::max(0, rect.y() / out.sy);
  const int x1 = std::min(pw, (rect.x() + rect.w() + out.sx - 1) / out.sx);
  const int y1 = std::min(ph, (rect.y() + rect.h() + out.sy - 1) / out.sy);
  out.w = x1 - out.x0;
  out.h = y1 - out.y0;
  if (out.w <= 0 || out.h <= 0) {
    return Side::Unavailable;
  }
  std::vector<std::uint8_t> bytes;
  switch (store->readPlane(ref->blob_id()->str(), bytes)) {
    case FrameAnalysisStore::PlaneRead::Busy:
      return Side::Busy;
    case FrameAnalysisStore::PlaneRead::Missing:
      return Side::Evicted;  // listed by the record, gone from the core plane LRU (4 frames, 2 on Android)
    case FrameAnalysisStore::PlaneRead::Ok:
      break;
  }
  const std::size_t stride = static_cast<std::size_t>(pw) * static_cast<std::size_t>(sb);
  if (bytes.size() < stride * static_cast<std::size_t>(ph)) {
    return Side::Unavailable;
  }
  out.is_signed = ref->is_signed();
  out.bit_depth = ref->bit_depth();
  out.v.resize(static_cast<std::size_t>(out.w) * static_cast<std::size_t>(out.h));
  for (int y = 0; y < out.h; ++y) {
    const std::span<const std::uint8_t> row =
        std::span<const std::uint8_t>(bytes).subspan(static_cast<std::size_t>(out.y0 + y) * stride, stride);
    for (int x = 0; x < out.w; ++x) {
      out.v[(static_cast<std::size_t>(y) * static_cast<std::size_t>(out.w)) + static_cast<std::size_t>(x)] =
          read_sample(row.subspan(static_cast<std::size_t>(out.x0 + x) * static_cast<std::size_t>(sb)), sb,
                      out.is_signed);
    }
  }
  return Side::Ok;
}

using ReanalyseQueue = std::vector<std::pair<QPointer<FrameAnalysisStore>, FrameId>>;

// The state of a side that failed to load. A listed plane that the core no longer holds was evicted from its plane
// LRU: analyse the frame again, once per frame until a load succeeds (a plugin that cannot deliver the plane would
// otherwise loop).
QString failure_state(FrameAnalysisStore* store, FrameId frame, std::set<int>& tried, ReanalyseQueue& queue, Side side,
                      const QString& other) {
  if (side == Side::Busy) {
    return QStringLiteral("loading");
  }
  if (side != Side::Evicted) {
    return other;
  }
  if (store != nullptr && tried.insert(frame.decode_index).second) {
    queue.emplace_back(QPointer<FrameAnalysisStore>(store), frame);
    return QStringLiteral("loading");
  }
  return QStringLiteral("unavailable");
}

// A - B in place; the difference is signed whatever the sources are.
void subtract(Loaded& a, const Loaded& b) {
  for (std::size_t i = 0; i < a.v.size(); ++i) {
    a.v[i] -= b.v[i];
  }
  a.is_signed = true;
}

}  // namespace

void BlockGridModel::flush_reanalysis() {
  auto queue = std::move(reanalyse_queue_);
  reanalyse_queue_.clear();
  for (const auto& [store, frame] : queue) {
    if (store != nullptr) {
      store->reanalyse(frame);
    }
  }
}

void BlockGridModel::build_stages(const fb::FrameAnalysis& a) {
  for (int s = 0; s < kStageCount; ++s) {
    QVariantMap m;
    const bool available = find_plane(a, s, plane_) != nullptr;
    m.insert(QStringLiteral("stage"), s);
    m.insert(QStringLiteral("name"), QString::fromLatin1(kStageNames.at(static_cast<std::size_t>(s))));
    m.insert(QStringLiteral("available"), available);
    m.insert(QStringLiteral("tooltip"), available ? QString() : tr("Stage not exported by plugin"));
    stages_.push_back(m);
  }
}

QString BlockGridModel::load_grid(const fb::Rect& rect, FrameId b_frame) {
  Loaded a_side;
  Loaded b_side;
  const bool need_a = source_ != SourceB;
  const bool need_b = source_ != SourceA;
  if (need_a) {
    const Side status = load_rect(store_, selection_->frame(), rect, stage_, plane_, a_side);
    if (status != Side::Ok) {
      return failure_state(store_, selection_->frame(), retried_a_, reanalyse_queue_, status,
                           status == Side::Pending ? QStringLiteral("pending") : QStringLiteral("unavailable"));
    }
    retried_a_.erase(selection_->frame_decode_index());
  }
  if (need_b) {
    const Side status = load_rect(b_store_, b_frame, rect, stage_, plane_, b_side);
    if (status != Side::Ok) {
      return failure_state(b_store_, b_frame, retried_b_, reanalyse_queue_, status, QStringLiteral("noB"));
    }
    retried_b_.erase(b_frame.decode_index);
  }
  if (source_ == SourceDiff && (a_side.w != b_side.w || a_side.h != b_side.h)) {
    return QStringLiteral("noB");
  }
  if (source_ == SourceDiff) {
    subtract(a_side, b_side);
  }
  Loaded& shown = need_a ? a_side : b_side;
  width_ = shown.w;
  height_ = shown.h;
  origin_x_ = shown.x0;
  origin_y_ = shown.y0;
  scale_x_ = shown.sx;
  scale_y_ = shown.sy;
  bit_depth_ = shown.bit_depth;
  signed_ = shown.is_signed;
  values_ = std::move(shown.v);
  compute_stats();
  return QStringLiteral("ready");
}

void BlockGridModel::refresh() {
  beginResetModel();
  clear_grid();
  stages_.clear();
  has_b_ = false;
  state_ = QStringLiteral("none");

  if (selection_ != nullptr && store_ != nullptr && selection_->block_id() != SelectionModel::kNoBlock &&
      selection_->frame_decode_index() >= 0) {
    const fb::FrameAnalysis* a = store_->get(selection_->frame());
    const fb::Block* block = a != nullptr ? find_block(*a, selection_->block_id()) : nullptr;
    if (a == nullptr) {
      state_ = QStringLiteral("pending");
    } else if (block != nullptr && block->rect() != nullptr) {
      build_stages(*a);
      FrameId b_frame;
      b_frame.decode_index = b_decode_index_;
      b_frame.display_index = b_decode_index_;
      const fb::FrameAnalysis* b = b_store_ != nullptr && b_decode_index_ >= 0 ? b_store_->get(b_frame) : nullptr;
      has_b_ = b != nullptr && find_plane(*b, stage_, plane_) != nullptr;
      state_ = load_grid(*block->rect(), b_frame);
    }
  }
  endResetModel();
  Q_EMIT gridChanged();
  if (!reanalyse_queue_.empty()) {
    // Not from inside refresh(): reanalyse() can emit signals that call refresh() again.
    QMetaObject::invokeMethod(this, "flush_reanalysis", Qt::QueuedConnection);
  }
}

void BlockGridModel::probeCell(int row, int column) {
  if (selection_ == nullptr || row < 0 || column < 0 || row >= height_ || column >= width_) {
    return;
  }
  selection_->selectProbe((origin_x_ + column) * scale_x_, (origin_y_ + row) * scale_y_, kOrigin);
}

QString BlockGridModel::grid_text(QChar separator) const {
  QString text;
  if (values_.empty()) {
    return text;
  }
  text += QStringLiteral("y\\x");
  for (int c = 0; c < width_; ++c) {
    text += separator + QString::number(origin_x_ + c);
  }
  text += QLatin1Char('\n');
  for (int r = 0; r < height_; ++r) {
    text += QString::number(origin_y_ + r);
    for (int c = 0; c < width_; ++c) {
      text += separator + format(value(r, c));
    }
    text += QLatin1Char('\n');
  }
  return text;
}

QString BlockGridModel::tsv() const {
  return grid_text(QLatin1Char('\t'));
}

bool BlockGridModel::exportCsv(const QString& path) const {
  QFile file(path);
  if (values_.empty() || !file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    return false;
  }
  return file.write(grid_text(QLatin1Char(',')).toUtf8()) >= 0;
}

}  // namespace ovt::app

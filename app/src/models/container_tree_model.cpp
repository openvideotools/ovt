// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/container_tree_model.h"

#include <flatbuffers/flatbuffers.h>

#include <QByteArray>
#include <QClipboard>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSaveFile>
#include <QStringList>

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

#include "ovt/io.h"
#include "stream_session.h"

namespace ovt::app {

namespace {

constexpr std::string_view kUnexpanded = "CNT-0007";

QString str(const flatbuffers::String* s) {
  return s == nullptr ? QString() : QString::fromUtf8(s->data(), static_cast<qsizetype>(s->size()));
}

QString grouped(std::uint64_t v) {
  return QLocale::c().toString(static_cast<qulonglong>(v)).replace(QLatin1Char(','), QChar(0x2009));
}

bool is_unexpanded_diag(const fb::Diagnostic* d) {
  return d != nullptr && d->code() != nullptr && d->code()->string_view() == kUnexpanded;
}

// The diagnostics other than CNT-0007 (which only says "not expanded yet"): count, worst severity (-1 none), text.
struct BoxDiagnostics {
  int count = 0;
  int worst = -1;
  QString text;
};

BoxDiagnostics diagnostics_of(const fb::BoxNode& box) {
  BoxDiagnostics out;
  if (box.diagnostics() == nullptr) {
    return out;
  }
  for (const fb::Diagnostic* d : *box.diagnostics()) {
    if (d == nullptr || is_unexpanded_diag(d)) {
      continue;
    }
    ++out.count;
    out.worst = std::max(out.worst, static_cast<int>(d->severity()));
    out.text += (out.text.isEmpty() ? QString() : QStringLiteral("\n")) +
                QStringLiteral("%1 %2: %3")
                    .arg(QString::fromUtf8(fb::EnumNameSeverity(d->severity())), str(d->code()), str(d->message()));
  }
  return out;
}

const fb::Field* field_named(const fb::BoxNode& box, std::string_view name) {
  if (box.fields() == nullptr) {
    return nullptr;
  }
  for (const fb::Field* f : *box.fields()) {
    if (f != nullptr && f->name() != nullptr && f->name()->string_view() == name) {
      return f;
    }
  }
  return nullptr;
}

QString field_text(const fb::BoxNode& box, std::string_view name) {
  const fb::Field* f = field_named(box, name);
  if (f == nullptr) {
    return {};
  }
  // Fourccs, fixed-point and named values carry their text in svalue (#415); plain numbers do not.
  const QString text = str(f->svalue());
  return text.isEmpty() ? grouped(f->uvalue()) : text;
}

// "trak" and "trak[0]" name the same box.
QString normalized_path(const QString& path) {
  QStringList segments = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
  for (QString& s : segments) {
    if (s.endsWith(QStringLiteral("[0]"))) {
      s.chop(3);
    }
  }
  return segments.join(QLatin1Char('/'));
}

}  // namespace

// ---- ContainerGuard ----------------------------------------------------------------------------------------------

std::vector<std::uint8_t> ContainerGuard::tree() {
  const std::unique_lock lock(mutex_);
  if (container_ == nullptr) {
    return {};
  }
  // The buffer is valid until the next expand, which the exclusive lock keeps out while it is copied.
  const ovt_Buffer buffer = ovt_container_tree(container_);
  if (buffer.data == nullptr || buffer.size == 0) {
    return {};
  }
  return {buffer.data, std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size))};
}

ovt_status ContainerGuard::expand(std::uint64_t box_offset) {
  const std::unique_lock lock(mutex_);
  return container_ == nullptr ? OVT_E_INVALID_ARG : ovt_container_expand(container_, box_offset);
}

std::vector<std::uint8_t> ContainerGuard::fragments(int track_index) {
  const std::unique_lock lock(mutex_);
  ovt_Buffer buffer{nullptr, 0};
  if (container_ == nullptr || ovt_container_fragments(container_, track_index, nullptr, &buffer) != OVT_OK) {
    ovt_buffer_free(&buffer);
    return {};
  }
  std::vector<std::uint8_t> out(buffer.data, std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  ovt_buffer_free(&buffer);
  return out;
}

std::vector<std::uint8_t> ContainerGuard::samples(int track_index) {
  const std::unique_lock lock(mutex_);
  ovt_Buffer buffer{nullptr, 0};
  if (container_ == nullptr || ovt_container_sample_table(container_, track_index, 0, 0, &buffer) != OVT_OK) {
    ovt_buffer_free(&buffer);
    return {};
  }
  std::vector<std::uint8_t> out(buffer.data, std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  ovt_buffer_free(&buffer);
  return out;
}

std::vector<std::uint8_t> ContainerGuard::edit_list(int track_index) {
  const std::unique_lock lock(mutex_);
  ovt_Buffer buffer{nullptr, 0};
  if (container_ == nullptr || ovt_container_edit_list(container_, track_index, nullptr, &buffer) != OVT_OK) {
    ovt_buffer_free(&buffer);
    return {};
  }
  std::vector<std::uint8_t> out(buffer.data, std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  ovt_buffer_free(&buffer);
  return out;
}

std::vector<std::uint8_t> ContainerGuard::encryption(int track_index) {
  const std::unique_lock lock(mutex_);
  ovt_Buffer buffer{nullptr, 0};
  // One sample is enough for the track-level summary (count 0 would build the map of every sample).
  if (container_ == nullptr || ovt_container_encryption(container_, track_index, 0, 1, &buffer) != OVT_OK) {
    ovt_buffer_free(&buffer);
    return {};
  }
  std::vector<std::uint8_t> out(buffer.data, std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  ovt_buffer_free(&buffer);
  return out;
}

std::vector<std::uint8_t> ContainerGuard::hdr(int track_index) {
  const std::unique_lock lock(mutex_);
  ovt_Buffer buffer{nullptr, 0};
  if (container_ == nullptr ||
      ovt_container_hdr_metadata(container_, track_index, nullptr, &buffer, nullptr) != OVT_OK) {
    ovt_buffer_free(&buffer);
    return {};
  }
  std::vector<std::uint8_t> out(buffer.data, std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  ovt_buffer_free(&buffer);
  return out;
}

std::uint64_t ContainerGuard::size() const {
  if (const std::shared_lock file_lock(file_mutex_); file_ != nullptr) {
    return ovt_file_size(file_);
  }
  const std::shared_lock lock(mutex_);
  return container_ != nullptr ? ContainerByteSource(container_).size() : 0;
}

std::size_t ContainerGuard::read(std::uint64_t offset, std::uint8_t* dst, std::size_t len) const {
  if (const std::shared_lock file_lock(file_mutex_); file_ != nullptr) {
    std::size_t got = 0;
    return ovt_file_read(file_, offset, dst, len, &got) == OVT_OK ? got : 0;
  }
  const std::shared_lock lock(mutex_);
  return container_ != nullptr ? ContainerByteSource(container_).read(offset, dst, len) : 0;
}

ovt_status ContainerGuard::validate(std::vector<std::uint8_t>& out) {
  const std::unique_lock lock(mutex_);
  ovt_Buffer buffer{nullptr, 0};
  const ovt_status st = container_ != nullptr ? ovt_container_validate(container_, &buffer) : OVT_E_INVALID_ARG;
  if (st == OVT_OK) {
    out.assign(buffer.data, std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  }
  ovt_buffer_free(&buffer);
  return st;
}

ovt_status ContainerGuard::expand_all() {
  const std::unique_lock lock(mutex_);
  return container_ != nullptr ? ovt_container_expand_all(container_, nullptr) : OVT_E_INVALID_ARG;
}

void ContainerGuard::invalidate() {
  const std::scoped_lock lock(mutex_, file_mutex_);
  container_ = nullptr;
  file_ = nullptr;
}

// ---- ContainerTreeSnapshot ---------------------------------------------------------------------------------------

std::shared_ptr<const ContainerTreeSnapshot> verified_tree(std::vector<std::uint8_t> bytes) {
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  if (bytes.empty() || !verifier.VerifyBuffer<fb::ContainerTree>(nullptr)) {
    return nullptr;
  }
  auto out = std::make_shared<ContainerTreeSnapshot>();
  out->bytes = std::move(bytes);  // the heap buffer moves with the vector: the root pointer stays valid
  out->tree = flatbuffers::GetRoot<fb::ContainerTree>(out->bytes.data());
  return out;
}

// ---- box helpers -------------------------------------------------------------------------------------------------

QString box_display_name(const fb::BoxNode& box) {
  QString fourcc = str(box.fourcc());
  if (fourcc == QStringLiteral("uuid") && box.uuid() != nullptr && box.uuid()->size() >= 4) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): FlatBuffers bytes as chars
    const QByteArray head(reinterpret_cast<const char*>(box.uuid()->data()), 4);
    return QStringLiteral("uuid:%1").arg(QString::fromLatin1(head.toHex()));
  }
  return fourcc;
}

bool box_unexpanded(const fb::BoxNode& box) {
  return box.diagnostics() != nullptr && std::ranges::any_of(*box.diagnostics(), is_unexpanded_diag);
}

QString box_summary(const fb::BoxNode& box) {
  const QString fourcc = str(box.fourcc());
  QString key;
  if (fourcc == QStringLiteral("mdat") || fourcc == QStringLiteral("idat")) {
    key = QObject::tr("(not parsed)");
  } else if (box_unexpanded(box)) {
    key = QObject::tr("(not expanded)");
  } else if (fourcc == QStringLiteral("ftyp") || fourcc == QStringLiteral("styp")) {
    key = field_text(box, "major_brand");
  } else if (fourcc == QStringLiteral("tkhd")) {
    const QString w = field_text(box, "width");
    const QString h = field_text(box, "height");
    key = w.isEmpty() ? QString() : QStringLiteral("%1×%2").arg(w, h);
  } else if (fourcc == QStringLiteral("hdlr")) {
    key = field_text(box, "handler_type");
  } else if (fourcc == QStringLiteral("mvhd") || fourcc == QStringLiteral("mdhd")) {
    key = QStringLiteral("timescale %1").arg(field_text(box, "timescale"));
  } else if (fourcc == QStringLiteral("stsz") || fourcc == QStringLiteral("stz2")) {
    key = QStringLiteral("sample_count %1").arg(field_text(box, "sample_count"));
  } else if (fourcc == QStringLiteral("stsd") && box.children() != nullptr && !box.children()->empty()) {
    key = str(box.children()->Get(0)->fourcc());
  } else if (field_named(box, "entry_count") != nullptr) {
    key = QStringLiteral("entry_count %1").arg(field_text(box, "entry_count"));
  } else if (fourcc == QStringLiteral("mfhd")) {
    key = QStringLiteral("sequence_number %1").arg(field_text(box, "sequence_number"));
  }
  QString description = str(box.description());
  if (key.isEmpty()) {
    return description;
  }
  return description.isEmpty() ? key : QStringLiteral("%1 · %2").arg(key, description);
}

// ---- ContainerTreeModel -------------------------------------------------------------------------------------------

ContainerTreeModel::ContainerTreeModel(QObject* parent)
    : QAbstractItemModel(parent),
      fields_(new FieldTableModel(this)),
      tracks_(new TrackTableModel(this)),
      fragments_(new FragmentModel(this)),
      samples_(new SampleTableModel(this)),
      edit_list_(new EditListModel(this)),
      encryption_(new EncryptionModel(this)),
      hdr_(new HdrMetadataModel()) {
  hdr_->setParent(this);
}

ContainerTreeModel::~ContainerTreeModel() = default;

QObject* ContainerTreeModel::sessions() const {
  return sessions_.data();
}

void ContainerTreeModel::set_sessions(QObject* sessions) {
  auto* s = qobject_cast<StreamSessions*>(sessions);
  if (sessions_ == s) {
    return;
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  sessions_ = s;
  if (s != nullptr) {
    connect(s, &StreamSessions::activeChanged, this, &ContainerTreeModel::on_active_changed);
  }
  Q_EMIT sessionsChanged();
  on_active_changed();
}

void ContainerTreeModel::on_active_changed() {
  StreamSession* session = sessions_ != nullptr ? sessions_->activeSession() : nullptr;
  std::shared_ptr<ContainerSource> source = session != nullptr ? session->containerSource() : nullptr;
  if (source == source_) {
    return;
  }
  session_ = session;
  setSource(std::move(source), session != nullptr ? session->owner() : QString());
}

void ContainerTreeModel::set_selection(SelectionModel* selection) {
  if (selection_ == selection) {
    return;
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  selection_ = selection;
  fields_->set_selection(selection);
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, &ContainerTreeModel::on_selection_changed);
  }
  Q_EMIT selectionChanged();
}

void ContainerTreeModel::set_jobs(JobsModel* jobs) {
  if (jobs_ == jobs) {
    return;
  }
  if (jobs_ != nullptr) {
    disconnect(jobs_, nullptr, this, nullptr);
  }
  jobs_ = jobs;
  pending_jobs_.clear();
  if (jobs_ != nullptr) {
    connect(jobs_, &JobsModel::jobFinished, this, [this](quint64 id, int /*status*/) {
      if (const auto it = pending_jobs_.find(id); it != pending_jobs_.end()) {
        const std::function<void()> done = std::move(it.value());
        pending_jobs_.erase(it);
        done();
      }
    });
  }
  Q_EMIT jobsChanged();
}

void ContainerTreeModel::set_state(const QString& state, const QString& error) {
  if (state_ == state && error_ == error) {
    return;
  }
  state_ = state;
  error_ = error;
  Q_EMIT stateChanged();
}

void ContainerTreeModel::setSource(std::shared_ptr<ContainerSource> source, const QString& owner) {
  ++generation_;
  pending_jobs_.clear();
  beginResetModel();
  nodes_.clear();
  roots_.clear();
  snapshot_.reset();
  tracks_->setTree(nullptr);
  fragments_->setTimeline(-1, {});
  samples_->setTable(-1, {});
  edit_list_->setList(-1, {});
  totals_requested_ = false;
  encryption_->setInfo(-1, {});
  if (busy_ != 0) {  // the jobs of the old source no longer report
    busy_ = 0;
    Q_EMIT busyChanged();
  }
  hdr_->clear();
  hdr_track_ = -1;
  hdr_loading_ = false;
  Q_EMIT hdrLoaded();
  current_ = -1;
  source_ = std::move(source);
  owner_ = owner;
  endResetModel();
  Q_EMIT currentChanged();
  if (!source_) {
    set_state(QStringLiteral("none"));
    return;
  }
  set_state(QStringLiteral("loading"));
  load_tree();
}

void ContainerTreeModel::run(const QString& name, std::function<void()> body, std::function<void()> done) {
  const quint64 generation = generation_;
  auto checked = [this, generation, done = std::move(done)] {
    if (generation == generation_) {
      done();
    }
  };
  if (jobs_ == nullptr) {
    body();
    checked();
    return;
  }
  const quint64 id = jobs_->enqueue(
      name,
      [body = std::move(body)](JobContext& ctx) {
        if (ctx.cancelled()) {
          return OVT_E_CANCELLED;
        }
        body();
        return OVT_OK;
      },
      owner_);
  pending_jobs_.insert(id, std::move(checked));
}

void ContainerTreeModel::load_tree() {
  auto bytes = std::make_shared<std::vector<std::uint8_t>>();
  run(
      tr("Container tree"), [source = source_, bytes] { *bytes = source->tree(); },
      [this, bytes] { apply_tree(verified_tree(std::move(*bytes)), -1); });
}

bool ContainerTreeModel::requestExpand(const QModelIndex& index) {
  const int node = node_of(index);
  if (node < 0 || !source_) {
    return false;
  }
  Node& n = nodes_[static_cast<std::size_t>(node)];
  const QString fourcc = str(n.box->fourcc());
  if (!box_unexpanded(*n.box) || fourcc == QStringLiteral("mdat") || fourcc == QStringLiteral("idat")) {
    return false;
  }
  if (n.pending) {
    return true;
  }
  n.pending = true;
  const QModelIndex first = index_of_node(node, 0);
  Q_EMIT dataChanged(first, index_of_node(node, ColumnCount - 1), {PendingRole});
  const std::uint64_t offset = n.box->file_span() != nullptr ? n.box->file_span()->offset() : 0;
  struct Result {
    ovt_status status = OVT_E_INTERNAL;
    std::vector<std::uint8_t> bytes;
  };
  auto result = std::make_shared<Result>();
  run(
      tr("Expand box"),
      [source = source_, offset, result] {
        result->status = source->expand(offset);
        result->bytes = source->tree();
      },
      [this, path = n.path, result] {
        // By path, not node id: a rebuild after another expand renumbers the nodes.
        const int box = find_path(path);
        if (box >= 0) {
          nodes_[static_cast<std::size_t>(box)].pending = false;
        }
        if (result->status != OVT_OK) {
          error_ = tr("Expanding the box failed: %1").arg(QString::fromUtf8(ovt_status_string(result->status)));
          Q_EMIT stateChanged();
        }
        apply_tree(verified_tree(std::move(result->bytes)), box);
      });
  return true;
}

void ContainerTreeModel::apply_tree(std::shared_ptr<const ContainerTreeSnapshot> snapshot, int expanded_node) {
  if (!snapshot) {
    set_state(QStringLiteral("error"), tr("The container tree could not be read."));
    return;
  }
  const QString current_path = current_ >= 0 ? nodes_[static_cast<std::size_t>(current_)].path : QString();
  const auto* roots = snapshot->tree->root();
  snapshot_ = std::move(snapshot);
  tracks_->setTree(snapshot_);
  const bool synced = !nodes_.empty() && sync_children(-1, roots);
  if (!synced) {
    // First load, or the tree changed shape beyond the expanded box: rebuild (the view collapses).
    beginResetModel();
    nodes_.clear();
    roots_.clear();
    build_children(-1, roots, 0);
    endResetModel();
    expanded_node = -1;
  }
  if (!nodes_.empty()) {
    Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, ColumnCount - 1));
  }
  if (expanded_node >= 0) {
    const QModelIndex first = index_of_node(expanded_node, 0);
    Q_EMIT dataChanged(first, index_of_node(expanded_node, ColumnCount - 1));
  }
  set_current(current_path.isEmpty() ? -1 : find_path(current_path));
  if (roots == nullptr || roots->empty()) {
    // Only a format without boxes is "no container"; a damaged MP4 must never say so (#1268 review).
    const QString fmt = format();
    if (fmt == QStringLiteral("annexb") || fmt == QStringLiteral("obu")) {
      set_state(QStringLiteral("elementary"), error_);
    } else {
      set_state(QStringLiteral("error"), tr("No boxes could be read from this file."));
    }
  } else {
    set_state(QStringLiteral("ready"), error_);
    load_track_totals();
  }
  if (expanded_node >= 0) {
    Q_EMIT expanded(index_of_node(expanded_node, 0));
  }
}

// NOLINTNEXTLINE(misc-no-recursion): box depth is bounded by the core (kMaxBoxDepth)
void ContainerTreeModel::build_children(int parent, const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* boxes,
                                        std::size_t first) {
  if (boxes == nullptr) {
    return;
  }
  for (std::size_t i = first; i < boxes->size(); ++i) {
    const fb::BoxNode* b = boxes->Get(static_cast<flatbuffers::uoffset_t>(i));
    const int id = static_cast<int>(nodes_.size());
    Node n;
    n.box = b;
    n.parent = parent;
    n.row = static_cast<int>(children_of(parent).size());
    nodes_.push_back(std::move(n));
    (parent < 0 ? roots_ : nodes_[static_cast<std::size_t>(parent)].children).push_back(id);
    build_children(id, b->children(), 0);
  }
  name_children(parent);
}

// NOLINTNEXTLINE(misc-no-recursion): box depth is bounded by the core (kMaxBoxDepth)
void ContainerTreeModel::name_children(int parent) {
  const std::vector<int>& kids = children_of(parent);
  QHash<QString, int> totals;
  for (const int id : kids) {
    totals[box_display_name(*nodes_[static_cast<std::size_t>(id)].box)] += 1;
  }
  QHash<QString, int> seen;
  const QString prefix = parent >= 0 ? nodes_[static_cast<std::size_t>(parent)].path + QLatin1Char('/') : QString();
  for (const int id : kids) {
    Node& n = nodes_[static_cast<std::size_t>(id)];
    const QString name = box_display_name(*n.box);
    const int k = seen[name]++;
    const QString path = prefix + (totals.value(name) > 1 ? QStringLiteral("%1[%2]").arg(name).arg(k) : name);
    if (path != n.path) {
      n.path = path;
      name_children(id);  // the children's paths start with this one
    }
  }
}

// NOLINTNEXTLINE(misc-no-recursion): box depth is bounded by the core (kMaxBoxDepth)
bool ContainerTreeModel::sync_children(int parent, const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* boxes) {
  const std::size_t now = boxes == nullptr ? 0 : boxes->size();
  const std::vector<int> kids = children_of(parent);  // a copy: build_children may grow nodes_
  // An expand adds children after the ones the header walk kept (a moof keeps its mfhd); anything else is a new shape.
  if (kids.size() > now) {
    return false;
  }
  for (std::size_t i = 0; i < kids.size(); ++i) {
    const fb::BoxNode* b = boxes->Get(static_cast<flatbuffers::uoffset_t>(i));
    Node& n = nodes_[static_cast<std::size_t>(kids[i])];
    const auto offset_of = [](const fb::BoxNode* x) {
      return x->file_span() != nullptr ? x->file_span()->offset() : 0;
    };
    if (box_display_name(*b) != box_display_name(*n.box) || offset_of(b) != offset_of(n.box)) {
      return false;
    }
    n.box = b;
    if (!sync_children(kids[i], b->children())) {
      return false;
    }
  }
  if (now > kids.size()) {
    beginInsertRows(index_of_node(parent, 0), static_cast<int>(kids.size()), static_cast<int>(now) - 1);
    build_children(parent, boxes, kids.size());
    endInsertRows();
  }
  return true;
}

void ContainerTreeModel::set_current(int node) {
  current_ = node;
  if (node >= 0) {
    const Node& n = nodes_[static_cast<std::size_t>(node)];
    fields_->setBox(snapshot_, n.box, n.path);
  } else {
    fields_->setBox(nullptr, nullptr, QString());
  }
  publish_boxes();
  Q_EMIT currentChanged();
}

void ContainerTreeModel::publish_boxes() {
  if (session_ == nullptr) {
    return;
  }
  // Hex bands must not overlap: a box with loaded children gives only its header, a leaf box all of itself.
  auto bands = std::make_shared<std::vector<HexBand>>();
  std::vector<int> pending(roots_.rbegin(), roots_.rend());  // depth first, in file order
  while (!pending.empty()) {
    const int id = pending.back();
    pending.pop_back();
    const Node& n = nodes_[static_cast<std::size_t>(id)];
    if (const fb::ByteSpan* span = n.box->file_span(); span != nullptr) {
      const std::uint64_t header = std::min<std::uint64_t>(n.box->header_length(), span->length());
      const std::uint64_t rest = n.children.empty() ? span->length() - header : 0;
      bands->push_back(HexBand{span->offset(), header, rest, HexBand::Kind::Box, id});
    }
    pending.insert(pending.end(), n.children.rbegin(), n.children.rend());
  }
  session_->setBoxes(std::move(bands), ByteSpan{current_offset(), current_size()});
}

int ContainerTreeModel::node_of(const QModelIndex& index) const {
  if (!index.isValid() || index.model() != this) {
    return -1;
  }
  const auto id = static_cast<int>(index.internalId());
  return id >= 0 && id < static_cast<int>(nodes_.size()) ? id : -1;
}

QModelIndex ContainerTreeModel::index_of_node(int node, int column) const {
  if (node < 0) {
    return {};
  }
  return createIndex(nodes_[static_cast<std::size_t>(node)].row, column, static_cast<quintptr>(node));
}

const std::vector<int>& ContainerTreeModel::children_of(int node) const {
  return node < 0 ? roots_ : nodes_[static_cast<std::size_t>(node)].children;
}

int ContainerTreeModel::find_path(const QString& path) const {
  const QString wanted = normalized_path(path);
  for (std::size_t i = 0; i < nodes_.size(); ++i) {
    if (normalized_path(nodes_[i].path) == wanted) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

int ContainerTreeModel::deepest_containing(std::uint64_t offset, std::uint64_t length) const {
  int found = -1;
  const std::vector<int>* level = &roots_;
  bool descended = true;
  while (descended) {
    descended = false;
    for (const int id : *level) {
      const fb::ByteSpan* span = nodes_[static_cast<std::size_t>(id)].box->file_span();
      if (span != nullptr && offset >= span->offset() && offset + length <= span->offset() + span->length()) {
        found = id;
        level = &nodes_[static_cast<std::size_t>(id)].children;
        descended = true;
        break;
      }
    }
  }
  return found;
}

QModelIndex ContainerTreeModel::index(int row, int column, const QModelIndex& parent) const {
  if (parent.isValid() && parent.column() != 0) {
    return {};
  }
  const int p = parent.isValid() ? node_of(parent) : -1;
  if (parent.isValid() && p < 0) {
    return {};
  }
  const std::vector<int>& kids = children_of(p);
  if (row < 0 || column < 0 || column >= ColumnCount || row >= static_cast<int>(kids.size())) {
    return {};
  }
  return createIndex(row, column, static_cast<quintptr>(kids[static_cast<std::size_t>(row)]));
}

QModelIndex ContainerTreeModel::parent(const QModelIndex& child) const {
  const int node = node_of(child);
  if (node < 0) {
    return {};
  }
  return index_of_node(nodes_[static_cast<std::size_t>(node)].parent, 0);
}

int ContainerTreeModel::rowCount(const QModelIndex& parent) const {
  if (parent.isValid() && (parent.column() != 0 || node_of(parent) < 0)) {
    return 0;
  }
  return static_cast<int>(children_of(parent.isValid() ? node_of(parent) : -1).size());
}

int ContainerTreeModel::columnCount(const QModelIndex& /*parent*/) const {
  return ColumnCount;
}

bool ContainerTreeModel::hasChildren(const QModelIndex& parent) const {
  if (!parent.isValid()) {
    return !roots_.empty();
  }
  const int node = node_of(parent);
  if (node < 0 || parent.column() != 0) {
    return false;
  }
  const Node& n = nodes_[static_cast<std::size_t>(node)];
  const QString fourcc = str(n.box->fourcc());
  return !n.children.empty() ||
         (box_unexpanded(*n.box) && fourcc != QStringLiteral("mdat") && fourcc != QStringLiteral("idat"));
}

QVariant ContainerTreeModel::data(const QModelIndex& index, int role) const {
  const int node = node_of(index);
  if (node < 0) {
    return {};
  }
  const Node& n = nodes_[static_cast<std::size_t>(node)];
  const fb::BoxNode& b = *n.box;
  const fb::ByteSpan* span = b.file_span();
  switch (role) {
    case Qt::DisplayRole:
      switch (index.column()) {
        case ColName:
          return box_display_name(b);
        case ColOffset:
          return span != nullptr ? grouped(span->offset()) : QString();
        case ColSize:
          return span != nullptr ? grouped(span->length()) : QString();
        case ColVersionFlags:
          return b.version() < 0 ? QString()
                                 : QStringLiteral("v%1 · 0x%2")
                                       .arg(b.version())
                                       .arg(static_cast<unsigned>(std::max(b.flags(), 0)), 6, 16, QLatin1Char('0'));
        case ColSummary:
          return box_summary(b);
        case ColDiagnostics: {
          const int count = diagnostics_of(b).count;
          return count > 0 ? QStringLiteral("⚠ %1").arg(count) : QString();
        }
        default:
          return {};
      }
    case Qt::ToolTipRole: {
      const QString text = diagnostics_of(b).text;
      return text.isEmpty() ? str(b.spec_ref()) : text;
    }
    case PathRole:
      return n.path;
    case OffsetRole:
      return static_cast<qulonglong>(span != nullptr ? span->offset() : 0U);
    case SizeRole:
      return static_cast<qulonglong>(span != nullptr ? span->length() : 0U);
    case UnexpandedRole:
      return box_unexpanded(b);
    case PendingRole:
      return n.pending;
    case SeverityRole:
      return diagnostics_of(b).worst;
    case DiagnosticTextRole:
      return diagnostics_of(b).text;
    case SpecRefRole:
      return str(b.spec_ref());
    default:
      return {};
  }
}

QVariant ContainerTreeModel::headerData(int section, Qt::Orientation orientation, int role) const {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
    return {};
  }
  switch (section) {
    case ColName:
      return tr("Box");
    case ColOffset:
      return tr("Offset");
    case ColSize:
      return tr("Size");
    case ColVersionFlags:
      return tr("Version / flags");
    case ColSummary:
      return tr("Description");
    case ColDiagnostics:
      return QStringLiteral("⚠");
    default:
      return {};
  }
}

QHash<int, QByteArray> ContainerTreeModel::roleNames() const {
  auto roles = QAbstractItemModel::roleNames();
  roles.insert(Qt::ToolTipRole, "toolTip");
  roles.insert(PathRole, "path");
  roles.insert(OffsetRole, "boxOffset");
  roles.insert(SizeRole, "boxSize");
  roles.insert(UnexpandedRole, "unexpanded");
  roles.insert(PendingRole, "pending");
  roles.insert(SeverityRole, "severity");
  roles.insert(DiagnosticTextRole, "diagnosticText");
  roles.insert(SpecRefRole, "specRef");
  return roles;
}

void ContainerTreeModel::select(const QModelIndex& index, const QString& origin) {
  const int node = node_of(index);
  if (node < 0) {
    return;
  }
  set_current(node);
  showBoxInHex(origin);
}

bool ContainerTreeModel::selectByPath(const QString& path, const QString& origin) {
  const int node = find_path(path);
  if (node < 0) {
    return false;
  }
  select(index_of_node(node, 0), origin);
  return true;
}

QModelIndex ContainerTreeModel::indexOfPath(const QString& path) const {
  return index_of_node(find_path(path), 0);
}

void ContainerTreeModel::showBoxInHex(const QString& origin) {
  if (selection_ != nullptr && current_size() > 0) {
    selection_->setBytes(ByteSpan{current_offset(), current_size()}, origin);
  }
}

void ContainerTreeModel::showPayloadInHex(const QString& origin) {
  if (selection_ != nullptr && payload_size() > 0) {
    selection_->setBytes(ByteSpan{payload_offset(), payload_size()}, origin);
  }
}

void ContainerTreeModel::loadFragments(int track_index) {
  if (!source_ || track_index < 0) {
    fragments_->setTimeline(-1, {});
    return;
  }
  fragments_->setLoading(track_index);
  auto bytes = std::make_shared<std::vector<std::uint8_t>>();
  run(
      tr("Fragments"), [source = source_, track_index, bytes] { *bytes = source->fragments(track_index); },
      [this, track_index, bytes] {
        // Pool jobs can finish out of order: a result for a track the user has since left is dropped.
        if (fragments_->loading() && fragments_->track() == track_index) {
          fragments_->setTimeline(track_index, std::move(*bytes));
        }
      });
}

void ContainerTreeModel::loadSamples(int track_index) {
  if (!source_ || track_index < 0) {
    samples_->setTable(-1, {});
    return;
  }
  samples_->setLoading(track_index);
  auto bytes = std::make_shared<std::vector<std::uint8_t>>();
  run(
      tr("Samples"), [source = source_, track_index, bytes] { *bytes = source->samples(track_index); },
      [this, track_index, bytes] {
        if (samples_->loading() && samples_->track() == track_index) {  // a later track was asked for since
          samples_->setTable(track_index, std::move(*bytes));
        }
      });
}

void ContainerTreeModel::selectSample(int track_index, int sample_index, const QString& origin) {
  if (selection_ == nullptr || samples_->track() != track_index) {
    return;
  }
  const QModelIndex row = samples_->index(sample_index, 0);
  if (!row.isValid()) {
    return;
  }
  if (track_index == selection_->track_index()) {
    selection_->setSample(sample_index, origin);
    if (selection_->byte_range().length > 0) {
      return;
    }
  }
  // Another track, or no stream index to derive the span from: the sample's bytes as the table gives them.
  selection_->setBytes(ByteSpan{samples_->data(row, SampleTableModel::OffsetRole).toULongLong(),
                                samples_->data(row, SampleTableModel::SizeRole).toULongLong()},
                       origin);
}

void ContainerTreeModel::loadEditList(int track_index) {
  if (!source_ || track_index < 0) {
    edit_list_->setList(-1, {});
    return;
  }
  // Whether the track has an elst at all: without one the core gives the implicit edit (§8.4.2 step 1).
  bool present = true;
  if (snapshot_ && snapshot_->tree->tracks() != nullptr) {
    for (const fb::TrackInfo* t : *snapshot_->tree->tracks()) {
      if (t->index() == static_cast<std::uint32_t>(track_index)) {
        present = t->edit_list_present();
      }
    }
  }
  edit_list_->setLoading(track_index);
  struct Result {
    std::vector<std::uint8_t> bytes;
    std::vector<SegmentSkips> skips;
  };
  auto result = std::make_shared<Result>();
  run(
      tr("Edit list"),
      [source = source_, track_index, result] {
        result->bytes = source->edit_list(track_index);
        if (!result->bytes.empty()) {
          result->skips = edit_list_skips(result->bytes, source->samples(track_index));
        }
      },
      [this, track_index, result, present] {
        if (edit_list_->loading() && edit_list_->track() == track_index) {  // a later track was asked for since
          edit_list_->setList(track_index, std::move(result->bytes), std::move(result->skips), present);
        }
      });
}

void ContainerTreeModel::selectEditSegment(int track_index, qlonglong first_sample, const QString& origin) {
  if (selection_ == nullptr || first_sample < 0 || first_sample > std::numeric_limits<int>::max()) {
    return;
  }
  if (samples_->track() == track_index) {
    selectSample(track_index, static_cast<int>(first_sample), origin);
  } else if (track_index == selection_->track_index()) {
    selection_->setSample(static_cast<int>(first_sample), origin);
  }
}

// #1466: a fragmented track's Samples, Duration and Bitrate count every fragment, so the Tracks tab sums the track's
// whole SampleTable (the moov samples, then every trun) once per source; until then the cells say they are partial.
void ContainerTreeModel::load_track_totals() {
  if (totals_requested_ || !snapshot_ || snapshot_->tree->tracks() == nullptr) {
    return;
  }
  totals_requested_ = true;
  for (const fb::TrackInfo* t : *snapshot_->tree->tracks()) {
    if (t == nullptr || !t->is_fragmented()) {
      continue;
    }
    const auto track_index = static_cast<int>(t->index());
    struct Result {
      bool ok = false;
      SampleTotals totals;
    };
    auto result = std::make_shared<Result>();
    run(
        tr("Track totals"),
        [source = source_, track_index, result] {
          result->ok = sum_samples(source->samples(track_index), result->totals);
        },
        [this, track_index, result] {
          if (result->ok) {
            tracks_->setTotals(track_index, result->totals);
          }
        });
  }
}

void ContainerTreeModel::loadEncryption(int track_index) {
  if (!source_ || track_index < 0) {
    encryption_->setInfo(-1, {});
    return;
  }
  encryption_->setLoading(track_index);
  auto bytes = std::make_shared<std::vector<std::uint8_t>>();
  run(
      tr("Encryption"), [source = source_, track_index, bytes] { *bytes = source->encryption(track_index); },
      [this, track_index, bytes] {
        if (encryption_->loading() && encryption_->track() == track_index) {  // a later track was asked for since
          encryption_->setInfo(track_index, *bytes);
        }
      });
}

void ContainerTreeModel::loadHdr(int track_index) {
  hdr_->clear();
  hdr_track_ = track_index;
  hdr_loading_ = source_ != nullptr && track_index >= 0;
  Q_EMIT hdrLoaded();
  if (!hdr_loading_) {
    return;
  }
  auto bytes = std::make_shared<std::vector<std::uint8_t>>();
  run(
      tr("HDR metadata"), [source = source_, track_index, bytes] { *bytes = source->hdr(track_index); },
      [this, track_index, bytes] {
        if (!hdr_loading_ || hdr_track_ != track_index) {
          return;
        }
        if (!bytes->empty()) {
          hdr_->setHdrMetadata(
              QByteArray(reinterpret_cast<const char*>(bytes->data()), static_cast<qsizetype>(bytes->size())));
        }
        hdr_loading_ = false;
        Q_EMIT hdrLoaded();
      });
}

namespace {

// The '/'-joined path of the first field under `fields` whose name contains `text`; empty when none does.
QString matching_field(const flatbuffers::Vector<flatbuffers::Offset<fb::Field>>* fields, const QString& text) {
  struct Item {
    const fb::Field* field;
    QString path;
  };
  std::vector<Item> stack;
  // Pushes `list` so that its first field is popped first (depth-first, in field order).
  auto push = [&stack](const flatbuffers::Vector<flatbuffers::Offset<fb::Field>>* list, const QString& parent) {
    if (list == nullptr) {
      return;
    }
    const std::size_t at = stack.size();
    for (const fb::Field* f : *list) {
      stack.push_back({f, parent});
    }
    std::reverse(stack.begin() + static_cast<std::ptrdiff_t>(at), stack.end());
  };
  push(fields, QString());
  while (!stack.empty()) {
    const Item item = stack.back();
    stack.pop_back();
    if (item.field == nullptr || item.field->name() == nullptr) {
      continue;
    }
    const QString name = QString::fromUtf8(item.field->name()->c_str());
    const QString path = item.path.isEmpty() ? name : item.path + QLatin1Char('/') + name;
    if (name.contains(text, Qt::CaseInsensitive)) {
      return path;
    }
    push(item.field->children(), path);
  }
  return {};
}

}  // namespace

bool ContainerTreeModel::findNext(const QString& text, const QString& origin) {
  const QString wanted = text.trimmed();
  if (wanted.isEmpty()) {
    return false;
  }
  // The loaded boxes in tree order (nodes_ holds expanded children after their parents' later siblings).
  std::vector<int> order;
  std::vector<int> stack(roots_.rbegin(), roots_.rend());
  while (!stack.empty()) {
    const int id = stack.back();
    stack.pop_back();
    order.push_back(id);
    const std::vector<int>& kids = nodes_[static_cast<std::size_t>(id)].children;
    stack.insert(stack.end(), kids.rbegin(), kids.rend());
  }
  const auto at = std::find(order.begin(), order.end(), current_);
  const std::size_t start = at == order.end() ? 0 : static_cast<std::size_t>(std::distance(order.begin(), at)) + 1;
  for (std::size_t k = 0; k < order.size(); ++k) {
    const int id = order[(start + k) % order.size()];
    const fb::BoxNode& box = *nodes_[static_cast<std::size_t>(id)].box;
    const bool fourcc = box_display_name(box).contains(wanted, Qt::CaseInsensitive);
    const QString field = fourcc ? QString() : matching_field(box.fields(), wanted);
    if (!fourcc && field.isEmpty()) {
      continue;
    }
    select(index_of_node(id, 0), origin);
    if (!field.isEmpty()) {
      fields_->selectByName(field, origin);
    }
    return true;
  }
  return false;
}

void ContainerTreeModel::set_diagnostics(DiagnosticsModel* diagnostics) {
  if (diagnostics_ == diagnostics) {
    return;
  }
  diagnostics_ = diagnostics;
  Q_EMIT diagnosticsChanged();
}

namespace {

QString field_value(const fb::Field& f) {
  switch (f.kind()) {
    case fb::SyntaxValueKind::Int:
      return QString::number(f.ivalue());
    case fb::SyntaxValueKind::Bytes:
      return f.bytes() != nullptr ? QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(f.bytes()->data()),
                                                                   static_cast<qsizetype>(f.bytes()->size()))
                                                            .toHex())
                                  : QString();
    case fb::SyntaxValueKind::String:
      return f.svalue() != nullptr ? QString::fromUtf8(f.svalue()->c_str()) : QString();
    default:
      return QString::number(f.uvalue());
  }
}

// NOLINTNEXTLINE(misc-no-recursion): bounded by the field depth (16)
QJsonArray fields_json(const flatbuffers::Vector<flatbuffers::Offset<fb::Field>>* fields, int depth) {
  QJsonArray out;
  if (fields == nullptr || depth > 16) {
    return out;
  }
  for (const fb::Field* f : *fields) {
    if (f == nullptr) {
      continue;
    }
    QJsonObject o{{QStringLiteral("name"), f->name() != nullptr ? QString::fromUtf8(f->name()->c_str()) : QString()},
                  {QStringLiteral("value"), field_value(*f)}};
    if (f->kind() != fb::SyntaxValueKind::String && f->svalue() != nullptr && !f->svalue()->empty()) {
      o.insert(QStringLiteral("text"), QString::fromUtf8(f->svalue()->c_str()));
    }
    if (f->span() != nullptr) {
      o.insert(QStringLiteral("bits"),
               QStringLiteral("%1:%2").arg(f->span()->bit_offset()).arg(f->span()->bit_length()));
    }
    if (f->children() != nullptr && !f->children()->empty()) {
      o.insert(QStringLiteral("children"), fields_json(f->children(), depth + 1));
    }
    out.append(o);
  }
  return out;
}

DiagSeverity severity_of(fb::Severity s) {
  switch (s) {
    case fb::Severity::Warning:
      return DiagSeverity::Warning;
    case fb::Severity::Error:
      return DiagSeverity::Error;
    case fb::Severity::Fatal:
      return DiagSeverity::Fatal;
    default:
      return DiagSeverity::Info;
  }
}

DiagnosticEntry entry_of(const fb::Diagnostic& d, const QString& box_path) {
  DiagnosticEntry e;
  e.severity = severity_of(d.severity());
  e.code = d.code() != nullptr ? QString::fromUtf8(d.code()->c_str()) : QString();
  e.message = d.message() != nullptr ? QString::fromUtf8(d.message()->c_str()) : QString();
  e.spec_ref = d.spec_ref() != nullptr ? QString::fromUtf8(d.spec_ref()->c_str()) : QString();
  if (!box_path.isEmpty()) {
    e.location.kind = DiagnosticLocation::Kind::Box;
    e.location.box_path = box_path;
  }
  return e;
}

// Every diagnostic on the boxes of `tree`, depth-first, with the box path of §11.3.7 (fourccs, "[k]" for k > 0 among
// siblings that share the fourcc).
std::vector<DiagnosticEntry> tree_findings(const fb::ContainerTree& tree) {
  std::vector<DiagnosticEntry> out;
  struct Item {
    const fb::BoxNode* box;
    QString path;
  };
  std::vector<Item> stack;
  auto push = [&stack](const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* boxes, const QString& parent) {
    if (boxes == nullptr) {
      return;
    }
    QHash<QString, int> seen;
    const std::size_t at = stack.size();
    for (const fb::BoxNode* b : *boxes) {
      if (b == nullptr) {
        continue;
      }
      const QString name = box_display_name(*b);
      const int k = seen[name]++;
      const QString segment = k == 0 ? name : QStringLiteral("%1[%2]").arg(name).arg(k);
      stack.push_back({b, parent.isEmpty() ? segment : parent + QLatin1Char('/') + segment});
    }
    std::reverse(stack.begin() + static_cast<std::ptrdiff_t>(at), stack.end());
  };
  push(tree.root(), QString());
  while (!stack.empty()) {
    const Item item = stack.back();
    stack.pop_back();
    if (item.box->diagnostics() != nullptr) {
      for (const fb::Diagnostic* d : *item.box->diagnostics()) {
        if (d != nullptr && (d->code() == nullptr || d->code()->string_view() != "CNT-0007")) {  // "not expanded"
          out.push_back(entry_of(*d, item.path));
        }
      }
    }
    push(item.box->children(), item.path);
  }
  return out;
}

// The entries of an ovt_container_validate DiagnosticList (none when it does not verify).
void add_list_findings(const std::vector<std::uint8_t>& list, std::vector<DiagnosticEntry>& out) {
  flatbuffers::Verifier verifier(list.data(), list.size());
  if (list.empty() || !verifier.VerifyBuffer<fb::DiagnosticList>(nullptr)) {
    return;
  }
  const auto* l = flatbuffers::GetRoot<fb::DiagnosticList>(list.data());
  if (l->diagnostics() == nullptr) {
    return;
  }
  for (const fb::Diagnostic* d : *l->diagnostics()) {
    if (d != nullptr) {
      out.push_back(entry_of(*d, QString()));
    }
  }
}

}  // namespace

QString ContainerTreeModel::boxJson(const QModelIndex& index) const {
  const int node = node_of(index);
  if (node < 0) {
    return {};
  }
  const Node& n = nodes_[static_cast<std::size_t>(node)];
  const fb::BoxNode& box = *n.box;
  QJsonObject o{{QStringLiteral("path"), n.path}, {QStringLiteral("fourcc"), box_display_name(box)}};
  if (box.file_span() != nullptr) {
    o.insert(QStringLiteral("offset"), static_cast<qint64>(box.file_span()->offset()));
    o.insert(QStringLiteral("size"), static_cast<qint64>(box.file_span()->length()));
  }
  o.insert(QStringLiteral("header_length"), box.header_length());
  o.insert(QStringLiteral("fields"), fields_json(box.fields(), 0));
  QJsonArray diags;
  if (box.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *box.diagnostics()) {
      if (d != nullptr) {
        const DiagnosticEntry e = entry_of(*d, QString());
        diags.append(QJsonObject{{QStringLiteral("code"), e.code}, {QStringLiteral("message"), e.message}});
      }
    }
  }
  o.insert(QStringLiteral("diagnostics"), diags);
  QJsonArray children;
  for (const int c : n.children) {
    children.append(nodes_[static_cast<std::size_t>(c)].path);
  }
  o.insert(QStringLiteral("children"), children);
  return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Indented));
}

void ContainerTreeModel::copyBoxJson(const QModelIndex& index) const {
  if (QClipboard* clipboard = QGuiApplication::clipboard(); clipboard != nullptr) {
    clipboard->setText(boxJson(index));
  }
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): a Q_INVOKABLE for the panel
bool ContainerTreeModel::fileExists(const QString& path) const {
  return !path.isEmpty() && QFileInfo::exists(path);
}

bool ContainerTreeModel::exportBoxBytes(const QModelIndex& index, const QString& path, bool replace) {
  const int node = node_of(index);
  const fb::ByteSpan* span = node >= 0 ? nodes_[static_cast<std::size_t>(node)].box->file_span() : nullptr;
  if (span == nullptr || !source_ || path.isEmpty() || busy_ > 0 || (!replace && fileExists(path))) {
    return false;
  }
  ++busy_;
  Q_EMIT busyChanged();
  auto error = std::make_shared<QString>();
  run(
      tr("Export box bytes"),
      [source = source_, offset = span->offset(), length = span->length(), path, error] {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) {
          *error = file.errorString();
          return;
        }
        std::vector<std::uint8_t> chunk(std::size_t{1} << 20U);
        for (std::uint64_t done = 0; done < length;) {
          const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), length - done));
          const std::size_t got = source->read(offset + done, chunk.data(), want);
          if (got != want || file.write(reinterpret_cast<const char*>(chunk.data()), static_cast<qint64>(got)) !=
                                 static_cast<qint64>(got)) {
            *error = got != want ? tr("the file ended before the box did") : file.errorString();
            file.cancelWriting();
            return;
          }
          done += got;
        }
        if (!file.commit()) {
          *error = file.errorString();
        }
      },
      [this, path, error] {
        --busy_;
        Q_EMIT busyChanged();
        Q_EMIT exportFinished(error->isEmpty(), path, *error);
      });
  return true;
}

bool ContainerTreeModel::validate() {
  if (!source_ || busy_ > 0) {
    return false;
  }
  ++busy_;
  Q_EMIT busyChanged();
  auto entries = std::make_shared<std::vector<DiagnosticEntry>>();
  run(
      tr("Validate container"),
      [source = source_, entries] {
        std::vector<std::uint8_t> list;
        if (source->validate(list) == OVT_OK) {
          add_list_findings(list, *entries);
        }
        // #1433 (rc126): ovt_container_validate returns OVT_E_UNSUPPORTED until WI-1.224g (#1485) lands, so the
        // findings the decoders put on the fully expanded tree are the checks, as `ovt probe --validate` reports them.
        static_cast<void>(source->expand_all());
        if (const auto snapshot = verified_tree(source->tree())) {
          std::vector<DiagnosticEntry> tree = tree_findings(*snapshot->tree);
          entries->insert(entries->end(), std::make_move_iterator(tree.begin()), std::make_move_iterator(tree.end()));
        }
      },
      [this, entries] {
        --busy_;
        Q_EMIT busyChanged();
        const int count = static_cast<int>(entries->size());
        if (diagnostics_ != nullptr) {
          diagnostics_->setSource((owner_.isEmpty() ? QStringLiteral("file") : owner_) + QStringLiteral("/container"),
                                  std::move(*entries));
        }
        Q_EMIT validated(count);
      });
  return true;
}

bool ContainerTreeModel::selectBoxAt(qulonglong offset, const QString& origin) {
  for (std::size_t i = 0; i < nodes_.size(); ++i) {
    const fb::ByteSpan* span = nodes_[i].box->file_span();
    if (span != nullptr && span->offset() == offset) {
      select(index_of_node(static_cast<int>(i), 0), origin);
      return true;
    }
  }
  return false;
}

void ContainerTreeModel::on_selection_changed(int mask) {
  const auto bits = static_cast<unsigned>(mask);
  if ((bits & (SelectionModel::ChangeBytes | SelectionModel::ChangeField)) == 0 || selection_ == nullptr ||
      selection_->isEcho(QStringLiteral("container"))) {
    return;
  }
  // §11.4.1: bytes → the containing box; a container field → its box. Only loaded boxes are searched.
  if (selection_->byte_length() > 0) {
    const int node = deepest_containing(static_cast<std::uint64_t>(selection_->byte_offset()),
                                        static_cast<std::uint64_t>(selection_->byte_length()));
    if (node != current_) {
      set_current(node);
    }
  }
}

QString ContainerTreeModel::format() const {
  return snapshot_ ? str(snapshot_->tree->format()) : QString();
}

QString ContainerTreeModel::current_path() const {
  return current_ >= 0 ? nodes_[static_cast<std::size_t>(current_)].path : QString();
}

qulonglong ContainerTreeModel::current_offset() const {
  return current_ >= 0 ? data(index_of_node(current_, 0), OffsetRole).toULongLong() : 0U;
}

qulonglong ContainerTreeModel::current_size() const {
  return current_ >= 0 ? data(index_of_node(current_, 0), SizeRole).toULongLong() : 0U;
}

qulonglong ContainerTreeModel::payload_offset() const {
  const fb::ByteSpan* s = current_ >= 0 ? nodes_[static_cast<std::size_t>(current_)].box->payload_span() : nullptr;
  return s != nullptr ? s->offset() : 0U;
}

qulonglong ContainerTreeModel::payload_size() const {
  const fb::ByteSpan* s = current_ >= 0 ? nodes_[static_cast<std::size_t>(current_)].box->payload_span() : nullptr;
  return s != nullptr ? s->length() : 0U;
}

}  // namespace ovt::app

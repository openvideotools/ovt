// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SelectionInfoModel and the block chain (chapter 11 §11.3.9; WI-2.482). See selection_info_model.h.

#include "models/selection_info_model.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>

#include "fb_reflection.h"

namespace ovt::app {

const QString SelectionInfoModel::kOrigin = QStringLiteral("selection_info");

namespace {

using fb::BlockKind;

constexpr std::uint32_t kMaxChain = 8;
constexpr std::uint32_t kMaxDepth = 16;  // nesting of same-kind blocks (quadtrees are at most 6 deep)

// The kinds that sit below a coding block and are siblings of each other (PU and TU are both children of the CU).
[[nodiscard]] bool is_leafish(BlockKind k) {
  return k == BlockKind::SubMB || k == BlockKind::PU || k == BlockKind::TU || k == BlockKind::TXB;
}

[[nodiscard]] int leaf_rank(BlockKind k) {
  switch (k) {
    case BlockKind::SubMB:
      return 0;
    case BlockKind::PU:
      return 1;
    case BlockKind::TU:
      return 2;
    case BlockKind::TXB:
      return 3;
    default:
      return 9;
  }
}

[[nodiscard]] bool contains(const fb::Block& b, QPoint p) {
  const auto* r = b.rect();
  return r != nullptr && p.x() >= r->x() && p.y() >= r->y() && p.x() < r->x() + r->w() && p.y() < r->y() + r->h();
}

[[nodiscard]] QString kind_name(BlockKind k) {
  return QString::fromUtf8(fb::EnumNameBlockKind(k));
}

[[nodiscard]] QString rect_text(const fb::Rect* r, bool with_origin) {
  if (r == nullptr) {
    return QStringLiteral("—");
  }
  QString text = QStringLiteral("%1×%2").arg(r->w()).arg(r->h());
  if (with_origin) {
    text += QStringLiteral(" @ %1,%2").arg(r->x()).arg(r->y());
  }
  return text;
}

[[nodiscard]] QVariantMap row(const QString& name, const QString& value, const QString& spec_ref = QString(),
                              const QString& doc = QString()) {
  QVariantMap m;
  m.insert(QStringLiteral("name"), name);
  m.insert(QStringLiteral("value"), value);
  m.insert(QStringLiteral("specRef"), spec_ref);
  m.insert(QStringLiteral("hasSpecRef"), !spec_ref.isEmpty());
  m.insert(QStringLiteral("doc"), doc);
  return m;
}

// Motion vector components are stored in 1/16 sample; the panel shows quarter samples (§11.3.9 "mv (1/4)").
[[nodiscard]] QString quarter(int v16) {
  if (v16 % 4 == 0) {
    return QStringLiteral("%1%2").arg(v16 >= 0 ? "+" : "").arg(v16 / 4);
  }
  QString s = QString::number(v16 / 4.0, 'f', 2);
  while (s.endsWith(QLatin1Char('0'))) {
    s.chop(1);
  }
  return v16 >= 0 ? QStringLiteral("+") + s : s;
}

[[nodiscard]] QString flags_text(unsigned flags) {
  static constexpr std::array<const char*, 5> kNames = {"bi-pred", "weighted", "global/warped", "sub-block", "field"};
  QStringList parts;
  for (unsigned i = 0; i < 5; ++i) {
    if ((flags & (1U << i)) != 0) {
      parts << QString::fromLatin1(kNames[i]);
    }
  }
  return parts.join(QStringLiteral(", "));
}

[[nodiscard]] QString ref_text(const fb::FrameAnalysis& a, int ref) {
  if (ref < 0 || a.refs() == nullptr || static_cast<flatbuffers::uoffset_t>(ref) >= a.refs()->size()) {
    return QStringLiteral("—");
  }
  const auto* slot = a.refs()->Get(static_cast<flatbuffers::uoffset_t>(ref));
  QString name = slot->name() != nullptr ? QString::fromUtf8(slot->name()->c_str()) : QStringLiteral("ref");
  if (slot->frame() == nullptr || slot->frame()->decode_index() < 0) {
    return name;
  }
  return QStringLiteral("%1=#%2").arg(name).arg(slot->frame()->decode_index());
}

}  // namespace

const fb::Block* find_block(const fb::FrameAnalysis& analysis, std::uint32_t id) {
  const auto* blocks = analysis.blocks();
  if (blocks == nullptr) {
    return nullptr;
  }
  if (id < blocks->size() && blocks->Get(id)->id() == id) {
    return blocks->Get(id);  // the usual layout: blocks[i].id == i
  }
  for (const auto* b : *blocks) {
    if (b->id() == id) {
      return b;
    }
  }
  return nullptr;
}

namespace {

// The deepest block of the same kind under `b` that contains `pos` (a TU inside a TU of a split transform tree).
const fb::Block* deepest_same_kind(const fb::FrameAnalysis& analysis, const fb::Block* b, QPoint pos) {
  for (std::uint32_t guard = 0; guard < kMaxDepth; ++guard) {
    const fb::Block* next = nullptr;
    if (b->children() != nullptr) {
      for (const auto id : *b->children()) {
        const auto* child = find_block(analysis, id);
        if (child != nullptr && child->kind() == b->kind() && contains(*child, pos)) {
          next = child;
          break;
        }
      }
    }
    if (next == nullptr) {
      break;
    }
    b = next;
  }
  return b;
}

// The prediction / transform blocks under the coding block `base`, one per kind, in rank order. The click position
// picks among siblings of the same kind; the selected leaf always counts.
std::vector<std::uint32_t> leafish_levels(const fb::FrameAnalysis& analysis, const fb::Block& base,
                                          const fb::Block& leaf, QPoint pos) {
  if (!contains(base, pos)) {
    pos = leaf.rect() != nullptr ? QPoint(leaf.rect()->x(), leaf.rect()->y()) : QPoint();
  }
  std::vector<const fb::Block*> below;
  if (base.children() != nullptr) {
    for (const auto child_id : *base.children()) {
      const auto* child = find_block(analysis, child_id);
      if (child != nullptr && is_leafish(child->kind()) && (contains(*child, pos) || child == &leaf)) {
        below.push_back(child);
      }
    }
  }
  if (&leaf != &base && std::find(below.begin(), below.end(), &leaf) == below.end()) {
    below.push_back(&leaf);
  }
  std::stable_sort(below.begin(), below.end(),
                   [](const fb::Block* x, const fb::Block* y) { return leaf_rank(x->kind()) < leaf_rank(y->kind()); });
  std::vector<std::uint32_t> ids;
  BlockKind last = BlockKind::Other;
  for (const auto* b : below) {
    if (b->kind() != last) {  // one level per kind: the leaf itself, else the deepest block at the position
      last = b->kind();
      ids.push_back((leaf.kind() == b->kind() ? &leaf : deepest_same_kind(analysis, b, pos))->id());
    }
  }
  return ids;
}

}  // namespace

std::vector<std::uint32_t> block_chain(const fb::FrameAnalysis& analysis, std::uint32_t leaf_id, QPoint pos) {
  std::vector<std::uint32_t> chain;
  const fb::Block* leaf = find_block(analysis, leaf_id);
  if (leaf == nullptr) {
    return chain;
  }
  // The base is the nearest coding block: the leaf itself unless it is a PU / TU / SubMB / TXB.
  const fb::Block* base = leaf;
  for (std::uint32_t guard = 0; is_leafish(base->kind()) && base->parent() >= 0 && guard < kMaxChain; ++guard) {
    const auto* parent = find_block(analysis, static_cast<std::uint32_t>(base->parent()));
    if (parent == nullptr) {
      break;
    }
    base = parent;
  }
  // Ancestors of the base, coarsest first; a virtual root (kind Other) is not a level.
  std::vector<std::uint32_t> path;
  for (const fb::Block* b = base; b != nullptr && path.size() < kMaxChain;
       b = b->parent() >= 0 ? find_block(analysis, static_cast<std::uint32_t>(b->parent())) : nullptr) {
    if (b->kind() != BlockKind::Other) {
      path.push_back(b->id());
    }
  }
  chain.assign(path.rbegin(), path.rend());

  const auto below = leafish_levels(analysis, *base, *leaf, pos);
  chain.insert(chain.end(), below.begin(), below.end());
  return chain;
}

SelectionInfoModel::SelectionInfoModel(QObject* parent) : QObject(parent) {}

SelectionInfoModel::~SelectionInfoModel() {
  if (selection_ != nullptr) {
    selection_->setChainLength({});
  }
}

void SelectionInfoModel::setStore(FrameAnalysisStore* store) {
  if (store_ == store) {
    return;
  }
  if (store_ != nullptr) {
    disconnect(store_, nullptr, this, nullptr);
  }
  store_ = store;
  if (store_ != nullptr) {
    connect(store_, &FrameAnalysisStore::arrived, this, [this](FrameId) { refresh(); });
    connect(store_, &FrameAnalysisStore::pendingChanged, this, [this] { refresh(); });
  }
  Q_EMIT storeChanged();
  refresh();
}

void SelectionInfoModel::setSelection(SelectionModel* selection) {
  if (selection_ == selection) {
    return;
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
    selection_->setChainLength({});
  }
  selection_ = selection;
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, [this](int mask) { on_selection_changed(mask); });
    selection_->setChainLength([this](std::uint32_t id) { return chain_length(id); });
  }
  Q_EMIT selectionChanged();
  refresh();
}

void SelectionInfoModel::setSampleText(const QString& text) {
  if (sample_text_ == text) {
    return;
  }
  sample_text_ = text;
  refresh();
}

void SelectionInfoModel::setHex(bool hex) {
  if (hex_ == hex) {
    return;
  }
  hex_ = hex;
  refresh();
}

void SelectionInfoModel::on_selection_changed(int mask) {
  constexpr int kRelevant = SelectionModel::ChangeFrame | SelectionModel::ChangeBlock | SelectionModel::ChangeMv |
                            SelectionModel::ChangeProbe;
  if ((mask & kRelevant) != 0) {
    refresh();
  }
}

const fb::FrameAnalysis* SelectionInfoModel::analysis() const {
  if (store_ == nullptr || selection_ == nullptr || selection_->frame_decode_index() < 0) {
    return nullptr;
  }
  return store_->get(selection_->frame());
}

QPoint SelectionInfoModel::click_position(const fb::FrameAnalysis& a, std::uint32_t leaf) const {
  const QPoint probe = selection_->probe();
  if (probe.x() >= 0 && probe.y() >= 0) {
    return probe;
  }
  const auto* b = find_block(a, leaf);
  return b != nullptr && b->rect() != nullptr ? QPoint(b->rect()->x(), b->rect()->y()) : QPoint();
}

int SelectionInfoModel::chain_length(std::uint32_t block_id) const {
  const auto* a = analysis();
  if (a == nullptr) {
    return 1;
  }
  return std::max<int>(1, static_cast<int>(block_chain(*a, block_id, click_position(*a, block_id)).size()));
}

void SelectionInfoModel::clear_content() {
  level_name_.clear();
  breadcrumb_.clear();
  levels_.clear();
  block_rows_.clear();
  cell_title_.clear();
  cell_rows_.clear();
  ext_title_.clear();
  ext_rows_.clear();
  mv_rows_.clear();
  probe_text_.clear();
}

void SelectionInfoModel::refresh() {
  clear_content();
  state_ = QStringLiteral("none");
  if (selection_ != nullptr && selection_->block_id() != SelectionModel::kNoBlock) {
    const auto* a = analysis();
    if (a == nullptr) {
      state_ = QStringLiteral("pending");
    } else if (find_block(*a, selection_->block_id()) != nullptr) {
      state_ = QStringLiteral("ready");
      build(*a);
    }
  }
  Q_EMIT contentChanged();
}

void SelectionInfoModel::analyse() {
  if (store_ != nullptr && selection_ != nullptr && selection_->frame_decode_index() >= 0) {
    store_->request(selection_->frame(), true);
  }
}

void SelectionInfoModel::cycle(int delta) {
  const int n = static_cast<int>(levels_.size());
  if (n == 0 || selection_ == nullptr) {
    return;
  }
  const int level = std::clamp(selection_->level(), 0, n - 1);
  selectLevel(((level + delta) % n + n) % n);
}

void SelectionInfoModel::selectLevel(int level) {
  if (selection_ != nullptr && selection_->block_id() != SelectionModel::kNoBlock && level >= 0 &&
      level < static_cast<int>(levels_.size())) {
    selection_->setBlock(selection_->block_id(), level, kOrigin);
  }
}

void SelectionInfoModel::selectMv(int mv_index) {
  if (selection_ != nullptr) {
    selection_->setMv(mv_index, kOrigin);
  }
}

bool SelectionInfoModel::followMv(int mv_index) {
  const auto* a = analysis();
  if (a == nullptr || a->mvs() == nullptr || mv_index < 0 ||
      static_cast<flatbuffers::uoffset_t>(mv_index) >= a->mvs()->size()) {
    return false;
  }
  const auto* mv = a->mvs()->Get(static_cast<flatbuffers::uoffset_t>(mv_index));
  if (a->refs() == nullptr || mv->ref() < 0 || static_cast<flatbuffers::uoffset_t>(mv->ref()) >= a->refs()->size()) {
    return false;
  }
  const auto* ref = a->refs()->Get(static_cast<flatbuffers::uoffset_t>(mv->ref()));
  if (ref->frame() == nullptr || ref->frame()->decode_index() < 0) {
    return false;
  }
  // The probe moves from the pinned sample, else the centre of the prediction block, by the vector (1/16 sample).
  QPoint from = selection_->probe();
  if (from.x() < 0 || from.y() < 0) {
    const auto* r = mv->rect();
    from = r != nullptr ? QPoint(r->x() + r->w() / 2, r->y() + r->h() / 2) : QPoint();
  }
  const QPoint to(from.x() + static_cast<int>(std::lround(mv->mv_x() / 16.0)),
                  from.y() + static_cast<int>(std::lround(mv->mv_y() / 16.0)));
  const FrameId target{ref->frame()->decode_index(), ref->frame()->display_index()};
  selection_->setFrame(target, kOrigin);
  selection_->setProbe(to, kOrigin);
  return true;
}

struct SelectionInfoModel::Shown {
  const fb::FrameAnalysis& a;
  const fb::Block* block;
  QPoint pos;
  int level;
  std::vector<std::uint32_t> chain;
};

void SelectionInfoModel::build(const fb::FrameAnalysis& a) {
  const std::uint32_t leaf_id = selection_->block_id();
  const QPoint pos = click_position(a, leaf_id);
  auto chain = block_chain(a, leaf_id, pos);
  if (chain.empty()) {
    return;
  }
  const int level =
      std::clamp(selection_->level() < 0 ? 0 : selection_->level(), 0, static_cast<int>(chain.size()) - 1);
  const fb::Block* shown = find_block(a, chain[static_cast<std::size_t>(level)]);
  if (shown == nullptr) {
    return;
  }
  const Shown sh{a, shown, pos, level, std::move(chain)};
  build_levels(sh);
  build_block(sh);
  build_cells(sh);
  build_ext(sh);
  build_mvs(sh);
  const QPoint probe = selection_->probe();
  if (probe.x() >= 0 && probe.y() >= 0) {
    probe_text_ = QStringLiteral("x %1 y %2").arg(probe.x()).arg(probe.y());
    if (!sample_text_.isEmpty()) {
      probe_text_ += QStringLiteral(" · ") + sample_text_;
    }
  }
}

QString SelectionInfoModel::num(std::int64_t v) const {
  if (hex_ && v >= 0) {
    return QStringLiteral("0x") + QString::number(static_cast<qulonglong>(v), 16).toUpper();
  }
  return QLocale(QLocale::English).toString(static_cast<qlonglong>(v));
}

void SelectionInfoModel::build_levels(const Shown& sh) {
  // Levels, breadcrumb.
  QStringList crumbs;
  for (std::size_t i = 0; i < sh.chain.size(); ++i) {
    const auto* b = find_block(sh.a, sh.chain[i]);
    QVariantMap lv;
    lv.insert(QStringLiteral("label"), kind_name(b->kind()));
    lv.insert(QStringLiteral("blockId"), b->id());
    lv.insert(QStringLiteral("current"), static_cast<int>(i) == sh.level);
    levels_.push_back(lv);
    if (static_cast<int>(i) <= sh.level) {
      const auto* prev = i > 0 ? find_block(sh.a, sh.chain[i - 1]) : nullptr;
      const bool same_origin = prev != nullptr && prev->rect() != nullptr && b->rect() != nullptr &&
                               prev->rect()->x() == b->rect()->x() && prev->rect()->y() == b->rect()->y();
      crumbs << QStringLiteral("%1 %2 (%3)")
                    .arg(kind_name(b->kind()))
                    .arg(b->id())
                    .arg(rect_text(b->rect(), !same_origin));
    }
  }
  level_name_ = kind_name(sh.block->kind());
  breadcrumb_ = crumbs.join(QStringLiteral(" › "));
}

void SelectionInfoModel::build_block(const Shown& sh) {
  const QLocale en(QLocale::English);
  // Block section.
  block_rows_.push_back(row(QStringLiteral("kind"), level_name_));
  block_rows_.push_back(row(QStringLiteral("id"), num(sh.block->id())));
  block_rows_.push_back(row(QStringLiteral("level"), num(sh.level)));
  block_rows_.push_back(row(QStringLiteral("rect"), sh.block->rect() != nullptr ? QStringLiteral("%1,%2 %3×%4")
                                                                                      .arg(sh.block->rect()->x())
                                                                                      .arg(sh.block->rect()->y())
                                                                                      .arg(sh.block->rect()->w())
                                                                                      .arg(sh.block->rect()->h())
                                                                                : QStringLiteral("—")));
  block_rows_.push_back(row(QStringLiteral("partition_type"), num(sh.block->partition_type())));
  block_rows_.push_back(row(QStringLiteral("pred"), QString::fromUtf8(fb::EnumNamePredKind(sh.block->pred()))));
  block_rows_.push_back(
      row(QStringLiteral("skip"), sh.block->skip() ? QStringLiteral("true") : QStringLiteral("false")));
  block_rows_.push_back(row(QStringLiteral("merge_or_direct"),
                            sh.block->merge_or_direct() ? QStringLiteral("true") : QStringLiteral("false")));
  block_rows_.push_back(row(QStringLiteral("qp"), num(sh.block->qp())));
  block_rows_.push_back(
      row(QStringLiteral("bits_x8"), QStringLiteral("%1 (%2 b)")
                                         .arg(num(sh.block->bits_x8()))
                                         .arg(en.toString(static_cast<qulonglong>(sh.block->bits_x8() / 8U)))));
}

void SelectionInfoModel::build_cells(const Shown& sh) {
  const QLocale en(QLocale::English);
  (void)en;
  // Cell grid at the probe cell. An empty vector is "not exported by the plugin" (P6), shown as a row, never as 0.
  const auto* g = sh.a.grid();
  const QString plugin = sh.a.plugin_id() != nullptr ? QString::fromUtf8(sh.a.plugin_id()->c_str()) : QString();
  if (g != nullptr && g->cells_w() > 0 && g->cells_h() > 0) {
    const QPoint where = (sh.block->rect() != nullptr && !contains(*sh.block, sh.pos))
                             ? QPoint(sh.block->rect()->x(), sh.block->rect()->y())
                             : sh.pos;
    const std::uint32_t cx =
        std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(where.x(), 0)) / 4U, g->cells_w() - 1U);
    const std::uint32_t cy =
        std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(where.y(), 0)) / 4U, g->cells_h() - 1U);
    const std::size_t total = static_cast<std::size_t>(g->cells_w()) * g->cells_h();
    const auto idx = static_cast<flatbuffers::uoffset_t>(static_cast<std::size_t>(cy) * g->cells_w() + cx);
    cell_title_ = QStringLiteral("Cell grid @ (%1,%2) cell (%3,%4)").arg(where.x()).arg(where.y()).arg(cx).arg(cy);
    const auto n_a = [&](const QString& field) {
      return QStringLiteral("n/a (plugin %1 does not export %2)").arg(plugin, field);
    };
    const auto add = [&](const char* name, auto* vec, auto&& fmt) {
      const QString field = QString::fromLatin1(name);
      cell_rows_.push_back(row(field, vec != nullptr && vec->size() == total ? QString(fmt((*vec)[idx])) : n_a(field)));
    };
    const auto plain = [&](auto v) { return num(static_cast<std::int64_t>(v)); };
    add("block_id", g->block_id(), plain);
    add("partition_id", g->partition_id(), plain);
    add("pred", g->pred(),
        [&](std::uint8_t v) { return QString::fromUtf8(fb::EnumNamePredKind(static_cast<fb::PredKind>(v))); });
    add("qp", g->qp(), plain);
    add("intra_mode_y", g->intra_mode_y(), plain);
    add("intra_mode_c", g->intra_mode_c(), plain);
    const bool has_mv0 =
        g->mv0_x() != nullptr && g->mv0_y() != nullptr && g->mv0_x()->size() == total && g->mv0_y()->size() == total;
    cell_rows_.push_back(row(QStringLiteral("mv0"),
                             has_mv0 ? QStringLiteral("%1,%2 (1/16)").arg((*g->mv0_x())[idx]).arg((*g->mv0_y())[idx])
                                     : n_a(QStringLiteral("mv0"))));
    const bool has_mv1 =
        g->mv1_x() != nullptr && g->mv1_y() != nullptr && g->mv1_x()->size() == total && g->mv1_y()->size() == total;
    cell_rows_.push_back(row(QStringLiteral("mv1"),
                             has_mv1 ? QStringLiteral("%1,%2 (1/16)").arg((*g->mv1_x())[idx]).arg((*g->mv1_y())[idx])
                                     : n_a(QStringLiteral("mv1"))));
    const bool has_ref =
        g->ref0() != nullptr && g->ref1() != nullptr && g->ref0()->size() == total && g->ref1()->size() == total;
    cell_rows_.push_back(row(
        QStringLiteral("ref0/ref1"),
        has_ref ? QStringLiteral("%1 / %2").arg(ref_text(sh.a, (*g->ref0())[idx]), ref_text(sh.a, (*g->ref1())[idx]))
                : n_a(QStringLiteral("ref0/ref1"))));
    const bool has_tx = g->tx_log2_w() != nullptr && g->tx_log2_h() != nullptr && g->tx_log2_w()->size() == total &&
                        g->tx_log2_h()->size() == total;
    cell_rows_.push_back(row(QStringLiteral("tx_log2"),
                             has_tx ? QStringLiteral("%1×%2").arg((*g->tx_log2_w())[idx]).arg((*g->tx_log2_h())[idx])
                                    : n_a(QStringLiteral("tx_log2"))));
    add("tx_type", g->tx_type(), plain);
    add("cbf", g->cbf(), plain);
    add("deblock_bs_v", g->deblock_bs_v(), plain);
    add("deblock_bs_h", g->deblock_bs_h(), plain);
    add("filter_idx", g->filter_idx(), plain);
  }
}

void SelectionInfoModel::build_ext(const Shown& sh) {
  const QString plugin = sh.a.plugin_id() != nullptr ? QString::fromUtf8(sh.a.plugin_id()->c_str()) : QString();
  // Extension table by reflection.
  const QString ext_type =
      sh.block->ext_type() != nullptr ? QString::fromUtf8(sh.block->ext_type()->c_str()) : QString();
  if (!ext_type.isEmpty() && sh.block->ext() != nullptr && !sh.block->ext()->empty()) {
    ext_title_ = QStringLiteral("%1 (ext)").arg(ext_type);
    const std::span<const std::uint8_t> bytes(sh.block->ext()->data(), sh.block->ext()->size());
    const auto decoded = fbr::decode_ext(ext_type.toStdString(), bytes);
    for (const auto& r : decoded.rows) {
      ext_rows_.push_back(row(QString::fromStdString(r.name), QString::fromUtf8((hex_ ? r.value_hex : r.value).c_str()),
                              QString::fromStdString(r.spec_ref), QString::fromStdString(r.doc)));
    }
    if (!decoded.ok) {
      ext_rows_.push_back(row(QStringLiteral("(decode)"),
                              QStringLiteral("incomplete: %1 is damaged or unknown to the schema").arg(ext_type)));
    }
  } else {
    ext_title_ = QStringLiteral("ext");
    ext_rows_.push_back(row(QStringLiteral("(none)"),
                            QStringLiteral("n/a (plugin %1 exports no extension for this block)").arg(plugin)));
  }
}

void SelectionInfoModel::build_mvs(const Shown& sh) {
  // Motion vectors of the block (prediction blocks inside its rectangle).
  if (sh.a.mvs() != nullptr) {
    for (flatbuffers::uoffset_t i = 0; i < sh.a.mvs()->size(); ++i) {
      const auto* mv = sh.a.mvs()->Get(i);
      bool inside = mv->block_id() == sh.block->id();
      if (!inside && sh.block->rect() != nullptr && mv->rect() != nullptr) {
        const auto* s = sh.block->rect();
        const auto* r = mv->rect();
        inside = r->x() >= s->x() && r->y() >= s->y() && r->x() + r->w() <= s->x() + s->w() &&
                 r->y() + r->h() <= s->y() + s->h();
      }
      if (!inside) {
        continue;
      }
      QVariantMap m;
      m.insert(QStringLiteral("index"), static_cast<int>(i));
      m.insert(QStringLiteral("list"), QStringLiteral("L%1").arg(mv->list()));
      m.insert(QStringLiteral("ref"), ref_text(sh.a, mv->ref()));
      m.insert(QStringLiteral("mv"), QStringLiteral("%1,%2").arg(quarter(mv->mv_x()), quarter(mv->mv_y())));
      m.insert(QStringLiteral("mvd"), QStringLiteral("%1,%2").arg(quarter(mv->mvd_x()), quarter(mv->mvd_y())));
      m.insert(QStringLiteral("predictor"),
               mv->predictor() != nullptr ? QString::fromUtf8(mv->predictor()->c_str()) : QString());
      m.insert(QStringLiteral("flags"), flags_text(mv->flags()));
      m.insert(QStringLiteral("selected"), selection_->mv_index() == static_cast<int>(i));
      mv_rows_.push_back(m);
    }
  }
}

QString SelectionInfoModel::blockJson() const {
  QJsonObject root;
  QJsonObject block;
  for (const auto& v : block_rows_) {
    const auto m = v.toMap();
    block.insert(m.value(QStringLiteral("name")).toString(), m.value(QStringLiteral("value")).toString());
  }
  root.insert(QStringLiteral("block"), block);
  QJsonObject ext;
  for (const auto& v : ext_rows_) {
    const auto m = v.toMap();
    ext.insert(m.value(QStringLiteral("name")).toString(), m.value(QStringLiteral("value")).toString());
  }
  root.insert(QStringLiteral("ext_type"), ext_title_);
  root.insert(QStringLiteral("ext"), ext);
  QJsonArray mvs;
  for (const auto& v : mv_rows_) {
    mvs.push_back(QJsonObject::fromVariantMap(v.toMap()));
  }
  root.insert(QStringLiteral("mvs"), mvs);
  return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

}  // namespace ovt::app

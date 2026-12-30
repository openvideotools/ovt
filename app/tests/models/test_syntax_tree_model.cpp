// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the Syntax panel's models (WI-1.457a/b; chapter 11 §11.3.4): SyntaxTreeModel over a SyntaxNode FlatBuffer,
// SyntaxFilterProxy and the glossary sentence of the tooltip.
//
// Acceptance test 1 names the SPS of `syn_h264_epb_dense`. That corpus file is not in the fast-tag corpora the GUI
// lane fetches, so the [needs-corpus] case runs it where the corpus exists (corpus_or_skip: skips, or fails with
// OVT_REQUIRE_CORPORA=1; the record is docs/acceptance/wi/WI-1.457.md);
// the always-run case writes a High-profile SPS with emulation-prevention bytes to a file and takes its tree from the
// real parser through the C API (ovt_stream_unit_syntax), as the panel will.

#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "models/analysis_host.h"
#include "models/hex_model.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/syntax_filter_proxy.h"
#include "models/syntax_glossary.h"
#include "models/syntax_tree_model.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt_model_generated.h"
#include "project.h"
#include "qt_test_app.h"
#include "spec_ref.h"
#include "stream_session.h"
#include "synthetic_index.h"
#include "test_support/corpus.h"

namespace {

using ovt::app::SyntaxFilterProxy;
using ovt::app::SyntaxGlossary;
using ovt::app::SyntaxTree;
using ovt::app::SyntaxTreeModel;
namespace fb = ovt::fb;

// ---- helpers ------------------------------------------------------------------------------------------------------

std::unique_ptr<fb::SyntaxNodeT> node(const std::string& name, std::uint64_t value, const std::string& descriptor,
                                      std::uint64_t bit, std::uint32_t len) {
  auto n = std::make_unique<fb::SyntaxNodeT>();
  n->name = name;
  n->kind = fb::SyntaxValueKind::UInt;
  n->uvalue = value;
  n->descriptor = descriptor;
  n->span = std::make_unique<fb::BitSpan>(bit, len);
  return n;
}

std::vector<std::uint8_t> pack(const fb::SyntaxNodeT& root) {
  flatbuffers::FlatBufferBuilder b;
  b.Finish(fb::SyntaxNode::Pack(b, &root));
  const auto span = b.GetBufferSpan();
  return {span.begin(), span.end()};
}

// The names of a FlatBuffer tree in preorder, walked independently of the model.
void walk(const fb::SyntaxNode& n, QStringList& out) {  // NOLINT(misc-no-recursion): test trees are shallow
  QString name = QString::fromStdString(n.name()->str());
  if (n.array_index() >= 0) {
    name += QStringLiteral("[%1]").arg(n.array_index());
  }
  out << name;
  if (n.children() != nullptr) {
    for (const fb::SyntaxNode* c : *n.children()) {
      walk(*c, out);
    }
  }
}

// The Name column of every model row in preorder.
void model_walk(const SyntaxTreeModel& m, const QModelIndex& parent, QStringList& out) {  // NOLINT(misc-no-recursion)
  for (int r = 0; r < m.rowCount(parent); ++r) {
    const QModelIndex i = m.index(r, 0, parent);
    out << m.data(i).toString();
    model_walk(m, i, out);
  }
}

class BitWriter {
 public:
  void bits(std::uint64_t v, int n) {
    for (int i = n - 1; i >= 0; --i) {
      bit(static_cast<int>((v >> i) & 1U));
    }
  }
  void ue(std::uint64_t v) {
    const std::uint64_t x = v + 1;
    int len = 0;
    while ((x >> len) > 1) {
      ++len;
    }
    bits(0, len);
    bits(x, len + 1);
  }
  std::vector<std::uint8_t> finish() {  // rbsp_trailing_bits
    bit(1);
    while (count_ % 8 != 0) {
      bit(0);
    }
    return bytes_;
  }

 private:
  void bit(int b) {
    if (count_ % 8 == 0) {
      bytes_.push_back(0);
    }
    if (b != 0) {
      bytes_.back() = static_cast<std::uint8_t>(bytes_.back() | (0x80U >> (count_ % 8)));
    }
    ++count_;
  }
  std::vector<std::uint8_t> bytes_;
  int count_ = 0;
};

// An H.264 High-profile SPS NAL unit whose large ue(v) values leave zero runs, escaped with EPBs.
std::vector<std::uint8_t> high_sps_nal() {
  BitWriter w;
  w.bits(100, 8);  // profile_idc High
  w.bits(0, 8);    // constraint flags + reserved_zero_2bits
  w.bits(40, 8);   // level_idc
  w.ue(0);         // seq_parameter_set_id
  w.ue(1);         // chroma_format_idc 4:2:0
  w.ue(0);         // bit_depth_luma_minus8
  w.ue(0);         // bit_depth_chroma_minus8
  w.bits(0, 1);    // qpprime_y_zero_transform_bypass_flag
  w.bits(0, 1);    // seq_scaling_matrix_present_flag
  w.ue(0);         // log2_max_frame_num_minus4
  w.ue(0);         // pic_order_cnt_type
  w.ue(2);         // log2_max_pic_order_cnt_lsb_minus4
  w.ue(1);         // max_num_ref_frames
  w.bits(0, 1);    // gaps_in_frame_num_value_allowed_flag
  w.ue(65535);     // pic_width_in_mbs_minus1: 16 leading zero bits
  w.ue(32767);     // pic_height_in_map_units_minus1
  w.bits(1, 1);    // frame_mbs_only_flag
  w.bits(1, 1);    // direct_8x8_inference_flag
  w.bits(0, 1);    // frame_cropping_flag
  w.bits(0, 1);    // vui_parameters_present_flag
  const std::vector<std::uint8_t> rbsp = w.finish();
  std::vector<std::uint8_t> nal{0x00, 0x00, 0x00, 0x01, 0x67};
  int zeros = 0;
  for (const std::uint8_t b : rbsp) {
    if (zeros == 2 && b <= 3) {
      nal.push_back(0x03);
      zeros = 0;
    }
    nal.push_back(b);
    zeros = b == 0 ? zeros + 1 : 0;
  }
  return nal;
}

// The SPS tree of an Annex B file through the C API: index, first unit of type 7, ovt_stream_unit_syntax.
std::vector<std::uint8_t> sps_syntax_of(const std::string& path) {
  std::vector<std::uint8_t> out;
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Buffer index{};
  REQUIRE(ovt_file_open(path.c_str(), &file) == OVT_OK);
  REQUIRE(ovt_container_open(file, &container) == OVT_OK);
  REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
  REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
  const auto* si = flatbuffers::GetRoot<fb::StreamIndex>(index.data);
  for (flatbuffers::uoffset_t u = 0; si->units() != nullptr && u < si->units()->size(); ++u) {
    if (si->units()->Get(u)->type() == 7) {
      ovt_Buffer tree{};
      REQUIRE(ovt_stream_unit_syntax(stream, u, &tree) == OVT_OK);
      const std::span<const std::uint8_t> bytes(tree.data, tree.size);
      out.assign(bytes.begin(), bytes.end());
      ovt_buffer_free(&tree);
      break;
    }
  }
  ovt_buffer_free(&index);
  ovt_stream_close(stream);
  ovt_container_close(container);
  ovt_file_close(file);
  return out;
}

// AT1: row count equals the node count and the Name texts match, in order.
void check_sps_rows(const std::vector<std::uint8_t>& bytes) {
  REQUIRE_FALSE(bytes.empty());
  const auto* root = flatbuffers::GetRoot<fb::SyntaxNode>(bytes.data());
  QStringList expected;
  walk(*root, expected);
  REQUIRE(expected.size() > 15);

  SyntaxTreeModel model;
  model.setTree(SyntaxTree::from_bytes(bytes), 0);
  QStringList shown;
  model_walk(model, {}, shown);
  CHECK(model.node_count() == expected.size());
  CHECK(shown.size() == expected.size());
  CHECK(shown == expected);

  // AT3 on the same parsed High-profile SPS: chroma_format_idc's tooltip is its spec_ref, its descriptor ue(v) and
  // the glossary sentence, nothing more.
  const auto& rows = model.tree()->rows();
  const auto it = std::find_if(rows.begin(), rows.end(), [](const SyntaxTree::Row& r) {
    return r.node->name()->string_view() == "chroma_format_idc";
  });
  REQUIRE(it != rows.end());
  REQUIRE(it->node->descriptor() != nullptr);
  CHECK(it->node->descriptor()->string_view() == "ue(v)");
  QStringList head;
  if (it->node->spec_ref() != nullptr) {
    head << QString::fromStdString(it->node->spec_ref()->str());
  }
  head << QStringLiteral("ue(v)");
  const QString sentence = SyntaxGlossary::embedded().sentence(u"chroma_format_idc");
  REQUIRE_FALSE(sentence.isEmpty());
  const QModelIndex idx = model.indexOfRow(static_cast<int>(it - rows.begin()));
  CHECK(model.toolTip(idx) == head.join(QStringLiteral(" · ")) + QLatin1Char('\n') + sentence);

  // WI-1.467 AT2 on the same parsed SPS: the Spec cell of log2_max_frame_num_minus4 carries the reference the popup
  // shows, and it splits into the standard and the clause the Open link needs.
  const auto log2 = std::find_if(rows.begin(), rows.end(), [](const SyntaxTree::Row& r) {
    return r.node->name()->string_view() == "log2_max_frame_num_minus4";
  });
  REQUIRE(log2 != rows.end());
  const QModelIndex log2_idx = model.indexOfRow(static_cast<int>(log2 - rows.begin()));
  const QString spec = model.data(log2_idx, SyntaxTreeModel::SpecRefRole).toString();
  CHECK(spec == QStringLiteral("H.264 7.3.2.1.1"));
  const ovt::app::SpecRef ref = ovt::app::SpecRef::parse(spec);
  CHECK(ref.standard == QStringLiteral("H.264"));
  CHECK(ref.clause == QStringLiteral("7.3.2.1.1"));
  CHECK_FALSE(ref.url().isEmpty());
}

}  // namespace

TEST_CASE("SyntaxTreeModel: AT1 rows of a parsed High-profile SPS equal its nodes", "[fast][gui][syntax]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString path = dir.filePath(QStringLiteral("sps.264"));
  const std::vector<std::uint8_t> nal = high_sps_nal();
  QFile f(path);
  REQUIRE(f.open(QIODevice::WriteOnly));
  REQUIRE(f.write(reinterpret_cast<const char*>(nal.data()), static_cast<qint64>(nal.size())) ==
          static_cast<qint64>(nal.size()));
  f.close();
  check_sps_rows(sps_syntax_of(path.toStdString()));
}

TEST_CASE("SyntaxTreeModel: AT1 on the SPS of syn_h264_epb_dense", "[gui][syntax][needs-corpus]") {
  const std::filesystem::path file = ovt::test::corpus_or_skip("syn_h264_epb_dense");
  check_sps_rows(sps_syntax_of(file.string()));
}

TEST_CASE("SyntaxTreeModel: columns, hex values, paths and Selection.setField", "[fast][gui][syntax]") {
  fb::SyntaxNodeT root;
  root.name = "seq_parameter_set_rbsp";
  root.spec_ref = "H.264 7.3.2.1.1";
  root.span = std::make_unique<fb::BitSpan>(0, 64);
  root.children.push_back(node("profile_idc", 100, "u(8)", 0, 8));
  auto arr = node("offset_for_ref_frame", 255, "se(v)", 30, 17);
  arr->array_index = 2;
  arr->kind = fb::SyntaxValueKind::Int;
  arr->ivalue = -255;
  arr->derived = "ExpectedDeltaPerPicOrderCntCycle";
  root.children.push_back(std::move(arr));
  auto bad = node("num_ref_frames", 99, "ue(v)", 47, 5);
  auto d = std::make_unique<fb::DiagnosticT>();
  d->severity = fb::Severity::Error;
  d->code = "SYN-H264-0001";
  d->message = "out of range";
  bad->diagnostics.push_back(std::move(d));
  root.children.push_back(std::move(bad));

  ovt::app::SelectionModel selection;
  SyntaxTreeModel model;
  model.set_selection(&selection);
  model.setTree(SyntaxTree::from_bytes(pack(root)), 4);
  REQUIRE(model.rowCount() == 1);
  const QModelIndex top = model.index(0, 0);
  REQUIRE(model.rowCount(top) == 3);
  CHECK(model.data(model.index(0, SyntaxTreeModel::ColSpec)).toString() == "H.264 7.3.2.1.1");
  const QModelIndex arr_idx = model.index(1, 0, top);
  CHECK(model.data(arr_idx).toString() == "offset_for_ref_frame[2]");
  CHECK(model.data(model.index(1, SyntaxTreeModel::ColValue, top)).toString() == "-255");
  CHECK(model.data(model.index(1, SyntaxTreeModel::ColBits, top)).toString() == "30:17");
  CHECK(model.data(model.index(1, SyntaxTreeModel::ColDerived, top)).toString() == "ExpectedDeltaPerPicOrderCntCycle");
  model.set_hex_values(true);
  CHECK(model.data(model.index(0, SyntaxTreeModel::ColValue, top)).toString() == "0x64");
  CHECK(model.data(model.index(1, SyntaxTreeModel::ColValue, top)).toString() == "-0xFF");
  CHECK(model.data(model.index(2, 0, top), SyntaxTreeModel::SeverityRole).toInt() == 2);
  CHECK(model.data(model.index(2, 0, top), SyntaxTreeModel::DiagnosticTextRole).toString() ==
        "Error SYN-H264-0001: out of range");
  CHECK(model.state() == "partial");
  CHECK(model.parent(arr_idx) == top);

  model.select(arr_idx, QStringLiteral("syntax"));
  CHECK(selection.field_path() == "seq_parameter_set_rbsp/offset_for_ref_frame[2]");
  CHECK(selection.bit_range() == ovt::app::BitSpan{30, 17});
  CHECK(model.selectByPath(QStringLiteral("units[4]/seq_parameter_set_rbsp/num_ref_frames")));
  CHECK(selection.bit_range() == ovt::app::BitSpan{47, 5});
  CHECK_FALSE(model.selectByPath(QStringLiteral("seq_parameter_set_rbsp/nothing")));
  // The root may be left out (§14.10.3 script 1: units[1]/seq_parameter_set_rbsp/… under a nal_unit root).
  model.select(arr_idx, QStringLiteral("syntax"));
  CHECK(model.selectByPath(QStringLiteral("units[4]/num_ref_frames")));
  CHECK(selection.bit_range() == ovt::app::BitSpan{47, 5});
  CHECK_FALSE(model.selectByPath(QStringLiteral("units[4]/nothing")));
  CHECK_FALSE(model.selectByPath(QStringLiteral("units[")));
  CHECK_FALSE(model.selectByPath(QStringLiteral("units[4/seq_parameter_set_rbsp")));

  CHECK(model.rowText(model.index(0, 0, top)).startsWith("profile_idc\t0x64\tu(8)\t0:8"));
  const QString json = model.subtreeJson(arr_idx);
  CHECK(json.contains("\"name\": \"offset_for_ref_frame\""));
  CHECK(json.contains("\"ivalue\": -255"));

  // The Hex panel's reverse lookup gets the same spans (#704).
  const std::vector<ovt::app::HexField> fields = model.fieldsOfUnit(4);
  REQUIRE(fields.size() == 4);
  CHECK(fields[2].path == "seq_parameter_set_rbsp/offset_for_ref_frame[2]");
}

TEST_CASE("SyntaxTreeModel: double-click on the unit seeks to a VCL unit's frame", "[fast][gui][syntax]") {
  // Frame i has unit 2i (AUD, non-VCL) and unit 2i+1 (a slice).
  const auto bytes = ovt::app::testing::build_index(ovt::app::testing::gop60(3, 1000), 1, 1000);
  ovt::app::SelectionModel selection;
  SyntaxTreeModel model;
  model.set_selection(&selection);
  model.setHandle(ovt::app::StreamIndexHandle::adopt(bytes));
  model.set_unit_index(5);
  REQUIRE(model.seekToFrame());
  CHECK(selection.frame_decode_index() == 2);
  CHECK(selection.origin() == "syntax");
  model.set_unit_index(2);
  CHECK_FALSE(model.seekToFrame());  // an AUD belongs to no frame
  CHECK(selection.frame_decode_index() == 2);
}

TEST_CASE("SyntaxFilterProxy: matches, ancestors and comparisons", "[fast][gui][syntax]") {
  fb::SyntaxNodeT root;
  root.name = "seq_parameter_set_rbsp";
  auto vui = node("vui_parameters", 0, "", 100, 40);
  vui->kind = fb::SyntaxValueKind::None;
  vui->children.push_back(node("log2_max_mv_length_horizontal", 15, "ue(v)", 120, 9));
  root.children.push_back(node("log2_max_frame_num_minus4", 0, "ue(v)", 40, 1));
  root.children.push_back(node("pic_order_cnt_type", 2, "ue(v)", 41, 3));
  root.children.push_back(std::move(vui));
  const auto tree = SyntaxTree::from_bytes(pack(root));
  REQUIRE(tree);
  // Rows are numbered parent before child: root 0, its three children 1..3, the VUI child 4.
  CHECK(ovt::app::syntax_filter_keep(*tree, QStringLiteral("LOG2")) == std::vector<std::uint8_t>{1, 2, 0, 1, 2});
  CHECK(ovt::app::syntax_filter_keep(*tree, QStringLiteral("pic_order_cnt_type > 1")) ==
        std::vector<std::uint8_t>{1, 0, 2, 0, 0});
  CHECK(ovt::app::syntax_filter_keep(*tree, QStringLiteral("pic_order_cnt_type == 0x3")) ==
        std::vector<std::uint8_t>(5, 0));
  CHECK(ovt::app::syntax_filter_keep(*tree, QStringLiteral("   ")).empty());

  // true and false are 1 and 0 (§12.2.3.2), against Bool and numeric nodes alike.
  fb::SyntaxNodeT flags;
  flags.name = "pic_parameter_set_rbsp";
  auto on = node("entropy_coding_mode_flag", 0, "u(1)", 0, 1);
  on->kind = fb::SyntaxValueKind::Bool;
  on->bvalue = true;
  flags.children.push_back(std::move(on));
  flags.children.push_back(node("bottom_field_pic_order_in_frame_present_flag", 0, "u(1)", 1, 1));
  const auto flag_tree = SyntaxTree::from_bytes(pack(flags));
  REQUIRE(flag_tree);
  CHECK(ovt::app::syntax_filter_keep(*flag_tree, QStringLiteral("entropy_coding_mode_flag == true")) ==
        std::vector<std::uint8_t>{1, 2, 0});
  CHECK(ovt::app::syntax_filter_keep(*flag_tree,
                                     QStringLiteral("bottom_field_pic_order_in_frame_present_flag == false")) ==
        std::vector<std::uint8_t>{1, 0, 2});
  CHECK(ovt::app::syntax_filter_keep(*flag_tree, QStringLiteral("entropy_coding_mode_flag != true")) ==
        std::vector<std::uint8_t>(3, 0));
}

// An AV1-sized frame header for AT2: 50 000 nodes in groups of 100 under the root, one in 50 named *log2*.
namespace {

std::shared_ptr<const SyntaxTree> at2_tree() {
  fb::SyntaxNodeT root;
  root.name = "frame_header_obu";
  for (int g = 0; g < 500; ++g) {
    auto group = node("loop_filter_params", 0, "", 0, 0);
    group->kind = fb::SyntaxValueKind::None;
    group->array_index = g;
    for (int k = 0; k < 99; ++k) {
      auto leaf = node(k % 50 == 0 ? "log2_tile_cols" : "loop_filter_ref_deltas", static_cast<std::uint64_t>(k),
                       "su(1+6)", static_cast<std::uint64_t>(g) * 700U + static_cast<std::uint64_t>(k) * 7U, 7);
      leaf->array_index = k;
      group->children.push_back(std::move(leaf));
    }
    root.children.push_back(std::move(group));
  }
  return SyntaxTree::from_bytes(pack(root));
}

}  // namespace

TEST_CASE("SyntaxFilterProxy: AT2 a 50k-node tree filters within 200 ms", "[fast][gui][syntax]") {
  SyntaxTreeModel model;
  model.setTree(at2_tree());
  REQUIRE(model.node_count() == 50001);
  SyntaxFilterProxy proxy;
  proxy.set_tree(&model);
  proxy.set_debounce_ms(0);
  QSignalSpy applied(&proxy, &SyntaxFilterProxy::filterApplied);

  QElapsedTimer clock;
  clock.start();
  proxy.set_filter_text(QStringLiteral("log2"));
  REQUIRE(ovt::app::testing::spin_until([&] { return !applied.isEmpty() && !proxy.busy(); },
                                        std::chrono::milliseconds(5000)));
  const qint64 elapsed = clock.elapsed();
  INFO("filter took " << elapsed << " ms");
  CHECK(elapsed < 200);
  CHECK(proxy.match_count() == 1000);
  const QModelIndex top = proxy.index(0, 0);
  REQUIRE(proxy.rowCount(top) == 500);
  const QModelIndex group = proxy.index(0, 0, top);
  REQUIRE(proxy.rowCount(group) == 2);
  CHECK(proxy.data(proxy.index(1, 0, group)).toString() == "log2_tile_cols[50]");
  CHECK(model.data(proxy.sourceIndex(proxy.index(0, 0, group))).toString() == "log2_tile_cols[0]");

  proxy.set_filter_text(QString());
  REQUIRE(ovt::app::testing::spin_until([&] { return !proxy.busy(); }, std::chrono::milliseconds(5000)));
  CHECK(proxy.rowCount(proxy.index(0, 0, proxy.index(0, 0))) == 99);
}

// The AT2 record (docs/acceptance/wi/WI-1.457.md): the default 150 ms debounce, timed from the last keystroke to the
// applied filter. Hidden from CI ([.]): the CI case above checks the filter itself with the debounce at 0.
TEST_CASE("SyntaxFilterProxy: AT2 record, keystroke to applied with the default debounce",
          "[.][gui][syntax][at2-record]") {
  SyntaxTreeModel model;
  model.setTree(at2_tree());
  REQUIRE(model.node_count() == 50001);
  SyntaxFilterProxy proxy;
  proxy.set_tree(&model);
  REQUIRE(proxy.debounce_ms() == 150);
  QSignalSpy applied(&proxy, &SyntaxFilterProxy::filterApplied);

  constexpr int kRuns = 10;
  qint64 worst = 0;
  for (int run = 0; run < kRuns; ++run) {
    proxy.set_filter_text(QString());
    REQUIRE(ovt::app::testing::spin_until([&] { return !proxy.busy(); }, std::chrono::milliseconds(5000)));
    applied.clear();
    // Type "log2" at 60 ms a key; the clock starts at the last key.
    const QString word = QStringLiteral("log2");
    QElapsedTimer clock;
    for (qsizetype k = 1; k <= word.size(); ++k) {
      if (k > 1) {
        (void)ovt::app::testing::spin_until([] { return false; }, std::chrono::milliseconds(60));
      }
      clock.start();
      proxy.set_filter_text(word.first(k));
    }
    REQUIRE(ovt::app::testing::spin_until([&] { return !applied.isEmpty() && !proxy.busy(); },
                                          std::chrono::milliseconds(5000)));
    const qint64 elapsed = clock.elapsed();
    CHECK(applied.size() == 1);  // the debounce coalesced the four keys
    CHECK(proxy.match_count() == 1000);
    worst = std::max(worst, elapsed);
    WARN("run " << run << ": keystroke to applied " << elapsed << " ms (filter "
                << applied.constFirst().at(1).toLongLong() << " ms)");
  }
  WARN("worst of " << kRuns << ": " << worst << " ms");
  CHECK(worst < 200);
}

TEST_CASE("SyntaxGlossary: entries, aliases, prefix rule and the first sentence", "[fast][gui][syntax]") {
  const QString md = QStringLiteral(
      "## C\n\n"
      "- **Chroma format** — the subsampling of Cb/Cr relative to Y: 4:2:0 (half in both axes), 4:4:4. "
      "`FrameInfo.chroma_format` 0–3; H.273 `chroma_format_idc`. [Spec: H.264 §6.2]\n"
      "- **ChromaArrayType** — derived variable: 0 for monochrome, else `chroma_format_idc`; decides. [Spec: x]\n"
      "- **Exp-Golomb** (`ue(v)`, `se(v)`) — variable-length codes, e.g. `ue(v)` here; more. [Spec: H.264 §9.1]\n"
      "- **Syntax element** — one value, e.g. `log2_max_pic_order_cnt_lsb_minus4`. [OVT: x]\n");
  const SyntaxGlossary g = SyntaxGlossary::from_markdown(md);
  CHECK(g.size() == 4);
  CHECK(g.sentence(u"chroma_format_idc") ==
        "the subsampling of Cb/Cr relative to Y: 4:2:0 (half in both axes), 4:4:4.");
  CHECK(g.sentence(u"ue(v)") == "variable-length codes, e.g. ue(v) here.");
  CHECK(g.sentence(u"ChromaArrayType[1]") == "derived variable: 0 for monochrome, else chroma_format_idc.");
  CHECK(g.sentence(u"log2_max_pic_order_cnt_lsb_minus4").isEmpty());  // a mention is not a definition
  CHECK(g.sentence(u"chroma_format").isEmpty());

  // The embedded chapter 2 is the app's resource.
  CHECK(SyntaxGlossary::embedded().size() > 400);
  CHECK(SyntaxGlossary::embedded().sentence(u"chroma_format_idc").startsWith("the subsampling of Cb/Cr"));
}

TEST_CASE("SyntaxTreeModel: AT3 the tooltip of a ue(v) node is spec_ref, descriptor and the glossary sentence",
          "[fast][gui][syntax]") {
  fb::SyntaxNodeT root;
  root.name = "seq_parameter_set_data";
  auto chroma = node("chroma_format_idc", 1, "ue(v)", 32, 3);
  chroma->spec_ref = "H.264 7.4.2.1.1";
  root.children.push_back(std::move(chroma));
  auto plain = node("max_num_ref_frames", 1, "ue(v)", 40, 3);
  plain->spec_ref = "H.264 7.4.2.1.1";
  root.children.push_back(std::move(plain));
  SyntaxTreeModel model;
  model.setTree(SyntaxTree::from_bytes(pack(root)));
  const QModelIndex top = model.index(0, 0);

  const QString sentence = SyntaxGlossary::embedded().sentence(u"chroma_format_idc");
  REQUIRE_FALSE(sentence.isEmpty());
  const QString tip = model.toolTip(model.index(0, 0, top));
  CHECK(tip == QStringLiteral("H.264 7.4.2.1.1 · ue(v)\n") + sentence);
  CHECK(tip.size() <= sentence.size() + QStringLiteral("H.264 7.4.2.1.1").size() + QStringLiteral("ue(v)").size() + 4);
  // No glossary entry: only the two fields.
  CHECK(model.toolTip(model.index(1, 0, top)) == "H.264 7.4.2.1.1 · ue(v)");
}

// WI-1.457b: the Syntax panel over a lazily indexed unit. A real file goes through the app's file-open chain (Project,
// JobsModel, StreamSessions over the core), with the core API wrapped so that the StreamIndex it builds carries no
// header trees, as for the frames beyond the first 10 000 (chapter 07 §7.4.5). The tree must then come from the
// session's on-demand ovt_stream_unit_syntax through `sessions`.
namespace {

class NoTreesApi final : public ovt::app::StreamCoreApi {
 public:
  ovt_status file_open(const QString& path, ovt_File** out) override { return core_->file_open(path, out); }
  ovt_status container_open(ovt_File* file, ovt_Container** out) override { return core_->container_open(file, out); }
  int track_count(ovt_Container* container) override { return core_->track_count(container); }
  ovt_status track_info(ovt_Container* container, int track, std::vector<std::uint8_t>& out) override {
    return core_->track_info(container, track, out);
  }
  ovt_status stream_open(ovt_Container* container, int track, ovt_Stream** out) override {
    return core_->stream_open(container, track, out);
  }
  std::uint8_t stream_codec(ovt_Stream* stream) override { return core_->stream_codec(stream); }
  ovt_status build_index(ovt_Stream* stream, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    const ovt_status status = core_->build_index(stream, job, out);
    if (status != OVT_OK) {
      return status;
    }
    fb::StreamIndexT index;
    flatbuffers::GetRoot<fb::StreamIndex>(out.data())->UnPackTo(&index);
    for (auto& unit : index.units) {
      unit->header.reset();
    }
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(fb::StreamIndex::Pack(fbb, &index));
    const auto packed = fbb.GetBufferSpan();
    out.assign(packed.begin(), packed.end());
    return OVT_OK;
  }
  ovt_status analysis_open(ovt_Stream* stream, ovt_Analysis** out) override {
    return core_->analysis_open(stream, out);
  }
  std::unique_ptr<ovt::app::FrameAnalyzer> make_analyzer(ovt_Analysis* analysis) override {
    return core_->make_analyzer(analysis);
  }
  void analysis_close(ovt_Analysis* analysis) override { core_->analysis_close(analysis); }
  ovt_status unit_syntax(ovt_Stream* stream, std::uint32_t unit, std::vector<std::uint8_t>& out) override {
    return core_->unit_syntax(stream, unit, out);
  }
  void stream_close(ovt_Stream* stream) override { core_->stream_close(stream); }
  void container_close(ovt_Container* container) override { core_->container_close(container); }
  void file_close(ovt_File* file) override { core_->file_close(file); }
  QString last_error() override { return core_->last_error(); }

 private:
  std::shared_ptr<ovt::app::StreamCoreApi> core_ = ovt::app::coreStreamApi();
};

}  // namespace

TEST_CASE("SyntaxTreeModel: a unit without an index header tree is parsed on demand through the session (WI-1.457b)",
          "[fast][gui][syntax]") {
  using namespace std::chrono_literals;
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  ovt::app::JobsModel jobs{2};
  ovt::app::AnalysisHost host{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions(std::make_shared<NoTreesApi>());
  sessions.bind(&project, &jobs, &host, &selection);
  SyntaxTreeModel with_sessions;
  with_sessions.setSessions(&sessions);
  SyntaxTreeModel without_sessions;  // the bug: nothing gave it a source

  project.openFile(QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/h264.264"));
  auto* session = sessions.session(project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(
      ovt::app::testing::spin_until([&] { return session->state() != ovt::app::StreamSession::State::Indexing; }, 20s));
  REQUIRE(session->state() == ovt::app::StreamSession::State::Ready);
  with_sessions.set_stream_index(sessions.activeIndex());
  without_sessions.set_stream_index(sessions.activeIndex());

  const auto* units = session->index()->index().units();
  REQUIRE(units != nullptr);
  int sps = -1;
  for (flatbuffers::uoffset_t u = 0; u < units->size(); ++u) {
    REQUIRE(units->Get(u)->header() == nullptr);  // the wrapper removed every tree
    if (sps < 0 && units->Get(u)->type() == 7) {
      sps = static_cast<int>(u);
    }
  }
  REQUIRE(sps >= 0);

  without_sessions.set_unit_index(sps);
  CHECK(without_sessions.rowCount() == 0);
  QElapsedTimer clock;
  clock.start();
  with_sessions.set_unit_index(sps);
  CHECK(clock.elapsed() < 200);
  CHECK(with_sessions.rowCount() > 0);
  // The same tree the core gives for that unit: the node count equals the parser's.
  const std::vector<std::uint8_t> bytes =
      sps_syntax_of(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/h264.264");
  REQUIRE_FALSE(bytes.empty());
  QStringList expected;
  walk(*flatbuffers::GetRoot<fb::SyntaxNode>(bytes.data()), expected);
  CHECK(with_sessions.node_count() == expected.size());

  project.closeAll();  // after close the source reads nothing
  with_sessions.set_unit_index(-1);
  with_sessions.set_unit_index(sps);
  CHECK(with_sessions.rowCount() == 0);
}

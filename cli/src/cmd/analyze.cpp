// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt analyze` (chapter 12 §12.2.8, WI-2.521a and b). Flow: check the flags, open the stream and build its index, open
// one ovt_Analysis on the chosen (or default) plugin, turn the selectors into the decode indices to emit in `--order`,
// run ovt_analysis_range over each contiguous run of them, and stream every delivered record to the writer of the
// format as it arrives. Frames the host decodes on the way from the preceding RAP are not emitted (§12.2.8).
//
// The rules of chapter 12 §12.2.8 (spec pass 86, from #1289) that shape this command:
//  - --frame (repeatable), --range and --frames (alias of --range) are unioned; --all excludes them (CLI-0006); none
//    of the four is CLI-0006; an index past the last frame is CLI-0003.
//  - display order holds only the reorder window: a record waits while a frame shown before it has not arrived.
//  - --fields names CellGrid vectors (cells_w/cells_h always kept, unknown name CLI-0001); --fields and --no-* apply
//    to fb/json/csv and are CLI-0006 with yuview/aom-inspect; the record is rebuilt without the dropped members.
//  - text is a one-row-per-frame summary.
//  - fb: the envelope's record_count is the number of selected frames; a run that stops early writes fewer records.
//  - yuview and aom-inspect hold the selected records and hand them to write_yuview_csv in display order and to
//    write_aom_inspect_json in decode order, with the writers' own defaults (WI-2.521b).
//  - --validate appends the §6.9 violations to each record's diagnostics[] (exit 5 on an Error); with a stored input
//    instead of a stream nothing is decoded.
//  - --verify-with <id> (WI-2.521d, #1289): a second analysis handle on plugin <id> (not loaded or another codec:
//    CLI-0008, exit 6) and an ovt_verify_* handle over both. Frames are then driven through ovt_analysis_frame, not
//    ovt_analysis_range (the range callback may not call back into the handle): ovt_verify_frame runs before the
//    frame's record is fetched (a grid-cache hit), its VerifyFrame.diagnostics (VER-0001..0004) are appended to the
//    emitted record's diagnostics[], and the run exits 8 when any frame mismatched. The VerifyReport itself is
//    `ovt verify`'s output (WI-4.543), not this command's.
//  - --planes <stages> (WI-2.521c, #1289): the planes of the named stages go to --planes-dir (default
//    `<output>.planes/`) as tightly packed `{decode_index:06}_{stage}_{plane}.raw` files with a JSON sidecar, and the
//    emitted record's planes[] blob ids become those file names. The range callback may not call back into the handle,
//    so a run with --planes is driven frame by frame through ovt_analysis_frame, like --verify-with (SPEC-ASSUMPTION
//    comment at analyse_framewise).
// Spec rc126 (#1401): the stored inputs, the flags they exclude, aom-inspect on non-AV1 input, where violations
// go for yuview/aom-inspect/text and the Info lines CLI-0013/CLI-0014 (ruling 7999777031).

#include "cmd/analyze.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/analyze_input.h"
#include "cmd/probe.h"  // the §12.1.5 selector
#include "input_open.h"
#include "output/cell_csv.h"
#include "output/fb_json.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/planes_dir.h"
#include "output/text_writer.h"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/cxx/model/aom_inspect_json.hpp"
#include "ovt/cxx/model/verifier_options.hpp"
#include "ovt/cxx/model/yuview_csv.hpp"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/log.h"
#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr const char* kCommand = "ovt analyze";

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};
struct VerifyClose {
  void operator()(ovt_Verify* v) const noexcept { ovt_verify_close(v); }
};
struct JobFree {
  void operator()(ovt_Job* j) const noexcept {
    set_cancel_hook(nullptr, nullptr);
    ovt_job_free(j);
  }
};
struct BufferFree {
  ovt_Buffer b{nullptr, 0};
  BufferFree() = default;
  BufferFree(const BufferFree&) = delete;
  BufferFree& operator=(const BufferFree&) = delete;
  BufferFree(BufferFree&&) = delete;
  BufferFree& operator=(BufferFree&&) = delete;
  ~BufferFree() { ovt_buffer_free(&b); }
};

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

UsageIssue usage(std::string code, std::string message) {
  return UsageIssue{std::move(code), std::move(message), std::string(kCommand)};
}

UsageIssue exclusive(std::string_view a, std::string_view b) {
  return usage("CLI-0006", fmt::format("options {} and {} are mutually exclusive", a, b));
}

// The thread's last library error as a CLI diagnostic (ovt_last_error(), §12.3.3); nullopt when there is none.
std::optional<Diagnostic> last_error() {
  const ovt_Buffer last = ovt_last_error();
  if (last.data == nullptr || last.size == 0) {
    return std::nullopt;
  }
  flatbuffers::Verifier v(last.data, last.size);
  if (!v.VerifyBuffer<fb::Diagnostic>(nullptr)) {
    return std::nullopt;
  }
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(last.data);
  if (d->code() == nullptr || d->code()->empty()) {
    return std::nullopt;
  }
  Diagnostic out = make_diag(fb::EnumNameSeverity(d->severity()), d->code()->str(),
                             d->message() != nullptr ? d->message()->str() : d->code()->str());
  if (d->spec_ref() != nullptr) {
    out.spec_ref = d->spec_ref()->str();
  }
  return out;
}

// ---- the record filter of --fields and --no-* -------------------------------------------------------------------

using GridClear = void (*)(fb::CellGridT&);

// The CellGrid vectors --fields can name, in schema order (cells_w and cells_h are always kept).
const std::vector<std::pair<std::string_view, GridClear>>& grid_vectors() {
  static const std::vector<std::pair<std::string_view, GridClear>> kVectors = {
      {"block_id", [](fb::CellGridT& g) { g.block_id.clear(); }},
      {"partition_id", [](fb::CellGridT& g) { g.partition_id.clear(); }},
      {"pred", [](fb::CellGridT& g) { g.pred.clear(); }},
      {"qp", [](fb::CellGridT& g) { g.qp.clear(); }},
      {"intra_mode_y", [](fb::CellGridT& g) { g.intra_mode_y.clear(); }},
      {"intra_mode_c", [](fb::CellGridT& g) { g.intra_mode_c.clear(); }},
      {"mv0_x", [](fb::CellGridT& g) { g.mv0_x.clear(); }},
      {"mv0_y", [](fb::CellGridT& g) { g.mv0_y.clear(); }},
      {"mv1_x", [](fb::CellGridT& g) { g.mv1_x.clear(); }},
      {"mv1_y", [](fb::CellGridT& g) { g.mv1_y.clear(); }},
      {"ref0", [](fb::CellGridT& g) { g.ref0.clear(); }},
      {"ref1", [](fb::CellGridT& g) { g.ref1.clear(); }},
      {"tx_log2_w", [](fb::CellGridT& g) { g.tx_log2_w.clear(); }},
      {"tx_log2_h", [](fb::CellGridT& g) { g.tx_log2_h.clear(); }},
      {"tx_type", [](fb::CellGridT& g) { g.tx_type.clear(); }},
      {"cbf", [](fb::CellGridT& g) { g.cbf.clear(); }},
      {"bits_x8", [](fb::CellGridT& g) { g.bits_x8.clear(); }},
      {"deblock_bs_v", [](fb::CellGridT& g) { g.deblock_bs_v.clear(); }},
      {"deblock_bs_h", [](fb::CellGridT& g) { g.deblock_bs_h.clear(); }},
      {"filter_idx", [](fb::CellGridT& g) { g.filter_idx.clear(); }},
  };
  return kVectors;
}

struct Filter {
  std::vector<GridClear> drop_grid;  // the vectors --fields leaves out
  bool no_blocks = false;
  bool no_mvs = false;
  bool no_symbols = false;
  bool no_ext = false;
  // Verify mode (WI-2.521d): the verify handle decodes the reconstruction, so the record read afterwards is a
  // grid-cache hit that still lists those planes; the record keeps planes only when --planes asked for them.
  bool no_planes = false;

  [[nodiscard]] bool active() const noexcept {
    return !drop_grid.empty() || no_blocks || no_mvs || no_symbols || no_ext || no_planes;
  }
};

// --fields: comma lists (repeatable); every name a CellGrid vector of grid_vectors().
std::optional<UsageIssue> parse_fields(const std::vector<std::string>& lists, Filter& f) {
  if (lists.empty()) {
    return std::nullopt;
  }
  std::set<std::string_view> keep;
  for (const std::string& list : lists) {
    std::size_t pos = 0;
    while (pos <= list.size()) {
      const std::size_t comma = std::min(list.find(',', pos), list.size());
      const std::string_view name = std::string_view(list).substr(pos, comma - pos);
      if (name != "cells_w" && name != "cells_h") {
        const auto it = std::ranges::find(grid_vectors(), name, [](const auto& p) { return p.first; });
        if (it == grid_vectors().end()) {
          return usage("CLI-0001", fmt::format("option '--fields': unknown CellGrid vector '{}'", name));
        }
        keep.insert(it->first);
      }
      pos = comma + 1;
    }
  }
  for (const auto& [name, clear] : grid_vectors()) {
    if (!keep.contains(name)) {
      f.drop_grid.push_back(clear);
    }
  }
  return std::nullopt;
}

using DiagnosticTs = std::vector<std::unique_ptr<fb::DiagnosticT>>;

// The record as written: rebuilt without the filtered members (object API) and with the --validate findings appended
// to diagnostics[], size-prefixed for the fb stream. Rebuilt also without a change when `size_prefixed` is set, so
// that every fb record carries "OVTA" and the alignment of a size-prefixed buffer.
Bytes shape_record(std::span<const std::uint8_t> fa, const Filter& f, bool size_prefixed, DiagnosticTs extra = {}) {
  if (!f.active() && !size_prefixed && extra.empty()) {
    return {fa.begin(), fa.end()};
  }
  std::unique_ptr<fb::FrameAnalysisT> t(flatbuffers::GetRoot<fb::FrameAnalysis>(fa.data())->UnPack());
  std::ranges::move(extra, std::back_inserter(t->diagnostics));
  if (t->grid) {
    for (const GridClear clear : f.drop_grid) {
      clear(*t->grid);
    }
  }
  if (f.no_blocks) {
    t->blocks.clear();
  }
  if (f.no_mvs) {
    t->mvs.clear();
  }
  if (f.no_symbols) {
    t->symbols.clear();
    t->symbol_names.clear();
  }
  if (f.no_planes) {
    t->planes.clear();
  }
  if (f.no_ext) {
    for (const auto& b : t->blocks) {
      b->ext.clear();
      b->ext_type.clear();
    }
    t->filter_params.clear();
    t->filter_params_type.clear();
    if (t->frame) {
      t->frame->ref_state.clear();
      t->frame->ref_state_type.clear();
    }
  }
  flatbuffers::FlatBufferBuilder fbb;
  const auto root = fb::FrameAnalysis::Pack(fbb, t.get());
  if (size_prefixed) {
    fbb.FinishSizePrefixed(root, fb::FrameAnalysisIdentifier());
  } else {
    fbb.Finish(root, fb::FrameAnalysisIdentifier());
  }
  return {fbb.GetBufferPointer(), std::next(fbb.GetBufferPointer(), static_cast<std::ptrdiff_t>(fbb.GetSize()))};
}

// ---- the validated invocation ---------------------------------------------------------------------------------

struct Plan {
  Filter filter;
  CsvRows csv_rows = CsvRows::Cell;
  bool decode_order = false;
  std::vector<SelectorPart> parts;   // --range/--frames
  bool validate = false;             // --validate
  bool stored = false;               // --validate on a stored input (nothing is decoded)
  ovt::model::YuviewOptions yuview;  // --yuview-types, --yuview-poc-column; the writer's defaults otherwise
  PlaneStages planes;                // --planes: the stages to export, empty = none
  std::string planes_dir;            // --planes-dir or "<output>.planes"
};

// #1401 point 2: a stored input has no StreamIndex and decodes nothing, so the selectors and --plugin are CLI-0006.
std::optional<UsageIssue> check_stored(const AnalyzeArgs& a) {
  const std::array<std::pair<bool, std::string_view>, 5> flags = {
      {{!a.frame.empty(), "--frame"},
       {a.app->get_option("--range")->count() > 0, "--range"},
       {a.app->get_option("--frames")->count() > 0, "--frames"},
       {a.all, "--all"},
       {!a.plugin.empty(), "--plugin"}}};
  if (a.planes != "none" || !a.planes_dir.empty()) {
    return exclusive(a.planes != "none" ? "--planes" : "--planes-dir", "a stored input");
  }
  for (const auto& [on, flag] : flags) {
    if (on) {
      return exclusive(flag, "a stored input");
    }
  }
  return std::nullopt;
}

std::optional<UsageIssue> plan_yuview(const AnalyzeArgs& a, const Globals& g, Plan& p) {
  if (g.format != Format::Yuview && (!a.yuview_types.empty() || !a.yuview_poc_column.empty())) {
    return exclusive(a.yuview_types.empty() ? "--yuview-poc-column" : "--yuview-types",
                     fmt::format("--format {}", format_name(g.format)));
  }
  if (auto bad = parse_yuview_types(a.yuview_types, p.yuview.types)) {
    return usage("CLI-0001", fmt::format("option '--yuview-types': unknown statistics type '{}'", *bad));
  }
  p.yuview.poc_column_is_poc = a.yuview_poc_column == "poc";
  return std::nullopt;
}

// --planes <stages> and --planes-dir (WI-2.521c): a comma list of dump's stage names or `none`; without -o and without
// --planes-dir there is nowhere to put them (CLI-0006).
std::optional<UsageIssue> plan_planes(const AnalyzeArgs& a, const Globals& g, Plan& p) {
  std::size_t pos = 0;
  while (pos <= a.planes.size()) {
    const std::size_t comma = std::min(a.planes.find(',', pos), a.planes.size());
    const std::string_view name = std::string_view(a.planes).substr(pos, comma - pos);
    if (name != "none" && !add_plane_stage(p.planes, name)) {
      return usage("CLI-0001", fmt::format("option '--planes': unknown plane stage '{}'", name));
    }
    if (name == "none" && a.planes.size() != 4) {
      return usage("CLI-0001", "option '--planes': 'none' cannot be combined with a stage");
    }
    pos = comma + 1;
  }
  if (p.planes.empty()) {
    if (!a.planes_dir.empty()) {
      return usage("CLI-0006", "option --planes-dir needs --planes");
    }
    return std::nullopt;
  }
  if (a.planes_dir.empty() && g.output == "-") {
    return usage("CLI-0006", "option --planes needs -o or --planes-dir");
  }
  p.planes_dir = a.planes_dir.empty() ? g.output + ".planes" : a.planes_dir;
  return std::nullopt;
}

std::optional<UsageIssue> plan_selection(const AnalyzeArgs& a, Plan& p) {
  if (a.all && (!a.frame.empty() || !a.range.empty())) {
    // Name the selector given (#1289 point 2): --frames is the alias spelling of --range.
    const bool frames_alias = a.app->get_option("--frames")->count() > 0;
    return exclusive("--all", !a.frame.empty() ? "--frame" : frames_alias ? "--frames" : "--range");
  }
  if (!a.all && a.frame.empty() && a.range.empty()) {
    return usage("CLI-0006", "one of --frame, --range, --frames or --all is required");
  }
  for (const int n : a.frame) {
    if (n < 0) {
      return usage("CLI-0003", fmt::format("bad selector '{}': not a frame index", n));
    }
  }
  for (const std::string& s : a.range) {
    auto parts = parse_selector(s);
    if (!parts) {
      return usage("CLI-0003", fmt::format("bad selector '{}': not a frame selector", s));
    }
    p.parts.insert(p.parts.end(), parts->begin(), parts->end());
  }
  if (a.all) {
    p.parts.push_back(SelectorPart{});  // Kind::All
  }
  return std::nullopt;
}

std::optional<UsageIssue> make_plan(const AnalyzeArgs& a, const Globals& g, Plan& p) {
  p.decode_order = a.order == "decode" || a.include_hidden;
  if (a.include_hidden && a.order == "display" && a.app->get_option("--order")->count() > 0) {
    return exclusive("--include-hidden", "--order display");
  }
  p.validate = a.validate;
  p.stored = a.validate && is_stored_input(a.file);
  if (auto bad = p.stored ? check_stored(a) : plan_selection(a, p)) {
    return bad;
  }
  if (auto bad = plan_yuview(a, g, p)) {
    return bad;
  }
  const bool other_format = g.format == Format::Yuview || g.format == Format::AomInspect;
  const std::string_view fmt_name = format_name(g.format);
  if (other_format) {
    const std::array<std::pair<bool, std::string_view>, 5> filters = {{{!a.fields.empty(), "--fields"},
                                                                       {a.no_blocks, "--no-blocks"},
                                                                       {a.no_mvs, "--no-mvs"},
                                                                       {a.no_symbols, "--no-symbols"},
                                                                       {a.no_ext, "--no-ext"}}};
    for (const auto& [on, flag] : filters) {
      if (on) {
        return exclusive(flag, fmt::format("--format {}", fmt_name));
      }
    }
  }
  if (!a.csv_rows.empty()) {
    if (g.format != Format::Csv && g.format != Format::MvCsv) {
      return exclusive("--csv-rows", fmt::format("--format {}", fmt_name));
    }
    if (g.format == Format::MvCsv && a.csv_rows != "mv") {
      return exclusive("--csv-rows cell", "--format mv-csv");
    }
  }
  p.csv_rows = g.format == Format::MvCsv || a.csv_rows == "mv" ? CsvRows::Mv : CsvRows::Cell;
  if (auto bad = parse_fields(a.fields, p.filter)) {
    return bad;
  }
  p.filter.no_blocks = a.no_blocks;
  p.filter.no_mvs = a.no_mvs;
  p.filter.no_symbols = a.no_symbols;
  p.filter.no_ext = a.no_ext;
  if (auto bad = p.stored ? std::nullopt : plan_planes(a, g, p)) {
    return bad;
  }
  p.filter.no_planes = !a.verify_with.empty() && p.planes.empty();
  return std::nullopt;
}

// ---- input --------------------------------------------------------------------------------------------------

struct Opened {
  std::unique_ptr<ovt_File, FileClose> file;
  std::unique_ptr<ovt_Container, ContainerClose> container;
  std::unique_ptr<ovt_Stream, StreamClose> stream;
  std::unique_ptr<ovt_Job, JobFree> job;
  Bytes index;
  std::uint64_t file_size = 0;
};

Diagnostic input_failure(const std::string& path, ovt_status st) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not recognised"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  return make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason));
}

ovt_status open_input(const AnalyzeArgs& a, Opened& in) {
  ovt_File* f = nullptr;
  ovt_status st = ovt_file_open(a.file.c_str(), &f);
  in.file.reset(f);
  if (st == OVT_OK) {
    in.file_size = ovt_file_size(in.file.get());
    ovt_Container* c = nullptr;
    st = open_container(in.file.get(), &c);
    in.container.reset(c);
  }
  if (st == OVT_OK) {
    ovt_Stream* s = nullptr;
    st = ovt_stream_open(in.container.get(), a.track, &s);
    in.stream.reset(s);
  }
  if (st != OVT_OK) {
    return st;
  }
  ovt_Job* j = nullptr;
  if (const ovt_status jst = ovt_job_create(&j); jst != OVT_OK) {
    return jst;
  }
  in.job.reset(j);
  set_cancel_hook([](void* p) { ovt_job_cancel(static_cast<ovt_Job*>(p)); }, in.job.get());
  BufferFree b;
  st = ovt_stream_build_index(in.stream.get(), in.job.get(), &b.b);
  if (b.b.data != nullptr) {
    in.index.assign(b.b.data, std::next(b.b.data, static_cast<std::ptrdiff_t>(b.b.size)));
  }
  return st == OVT_OK && in.index.empty() ? OVT_E_CORRUPT : st;
}

// --plugin <id> / --verify-with <id> must name a loaded analysis plugin for the stream's codec (CLI-0008, exit 6);
// the message lists the loaded analysis plugins that take that codec, so that a plugin of another codec is "not
// found" for this stream and the list says what would work.
// §12.1.3 CLI-0008 row (#1573, reviewer C's ruling 8062879203, rc126): a loaded plugin of another codec takes
// CLI-0008 as well.
std::optional<Diagnostic> check_plugin(const std::string& id, fb::Codec codec) {
  BufferFree list;
  std::string installed;
  if (ovt_plugins_list(&list.b) == OVT_OK && list.b.data != nullptr) {
    const auto* pl = flatbuffers::GetRoot<fb::PluginList>(list.b.data);
    if (pl->plugins() != nullptr) {
      for (const fb::PluginInfo* p : *pl->plugins()) {
        if (p->id() == nullptr || p->kind() == nullptr || p->kind()->string_view() != "analysis" ||
            p->codec() != codec) {
          continue;
        }
        if (p->id()->string_view() == id) {
          return std::nullopt;
        }
        installed += (installed.empty() ? "" : ", ") + p->id()->str();
      }
    }
  }
  return make_diag("Error", "CLI-0008", fmt::format("plugin '{}' not found; installed: {}", id, installed));
}

// ---- selection ------------------------------------------------------------------------------------------------

struct Selection {
  std::vector<std::int32_t> emit;          // decode indices in output order
  std::vector<std::int32_t> display_of;    // per decode index: display index, -1 for a hidden frame
  std::vector<const fb::FrameInfo*> info;  // per decode index
};

// The decode index of every position of `--order` (display order lists the shown frames only), and per decode index
// its FrameInfo and display index.
std::vector<std::int32_t> ordered(const fb::StreamIndex& idx, bool decode_order, Selection& s) {
  const std::size_t n = idx.frames() == nullptr ? 0 : idx.frames()->size();
  s.display_of.assign(n, -1);
  s.info.resize(n);
  for (std::size_t d = 0; d < n; ++d) {
    s.info[d] = idx.frames()->Get(static_cast<flatbuffers::uoffset_t>(d));
  }
  std::vector<std::int32_t> order;
  if (idx.display_order() != nullptr) {
    for (const std::int32_t d : *idx.display_order()) {
      if (d >= 0 && static_cast<std::size_t>(d) < n) {
        s.display_of[static_cast<std::size_t>(d)] = static_cast<std::int32_t>(order.size());
        order.push_back(d);
      }
    }
  }
  if (decode_order) {
    order.resize(n);
    for (std::size_t d = 0; d < n; ++d) {
      order[d] = static_cast<std::int32_t>(d);
    }
  }
  return order;
}

std::optional<UsageIssue> select_frames(const fb::StreamIndex& idx, const AnalyzeArgs& a, const Plan& p, Selection& s) {
  const std::vector<std::int32_t> order = ordered(idx, p.decode_order, s);
  const std::uint64_t last = order.empty() ? 0 : order.size() - 1;
  const auto past = [&](std::uint64_t i, std::string_view sel) {
    return usage("CLI-0003", fmt::format("bad selector '{}': index {} > last frame {}", sel, i, last));
  };
  std::vector<bool> picked(order.size(), false);
  for (const int f : a.frame) {
    if (order.empty() || static_cast<std::uint64_t>(f) > last) {
      return past(static_cast<std::uint64_t>(f), "--frame");
    }
    picked[static_cast<std::size_t>(f)] = true;
  }
  for (const SelectorPart& part : p.parts) {
    if (part.kind == SelectorPart::Kind::Range && (order.empty() || part.first > last)) {
      return past(part.first, "--range");
    }
  }
  if (!p.parts.empty()) {
    for (std::size_t i = 0; i < order.size(); ++i) {
      const bool rap = s.info[static_cast<std::size_t>(order[i])]->is_rap();
      picked[i] = picked[i] || selected(p.parts, i, rap);
    }
  }
  for (std::size_t i = 0; i < order.size(); ++i) {
    if (picked[i]) {
      s.emit.push_back(order[i]);
    }
  }
  return std::nullopt;
}

// The decode-index spans to analyse: the runs of consecutive selected decode indices, ascending, with two runs merged
// when no RAP lies between them (the host would decode the same GOP prefix again for the second run; frames between
// them are decoded on the way and not emitted).
std::vector<std::pair<int, int>> runs_of(const std::vector<std::int32_t>& emit, const Selection& s) {
  std::vector<std::int32_t> sorted = emit;
  std::ranges::sort(sorted);
  std::vector<std::pair<int, int>> runs;
  for (const std::int32_t d : sorted) {
    if (!runs.empty() && runs.back().second + 1 == d) {
      runs.back().second = d;
    } else if (runs.empty() || runs.back().second != d) {
      runs.emplace_back(d, d);
    }
  }
  std::vector<std::pair<int, int>> merged;
  for (const auto& run : runs) {
    bool rap_between = merged.empty();
    for (int d = merged.empty() ? run.first : merged.back().second + 1; !rap_between && d <= run.first; ++d) {
      rap_between = s.info[static_cast<std::size_t>(d)]->is_rap();
    }
    if (rap_between) {
      merged.push_back(run);
    } else {
      merged.back().second = run.second;
    }
  }
  return merged;
}

// ---- writers --------------------------------------------------------------------------------------------------

class Sink {
 public:
  Sink() = default;
  Sink(const Sink&) = delete;
  Sink& operator=(const Sink&) = delete;
  Sink(Sink&&) = delete;
  Sink& operator=(Sink&&) = delete;
  virtual ~Sink() = default;
  // One emitted record (shaped per Plan::filter; size-prefixed for fb).
  virtual void frame(std::span<const std::uint8_t> record, std::int32_t decode_index, std::int32_t display_index) = 0;
  [[nodiscard]] virtual bool size_prefixed() const noexcept { return false; }
  // True once a write failed: the range stops (no point analysing frames that cannot be written).
  [[nodiscard]] virtual bool broken() const noexcept { return false; }
};

class FbSink : public Sink {
 public:
  explicit FbSink(FbStreamWriter& w) : w_(w) {}
  void frame(std::span<const std::uint8_t> record, std::int32_t /*decode*/, std::int32_t /*display*/) override {
    ok_ = w_.write_record(record) && ok_;
  }
  [[nodiscard]] bool size_prefixed() const noexcept override { return true; }
  [[nodiscard]] bool ok() const noexcept { return ok_; }
  [[nodiscard]] bool broken() const noexcept override { return !ok_; }

 private:
  FbStreamWriter& w_;
  bool ok_ = true;
};

class JsonSink : public Sink {
 public:
  explicit JsonSink(JsonWriter& w) : w_(w), printer_(FbSchema::Model) {}
  void frame(std::span<const std::uint8_t> record, std::int32_t /*decode*/, std::int32_t /*display*/) override {
    printer_.write_root(w_, record.data(), "ovt.fb.FrameAnalysis");
  }

 private:
  JsonWriter& w_;
  FbJson printer_;
};

class CsvSink : public Sink {
 public:
  explicit CsvSink(AnalysisCsvWriter& w) : w_(w) {}
  void frame(std::span<const std::uint8_t> record, std::int32_t decode_index, std::int32_t display_index) override {
    w_.frame(*flatbuffers::GetRoot<fb::FrameAnalysis>(record.data()), decode_index, display_index);
  }

 private:
  AnalysisCsvWriter& w_;
};

template <typename T>
std::string count_of(const flatbuffers::Vector<T>* v) {
  return std::to_string(v == nullptr ? 0 : v->size());
}

// §12.2.0 "text: yes (summary)" (#1289 point 8): one row per frame.
class TextSink : public Sink {
 public:
  TextSink() {
    for (const char* c : {"display_index", "decode_index", "type", "qp_base", "cells", "blocks", "mvs", "symbols",
                          "planes", "diagnostics"}) {
      const bool left = std::string_view(c) == "type" || std::string_view(c) == "cells";
      table_.add_column(c, left ? Align::Left : Align::Right);
    }
  }
  void frame(std::span<const std::uint8_t> record, std::int32_t decode_index, std::int32_t display_index) override {
    const auto* fa = flatbuffers::GetRoot<fb::FrameAnalysis>(record.data());
    const fb::FrameInfo* f = fa->frame();
    const fb::CellGrid* g = fa->grid();
    table_.add_row({std::to_string(display_index), std::to_string(decode_index),
                    f == nullptr ? std::string() : std::string(fb::EnumNameFrameType(f->type())),
                    f == nullptr ? std::string() : std::to_string(f->qp_base()),
                    g == nullptr ? std::string() : fmt::format("{}x{}", g->cells_w(), g->cells_h()),
                    count_of(fa->blocks()), count_of(fa->mvs()), count_of(fa->symbols()), count_of(fa->planes()),
                    count_of(fa->diagnostics())});
  }
  [[nodiscard]] bool write(std::FILE* out, bool color) const { return table_.write(out, color); }

 private:
  Table table_;
};

// yuview and aom-inspect: the writers take the whole set, so the records are held until the end (§12.2.8).
class CollectSink : public Sink {
 public:
  void frame(std::span<const std::uint8_t> record, std::int32_t decode_index, std::int32_t display_index) override {
    held_.push_back(Held{decode_index, display_index, Bytes(record.begin(), record.end())});
  }
  // The records in display order (hidden frames last, by decode index) or in decode order.
  [[nodiscard]] std::vector<const fb::FrameAnalysis*> roots(bool display_order) {
    std::ranges::sort(held_, [&](const Held& x, const Held& y) {
      if (display_order && (x.display < 0) != (y.display < 0)) {
        return y.display < 0;
      }
      return display_order && x.display >= 0 ? x.display < y.display : x.decode < y.decode;
    });
    std::vector<const fb::FrameAnalysis*> out;
    out.reserve(held_.size());
    for (const Held& h : held_) {
      out.push_back(flatbuffers::GetRoot<fb::FrameAnalysis>(h.bytes.data()));
    }
    return out;
  }

 private:
  struct Held {
    std::int32_t decode;
    std::int32_t display;
    Bytes bytes;
  };
  std::vector<Held> held_;
};

// ---- --validate -----------------------------------------------------------------------------------------------

Diagnostic to_cli(const fb::DiagnosticT& d) {
  Diagnostic out = make_diag(fb::EnumNameSeverity(d.severity), d.code, d.message);
  out.spec_ref = d.spec_ref;
  return out;
}

// The §6.9 findings of one record: Error/Fatal ones make the run exit 5; with `report` (yuview, aom-inspect and text,
// whose output does not carry diagnostics[]; #1401 point 7) each is also a run diagnostic.
struct Violations {
  bool report = false;
  bool error = false;
  std::vector<Diagnostic> run;
  void note(const Validation& v) {
    error = error || v.error;
    if (report) {
      for (const auto& d : v.found) {
        run.push_back(to_cli(*d));
      }
    }
  }
};

// ---- the analysis loop ----------------------------------------------------------------------------------------

struct Run {
  const Plan* plan = nullptr;
  const Selection* sel = nullptr;
  Sink* sink = nullptr;
  std::vector<bool> wanted;            // per decode index: emitted
  std::size_t next = 0;                // position in sel->emit of the next record to write
  std::map<std::int32_t, Bytes> held;  // the reorder window: records waiting for an earlier display index
  std::int32_t cur = 0;                // decode index of the next callback (decode order, first..last of the run)
  std::exception_ptr failure;          // an exception in the callback (stops the range); its message is read later
  const std::uint8_t* expected_hash = nullptr;  // --validate: the stream's source hash (32 bytes) or null
  Violations* violations = nullptr;             // --validate: non-null
};

void emit(Run& r, std::int32_t d, std::span<const std::uint8_t> rec) {
  r.sink->frame(rec, d, r.sel->display_of[static_cast<std::size_t>(d)]);
  ++r.next;
}

// After a run stopped early: the held records in --order, skipping the frames that never arrived.
void drain_held(Run& r) {
  for (; r.next < r.sel->emit.size(); ++r.next) {
    const auto it = r.held.find(r.sel->emit[r.next]);
    if (it != r.held.end()) {
      r.sink->frame(it->second, it->first, r.sel->display_of[static_cast<std::size_t>(it->first)]);
      r.held.erase(it);
    }
  }
}

void flush_held(Run& r) {
  while (r.next < r.sel->emit.size()) {
    const auto it = r.held.find(r.sel->emit[r.next]);
    if (it == r.held.end()) {
      return;
    }
    const Bytes rec = std::move(it->second);
    const std::int32_t d = it->first;
    r.held.erase(it);
    emit(r, d, rec);
  }
}

std::string failure_text(const std::exception_ptr& e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::exception& x) {
    return x.what();
  } catch (...) {
    return "unknown error";
  }
}

// One delivered record of decode index `d`: validated when --validate is on, shaped with the --validate findings and
// the `extra` (VER-*) diagnostics appended, then written now or held for an earlier --order position.
void deliver(Run& r, std::int32_t d, std::span<const std::uint8_t> raw, DiagnosticTs extra) {
  DiagnosticTs found;
  if (r.violations != nullptr) {
    Validation v = validate_record(raw, r.expected_hash);
    if (v.status != OVT_OK) {
      throw std::runtime_error(fmt::format("--validate of decode index {}: {}", d, ovt_status_string(v.status)));
    }
    r.violations->note(v);
    found = std::move(v.found);
  }
  std::ranges::move(extra, std::back_inserter(found));
  Bytes rec = shape_record(raw, r.plan->filter, r.sink->size_prefixed(), std::move(found));
  if (r.next < r.sel->emit.size() && r.sel->emit[r.next] == d) {
    emit(r, d, rec);
    flush_held(r);
  } else {
    r.held.emplace(d, std::move(rec));
  }
}

int on_frame(const ovt_Buffer* fa, void* user) noexcept {
  auto& r = *static_cast<Run*>(user);
  try {
    if (fa == nullptr || fa->data == nullptr) {
      return 0;
    }
    const std::int32_t d = r.cur++;  // ovt_analysis_range calls back once per decode index, in decode order
    if (static_cast<std::size_t>(d) >= r.wanted.size() || !r.wanted[static_cast<std::size_t>(d)]) {
      return 0;  // decoded on the way from the RAP, not emitted (§12.2.8)
    }
    deliver(r, d, std::span<const std::uint8_t>(fa->data, fa->size), {});
    return r.sink->broken() ? 1 : 0;
  } catch (...) {
    r.failure = std::current_exception();  // noexcept; the message is read after ovt_analysis_range returns
  }
  return 1;
}

struct LoopResult {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;
  bool mismatch = false;  // --verify-with: some VerifyFrame.ok was false (exit 8, §12.2.8)
};

Run start_run(const Plan& plan, const Selection& sel, Sink& sink, const std::uint8_t* expected_hash,
              Violations& violations) {
  Run r;
  r.plan = &plan;
  r.sel = &sel;
  r.sink = &sink;
  r.expected_hash = expected_hash;
  r.violations = plan.validate ? &violations : nullptr;
  r.wanted.assign(sel.display_of.size(), false);
  for (const std::int32_t d : sel.emit) {
    r.wanted[static_cast<std::size_t>(d)] = true;
  }
  return r;
}

// The one-frame VerifyReport of ovt_verify_frame(): the frame's VER-* Diagnostics and whether it matched. A report
// that does not verify or has no frame is nullopt: nothing that was not compared counts as verified. The core
// always writes exactly one frame (ovt_verify_frame(), §12.3.10), so no test reaches that branch.
struct Verdict {
  DiagnosticTs diagnostics;
  bool ok = false;
};

std::optional<Verdict> read_verdict(const ovt_Buffer& report) {
  flatbuffers::Verifier verifier(report.data, report.size);
  if (report.data == nullptr || !verifier.VerifyBuffer<fb::VerifyReport>(nullptr)) {
    return std::nullopt;
  }
  const auto* frames = flatbuffers::GetRoot<fb::VerifyReport>(report.data)->frames();
  if (frames == nullptr || frames->empty()) {
    return std::nullopt;
  }
  const fb::VerifyFrame* frame = frames->Get(0);
  Verdict v;
  v.ok = frame->ok();
  if (frame->diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *frame->diagnostics()) {
      v.diagnostics.emplace_back(d->UnPack());
    }
  }
  return v;
}

// The frame-by-frame drive of --verify-with (WI-2.521d) and --planes (WI-2.521c): the selected frames in ascending
// decode order (GOP-local on every handle), each verified (when `verify` is set) before its record is fetched, its
// planes written (when `planes` is set) before the record is delivered; the §12.2.8 streaming and --order rules are
// those of analyse().
// SPEC-ASSUMPTION(#1935): --planes cannot ride ovt_analysis_range: its callback may not call back into the handle and
// the planes of only the last 4 frames of a range stay resident afterwards, so a long run would lose them. The
// ovt_analysis_frame drive keeps the warm decoder (§7.5.3) and reads each frame's planes while they are resident.
struct Framewise {
  ovt_Verify* verify = nullptr;  // --verify-with, or null
  PlanesDir* planes = nullptr;   // --planes, or null
};

// One frame of the framewise drive: verified first when `fw.verify` is set, then analysed. False with `out` filled
// when the verdict is unreadable or a library call failed.
bool fetch_framewise(ovt_Analysis* an, const Framewise& fw, ovt_Job* job, std::int32_t d, std::uint32_t mask,
                     Verdict& verdict, BufferFree& fa, LoopResult& out) {
  BufferFree report;
  ovt_status st = fw.verify != nullptr ? ovt_verify_frame(fw.verify, d, job, &report.b) : OVT_OK;
  if (st == OVT_OK && fw.verify != nullptr) {
    std::optional<Verdict> read = read_verdict(report.b);
    if (!read) {  // fail closed: an unreadable verdict is an internal error, not a match
      out.code = ExitCode::Error;
      log_message(
          OVT_LOG_ERROR, "cli",
          fmt::format("ovt analyze --verify-with: no verdict for decode index {} (unreadable VerifyReport)", d));
      return false;
    }
    verdict = std::move(*read);
  }
  if (st == OVT_OK) {
    st = ovt_analysis_frame(an, d, mask, job, &fa.b);
  }
  if (st != OVT_OK) {
    out.code = from_status(st);
    if (auto diag = last_error()) {
      out.diagnostics.push_back(std::move(*diag));
    }
    return false;
  }
  return true;
}

// The planes of one fetched record to --planes-dir (when set), then the record to the sink. False with `out` filled
// when the planes cannot be written or --validate failed on the record.
bool deliver_framewise(Run& r, ovt_Analysis* an, const Framewise& fw, std::int32_t d, const BufferFree& fa,
                       Verdict& verdict, LoopResult& out) {
  try {
    std::span<const std::uint8_t> record(fa.b.data, fa.b.size);
    std::optional<Bytes> with_files;
    if (fw.planes != nullptr) {
      std::string why;
      with_files = fw.planes->export_frame(an, record, d, r.sel->display_of[static_cast<std::size_t>(d)], why);
      if (!with_files) {
        const bool read_failed = fw.planes->read_status() != OVT_OK;
        out.code = read_failed ? from_status(fw.planes->read_status()) : ExitCode::Io;
        out.diagnostics.push_back(make_diag("Error", read_failed ? "CLI-0009" : "CLI-0004", why));
        return false;
      }
      record = *with_files;
    }
    deliver(r, d, record, std::move(verdict.diagnostics));
  } catch (const std::exception& e) {  // a --validate failure of this record
    log_message(OVT_LOG_ERROR, "cli", fmt::format("ovt analyze: {}", e.what()));
    out.code = ExitCode::Error;
    return false;
  }
  return true;
}

LoopResult analyse_framewise(ovt_Analysis* an, const Framewise& fw, ovt_Job* job, const Plan& plan,
                             const Selection& sel, Sink& sink, const std::uint8_t* expected_hash,
                             Violations& violations) {
  Run r = start_run(plan, sel, sink, expected_hash, violations);
  LoopResult out;
  std::vector<std::int32_t> order = sel.emit;
  std::ranges::sort(order);
  const auto unique_end = std::ranges::unique(order);
  order.erase(unique_end.begin(), unique_end.end());
  for (const std::int32_t d : order) {
    Verdict verdict;
    verdict.ok = true;
    BufferFree fa;
    if (!fetch_framewise(an, fw, job, d, plan.planes.mask, verdict, fa, out)) {
      drain_held(r);
      return out;
    }
    out.mismatch = out.mismatch || !verdict.ok;
    if (!deliver_framewise(r, an, fw, d, fa, verdict, out)) {
      drain_held(r);
      return out;
    }
    if (sink.broken()) {
      out.code = ExitCode::Io;
      return out;
    }
  }
  flush_held(r);
  return out;
}

LoopResult analyse(ovt_Analysis* an, ovt_Job* job, const Plan& plan, const Selection& sel, Sink& sink,
                   const std::uint8_t* expected_hash, Violations& violations) {
  Run r = start_run(plan, sel, sink, expected_hash, violations);
  LoopResult out;
  for (const auto& [first, last] : runs_of(sel.emit, sel)) {
    r.cur = first;
    const ovt_status st = ovt_analysis_range(an, first, last, 0U, job, &on_frame, &r);
    if (sink.broken()) {
      out.code = ExitCode::Io;  // the caller reports CLI-0004 from the sink's state
      return out;
    }
    if (st != OVT_OK || r.failure) {
      drain_held(r);
    }
    if (r.failure) {
      log_message(OVT_LOG_ERROR, "cli", fmt::format("ovt analyze: {}", failure_text(r.failure)));
      out.code = ExitCode::Error;
      return out;
    }
    if (st != OVT_OK) {
      out.code = from_status(st);
      if (auto d = last_error()) {
        out.diagnostics.push_back(std::move(*d));
      }
      return out;
    }
  }
  flush_held(r);  // nothing should be left; a frame the plugin never delivered stays unwritten
  return out;
}

// ---- output ---------------------------------------------------------------------------------------------------

// §12.1.4: aom-inspect is only for AV1 (#1401 point 4, exit 2).
UsageIssue not_av1(std::string_view what) {
  return usage("CLI-0001", fmt::format("format aom-inspect is only for AV1; {}", what));
}

// The formats whose output carries each record's diagnostics[].
bool carries_diagnostics(Format f) {
  return f == Format::Fb || f == Format::Json || f == Format::Csv || f == Format::MvCsv;
}

// yuview and aom-inspect: the held records through the chapter 06 writers (display order, decode order).
LoopResult write_whole_set(const Globals& g, std::FILE* out, const Plan& plan, const fb::StreamIndex* idx,
                           const std::function<LoopResult(Sink&)>& drive, AnalyzeOutcome& o) {
  CollectSink sink;
  LoopResult res = drive(sink);
  std::ostringstream text;
  try {
    if (g.format == Format::Yuview) {
      const auto roots = sink.roots(true);
      ovt::model::write_yuview_csv(text, *idx, roots, plan.yuview);
    } else {
      const auto roots = sink.roots(false);
      ovt::model::write_aom_inspect_json(text, roots);
    }
  } catch (const std::exception& e) {
    log_message(OVT_LOG_ERROR, "cli", fmt::format("ovt analyze: {}", e.what()));
    if (res.code == ExitCode::Ok || res.code == ExitCode::Corrupt) {
      res.code = ExitCode::Error;
    }
    return res;
  }
  const std::string bytes = std::move(text).str();
  o.write_failed = std::fwrite(bytes.data(), 1, bytes.size(), out) != bytes.size() || std::fflush(out) != 0;
  return res;
}

// Writes the records `drive` delivers in the format of the run; `count` is the fb envelope's record_count.
LoopResult write_output(const Globals& g, std::FILE* out, Envelope& env, const Plan& plan, const fb::StreamIndex* idx,
                        std::uint32_t count, const std::function<LoopResult(Sink&)>& drive, AnalyzeOutcome& o) {
  LoopResult res;
  switch (g.format) {
    case Format::Fb: {
      FbStreamWriter w(out);
      const flatbuffers::DetachedBuffer rec = build_envelope_record(env, count);
      const bool head = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size()));
      FbSink sink(w);
      res = drive(sink);
      o.write_failed = !(w.finish() && head && sink.ok());
      break;
    }
    case Format::Json: {
      o.write_failed = !write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) {
        w.begin_array();
        JsonSink sink(w);
        res = drive(sink);
        w.end_array();
        env.diagnostics = res.diagnostics;  // read by write_json_envelope after the result
        env.status = res.code;
      });
      o.diagnostics_written = !o.write_failed;
      break;
    }
    case Format::Csv:
    case Format::MvCsv: {
      AnalysisCsvWriter w(out, plan.csv_rows);
      w.begin();
      CsvSink sink(w);
      res = drive(sink);
      o.write_failed = !w.finish();
      break;
    }
    case Format::Yuview:
    case Format::AomInspect:
      res = write_whole_set(g, out, plan, idx, drive, o);
      break;
    default: {
      TextSink sink;
      res = drive(sink);
      o.write_failed = !sink.write(out, g.color == ColorMode::Always);
      break;
    }
  }
  return res;
}

// ---- --validate on a stored input (#1401) -------------------------------------------------------------------

Diagnostic stored_error(const std::string& path, const std::string& why) {
  return make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, why));
}

// aom-inspect on stored records (#1401 point 7, D's review): records of more than one codec are a mixed input
// (exit 4), records of one codec other than AV1, or of a codec nothing decides, are a usage error (exit 2), and an AV1
// record without blocks[] cannot be written (exit 4). Records that do not verify are left to the validator.
// False with `o` filled when the records cannot be written as aom-inspect.
bool check_stored_codec(const std::string& path, const StoredInput& in, AnalyzeOutcome& o) {
  std::optional<fb::Codec> first;
  std::optional<std::size_t> blockless;
  for (std::size_t i = 0; i < in.records.size(); ++i) {
    const RecordCodec rc = record_codec(in.records[i]);
    if (rc.verified && first && rc.codec != *first) {
      o.code = ExitCode::Unsupported;
      o.diagnostics.push_back(stored_error(path, "records of more than one codec"));
      return false;
    }
    first = rc.verified ? rc.codec : first;
    blockless = rc.verified && !rc.has_blocks && !blockless ? i : blockless;
  }
  if (first && *first != fb::Codec::AV1) {
    o.usage = not_av1("the stored records are not AV1");
  } else if (blockless) {
    o.code = ExitCode::Unsupported;
    o.diagnostics.push_back(
        stored_error(path, fmt::format("record {} has no blocks[], which format aom-inspect needs", *blockless)));
  }
  return !o.usage && !blockless;
}

LoopResult validate_stored(const std::string& path, const Plan& plan, const StoredInput& in, Sink& sink,
                           Violations& viol) {
  LoopResult res;
  const std::uint8_t* hash = in.source_hash ? in.source_hash->data() : nullptr;
  for (const auto& rec : in.records) {
    Validation v = validate_record(rec, hash);
    if (v.status != OVT_OK) {
      res.diagnostics.push_back(
          make_diag("Error", "MDL-VAL-0001", fmt::format("--validate could not run: {}", ovt_status_string(v.status))));
      res.code = ExitCode::Error;
      continue;
    }
    flatbuffers::Verifier verifier(rec.data(), rec.size());
    if (!verifier.VerifyBuffer<fb::FrameAnalysis>(fb::FrameAnalysisIdentifier())) {
      viol.error = viol.error || v.error;  // a record that cannot be written: its findings go to the run (V-001)
      std::ranges::transform(v.found, std::back_inserter(res.diagnostics), [](const auto& d) { return to_cli(*d); });
      continue;
    }
    viol.note(v);
    const auto* fa = flatbuffers::GetRoot<fb::FrameAnalysis>(rec.data());
    const fb::FrameId* id = fa->frame() != nullptr ? fa->frame()->id() : nullptr;
    const Bytes shaped = shape_record(rec, plan.filter, sink.size_prefixed(), std::move(v.found));
    sink.frame(shaped, id != nullptr ? id->decode_index() : -1, id != nullptr ? id->display_index() : -1);
    if (sink.broken()) {
      res.code = ExitCode::Io;
      return res;
    }
  }
  std::ranges::move(viol.run, std::back_inserter(res.diagnostics));
  // #1401 points 1e and 7: what was checked is always said (CLI-0013 and CLI-0014, Info; registered by spec pass 93).
  res.diagnostics.push_back(
      make_diag("Info", "CLI-0013", fmt::format("validated {} record(s) from {}", in.records.size(), path)));
  if (hash == nullptr) {
    res.diagnostics.push_back(
        make_diag("Info", "CLI-0014", "source hash not checked: no StreamIndex for a stored input"));
  }
  const auto bad_member = [&](const std::string& bad) { return stored_error(path, bad); };
  std::ranges::transform(in.bad_members, std::back_inserter(res.diagnostics), bad_member);
  if (!in.bad_members.empty()) {
    res.code = ExitCode::Unsupported;  // #1401 1b: after validating the rest
  } else if (res.code == ExitCode::Ok && viol.error) {
    res.code = ExitCode::Corrupt;
  }
  return res;
}

AnalyzeOutcome run_stored(const AnalyzeArgs& args, const Globals& g, std::FILE* out, const Plan& plan) {
  AnalyzeOutcome o;
  StoredInput in;
  if (auto err = load_stored_input(args.file, in)) {
    o.code = err->code;
    o.diagnostics.push_back(stored_error(args.file, err->why));
    return o;
  }
  if (in.records.empty()) {  // #1401 1a: never an empty success
    o.code = ExitCode::Unsupported;
    o.diagnostics.push_back(stored_error(args.file, "no records"));
    std::ranges::transform(in.bad_members, std::back_inserter(o.diagnostics),
                           [&](const std::string& bad) { return stored_error(args.file, bad); });
    return o;
  }
  flatbuffers::Verifier v(in.index.data(), in.index.size(), ovt::model::verifier_options(in.index.size()));
  const fb::StreamIndex* idx = !in.index.empty() && v.VerifyBuffer<fb::StreamIndex>(nullptr)
                                   ? flatbuffers::GetRoot<fb::StreamIndex>(in.index.data())
                                   : nullptr;
  if (g.format == Format::Yuview && idx == nullptr) {
    o.usage = usage("CLI-0006", "option --format yuview needs a cache entry (index.fb) for a stored input");
    return o;
  }
  if (g.format == Format::AomInspect && !check_stored_codec(args.file, in, o)) {
    return o;
  }
  Envelope env;
  env.command = "analyze";
  std::error_code ec;
  const std::uint64_t size =
      std::filesystem::is_regular_file(args.file, ec) ? std::filesystem::file_size(args.file, ec) : 0;
  env.input = EnvelopeInput{args.file, ec ? 0 : size, {}};
  if (in.source_hash) {
    env.input->source_hash.assign(in.source_hash->begin(), in.source_hash->end());
  }
  Violations viol;
  viol.report = !carries_diagnostics(g.format);
  const auto drive = [&](Sink& sink) { return validate_stored(args.file, plan, in, sink, viol); };
  const LoopResult res = write_output(g, out, env, plan, idx, static_cast<std::uint32_t>(in.records.size()), drive, o);
  o.code = res.code;
  o.diagnostics = res.diagnostics;
  return o;
}

}  // namespace

void add_analyze_command(Cli& cli, AnalyzeArgs& args) {
  args.app = cli.app().add_subcommand(
      "analyze", "Block-level FrameAnalysis export (fb, json, csv, mv-csv, yuview, aom-inspect, text)");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file")->required();
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  a.add_option("--frame", args.frame, "Analyse this frame (display index; decode index with --order decode)")
      ->allow_extra_args(false);
  a.add_option("--range", args.range, "Frame selector (§12.1.5 grammar) to analyse and emit")->allow_extra_args(false);
  a.add_option("--frames", args.range, "Alias of --range")->allow_extra_args(false)->group("Aliases");
  a.add_flag("--all", args.all, "Every frame of the stream");
  cli.add_choice(a, "--order", args.order, "Frame index interpretation and output order", {"display", "decode"});
  a.add_flag("--include-hidden", args.include_hidden, "Alias of --order decode")->group("Aliases");
  a.add_option("--plugin", args.plugin, "Analysis plugin id (see `ovt plugins`); default: the codec's default");
  a.add_option("--fields", args.fields, "Comma list of CellGrid vectors to keep (qp,pred,mv0_x,...)")
      ->allow_extra_args(false);
  a.add_option("--grid", args.fields, "Alias of --fields")->allow_extra_args(false)->group("Aliases");
  a.add_flag("--no-blocks", args.no_blocks, "Drop blocks[]");
  a.add_flag("--no-mvs", args.no_mvs, "Drop mvs[]");
  a.add_flag("--no-symbols", args.no_symbols, "Drop symbols[] and symbol_names[]");
  a.add_flag("--no-ext", args.no_ext, "Drop the nested ext, filter_params and ref_state tables");
  for (const char* noop : {"--blocks", "--mvs", "--symbols", "--ext"}) {
    a.add_flag(noop, args.include_parts, "Accepted no-op (included by default)")->group("Aliases");
  }
  cli.add_choice(a, "--csv-rows", args.csv_rows, "Row kind of --format csv: cell or mv", {"cell", "mv"});
  a.add_option("--yuview-types", args.yuview_types, "Comma list of YUView statistics types (OVT_QP,OVT_MV0,...)")
      ->allow_extra_args(false);
  cli.add_choice(a, "--yuview-poc-column", args.yuview_poc_column, "Value of the YUView POC column",
                 {"display_index", "poc"});
  a.add_flag("--validate", args.validate,
             "Check every record against the chapter 06 rules; also on a stored .fa/.fa.zst/fb file or cache entry");
  a.add_option("--planes", args.planes,
               "Also export the planes of these stages (comma list as in `dump --stage`, or none) to --planes-dir");
  a.add_option("--planes-dir", args.planes_dir, "Target directory of --planes (default <output>.planes/)");
  a.add_option("--verify-with", args.verify_with,
               "Decode every emitted frame again with this plugin and compare (verify mode; exit 8 on a mismatch)");
}

// --verify-with (WI-2.521d): the oracle ovt_Analysis on the named plugin and the ovt_Verify handle over both.
struct VerifyHandles {
  std::unique_ptr<ovt_Analysis, AnalysisDeleter> oracle;  // closed after the verify handle (declared first)
  std::unique_ptr<ovt_Verify, VerifyClose> verify;
};

// Opens both handles, or fills `o` with the exit code and diagnostic of the failure and answers false. An oracle
// that is not loaded, or is loaded for another codec, is the §12.1.3 CLI-0008 plugin-unavailable exit (6) and its
// message lists the plugins that do take the stream's codec (check_plugin()). A verify handle that does not open
// is a library failure, reported with its own status and diagnostic.
bool open_verify(const std::string& plugin, ovt_Stream* stream, ovt_Analysis* primary, VerifyHandles& vh,
                 AnalyzeOutcome& o) {
  if (auto missing = check_plugin(plugin, static_cast<fb::Codec>(ovt_stream_codec(stream)))) {
    o.code = ExitCode::Plugin;
    o.diagnostics.push_back(std::move(*missing));
    return false;
  }
  ovt_Analysis* raw_oracle = nullptr;
  const ovt_status vst = ovt_analysis_open(stream, plugin.c_str(), &raw_oracle);
  vh.oracle.reset(raw_oracle);
  if (vst != OVT_OK) {
    o.code = from_status(vst);
    if (auto d = last_error()) {
      o.diagnostics.push_back(std::move(*d));
    } else {
      log_message(
          OVT_LOG_ERROR, "cli",
          fmt::format("ovt analyze --verify-with: plugin '{}' did not open: {}", plugin, ovt_status_string(vst)));
    }
    return false;
  }
  ovt_Verify* raw_verify = nullptr;
  const ovt_status hst = ovt_verify_open(primary, vh.oracle.get(), nullptr, &raw_verify);
  vh.verify.reset(raw_verify);
  if (hst != OVT_OK) {
    o.code = from_status(hst);
    if (auto d = last_error()) {
      o.diagnostics.push_back(std::move(*d));
    } else {
      log_message(OVT_LOG_ERROR, "cli",
                  fmt::format("ovt analyze --verify-with: verify handle not opened for '{}': {}", plugin,
                              ovt_status_string(hst)));
    }
    return false;
  }
  return true;
}

// Opens the analysis handle on --plugin (or the codec's default), or fills `o` with the failure and answers null.
std::unique_ptr<ovt_Analysis, AnalysisDeleter> open_primary(const std::string& plugin, ovt_Stream* stream,
                                                            AnalyzeOutcome& o) {
  if (!plugin.empty()) {
    if (auto missing = check_plugin(plugin, static_cast<fb::Codec>(ovt_stream_codec(stream)))) {
      o.code = ExitCode::Plugin;
      o.diagnostics.push_back(std::move(*missing));
      return nullptr;
    }
  }
  ovt_Analysis* raw = nullptr;
  const ovt_status ost = ovt_analysis_open(stream, plugin.empty() ? nullptr : plugin.c_str(), &raw);
  std::unique_ptr<ovt_Analysis, AnalysisDeleter> an(raw);
  if (ost != OVT_OK) {
    o.code = ost == OVT_E_INVALID_ARG ? ExitCode::Plugin : from_status(ost);
    if (auto d = last_error()) {
      o.diagnostics.push_back(std::move(*d));
    } else {
      o.diagnostics.push_back(
          make_diag("Error", "DEC-PLUGIN-0001",
                    fmt::format("no analysis plugin for the stream's codec: {}", ovt_status_string(ost))));
    }
    return nullptr;
  }
  return an;
}

// The run's exit code once the records are written: a verify mismatch (8) or a --validate Error (5) on an
// otherwise successful run (§12.2.8: the records are still written in both cases).
// §12.1.3 (#1573, reviewer C's ruling 8062879203, rc126): 8 wins over 5 when a run has both; the "first error"
// rule covers only the aborting codes 3–7.
ExitCode final_code(const LoopResult& res, const Violations& viol) {
  if (res.code != ExitCode::Ok) {
    return res.code;
  }
  if (res.mismatch) {
    return ExitCode::Mismatch;
  }
  return viol.error ? ExitCode::Corrupt : ExitCode::Ok;
}

AnalyzeOutcome run_analyze(const AnalyzeArgs& args, const Globals& g, std::FILE* out) {
  AnalyzeOutcome o;
  Plan plan;
  if (auto bad = make_plan(args, g, plan)) {
    o.usage = std::move(bad);
    return o;
  }
  if (plan.stored) {
    return run_stored(args, g, out, plan);
  }
  Opened in;
  if (const ovt_status st = open_input(args, in); st != OVT_OK) {
    o.code = from_status(st);
    o.diagnostics.push_back(input_failure(args.file, st));
    return o;
  }
  const auto* idx = flatbuffers::GetRoot<fb::StreamIndex>(in.index.data());
  if (g.format == Format::AomInspect) {
    if (const auto codec = static_cast<fb::Codec>(ovt_stream_codec(in.stream.get())); codec != fb::Codec::AV1) {
      o.usage = not_av1(fmt::format("the stream is {}", fb::EnumNameCodec(codec)));
      return o;
    }
  }
  Selection sel;
  if (auto bad = select_frames(*idx, args, plan, sel)) {
    o.usage = std::move(bad);
    return o;
  }

  apply_plugin_search_path(g);
  static_cast<void>(ovt_plugins_scan());
  const std::unique_ptr<ovt_Analysis, AnalysisDeleter> an = open_primary(args.plugin, in.stream.get(), o);
  if (an == nullptr) {
    return o;
  }

  // --verify-with (WI-2.521d): the oracle handle on the named plugin and the verify handle over both.
  VerifyHandles vh;
  if (!args.verify_with.empty() && !open_verify(args.verify_with, in.stream.get(), an.get(), vh, o)) {
    return o;
  }

  Envelope env;
  env.command = "analyze";
  env.input = EnvelopeInput{args.file, in.file_size, {}};
  const std::uint8_t* hash = nullptr;
  if (idx->source_hash() != nullptr) {
    env.input->source_hash.assign(idx->source_hash()->begin(), idx->source_hash()->end());
    hash = idx->source_hash()->size() == 32 ? idx->source_hash()->data() : nullptr;
  }
  Violations viol;
  viol.report = !carries_diagnostics(g.format);
  std::optional<PlanesDir> planes_dir;
  Framewise framewise{vh.verify.get(), nullptr};
  if (!plan.planes.empty()) {
    planes_dir.emplace(plan.planes_dir, plan.planes);
    framewise.planes = &*planes_dir;
  }
  const auto drive = [&](Sink& sink) {
    LoopResult res = framewise.verify != nullptr || framewise.planes != nullptr
                         ? analyse_framewise(an.get(), framewise, in.job.get(), plan, sel, sink, hash, viol)
                         : analyse(an.get(), in.job.get(), plan, sel, sink, hash, viol);
    std::ranges::move(viol.run, std::back_inserter(res.diagnostics));
    res.code = final_code(res, viol);
    return res;
  };
  const LoopResult res = write_output(g, out, env, plan, idx, static_cast<std::uint32_t>(sel.emit.size()), drive, o);
  o.code = res.code;
  o.diagnostics = res.diagnostics;
  return o;
}

}  // namespace ovt::cli::cmd

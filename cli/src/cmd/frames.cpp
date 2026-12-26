// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt frames` (chapter 12 §12.2.5, WI-1.506). The StreamIndex comes from load_index() of `ovt index` (cache or
// build); the frames are listed in `--order` (display order lists the shown frames, decode order every frame, hidden
// AV1 frames included with `display_index` -1) and cut by `--frames`, whose indices count positions in that order.
//
// csv and text print one row per frame through a column registry (name -> extractor); `--columns` picks and orders
// them, `--refs` appends declared_refs and dpb_after (`|`-joined decode indices) and `--stats` appends cum_bytes and
// bitrate_window_bps. json and fb carry the FrameInfo records themselves: with `--refs` off declared_refs and
// dpb_after are left out of them (the same switch as for the table); `--columns` and `--stats` are csv/text only.
//
// Chapter 12 §12.2.5 (#1212): the fb records are size-prefixed FrameInfo tables with the identifier "OVTF"; `bit_depth`
// is bit_depth_luma, `first_unit_offset` the file offset of the frame's first unit; `cum_bytes` is the running sum in
// decode order over the whole stream, whatever `--order` and `--frames` say; `bitrate_window_bps` is 8 * (bytes of
// every frame whose pts lies in (pts - 1 s, pts]), hidden frames counted at their own pts; `--columns` and `--stats`
// with json or fb are CLI-0006.

#include "cmd/frames.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <numeric>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/probe.h"  // the §12.1.5 selector
#include "output/csv_writer.h"
#include "output/fb_json.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/cxx/model/frame_rate.hpp"
#include "ovt/log.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

constexpr std::string_view kCommand = "ovt frames";

// What a column extractor sees: the frame, its place in the output and the running values of --stats.
struct Row {
  const fb::FrameInfo* f = nullptr;
  const fb::StreamIndex* idx = nullptr;
  std::uint64_t cum_bytes = 0;
  std::optional<double> window_bps;
  bool frame_count_base = false;  // the index carries SYN-GEN-0104: 1/1 is timed at the assumed rate (#1539)
};

struct Column {
  std::string_view name;
  bool numeric = true;  // right-aligned in `text`
  std::function<std::string(const Row&)> value;
};

std::string join_refs(const flatbuffers::Vector<std::int32_t>* v) {
  std::string s;
  if (v != nullptr) {
    for (const std::int32_t r : *v) {
      s += (s.empty() ? "" : "|") + std::to_string(r);
    }
  }
  return s;
}

std::string bool01(bool b) {
  return std::string(CsvWriter::boolean(b));
}

// Seconds of the frame's pts; the frame-count base (1/1 with SYN-GEN-0104) is timed at the assumed rate of chapter 06
// §6.2.6 (#1539).
std::optional<double> time_s(const fb::FrameInfo& f, bool frame_count_base) {
  if (f.timebase_num() <= 0 || f.timebase_den() <= 0) {
    return std::nullopt;
  }
  const model::TimeBase tb = model::effective_time_base(frame_count_base, f.timebase_num(), f.timebase_den());
  return static_cast<double>(f.pts()) * static_cast<double>(tb.num) / static_cast<double>(tb.den);
}

std::string first_unit_offset(const Row& r) {
  if (r.f->units() == nullptr || r.f->units()->empty() || r.idx->units() == nullptr) {
    return "";
  }
  const std::uint32_t u = r.f->units()->Get(0);
  if (u >= r.idx->units()->size() || r.idx->units()->Get(u)->file_span() == nullptr) {
    return "";
  }
  return std::to_string(r.idx->units()->Get(u)->file_span()->offset());
}

std::string rect_w(const fb::Rect* r) {
  return r == nullptr ? "0" : std::to_string(r->w());
}
std::string rect_h(const fb::Rect* r) {
  return r == nullptr ? "0" : std::to_string(r->h());
}

// §12.2.5 column list, in header order; the --refs and --stats columns follow the base ones.
const std::vector<Column>& registry() {
  static const std::vector<Column> kColumns = {
      {"display_index", true,
       [](const Row& r) { return std::to_string(r.f->id() == nullptr ? -1 : r.f->id()->display_index()); }},
      {"decode_index", true,
       [](const Row& r) { return std::to_string(r.f->id() == nullptr ? -1 : r.f->id()->decode_index()); }},
      {"type", false, [](const Row& r) { return std::string(fb::EnumNameFrameType(r.f->type())); }},
      {"shown", true, [](const Row& r) { return bool01(r.f->shown()); }},
      {"is_rap", true, [](const Row& r) { return bool01(r.f->is_rap()); }},
      {"structure", false, [](const Row& r) { return std::string(fb::EnumNamePictureStructure(r.f->structure())); }},
      {"temporal_id", true, [](const Row& r) { return std::to_string(r.f->temporal_id()); }},
      {"layer_id", true, [](const Row& r) { return std::to_string(r.f->layer_id()); }},
      {"poc", true, [](const Row& r) { return std::to_string(r.f->poc()); }},
      {"pts", true, [](const Row& r) { return std::to_string(r.f->pts()); }},
      {"dts", true, [](const Row& r) { return std::to_string(r.f->dts()); }},
      {"time_s", true,
       [](const Row& r) {
         const auto t = time_s(*r.f, r.frame_count_base);
         return t ? CsvWriter::number(*t) : std::string();
       }},
      {"size_bytes", true, [](const Row& r) { return std::to_string(r.f->size_bytes()); }},
      {"unit_count", true,
       [](const Row& r) { return std::to_string(r.f->units() == nullptr ? 0 : r.f->units()->size()); }},
      {"qp_base", true, [](const Row& r) { return std::to_string(r.f->qp_base()); }},
      {"coded_w", true, [](const Row& r) { return rect_w(r.f->coded_size()); }},
      {"coded_h", true, [](const Row& r) { return rect_h(r.f->coded_size()); }},
      {"crop_w", true, [](const Row& r) { return rect_w(r.f->crop()); }},
      {"crop_h", true, [](const Row& r) { return rect_h(r.f->crop()); }},
      {"bit_depth", true, [](const Row& r) { return std::to_string(r.f->bit_depth_luma()); }},
      {"chroma_format", true, [](const Row& r) { return std::to_string(r.f->chroma_format()); }},
      {"first_unit_offset", true, [](const Row& r) { return first_unit_offset(r); }},
  };
  return kColumns;
}

const std::vector<Column>& refs_columns() {
  static const std::vector<Column> kColumns = {
      {"declared_refs", false, [](const Row& r) { return join_refs(r.f->declared_refs()); }},
      {"dpb_after", false, [](const Row& r) { return join_refs(r.f->dpb_after()); }},
  };
  return kColumns;
}

const std::vector<Column>& stats_columns() {
  static const std::vector<Column> kColumns = {
      {"cum_bytes", true, [](const Row& r) { return std::to_string(r.cum_bytes); }},
      {"bitrate_window_bps", true,
       [](const Row& r) { return r.window_bps ? CsvWriter::number(*r.window_bps) : std::string(); }},
  };
  return kColumns;
}

UsageIssue usage(std::string code, std::string message) {
  return UsageIssue{std::move(code), std::move(message), std::string(kCommand)};
}

// The columns of the table: --columns in the order given, else the base columns followed by --refs and --stats ones.
std::optional<UsageIssue> pick_columns(const FramesArgs& a, std::vector<const Column*>& out) {
  std::vector<const Column*> all;
  for (const auto* list : {&registry(), &refs_columns(), &stats_columns()}) {
    for (const Column& c : *list) {
      all.push_back(&c);
    }
  }
  if (!a.columns.empty()) {
    std::size_t pos = 0;
    while (pos <= a.columns.size()) {
      const std::size_t comma = std::min(a.columns.find(',', pos), a.columns.size());
      const std::string_view name = std::string_view(a.columns).substr(pos, comma - pos);
      const auto it = std::ranges::find(all, name, [](const Column* c) { return c->name; });
      if (it == all.end()) {
        return usage("CLI-0001", fmt::format("--columns: unknown column '{}'", name));
      }
      out.push_back(*it);
      pos = comma + 1;
    }
    return std::nullopt;
  }
  for (const Column& c : registry()) {
    out.push_back(&c);
  }
  if (a.refs) {
    for (const Column& c : refs_columns()) {
      out.push_back(&c);
    }
  }
  if (a.stats) {
    for (const Column& c : stats_columns()) {
      out.push_back(&c);
    }
  }
  return std::nullopt;
}

// --columns and --stats are csv/text options (#1212).
std::optional<UsageIssue> check_args(const FramesArgs& a, const Globals& g) {
  if (g.format != Format::Json && g.format != Format::Fb) {
    return std::nullopt;
  }
  for (const auto& [on, flag] : {std::pair{!a.columns.empty(), "--columns"}, std::pair{a.stats, "--stats"}}) {
    if (on) {
      return usage("CLI-0006", fmt::format("options {} and --format {} are mutually exclusive", flag,
                                           g.format == Format::Json ? "json" : "fb"));
    }
  }
  return std::nullopt;
}

// The frames in `--order` as decode indices: the display slots (shown frames), or every frame.
std::vector<std::uint32_t> ordered(const fb::StreamIndex& idx, bool decode) {
  std::vector<std::uint32_t> v;
  const std::size_t n = idx.frames() == nullptr ? 0 : idx.frames()->size();
  if (decode) {
    v.resize(n);
    std::iota(v.begin(), v.end(), 0U);
    return v;
  }
  if (idx.display_order() != nullptr) {
    for (const std::int32_t d : *idx.display_order()) {
      if (d >= 0 && static_cast<std::size_t>(d) < n) {
        v.push_back(static_cast<std::uint32_t>(d));
      }
    }
  }
  return v;
}

// bitrate_window_bps per decode index: 8 * bytes of the frames with pts in (pts - 1 s, pts]. A frame without a time
// base or a valid pts has none and takes part in no window. The frame-count base is timed at the assumed rate.
std::vector<std::optional<double>> window_rates(const fb::StreamIndex& idx) {
  const bool counted = model::has_frame_count_base(idx);
  const std::size_t n = idx.frames() == nullptr ? 0 : idx.frames()->size();
  std::vector<std::optional<double>> rate(n);
  std::vector<std::uint32_t> by_pts;
  for (std::uint32_t i = 0; i < n; ++i) {
    const fb::FrameInfo& f = *idx.frames()->Get(i);
    if (f.timebase_num() > 0 && f.timebase_den() > 0 && f.pts() >= 0) {
      by_pts.push_back(i);
    }
  }
  std::ranges::stable_sort(by_pts, {}, [&idx](std::uint32_t i) { return idx.frames()->Get(i)->pts(); });
  std::uint64_t sum = 0;
  std::size_t lo = 0;
  std::size_t hi = 0;
  while (hi < by_pts.size()) {
    // Frames sharing a pts (hidden AV1 frames) share one window and one rate: take the whole group in first.
    const fb::FrameInfo& cur = *idx.frames()->Get(by_pts[hi]);
    std::size_t end = hi;
    while (end < by_pts.size() && idx.frames()->Get(by_pts[end])->pts() == cur.pts()) {
      sum += idx.frames()->Get(by_pts[end])->size_bytes();
      ++end;
    }
    // A frame leaves the window when it is a full second or more behind: (pts - p) * num >= den.
    const model::TimeBase tb = model::effective_time_base(counted, cur.timebase_num(), cur.timebase_den());
    while (lo < hi) {
      const auto behind = static_cast<long double>(cur.pts() - idx.frames()->Get(by_pts[lo])->pts());
      if (behind * static_cast<long double>(tb.num) < static_cast<long double>(tb.den)) {
        break;
      }
      sum -= idx.frames()->Get(by_pts[lo])->size_bytes();
      ++lo;
    }
    for (; hi < end; ++hi) {
      rate[by_pts[hi]] = static_cast<double>(sum) * 8.0;
    }
  }
  return rate;
}

// --frames over positions in the output order; an index past the last frame is CLI-0003.
std::optional<UsageIssue> select(const FramesArgs& a, const std::vector<std::uint32_t>& order,
                                 const fb::StreamIndex& idx, std::vector<std::uint32_t>& out) {
  std::vector<SelectorPart> parts;
  for (const std::string& s : a.frames) {
    auto p = parse_selector(s);
    if (!p) {
      return usage("CLI-0003", fmt::format("bad selector '{}': not a frame selector", s));
    }
    parts.insert(parts.end(), p->begin(), p->end());
  }
  const std::uint64_t last = order.empty() ? 0 : order.size() - 1;
  for (const SelectorPart& part : parts) {
    if (part.kind == SelectorPart::Kind::Range && (order.empty() || part.first > last)) {
      return usage("CLI-0003", fmt::format("bad selector '--frames': index {} > last frame {}", part.first, last));
    }
  }
  for (std::uint64_t i = 0; i < order.size(); ++i) {
    if (parts.empty() || selected(parts, i, idx.frames()->Get(order[i])->is_rap())) {
      out.push_back(order[i]);
    }
  }
  return std::nullopt;
}

// The rows of the selected frames, with the running values over the whole stream.
std::vector<Row> rows_of(const fb::StreamIndex& idx, const std::vector<std::uint32_t>& picked) {
  const std::vector<std::optional<double>> rates = window_rates(idx);
  std::vector<std::uint64_t> cum(idx.frames() == nullptr ? 0 : idx.frames()->size(), 0);
  std::uint64_t running = 0;
  for (std::uint32_t d = 0; d < cum.size(); ++d) {  // decode order, whatever --order and --frames say (#1212)
    running += idx.frames()->Get(d)->size_bytes();
    cum[d] = running;
  }
  const bool counted = model::has_frame_count_base(idx);
  std::vector<Row> rows;
  rows.reserve(picked.size());
  for (const std::uint32_t d : picked) {
    rows.push_back(Row{idx.frames()->Get(d), &idx, cum[d], rates[d], counted});
  }
  return rows;
}

// ---- output ------------------------------------------------------------------------------------------------

bool write_csv(std::FILE* out, const std::vector<const Column*>& cols, const std::vector<Row>& rows) {
  CsvWriter w(out);
  std::vector<std::string> head;
  head.reserve(cols.size());
  for (const Column* c : cols) {
    head.emplace_back(CsvWriter::field(c->name));
  }
  w.row(head);
  for (const Row& r : rows) {
    std::vector<std::string> fields;
    fields.reserve(cols.size());
    for (const Column* c : cols) {
      fields.push_back(CsvWriter::field(c->value(r)));
    }
    w.row(fields);
  }
  return w.finish();
}

bool write_text(std::FILE* out, const std::vector<const Column*>& cols, const std::vector<Row>& rows, bool color) {
  Table t;
  for (const Column* c : cols) {
    t.add_column(std::string(c->name), c->numeric ? Align::Right : Align::Left);
  }
  for (const Row& r : rows) {
    std::vector<std::string> cells;
    cells.reserve(cols.size());
    for (const Column* c : cols) {
      cells.push_back(c->value(r));
    }
    t.add_row(std::move(cells));
  }
  return t.write(out, color);
}

bool write_json_result(std::FILE* out, bool pretty, const Envelope& env, const FramesArgs& a,
                       const std::vector<Row>& rows) {
  const FieldFilter keep = [&a](std::string_view type, std::string_view field) {
    return type != "ovt.fb.FrameInfo" || a.refs || (field != "declared_refs" && field != "dpb_after");
  };
  return write_json_envelope(out, pretty, env, [&](JsonWriter& w) {
    w.begin_array();
    const FbJson printer(FbSchema::Model, {}, keep);
    for (const Row& r : rows) {
      printer.write(w, r.f, "ovt.fb.FrameInfo");
    }
    w.end_array();
  });
}

flatbuffers::DetachedBuffer record_of(const fb::FrameInfo& f, bool refs) {
  std::unique_ptr<fb::FrameInfoT> t(f.UnPack());
  if (!refs) {
    t->declared_refs.clear();
    t->dpb_after.clear();
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(fb::FrameInfo::Pack(fbb, t.get()), "OVTF");
  return fbb.Release();
}

bool write_fb(std::FILE* out, const Envelope& env, const FramesArgs& a, const std::vector<Row>& rows) {
  FbStreamWriter w(out);
  const flatbuffers::DetachedBuffer rec = build_envelope_record(env, static_cast<std::uint32_t>(rows.size()));
  bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size()));
  for (const Row& r : rows) {
    const flatbuffers::DetachedBuffer f = record_of(*r.f, a.refs);
    ok = ok && w.write_record(std::span<const std::uint8_t>(f.data(), f.size()));
  }
  return w.finish() && ok;
}

}  // namespace

void add_frames_command(Cli& cli, FramesArgs& args) {
  args.app = cli.app().add_subcommand("frames", "Per-frame table of the StreamIndex (csv, text, json, fb)");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file")->required();
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  a.add_option("--frames", args.frames, "Frame selector (§12.1.5 grammar; indices of --order), repeatable")
      ->allow_extra_args(false);
  cli.add_choice(a, "--order", args.order, "Output order (decode also lists hidden AV1 frames)", {"display", "decode"});
  a.add_option("--columns", args.columns, "Comma list of columns, in output order (csv, text)");
  a.add_flag("--stats", args.stats, "Append cum_bytes and bitrate_window_bps (sliding 1 s window by pts)");
  a.add_flag("--refs", args.refs, "Include declared_refs and dpb_after (`|`-joined in csv)");
}

FramesOutcome run_frames(const FramesArgs& args, const Globals& g, std::FILE* out, IndexStderr err) {
  FramesOutcome o;
  std::vector<const Column*> cols;
  if (auto bad = check_args(args, g)) {
    o.usage = std::move(bad);
    return o;
  }
  if (auto bad = pick_columns(args, cols)) {
    o.usage = std::move(bad);
    return o;
  }
  IndexOutcome io;
  LoadedIndex li;
  const bool loaded = load_index(args.file, args.track, false, g, err, li, io);
  o.code = io.code;
  o.diagnostics = std::move(io.diagnostics);
  if (!loaded) {
    return o;
  }
  const fb::StreamIndex& idx = *flatbuffers::GetRoot<fb::StreamIndex>(li.bytes.data());
  const std::vector<std::uint32_t> order = ordered(idx, args.order == "decode");
  std::vector<std::uint32_t> picked;
  if (auto bad = select(args, order, idx, picked)) {
    o.usage = std::move(bad);
    return o;
  }

  const std::vector<Row> rows = rows_of(idx, picked);

  Envelope env;
  env.command = "frames";
  env.input = EnvelopeInput{args.file, li.file_size, {}};
  if (idx.source_hash() != nullptr) {
    env.input->source_hash.assign(idx.source_hash()->begin(), idx.source_hash()->end());
  }
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  if (g.time) {
    env.timing = Timing{{{"index_ms", li.index_ms}}, li.cache_hit};
  }
  switch (g.format) {
    case Format::Json:
      o.write_failed = !write_json_result(out, g.pretty, env, args, rows);
      break;
    case Format::Fb:
      o.write_failed = !write_fb(out, env, args, rows);
      break;
    case Format::Csv:
      o.write_failed = !write_csv(out, cols, rows);
      break;
    default:
      o.write_failed = !write_text(out, cols, rows, g.color == ColorMode::Always);
      break;
  }
  if (env.timing && g.format != Format::Json) {
    std::string line =
        fmt::format("timing: index_ms={:.1f} cache_hit={}\n", li.index_ms, li.cache_hit ? "true" : "false");
    static_cast<void>(std::fwrite(line.data(), 1, line.size(), err.err));
  }
  if (g.format == Format::Json || g.format == Format::Fb) {
    o.diagnostics = std::move(env.diagnostics);
  }
  return o;
}

}  // namespace ovt::cli::cmd

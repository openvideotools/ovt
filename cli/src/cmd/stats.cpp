// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt stats` (chapter 12 §12.2.20, WI-2.524b). The input is opened and indexed as for `ovt dump`; `--frames` picks
// positions in `--order` (display order lists the shown frames, decode order every frame, §12.1.5), and one
// ovt_analysis_range() call over the decode span of the selection feeds the selected frames to the core
// StatsAggregator / ToolsetAggregator (core/src/analysis/stats_csv.h), once for the whole selection and once per
// `--by` group.
//
// csv is the core writer's file (#1288): `histogram,bin,count,area_pct`, then with `--toolset` the
// `toolset,<tool>,<blocks>,<area_pct>` rows. text prints the same rows as a table. json is
// `{range, frames, histograms:{<name>:{bins, counts, area_pct}}, toolset:{<tool>:{blocks, frames, area_pct}},
// groups:[...]}`.
// SPEC-ASSUMPTION(#1300): `range` = {order, first, last}; with `--by` other than `all` a `groups` array of
// {key, frames, histograms, toolset} in key order (frame: its index in --order, type: FrameType enum order with the
// name as key, tid: numeric); csv and text with such a `--by` are CLI-0006; no plugin for the codec is exit 4.

#include "cmd/stats.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "analysis/stats_csv.h"
#include "app.h"
#include "cmd/probe.h"  // the §12.1.5 selector
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

using analysis::StatsAggregator;
using analysis::StatsChart;
using analysis::Tool;
using analysis::ToolsetAggregator;
using Bytes = std::vector<std::uint8_t>;

constexpr std::string_view kCommand = "ovt stats";

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};
struct AnalysisClose {
  void operator()(ovt_Analysis* a) const noexcept { ovt_analysis_close(a); }
};
struct JobFree {
  void operator()(ovt_Job* j) const noexcept {
    set_cancel_hook(nullptr, nullptr);
    ovt_job_free(j);
  }
};

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

UsageIssue usage(std::string code, std::string message) {
  return UsageIssue{std::move(code), std::move(message), std::string(kCommand)};
}

// The thread's last error (ovt_last_error(), §12.3.3) as a diagnostic, or `fallback` when there is none.
Diagnostic last_error_or(Diagnostic fallback) {
  const ovt_Buffer last = ovt_last_error();
  if (last.data == nullptr || last.size == 0) {
    return fallback;
  }
  flatbuffers::Verifier v(last.data, last.size);
  if (!v.VerifyBuffer<fb::Diagnostic>(nullptr)) {
    return fallback;
  }
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(last.data);
  return make_diag(fb::EnumNameSeverity(d->severity()), d->code() != nullptr ? d->code()->str() : fallback.code,
                   d->message() != nullptr ? d->message()->str() : fallback.message);
}

struct Opened {
  std::unique_ptr<ovt_File, FileClose> file;
  std::unique_ptr<ovt_Container, ContainerClose> container;
  std::unique_ptr<ovt_Stream, StreamClose> stream;
  Bytes index;
};

ovt_status open_input(const StatsArgs& a, Opened& in, ovt_Job* job) {
  ovt_File* f = nullptr;
  ovt_status st = ovt_file_open(a.file.c_str(), &f);
  in.file.reset(f);
  ovt_Container* c = nullptr;
  if (st == OVT_OK) {
    st = ovt_container_open(in.file.get(), &c);
    in.container.reset(c);
  }
  ovt_Stream* s = nullptr;
  if (st == OVT_OK) {
    st = ovt_stream_open(in.container.get(), a.track, &s);
    in.stream.reset(s);
  }
  if (st != OVT_OK) {
    return st;
  }
  ovt_Buffer b{nullptr, 0};
  st = ovt_stream_build_index(in.stream.get(), job, &b);
  if (b.data != nullptr) {
    in.index.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return st == OVT_OK && in.index.empty() ? OVT_E_CORRUPT : st;
}

Diagnostic input_failure(const std::string& path, ovt_status st) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not recognised"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  return make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason));
}

// Decode indices in output order: the shown frames by display index, or every frame by decode index.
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

// One selected frame: its decode index and its position in --order.
struct Pick {
  std::uint32_t decode = 0;
  std::uint64_t position = 0;
};

std::optional<UsageIssue> select(const StatsArgs& a, const std::vector<std::uint32_t>& order,
                                 const fb::StreamIndex& idx, std::vector<Pick>& out) {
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
      out.push_back(Pick{order[i], i});
    }
  }
  return std::nullopt;
}

// One aggregate: the whole selection or one --by group.
struct Group {
  explicit Group(fb::Codec codec) : tools(codec) {}
  StatsAggregator stats;
  ToolsetAggregator tools;
  std::uint32_t frames = 0;
};

// The --by key of a frame: ordered as the groups are listed.
std::int64_t group_key(const std::string& by, const fb::FrameInfo& f, std::uint64_t position) {
  if (by == "frame") {
    return static_cast<std::int64_t>(position);
  }
  if (by == "type") {
    return static_cast<std::int64_t>(f.type());
  }
  return f.temporal_id();  // tid
}

struct Aggregation {
  Group all;
  std::map<std::int64_t, Group> groups;
  std::map<std::uint32_t, std::uint64_t> wanted;  // decode index -> position in --order
  const fb::StreamIndex* idx = nullptr;
  const StatsArgs* args = nullptr;
  std::uint32_t next_decode = 0;
  bool bad_record = false;
};

// ovt_analysis_range()'s callback: runs inside the library's noexcept wrapper, so nothing may escape it.
int on_frame(const ovt_Buffer* buffer, void* user) noexcept {
  auto& agg = *static_cast<Aggregation*>(user);
  try {
    const std::uint32_t decode = agg.next_decode++;
    const auto it = agg.wanted.find(decode);
    if (it == agg.wanted.end()) {
      return 0;
    }
    flatbuffers::Verifier v(buffer->data, buffer->size);
    if (!v.VerifyBuffer<fb::FrameAnalysis>(nullptr)) {
      agg.bad_record = true;
      return 1;
    }
    const auto& fa = *flatbuffers::GetRoot<fb::FrameAnalysis>(buffer->data);
    if (analysis::not_output(fa)) {
      return 0;  // #1915: not an analysed frame
    }
    agg.all.stats.add(fa);
    agg.all.tools.add(fa);
    ++agg.all.frames;
    if (agg.args->by != "all") {
      const std::int64_t key = group_key(agg.args->by, *agg.idx->frames()->Get(decode), it->second);
      auto [g, inserted] = agg.groups.try_emplace(key, agg.idx->codec());
      g->second.stats.add(fa);
      g->second.tools.add(fa);
      ++g->second.frames;
    }
    return 0;
  } catch (...) {
    agg.bad_record = true;
    return 1;
  }
}

void write_aggregate(JsonWriter& w, const Group& g, bool toolset) {
  w.key("frames");
  w.unsigned_integer(g.frames);
  w.key("histograms");
  w.begin_object();
  for (int c = 0; c < analysis::kStatsChartCount; ++c) {
    const auto chart = static_cast<StatsChart>(c);
    const analysis::StatsTable table = g.stats.table(chart);
    if (!table.available) {
      continue;
    }
    const std::vector<analysis::StatsRow> rows = analysis::ordered_rows(table);
    w.key(analysis::histogram_name(chart));
    w.begin_object();
    w.key("bins");
    w.begin_array();
    for (const analysis::StatsRow& row : rows) {
      w.string(analysis::bin_text(chart, row.key));
    }
    w.end_array();
    w.key("counts");
    w.begin_array();
    for (const analysis::StatsRow& row : rows) {
      w.unsigned_integer(row.count);
    }
    w.end_array();
    w.key("area_pct");
    w.begin_array();
    if (table.total_area_cells != 0) {  // [] for a histogram without area (#1288 point 4)
      for (const analysis::StatsRow& row : rows) {
        w.raw(analysis::percent_text(table.percent(row, analysis::StatsNorm::Area)));
      }
    }
    w.end_array();
    w.end_object();
  }
  w.end_object();
  if (!toolset) {
    return;
  }
  w.key("toolset");
  w.begin_object();
  for (int t = 0; t < analysis::kToolCount; ++t) {
    const auto tool = static_cast<Tool>(t);
    const analysis::ToolUsage& u = g.tools.usage(tool);
    if (!u.reported) {
      continue;
    }
    w.key(analysis::tool_name(tool));
    w.begin_object();
    w.key("blocks");
    w.unsigned_integer(u.blocks);
    w.key("frames");
    w.unsigned_integer(u.frames);
    w.key("area_pct");
    w.raw(analysis::percent_text(g.tools.area_pct(tool)));
    w.end_object();
  }
  w.end_object();
}

void write_group_key(JsonWriter& w, const std::string& by, std::int64_t key) {
  if (by == "type") {
    w.string(fb::EnumNameFrameType(static_cast<fb::FrameType>(key)));
  } else {
    w.integer(key);
  }
}

bool write_json(std::FILE* out, bool pretty, const Envelope& env, const StatsArgs& a, const std::vector<Pick>& picks,
                const Aggregation& agg) {
  return write_json_envelope(out, pretty, env, [&](JsonWriter& w) {
    w.begin_object();
    w.key("range");
    w.begin_object();
    w.key("order");
    w.string(a.order);
    w.key("first");
    if (picks.empty()) {
      w.null();
    } else {
      w.unsigned_integer(picks.front().position);
    }
    w.key("last");
    if (picks.empty()) {
      w.null();
    } else {
      w.unsigned_integer(picks.back().position);
    }
    w.end_object();
    write_aggregate(w, agg.all, a.toolset);
    if (a.by != "all") {
      w.key("groups");
      w.begin_array();
      for (const auto& [key, group] : agg.groups) {
        w.begin_object();
        w.key("key");
        write_group_key(w, a.by, key);
        write_aggregate(w, group, a.toolset);
        w.end_object();
      }
      w.end_array();
    }
    w.end_object();
  });
}

std::string csv_text(const StatsArgs& a, const Aggregation& agg) {
  std::ostringstream csv;
  analysis::write_stats_csv(csv, agg.all.stats);
  if (a.toolset) {
    analysis::write_toolset_csv(csv, agg.all.tools);
  }
  return std::move(csv).str();
}

bool write_text(std::FILE* out, const std::string& csv, bool color) {
  Table t;
  t.add_column("histogram");
  t.add_column("bin");
  t.add_column("count", Align::Right);
  t.add_column("area_pct", Align::Right);
  std::istringstream in(csv);
  std::string line;
  std::getline(in, line);  // the header
  while (std::getline(in, line)) {
    std::vector<std::string> cells(1);
    for (const char ch : line) {
      if (ch == ',') {
        cells.emplace_back();
      } else {
        cells.back() += ch;
      }
    }
    t.add_row(std::move(cells));
  }
  return t.write(out, color);
}

std::optional<UsageIssue> check_args(const StatsArgs& a, const Globals& g) {
  if (a.by != "all" && (g.format == Format::Csv || g.format == Format::Text)) {
    return usage("CLI-0006", fmt::format("options --by and --format {} are mutually exclusive",
                                         g.format == Format::Csv ? "csv" : "text"));
  }
  return std::nullopt;
}

}  // namespace

void add_stats_command(Cli& cli, StatsArgs& args) {
  args.app = cli.app().add_subcommand("stats", "Block statistics and coding-tool usage over a frame range");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file")->required();
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  a.add_option("--frames", args.frames, "Frame selector (§12.1.5 grammar; indices of --order), repeatable")
      ->allow_extra_args(false);
  cli.add_choice(a, "--order", args.order, "Index order of --frames", {"display", "decode"});
  a.add_option("--plugin", args.plugin, "Analysis plugin id (default: the codec's default plugin)");
  cli.add_choice(a, "--by", args.by, "Aggregation grouping (json only)", {"all", "frame", "type", "tid"});
  a.add_flag("--toolset", args.toolset, "Add the coding-tool usage table");
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): a linear sequence of steps, each with its exit
StatsOutcome run_stats(const StatsArgs& args, const Globals& g, std::FILE* out) {
  StatsOutcome o;
  if (auto bad = check_args(args, g)) {
    o.usage = std::move(bad);
    return o;
  }
  ovt_Job* j = nullptr;
  if (const ovt_status st = ovt_job_create(&j); st != OVT_OK) {
    o.code = from_status(st);
    return o;
  }
  const std::unique_ptr<ovt_Job, JobFree> job(j);
  set_cancel_hook([](void* p) { ovt_job_cancel(static_cast<ovt_Job*>(p)); }, job.get());

  Opened in;
  if (const ovt_status st = open_input(args, in, job.get()); st != OVT_OK) {
    o.code = from_status(st);
    if (st != OVT_E_CANCELLED) {
      o.diagnostics.push_back(input_failure(args.file, st));
    }
    return o;
  }
  const fb::StreamIndex& idx = *flatbuffers::GetRoot<fb::StreamIndex>(in.index.data());
  std::vector<Pick> picks;
  if (auto bad = select(args, ordered(idx, args.order == "decode"), idx, picks)) {
    o.usage = std::move(bad);
    return o;
  }

  apply_plugin_search_path(g);
  static_cast<void>(ovt_plugins_scan());
  ovt_Analysis* an = nullptr;
  const ovt_status open_st =
      ovt_analysis_open(in.stream.get(), args.plugin.empty() ? nullptr : args.plugin.c_str(), &an);
  const std::unique_ptr<ovt_Analysis, AnalysisClose> analysis(an);
  // SPEC-ASSUMPTION(#1300) point 5: an unknown or wrong-codec --plugin is exit 6, as in `ovt analyze`; no plugin for
  // the codec is OVT_E_UNSUPPORTED, exit 4 (§12.1.3), with the library's DEC-PLUGIN-0001.
  if (open_st == OVT_E_INVALID_ARG && !args.plugin.empty()) {
    o.code = ExitCode::Plugin;
    o.diagnostics.push_back(make_diag("Error", "CLI-0008", fmt::format("plugin '{}' not found", args.plugin)));
    return o;
  }
  if (open_st != OVT_OK) {
    o.code = from_status(open_st);
    o.diagnostics.push_back(last_error_or(make_diag(
        "Error", "DEC-PLUGIN-0001", fmt::format("decoder plugin not installed ({})", fb::EnumNameCodec(idx.codec())))));
    return o;
  }

  Aggregation agg{Group(idx.codec()), {}, {}, &idx, &args, 0, false};
  for (const Pick& p : picks) {
    agg.wanted.emplace(p.decode, p.position);
  }
  if (!agg.wanted.empty()) {
    const std::uint32_t first = agg.wanted.begin()->first;
    const std::uint32_t last = agg.wanted.rbegin()->first;
    agg.next_decode = first;
    const ovt_status st = ovt_analysis_range(analysis.get(), static_cast<int>(first), static_cast<int>(last), 0,
                                             job.get(), &on_frame, &agg);
    if (agg.bad_record) {
      o.code = ExitCode::Plugin;
      o.diagnostics.push_back(
          make_diag("Error", "ANA-0009", "the plugin delivered a FrameAnalysis that does not verify"));
      return o;
    }
    if (st != OVT_OK) {
      o.code = from_status(st);
      if (st != OVT_E_CANCELLED) {
        o.diagnostics.push_back(
            last_error_or(make_diag("Error", "CLI-0004", fmt::format("analysis failed: {}", ovt_status_string(st)))));
      }
      return o;
    }
  }

  Envelope env;
  env.command = "stats";
  std::error_code ec;
  const auto size = std::filesystem::file_size(args.file, ec);
  env.input = EnvelopeInput{args.file, ec ? 0 : static_cast<std::uint64_t>(size), {}};
  if (idx.source_hash() != nullptr) {
    env.input->source_hash.assign(idx.source_hash()->begin(), idx.source_hash()->end());
  }
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  switch (g.format) {
    case Format::Json:
      o.write_failed = !write_json(out, g.pretty, env, args, picks, agg);
      o.diagnostics = std::move(env.diagnostics);
      break;
    case Format::Csv: {
      const std::string csv = csv_text(args, agg);
      o.write_failed = std::fwrite(csv.data(), 1, csv.size(), out) != csv.size();
      break;
    }
    default:
      o.write_failed = !write_text(out, csv_text(args, agg), g.color == ColorMode::Always);
      break;
  }
  return o;
}

}  // namespace ovt::cli::cmd

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt plugins` (chapter 12 §12.2.14, WI-2.520) over ovt/plugins.h (§12.3.11). The result is the PluginList of
// ovt_plugins_list(), filtered by --analysis/--metrics/--decoders; `--check` loads every plugin file of the search
// path through ovt_plugins_load_file() and reports each rejection with its ANA-PLG-* / VQ-PLUG-* code (the
// reason the library left as the last error), exiting 6 when one is an error.
//
// Spec 1.0-rc84 (#1043 folded, WI-2.520b): `--plugin-dir` hands each directory to ovt_plugins_add_search_path() and
// removes $OVT_PLUGIN_PATH from the process environment before the first scan (§12.1.2); without it, `search_paths`
// starts with the variable's entries in order; an ANA-PLG-0002 duplicate is a Warning and does not fail `--check`;
// `--decoders` lists nothing (CLI-0012) until WI-2.171. The non-verbose JSON leaves out `sha256`, `plane_stages`,
// `grid_fields` and `notes` (§12.2.14 `--verbose`).

#include "cmd/plugins.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "app.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

namespace fs = std::filesystem;

#if defined(__APPLE__)
constexpr std::string_view kSuffix = ".dylib";
#else
constexpr std::string_view kSuffix = ".so";
#endif
constexpr std::string_view kAnalysisPrefix = "libovt_plugin_";
constexpr std::string_view kMetricPrefix = "libovt_metric_";
constexpr std::string_view kDuplicateCode = "ANA-PLG-0002";

struct BufferGuard {
  ovt_Buffer b{};
  BufferGuard() = default;
  BufferGuard(const BufferGuard&) = delete;
  BufferGuard& operator=(const BufferGuard&) = delete;
  BufferGuard(BufferGuard&&) = delete;
  BufferGuard& operator=(BufferGuard&&) = delete;
  ~BufferGuard() { ovt_buffer_free(&b); }
};

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

std::string str(const flatbuffers::String* s) {
  return s == nullptr ? std::string() : s->str();
}

// The PluginList as objects (the kind filter and the fb record rebuild work on them).
struct Listing {
  fb::PluginListT list;
  std::vector<const fb::PluginInfoT*> shown;  // the entries after the kind filter, in list order
};

bool kind_selected(const PluginsArgs& args, std::string_view kind) {
  const bool any = !args.analysis && !args.metrics && !args.decoders;
  return any || (args.analysis && kind == "analysis") || (args.metrics && kind == "metric") ||
         (args.decoders && kind == "decoder");
}

// A plugin file of the search path: libovt_plugin_<id> or libovt_metric_<id> with the platform suffix.
bool is_plugin_file_name(std::string_view name) {
  if (name.size() <= kSuffix.size() || name.substr(name.size() - kSuffix.size()) != kSuffix) {
    return false;
  }
  return name.starts_with(kAnalysisPrefix) || name.starts_with(kMetricPrefix);
}

// The plugin files of one search directory, sorted; an unreadable directory yields none.
std::vector<std::string> plugin_files_in(const std::string& dir) {
  std::vector<std::string> files;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code fec;
    if (it->is_regular_file(fec) && is_plugin_file_name(it->path().filename().string())) {
      files.push_back(it->path().string());
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

// The Diagnostic the library left as the last error for a rejected file; a fallback text when there is none.
Diagnostic rejection_diag(const std::string& path, ovt_status st) {
  std::string code;
  std::string message = fmt::format("plugin {} rejected: {}", path, ovt_status_string(st));
  const ovt_Buffer last = ovt_last_error();
  if (last.data != nullptr && last.size > 0) {
    flatbuffers::Verifier v(last.data, last.size);
    if (v.VerifyBuffer<fb::Diagnostic>(nullptr)) {
      const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(last.data);
      code = str(d->code());
      if (d->message() != nullptr) {
        message = str(d->message());
      }
    }
  }
  // A duplicate id is skipped, not broken (chapter 7 §7.9: ANA-PLG-0002 is a Warning).
  const bool warning = code == kDuplicateCode;
  return make_diag(warning ? "Warning" : "Error", code.empty() ? "CLI-0009" : code, std::move(message));
}

// --check: every plugin file of every search directory is loaded (a registered one succeeds at once); a rejection
// is the Diagnostic the library left as the last error. Returns true when an Error was found.
bool check_plugins(const std::vector<std::string>& dirs, std::vector<Diagnostic>& diags) {
  bool failed = false;
  for (const std::string& dir : dirs) {
    for (const std::string& path : plugin_files_in(dir)) {
      BufferGuard info;
      const ovt_status st = ovt_plugins_load_file(path.c_str(), &info.b);
      if (st == OVT_OK) {
        continue;
      }
      diags.push_back(rejection_diag(path, st));
      failed = failed || diags.back().severity == "Error";
    }
  }
  return failed;
}

// ---- output ---------------------------------------------------------------------------------------------

void write_strings(JsonWriter& w, std::string_view key, const std::vector<std::string>& values) {
  w.key(key);
  w.begin_array();
  for (const std::string& v : values) {
    w.string(v);
  }
  w.end_array();
}

// One PluginInfo in schema order (§6.8.1 form); the verbose-only members are left out otherwise.
void write_plugin_json(JsonWriter& w, const fb::PluginInfoT& p, bool verbose) {
  w.begin_object();
  w.key("id");
  w.string(p.id);
  w.key("kind");
  w.string(p.kind);
  w.key("codec");
  w.string(fb::EnumNameCodec(p.codec));
  w.key("version");
  w.string(p.version);
  w.key("license");
  w.string(p.license);
  w.key("abi_version");
  w.unsigned_integer(p.abi_version);
  w.key("path");
  w.string(p.path);
  if (verbose) {
    w.key("sha256");
    w.string(p.sha256);
    write_strings(w, "plane_stages", p.plane_stages);
    write_strings(w, "grid_fields", p.grid_fields);
  }
  w.key("bit_exact");
  w.boolean(p.bit_exact);
  w.key("has_symbol_accounting");
  w.boolean(p.has_symbol_accounting);
  if (verbose) {
    w.key("notes");
    w.string(p.notes);
  }
  w.end_object();
}

void write_json_result(JsonWriter& w, const Listing& l, bool verbose) {
  w.begin_object();
  w.key("plugins");
  w.begin_array();
  for (const fb::PluginInfoT* p : l.shown) {
    write_plugin_json(w, *p, verbose);
  }
  w.end_array();
  write_strings(w, "search_paths", l.list.search_paths);
  w.end_object();
}

std::string join(const std::vector<std::string>& v) {
  std::string out;
  for (const std::string& s : v) {
    out += (out.empty() ? "" : ",") + s;
  }
  return out.empty() ? "-" : out;
}

bool put(std::FILE* out, const std::string& s) {
  return std::fwrite(s.data(), 1, s.size(), out) == s.size();
}

// The §12.2.14 table; --verbose adds the plane stages, grid fields, SHA-256 and notes columns and the search path.
bool write_text(std::FILE* out, const Listing& l, bool verbose, bool color) {
  Table table;
  for (const char* h : {"id", "kind", "codec", "version", "licence"}) {
    table.add_column(h);
  }
  table.add_column("abi", Align::Right);
  table.add_column("path");
  if (verbose) {
    for (const char* h : {"plane_stages", "grid_fields", "sha256", "notes"}) {
      table.add_column(h);
    }
  }
  for (const fb::PluginInfoT* p : l.shown) {
    std::vector<std::string> row = {p->id,
                                    p->kind,
                                    p->codec == fb::Codec::Unknown ? "-" : fb::EnumNameCodec(p->codec),
                                    p->version.empty() ? "-" : p->version,
                                    p->license.empty() ? "-" : p->license,
                                    std::to_string(p->abi_version),
                                    p->path};
    if (verbose) {
      row.push_back(join(p->plane_stages));
      row.push_back(join(p->grid_fields));
      row.push_back(p->sha256.empty() ? "-" : p->sha256);
      std::string notes = p->notes;
      std::replace(notes.begin(), notes.end(), '\n', ' ');
      row.push_back(notes.empty() ? "-" : notes);
    }
    table.add_row(std::move(row));
  }
  bool ok = table.write(out, color);
  if (verbose) {
    std::string paths = "\nsearch paths:\n";
    for (const std::string& dir : l.list.search_paths) {
      paths += "  " + dir + "\n";
    }
    ok = ok && put(out, paths);
  }
  return ok;
}

// The fb record: the filtered PluginList, size-prefixed with its identifier "OVTP".
flatbuffers::DetachedBuffer build_record(const Listing& l) {
  fb::PluginListT filtered;
  for (const fb::PluginInfoT* p : l.shown) {
    filtered.plugins.push_back(std::make_unique<fb::PluginInfoT>(*p));
  }
  filtered.search_paths = l.list.search_paths;
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(fb::PluginList::Pack(fbb, &filtered), "OVTP");
  return fbb.Release();
}

bool emit(const Globals& g, std::FILE* out, const Envelope& env, const Listing& l, bool verbose, bool color) {
  if (g.format == Format::Json) {
    return write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) { write_json_result(w, l, verbose); });
  }
  if (g.format == Format::Fb) {
    FbStreamWriter w(out);
    const flatbuffers::DetachedBuffer rec = build_envelope_record(env, 1U);
    const flatbuffers::DetachedBuffer root = build_record(l);
    const bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size())) &&
                    w.write_record(std::span<const std::uint8_t>(root.data(), root.size()));
    return w.finish() && ok;
  }
  return write_text(out, l, verbose, color);
}

}  // namespace

void add_plugins_command(Cli& cli, PluginsArgs& args) {
  args.app = cli.app().add_subcommand("plugins", "Registered analysis, metric and decoder plugins and the search path");
  args.app->add_flag("--analysis", args.analysis, "Analysis decoder plugins only");
  args.app->add_flag("--metrics", args.metrics, "Metric plugins only");
  args.app->add_flag("--decoders", args.decoders, "Playback decoders only");
  args.app->add_flag("--verbose", args.verbose,
                     "Include notes, grid_fields and plane_stages names, library path and SHA-256 of the plugin file");
  args.app->add_flag("--check", args.check, "Load every plugin and call caps()/descriptor(); exit 6 if any fails");
}

PluginsOutcome run_plugins(const PluginsArgs& args, const Globals& g, std::FILE* out) {
  PluginsOutcome o;
  apply_plugin_search_path(g);
  // rescan, not scan: the directories of this invocation are seen even when the host scanned already (tests run
  // several invocations in one process); plugins loaded before stay loaded.
  if (const ovt_status st = ovt_analysis_rescan_plugins(); st != OVT_OK) {
    o.diagnostics.push_back(
        make_diag("Error", "CLI-0009", fmt::format("plugin scan failed: {}", ovt_status_string(st))));
    o.code = from_status(st);
    return o;
  }
  BufferGuard buf;
  if (const ovt_status st = ovt_plugins_list(&buf.b); st != OVT_OK) {
    o.diagnostics.push_back(
        make_diag("Error", "CLI-0009", fmt::format("plugin list failed: {}", ovt_status_string(st))));
    o.code = from_status(st);
    return o;
  }
  Listing l;
  flatbuffers::GetRoot<fb::PluginList>(buf.b.data)->UnPackTo(&l.list);
  // The scan already tried every file, so the check changes nothing in the list: a loaded file succeeds at once
  // and a rejected one is rejected again, this time with its reason reported.
  if (args.check && check_plugins(l.list.search_paths, o.diagnostics)) {
    o.code = ExitCode::Plugin;
  }
  for (const auto& p : l.list.plugins) {
    if (kind_selected(args, p->kind)) {
      l.shown.push_back(p.get());
    }
  }
  if (args.decoders) {
    o.diagnostics.push_back(make_diag("Info", "CLI-0012",
                                      "'decoders' omitted: playback decoders are not listed by this build (the "
                                      "playback decoder registry is not implemented yet)"));
  }

  Envelope env;
  env.command = "plugins";
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  o.write_failed = !emit(g, out, env, l, args.verbose, g.color == ColorMode::Always);
  return o;
}

void write_plugin_list_json(JsonWriter& w, const fb::PluginListT& list) {
  Listing l;
  l.list = fb::PluginListT(list);
  for (const auto& p : l.list.plugins) {
    l.shown.push_back(p.get());
  }
  write_json_result(w, l, false);
}

}  // namespace ovt::cli::cmd

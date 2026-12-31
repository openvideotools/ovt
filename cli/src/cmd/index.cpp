// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt index` (chapter 12 §12.2.4, WI-1.505). Reads the StreamIndex of a file from the cache root of chapter 06 §6.7
// (`--cache-dir`, `$OVT_CACHE_DIR`, the platform default) or builds it with ovt_stream_build_index() under an ovt_Job
// (progress, SIGINT) and stores it there, then prints the index (`-f json|fb`), the summary (`--summary`, and the
// `text` output), the RAP-to-RAP spans (`--gop`), the reference graph (`--refgraph`) and the chapter 06 §6.9
// findings (`--validate`, run after the cache lookup so a cached index is validated too).
//
// The cache is looked up before the stream is indexed: the CLI computes the §6.2.8 source hash itself (the recipe of
// index/source_hash.cpp, over the file's first MiB, size and mtime) and reads `<root>/<hash>/index.fb` through the C
// object API of chapter 12 §12.3.14. A fresh index is stored under its own StreamIndex.source_hash.
//
// Chapter 12 §12.2.4 (#1174): (1) one cache entry holds one index per file, so only the default track (no `--track`) is
// read from and written to the cache; an explicit `--track` always builds. (2) `summary`, `gops` and `refgraph` are
// CLI-only members appended to the StreamIndex image, like `bitrate` of `ovt probe` (#829); `--summary` leaves out
// `units`, `frames`, `display_order`, `parameter_sets`, `sei` and `diagnostics`. A gop record's `types` counts the
// frames per FrameType name; frames before the first RAP belong to no gop. (3) `--with-headers` governs Unit.header in
// every Unit record of the result (units, parameter_sets, sei). (4) `--summary`, `--gop` and `--refgraph` have no
// place in the `fb` stream: with `-f fb` they are CLI-0006. (5) The `cache hit` line is an Info log line of module
// `index`, shown with `--log-level info`; `--time` reports `cache_hit`.

#include "cmd/index.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "index/source_hash.h"
#include "input_open.h"
#include "output/fb_json.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/cache.h"
#include "ovt/container.h"
#include "ovt/cxx/model/frame_rate.hpp"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/log.h"
#include "ovt/status.h"
#include "ovt/validate.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

using Bytes = std::vector<std::uint8_t>;
using Hash = std::array<std::uint8_t, 32>;
using Clock = std::chrono::steady_clock;

constexpr int kMaxNodeDepth = 64;  // profile/level search depth in a parameter-set tree

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};
struct CacheClose {
  void operator()(ovt_Cache* c) const noexcept { ovt_cache_close(c); }
};
struct EntryRelease {
  void operator()(ovt_CacheEntry* e) const noexcept { ovt_cache_entry_release(e); }
};
struct JobFree {
  void operator()(ovt_Job* j) const noexcept {
    set_cancel_hook(nullptr, nullptr);
    ovt_job_free(j);
  }
};

Bytes take(ovt_Buffer& b) {
  Bytes v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return v;
}

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

double ms_since(Clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

// ---- cache -------------------------------------------------------------------------------------------------

// The §6.2.8 source hash of a regular file, as ovt_stream_build_index computes it; nullopt for anything else (a pipe,
// a device) or when the file cannot be read.
std::optional<Hash> file_source_hash(const std::string& path) {
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return std::nullopt;
  }
#if defined(__APPLE__)
  const struct timespec& ts = st.st_mtimespec;
#else
  const struct timespec& ts = st.st_mtim;
#endif
  const auto size = static_cast<std::uint64_t>(st.st_size);
  Bytes prefix(static_cast<std::size_t>(std::min(size, ovt::index::kHashedPrefix)));
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    return std::nullopt;
  }
  const std::size_t got = std::fread(prefix.data(), 1, prefix.size(), f);
  static_cast<void>(std::fclose(f));
  if (got != prefix.size()) {
    return std::nullopt;
  }
  const std::int64_t mtime_ns = (static_cast<std::int64_t>(ts.tv_sec) * 1'000'000'000) + ts.tv_nsec;
  return ovt::index::source_hash_of(prefix, size, mtime_ns);
}

// §6.7.3 I4 as far as the CLI can check it: a StreamIndex of schema major 1 and of the stream's codec
// (ovt_cache_get_index has verified the buffer).
bool usable_index(const Bytes& b, std::uint8_t codec) {
  const fb::StreamIndex& idx = *flatbuffers::GetRoot<fb::StreamIndex>(b.data());
  return idx.schema_version() == 1 && static_cast<std::uint8_t>(idx.codec()) == codec;
}

std::unique_ptr<ovt_Cache, CacheClose> open_cache(const std::string& root) {
  ovt_Cache* raw = nullptr;
  if (const ovt_status st = ovt_cache_open(root.c_str(), nullptr, &raw); st != OVT_OK) {
    log_message(OVT_LOG_WARN, "index", fmt::format("cache '{}' not usable: {}", root, ovt_status_string(st)));
    return nullptr;
  }
  return std::unique_ptr<ovt_Cache, CacheClose>(raw);
}

std::optional<Bytes> cache_lookup(const std::string& root, const Hash& hash, std::uint8_t codec) {
  const auto cache = open_cache(root);
  if (!cache) {
    return std::nullopt;
  }
  ovt_CacheEntry* raw = nullptr;
  if (ovt_cache_entry(cache.get(), hash.data(), &raw) != OVT_OK) {
    return std::nullopt;
  }
  const std::unique_ptr<ovt_CacheEntry, EntryRelease> entry(raw);
  ovt_Buffer b{nullptr, 0};
  if (ovt_cache_get_index(entry.get(), &b) != OVT_OK) {
    return std::nullopt;
  }
  Bytes index = take(b);
  if (!usable_index(index, codec)) {
    log_message(OVT_LOG_INFO, "index", "cached index is stale or of another codec; rebuilding");
    return std::nullopt;
  }
  return index;
}

// The index as the cache stores it: with the file identifier "OVTI" (chapter 06 §6.1.1; ovt_stream_build_index
// finishes without one). FlatBuffers offsets are relative and alignment counts from the buffer's end, so eight bytes
// in front (the new root offset and the identifier; the old root offset becomes padding) keep the rest valid.
// Returns the one copy this needs (nothing when the buffer has the identifier already; #2072 keeps the stream's own
// buffer as the only other copy of the index).
Bytes with_identifier(std::span<const std::uint8_t> index) {
  const flatbuffers::uoffset_t root = flatbuffers::ReadScalar<flatbuffers::uoffset_t>(index.data()) + 8;
  Bytes out(8);
  flatbuffers::WriteScalar(out.data(), root);
  std::copy_n("OVTI", 4, out.begin() + 4);
  out.insert(out.end(), index.begin(), index.end());
  return out;
}

void cache_store(const std::string& root, std::span<const std::uint8_t> unmarked) {
  Bytes marked;
  std::span<const std::uint8_t> index = unmarked;
  if (!flatbuffers::BufferHasIdentifier(unmarked.data(), "OVTI")) {
    marked = with_identifier(unmarked);
    index = marked;
  }
  const fb::StreamIndex& idx = *flatbuffers::GetRoot<fb::StreamIndex>(index.data());
  if (idx.source_hash() == nullptr || idx.source_hash()->size() != Hash{}.size()) {
    return;
  }
  const auto cache = open_cache(root);
  if (!cache) {
    return;
  }
  ovt_CacheEntry* raw = nullptr;
  ovt_status st = ovt_cache_entry(cache.get(), idx.source_hash()->data(), &raw);
  const std::unique_ptr<ovt_CacheEntry, EntryRelease> entry(raw);
  if (st == OVT_OK) {
    st = ovt_cache_put_index(entry.get(), index.data(), index.size());
  }
  if (st != OVT_OK) {
    log_message(OVT_LOG_WARN, "index", fmt::format("index not cached: {}", ovt_status_string(st)));
  }
}

// ---- derived views -----------------------------------------------------------------------------------------

struct TypeStat {
  std::uint64_t count = 0;
  std::uint64_t bytes = 0;
};

struct Summary {
  std::string codec;
  std::optional<std::uint64_t> profile;
  std::optional<std::uint64_t> level;
  std::optional<std::pair<std::int32_t, std::int32_t>> size;  // first frame's crop w × h
  std::uint64_t frames = 0;
  std::uint64_t shown = 0;
  std::uint64_t raps = 0;
  std::optional<std::array<double, 3>> gop;  // min, avg, max length
  std::map<fb::FrameType, TypeStat> types;   // FrameType order
  std::uint64_t bytes = 0;
  std::optional<double> bitrate_bps;
  bool frame_rate_assumed = false;  // frame-count base: the rate is model::kAssumedFrameRate (#1539)
  std::uint64_t temporal_layers = 0;
  std::uint64_t max_temporal_id = 0;
  bool fields = false;
  std::uint64_t diagnostics = 0;
};

struct Gop {
  std::uint32_t start = 0;  // decode_index of the RAP
  std::uint32_t length = 0;
  std::uint64_t bytes = 0;
  std::map<fb::FrameType, std::uint64_t> types;
};

std::string_view type_name(fb::FrameType t) {
  return fb::EnumNameFrameType(t);
}

// The RAP-to-RAP spans in decode order; frames before the first RAP belong to none.
std::vector<Gop> gops_of(const fb::StreamIndex& idx) {
  std::vector<Gop> out;
  if (idx.frames() == nullptr) {
    return out;
  }
  for (flatbuffers::uoffset_t i = 0; i < idx.frames()->size(); ++i) {
    const fb::FrameInfo& f = *idx.frames()->Get(i);
    if (f.is_rap()) {
      out.push_back(Gop{i, 0, 0, {}});
    }
    if (!out.empty()) {
      Gop& g = out.back();
      ++g.length;
      g.bytes += f.size_bytes();
      ++g.types[f.type()];
    }
  }
  return out;
}

// The value of the first node named one of `names` in `n` (depth-first, bounded).
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxNodeDepth
std::optional<std::uint64_t> find_value(const fb::SyntaxNode& n, std::span<const std::string_view> names, int depth) {
  if (std::ranges::find(names, n.name()->string_view()) != names.end()) {
    return n.kind() == fb::SyntaxValueKind::Int ? static_cast<std::uint64_t>(n.ivalue()) : n.uvalue();
  }
  if (n.children() == nullptr || depth >= kMaxNodeDepth) {
    return std::nullopt;
  }
  for (const fb::SyntaxNode* c : *n.children()) {
    if (auto v = find_value(*c, names, depth + 1)) {
      return v;
    }
  }
  return std::nullopt;
}

// Profile and level from the first parameter set that carries them (H.264 SPS, H.265 SPS/VPS profile_tier_level,
// AV1 sequence header).
void profile_level(const fb::StreamIndex& idx, Summary& s) {
  static constexpr std::array<std::string_view, 3> kProfile = {"profile_idc", "general_profile_idc", "seq_profile"};
  static constexpr std::array<std::string_view, 3> kLevel = {"level_idc", "general_level_idc", "seq_level_idx"};
  if (idx.parameter_sets() == nullptr) {
    return;
  }
  for (const fb::Unit* u : *idx.parameter_sets()) {
    if (u->header() == nullptr) {
      continue;
    }
    if (!s.profile) {
      s.profile = find_value(*u->header(), kProfile, 0);
    }
    if (!s.level) {
      s.level = find_value(*u->header(), kLevel, 0);
    }
    if (s.profile && s.level) {
      return;
    }
  }
}

// Average bit rate over the shown frames' presentation span, when the frames carry a time base. A stream in the
// frame-count base (1/1 with SYN-GEN-0104) is measured at the assumed rate of chapter 06 §6.2.6 (#1539).
std::optional<double> bitrate_of(const fb::StreamIndex& idx, std::uint64_t bytes, bool& assumed) {
  const bool counted = model::has_frame_count_base(idx);
  assumed = false;
  std::int64_t lo = std::numeric_limits<std::int64_t>::max();
  std::int64_t hi = std::numeric_limits<std::int64_t>::min();
  std::uint64_t n = 0;
  model::TimeBase tb;
  for (const fb::FrameInfo* f : *idx.frames()) {
    if (!f->shown() || f->timebase_num() <= 0 || f->timebase_den() <= 0) {
      continue;
    }
    tb = model::effective_time_base(counted, f->timebase_num(), f->timebase_den());
    assumed = assumed || tb.assumed;
    lo = std::min(lo, f->pts());
    hi = std::max(hi, f->pts());
    ++n;
  }
  if (n < 2 || hi <= lo) {
    return std::nullopt;
  }
  // n frames span n intervals: the last frame lasts as long as the average one.
  const double seconds = static_cast<double>(hi - lo) * static_cast<double>(tb.num) / static_cast<double>(tb.den) *
                         static_cast<double>(n) / static_cast<double>(n - 1);
  return static_cast<double>(bytes) * 8.0 / seconds;
}

Summary summarize(const fb::StreamIndex& idx, const std::vector<Gop>& gops) {
  Summary s;
  s.codec = fb::EnumNameCodec(idx.codec());
  profile_level(idx, s);
  std::set<std::uint8_t> tids;
  if (idx.frames() != nullptr) {
    for (const fb::FrameInfo* f : *idx.frames()) {
      ++s.frames;
      s.shown += f->shown() ? 1U : 0U;
      s.raps += f->is_rap() ? 1U : 0U;
      TypeStat& t = s.types[f->type()];
      ++t.count;
      t.bytes += f->size_bytes();
      s.bytes += f->size_bytes();
      tids.insert(f->temporal_id());
      s.fields = s.fields || f->structure() == fb::PictureStructure::TopField ||
                 f->structure() == fb::PictureStructure::BottomField;
      if (!s.size && f->crop() != nullptr) {
        s.size = std::pair{f->crop()->w(), f->crop()->h()};
      }
    }
    s.bitrate_bps = bitrate_of(idx, s.bytes, s.frame_rate_assumed);
  }
  s.temporal_layers = tids.size();
  s.max_temporal_id = tids.empty() ? 0 : *tids.rbegin();
  if (!gops.empty()) {
    const auto [lo, hi] = std::ranges::minmax(gops, {}, &Gop::length);
    s.gop = std::array<double, 3>{static_cast<double>(lo.length),
                                  static_cast<double>(s.frames - gops.front().start) / static_cast<double>(gops.size()),
                                  static_cast<double>(hi.length)};
  }
  s.diagnostics = idx.diagnostics() == nullptr ? 0 : idx.diagnostics()->size();
  if (idx.units() != nullptr) {
    for (const fb::Unit* u : *idx.units()) {
      s.diagnostics += u->diagnostics() == nullptr ? 0 : u->diagnostics()->size();
    }
  }
  return s;
}

// --validate: the §6.9 findings, as envelope diagnostics.
// A failed validator call is a CLI-0012 finding and an error exit, never "no violations".
std::vector<Diagnostic> validate(std::span<const std::uint8_t> index, bool& has_error, ovt_status& st) {
  std::vector<Diagnostic> out;
  ovt_Buffer b{nullptr, 0};
  st = ovt_validate_stream_index(index.data(), index.size(), &b);
  if (st != OVT_OK) {
    out.push_back(make_diag("Info", "CLI-0012", fmt::format("validation is not available: {}", ovt_status_string(st))));
    return out;
  }
  const Bytes list = take(b);
  const auto* dl = flatbuffers::GetRoot<fb::DiagnosticList>(list.data());
  if (dl->diagnostics() == nullptr) {
    return out;
  }
  for (const fb::Diagnostic* d : *dl->diagnostics()) {
    has_error = has_error || d->severity() >= fb::Severity::Error;
    Diagnostic dd = make_diag(fb::EnumNameSeverity(d->severity()), d->code() == nullptr ? "" : d->code()->str(),
                              d->message() == nullptr ? "" : d->message()->str());
    dd.spec_ref = d->spec_ref() == nullptr ? "" : d->spec_ref()->str();
    out.push_back(std::move(dd));
  }
  return out;
}

// ---- json --------------------------------------------------------------------------------------------------

void write_summary(JsonWriter& w, const Summary& s) {
  w.key("summary");
  w.begin_object();
  w.key("codec");
  w.string(s.codec);
  if (s.profile) {
    w.key("profile");
    w.unsigned_integer(*s.profile);
  }
  if (s.level) {
    w.key("level");
    w.unsigned_integer(*s.level);
  }
  if (s.size) {
    w.key("width");
    w.integer(s.size->first);
    w.key("height");
    w.integer(s.size->second);
  }
  for (const auto& [k, v] : {std::pair{"frames", s.frames}, std::pair{"shown", s.shown}, std::pair{"raps", s.raps}}) {
    w.key(k);
    w.unsigned_integer(v);
  }
  if (s.gop) {
    w.key("gop_length");
    w.begin_object();
    for (std::size_t i = 0; i < 3; ++i) {
      w.key(std::array<std::string_view, 3>{"min", "avg", "max"}.at(i));
      w.number(s.gop->at(i));
    }
    w.end_object();
  }
  w.key("types");
  w.begin_array();
  for (const auto& [type, t] : s.types) {
    w.begin_object();
    w.key("type");
    w.string(type_name(type));
    w.key("count");
    w.unsigned_integer(t.count);
    w.key("bytes");
    w.unsigned_integer(t.bytes);
    w.end_object();
  }
  w.end_array();
  w.key("bytes");
  w.unsigned_integer(s.bytes);
  w.key("avg_frame_bytes");
  w.number(s.frames == 0 ? 0.0 : static_cast<double>(s.bytes) / static_cast<double>(s.frames));
  if (s.bitrate_bps) {
    w.key("bitrate_bps");
    w.number(*s.bitrate_bps);
  }
  // §12.2.4 (#1539): present, and true, only when the rate is assumed; additive to the strict schema.
  if (s.frame_rate_assumed) {
    w.key("frame_rate_assumed");
    w.boolean(true);
  }
  w.key("temporal_layers");
  w.unsigned_integer(s.temporal_layers);
  w.key("max_temporal_id");
  w.unsigned_integer(s.max_temporal_id);
  w.key("fields");
  w.boolean(s.fields);
  w.key("diagnostics");
  w.unsigned_integer(s.diagnostics);
  w.end_object();
}

void write_gops(JsonWriter& w, const std::vector<Gop>& gops) {
  w.key("gops");
  w.begin_array();
  for (const Gop& g : gops) {
    w.begin_object();
    w.key("start_decode_index");
    w.unsigned_integer(g.start);
    w.key("length");
    w.unsigned_integer(g.length);
    w.key("bytes");
    w.unsigned_integer(g.bytes);
    w.key("types");
    w.begin_object();
    for (const auto& [type, n] : g.types) {
      w.key(type_name(type));
      w.unsigned_integer(n);
    }
    w.end_object();
    w.end_object();
  }
  w.end_array();
}

void write_refgraph(JsonWriter& w, const fb::StreamIndex& idx) {
  w.key("refgraph");
  w.begin_array();
  if (idx.frames() != nullptr) {
    for (const fb::FrameInfo* f : *idx.frames()) {
      w.begin_object();
      w.key("decode_index");
      w.integer(f->id() == nullptr ? 0 : f->id()->decode_index());
      w.key("refs");
      w.begin_array();
      if (f->declared_refs() != nullptr) {
        for (const std::int32_t r : *f->declared_refs()) {
          w.integer(r);
        }
      }
      w.end_array();
      w.end_object();
    }
  }
  w.end_array();
}

struct View {
  const IndexArgs* args = nullptr;
  bool with_units = false;
  const fb::StreamIndex* idx = nullptr;
  std::span<const std::uint8_t> buf;
  std::vector<Gop> gops;
  Summary summary;
  std::vector<Diagnostic> findings;  // --validate
};

void write_json_result(JsonWriter& w, const View& v) {
  const IndexArgs& a = *v.args;
  const FieldFilter keep = [&a, &v](std::string_view type, std::string_view field) {
    if (type == "ovt.fb.StreamIndex") {
      if (a.summary) {
        static constexpr std::array<std::string_view, 6> kDropped = {"units",          "frames", "display_order",
                                                                     "parameter_sets", "sei",    "diagnostics"};
        return std::ranges::find(kDropped, field) == kDropped.end();
      }
      return field != "units" || v.with_units;
    }
    return type != "ovt.fb.Unit" || field != "header" || a.with_headers;
  };
  FbJson(FbSchema::Model, {}, keep).write_root(w, v.buf.data(), "ovt.fb.StreamIndex", [&](JsonWriter& jw) {
    if (a.summary) {
      write_summary(jw, v.summary);
    }
    if (a.gop) {
      write_gops(jw, v.gops);
    }
    if (a.refgraph) {
      write_refgraph(jw, *v.idx);
    }
  });
}

// ---- fb ----------------------------------------------------------------------------------------------------

flatbuffers::DetachedBuffer filtered_index(const View& v) {
  std::unique_ptr<fb::StreamIndexT> t(v.idx->UnPack());
  if (!v.with_units) {
    t->units.clear();
  }
  if (!v.args->with_headers) {
    for (auto* list : {&t->units, &t->parameter_sets, &t->sei}) {
      for (auto& u : *list) {
        u->header.reset();
      }
    }
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(fb::StreamIndex::Pack(fbb, t.get()), "OVTI");
  return fbb.Release();
}

bool write_fb(std::FILE* out, const Envelope& env, const View& v) {
  FbStreamWriter w(out);
  const flatbuffers::DetachedBuffer rec = build_envelope_record(env, 1U);
  const flatbuffers::DetachedBuffer idx = filtered_index(v);
  const bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size())) &&
                  w.write_record(std::span<const std::uint8_t>(idx.data(), idx.size()));
  return w.finish() && ok;
}

// ---- text --------------------------------------------------------------------------------------------------

bool put(std::FILE* out, const std::string& s) {
  return std::fwrite(s.data(), 1, s.size(), out) == s.size();
}

std::string number(double v) {
  return v == static_cast<double>(static_cast<std::int64_t>(v)) ? fmt::format("{}", static_cast<std::int64_t>(v))
                                                                : fmt::format("{:.1f}", v);
}

std::string percent(std::uint64_t part, std::uint64_t whole) {
  return whole == 0 ? "0%" : fmt::format("{}%", (part * 100 + whole / 2) / whole);
}

// §12.2.4 `text --summary`: three lines.
std::string summary_text(const Summary& s) {
  std::string types;
  std::string bytes;
  for (const auto& [type, t] : s.types) {
    types += fmt::format("{}{} {}", types.empty() ? "" : " / ", type_name(type), t.count);
    bytes +=
        fmt::format("  {} {} ({})", type_name(type), si(static_cast<double>(t.bytes), "B"), percent(t.bytes, s.bytes));
  }
  const std::string gop =
      s.gop ? fmt::format("{}/{}/{}", number(s.gop->at(0)), number(s.gop->at(1)), number(s.gop->at(2))) : "-";
  std::string out = fmt::format("codec {}  frames {}{}  shown {}  RAPs {}  GOP {}\n", s.codec, s.frames,
                                types.empty() ? "" : " (" + types + ")", s.shown, s.raps, gop);
  out += fmt::format("bytes{}  total {}  avg {}/frame\n", bytes, si(static_cast<double>(s.bytes), "B"),
                     si(s.frames == 0 ? 0.0 : static_cast<double>(s.bytes) / static_cast<double>(s.frames), "B"));
  out += fmt::format("temporal layers {}  max temporal_id {}  fields {}  diagnostics {}\n", s.temporal_layers,
                     s.max_temporal_id, s.fields ? "yes" : "no", s.diagnostics);
  // §12.2.4 (#1539): a stream without timing gets a fourth line naming the assumed rate.
  if (s.frame_rate_assumed) {
    out += fmt::format("frame rate {} fps (assumed)", number(model::kAssumedFrameRate.fps()));
    if (s.bitrate_bps) {
      out += fmt::format("  bit rate {} (at the assumed rate)", si(*s.bitrate_bps, "bit/s"));
    }
    out += "\n";
  }
  return out;
}

bool write_gop_table(std::FILE* out, const std::vector<Gop>& gops, bool color) {
  Table t;
  for (const char* h : {"start", "length", "bytes"}) {
    t.add_column(h, Align::Right);
  }
  t.add_column("types");
  for (const Gop& g : gops) {
    std::string types;
    for (const auto& [type, n] : g.types) {
      types += fmt::format("{}{} {}", types.empty() ? "" : " ", type_name(type), n);
    }
    t.add_row({std::to_string(g.start), std::to_string(g.length), si(static_cast<double>(g.bytes), "B"), types});
  }
  return put(out, "\n") && t.write(out, color);
}

// A DOT digraph: one node per frame, one edge per declared reference, from the frame to the frame it references.
std::string dot_text(const fb::StreamIndex& idx) {
  std::string dot = "\ndigraph refs {\n";
  if (idx.frames() != nullptr) {
    for (const fb::FrameInfo* f : *idx.frames()) {
      const std::int32_t d = f->id() == nullptr ? 0 : f->id()->decode_index();
      dot += fmt::format("  {};\n", d);
      if (f->declared_refs() != nullptr) {
        for (const std::int32_t r : *f->declared_refs()) {
          dot += fmt::format("  {} -> {};\n", d, r);
        }
      }
    }
  }
  return dot + "}\n";
}

std::string validation_text(const std::vector<Diagnostic>& findings) {
  if (findings.empty()) {
    return "\nvalidation: no violations\n";
  }
  std::string lines = "\n";
  for (const Diagnostic& d : findings) {
    lines += fmt::format("{} {} {}\n", d.code, d.severity, d.message);
  }
  return lines;
}

bool write_text(std::FILE* out, const View& v, bool color) {
  bool ok = put(out, summary_text(v.summary));
  if (v.args->gop && ok) {
    ok = write_gop_table(out, v.gops, color);
  }
  if (v.args->refgraph && ok) {
    ok = put(out, dot_text(*v.idx));
  }
  if (v.args->validate && ok) {
    ok = put(out, validation_text(v.findings));
  }
  return ok;
}

// ---- driver ------------------------------------------------------------------------------------------------

ExitCode open_failure(ovt_status st, const std::string& path, std::vector<Diagnostic>& diags) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not recognised"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  // WI-1.224f: an encrypted selected track is refused by the core with CNT-0040 (exit 4, FR-CNT-008).
  if (st == OVT_E_UNSUPPORTED) {
    const ovt_Buffer last = ovt_last_error();
    flatbuffers::Verifier v(last.data, last.size);
    if (last.data != nullptr && last.size != 0 && v.VerifyBuffer<fb::Diagnostic>(nullptr)) {
      const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(last.data);
      if (d->code() != nullptr && d->code()->str() == "CNT-0040" && d->message() != nullptr) {
        std::string message = d->message()->str();
        if (message.starts_with("CNT-0040: ")) {
          message.erase(0, 10);  // the code travels in the diagnostic, not twice
        }
        diags.push_back(make_diag("Error", "CNT-0040", fmt::format("input '{}': {}", path, message)));
        return from_status(st);
      }
    }
  }
  diags.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason)));
  return from_status(st);
}

std::optional<UsageIssue> check_args(const IndexArgs& a, const Globals& g) {
  if (g.format == Format::Fb) {
    for (const auto& [on, flag] :
         {std::pair{a.summary, "--summary"}, std::pair{a.gop, "--gop"}, std::pair{a.refgraph, "--refgraph"}}) {
      if (on) {
        return UsageIssue{"CLI-0006", fmt::format("options {} and --format fb are mutually exclusive", flag),
                          "ovt index"};
      }
    }
  }
  if (a.summary && (a.with_units || a.with_headers)) {
    return UsageIssue{"CLI-0006",
                      fmt::format("options --summary and {} are mutually exclusive",
                                  a.with_units ? "--with-units" : "--with-headers"),
                      "ovt index"};
  }
  return std::nullopt;
}

struct Progress {
  ProgressReporter* reporter = nullptr;
};

void on_progress(const ovt_JobProgress* p, void* user) {
  auto* r = static_cast<Progress*>(user)->reporter;
  if (r != nullptr && p != nullptr && p->fraction >= 0.0) {
    r->update(p->fraction, p->done, p->total);
  }
}

struct Opened {
  std::unique_ptr<ovt_File, FileClose> file;
  std::unique_ptr<ovt_Container, ContainerClose> container;
  std::unique_ptr<ovt_Stream, StreamClose> stream;
};

ovt_status open_input(const std::string& file, int track, Opened& in) {
  ovt_File* f = nullptr;
  if (const ovt_status st = ovt_file_open(file.c_str(), &f); st != OVT_OK) {
    return st;
  }
  in.file.reset(f);
  ovt_Container* c = nullptr;
  if (const ovt_status st = open_container(in.file.get(), &c); st != OVT_OK) {
    return st;
  }
  in.container.reset(c);
  ovt_Stream* s = nullptr;
  if (const ovt_status st = ovt_stream_open(in.container.get(), track >= 0 ? track : -1, &s); st != OVT_OK) {
    return st;
  }
  in.stream.reset(s);
  return OVT_OK;
}

std::optional<Bytes> try_cache(const std::string& file, const Globals& g, ovt_Stream* stream) {
  const auto hash = file_source_hash(file);
  if (!hash) {
    return std::nullopt;
  }
  auto cached = cache_lookup(g.cache_dir, *hash, ovt_stream_codec(stream));
  if (cached) {
    log_message(OVT_LOG_INFO, "index", "cache hit");
  }
  return cached;
}

// Builds the index with progress and cancellation. Returns false when there is nothing to print.
bool build_fresh(const std::string& file, const Globals& g, IndexStderr err, ovt_Stream* stream, bool cacheable,
                 std::span<const std::uint8_t>& index, IndexOutcome& o) {
  log_message(OVT_LOG_DEBUG, "index", cacheable ? "cache miss" : "cache bypassed");
  ovt_Job* j = nullptr;
  if (ovt_job_create(&j) != OVT_OK) {
    o.code = ExitCode::Error;
    return false;
  }
  const std::unique_ptr<ovt_Job, JobFree> job(j);
  set_cancel_hook([](void* p) { ovt_job_cancel(static_cast<ovt_Job*>(p)); }, job.get());
  ProgressReporter reporter(err.err, err.tty, "index", "units");
  Progress progress{g.progress ? &reporter : nullptr};
  ovt_job_set_progress_callback(job.get(), &on_progress, &progress);
  // §12.1.3: a cancelled build still prints what it indexed (exit 7).
  static_cast<void>(ovt_stream_set_index_flags(stream, OVT_INDEX_ALLOW_PARTIAL));
  // #2072: no caller copy; the index is read from the stream's own buffer (valid until the stream closes).
  const ovt_status st = ovt_stream_build_index(stream, job.get(), nullptr);
  const ovt_Buffer built = ovt_stream_index(stream);
  index =
      built.data == nullptr ? std::span<const std::uint8_t>() : std::span<const std::uint8_t>(built.data, built.size);
  if (g.progress) {
    reporter.finish();
  }
  const bool cancelled = st == OVT_E_CANCELLED || ovt_job_is_cancelled(job.get()) != 0;
  if (st != OVT_OK || index.empty()) {
    o.code = cancelled ? ExitCode::Cancelled : from_status(st);
    o.diagnostics.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", file, ovt_status_string(st))));
    return false;
  }
  if (cancelled) {
    o.code = ExitCode::Cancelled;
  } else if (cacheable) {
    cache_store(g.cache_dir, index);
  }
  return true;
}

View make_view(const IndexArgs& args, const Globals& g, std::span<const std::uint8_t> index, IndexOutcome& o) {
  View v;
  v.args = &args;
  v.with_units = args.with_units_opt->count() > 0 ? args.with_units : g.format == Format::Fb;
  v.buf = index;
  v.idx = flatbuffers::GetRoot<fb::StreamIndex>(index.data());
  v.gops = gops_of(*v.idx);
  v.summary = summarize(*v.idx, v.gops);
  if (args.validate) {
    bool has_error = false;
    ovt_status st = OVT_OK;
    v.findings = validate(index, has_error, st);
    if (st != OVT_OK && o.code == ExitCode::Ok) {
      o.code = from_status(st);
    } else if (has_error && o.code == ExitCode::Ok) {
      o.code = ExitCode::Corrupt;
    }
  }
  return v;
}

bool emit(std::FILE* out, const Globals& g, const Envelope& env, const View& v) {
  switch (g.format) {
    case Format::Json:
      return write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) { write_json_result(w, v); });
    case Format::Fb:
      return write_fb(out, env, v);
    default:
      return write_text(out, v, g.color == ColorMode::Always);
  }
}

void timing_footer(std::FILE* err, const Timing& t, bool hit) {
  std::string line = "timing:";
  for (const auto& [name, value] : t.values) {
    line += fmt::format(" {}={:.1f}", name, value);
  }
  line += fmt::format(" cache_hit={}\n", hit ? "true" : "false");
  static_cast<void>(std::fwrite(line.data(), 1, line.size(), err));
}

}  // namespace

bool load_index(const std::string& file, int track, bool rebuild, const Globals& g, IndexStderr err, LoadedIndex& out,
                IndexOutcome& o, bool keep_stream) {
  // The stream stays open in `out`: a fresh index is read from its buffer, not copied (#2072).
  auto opened = std::make_shared<Opened>();
  Opened& in = *opened;
  if (const ovt_status st = open_input(file, track, in); st != OVT_OK) {
    o.code = open_failure(st, file, o.diagnostics);
    return false;
  }
  out.owner = opened;
  out.file_size = ovt_container_size(in.container.get());

  // Cache lookup (§6.7; FR-CLI-006). §12.2.4: only the default track is cached.
  const bool cacheable = !g.no_cache && track < 0;
  const Clock::time_point t_index = Clock::now();
  if (cacheable && !rebuild) {
    if (auto cached = try_cache(file, g, in.stream.get())) {
      out.bytes = std::move(*cached);
      out.view = out.bytes;
      out.cache_hit = true;
    }
  }
  if (!out.cache_hit && !build_fresh(file, g, err, in.stream.get(), cacheable, out.view, o)) {
    return false;
  }
  if (!keep_stream && !out.cache_hit) {
    out.bytes.assign(out.view.begin(), out.view.end());
    out.view = out.bytes;
    out.owner.reset();
  }
  out.index_ms = ms_since(t_index);
  return true;
}

void add_index_command(Cli& cli, IndexArgs& args) {
  args.app =
      cli.app().add_subcommand("index", "Build or read the StreamIndex (frames, RAPs, sizes, refs); warms the cache");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file")->required();
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  a.add_flag("--rebuild", args.rebuild, "Ignore a cached index and rebuild");
  a.add_flag("--summary", args.summary, "Print only counts (frames, RAPs, GOP lengths, types, bytes, layers)");
  args.with_units_opt =
      a.add_flag("--with-units", args.with_units, "Include units[] (default: on for fb, off for json)");
  a.add_flag("--with-headers", args.with_headers, "Include Unit.header trees");
  a.add_flag("--gop", args.gop, "Add gops[]: one record per RAP-to-RAP span");
  a.add_flag("--refgraph", args.refgraph, "Add refgraph[] (text: a DOT digraph) from FrameInfo.declared_refs");
  a.add_flag("--validate", args.validate, "Run the chapter 06 §6.9 StreamIndex rules (exit 5 on an Error finding)");
}

IndexOutcome run_index(const IndexArgs& args, const Globals& g, std::FILE* out, IndexStderr err) {
  IndexOutcome o;
  const Clock::time_point t0 = Clock::now();
  if (auto bad = check_args(args, g)) {
    o.usage = std::move(bad);
    return o;
  }
  LoadedIndex li;
  if (!load_index(args.file, args.track, args.rebuild, g, err, li, o, true)) {
    return o;
  }
  const std::span<const std::uint8_t> index = li.view;
  const bool hit = li.cache_hit;
  const double index_ms = li.index_ms;

  const View v = make_view(args, g, index, o);
  Envelope env;
  env.command = "index";
  env.input = EnvelopeInput{args.file, li.file_size, {}};
  if (v.idx->source_hash() != nullptr) {
    env.input->source_hash.assign(v.idx->source_hash()->begin(), v.idx->source_hash()->end());
  }
  env.diagnostics = o.diagnostics;
  env.diagnostics.insert(env.diagnostics.end(), v.findings.begin(), v.findings.end());
  env.status = o.code;
  if (g.time) {
    env.timing = Timing{{{"index_ms", index_ms}, {"wall_ms", ms_since(t0)}}, hit};
  }
  o.write_failed = !emit(out, g, env, v);
  if (env.timing && g.format != Format::Json) {  // §12.1.2: a `timing:` footer on stderr (fb carries no timing)
    timing_footer(err.err, *env.timing, hit);
  }
  if (g.format == Format::Json || g.format == Format::Fb) {
    o.diagnostics = std::move(env.diagnostics);
  }
  return o;
}

}  // namespace ovt::cli::cmd

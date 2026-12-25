// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt info` (chapter 12 §12.2.1, WI-1.502). Reads container headers only: the TrackInfo views of
// ovt_container_track_info, the top-level box order (fast start), the ftyp brands and the colour view.
//
// SPEC-ASSUMPTION(#783, pass 27): (1) while ovt_container_hdr_metadata (WI-1.223) or ovt_stream_index_summary
// answers anything but OVT_OK for a track (a container format without the HDR view, a track the index cannot be
// built for), `tracks[].color` / `index_summary` are omitted and one Info diagnostic (CLI-0012,
// "'{field}' omitted: {reason}") names the field; the exit status stays 0. (2) chroma_format and the bit depths are not
// in TrackInfo, so they are omitted until the index provides them. (3) input.source_hash is empty: the hash is
// module-internal.
// SPEC-ASSUMPTION(#1361): with --full the index of the first reported video track is built in process
// (ovt_stream_build_index, no job) and `index_summary` is the §12.2.1 rendering of the IndexSummary table that
// ovt_stream_index_summary (WI-1.125c) returns: `frames`, `units`, `raps`, `hidden_frames`, `gop_len_max`, and the
// stats vector as the two maps `frame_types` and `avg_frame_bytes` keyed by FrameType name, in FrameType order. The
// §12.2.1 "(uses cache)" of --full is not honoured: the summary is computed from the stream handle's own index and the
// public API has no way to seat a cached StreamIndex in a handle.
// SPEC-ASSUMPTION(#1554): every reader lists its tracks; an elementary stream's single track (timescale 0) shows only
// index, handler and codec. A video track without a container HDR view takes `color` from ovt_stream_color, which
// needs the index: with --full it is built once per track, without it CLI-0012 names the field and the reason.

#include "cmd/info.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "input_open.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/color.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

constexpr std::uint32_t kMaxFtypBytes = 4096;

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};

// A caller-owned ovt_Buffer copied into a vector and released.
std::vector<std::uint8_t> take(ovt_Buffer& b) {
  std::vector<std::uint8_t> v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return v;
}

struct Color {
  ovt_ColorDescription c{};
};

struct Track {
  std::vector<std::uint8_t> buf;
  std::optional<Color> color;
  // No container HDR view (OVT_E_UNSUPPORTED): the colour can only come from ovt_stream_color, which needs the
  // index (WI-1.240c, #1554).
  bool needs_stream_color = false;

  [[nodiscard]] const fb::TrackInfo& info() const { return *flatbuffers::GetRoot<fb::TrackInfo>(buf.data()); }
};

struct Info {
  std::string format;
  std::vector<std::string> brands;
  double duration_s = 0;
  std::uint64_t size = 0;
  bool fragmented = false;
  bool encrypted = false;
  bool fast_start = false;
  std::vector<Track> tracks;          // the tracks to report (video only unless --all-tracks)
  std::vector<std::uint8_t> summary;  // the IndexSummary of --full; empty when omitted

  [[nodiscard]] const fb::IndexSummary* index_summary() const {
    return summary.empty() ? nullptr : flatbuffers::GetRoot<fb::IndexSummary>(summary.data());
  }
};

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

std::string str(const flatbuffers::String* s) {
  return s == nullptr ? std::string() : s->str();
}

// ---- container probing -------------------------------------------------------------------------------------

std::vector<std::string> parse_brands(const std::vector<std::uint8_t>& ftyp) {
  std::vector<std::string> out;
  // size(4) type(4) major(4) minor(4) compatible(4 each)
  if (ftyp.size() < 16) {
    return out;
  }
  const auto brand = [&](std::size_t at) {
    return std::string(ftyp.begin() + static_cast<std::ptrdiff_t>(at),
                       ftyp.begin() + static_cast<std::ptrdiff_t>(at + 4));
  };
  out.push_back(brand(8));
  for (std::size_t at = 16; at + 4 <= ftyp.size(); at += 4) {
    out.push_back(brand(at));
  }
  return out;
}

void read_top_level(ovt_Container* c, Info& info) {
  const ovt_Buffer tree_buf = ovt_container_tree(c);
  if (tree_buf.data == nullptr) {
    return;
  }
  const auto* tree = flatbuffers::GetRoot<fb::ContainerTree>(tree_buf.data);
  if (tree->root() == nullptr) {
    return;
  }
  std::optional<std::size_t> moov;
  std::optional<std::size_t> mdat;
  std::size_t pos = 0;
  for (const fb::BoxNode* box : *tree->root()) {
    const std::string cc = str(box->fourcc());
    if (cc == "ftyp" && info.brands.empty() && box->file_span() != nullptr) {
      const auto len = static_cast<std::uint32_t>(std::min<std::uint64_t>(box->file_span()->length(), kMaxFtypBytes));
      ovt_Buffer b{nullptr, 0};
      if (ovt_container_bytes(c, box->file_span()->offset(), len, &b) == OVT_OK) {
        info.brands = parse_brands(take(b));
      }
    } else if (cc == "moov" && !moov) {
      moov = pos;
    } else if (cc == "mdat" && !mdat) {
      mdat = pos;
    }
    ++pos;
  }
  info.fast_start = moov && (!mdat || *moov < *mdat);
}

// The colour view of one track; false when the view is unavailable (reported by the caller).
ovt_status read_color(ovt_Container* c, int index, Color& out) {
  ovt_Buffer b{nullptr, 0};
  out.c = ovt_ColorDescription{};
  const ovt_status st = ovt_container_hdr_metadata(c, index, nullptr, &b, &out.c);
  static_cast<void>(take(b));
  return st;
}

// Matroska reports `sample_count` 0 until the track's SampleTable is built (§8.6.7, #1358): a command that prints the
// count asks for the table first. Other formats fill it in track_info.
void count_samples(ovt_Container* c, int track) {
  if (std::string_view(ovt_container_format(c)) == "ebml") {
    ovt_Buffer b{nullptr, 0};
    static_cast<void>(ovt_container_sample_table(c, track, 0, 0, &b));
    static_cast<void>(take(b));
  }
}

void collect_tracks(ovt_Container* c, const InfoArgs& args, Info& info, std::vector<Diagnostic>& diags) {
  const int count = ovt_container_track_count(c);
  bool color_missing = false;
  for (int i = 0; i < count; ++i) {
    ovt_Buffer b{nullptr, 0};
    count_samples(c, i);
    if (ovt_container_track_info(c, i, &b) != OVT_OK) {
      continue;
    }
    Track t;
    t.buf = take(b);
    const fb::TrackInfo& ti = t.info();
    info.duration_s = std::max(info.duration_s, ti.duration_seconds());
    info.fragmented = info.fragmented || ti.is_fragmented();
    info.encrypted = info.encrypted || ti.is_encrypted();
    const bool video = ti.handler() == fb::HandlerType::Video;
    if (!video && !args.all_tracks) {
      continue;
    }
    if (video) {
      Color col;
      const ovt_status st = read_color(c, i, col);
      if (st == OVT_OK) {
        t.color = col;
      } else if (st == OVT_E_UNSUPPORTED) {
        t.needs_stream_color = true;
      } else {
        color_missing = true;
      }
    }
    info.tracks.push_back(std::move(t));
  }
  if (color_missing) {
    diags.push_back(make_diag("Info", "CLI-0012",
                              "'tracks[].color' omitted: the HDR metadata view is not available for this container"));
  }
}

std::string color_omitted(const Track& t, std::string_view reason) {
  return fmt::format("'tracks[{}].color' omitted: {}", t.info().index(), reason);
}

// Builds the index of one track for --full. OVT_OK with the open, indexed stream in `out`.
ovt_status open_indexed(ovt_Container* c, const Track& t, std::unique_ptr<ovt_Stream, StreamClose>& out) {
  ovt_Stream* raw = nullptr;
  if (const ovt_status opened = ovt_stream_open(c, static_cast<int>(t.info().index()), &raw); opened != OVT_OK) {
    return opened;
  }
  out.reset(raw);
  ovt_Buffer index{nullptr, 0};
  const ovt_status built = ovt_stream_build_index(out.get(), nullptr, &index);
  static_cast<void>(take(index));
  return built;
}

// The stream colour of a track without a container HDR view (WI-1.240c, #1554): from ovt_stream_color with --full,
// else one CLI-0012 naming the track, because the call needs the index (OVT_E_INVALID_ARG before it is built).
void stream_color(ovt_Stream* stream, ovt_status built, Track& t, std::vector<Diagnostic>& diags) {
  ovt_ColorDescription color{};
  color.struct_size = sizeof color;
  const ovt_status st = built == OVT_OK ? ovt_stream_color(stream, &color) : built;
  if (st == OVT_OK) {
    t.color = Color{color};
    return;
  }
  diags.push_back(
      make_diag("Info", "CLI-0012",
                color_omitted(t, fmt::format("the stream colour is not available ({})", ovt_status_string(st)))));
}

// --full: builds the index of the first reported video track for its IndexSummary, and of every video track whose
// colour needs ovt_stream_color; each index is built once. CLI-0012 for what cannot be had.
void index_tracks(ovt_Container* c, Info& info, std::vector<Diagnostic>& diags) {
  std::string reason = "no video track to index";
  bool first_video = true;
  for (Track& t : info.tracks) {
    if (t.info().handler() != fb::HandlerType::Video) {
      continue;
    }
    const bool summary = first_video;
    first_video = false;
    if (!summary && !t.needs_stream_color) {
      continue;
    }
    std::unique_ptr<ovt_Stream, StreamClose> stream;
    const ovt_status built = open_indexed(c, t, stream);
    if (t.needs_stream_color) {
      stream_color(stream.get(), built, t, diags);
    }
    if (!summary) {
      continue;
    }
    if (stream == nullptr) {
      reason = fmt::format("the track cannot be indexed ({})", ovt_status_string(built));
      continue;
    }
    ovt_Buffer b{nullptr, 0};
    const ovt_status st = built == OVT_OK ? ovt_stream_index_summary(stream.get(), &b) : built;
    if (st == OVT_OK) {
      info.summary = take(b);
      reason.clear();
    } else {
      reason = fmt::format("the index summary is not available ({})", ovt_status_string(st));
    }
  }
  if (!reason.empty()) {
    diags.push_back(make_diag("Info", "CLI-0012", "'index_summary' omitted: " + reason));
  }
}

// Without --full: the tracks whose colour only ovt_stream_color can give say so.
void note_stream_colors(const Info& info, std::vector<Diagnostic>& diags) {
  for (const Track& t : info.tracks) {
    if (t.needs_stream_color) {
      diags.push_back(
          make_diag("Info", "CLI-0012", color_omitted(t, "the stream colour needs the index (run with --full)")));
    }
  }
}

// ---- rendering ---------------------------------------------------------------------------------------------

struct Rect {
  std::int64_t x = 0;
  std::int64_t y = 0;
  std::int64_t w = 0;
  std::int64_t h = 0;
};

double ratio(const flatbuffers::Vector<std::uint32_t>& v, flatbuffers::uoffset_t n) {
  return v.Get(n + 1) == 0 ? 0.0 : static_cast<double>(v.Get(n)) / static_cast<double>(v.Get(n + 1));
}

Rect coded_rect(const fb::TrackInfo& t) {
  return {0, 0, t.coded_width(), t.coded_height()};
}

// `clap` (cleanApertureWidth/Height/HorizOff/VertOff as fractions) mapped onto the coded size.
Rect crop_rect(const fb::TrackInfo& t) {
  const Rect coded = coded_rect(t);
  const auto* clap = t.clean_aperture();
  if (clap == nullptr || clap->size() < 8) {
    return coded;
  }
  const double w = ratio(*clap, 0);
  const double h = ratio(*clap, 2);
  const double cx = static_cast<double>(coded.w) / 2.0 + ratio(*clap, 4);
  const double cy = static_cast<double>(coded.h) / 2.0 + ratio(*clap, 6);
  return {std::llround(cx - w / 2.0), std::llround(cy - h / 2.0), std::llround(w), std::llround(h)};
}

// sample_count / duration as a reduced fraction of timescale units; empty when unknown.
std::string fps_of(const fb::TrackInfo& t) {
  if (t.sample_count() == 0 || t.duration() == 0 || t.timescale() == 0) {
    return "";
  }
  const std::uint64_t num = t.sample_count() * t.timescale();
  const std::uint64_t den = t.duration();
  const std::uint64_t g = std::gcd(num, den);
  const std::uint64_t n = num / g;
  const std::uint64_t d = den / g;
  return d == 1 ? std::to_string(n) : fmt::format("{}/{}", n, d);
}

void write_rect(JsonWriter& w, std::string_view name, const Rect& r) {
  w.key(name);
  w.begin_object();
  w.key("x");
  w.integer(r.x);
  w.key("y");
  w.integer(r.y);
  w.key("w");
  w.integer(r.w);
  w.key("h");
  w.integer(r.h);
  w.end_object();
}

void write_color(JsonWriter& w, const ovt_ColorDescription& c) {
  w.key("color");
  w.begin_object();
  w.key("primaries");
  w.unsigned_integer(c.primaries);
  w.key("transfer");
  w.unsigned_integer(c.transfer);
  w.key("matrix");
  w.unsigned_integer(c.matrix);
  w.key("full_range");
  w.unsigned_integer(c.full_range);
  w.key("max_cll");
  w.unsigned_integer(c.max_cll);
  w.key("max_fall");
  w.unsigned_integer(c.max_fall);
  w.key("mdcv_max_luminance");
  w.unsigned_integer(c.mdcv_max_luminance);
  w.key("has_hdr10plus");
  w.boolean(c.has_hdr10plus != 0);
  w.key("has_dolby_vision");
  w.boolean(c.has_dolby_vision != 0);
  w.end_object();
}

// An elementary stream's single TrackInfo (timescale 0, #1554) has no sample entry, size, timing or language: those
// fields are left out rather than shown as zeros.
bool elementary(const fb::TrackInfo& t) {
  return t.timescale() == 0;
}

// The handler as written (hdlr), else the short name of the HandlerType (MPEG-TS PIDs carry no fourcc).
std::string handler_of(const fb::TrackInfo& t) {
  std::string fourcc = str(t.handler_fourcc());
  if (!fourcc.empty()) {
    return fourcc;
  }
  switch (t.handler()) {
    case fb::HandlerType::Video:
      return "vide";
    case fb::HandlerType::Audio:
      return "soun";
    default:
      return "data";  // an MPEG-TS PID of another or unknown stream_type (#1554)
  }
}

void write_track(JsonWriter& w, const Track& tr) {
  const fb::TrackInfo& t = tr.info();
  w.begin_object();
  w.key("index");
  w.unsigned_integer(t.index());
  w.key("handler");
  w.string(handler_of(t));
  w.key("codec");
  w.string(fb::EnumNameCodec(t.codec()));
  if (!elementary(t)) {
    w.key("codec_string");
    w.string(str(t.codec_string()));
    write_rect(w, "coded_size", coded_rect(t));
    write_rect(w, "crop", crop_rect(t));
    if (const std::string fps = fps_of(t); !fps.empty()) {
      w.key("fps");
      w.string(fps);
    }
    w.key("sample_count");
    w.unsigned_integer(t.sample_count());
    w.key("bitrate_bps");
    w.unsigned_integer(t.bitrate_avg_bps());
    w.key("language");
    w.string(str(t.language()));
  }
  if (tr.color) {
    write_color(w, tr.color->c);
  }
  w.end_object();
}

// §12.2.1: the IndexSummary table as `index_summary`, its stats as two maps keyed by FrameType name.
void write_index_summary(JsonWriter& w, const fb::IndexSummary& s) {
  w.key("index_summary");
  w.begin_object();
  for (const auto& [k, v] :
       {std::pair{"frames", s.frames()}, std::pair{"units", s.units()}, std::pair{"raps", s.raps()},
        std::pair{"hidden_frames", s.hidden_frames()}, std::pair{"gop_len_max", s.gop_len_max()}}) {
    w.key(k);
    w.unsigned_integer(v);
  }
  for (const auto& [name, avg] : {std::pair{"frame_types", false}, std::pair{"avg_frame_bytes", true}}) {
    w.key(name);
    w.begin_object();
    if (s.stats() != nullptr) {
      for (const fb::FrameTypeStat* st : *s.stats()) {
        w.key(fb::EnumNameFrameType(st->type()));
        w.unsigned_integer(avg ? st->avg_bytes() : st->count());
      }
    }
    w.end_object();
  }
  w.end_object();
}

void write_json_result(JsonWriter& w, const Info& info) {
  w.begin_object();
  w.key("format");
  w.string(info.format);
  w.key("brands");
  w.begin_array();
  for (const std::string& b : info.brands) {
    w.string(b);
  }
  w.end_array();
  w.key("duration_s");
  w.number(info.duration_s);
  w.key("size_bytes");
  w.unsigned_integer(info.size);
  w.key("fragmented");
  w.boolean(info.fragmented);
  w.key("encrypted");
  w.boolean(info.encrypted);
  w.key("fast_start");
  w.boolean(info.fast_start);
  w.key("tracks");
  w.begin_array();
  for (const Track& t : info.tracks) {
    write_track(w, t);
  }
  w.end_array();
  if (const fb::IndexSummary* s = info.index_summary(); s != nullptr) {
    write_index_summary(w, *s);
  }
  w.end_object();
}

bool put(std::FILE* out, const std::string& s) {
  return std::fwrite(s.data(), 1, s.size(), out) == s.size();
}

// --full: one block after the track table; types in FrameType order as "I 60 (240.0 kB avg)".
std::string summary_text(const fb::IndexSummary& s) {
  std::string types;
  if (s.stats() != nullptr) {
    for (const fb::FrameTypeStat* st : *s.stats()) {
      types += fmt::format("{}{} {} ({} avg)", types.empty() ? "" : ", ", fb::EnumNameFrameType(st->type()),
                           st->count(), si(static_cast<double>(st->avg_bytes()), "B"));
    }
  }
  return fmt::format("\nindex     {} frames, {} units, {} RAPs, {} hidden, longest GOP {}\ntypes     {}\n", s.frames(),
                     s.units(), s.raps(), s.hidden_frames(), s.gop_len_max(), types.empty() ? "-" : types);
}

// One row of the text track table; an elementary stream's track has only its index, handler, codec and colour.
std::vector<std::string> track_row(const Track& tr) {
  const fb::TrackInfo& t = tr.info();
  const std::string transfer = tr.color ? std::to_string(tr.color->c.transfer) : "-";
  if (elementary(t)) {
    return {
        std::to_string(t.index()), handler_of(t), fb::EnumNameCodec(t.codec()), "-", "-", "-", "-", "-", "-", transfer};
  }
  const std::string fps = fps_of(t);
  return {std::to_string(t.index()),
          handler_of(t),
          fb::EnumNameCodec(t.codec()),
          str(t.codec_string()),
          fmt::format("{}x{}", t.coded_width(), t.coded_height()),
          fps.empty() ? "-" : fps,
          std::to_string(t.sample_count()),
          t.bitrate_avg_bps() == 0 ? "-" : si(static_cast<double>(t.bitrate_avg_bps()), "bps"),
          str(t.language()),
          transfer};
}

bool write_text(std::FILE* out, const Info& info, bool color) {
  std::string flags;
  for (const auto& [on, name] : {std::pair{info.fragmented, "fragmented"}, std::pair{info.encrypted, "encrypted"},
                                 std::pair{info.fast_start, "fast start"}}) {
    if (on) {
      flags += (flags.empty() ? "" : ", ") + std::string(name);
    }
  }
  std::string brands;
  for (const std::string& b : info.brands) {
    brands += (brands.empty() ? "" : " ") + b;
  }
  const std::string head = fmt::format("format    {}\nbrands    {}\nduration  {}\nsize      {}\nflags     {}\n",
                                       info.format, brands.empty() ? "-" : brands, hms(info.duration_s),
                                       si(static_cast<double>(info.size), "B"), flags.empty() ? "-" : flags);
  Table table;
  for (const char* h : {"#", "handler", "codec", "codec string"}) {
    table.add_column(h);
  }
  for (const char* h : {"size", "fps", "samples", "bitrate"}) {
    table.add_column(h, Align::Right);
  }
  table.add_column("lang");
  table.add_column("transfer");
  for (const Track& tr : info.tracks) {
    table.add_row(track_row(tr));
  }
  if (!put(out, head + (info.tracks.empty() ? "" : "\n")) || (!info.tracks.empty() && !table.write(out, color))) {
    return false;
  }
  const fb::IndexSummary* s = info.index_summary();
  return s == nullptr || put(out, summary_text(*s));
}

flatbuffers::DetachedBuffer build_root(const Info& info, const std::string& path) {
  fb::ContainerRootT root;
  root.schema_version = 1;
  root.tree = std::make_unique<fb::ContainerTreeT>();
  root.tree->format = info.format;
  for (const Track& t : info.tracks) {
    root.tree->tracks.emplace_back(t.info().UnPack());
  }
  root.file_size = info.size;
  const std::size_t slash = path.find_last_of("/\\");
  root.file_name = slash == std::string::npos ? path : path.substr(slash + 1);
  root.brands = info.brands;
  root.is_fragmented = info.fragmented;
  root.is_encrypted = info.encrypted;
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(fb::ContainerRoot::Pack(fbb, &root), "OVTC");
  return fbb.Release();
}

bool emit(const Globals& g, std::FILE* out, const Envelope& env, const Info& info, bool color) {
  if (g.format == Format::Json) {
    return write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) { write_json_result(w, info); });
  }
  if (g.format == Format::Fb) {
    FbStreamWriter w(out);
    const flatbuffers::DetachedBuffer rec = build_envelope_record(env, 1U);
    const flatbuffers::DetachedBuffer root = build_root(info, env.input ? env.input->path : std::string());
    const bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size())) &&
                    w.write_record(std::span<const std::uint8_t>(root.data(), root.size()));
    return w.finish() && ok;
  }
  return write_text(out, info, color);
}

ExitCode open_failure(ovt_status st, const std::string& path, std::vector<Diagnostic>& diags) {
  if (auto raw = raw_open_diagnostic()) {  // CNT-RAW-0002: the candidate geometries (FR-CLI-012)
    diags.push_back(std::move(*raw));
    // §12.1.5: exit 4 with --raw-candidates; otherwise OVT_E_INVALID_ARG's exit 2 (§8.6.6 step 5).
    return input_options().raw_candidates ? ExitCode::Unsupported : ExitCode::Usage;
  }
  if (auto format = format_open_diagnostic()) {  // CNT-OBU-0001: why the bytes are no readable format (#1484)
    diags.push_back(std::move(*format));
  }
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not recognised"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  diags.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason)));
  return from_status(st);
}

}  // namespace

void add_info_command(Cli& cli, InfoArgs& args) {
  args.app = cli.app().add_subcommand("info", "Container summary: tracks, codecs, HDR flags (no pixel decoding)");
  args.app->add_option("file", args.file, "Input file")->required();
  args.app->add_flag("--full", args.full, "Also build the StreamIndex (uses the cache) for exact frame statistics");
  args.app->add_flag("--all-tracks", args.all_tracks, "Include audio, subtitle and metadata tracks");
}

InfoOutcome run_info(const InfoArgs& args, const Globals& g, std::FILE* out) {
  InfoOutcome o;
  ovt_File* file_raw = nullptr;
  if (const ovt_status st = ovt_file_open(args.file.c_str(), &file_raw); st != OVT_OK) {
    o.code = open_failure(st, args.file, o.diagnostics);
    return o;
  }
  const std::unique_ptr<ovt_File, FileClose> file(file_raw);
  ovt_Container* c_raw = nullptr;
  if (const ovt_status st = open_container(file.get(), &c_raw); st != OVT_OK) {
    o.code = open_failure(st, args.file, o.diagnostics);
    return o;
  }
  const std::unique_ptr<ovt_Container, ContainerClose> container(c_raw);

  Info info;
  const char* format = ovt_container_format(container.get());
  info.format = format == nullptr ? "" : format;
  info.size = ovt_container_size(container.get());
  read_top_level(container.get(), info);
  collect_tracks(container.get(), args, info, o.diagnostics);
  if (args.full) {
    index_tracks(container.get(), info, o.diagnostics);
  } else {
    note_stream_colors(info, o.diagnostics);
  }

  Envelope env;
  env.command = "info";
  env.input = EnvelopeInput{args.file, info.size, {}};
  env.diagnostics = o.diagnostics;
  env.status = ExitCode::Ok;
  o.write_failed = !emit(g, out, env, info, g.color == ColorMode::Always);
  return o;
}

}  // namespace ovt::cli::cmd

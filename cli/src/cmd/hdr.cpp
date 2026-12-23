// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt hdr` (chapter 12 §12.2.11, WI-3.532). The result is an HdrReport (chapter 06 §6.3):
//   --metadata (default)  `declared` = the track's ovt_ColorDescription (ovt_container_hdr_metadata, WI-1.223) as its
//                         44-byte struct image plus `declared_json`; `sources` = the signals the container probe found
//                         present; `conflicts` = the HdrMetadata findings (CNT-50xx: box versus bitstream).
//   --measure             a software decode of the selected frames (display order, §12.1.5 selectors, film grain
//                         applied, coded bit depth) and ovt_hdr_measure per picture → `measures`; the CTA-861.3
//                         sequence values `max_cll_measured` / `max_fall_measured` are the maxima over the frames.
//   --dynamic             one HdrDynamicRecord per selected frame and dynamic-metadata kind the stream carries
//                         (`hdr10plus`: an ST 2094-40 T.35 SEI / metadata OBU; `dv_rpu`: an H.265 NAL 62 or an AV1
//                         Dolby T.35 OBU), read from the StreamIndex units of the frame.
//   --compare-declared    VQ-HDR-0002 (Warning) per quantity when the measured sequence value exceeds the declared one
//                         by more than 5 % (chapter 09 §9.11.4); appended to `conflicts` and the envelope.
// A stream without a container HDR view (elementary streams, Role B containers) takes `declared` from the first
// decoded picture when --measure runs (source "decoder"), else leaves it empty with one CLI-0012 Info.

#include "cmd/hdr.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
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
#include "ovt/color.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/status.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "syntax/common/h273_names.h"

namespace ovt::cli::cmd {

namespace {

using Bytes = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;

constexpr const char* kCommand = "ovt hdr";
constexpr std::string_view kHdr10Plus = "hdr10plus";
constexpr std::string_view kDvRpu = "dv_rpu";
constexpr double kExceedFraction = 0.05;  // VQ-HDR-0002: measured > declared × 1.05

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};
struct DecoderClose {
  void operator()(ovt_Decoder* d) const noexcept { ovt_decoder_close(d); }
};
struct PictureRelease {
  void operator()(ovt_Picture* p) const noexcept { ovt_picture_release(p); }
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
  return UsageIssue{std::move(code), std::move(message), kCommand};
}

double ms_since(Clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

// A caller-owned ovt_Buffer copied into a vector and released.
Bytes take(ovt_Buffer& b) {
  Bytes v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return v;
}

std::string_view sv(const flatbuffers::String* s) {
  return s == nullptr ? std::string_view() : s->string_view();
}

// ---- the report under construction ------------------------------------------------------------------------------

struct Report {
  std::optional<ovt_ColorDescription> declared;
  std::string declared_source;  // "container" (ovt_container_hdr_metadata) or "decoder" (the first picture)
  std::vector<std::string> sources;
  std::vector<Diagnostic> conflicts;
  std::vector<std::unique_ptr<fb::HdrFrameMeasureT>> measures;
  float max_cll_measured = 0;
  float max_fall_measured = 0;
  std::vector<std::unique_ptr<fb::HdrDynamicRecordT>> dynamic;
  float threshold_nits = 0;
  // --time
  double index_ms = 0;
  double decode_ms = 0;
};

// The §0.5.6 struct image of HdrReport.declared / HdrMetadata.color: the 44 bytes little-endian. The build hosts
// (x86-64, arm64) are little-endian, so the in-memory struct is the image.
static_assert(std::endian::native == std::endian::little, "HdrReport.declared is the little-endian struct image");
static_assert(sizeof(ovt_ColorDescription) == 44, "HdrReport.declared is the 44-byte ovt_ColorDescription image");

Bytes color_image(const ovt_ColorDescription& c) {
  Bytes image(sizeof(ovt_ColorDescription));
  std::memcpy(image.data(), &c, sizeof(ovt_ColorDescription));
  return image;
}

ovt_ColorDescription color_from_image(const flatbuffers::Vector<std::uint8_t>& image) {
  ovt_ColorDescription c{};
  std::memcpy(&c, image.data(), std::min<std::size_t>(image.size(), sizeof(ovt_ColorDescription)));
  c.struct_size = sizeof(ovt_ColorDescription);
  return c;
}

// `declared_json`: every member of ovt_ColorDescription (§0.5.6) by name, in declaration order; the H.273 names of the
// code points are added for readers (`primaries_name`, ...). One line, no spaces: determinism (§0.7.5).
std::string declared_json(const ovt_ColorDescription& c) {
  const auto name = [](std::string_view n) { return n.empty() ? std::string_view("Reserved") : n; };
  std::string s = fmt::format(
      R"({{"primaries":{},"primaries_name":"{}","transfer":{},"transfer_name":"{}","matrix":{},"matrix_name":"{}",)"
      R"("full_range":{},"chroma_siting":{},"chroma_format":{},"bit_depth":{},)",
      c.primaries, name(syntax::h273_colour_primaries_name(c.primaries)), c.transfer,
      name(syntax::h273_transfer_characteristics_name(c.transfer)), c.matrix,
      name(syntax::h273_matrix_coefficients_name(c.matrix)), c.full_range, c.chroma_siting, c.chroma_format,
      c.bit_depth);
  s += fmt::format(R"("mdcv_primaries":[[{},{}],[{},{}],[{},{}]],"mdcv_white_point":[{},{}],)", c.mdcv_primaries[0][0],
                   c.mdcv_primaries[0][1], c.mdcv_primaries[1][0], c.mdcv_primaries[1][1], c.mdcv_primaries[2][0],
                   c.mdcv_primaries[2][1], c.mdcv_white_point[0], c.mdcv_white_point[1]);
  s += fmt::format(R"("mdcv_max_luminance":{},"mdcv_min_luminance":{},"max_cll":{},"max_fall":{},)",
                   c.mdcv_max_luminance, c.mdcv_min_luminance, c.max_cll, c.max_fall);
  s += fmt::format(R"("has_hdr10plus":{},"has_dolby_vision":{},"dv_profile":{},"dv_level":{}}})",
                   c.has_hdr10plus != 0 ? "true" : "false", c.has_dolby_vision != 0 ? "true" : "false", c.dv_profile,
                   c.dv_level);
  return s;
}

// ---- declared metadata --------------------------------------------------------------------------------------------

// The track of the container views when -t is not given: the first video track, else 0 (as `ovt probe`).
int first_video_track(ovt_Container* c) {
  const int count = ovt_container_track_count(c);
  for (int i = 0; i < count; ++i) {
    ovt_Buffer b{nullptr, 0};
    if (ovt_container_track_info(c, i, &b) != OVT_OK) {
      continue;
    }
    const Bytes buf = take(b);
    if (flatbuffers::GetRoot<fb::TrackInfo>(buf.data())->handler() == fb::HandlerType::Video) {
      return i;
    }
  }
  return 0;
}

Diagnostic fb_diagnostic(const fb::Diagnostic& d) {
  std::optional<std::pair<std::uint64_t, std::uint32_t>> span;
  if (d.span() != nullptr) {
    span = std::pair{d.span()->bit_offset(), d.span()->bit_length()};
  }
  return Diagnostic{fb::EnumNameSeverity(d.severity()), std::string(sv(d.code())), std::string(sv(d.message())), span,
                    std::string(sv(d.spec_ref()))};
}

// Reads the track's HdrMetadata into the report. Returns the status of ovt_container_hdr_metadata; a non-OK status
// other than a cancel leaves the declared block empty (the caller reports CLI-0012 or takes the decoder's values).
ovt_status read_declared(ovt_Container* c, int track, ovt_Job* job, Report& r) {
  ovt_Buffer b{nullptr, 0};
  ovt_ColorDescription color{};
  const ovt_status st = ovt_container_hdr_metadata(c, track, job, &b, &color);
  const Bytes buf = take(b);
  if (st != OVT_OK || buf.empty()) {
    return st == OVT_OK ? OVT_E_UNSUPPORTED : st;
  }
  const auto* m = flatbuffers::GetRoot<fb::HdrMetadata>(buf.data());
  r.declared = m->color() != nullptr && m->color()->size() == sizeof(ovt_ColorDescription)
                   ? color_from_image(*m->color())
                   : color;
  r.declared->struct_size = sizeof(ovt_ColorDescription);
  r.declared_source = "container";
  if (m->signals() != nullptr) {
    for (const fb::HdrSignal* s : *m->signals()) {
      if (s->present() && !sv(s->source()).empty() &&
          std::ranges::find(r.sources, std::string(sv(s->source()))) == r.sources.end()) {
        r.sources.emplace_back(sv(s->source()));
      }
    }
  }
  if (m->diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *m->diagnostics()) {
      r.conflicts.push_back(fb_diagnostic(*d));
    }
  }
  return OVT_OK;
}

// ---- the stream: index, selection, decode -------------------------------------------------------------------------

struct Opened {
  std::unique_ptr<ovt_File, FileClose> file;
  std::unique_ptr<ovt_Container, ContainerClose> container;
  std::unique_ptr<ovt_Stream, StreamClose> stream;
  Bytes index;
  std::uint8_t codec = 0;  // ovt.fb.Codec of the stream
};

Diagnostic input_failure(const std::string& path, ovt_status st) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not recognised"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  return make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason));
}

// The display-order view of the index: the FrameInfo and RAP flag per display index.
struct Shown {
  std::vector<const fb::FrameInfo*> frames;  // nullptr for a display slot without a frame
  std::vector<bool> rap;
};

Shown shown_frames(const Bytes& index) {
  Shown s;
  const auto* idx = flatbuffers::GetRoot<fb::StreamIndex>(index.data());
  if (idx->frames() == nullptr || idx->display_order() == nullptr) {
    return s;
  }
  const auto& frames = *idx->frames();
  for (const std::int32_t d : *idx->display_order()) {
    const fb::FrameInfo* f =
        d >= 0 && static_cast<std::uint32_t>(d) < frames.size() ? frames.Get(static_cast<std::uint32_t>(d)) : nullptr;
    s.frames.push_back(f);
    s.rap.push_back(f != nullptr && f->is_rap());
  }
  return s;
}

struct Selection {
  std::vector<SelectorPart> parts;
  std::uint64_t start = 0;          // first display index to decode
  std::uint64_t last = UINT64_MAX;  // last display index of a bounded selection
};

std::optional<UsageIssue> parse_selection(const HdrArgs& a, Selection& sel) {
  std::vector<std::string> sels = a.frames;
  if (sels.empty()) {
    sels.emplace_back("all");
  }
  for (const std::string& s : sels) {
    auto parts = parse_selector(s);
    if (!parts) {
      return usage("CLI-0003", fmt::format("bad selector '{}': not a frame selector", s));
    }
    sel.parts.insert(sel.parts.end(), parts->begin(), parts->end());
  }
  sel.start = UINT64_MAX;
  sel.last = 0;
  for (const SelectorPart& part : sel.parts) {
    const bool range = part.kind == SelectorPart::Kind::Range;
    sel.start = std::min(sel.start, range ? part.first : 0);
    sel.last = std::max(sel.last, range ? part.last : UINT64_MAX);
  }
  return std::nullopt;
}

std::optional<UsageIssue> check_range(const Selection& sel, std::size_t count) {
  const std::uint64_t last = count == 0 ? 0 : count - 1;
  for (const SelectorPart& part : sel.parts) {
    if (part.kind == SelectorPart::Kind::Range && (count == 0 || part.first > last)) {
      return usage("CLI-0003", fmt::format("bad selector '--frames': index {} > last frame {}", part.first, last));
    }
  }
  return std::nullopt;
}

ovt_status build_index(const HdrArgs& a, Opened& in, Report& r) {
  ovt_Stream* s = nullptr;
  if (const ovt_status st = ovt_stream_open(in.container.get(), a.track, &s); st != OVT_OK) {
    return st;
  }
  in.stream.reset(s);
  ovt_Job* j = nullptr;
  if (const ovt_status jst = ovt_job_create(&j); jst != OVT_OK) {
    return jst;
  }
  const std::unique_ptr<ovt_Job, JobFree> job(j);
  set_cancel_hook([](void* p) { ovt_job_cancel(static_cast<ovt_Job*>(p)); }, job.get());
  const Clock::time_point t0 = Clock::now();
  ovt_Buffer b{nullptr, 0};
  const ovt_status st = ovt_stream_build_index(in.stream.get(), job.get(), &b);
  in.index = take(b);
  r.index_ms = ms_since(t0);
  in.codec = ovt_stream_codec(in.stream.get());
  return st == OVT_OK && in.index.empty() ? OVT_E_CORRUPT : st;
}

std::unique_ptr<fb::HdrFrameMeasureT> measure_of(const ovt_Picture& pic, const ovt_HdrMeasurement& m) {
  auto t = std::make_unique<fb::HdrFrameMeasureT>();
  t->frame = std::make_unique<fb::FrameId>(pic.id.decode_index, pic.id.display_index);
  t->max_nits = m.max_nits;
  t->fall_nits = m.fall_nits;
  t->p99_nits = m.p99_nits;
  t->min_nits = m.min_nits;
  t->pct_above_threshold = m.pct_above_threshold;
  t->histogram.assign(std::begin(m.histogram), std::end(m.histogram));
  return t;
}

// Decodes the selected pictures in software and measures each. Fills the exit code and diagnostics on failure.
// Opens the software decoder of §12.2.11 (film grain applied, coded bit depth) and seeks to the selection's start.
ExitCode open_decoder(const std::string& file, Opened& in, const Selection& sel,
                      std::unique_ptr<ovt_Decoder, DecoderClose>& dec, std::vector<Diagnostic>& diags) {
  ovt_Decoder* raw = nullptr;
  ovt_DecoderOptions options{};
  options.struct_size = sizeof(options);
  options.prefer_hw = 0;                      // §12.2.11: software decode (ADR-009 determinism)
  options.film_grain = OVT_FILM_GRAIN_APPLY;  // WI-3.532 notes: grain applied, coded bit depth
  if (const ovt_status st = ovt_decoder_open_ex(in.stream.get(), &options, &raw); st != OVT_OK) {
    diags.push_back(make_diag("Error", "CLI-0009",
                              fmt::format("input '{}': no playback decoder: {}", file, ovt_status_string(st))));
    return from_status(st);
  }
  dec.reset(raw);
  if (sel.start > 0) {
    if (const ovt_status st = ovt_decoder_seek(dec.get(), static_cast<int>(sel.start)); st != OVT_OK) {
      diags.push_back(make_diag("Error", "CLI-0009", fmt::format("seek to {}: {}", sel.start, ovt_status_string(st))));
      return from_status(st);
    }
  }
  return ExitCode::Ok;
}

// An H.273 code-point name, or "Reserved" for a value the table does not name.
std::string h273_or_reserved(std::string_view n) {
  return n.empty() ? std::string("Reserved") : std::string(n);
}

// Measures one selected picture into the report; takes the declared colour from it when no container view gave one.
ExitCode measure_picture(const ovt_Picture& pic, std::uint64_t d, bool first, Report& r,
                         std::vector<Diagnostic>& diags) {
  if (!r.declared) {  // no container view: the merged colour of the pictures stands for the stream (§7.6.3)
    r.declared = pic.color;
    r.declared->struct_size = sizeof(ovt_ColorDescription);
    r.declared_source = "decoder";
    r.sources.emplace_back("decoder");
  }
  ovt_HdrMeasurement m{};
  m.struct_size = sizeof(m);
  if (const ovt_status mst = ovt_hdr_measure(&pic, r.threshold_nits, &m); mst != OVT_OK) {
    if (mst == OVT_E_UNSUPPORTED) {
      // SPEC-ASSUMPTION(#1295): a matrix or sample layout the core does not convert is the §12.2.17 CLI-0012 Error
      // case (the measurement is the command's whole result), exit 4.
      diags.push_back(
          make_diag("Error", "CLI-0012",
                    fmt::format("measure is not available: matrix {} ({}) is not converted", pic.color.matrix,
                                h273_or_reserved(syntax::h273_matrix_coefficients_name(pic.color.matrix)))));
      return ExitCode::Unsupported;
    }
    diags.push_back(
        make_diag("Error", "CLI-0009", fmt::format("measure display index {}: {}", d, ovt_status_string(mst))));
    return from_status(mst);
  }
  r.max_cll_measured = first ? m.max_nits : std::max(r.max_cll_measured, m.max_nits);
  r.max_fall_measured = first ? m.fall_nits : std::max(r.max_fall_measured, m.fall_nits);
  r.measures.push_back(measure_of(pic, m));
  return ExitCode::Ok;
}

ExitCode measure_frames(const std::string& file, Opened& in, const Shown& shown, const Selection& sel, Report& r,
                        std::vector<Diagnostic>& diags) {
  std::unique_ptr<ovt_Decoder, DecoderClose> dec;
  if (const ExitCode code = open_decoder(file, in, sel, dec, diags); code != ExitCode::Ok) {
    return code;
  }
  const Clock::time_point t0 = Clock::now();
  bool any = false;
  for (;;) {
    if (cancel_requested()) {
      return ExitCode::Cancelled;
    }
    ovt_Picture* pic_raw = nullptr;
    const ovt_status st = ovt_decoder_next(dec.get(), &pic_raw);
    const std::unique_ptr<ovt_Picture, PictureRelease> pic(pic_raw);
    if (st != OVT_OK) {
      diags.push_back(make_diag("Error", "CLI-0009", fmt::format("decode: {}", ovt_status_string(st))));
      return from_status(st);
    }
    if (!pic || pic->id.display_index < 0 || static_cast<std::uint64_t>(pic->id.display_index) > sel.last) {
      break;
    }
    const auto d = static_cast<std::uint64_t>(pic->id.display_index);
    if (!selected(sel.parts, d, d < shown.rap.size() && shown.rap[d])) {
      continue;
    }
    if (const ExitCode code = measure_picture(*pic, d, !any, r, diags); code != ExitCode::Ok) {
      return code;
    }
    any = true;
  }
  r.decode_ms = ms_since(t0);
  if (!any) {
    diags.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': no selected picture was decoded", file)));
    return ExitCode::Corrupt;
  }
  return ExitCode::Ok;
}

// ---- --dynamic
// -------------------------------------------------------------------------------------------------------

struct FrameDynamic {
  bool hdr10plus = false;
  bool dv_rpu = false;
  std::uint32_t hdr10plus_size = 0;  // file_span.length of the carrying unit
  std::uint32_t dv_rpu_size = 0;
};

// Whether the `t35` derived node of a T.35 payload (chapter 7 §7.3.11: `enum_name = "…", has_hdr10plus = n,
// has_dolby_vision = n`) says HDR10+ or Dolby Vision. Searches the recorded header tree of an SEI or metadata OBU.
// NOLINTNEXTLINE(misc-no-recursion): the tree depth is bounded by the SEI nesting
void scan_t35(const fb::SyntaxNode& node, bool& hdr10plus, bool& dolby) {
  if (sv(node.name()) == "t35" && node.derived() != nullptr) {
    const std::string_view text = sv(node.derived());
    hdr10plus = hdr10plus || text.find("has_hdr10plus = 1") != std::string_view::npos;
    dolby = dolby || text.find("has_dolby_vision = 1") != std::string_view::npos;
  }
  if (node.children() != nullptr) {
    for (const fb::SyntaxNode* child : *node.children()) {
      scan_t35(*child, hdr10plus, dolby);
    }
  }
}

// H.265 NAL 39/40 (SEI), H.264 NAL 6 (SEI), AV1 OBU 5 (metadata): the units whose header tree may carry a T.35.
bool is_metadata_unit(std::uint8_t codec, std::uint8_t type) {
  switch (static_cast<fb::Codec>(codec)) {
    case fb::Codec::H265:
      return type == 39 || type == 40;
    case fb::Codec::H264:
      return type == 6;
    case fb::Codec::AV1:
      return type == 5;
    default:
      return false;
  }
}

// The dynamic metadata carried by the units of one frame. A unit indexed without a header tree (§7.4.5, beyond the
// first 10 000 frames) is rebuilt through ovt_stream_unit_syntax().
FrameDynamic frame_dynamic(ovt_Stream* stream, const fb::StreamIndex& idx, std::uint8_t codec,
                           const fb::FrameInfo& frame) {
  FrameDynamic out;
  if (frame.units() == nullptr || idx.units() == nullptr) {
    return out;
  }
  const bool h265 = static_cast<fb::Codec>(codec) == fb::Codec::H265;
  for (const std::uint32_t ui : *frame.units()) {
    if (ui >= idx.units()->size()) {
      continue;
    }
    const fb::Unit& u = *idx.units()->Get(ui);
    const std::uint32_t size =
        u.file_span() != nullptr
            ? static_cast<std::uint32_t>(std::min<std::uint64_t>(u.file_span()->length(), UINT32_MAX))
            : 0;
    if (h265 && u.type() == 62 && u.layer_id() == 0) {  // Dolby Vision RPU (unspecified NAL 62)
      out.dv_rpu = true;
      out.dv_rpu_size = size;
      continue;
    }
    if (!is_metadata_unit(codec, u.type())) {
      continue;
    }
    bool hdr10plus = false;
    bool dolby = false;
    if (u.header() != nullptr) {
      scan_t35(*u.header(), hdr10plus, dolby);
    } else {
      ovt_Buffer b{nullptr, 0};
      if (ovt_stream_unit_syntax(stream, ui, &b) == OVT_OK && b.size > 0) {
        scan_t35(*flatbuffers::GetRoot<fb::SyntaxNode>(b.data), hdr10plus, dolby);
      }
      ovt_buffer_free(&b);
    }
    if (hdr10plus) {
      out.hdr10plus = true;
      out.hdr10plus_size = size;
    }
    if (dolby && !h265) {  // AV1: the RPU travels as Dolby T.35 metadata (chapter 8 §8.4.6)
      out.dv_rpu = true;
      out.dv_rpu_size = size;
    }
  }
  return out;
}

std::unique_ptr<fb::HdrDynamicRecordT> dynamic_record(const fb::FrameInfo& f, std::string_view kind, bool present,
                                                      std::uint32_t size, std::uint8_t profile, std::uint8_t level) {
  auto t = std::make_unique<fb::HdrDynamicRecordT>();
  t->frame = std::make_unique<fb::FrameId>(f.id() != nullptr ? *f.id() : fb::FrameId(-1, -1));
  t->kind = std::string(kind);
  t->present = present;
  t->profile = present ? profile : 0;
  t->level = present ? level : 0;
  t->raw_size = present ? size : 0;
  return t;
}

// One record per selected frame and kind the stream carries (declared by the container, or found in any frame).
void collect_dynamic(Opened& in, const Shown& shown, const Selection& sel, Report& r) {
  const auto* idx = flatbuffers::GetRoot<fb::StreamIndex>(in.index.data());
  std::vector<std::pair<const fb::FrameInfo*, FrameDynamic>> found;
  bool any_hdr10plus = r.declared && r.declared->has_hdr10plus != 0;
  bool any_dv = r.declared && r.declared->has_dolby_vision != 0;
  for (std::size_t d = 0; d < shown.frames.size(); ++d) {
    if (d > sel.last) {
      break;
    }
    const fb::FrameInfo* f = shown.frames[d];
    if (f == nullptr || !selected(sel.parts, d, shown.rap[d])) {
      continue;
    }
    const FrameDynamic fd = frame_dynamic(in.stream.get(), *idx, in.codec, *f);
    any_hdr10plus = any_hdr10plus || fd.hdr10plus;
    any_dv = any_dv || fd.dv_rpu;
    found.emplace_back(f, fd);
  }
  const std::uint8_t profile = r.declared ? r.declared->dv_profile : 0;
  const std::uint8_t level = r.declared ? r.declared->dv_level : 0;
  for (const auto& [f, fd] : found) {
    if (any_hdr10plus) {
      r.dynamic.push_back(dynamic_record(*f, kHdr10Plus, fd.hdr10plus, fd.hdr10plus_size, 0, 0));
    }
    if (any_dv) {
      r.dynamic.push_back(dynamic_record(*f, kDvRpu, fd.dv_rpu, fd.dv_rpu_size, profile, level));
    }
  }
}

// ---- output --------------------------------------------------------------------------------------------------------

fb::HdrReportT report_table(const Report& r) {
  fb::HdrReportT t;
  if (r.declared) {
    t.declared = color_image(*r.declared);
    t.declared_json = declared_json(*r.declared);
  }
  t.sources = r.sources;
  for (const Diagnostic& d : r.conflicts) {
    auto fd = std::make_unique<fb::DiagnosticT>();
    fd->severity = d.severity == "Fatal"     ? fb::Severity::Fatal
                   : d.severity == "Error"   ? fb::Severity::Error
                   : d.severity == "Warning" ? fb::Severity::Warning
                                             : fb::Severity::Info;
    fd->code = d.code;
    fd->message = d.message;
    if (d.span) {
      fd->span = std::make_unique<fb::BitSpan>(d.span->first, d.span->second);
    }
    fd->spec_ref = d.spec_ref;
    t.conflicts.push_back(std::move(fd));
  }
  for (const auto& m : r.measures) {
    t.measures.push_back(std::make_unique<fb::HdrFrameMeasureT>(*m));
  }
  t.max_cll_measured = r.max_cll_measured;
  t.max_fall_measured = r.max_fall_measured;
  for (const auto& d : r.dynamic) {
    t.dynamic.push_back(std::make_unique<fb::HdrDynamicRecordT>(*d));
  }
  t.threshold_nits = r.threshold_nits;
  return t;
}

bool write_json(std::FILE* out, bool pretty, const Envelope& env, const fb::HdrReportT& t) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::HdrReport::Pack(fbb, &t));
  const FbJson printer(FbSchema::Model);
  return write_json_envelope(out, pretty, env,
                             [&](JsonWriter& w) { printer.write_root(w, fbb.GetBufferPointer(), "ovt.fb.HdrReport"); });
}

bool write_fb(std::FILE* out, const Envelope& env, const fb::HdrReportT& t) {
  FbStreamWriter w(out);
  const flatbuffers::DetachedBuffer rec = build_envelope_record(env, 1U);
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(fb::HdrReport::Pack(fbb, &t));
  const bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size())) &&
                  w.write_record(std::span<const std::uint8_t>(fbb.GetBufferPointer(), fbb.GetSize()));
  return w.finish() && ok;
}

// `csv` (§12.2.11): display_index,max_nits,fall_nits,p99_nits,min_nits,pct_above_threshold.
bool write_csv(std::FILE* out, const Report& r) {
  CsvWriter w(out);
  w.row({"display_index", "max_nits", "fall_nits", "p99_nits", "min_nits", "pct_above_threshold"});
  for (const auto& m : r.measures) {
    const auto num = [](float v) { return CsvWriter::number(static_cast<double>(v)); };
    w.row({std::to_string(m->frame->display_index()), num(m->max_nits), num(m->fall_nits), num(m->p99_nits),
           num(m->min_nits), num(m->pct_above_threshold)});
  }
  return w.finish();
}

bool put(std::FILE* out, const std::string& s) {
  return std::fwrite(s.data(), 1, s.size(), out) == s.size();
}

std::string nits(float v) {
  return fmt::format("{:.1f}", v);
}

std::string declared_text(const Report& r) {
  if (!r.declared) {
    return "declared   (none)\n";
  }
  const ovt_ColorDescription& c = *r.declared;
  const auto name = [](std::string_view n) { return n.empty() ? std::string("Reserved") : std::string(n); };
  std::string s = fmt::format("declared   primaries {} ({})  transfer {} ({})  matrix {} ({})  range {}  source {}\n",
                              c.primaries, name(syntax::h273_colour_primaries_name(c.primaries)), c.transfer,
                              name(syntax::h273_transfer_characteristics_name(c.transfer)), c.matrix,
                              name(syntax::h273_matrix_coefficients_name(c.matrix)),
                              c.full_range != 0 ? "full" : "limited", r.declared_source);
  s += fmt::format("           MaxCLL {}  MaxFALL {}  mastering max {} cd/m²  min {} cd/m²  HDR10+ {}  Dolby Vision {}",
                   c.max_cll == 0 ? std::string("-") : std::to_string(c.max_cll),
                   c.max_fall == 0 ? std::string("-") : std::to_string(c.max_fall),
                   c.mdcv_max_luminance == 0 ? std::string("-") : fmt::format("{:.4f}", c.mdcv_max_luminance / 10000.0),
                   c.mdcv_min_luminance == 0 ? std::string("-") : fmt::format("{:.4f}", c.mdcv_min_luminance / 10000.0),
                   c.has_hdr10plus != 0 ? "yes" : "no",
                   c.has_dolby_vision != 0 ? fmt::format("profile {} level {}", c.dv_profile, c.dv_level) : "no");
  s += "\n";
  return s;
}

// The declared block, the sources line and the conflicts of the text report.
std::string header_text(const Report& r) {
  std::string s = declared_text(r);
  std::string sources;
  for (const std::string& src : r.sources) {
    sources += (sources.empty() ? "" : " ") + src;
  }
  s += fmt::format("sources    {}\n", sources.empty() ? "(none)" : sources);
  s += "conflicts  ";
  if (r.conflicts.empty()) {
    return s + "(none)\n";
  }
  bool first = true;
  for (const Diagnostic& d : r.conflicts) {
    s += fmt::format("{}{} {}: {}\n", first ? "" : "           ", d.severity, d.code, d.message);
    first = false;
  }
  return s;
}

// The per-frame measurement table and the sequence line of --measure.
bool write_measure_text(std::FILE* out, const Report& r, bool color) {
  Table t;
  t.add_column("display_index", Align::Right);
  for (const char* h : {"max_nits", "fall_nits", "p99_nits", "min_nits"}) {
    t.add_column(h, Align::Right);
  }
  t.add_column(fmt::format("pct_above_{:g}", r.threshold_nits), Align::Right);
  for (const auto& m : r.measures) {
    t.add_row({std::to_string(m->frame->display_index()), nits(m->max_nits), nits(m->fall_nits), nits(m->p99_nits),
               nits(m->min_nits), fmt::format("{:.2f}", m->pct_above_threshold)});
  }
  return put(out, "\n") && t.write(out, color) &&
         put(out,
             fmt::format("\nsequence   MaxCLL {} cd/m²  MaxFALL {} cd/m²  ({} {})\n", nits(r.max_cll_measured),
                         nits(r.max_fall_measured), r.measures.size(), r.measures.size() == 1 ? "frame" : "frames"));
}

// The HDR10+ / Dolby Vision RPU records of --dynamic.
std::string dynamic_text(const Report& r) {
  std::string d = "\ndynamic    ";
  if (r.dynamic.empty()) {
    return d + "(no HDR10+ or Dolby Vision RPU in the selected frames)\n";
  }
  bool first = true;
  for (const auto& rec : r.dynamic) {
    d += fmt::format("{}display {}  {}  {}{}\n", first ? "" : "           ", rec->frame->display_index(), rec->kind,
                     rec->present ? "present" : "absent",
                     rec->present ? fmt::format("  {} bytes", rec->raw_size) : std::string());
    first = false;
  }
  return d;
}

bool write_text(std::FILE* out, const HdrArgs& a, const Report& r, bool color) {
  if (!put(out, header_text(r))) {
    return false;
  }
  if (a.measure && !write_measure_text(out, r, color)) {
    return false;
  }
  return !a.dynamic || put(out, dynamic_text(r));
}

bool emit(const HdrArgs& a, const Globals& g, std::FILE* out, const Envelope& env, const Report& r) {
  switch (g.format) {
    case Format::Json:
      return write_json(out, g.pretty, env, report_table(r));
    case Format::Fb:
      return write_fb(out, env, report_table(r));
    case Format::Csv:
      return write_csv(out, r);
    default:
      return write_text(out, a, r, g.color == ColorMode::Always);
  }
}

// ---- the flag combinations (§12.2.11)
// ---------------------------------------------------------------------------------

std::optional<UsageIssue> check_args(const HdrArgs& a, const Globals& g) {
  // SPEC-ASSUMPTION(#1295): the csv column set is the per-frame measurement table, so csv needs --measure; there is
  // no --percentile flag (the WI notes mention one, the §12.2.11 table does not).
  if (g.format == Format::Csv && !a.measure) {
    return usage("CLI-0006", "option --format csv needs --measure");
  }
  if (a.compare_declared && !a.measure) {
    return usage("CLI-0006", "options --compare-declared and no --measure are mutually exclusive");
  }
  if (std::isnan(a.threshold) || a.threshold < 0.0) {
    return usage("CLI-0001", fmt::format("--threshold: invalid value '{}' (nits >= 0)", a.threshold));
  }
  return std::nullopt;
}

}  // namespace

void add_hdr_command(Cli& cli, HdrArgs& args) {
  args.app = cli.app().add_subcommand("hdr", "HDR/colour report: declared metadata, measured light levels, HDR10+/DV");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file")->required();
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  a.add_flag("--metadata", args.metadata, "Report declared metadata and conflicts (the default)");
  a.add_flag(
      "--measure", args.measure,
      "Decode in software and measure per frame: max/fall/p99/min nits, histogram, percentage above --threshold");
  a.add_option("--threshold", args.threshold, "Nits of the \"above threshold\" percentage (default 1000)");
  a.add_flag("--dynamic", args.dynamic, "Per-frame HDR10+ (ST 2094-40) and Dolby Vision RPU presence records");
  a.add_flag("--compare-declared", args.compare_declared,
             "Declared versus measured MaxCLL/MaxFALL; VQ-HDR-0002 when measured exceeds declared by more than 5 %");
  a.add_option("--frames", args.frames, "Frame selector (display indices; §12.1.5 grammar), repeatable")
      ->allow_extra_args(false);
}

std::vector<Diagnostic> compare_declared(std::uint16_t declared_max_cll, std::uint16_t declared_max_fall,
                                         float measured_max_cll, float measured_max_fall) {
  // SPEC-ASSUMPTION(#1295): HdrReport has no `declared_vs_measured` field, so the comparison is reported as
  // VQ-HDR-0002 in `conflicts` and in the envelope's diagnostics; the exit code stays 0.
  std::vector<Diagnostic> out;
  const auto check = [&](std::string_view quantity, std::uint16_t declared, float measured) {
    if (declared == 0) {
      return;  // never raised when no value is declared
    }
    const double limit = static_cast<double>(declared) * (1.0 + kExceedFraction);
    if (static_cast<double>(measured) > limit) {
      const double pct = (static_cast<double>(measured) / static_cast<double>(declared) - 1.0) * 100.0;
      out.push_back(make_diag("Warning", "VQ-HDR-0002",
                              fmt::format("measured {} {:.1f} cd/m² exceeds declared {} cd/m² by {:.1f} %", quantity,
                                          measured, declared, pct)));
    }
  };
  check("MaxCLL", declared_max_cll, measured_max_cll);
  check("MaxFALL", declared_max_fall, measured_max_fall);
  return out;
}

// Opens the file and its container; a failure is reported as CLI-0009 with the status' exit code.
ovt_status open_input(const std::string& path, Opened& in) {
  ovt_File* f = nullptr;
  ovt_status st = ovt_file_open(path.c_str(), &f);
  in.file.reset(f);
  if (st != OVT_OK) {
    return st;
  }
  ovt_Container* c = nullptr;
  st = ovt_container_open(in.file.get(), &c);
  in.container.reset(c);
  return st;
}

// The §12.1.3 envelope around the report: the input (hash from the index when one was built), the diagnostics so far
// and the --time members this command measures.
Envelope envelope_of(const HdrArgs& args, const Globals& g, const Opened& in, const Report& r, const HdrOutcome& o) {
  Envelope env;
  env.command = "hdr";
  env.input = EnvelopeInput{args.file, ovt_container_size(in.container.get()), {}};
  if (!in.index.empty()) {
    if (const auto* idx = flatbuffers::GetRoot<fb::StreamIndex>(in.index.data()); idx->source_hash() != nullptr) {
      env.input->source_hash.assign(idx->source_hash()->begin(), idx->source_hash()->end());
    }
  }
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  if (g.time) {
    const auto frames = static_cast<double>(r.measures.size());
    env.timing = Timing{{{"index_ms", r.index_ms}, {"decode_ms_per_frame", frames > 0 ? r.decode_ms / frames : 0.0}},
                        std::nullopt};
  }
  return env;
}

// Builds the index and resolves the frame selection against it (--measure and --dynamic need both).
bool prepare_frames(const HdrArgs& args, Opened& in, Selection& sel, Report& r, Shown& shown, HdrOutcome& o) {
  if (const ovt_status st = build_index(args, in, r); st != OVT_OK) {
    o.code = st == OVT_E_CANCELLED ? ExitCode::Cancelled : from_status(st);
    o.diagnostics.push_back(input_failure(args.file, st));
    return false;
  }
  shown = shown_frames(in.index);
  if (auto bad = check_range(sel, shown.frames.size())) {
    o.usage = std::move(bad);
    return false;
  }
  return true;
}

HdrOutcome run_hdr(const HdrArgs& args, const Globals& g, std::FILE* out) {
  HdrOutcome o;
  Selection sel;
  o.usage = check_args(args, g);
  if (!o.usage) {
    o.usage = parse_selection(args, sel);
  }
  if (o.usage) {
    return o;
  }
  Report r;
  r.threshold_nits = static_cast<float>(args.threshold);

  Opened in;
  if (const ovt_status st = open_input(args.file, in); st != OVT_OK) {
    o.code = from_status(st);
    o.diagnostics.push_back(input_failure(args.file, st));
    return o;
  }
  const int track = args.track >= 0 ? args.track : first_video_track(in.container.get());
  const ovt_status declared_st = read_declared(in.container.get(), track, nullptr, r);
  if (declared_st == OVT_E_CANCELLED) {
    o.code = ExitCode::Cancelled;
    return o;
  }

  Shown shown;
  if ((args.measure || args.dynamic) && !prepare_frames(args, in, sel, r, shown, o)) {
    return o;
  }
  if (args.measure) {
    o.code = measure_frames(args.file, in, shown, sel, r, o.diagnostics);
    if (o.code != ExitCode::Ok) {
      return o;
    }
  }
  if (args.dynamic) {
    collect_dynamic(in, shown, sel, r);
  }
  if (!r.declared) {
    o.diagnostics.push_back(
        make_diag("Info", "CLI-0012",
                  fmt::format("declared is not available: ovt_container_hdr_metadata returned {} for the '{}' format{}",
                              ovt_status_string(declared_st), ovt_container_format(in.container.get()),
                              args.measure ? "" : "; --measure takes the decoder's colour description")));
  }
  if (args.compare_declared && r.declared) {
    for (Diagnostic& d :
         compare_declared(r.declared->max_cll, r.declared->max_fall, r.max_cll_measured, r.max_fall_measured)) {
      r.conflicts.push_back(d);
      o.diagnostics.push_back(std::move(d));
    }
  }
  o.write_failed = !emit(args, g, out, envelope_of(args, g, in, r, o), r);
  return o;
}

}  // namespace ovt::cli::cmd

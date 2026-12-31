// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt dump` (alias `ovt decode`; chapter 12 §12.2.6, WI-1.507). Builds the StreamIndex of one track, opens the
// playback decoder of ovt/decode.h (software unless --hw: ADR-009 determinism), seeks to the first selected display
// index and writes every selected picture, in display order, as Y4M or headerless planar YUV. --md5 hashes the bytes
// written for each picture (ffmpeg framemd5 layout with the default --crop and native depth) and the whole sequence.
// The result is a DumpManifest. A y4m or raw YUV input (WI-1.132) skips the index: the library's raw path decodes it
// and its container track gives the frame count and rate (chapter 07 §7.6.3 step 0).
//
// Spec rules of #1189 (rc104): (1) part a of a split: a stage other than `recon` exits 4 with one CLI-0012 (Error).
// (2) Without -o only --md5 has something to write (stdout), else CLI-0006. An explicit `-o -` writes the pictures to
// stdout and the envelope to stderr as one JSON line. (3) The MD5 covers the bytes written (after --crop, --bitdepth
// and --plane). (4) Y4M: FFmpeg's C tags, F from the first two shown frames' pts (else 25:1), every plane at the luma
// depth; a format change mid-stream ends a Y4M dump with exit 4.
// #1199 (rc107): --diff is WI-1.507b (cmd/dump_diff.cpp); --no-film-grain is WI-1.507d (#1207: ovt_decoder_open_ex with
// OVT_FILM_GRAIN_SKIP; DEC-PLAY-0003 → exit 4, one Error CLI-0012; the AV1 path is software under --hw) and `--order
// decode` with WI-2.521: until then they are unknown options (CLI-0001). WI-1.507c (§12.2.6, #1223, rc112): --info,
// --pixel and --histogram are manifest-only views read from the decoded picture at native depth (with any of them, `-o`
// and --md5 are optional and nothing is written to disk); --png/--png16 render one PNG per frame through libovt-render
// (output/png_writer.h) into the `-o` pattern with {display_index},
// --md5 then hashes the PNG bytes written; --range overrides the signalled video range for the PNG render only.
// WI-2.521c (§12.2.6, #1189, #1199, #1289): a --stage other than `recon`, or `--order decode` with an explicit
// --plugin, is served by the analysis path instead of the playback decoder: each selected frame is analysed through
// ovt_analysis_frame() with the stage's plane mask and its planes (the coded size, cropped like `recon` unless
// --no-crop) are written per stage, the way `ovt analyze --planes` writes its raw files. See run_dump_stages().

#include "cmd/dump.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/analyze.h"  // open_primary
#include "cmd/probe.h"    // the §12.1.5 selector
#include "input_open.h"
#include "io/y4m_header.h"  // the core Y4M builder ovt_picture_export_plane() shares (WI-2.488b)
#include "output/fb_json.h"
#include "output/fb_writer.h"
#include "output/framemd5.h"
#include "output/json_writer.h"
#include "output/planes_dir.h"
#include "output/png_writer.h"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/cxx/model/frame_rate.hpp"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/log.h"
#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt/version.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

using io::append_planes;
using io::kY4mFrame;
using io::PictureFormat;
using io::PlaneSelection;
using io::y4m_header;

namespace {

using Bytes = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;

constexpr const char* kCommand = "ovt dump";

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
struct StdioClose {
  void operator()(std::FILE* f) const noexcept { static_cast<void>(std::fclose(f)); }
};

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

double ms_since(Clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

bool put(std::FILE* f, std::string_view s) {
  return std::fwrite(s.data(), 1, s.size(), f) == s.size();
}

bool put(std::FILE* f, std::span<const std::uint8_t> b) {
  return std::fwrite(b.data(), 1, b.size(), f) == b.size();
}

// ---- the validated invocation ---------------------------------------------------------------------------------

enum class Container : std::uint8_t { Y4m, Yuv, Png, Png16 };

struct Pixel {
  std::uint32_t x = 0;
  std::uint32_t y = 0;
};

constexpr std::string_view kDisplayIndex = "{display_index}";

struct StageRequest {
  std::uint8_t value = 0;  // ovt.fb.PlaneStage
  std::string name;        // as the user spelled it (presao and precdef are one stage)
};

struct Plan {
  PlaneSelection sel;
  Container container = Container::Y4m;
  std::string path;              // picture output: "" none, "-" stdout, else a file (a pattern for png)
  bool manifest_to_err = false;  // `-o -`
  bool md5 = false;
  std::string md5_path;  // "" = no --md5-file
  std::vector<SelectorPart> parts;
  std::uint64_t start = 0;  // first display index to decode
  bool timed = false;       // --time or --seek
  // WI-2.521c: the stages to dump (default recon), and whether the analysis path serves them.
  std::vector<StageRequest> stages;
  bool decode_order = false;
  bool analysis = false;
  std::string md5_pattern;  // --md5-file or "<output>.md5" with the {stage} still in it (analysis path)
  // WI-1.507c views (#1223)
  bool info = false;
  std::vector<Pixel> pixels;
  int histogram = -1;  // plane index, -1 = none
  RangeOverride range = RangeOverride::Auto;

  [[nodiscard]] bool y4m() const { return container == Container::Y4m; }
  [[nodiscard]] bool png() const { return container == Container::Png || container == Container::Png16; }
  [[nodiscard]] bool views() const { return info || !pixels.empty() || histogram >= 0; }
  // `--frames n` / `--seek n`: the one case a png pattern may omit {display_index}.
  [[nodiscard]] bool single_frame() const {
    return parts.size() == 1 && parts.front().kind == SelectorPart::Kind::Range &&
           parts.front().first == parts.front().last;
  }
};

const char* container_name(Container c) {
  switch (c) {
    case Container::Y4m:
      return "y4m";
    case Container::Yuv:
      return "yuv";
    case Container::Png:
      return "png";
    default:
      return "png16";
  }
}

UsageIssue usage(std::string code, std::string message) {
  return UsageIssue{std::move(code), std::move(message), kCommand};
}

UsageIssue exclusive(std::string_view a, std::string_view b) {
  return usage("CLI-0006", fmt::format("options {} and {} are mutually exclusive", a, b));
}

std::optional<UsageIssue> parse_depth(const std::string& s, int& depth) {
  if (s == "native") {
    depth = 0;
    return std::nullopt;
  }
  const auto [p, ec] = std::from_chars(s.data(), std::next(s.data(), static_cast<std::ptrdiff_t>(s.size())), depth);
  if (ec != std::errc() || p != std::next(s.data(), static_cast<std::ptrdiff_t>(s.size())) || depth < 8 || depth > 16) {
    return usage("CLI-0001", fmt::format("--bitdepth: invalid value '{}' (8..16 or native)", s));
  }
  return std::nullopt;
}

std::optional<UsageIssue> plan_selection(const DumpArgs& a, Plan& p) {
  std::vector<std::string> sels = a.frames;
  if (sels.empty()) {
    sels.push_back(a.seek >= 0 ? fmt::format("{}-{}", a.seek, a.seek) : "all");
  }
  for (const std::string& s : sels) {
    auto parts = parse_selector(s);
    if (!parts) {
      return usage("CLI-0003", fmt::format("bad selector '{}': not a frame selector", s));
    }
    p.parts.insert(p.parts.end(), parts->begin(), parts->end());
  }
  // Decoding starts at the lowest selected index; `rap`, `every:` and `all` start at 0. --seek with --frames moves it.
  p.start = UINT64_MAX;
  for (const SelectorPart& part : p.parts) {
    p.start = std::min(p.start, part.kind == SelectorPart::Kind::Range ? part.first : 0);
  }
  if (a.seek >= 0 && !a.frames.empty()) {
    p.start = std::max(p.start, static_cast<std::uint64_t>(a.seek));
  }
  return std::nullopt;
}

// The picture/manifest routing of #1189 (3), with the WI-1.507c cases of #1223 (manifest-only views, png patterns).
std::optional<UsageIssue> plan_output(const DumpArgs& a, const Globals& g, const DumpStreams& io, Plan& p) {
  if (io.output_given) {
    p.path = g.output;
    if (const std::size_t at = p.path.find("{stage}"); at != std::string::npos && !p.analysis) {
      p.path.replace(at, 7, "recon");
    }
  }
  p.manifest_to_err = p.path == "-";
  if (p.manifest_to_err && g.format == Format::Fb) {
    return exclusive("-o -", "--format fb");
  }
  if (p.manifest_to_err && p.png()) {
    return exclusive("-o -", fmt::format("--container {}", container_name(p.container)));
  }
  if (p.path.empty() && !a.md5 && !p.views()) {
    return usage("CLI-0006", "options --md5, -o, --info, --pixel and --histogram: one is required");
  }
  if (p.png() && !p.path.empty() && p.path.find(kDisplayIndex) == std::string::npos && !p.single_frame()) {
    return usage("CLI-0001", fmt::format("-o '{}': png output of more than one frame needs {}", p.path, kDisplayIndex));
  }
  const bool binary_on_stdout = p.manifest_to_err || g.format == Format::Fb;
  if (binary_on_stdout && io.stdout_tty) {
    return usage("CLI-0010", "refusing to write binary to a terminal; use -o");
  }
  p.md5 = a.md5;
  if (a.md5) {
    const bool file_output = !p.path.empty() && p.path != "-";
    p.md5_path = !a.md5_file.empty() ? a.md5_file : (file_output ? p.path + ".md5" : "");
    p.md5_pattern = p.md5_path;
  }
  return std::nullopt;
}

// --container and its four shorthands (#1223: png, png16 join the enum).
std::optional<UsageIssue> plan_container(const DumpArgs& a, Plan& p) {
  const std::vector<std::pair<bool, const char*>> shorthands = {
      {a.raw, "--raw"}, {a.y4m, "--y4m"}, {a.png, "--png"}, {a.png16, "--png16"}};
  const char* first = nullptr;
  for (const auto& [set, name] : shorthands) {
    if (set && first != nullptr) {
      return exclusive(first, name);
    }
    if (set) {
      first = name;
    }
  }
  const std::string c = a.raw ? "yuv" : a.y4m ? "y4m" : a.png ? "png" : a.png16 ? "png16" : a.container;
  p.container = c == "yuv"     ? Container::Yuv
                : c == "png"   ? Container::Png
                : c == "png16" ? Container::Png16
                               : Container::Y4m;
  return std::nullopt;
}

std::optional<UsageIssue> plan_planes(const DumpArgs& a, Plan& p) {
  if (auto bad = parse_depth(a.bitdepth, p.sel.bit_depth)) {
    return bad;
  }
  const std::string container = fmt::format("--container {}", container_name(p.container));
  if (p.png() && p.sel.bit_depth != 0) {
    return exclusive("--bitdepth", container);
  }
  p.sel.crop = a.crop;
  if (a.plane != "all") {
    if (p.container != Container::Yuv) {
      return exclusive("--plane", container);
    }
    const std::size_t only = a.plane == "y" ? 0 : (a.plane == "u" ? 1 : 2);
    p.sel.planes = {only == 0, only == 1, only == 2};
  }
  if (a.range != "auto") {
    if (!p.png()) {
      return exclusive("--range", container);
    }
    p.range = a.range == "full" ? RangeOverride::Full : RangeOverride::Limited;
  }
  return std::nullopt;
}

// --info, --pixel x,y and --histogram p (#1223).
std::optional<UsageIssue> plan_views(const DumpArgs& a, Plan& p) {
  p.info = a.info;
  for (const std::string& s : a.pixels) {
    Pixel px;
    const char* end = std::next(s.data(), static_cast<std::ptrdiff_t>(s.size()));
    const auto [comma, ec1] = std::from_chars(s.data(), end, px.x);
    const bool ok = ec1 == std::errc() && comma != end && *comma == ',' && [&] {
      const auto [e, ec2] = std::from_chars(std::next(comma), end, px.y);
      return ec2 == std::errc() && e == end;
    }();
    if (!ok) {
      return usage("CLI-0001", fmt::format("--pixel: invalid value '{}' (x,y)", s));
    }
    p.pixels.push_back(px);
  }
  if (!a.histogram.empty()) {
    p.histogram = a.histogram == "y" ? 0 : (a.histogram == "u" ? 1 : 2);
  }
  return std::nullopt;
}

// --stage (repeatable) and --order (WI-2.521c, §12.2.6, #1199): the analysis path serves every stage but `recon`, and
// `--order decode` with an explicit --plugin; `--order decode` on the playback path is CLI-0006. The analysis path
// writes yuv or y4m only (the signed stages residual and coeffs are not video: yuv), takes no views and no playback
// switches, and needs `{stage}` in -o when it writes more than one stage.
std::optional<UsageIssue> plan_stages(const DumpArgs& a, Plan& p) {
  p.decode_order = a.order == "decode" || a.decode_order;
  for (const std::string& s : a.stages) {
    const std::optional<std::uint8_t> v = plane_stage_value(s);
    if (v && std::ranges::none_of(p.stages, [&](const StageRequest& r) { return r.value == *v; })) {
      p.stages.push_back({*v, s});
    }
  }
  if (p.stages.empty()) {
    p.stages.push_back({0, "recon"});
  }
  const bool non_recon = std::ranges::any_of(p.stages, [](const StageRequest& r) { return r.value != 0; });
  p.analysis = non_recon || (p.decode_order && !a.plugin.empty());
  if (p.decode_order && !p.analysis) {
    return usage("CLI-0006", "options --order decode and --sw/--hw playback are mutually exclusive");
  }
  if (!p.analysis) {
    return std::nullopt;
  }
  const std::string stage = fmt::format("--stage {}", p.stages.front().name);
  const std::array<std::pair<bool, std::string_view>, 6> clashes = {{{p.png(), "--container png"},
                                                                     {a.info, "--info"},
                                                                     {!a.pixels.empty(), "--pixel"},
                                                                     {!a.histogram.empty(), "--histogram"},
                                                                     {a.hw, "--hw"},
                                                                     {a.no_film_grain, "--no-film-grain"}}};
  for (const auto& [on, flag] : clashes) {
    if (on) {
      return exclusive(stage, flag);
    }
  }
  return std::nullopt;
}

// The signed stages (residual, coeffs) are not video: Y4M has no way to carry them (a hash-only run writes nothing).
std::optional<UsageIssue> check_stage_outputs(const DumpArgs& a, Plan& p) {
  if (!p.analysis) {
    return std::nullopt;
  }
  for (const StageRequest& r : p.stages) {
    if (p.y4m() && !p.path.empty() && (r.value == 2 || r.value == 6)) {
      return exclusive(fmt::format("--stage {}", r.name), "--container y4m");
    }
  }
  if (p.stages.size() > 1) {
    if (p.path == "-") {
      return exclusive("-o -", "more than one --stage");
    }
    for (const std::string* pattern : std::array<const std::string*, 2>{&p.path, &a.md5_file}) {
      if (!pattern->empty() && pattern->find("{stage}") == std::string::npos) {
        return usage("CLI-0001", fmt::format("'{}': dumping more than one stage needs {{stage}}", *pattern));
      }
    }
  }
  return std::nullopt;
}

std::optional<UsageIssue> make_plan(const DumpArgs& a, const Globals& g, const DumpStreams& io, Plan& p) {
  if (a.hw && a.sw) {
    return exclusive("--hw", "--sw");
  }
  for (auto step : {&plan_container, &plan_planes, &plan_views}) {
    if (auto bad = step(a, p)) {
      return bad;
    }
  }
  if (auto bad = plan_stages(a, p)) {
    return bad;
  }
  if (auto bad = plan_selection(a, p)) {
    return bad;
  }
  if (auto bad = plan_output(a, g, io, p)) {
    return bad;
  }
  if (auto bad = check_stage_outputs(a, p)) {
    return bad;
  }
  p.timed = g.time || a.seek >= 0;
  return std::nullopt;
}

// ---- input --------------------------------------------------------------------------------------------------

struct Opened {
  std::unique_ptr<ovt_File, FileClose> file;
  std::unique_ptr<ovt_Container, ContainerClose> container;
  std::unique_ptr<ovt_Stream, StreamClose> stream;
  Bytes index;
};

// The message of the thread's last error when its code is `code`, else "" (ovt_last_error(), §12.3.3).
std::string last_error_message(std::string_view code) {
  const ovt_Buffer last = ovt_last_error();
  if (last.data == nullptr || last.size == 0) {
    return {};
  }
  flatbuffers::Verifier v(last.data, last.size);
  if (!v.VerifyBuffer<fb::Diagnostic>(nullptr)) {
    return {};
  }
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(last.data);
  if (d->code() == nullptr || d->code()->string_view() != code) {
    return {};
  }
  return d->message() != nullptr ? d->message()->str() : std::string(code);
}

Diagnostic input_failure(const std::string& path, ovt_status st) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not recognised"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  return make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason));
}

// A y4m or raw YUV stream: codec Unknown, decoded by the library's raw path without an index (chapter 07 §7.6.3
// step 0, WI-1.132). Every other stream that opens has a codec.
bool raw_stream(const Opened& in) {
  return in.stream != nullptr && ovt_stream_codec(in.stream.get()) == static_cast<std::uint8_t>(fb::Codec::Unknown);
}

ovt_status open_input(const DumpArgs& a, Opened& in) {
  ovt_File* f = nullptr;
  ovt_status st = ovt_file_open(a.file.c_str(), &f);
  in.file.reset(f);
  ovt_Container* c = nullptr;
  if (st == OVT_OK) {
    st = open_container(in.file.get(), &c);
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
  if (raw_stream(in)) {
    return OVT_OK;  // §7.6.3 step 0 (WI-1.132): y4m / raw YUV has no StreamIndex, the SampleTable is the index
  }
  ovt_Job* j = nullptr;
  if (const ovt_status jst = ovt_job_create(&j); jst != OVT_OK) {
    return jst;
  }
  const std::unique_ptr<ovt_Job, JobFree> job(j);
  set_cancel_hook([](void* p) { ovt_job_cancel(static_cast<ovt_Job*>(p)); }, job.get());
  ovt_Buffer b{nullptr, 0};
  st = ovt_stream_build_index(in.stream.get(), job.get(), &b);
  if (b.data != nullptr) {
    in.index.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return st == OVT_OK && in.index.empty() ? OVT_E_CORRUPT : st;
}

// The display-order view of the index: is_rap per display index and the Y4M frame rate.
struct Shown {
  std::vector<bool> rap;
  std::uint32_t fps_num = 25;  // §12.1.5 --raw-format default
  std::uint32_t fps_den = 1;
};

Shown shown_frames(const Bytes& index) {
  Shown s;
  const auto* idx = flatbuffers::GetRoot<fb::StreamIndex>(index.data());
  if (idx->frames() == nullptr || idx->display_order() == nullptr) {
    return s;
  }
  const auto& frames = *idx->frames();
  std::vector<const fb::FrameInfo*> shown;
  for (const std::int32_t d : *idx->display_order()) {
    shown.push_back(d >= 0 && static_cast<std::uint32_t>(d) < frames.size() ? frames.Get(static_cast<std::uint32_t>(d))
                                                                            : nullptr);
    s.rap.push_back(shown.back() != nullptr && shown.back()->is_rap());
  }
  if (shown.size() >= 2 && shown[0] != nullptr && shown[1] != nullptr) {
    const fb::FrameInfo& f = *shown[0];
    const std::int64_t dpts = shown[1]->pts() - f.pts();
    // The frame-count base (1/1 with SYN-GEN-0104) is timed at the assumed rate of chapter 06 §6.2.6 (#1539).
    const model::TimeBase tb =
        model::effective_time_base(model::has_frame_count_base(*idx), f.timebase_num(), f.timebase_den());
    if (tb.num > 0 && tb.den > 0 && dpts > 0 && dpts <= INT32_MAX) {
      const auto num = static_cast<std::uint64_t>(tb.den);
      const std::uint64_t den = static_cast<std::uint64_t>(tb.num) * static_cast<std::uint64_t>(dpts);
      const std::uint64_t gcd = std::gcd(num, den);
      if (den / gcd <= UINT32_MAX) {
        s.fps_num = static_cast<std::uint32_t>(num / gcd);
        s.fps_den = static_cast<std::uint32_t>(den / gcd);
      }
    }
  }
  return s;
}

// The same view of a y4m / raw YUV stream, from its container track (§8.6.5, §8.6.6): every frame is a random access
// point, the timescale is the rate's numerator and one frame lasts its denominator.
Shown shown_raw_frames(ovt_Container* container) {
  Shown s;
  ovt_Buffer b{nullptr, 0};
  if (ovt_container_track_info(container, 0, &b) == OVT_OK && b.data != nullptr) {
    flatbuffers::Verifier v(b.data, b.size);
    if (v.VerifyBuffer<fb::TrackInfo>(nullptr)) {
      const auto* t = flatbuffers::GetRoot<fb::TrackInfo>(b.data);
      s.rap.assign(t->sample_count(), true);
      s.fps_num = t->timescale() != 0 ? t->timescale() : s.fps_num;
    }
  }
  ovt_buffer_free(&b);
  if (ovt_container_sample_table(container, 0, 0, 1, &b) == OVT_OK && b.data != nullptr) {
    flatbuffers::Verifier v(b.data, b.size);
    if (v.VerifyBuffer<fb::SampleTable>(nullptr)) {
      const auto* t = flatbuffers::GetRoot<fb::SampleTable>(b.data);
      if (t->duration() != nullptr && !t->duration()->empty() && t->duration()->Get(0) != 0) {
        s.fps_den = t->duration()->Get(0);
      }
    }
  }
  ovt_buffer_free(&b);
  return s;
}

std::optional<UsageIssue> check_range(const Plan& p, std::size_t count) {
  const std::uint64_t last = count == 0 ? 0 : count - 1;
  for (const SelectorPart& part : p.parts) {
    if (part.kind == SelectorPart::Kind::Range && (count == 0 || part.first > last)) {
      return usage("CLI-0003", fmt::format("bad selector '--frames': index {} > last frame {}", part.first, last));
    }
  }
  if (count > 0 && p.start > last) {
    return usage("CLI-0003", fmt::format("bad selector '--seek': index {} > last frame {}", p.start, last));
  }
  return std::nullopt;
}

// ---- the decode loop ------------------------------------------------------------------------------------------

struct Run {
  fb::DumpOutputT output;
  std::string md5_text;  // the --md5 lines
  double seek_ms = 0;
  double first_frame_ms = -1;
  double decode_ms = 0;
  // WI-1.507c
  std::vector<std::unique_ptr<fb::DumpFrameInfoT>> info;
  std::vector<std::unique_ptr<fb::DumpPixelT>> pixels;
  std::vector<std::unique_ptr<fb::DumpHistogramT>> histograms;
  std::vector<std::string> written;  // the PNG files, removed on failure without --partial-ok
  std::string failed_path;           // a PNG the renderer could not write (CLI-0004)
  std::optional<UsageIssue> usage;   // a --pixel usage error found at the first picture
  std::string unsupported;           // a --histogram CLI-0012 message found at the first picture
  std::vector<std::unique_ptr<fb::DumpOutputT>> more_outputs;  // the analysis path's stages after the first
};

// ---- the WI-1.507c views (#1223) --------------------------------------------------------------------------------

std::uint32_t sample_at(const ovt_PlaneView& v, std::uint32_t x, std::uint32_t y) {
  const std::uint8_t* p = std::next(v.data, static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * v.stride_bytes +
                                                                        static_cast<std::size_t>(x) * v.sample_bytes));
  return v.sample_bytes == 1 ? *p : static_cast<std::uint32_t>(*p) | (static_cast<std::uint32_t>(*std::next(p)) << 8U);
}

// log2 of the chroma subsampling factors of chroma_format.
std::pair<std::uint32_t, std::uint32_t> chroma_shift(std::uint8_t chroma_format) {
  return {chroma_format == 1 || chroma_format == 2 ? 1U : 0U, chroma_format == 1 ? 1U : 0U};
}

}  // namespace

// The ColorDescription table of §6.3 (#1223 item 1): ovt_ColorDescription member for member, except struct_size.
std::unique_ptr<fb::ColorDescriptionT> color_description_table(const ovt_ColorDescription& c) {
  auto t = std::make_unique<fb::ColorDescriptionT>();
  t->primaries = c.primaries;
  t->transfer = c.transfer;
  t->matrix = c.matrix;
  t->full_range = c.full_range;
  t->chroma_siting = c.chroma_siting;
  t->chroma_format = c.chroma_format;
  t->bit_depth = c.bit_depth;
  const bool has_mdcv = c.mdcv_max_luminance != 0 || c.mdcv_min_luminance != 0 || c.mdcv_white_point[0] != 0 ||
                        c.mdcv_white_point[1] != 0 || c.mdcv_primaries[0][0] != 0 || c.mdcv_primaries[1][0] != 0 ||
                        c.mdcv_primaries[2][0] != 0;
  if (has_mdcv) {
    for (const auto& xy : c.mdcv_primaries) {
      t->mdcv_primaries.insert(t->mdcv_primaries.end(), {xy[0], xy[1]});
    }
    t->mdcv_white_point = {c.mdcv_white_point[0], c.mdcv_white_point[1]};
  }
  t->mdcv_max_luminance = c.mdcv_max_luminance;
  t->mdcv_min_luminance = c.mdcv_min_luminance;
  t->max_cll = c.max_cll;
  t->max_fall = c.max_fall;
  t->has_hdr10plus = c.has_hdr10plus != 0;
  t->has_dolby_vision = c.has_dolby_vision != 0;
  t->dv_profile = c.dv_profile;
  t->dv_level = c.dv_level;
  return t;
}

namespace {

// The bounds checks of --pixel against the first decoded picture (#1223 item 3): a bad value, CLI-0001.
std::optional<UsageIssue> check_pixels(const Plan& p, const ovt_Picture& pic) {
  for (const Pixel& px : p.pixels) {
    if (px.x >= pic.planes[0].width) {
      return usage("CLI-0001",
                   fmt::format("option '--pixel': x {} past the last column {}", px.x, pic.planes[0].width - 1));
    }
    if (px.y >= pic.planes[0].height) {
      return usage("CLI-0001",
                   fmt::format("option '--pixel': y {} past the last row {}", px.y, pic.planes[0].height - 1));
    }
  }
  return std::nullopt;
}

// --histogram u|v on a 4:0:0 stream is a stream property: CLI-0012 (Error), exit 4 (#1223 item 4).
std::string check_histogram(const Plan& p, const ovt_Picture& pic) {
  if (p.histogram > 0 && pic.chroma_format == 0) {
    return fmt::format("histogram of plane {} is not available: 4:0:0 stream", p.histogram == 1 ? "u" : "v");
  }
  return "";
}

void collect_views(const Plan& p, const ovt_Picture& pic, Run& r) {
  const auto [sx, sy] = chroma_shift(pic.chroma_format);
  if (p.info) {
    auto i = std::make_unique<fb::DumpFrameInfoT>();
    i->frame = std::make_unique<fb::FrameId>(pic.id.decode_index, pic.id.display_index);
    i->coded_size = std::make_unique<fb::Rect>(0, 0, static_cast<std::int32_t>(pic.planes[0].width),
                                               static_cast<std::int32_t>(pic.planes[0].height));
    i->crop = std::make_unique<fb::Rect>(pic.crop_x, pic.crop_y, pic.crop_w, pic.crop_h);
    i->chroma_format = pic.chroma_format;
    i->bit_depth_luma = pic.planes[0].bit_depth;
    i->bit_depth_chroma = pic.chroma_format == 0 ? 0 : pic.planes[1].bit_depth;
    i->color = color_description_table(pic.color);
    r.info.push_back(std::move(i));
  }
  for (const Pixel& px : p.pixels) {
    auto t = std::make_unique<fb::DumpPixelT>();
    t->display_index = static_cast<std::uint32_t>(pic.id.display_index);
    t->x = px.x;
    t->y = px.y;
    t->y_value = static_cast<std::int32_t>(sample_at(pic.planes[0], px.x, px.y));
    t->u = pic.chroma_format == 0 ? -1 : static_cast<std::int32_t>(sample_at(pic.planes[1], px.x >> sx, px.y >> sy));
    t->v = pic.chroma_format == 0 ? -1 : static_cast<std::int32_t>(sample_at(pic.planes[2], px.x >> sx, px.y >> sy));
    r.pixels.push_back(std::move(t));
  }
  if (p.histogram >= 0) {
    const ovt_PlaneView& v = pic.planes[static_cast<std::size_t>(p.histogram)];
    const std::uint32_t shx = p.histogram == 0 ? 0 : sx;
    const std::uint32_t shy = p.histogram == 0 ? 0 : sy;
    std::uint32_t x0 = 0;
    std::uint32_t y0 = 0;
    std::uint32_t x1 = v.width;
    std::uint32_t y1 = v.height;
    if (p.sel.crop && pic.crop_w > 0 && pic.crop_h > 0) {
      x0 = static_cast<std::uint32_t>(pic.crop_x) >> shx;
      y0 = static_cast<std::uint32_t>(pic.crop_y) >> shy;
      x1 = std::min(v.width, (static_cast<std::uint32_t>(pic.crop_x + pic.crop_w) + (1U << shx) - 1) >> shx);
      y1 = std::min(v.height, (static_cast<std::uint32_t>(pic.crop_y + pic.crop_h) + (1U << shy) - 1) >> shy);
    }
    auto h = std::make_unique<fb::DumpHistogramT>();
    h->frame = std::make_unique<fb::FrameId>(pic.id.decode_index, pic.id.display_index);
    h->plane = static_cast<std::uint8_t>(p.histogram);
    h->bins.assign(std::size_t{1} << std::min<std::uint32_t>(v.bit_depth, 16), 0);
    for (std::uint32_t y = y0; y < y1; ++y) {
      for (std::uint32_t x = x0; x < x1; ++x) {
        ++h->bins[std::min<std::size_t>(sample_at(v, x, y), h->bins.size() - 1)];
      }
    }
    r.histograms.push_back(std::move(h));
  }
}

std::string png_path(const std::string& pattern, std::int64_t display_index) {
  std::string path = pattern;
  if (const std::size_t at = path.find(kDisplayIndex); at != std::string::npos) {
    path.replace(at, kDisplayIndex.size(), std::to_string(display_index));
  }
  return path;
}

bool read_file(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

class PictureSink {
 public:
  PictureSink(const Plan& p, std::FILE* stream, const Shown& shown, PngWriter* png)
      : plan_(p), stream_(stream), shown_(shown), png_(png) {}

  // Writes one picture; false on a write error (r.failed_path for a PNG), a usage error of the views found at the
  // first picture (r.usage) or a Y4M format change (`why` says which).
  bool write(const ovt_Picture& pic, Run& r, std::string& why) {
    if (r.output.frames_written == 0) {
      r.usage = check_pixels(plan_, pic);
      r.unsupported = check_histogram(plan_, pic);
      if (r.usage || !r.unsupported.empty()) {
        return false;
      }
    }
    collect_views(plan_, pic, r);
    if (plan_.png()) {
      return write_png(pic, r);
    }
    bytes_.clear();
    const PictureFormat f = append_planes(pic, plan_.sel, bytes_);
    if (r.output.frames_written == 0) {
      format_ = f;
      r.output.width = f.width;
      r.output.height = f.height;
      r.output.chroma_format = f.chroma_format;
      r.output.bit_depth = f.bit_depth;
      if (stream_ != nullptr && plan_.y4m() &&
          !put(stream_,
               y4m_header({f, shown_.fps_num, shown_.fps_den, pic.color.full_range != 0, pic.color.chroma_siting}))) {
        return false;
      }
    } else if (stream_ != nullptr && plan_.y4m() && !(f == format_)) {
      why = fmt::format("picture format changes at display index {}", pic.id.display_index);
      return false;
    }
    if (stream_ != nullptr && ((plan_.y4m() && !put(stream_, kY4mFrame)) || !put(stream_, bytes_))) {
      return false;
    }
    hash(pic, r);
    return true;
  }

 private:
  // One PNG per picture into the -o pattern; --md5 hashes the file's bytes (the bytes written for the frame).
  bool write_png(const ovt_Picture& pic, Run& r) {
    if (plan_.path.empty()) {  // views only: nothing on disk
      ++r.output.frames_written;
      return true;
    }
    const std::string path = png_path(plan_.path, pic.id.display_index);
    const PngDepth depth = plan_.container == Container::Png16 ? PngDepth::Png16 : PngDepth::Png8;
    std::string why;
    if (png_ == nullptr || !png_->write(pic, depth, plan_.range, path, why)) {
      r.failed_path = path;
      log_message(OVT_LOG_ERROR, "dump", why);
      return false;
    }
    r.written.push_back(path);
    if (r.output.frames_written == 0) {
      r.output.width = static_cast<std::uint32_t>(pic.crop_w);
      r.output.height = static_cast<std::uint32_t>(pic.crop_h);
      r.output.chroma_format = pic.chroma_format;
      r.output.bit_depth = depth == PngDepth::Png16 ? 16 : 8;
    }
    if (plan_.md5 && !read_file(path, bytes_)) {
      r.failed_path = path;
      return false;
    }
    hash(pic, r);
    return true;
  }

  void hash(const ovt_Picture& pic, Run& r) {
    if (plan_.md5) {
      const std::string digest = md5_.frame(bytes_);
      r.md5_text += md5_line(pic.id.display_index, pic.id.decode_index, digest);
      auto h = std::make_unique<fb::FrameHashT>();
      h->frame = std::make_unique<fb::FrameId>(pic.id.decode_index, pic.id.display_index);
      h->md5 = digest;
      r.output.md5.push_back(std::move(h));
    }
    ++r.output.frames_written;
  }

 public:
  std::string sequence() { return md5_.sequence(); }

 private:
  const Plan& plan_;
  std::FILE* stream_;
  const Shown& shown_;
  PngWriter* png_;
  Bytes bytes_;
  PictureFormat format_;
  FrameMd5 md5_;
};

// The exit code of a failed PictureSink::write(): a view usage error, a CLI-0012 view, a write error, else a Y4M
// format change (CLI-0009, exit 4).
ExitCode sink_failure(const std::string& file, const std::string& why, const Run& r, std::vector<Diagnostic>& diags) {
  if (r.usage) {
    return ExitCode::Usage;
  }
  if (!r.unsupported.empty()) {
    return ExitCode::Unsupported;
  }
  if (why.empty()) {
    return ExitCode::Io;
  }
  diags.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", file, why)));
  return ExitCode::Unsupported;
}

// Decodes and writes the selected pictures. Returns the exit code of the loop.
ExitCode decode_all(ovt_Decoder* dec, const std::string& file, const Plan& p, const Shown& shown, PictureSink& sink,
                    Run& r, std::vector<Diagnostic>& diags) {
  std::uint64_t last = 0;
  for (const SelectorPart& part : p.parts) {
    last = std::max(last, part.kind == SelectorPart::Kind::Range ? part.last : UINT64_MAX);
  }
  const Clock::time_point t_seek = Clock::now();
  if (p.start > 0) {
    if (const ovt_status st = ovt_decoder_seek(dec, static_cast<int>(p.start)); st != OVT_OK) {
      diags.push_back(make_diag("Error", "CLI-0009", fmt::format("seek to {}: {}", p.start, ovt_status_string(st))));
      return from_status(st);
    }
  }
  r.seek_ms = ms_since(t_seek);
  const Clock::time_point t0 = Clock::now();
  for (;;) {
    if (cancel_requested()) {
      return ExitCode::Cancelled;
    }
    ovt_Picture* raw = nullptr;
    const ovt_status st = ovt_decoder_next(dec, &raw);
    const std::unique_ptr<ovt_Picture, PictureRelease> pic(raw);
    if (st != OVT_OK) {
      diags.push_back(make_diag("Error", "CLI-0009", fmt::format("decode: {}", ovt_status_string(st))));
      return from_status(st);
    }
    if (!pic || pic->id.display_index < 0 || static_cast<std::uint64_t>(pic->id.display_index) > last) {
      break;
    }
    if (r.first_frame_ms < 0) {
      r.first_frame_ms = ms_since(t_seek);
    }
    const auto d = static_cast<std::uint64_t>(pic->id.display_index);
    if (!selected(p.parts, d, d < shown.rap.size() && shown.rap[d])) {
      continue;
    }
    std::string why;
    if (!sink.write(*pic, r, why)) {
      return sink_failure(file, why, r, diags);
    }
  }
  r.decode_ms = ms_since(t0);
  if (r.output.frames_written == 0 &&
      r.info.empty()) {  // a guard: the decoder ended without one selected picture (#1190)
    diags.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': no selected picture was decoded", file)));
    return ExitCode::Corrupt;
  }
  return ExitCode::Ok;
}

// ---- result -------------------------------------------------------------------------------------------------

flatbuffers::DetachedBuffer manifest_record(const fb::DumpManifestT& m) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(fb::DumpManifest::Pack(fbb, &m));
  return fbb.Release();
}

// `text` of the views (#1223 item 2): comma-separated lines in the md5-line style, --info, --pixel, --histogram.
std::string views_text(const fb::DumpManifestT& m) {
  std::string s;
  for (const auto& i : m.info) {
    const fb::ColorDescriptionT& c = *i->color;
    s += fmt::format("{},{}x{},{},{},{},{},{},{},{},{},{},{},{}\n", i->frame->display_index(), i->coded_size->w(),
                     i->coded_size->h(), i->crop->x(), i->crop->y(), i->crop->w(), i->crop->h(), i->chroma_format,
                     i->bit_depth_luma, i->bit_depth_chroma, c.primaries, c.transfer, c.matrix, c.full_range);
  }
  for (const auto& p : m.pixels) {
    s += fmt::format("{},{},{},{},{},{}\n", p->display_index, p->x, p->y, p->y_value, p->u, p->v);
  }
  for (const auto& h : m.histograms) {
    s += fmt::format("{},{}", h->frame->display_index(), "yuv"[h->plane]);
    for (const std::uint32_t b : h->bins) {
      s += fmt::format(",{}", b);
    }
    s += '\n';
  }
  return s;
}

bool emit(std::FILE* out, Format format, bool pretty, const Envelope& env, const fb::DumpManifestT& m) {
  const flatbuffers::DetachedBuffer rec = manifest_record(m);
  const std::span<const std::uint8_t> bytes(rec.data(), rec.size());
  switch (format) {
    case Format::Json:
      return write_json_envelope(out, pretty, env, [&](JsonWriter& w) {
        FbJson(FbSchema::Model)
            .write_root(w, bytes.subspan(sizeof(flatbuffers::uoffset_t)).data(), "ovt.fb.DumpManifest");
      });
    case Format::Fb: {
      FbStreamWriter w(out);
      const flatbuffers::DetachedBuffer e = build_envelope_record(env, 1U);
      const bool ok = w.write_record(std::span<const std::uint8_t>(e.data(), e.size())) && w.write_record(bytes);
      return w.finish() && ok;
    }
    default: {
      std::string text;
      for (const auto& o : m.outputs) {
        if (!o->md5.empty() || !o->sequence_md5.empty()) {
          for (const auto& h : o->md5) {
            text += md5_line(h->frame->display_index(), h->frame->decode_index(), h->md5);
          }
          text += md5_sequence_line(o->sequence_md5);
        } else if (!o->path.empty()) {
          text += fmt::format("wrote {} frames to {}\n", o->frames_written, o->path == "-" ? "stdout" : o->path);
        }
      }
      return put(out, text) && put(out, views_text(m));
    }
  }
}

bool write_md5_file(const std::string& path, const std::string& lines, const std::string& sequence) {
  const std::unique_ptr<std::FILE, StdioClose> f(std::fopen(path.c_str(), "wb"));
  return f && put(f.get(), lines) && put(f.get(), md5_sequence_line(sequence)) && std::fflush(f.get()) == 0;
}

// #1189: Error severity, the unavailable view is the whole result.
DumpOutcome not_available(const std::string& message) {
  DumpOutcome o;
  o.code = ExitCode::Unsupported;
  o.diagnostics.push_back(make_diag("Error", "CLI-0012", message));
  return o;
}

void fail_write(DumpOutcome& o, std::string path) {
  if (!o.write_failed) {
    o.code = ExitCode::Io;
    o.write_failed = true;
    o.failed_path = std::move(path);
  }
}

// Closes the picture file (removed on exit 5/7 unless --partial-ok, §12.1.2) and writes the --md5-file.
void finish_files(const Plan& plan, const Globals& g, std::unique_ptr<std::FILE, StdioClose> file, const Run& r,
                  DumpOutcome& o) {
  if (file) {
    const bool flushed = std::fflush(file.get()) == 0;
    file.reset();
    if (o.code != ExitCode::Ok && !g.partial_ok) {
      static_cast<void>(std::remove(plan.path.c_str()));
    } else if (!flushed) {
      fail_write(o, plan.path);
    }
  }
  if (o.code != ExitCode::Ok && !g.partial_ok) {
    for (const std::string& png : r.written) {
      static_cast<void>(std::remove(png.c_str()));
    }
  }
  if (!plan.md5_path.empty() && o.code == ExitCode::Ok &&
      !write_md5_file(plan.md5_path, r.md5_text, r.output.sequence_md5)) {
    fail_write(o, plan.md5_path);
  }
}

struct Report {
  const Opened* in = nullptr;
  std::string decoder_id;
  Clock::time_point t0;
};

// The DumpManifest in its envelope: to stdout in --format, or to stderr as one JSON line with `-o -`.
void report(const DumpArgs& args, const Plan& plan, const Globals& g, const DumpStreams& io, const Report& rep, Run& r,
            DumpOutcome& o) {
  fb::DumpManifestT m;
  m.outputs.push_back(std::make_unique<fb::DumpOutputT>(std::move(r.output)));
  std::ranges::move(r.more_outputs, std::back_inserter(m.outputs));
  m.decoder_id = rep.decoder_id;
  m.decoder_version = ovt_version_string();
  m.order = plan.decode_order ? "decode" : "display";
  m.crop = plan.sel.crop;
  m.info = std::move(r.info);
  m.pixels = std::move(r.pixels);
  m.histograms = std::move(r.histograms);
  Envelope env;
  env.command = "dump";
  env.input = EnvelopeInput{args.file, ovt_container_size(rep.in->container.get()), {}};
  if (!rep.in->index.empty()) {  // a y4m / raw YUV input has no index, hence no source hash (WI-1.132)
    if (const auto* idx = flatbuffers::GetRoot<fb::StreamIndex>(rep.in->index.data()); idx->source_hash() != nullptr) {
      env.input->source_hash.assign(idx->source_hash()->begin(), idx->source_hash()->end());
    }
  }
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  if (plan.timed) {
    const auto frames = static_cast<double>(m.outputs.front()->frames_written);
    env.timing = Timing{{{"seek_ms", r.seek_ms},
                         {"first_frame_ms", std::max(r.first_frame_ms, 0.0)},
                         {"decode_ms_per_frame", frames > 0 ? r.decode_ms / frames : 0.0},
                         {"wall_ms", ms_since(rep.t0)}},
                        std::nullopt};
  }
  const bool to_err = plan.manifest_to_err;
  const Format format = to_err ? Format::Json : g.format;
  const bool written = emit(to_err ? io.err : io.out, format, !to_err && g.pretty, env, m);
  if (!written) {
    fail_write(o, to_err ? "stderr" : "stdout");
  }
  if (env.timing && format != Format::Json) {  // §12.1.2: a `timing:` footer on stderr
    std::string line = "timing:";
    for (const auto& [name, value] : env.timing->values) {
      line += fmt::format(" {}={:.1f}", name, value);
    }
    static_cast<void>(put(io.err, line + "\n"));
  }
  o.diagnostics_written = written && (format == Format::Json || format == Format::Fb);
}

}  // namespace

void add_dump_command(Cli& cli, DumpArgs& args) {
  args.app = cli.app().add_subcommand("dump", "Decoded pictures as Y4M or planar YUV, with per-frame MD5");
  args.app->alias("decode");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file (required unless --diff)");
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  const std::vector<std::string> stages = {"recon",  "pred",    "residual", "predeblock",
                                           "presao", "precdef", "prelr",    "coeffs"};
  a.add_option("--stage", args.stages, "Plane stage to dump (recon; the others need an analysis plugin), repeatable")
      ->check(CLI::IsMember(stages))
      ->allow_extra_args(false);
  a.add_option("--plugin", args.plugin, "Analysis plugin id for non-recon stages");
  cli.add_choice(a, "--container", args.container, "Output container", {"y4m", "yuv", "png", "png16"});
  a.add_flag("--raw", args.raw, "Shorthand for --container yuv (output; input geometry is --raw-format)");
  a.add_flag("--y4m", args.y4m, "Shorthand for --container y4m");
  a.add_flag("--png", args.png, "Shorthand for --container png (8-bit, tone-mapped with the `ovt render` defaults)");
  a.add_flag("--png16", args.png16, "Shorthand for --container png16 (16-bit code values)");
  cli.add_choice(a, "--range", args.range, "Override the signalled video range for png output",
                 {"auto", "full", "limited"});
  a.add_flag("--info", args.info, "Add per-frame geometry, bit depths and colour description to the manifest");
  a.add_option("--pixel", args.pixels, "Add the Y, U, V code values at x,y (coded coordinates) to the manifest")
      ->allow_extra_args(false);
  cli.add_choice(a, "--histogram", args.histogram, "Add a 2^bit_depth-bin histogram of one plane to the manifest",
                 {"y", "u", "v"});
  a.add_option("--bitdepth", args.bitdepth, "Output sample depth: 8..16 or native (rounding right shift, left shift)");
  cli.add_choice(a, "--order", args.order, "Output order (decode needs an analysis plugin: --stage or --plugin)",
                 {"display", "decode"});
  a.add_flag("--crop,!--no-crop", args.crop, "Apply the conformance window / render size (default)");
  a.add_flag("!--coded-size", args.crop, "Dump and hash the coded (uncropped) planes; equals --no-crop");
  a.add_flag("--md5", args.md5, "Per-frame MD5 over the written planes (ffmpeg framemd5 layout) and the sequence MD5");
  a.add_option("--md5-file", args.md5_file, "Where --md5 writes its lines (default <output>.md5)");
  a.add_flag("--hw", args.hw, "Allow hardware decoding (output may differ between devices)");
  a.add_flag("--sw", args.sw, "Force the software decoder (the default)");
  a.add_flag("--no-film-grain", args.no_film_grain,
             "AV1: output the pictures without film-grain synthesis (grain-less references; software path)");
  cli.add_choice(a, "--plane", args.plane, "Write one plane only (headerless yuv only)", {"y", "u", "v", "all"});
  a.add_option("--frames", args.frames, "Frame selector (display indices; §12.1.5 grammar), repeatable")
      ->allow_extra_args(false);
  a.add_option("--diff", args.diff, "Structural diff of two stored records (.fa, .fa.zst, .index.fb, fb, .json)")
      ->expected(2)
      ->type_name("<A> <B>");
  a.add_option("--seek", args.seek, "Shorthand for --frames n-n plus --time; with --frames, the start of the range");
  a.add_flag("!--nocrop", args.crop, "Alias of --no-crop")->group("Aliases");
  a.add_flag("--display-order", args.display_order, "Alias of --order display")->group("Aliases");
  a.add_flag("--decode-order", args.decode_order, "Alias of --order decode")->group("Aliases");
  a.add_option("--plane-stage", args.stages, "Alias of --stage")
      ->check(CLI::IsMember(stages))
      ->group("Aliases")
      ->allow_extra_args(false);
}

namespace {

// Opens the input, builds its index, checks the selection against it and opens the playback decoder; false with `o`
// filled on failure.
bool open_decoder(const DumpArgs& args, const Plan& plan, Opened& in, Shown& shown,
                  std::unique_ptr<ovt_Decoder, DecoderClose>& dec, DumpOutcome& o) {
  if (const ovt_status st = open_input(args, in); st != OVT_OK) {
    o.code = st == OVT_E_CANCELLED ? ExitCode::Cancelled : from_status(st);
    o.diagnostics.push_back(input_failure(args.file, st));
    return false;
  }
  shown = raw_stream(in) ? shown_raw_frames(in.container.get()) : shown_frames(in.index);
  if (auto bad = check_range(plan, shown.rap.size())) {
    o.usage = std::move(bad);
    return false;
  }
  ovt_Decoder* raw_dec = nullptr;
  ovt_DecoderOptions options{};
  options.struct_size = sizeof(options);
  options.prefer_hw = args.hw ? 1 : 0;  // ovt_decoder_open() values: 1 = hardware when it opens
  options.film_grain = args.no_film_grain ? OVT_FILM_GRAIN_SKIP : OVT_FILM_GRAIN_APPLY;
  if (const ovt_status st = ovt_decoder_open_ex(in.stream.get(), &options, &raw_dec); st != OVT_OK) {
    // §12.2.6 --no-film-grain row (WI-1.507d, #1207): a decoder that cannot disable grain is a missing view, exit 4
    // with one CLI-0012; the library's "decoder <id> cannot disable film grain" names the decoder.
    if (const std::string why = last_error_message("DEC-PLAY-0003"); !why.empty()) {
      constexpr std::string_view kPrefix = "decoder ";
      o = not_available(fmt::format("film-grain control is not available: {}",
                                    why.starts_with(kPrefix) ? why.substr(kPrefix.size()) : why));
      return false;
    }
    o.code = from_status(st);
    o.diagnostics.push_back(make_diag(
        "Error", "CLI-0009", fmt::format("input '{}': no playback decoder: {}", args.file, ovt_status_string(st))));
    return false;
  }
  dec.reset(raw_dec);
  // With --no-film-grain the AV1 path is software whatever --hw says (the hardware paths apply grain), so the
  // device-dependence warning would be wrong for it (§12.2.6, #1207 item 5).
  const bool av1_software =
      args.no_film_grain && ovt_stream_codec(in.stream.get()) == static_cast<uint8_t>(fb::Codec::AV1);
  if (args.hw && !av1_software) {
    log_message(OVT_LOG_WARN, "dump", "--hw: hardware-decoded pictures may differ between devices");
  }
  return true;
}

// The renderer of a png dump, or the picture file of a y4m/yuv dump; false with `o` filled on failure.
bool open_outputs(const Plan& plan, PngWriter& png, std::unique_ptr<std::FILE, StdioClose>& file, DumpOutcome& o) {
  if (plan.path.empty() || plan.path == "-") {
    return true;
  }
  if (plan.png()) {
    // §12.2.6 and FR-LNX-007 (#1223 item 5, rc112): exit 4 without a Vulkan driver; a software driver (lavapipe,
    // OVT_RENDER_SOFTWARE=1) is enough.
    std::string why;
    if (!png.open(why)) {
      o = not_available(fmt::format("png output is not available: {}", why));
      return false;
    }
    return true;
  }
  file.reset(std::fopen(plan.path.c_str(), "wb"));
  if (!file) {
    fail_write(o, plan.path);
    return false;
  }
  return true;
}

// ---- the analysis path (WI-2.521c, #1189, #1199, #1289) -----------------------------------------------------------

// One requested stage's output: its file, hashes and DumpOutput.
struct StageOut {
  StageRequest req;
  std::string path;  // this stage's file ("" none, "-" stdout)
  std::unique_ptr<std::FILE, StdioClose> file;
  FrameMd5 md5;
  std::unique_ptr<fb::DumpOutputT> output = std::make_unique<fb::DumpOutputT>();
  std::string md5_text;
  PictureFormat format;
};

// One selected frame's bytes per stage, held until every frame before it in the output order is written.
struct StageFrame {
  std::int32_t decode = 0;
  std::int32_t display = -1;
  std::vector<Bytes> bytes;  // per stage
  std::vector<PictureFormat> format;
};

std::string stage_path(std::string pattern, std::string_view stage) {
  if (const std::size_t at = pattern.find("{stage}"); at != std::string::npos) {
    pattern.replace(at, 7, stage);
  }
  return pattern;
}

// The message of the thread's last library error (ovt_last_error(), §12.3.3), "" when there is none.
std::string last_error_text() {
  const ovt_Buffer last = ovt_last_error();
  flatbuffers::Verifier v(last.data, last.size);
  if (last.data == nullptr || last.size == 0 || !v.VerifyBuffer<fb::Diagnostic>(nullptr)) {
    return {};
  }
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(last.data);
  return d->message() != nullptr ? d->message()->str() : std::string();
}

// The decode indices to write, in output order, and each decode index's display index (-1 for a hidden frame): the
// display order holds the shown frames only, `--order decode` every frame (selectors then count decode indices).
struct StageSelection {
  std::vector<std::int32_t> emit;
  std::vector<std::int32_t> display_of;
};

std::optional<UsageIssue> select_stage_frames(const fb::StreamIndex& idx, const DumpArgs& args, const Plan& p,
                                              StageSelection& sel) {
  const std::size_t n = idx.frames() == nullptr ? 0 : idx.frames()->size();
  sel.display_of.assign(n, -1);
  std::vector<std::int32_t> order;
  if (idx.display_order() != nullptr) {
    for (const std::int32_t d : *idx.display_order()) {
      if (d >= 0 && static_cast<std::size_t>(d) < n) {
        sel.display_of[static_cast<std::size_t>(d)] = static_cast<std::int32_t>(order.size());
        order.push_back(d);
      }
    }
  }
  if (p.decode_order) {
    order.resize(n);
    std::iota(order.begin(), order.end(), 0);
  }
  if (auto bad = check_range(p, order.size())) {
    return bad;
  }
  const std::uint64_t first = args.seek >= 0 && !args.frames.empty() ? static_cast<std::uint64_t>(args.seek) : 0;
  for (std::size_t i = first; i < order.size(); ++i) {
    const bool rap = idx.frames()->Get(static_cast<flatbuffers::uoffset_t>(order[i]))->is_rap();
    if (selected(p.parts, i, rap)) {
      sel.emit.push_back(order[i]);
    }
  }
  return std::nullopt;
}

// The bytes of stage `req` of one analysed frame: the planes `ovt_analysis_plane` serves, in plane order. The
// unsigned stages go through the playback path's writer (crop, --bitdepth, --plane); the signed ones (residual,
// coeffs) are written as they are, tightly packed at the coded size.
bool stage_bytes(ovt_Analysis* an, const fb::FrameAnalysis& fa, const StageRequest& req, const Plan& p, Bytes& out,
                 PictureFormat& format, std::string& why) {
  ovt_Picture pic{};
  pic.struct_size = sizeof(pic);
  const fb::FrameInfo* info = fa.frame();
  pic.chroma_format = info != nullptr ? info->chroma_format() : 1;
  if (info != nullptr && info->crop() != nullptr) {
    pic.crop_x = info->crop()->x();
    pic.crop_y = info->crop()->y();
    pic.crop_w = info->crop()->w();
    pic.crop_h = info->crop()->h();
  }
  bool is_signed = false;
  if (fa.planes() != nullptr) {
    for (const fb::PlaneRef* ref : *fa.planes()) {
      if (static_cast<std::uint8_t>(ref->stage()) != req.value || ref->plane() > 2 || ref->blob_id() == nullptr) {
        continue;
      }
      ovt_PlaneView view{};
      if (const ovt_status st = ovt_analysis_plane(an, ref->blob_id()->c_str(), &view); st != OVT_OK) {
        why = fmt::format("plane '{}' cannot be read: {}", ref->blob_id()->c_str(), ovt_status_string(st));
        return false;
      }
      pic.planes[ref->plane()] = view;
      is_signed = is_signed || view.is_signed != 0;
    }
  }
  if (pic.planes[0].data == nullptr) {
    // §12.2.6, CLI-0012 (#1946): a frame without planes for the stage (an AV1 hidden frame on the stock aom plugin,
    // whose Reconstruction planes cover shown frames only) stops the dump here; WI-2.159b (libaom snapshot patch) lifts
    // it.
    why =
        fmt::format("stage {} is not available for decode index {}: plugin {} delivered no luma plane for it", req.name,
                    fa.frame() != nullptr && fa.frame()->id() != nullptr ? fa.frame()->id()->decode_index() : -1,
                    ovt_analysis_plugin_id(an));
    return false;
  }
  if (!is_signed) {
    format = append_planes(pic, p.sel, out);
    return true;
  }
  format = PictureFormat{pic.planes[0].width, pic.planes[0].height, pic.chroma_format, pic.planes[0].bit_depth};
  for (std::size_t plane = 0; plane < 3; ++plane) {
    const ovt_PlaneView& v = pic.planes[plane];
    if (v.data == nullptr || !p.sel.planes.at(plane)) {
      continue;
    }
    const std::size_t row = static_cast<std::size_t>(v.width) * v.sample_bytes;
    for (std::uint32_t y = 0; y < v.height; ++y) {
      const std::uint8_t* at =
          std::next(v.data, static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * v.stride_bytes));
      out.insert(out.end(), at, std::next(at, static_cast<std::ptrdiff_t>(row)));
    }
  }
  return true;
}

// Writes one held frame to every stage's file and hashes it; false on a write error (`why` empty) or a Y4M format
// change (`why` says which).
bool write_stage_frame(const Plan& p, const Shown& shown, std::FILE* to_stdout, std::vector<StageOut>& outs,
                       const StageFrame& f, std::string& why) {
  for (std::size_t i = 0; i < outs.size(); ++i) {
    StageOut& so = outs[i];
    std::FILE* stream = so.file ? so.file.get() : (so.path == "-" ? to_stdout : nullptr);
    const PictureFormat& format = f.format[i];
    const Bytes& bytes = f.bytes[i];
    if (so.output->frames_written == 0) {
      so.format = format;
      so.output->width = format.width;
      so.output->height = format.height;
      so.output->chroma_format = format.chroma_format;
      so.output->bit_depth = format.bit_depth;
      if (stream != nullptr && p.y4m() && !put(stream, y4m_header({format, shown.fps_num, shown.fps_den, false, 0}))) {
        return false;
      }
    } else if (stream != nullptr && p.y4m() && !(format == so.format)) {
      why = fmt::format("picture format changes at display index {}", f.display);
      return false;
    }
    if (stream != nullptr && ((p.y4m() && !put(stream, kY4mFrame)) || !put(stream, bytes))) {
      return false;
    }
    if (p.md5) {
      const std::string digest = so.md5.frame(bytes);
      so.md5_text += md5_line(f.display, f.decode, digest);
      auto h = std::make_unique<fb::FrameHashT>();
      h->frame = std::make_unique<fb::FrameId>(f.decode, f.display);
      h->md5 = digest;
      so.output->md5.push_back(std::move(h));
    }
    ++so.output->frames_written;
  }
  return true;
}

struct AnalysisBuffer {
  ovt_Buffer b{nullptr, 0};
  AnalysisBuffer() = default;
  AnalysisBuffer(const AnalysisBuffer&) = delete;
  AnalysisBuffer& operator=(const AnalysisBuffer&) = delete;
  AnalysisBuffer(AnalysisBuffer&&) = delete;
  AnalysisBuffer& operator=(AnalysisBuffer&&) = delete;
  ~AnalysisBuffer() { ovt_buffer_free(&b); }
};

// Opens the analysis handle on --plugin (or the codec's default) and checks that it exports every requested stage;
// null with `o` filled otherwise. `mask` is the PlaneStage bit mask of the stages.
std::unique_ptr<ovt_Analysis, AnalysisDeleter> open_stage_plugin(const DumpArgs& args, const Globals& g,
                                                                 const Plan& plan, ovt_Stream* stream,
                                                                 std::uint32_t& mask, DumpOutcome& o) {
  apply_plugin_search_path(g);
  static_cast<void>(ovt_plugins_scan());
  AnalyzeOutcome opened;
  std::unique_ptr<ovt_Analysis, AnalysisDeleter> an = open_primary(args.plugin, stream, opened);
  if (an == nullptr) {
    if (opened.code == ExitCode::Unsupported && !opened.diagnostics.empty()) {
      // No analysis plugin for the codec: the stage is a missing view (§12.2.6 `--stage`, CLI-0012 at Error, exit 4).
      o = not_available(
          fmt::format("stage {} is not available: {}", plan.stages.front().name, opened.diagnostics.front().message));
    } else {
      o.code = opened.code;
      o.diagnostics = std::move(opened.diagnostics);
    }
    return nullptr;
  }
  const ovt_AnalysisCaps* caps = ovt_analysis_caps(an.get());
  mask = 0;
  for (const StageRequest& r : plan.stages) {
    if (caps == nullptr || ((caps->plane_stages >> r.value) & 1U) == 0) {
      o = not_available(fmt::format("stage {} is not available: plugin {} does not export it", r.name,
                                    ovt_analysis_plugin_id(an.get())));
      return nullptr;
    }
    mask |= 1U << r.value;
  }
  return an;
}

// One StageOut per requested stage, its file created (not for a hash-only run or stdout).
bool open_stage_files(const Plan& plan, std::vector<StageOut>& outs, DumpOutcome& o) {
  for (std::size_t i = 0; i < outs.size(); ++i) {
    StageOut& so = outs[i];
    so.req = plan.stages[i];
    so.path = stage_path(plan.path, so.req.name);
    so.output->stage = static_cast<fb::PlaneStage>(so.req.value);
    so.output->path = so.path;
    so.output->container = so.path.empty() ? "" : container_name(plan.container);
    if (!so.path.empty() && so.path != "-") {
      so.file.reset(std::fopen(so.path.c_str(), "wb"));
      if (!so.file) {
        fail_write(o, so.path);
        return false;
      }
    }
  }
  return true;
}

// Writes the frames of `held` that are next in the output order; false with `o` filled on a failed write.
bool flush_stage_frames(const Plan& plan, const Shown& shown, std::FILE* to_stdout, const std::string& file,
                        const StageSelection& sel, std::vector<StageOut>& outs,
                        std::map<std::int32_t, StageFrame>& held, std::size_t& next, DumpOutcome& o) {
  std::string why;
  while (next < sel.emit.size() && held.contains(sel.emit[next])) {
    const auto it = held.find(sel.emit[next]);
    if (!write_stage_frame(plan, shown, to_stdout, outs, it->second, why)) {
      if (why.empty()) {
        o.code = ExitCode::Io;
      } else {
        o.diagnostics.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", file, why)));
        o.code = ExitCode::Unsupported;
      }
      return false;
    }
    held.erase(it);
    ++next;
  }
  return true;
}

// Analyses decode index `d` and cuts every stage's bytes out of its planes; false with `o` filled on failure.
bool analyse_stage_frame(ovt_Analysis* an, std::uint32_t mask, std::int32_t d, std::int32_t display,
                         const std::vector<StageOut>& outs, const Plan& plan, StageFrame& f, DumpOutcome& o) {
  AnalysisBuffer record;
  if (const ovt_status st = ovt_analysis_frame(an, d, mask, nullptr, &record.b); st != OVT_OK) {
    const std::string text = last_error_text();
    o.diagnostics.push_back(
        make_diag("Error", "CLI-0009",
                  fmt::format("analysis of decode index {}: {}", d, text.empty() ? ovt_status_string(st) : text)));
    o.code = from_status(st);
    return false;
  }
  f.decode = d;
  f.display = display;
  f.bytes.resize(outs.size());
  f.format.resize(outs.size());
  const auto* fa = flatbuffers::GetRoot<fb::FrameAnalysis>(record.b.data);
  std::string why;
  for (std::size_t i = 0; i < outs.size() && why.empty(); ++i) {
    static_cast<void>(stage_bytes(an, *fa, outs[i].req, plan, f.bytes[i], f.format[i], why));
  }
  if (!why.empty()) {
    o.diagnostics.push_back(make_diag("Error", "CLI-0012", why));
    o.code = ExitCode::Unsupported;
    return false;
  }
  return true;
}

// Closes the stage files (removed on failure unless --partial-ok, §12.1.2), finishes the hashes and writes the
// --md5 files.
void close_stage_files(const Plan& plan, const Globals& g, std::vector<StageOut>& outs, DumpOutcome& o) {
  for (StageOut& so : outs) {
    so.output->sequence_md5 = plan.md5 ? so.md5.sequence() : "";
    if (so.file) {
      const bool flushed = std::fflush(so.file.get()) == 0;
      so.file.reset();
      if (o.code != ExitCode::Ok && !g.partial_ok) {
        static_cast<void>(std::remove(so.path.c_str()));
      } else if (!flushed) {
        fail_write(o, so.path);
      }
    }
    if (!plan.md5_pattern.empty() && o.code == ExitCode::Ok &&
        !write_md5_file(stage_path(plan.md5_pattern, so.req.name), so.md5_text, so.output->sequence_md5)) {
      fail_write(o, stage_path(plan.md5_pattern, so.req.name));
    }
  }
}

// The analysis path of `ovt dump`: ovt_analysis_frame() for each selected frame in ascending decode order (the warm
// decoder of §7.5.3), the frames held until their --order position, every requested stage written to its own file.
DumpOutcome run_dump_stages(const DumpArgs& args, const Globals& g, const DumpStreams& io, Plan& plan,
                            Clock::time_point t0) {
  DumpOutcome o;
  Opened in;
  if (const ovt_status st = open_input(args, in); st != OVT_OK) {
    o.code = st == OVT_E_CANCELLED ? ExitCode::Cancelled : from_status(st);
    o.diagnostics.push_back(input_failure(args.file, st));
    return o;
  }
  StageSelection sel;
  if (auto bad = select_stage_frames(*flatbuffers::GetRoot<fb::StreamIndex>(in.index.data()), args, plan, sel)) {
    o.usage = std::move(bad);
    return o;
  }
  std::uint32_t mask = 0;
  const std::unique_ptr<ovt_Analysis, AnalysisDeleter> an = open_stage_plugin(args, g, plan, in.stream.get(), mask, o);
  std::vector<StageOut> outs(plan.stages.size());
  if (an == nullptr || !open_stage_files(plan, outs, o)) {
    return o;
  }

  const Shown shown = shown_frames(in.index);
  Run r;
  std::vector<std::int32_t> ascending = sel.emit;
  std::ranges::sort(ascending);
  std::map<std::int32_t, StageFrame> held;
  std::size_t next = 0;
  const Clock::time_point t_decode = Clock::now();
  for (const std::int32_t d : ascending) {
    if (cancel_requested()) {
      o.code = ExitCode::Cancelled;
      break;
    }
    StageFrame f;
    if (!analyse_stage_frame(an.get(), mask, d, sel.display_of[static_cast<std::size_t>(d)], outs, plan, f, o)) {
      break;
    }
    if (r.first_frame_ms < 0) {
      r.first_frame_ms = ms_since(t_decode);
    }
    held.emplace(d, std::move(f));
    if (!flush_stage_frames(plan, shown, io.out, args.file, sel, outs, held, next, o)) {
      break;
    }
  }
  r.decode_ms = ms_since(t_decode);
  if (o.code == ExitCode::Ok && next == 0) {
    o.diagnostics.push_back(
        make_diag("Error", "CLI-0009", fmt::format("input '{}': no selected picture was decoded", args.file)));
    o.code = ExitCode::Corrupt;
  }
  if (o.code == ExitCode::Io && o.diagnostics.empty()) {
    fail_write(o, plan.path == "-" ? "stdout" : plan.path);
  }
  close_stage_files(plan, g, outs, o);
  r.output = std::move(*outs.front().output);
  for (std::size_t i = 1; i < outs.size(); ++i) {
    r.more_outputs.push_back(std::move(outs[i].output));
  }
  report(args, plan, g, io, Report{&in, ovt_analysis_plugin_id(an.get()), t0}, r, o);
  return o;
}

}  // namespace

DumpOutcome run_dump(const DumpArgs& args, const Globals& g, const DumpStreams& io) {
  DumpOutcome o;
  const Clock::time_point t0 = Clock::now();
  if (args.file.empty()) {
    o.usage = UsageIssue{"CLI-0001", "file is required", kCommand};
    return o;
  }
  Plan plan;
  if (auto bad = make_plan(args, g, io, plan)) {
    o.usage = std::move(bad);
    return o;
  }
  if (plan.analysis) {
    return run_dump_stages(args, g, io, plan, t0);
  }
  Opened in;
  Shown shown;
  std::unique_ptr<ovt_Decoder, DecoderClose> dec;
  if (!open_decoder(args, plan, in, shown, dec, o)) {
    return o;
  }
  PngWriter png;
  std::unique_ptr<std::FILE, StdioClose> file;
  if (!open_outputs(plan, png, file, o)) {
    return o;
  }

  Run r;
  r.output.stage = fb::PlaneStage::Reconstruction;
  r.output.path = plan.path;
  r.output.container = plan.path.empty() ? "" : container_name(plan.container);
  PictureSink sink(plan, file ? file.get() : (plan.path == "-" ? io.out : nullptr), shown, &png);
  o.code = decode_all(dec.get(), args.file, plan, shown, sink, r, o.diagnostics);
  if (r.usage || !r.unsupported.empty()) {  // a view error at the first picture: no manifest (#1223 items 3, 4)
    finish_files(plan, g, std::move(file), r, o);
    if (r.usage) {
      o.usage = std::move(r.usage);
      return o;
    }
    return not_available(r.unsupported);
  }
  if (o.code == ExitCode::Io && o.diagnostics.empty()) {
    fail_write(o, !r.failed_path.empty() ? r.failed_path : plan.path == "-" ? "stdout" : plan.path);
  }
  r.output.sequence_md5 = plan.md5 ? sink.sequence() : "";
  finish_files(plan, g, std::move(file), r, o);
  report(args, plan, g, io, Report{&in, ovt_decoder_id(dec.get()), t0}, r, o);
  return o;
}

}  // namespace ovt::cli::cmd

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt extract` (chapter 12 §12.2.7, WI-1.508). Builds the StreamIndex of one track, resolves the §12.1.5 selectors
// to a unit set (exact units, the units of container samples, or frames with the min-CVS decode chain of
// ovt_stream_min_cvs_units()), filters by temporal id and writes the units re-framed by ovt_stream_extract()
// (Annex B, Section 5 OBUs or IVF). The result is an ExtractManifest; `--decode` hands the selected frames to
// `ovt dump` instead.
//
// Routing follows `ovt dump` (§12.2.6 "Output"): with `-o <file>` the stream goes to the file and the manifest to
// stdout in --format; with `-o -`, or without `-o`, the stream goes to stdout and the manifest to stderr as one JSON
// line; binary never goes to a terminal (CLI-0010).

#include "cmd/extract.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/dump.h"
#include "cmd/probe.h"  // the §12.1.5 selector
#include "input_open.h"
#include "output/fb_json.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

using Bytes = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;

constexpr const char* kCommand = "ovt extract";
constexpr std::uint8_t kAv1SequenceHeader = 1;  // OBU_SEQUENCE_HEADER

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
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
struct BufferFree {
  void operator()(ovt_Buffer* b) const noexcept { ovt_buffer_free(b); }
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
  return b.empty() || std::fwrite(b.data(), 1, b.size(), f) == b.size();
}

// ---- the validated invocation ---------------------------------------------------------------------------------

struct Plan {
  std::vector<SelectorPart> units;
  std::vector<SelectorPart> samples;
  std::vector<SelectorPart> frames;
  bool by_units = false;
  bool by_samples = false;
  bool by_frames = false;
  bool raps = false;
  bool min_cvs = true;
  bool with_sei = true;
  int temporal_id = -1;
  std::string to;  // "" = the codec's default
  std::string path;
  bool manifest_to_err = false;
  bool decode = false;
  bool timed = false;
  std::string unsupported;  // a CLI-0012 message: exit 4 before anything is opened
};

UsageIssue usage(std::string code, std::string message) {
  return UsageIssue{std::move(code), std::move(message), kCommand};
}

UsageIssue exclusive(std::string_view a, std::string_view b) {
  return usage("CLI-0006", fmt::format("options {} and {} are mutually exclusive", a, b));
}

std::optional<UsageIssue> parse_parts(const std::vector<std::string>& sels, std::string_view flag,
                                      std::vector<SelectorPart>& parts) {
  for (const std::string& s : sels) {
    const auto p = parse_selector(s);
    if (!p) {
      return usage("CLI-0003", fmt::format("bad selector '{}': not a {} selector", s, flag));
    }
    parts.insert(parts.end(), p->begin(), p->end());
  }
  return std::nullopt;
}

std::optional<UsageIssue> plan_output(const ExtractArgs& a, const Globals& g, const ExtractStreams& io, Plan& p) {
  p.path = io.output_given ? g.output : "-";
  p.manifest_to_err = p.path == "-";
  if (p.manifest_to_err && g.format == Format::Fb) {
    return exclusive("-o -", "--format fb");
  }
  if ((p.manifest_to_err || g.format == Format::Fb) && io.stdout_tty && !a.decode) {
    return usage("CLI-0010", "refusing to write binary to a terminal; use -o");
  }
  return std::nullopt;
}

std::optional<UsageIssue> make_plan(const ExtractArgs& a, const Globals& g, const ExtractStreams& io, Plan& p) {
  if (a.decode && !a.to.empty()) {
    return exclusive("--decode", "--to");
  }
  if (a.decode && a.temporal_id >= 0) {
    return exclusive("--decode", "--temporal-id");
  }
  if (a.temporal_id < -1) {
    return usage("CLI-0001", fmt::format("--temporal-id: invalid value '{}' (0 or more)", a.temporal_id));
  }
  if (auto bad = plan_output(a, g, io, p)) {
    return bad;
  }
  p.by_units = !a.units.empty() || !a.unit_alias.empty();
  p.by_samples = !a.samples.empty();
  p.by_frames = !a.frames.empty() || !a.frame_alias.empty() || a.raps;
  if (auto bad = parse_parts(a.units, "unit", p.units)) {
    return bad;
  }
  if (auto bad = parse_parts(a.unit_alias, "unit", p.units)) {
    return bad;
  }
  if (auto bad = parse_parts(a.samples, "sample", p.samples)) {
    return bad;
  }
  if (auto bad = parse_parts(a.frames, "frame", p.frames)) {
    return bad;
  }
  if (auto bad = parse_parts(a.frame_alias, "frame", p.frames)) {
    return bad;
  }
  // §12.2.7: --raps is `--frames rap --no-min-cvs --with-sei`.
  p.raps = a.raps;
  if (a.raps) {
    p.frames.push_back(SelectorPart{SelectorPart::Kind::Rap, 0, UINT64_MAX, 1});
  }
  p.min_cvs = a.raps ? false : a.min_cvs;
  p.with_sei = a.raps ? true : a.with_sei;
  p.temporal_id = a.temporal_id;
  p.to = a.to;
  p.decode = a.decode;
  p.timed = g.time;
  if (a.to == "mp4") {
    p.unsupported = "format mp4 is not available: the MP4 writer arrives in phase 4";
  }
  return std::nullopt;
}

// ---- input --------------------------------------------------------------------------------------------------

struct Opened {
  std::unique_ptr<ovt_File, FileClose> file;
  std::unique_ptr<ovt_Container, ContainerClose> container;
  std::unique_ptr<ovt_Stream, StreamClose> stream;
  Bytes index;
  [[nodiscard]] const fb::StreamIndex& idx() const { return *flatbuffers::GetRoot<fb::StreamIndex>(index.data()); }
};

Diagnostic input_failure(const std::string& path, ovt_status st) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not recognised"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  return make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason));
}

ovt_status open_input(const ExtractArgs& a, Opened& in) {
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

// ---- selection ----------------------------------------------------------------------------------------------

struct Selection {
  std::vector<std::uint32_t> units;   // ascending
  std::vector<std::int32_t> targets;  // the --frames targets (decode indices), for --decode and the chain length
  std::uint32_t decode_chain_length = 0;
};

std::optional<UsageIssue> check_range(const std::vector<SelectorPart>& parts, std::string_view flag,
                                      std::uint64_t count, std::string_view what) {
  const std::uint64_t last = count == 0 ? 0 : count - 1;
  for (const SelectorPart& part : parts) {
    if (part.kind == SelectorPart::Kind::Range && (count == 0 || part.first > last)) {
      return usage("CLI-0003", fmt::format("bad selector '{}': index {} > last {} {}", flag, part.first, what, last));
    }
  }
  return std::nullopt;
}

// The first id-like field of a parameter set's header tree (the rule of the analysis session and the playback
// host, analysis/session.cpp): vps / sps / pps ids of H.264 and H.265.
std::optional<std::uint64_t> header_ps_id(const fb::SyntaxNode* root) {
  static constexpr std::array<std::string_view, 5> kIdNames = {"vps_video_parameter_set_id", "seq_parameter_set_id",
                                                               "sps_seq_parameter_set_id", "pic_parameter_set_id",
                                                               "pps_pic_parameter_set_id"};
  std::vector<const fb::SyntaxNode*> stack;
  if (root != nullptr) {
    stack.push_back(root);
  }
  while (!stack.empty()) {
    const fb::SyntaxNode* node = stack.back();
    stack.pop_back();
    if (node->name() != nullptr &&
        std::find(kIdNames.begin(), kIdNames.end(), node->name()->string_view()) != kIdNames.end()) {
      return node->uvalue();
    }
    if (node->children() != nullptr) {
      for (std::uint32_t i = node->children()->size(); i > 0; --i) {
        stack.push_back(node->children()->Get(i - 1));
      }
    }
  }
  return std::nullopt;
}

// --raps: "every RAP picture with its parameter sets" (§12.2.7): the last parameter set of each (type, id) before
// the picture's first VCL unit (AV1: the last sequence header), as core/src/index/min_cvs.cpp does. A copy the
// picture carries itself therefore wins over one re-sent earlier and is written once, as one of the picture's own
// units; only copies before the picture's first unit are added here.
void add_parameter_sets_before(const fb::StreamIndex& idx, std::uint32_t first_unit, std::uint32_t first_vcl,
                               std::vector<char>& pick) {
  const auto* sets = idx.parameter_sets();
  if (sets == nullptr) {
    return;
  }
  const bool av1 = idx.codec() == fb::Codec::AV1;
  std::map<std::pair<std::uint8_t, std::int64_t>, std::uint32_t> last;
  for (const fb::Unit* u : *sets) {
    if (u->index() >= first_vcl || (av1 && u->type() != kAv1SequenceHeader)) {
      continue;
    }
    const auto id = av1 ? std::optional<std::uint64_t>{0} : header_ps_id(u->header());
    last[{u->type(), id ? static_cast<std::int64_t>(*id) : -1}] = u->index();
  }
  for (const auto& [key, unit] : last) {
    if (unit < first_unit) {
      pick[unit] = 1;
    }
  }
}

// True for a unit that carries picture data: an H.264 slice (types 1 to 5), an H.265 VCL NAL (types 0 to 31) or an
// AV1 frame, frame header or tile group OBU (same rule as core/src/index/min_cvs.cpp).
bool is_vcl_unit(fb::Codec codec, std::uint32_t type) {
  switch (codec) {
    case fb::Codec::H264:
      return type >= 1 && type <= 5;
    case fb::Codec::H265:
      return type <= 31;
    case fb::Codec::AV1:
      return type == 3 || type == 4 || type == 6;
    default:
      return false;
  }
}

// Picks: one byte per unit, 1 when the unit is written.
using Picks = std::vector<char>;

void select_by_units(const Plan& p, Picks& pick) {
  for (std::uint32_t i = 0; i < pick.size(); ++i) {
    if (selected(p.units, i, false)) {
      pick[i] = 1;
    }
  }
}

// True when the frame the unit belongs to is a random access point.
bool unit_in_rap_frame(const fb::StreamIndex& idx, const fb::Unit& u) {
  const fb::FrameId* f = u.frame();
  const auto* frames = idx.frames();
  return f != nullptr && f->decode_index() >= 0 && frames != nullptr &&
         static_cast<std::uint32_t>(f->decode_index()) < frames->size() &&
         frames->Get(static_cast<std::uint32_t>(f->decode_index()))->is_rap();
}

std::optional<UsageIssue> select_by_samples(const Plan& p, const fb::StreamIndex& idx, Picks& pick) {
  const auto* units = idx.units();
  std::int64_t last_sample = -1;
  for (const fb::Unit* u : *units) {
    last_sample = std::max<std::int64_t>(last_sample, u->sample_index());
  }
  if (last_sample < 0) {
    return usage("CLI-0003", "bad selector '--samples': the stream has no container samples");
  }
  if (auto bad = check_range(p.samples, "--samples", static_cast<std::uint64_t>(last_sample) + 1, "sample")) {
    return bad;
  }
  for (std::uint32_t i = 0; i < pick.size(); ++i) {
    const fb::Unit& u = *units->Get(i);
    if (u.sample_index() >= 0 &&
        selected(p.samples, static_cast<std::uint64_t>(u.sample_index()), unit_in_rap_frame(idx, u))) {
      pick[i] = 1;
    }
  }
  return std::nullopt;
}

// The min-CVS chain of frame `t` (§12.3.8) into `pick`; returns the number of distinct frames it covers.
ovt_status pick_min_cvs(const Plan& p, const Opened& in, std::int32_t t, Picks& pick, std::uint32_t& chain_frames) {
  ovt_Buffer raw{nullptr, 0};
  const ovt_status st = ovt_stream_min_cvs_units(in.stream.get(), t, p.with_sei ? 1 : 0, &raw);
  const std::unique_ptr<ovt_Buffer, BufferFree> owner(&raw);
  if (st != OVT_OK) {
    return st;
  }
  const auto* units = in.idx().units();
  const auto* list = flatbuffers::GetRoot<fb::UIntList>(raw.data);
  std::set<std::int32_t> chain;
  if (list->values() != nullptr) {
    for (const std::uint32_t u : *list->values()) {
      if (u < pick.size()) {
        pick[u] = 1;
        if (const fb::FrameId* f = units->Get(u)->frame(); f != nullptr && f->decode_index() >= 0) {
          chain.insert(f->decode_index());
        }
      }
    }
  }
  chain_frames = static_cast<std::uint32_t>(chain.size());
  return OVT_OK;
}

// `--no-min-cvs`: the frame's own units without SEI; `--raps` adds the parameter sets they depend on.
void pick_own_units(const Plan& p, const fb::StreamIndex& idx, const fb::FrameInfo& frame,
                    const std::set<std::uint32_t>& sei, Picks& pick) {
  if (frame.units() == nullptr) {
    return;
  }
  const auto n = static_cast<std::uint32_t>(pick.size());
  std::uint32_t first = n;
  std::uint32_t first_vcl = n;
  for (const std::uint32_t u : *frame.units()) {
    if (u < n && !sei.contains(u)) {
      pick[u] = 1;
    }
    first = std::min(first, u);
    if (u < n && is_vcl_unit(idx.codec(), idx.units()->Get(u)->type())) {
      first_vcl = std::min(first_vcl, u);
    }
  }
  if (p.raps && first < n) {
    add_parameter_sets_before(idx, first, first_vcl == n ? first : first_vcl, pick);
  }
}

std::optional<UsageIssue> select_by_frames(const Plan& p, const Opened& in, Selection& sel, Picks& pick,
                                           std::vector<Diagnostic>& diags, ExitCode& failed) {
  const fb::StreamIndex& idx = in.idx();
  const auto* frames = idx.frames();
  const auto* order = idx.display_order();
  const std::uint32_t shown = order == nullptr ? 0 : order->size();
  if (auto bad = check_range(p.frames, "--frames", shown, "frame")) {
    return bad;
  }
  std::set<std::uint32_t> sei;
  if (!p.with_sei && idx.sei() != nullptr) {
    for (const fb::Unit* u : *idx.sei()) {
      sei.insert(u->index());
    }
  }
  for (std::uint32_t d = 0; d < shown; ++d) {
    const std::int32_t t = order->Get(d);
    if (t < 0 || frames == nullptr || static_cast<std::uint32_t>(t) >= frames->size()) {
      continue;
    }
    const fb::FrameInfo& frame = *frames->Get(static_cast<std::uint32_t>(t));
    if (!selected(p.frames, d, frame.is_rap())) {
      continue;
    }
    sel.targets.push_back(t);
    if (!p.min_cvs) {
      pick_own_units(p, idx, frame, sei, pick);
      continue;
    }
    std::uint32_t chain_frames = 0;
    if (const ovt_status st = pick_min_cvs(p, in, t, pick, chain_frames); st != OVT_OK) {
      diags.push_back(make_diag("Error", "CLI-0009", fmt::format("min-CVS of frame {}: {}", t, ovt_status_string(st))));
      failed = from_status(st);
      return std::nullopt;
    }
    sel.decode_chain_length = std::max(sel.decode_chain_length, chain_frames);
  }
  return std::nullopt;
}

std::optional<UsageIssue> select_units(const Plan& p, const Opened& in, Selection& sel, std::vector<Diagnostic>& diags,
                                       ExitCode& failed) {
  const fb::StreamIndex& idx = in.idx();
  const auto* units = idx.units();
  const std::uint32_t n = units == nullptr ? 0 : units->size();
  Picks pick(n, 0);
  if (!p.by_units && !p.by_samples && !p.by_frames) {
    std::fill(pick.begin(), pick.end(), 1);  // the whole track
  }
  if (p.by_units) {
    if (auto bad = check_range(p.units, "--units", n, "unit")) {
      return bad;
    }
    select_by_units(p, pick);
  }
  if (p.by_samples) {
    if (auto bad = select_by_samples(p, idx, pick)) {
      return bad;
    }
  }
  if (p.by_frames) {
    if (auto bad = select_by_frames(p, in, sel, pick, diags, failed)) {
      return bad;
    }
    if (failed != ExitCode::Ok) {
      return std::nullopt;
    }
  }
  for (std::uint32_t i = 0; i < n; ++i) {
    if (pick[i] != 0 && (p.temporal_id < 0 || units->Get(i)->temporal_id() <= p.temporal_id)) {
      sel.units.push_back(i);
    }
  }
  return std::nullopt;
}

// ---- result -------------------------------------------------------------------------------------------------

struct Run {
  Bytes bytes;
  fb::ExtractManifestT manifest;
  double index_ms = 0;
  double extract_ms = 0;
};

flatbuffers::DetachedBuffer manifest_record(const fb::ExtractManifestT& m) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(fb::ExtractManifest::Pack(fbb, &m));
  return fbb.Release();
}

bool emit(std::FILE* out, Format format, bool pretty, const Envelope& env, const fb::ExtractManifestT& m) {
  const flatbuffers::DetachedBuffer rec = manifest_record(m);
  const std::span<const std::uint8_t> bytes(rec.data(), rec.size());
  switch (format) {
    case Format::Json:
      return write_json_envelope(out, pretty, env, [&](JsonWriter& w) {
        FbJson(FbSchema::Model)
            .write_root(w, bytes.subspan(sizeof(flatbuffers::uoffset_t)).data(), "ovt.fb.ExtractManifest");
      });
    case Format::Fb: {
      FbStreamWriter w(out);
      const flatbuffers::DetachedBuffer e = build_envelope_record(env, 1U);
      const bool ok = w.write_record(std::span<const std::uint8_t>(e.data(), e.size())) && w.write_record(bytes);
      return w.finish() && ok;
    }
    default:
      return put(out, fmt::format("wrote {} units ({} bytes, {} frames) to {}\n", m.units.size(), m.bytes,
                                  m.frames.size(), m.path == "-" ? "stdout" : m.path));
  }
}

ExtractOutcome not_available(const std::string& message) {
  ExtractOutcome o;
  o.code = ExitCode::Unsupported;
  o.diagnostics.push_back(make_diag("Error", "CLI-0012", message));
  return o;
}

void fail_write(ExtractOutcome& o, std::string path) {
  if (!o.write_failed) {
    o.code = ExitCode::Io;
    o.write_failed = true;
    o.failed_path = std::move(path);
  }
}

// The ExtractManifest in its envelope: to stdout in --format, or to stderr as one JSON line with `-o -`.
void report(const ExtractArgs& args, const Plan& plan, const Globals& g, const ExtractStreams& io, const Opened& in,
            const Run& r, Clock::time_point t0, ExtractOutcome& o) {
  Envelope env;
  env.command = "extract";
  env.input = EnvelopeInput{args.file, ovt_container_size(in.container.get()), {}};
  if (const auto* hash = in.idx().source_hash(); hash != nullptr) {
    env.input->source_hash.assign(hash->begin(), hash->end());
  }
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  if (plan.timed) {
    env.timing =
        Timing{{{"index_ms", r.index_ms}, {"extract_ms", r.extract_ms}, {"wall_ms", ms_since(t0)}}, std::nullopt};
  }
  const bool to_err = plan.manifest_to_err;
  const Format format = to_err ? Format::Json : g.format;
  const bool written = emit(to_err ? io.err : io.out, format, !to_err && g.pretty, env, r.manifest);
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

// The §12.2.7 default format and the codec check (CLI-0012 when the framing does not fit the codec).
std::optional<std::string> resolve_format(const Opened& in, Plan& p) {
  const auto codec = static_cast<fb::Codec>(ovt_stream_codec(in.stream.get()));
  const bool h26x = codec == fb::Codec::H264 || codec == fb::Codec::H265;
  if (p.to.empty()) {
    if (h26x) {
      p.to = "annexb";
    } else if (codec == fb::Codec::AV1) {
      p.to = "obu";
    } else {
      return fmt::format("format is not available: no elementary-stream writer for codec {}", fb::EnumNameCodec(codec));
    }
    return std::nullopt;
  }
  if (p.to == "annexb" && !h26x) {
    return "format annexb is not available: Annex B start-code framing applies to H.264 and H.265 streams (use "
           "obu or ivf)";
  }
  if (p.to != "annexb" && codec != fb::Codec::AV1) {
    return fmt::format("format {} is not available: OBU and IVF framing apply to AV1 streams (use annexb)", p.to);
  }
  return std::nullopt;
}

// --decode: the selected frames through `ovt dump --frames` (§12.2.7), the stream's own output routing kept.
ExtractOutcome run_decode(const ExtractArgs& args, const Plan& plan, const Globals& g, const ExtractStreams& io,
                          const Opened& in, const Selection& sel) {
  std::set<std::int32_t> shown;
  const auto* frames = in.idx().frames();
  if (plan.by_frames && !plan.by_units && !plan.by_samples) {
    shown.insert(sel.targets.begin(), sel.targets.end());
  } else if (frames != nullptr) {
    for (const std::uint32_t u : sel.units) {
      if (const fb::FrameId* f = in.idx().units()->Get(u)->frame(); f != nullptr && f->decode_index() >= 0) {
        shown.insert(f->decode_index());
      }
    }
  }
  std::string selector;
  for (const std::int32_t t : shown) {
    if (frames == nullptr || static_cast<std::uint32_t>(t) >= frames->size()) {
      continue;
    }
    const std::int32_t d = frames->Get(static_cast<std::uint32_t>(t))->id()->display_index();
    if (d >= 0) {
      selector += (selector.empty() ? "" : ",") + std::to_string(d);
    }
  }
  ExtractOutcome o;
  if (selector.empty()) {
    o.usage = usage("CLI-0003", "bad selector: no shown frame is selected for --decode");
    return o;
  }
  DumpArgs d;
  d.file = args.file;
  d.track = args.track;
  d.frames = {selector};
  Globals dg = g;
  dg.output = plan.path;
  const DumpOutcome r = run_dump(d, dg, DumpStreams{io.out, io.err, true, io.stdout_tty, io.stderr_tty});
  o.code = r.code;
  o.diagnostics = r.diagnostics;
  o.diagnostics_written = r.diagnostics_written;
  o.usage = r.usage;
  o.write_failed = r.write_failed;
  o.failed_path = r.failed_path;
  return o;
}

// The stream: to the file, or to stdout with `-o -`. False (with `o` set) when the write failed.
bool write_stream(const std::string& path, std::span<const std::uint8_t> bytes, const ExtractStreams& io,
                  ExtractOutcome& o) {
  if (path == "-") {
    if (!put(io.out, bytes) || std::fflush(io.out) != 0) {
      fail_write(o, "stdout");
      return false;
    }
    return true;
  }
  const std::unique_ptr<std::FILE, StdioClose> file(std::fopen(path.c_str(), "wb"));
  if (!file || !put(file.get(), bytes) || std::fflush(file.get()) != 0) {
    fail_write(o, path);
    return false;
  }
  return true;
}

void fill_manifest(const Plan& plan, const fb::StreamIndex& idx, const Selection& sel, std::uint64_t bytes,
                   fb::ExtractManifestT& m) {
  m.path = plan.path;
  m.format = plan.to;
  m.units = sel.units;
  m.bytes = bytes;
  std::set<std::int32_t> covered;
  for (const std::uint32_t u : sel.units) {
    if (const fb::FrameId* f = idx.units()->Get(u)->frame(); f != nullptr && f->decode_index() >= 0) {
      covered.insert(f->decode_index());
    }
  }
  for (const std::int32_t t : covered) {
    if (idx.frames() != nullptr && static_cast<std::uint32_t>(t) < idx.frames()->size()) {
      m.frames.push_back(*idx.frames()->Get(static_cast<std::uint32_t>(t))->id());
    }
  }
  m.decode_chain_length = sel.decode_chain_length;
}

}  // namespace

void add_extract_command(Cli& cli, ExtractArgs& args) {
  args.app = cli.app().add_subcommand("extract", "Units, samples or frames of a track as a new elementary stream");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file")->required();
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  a.add_option("--units", args.units, "Copy exactly these units (Unit.index selector, §12.1.5 grammar), repeatable")
      ->allow_extra_args(false);
  a.add_option("--samples", args.samples, "Copy these container samples with all their units, repeatable")
      ->allow_extra_args(false);
  a.add_option("--frames", args.frames,
               "Copy these frames (display indices) plus what decodes them (--min-cvs, default), repeatable")
      ->allow_extra_args(false);
  a.add_flag("--raps", args.raps, "Every RAP picture with its parameter sets (= --frames rap --no-min-cvs --with-sei)");
  a.add_flag("--min-cvs,!--no-min-cvs", args.min_cvs,
             "With --frames: the parameter sets and the decode chain from the preceding RAP (default on)");
  cli.add_choice(a, "--to", args.to, "Output framing (default annexb for H.26x, obu for AV1; mp4 arrives in phase 4)",
                 {"annexb", "obu", "ivf", "mp4"});
  a.add_flag("--decode", args.decode, "Decode the selected frames and write Y4M instead (= dump --frames)");
  a.add_flag("--with-sei,!--no-sei", args.with_sei, "Keep SEI / metadata OBUs of the selected frames (default)");
  a.add_option("--temporal-id", args.temporal_id, "Keep only units with temporal_id <= n (sub-stream extraction)");
  // Separate storage: two CLI11 options bound to one vector overwrite each other's results.
  a.add_option("--unit", args.unit_alias, "Alias of --units")->group("Aliases")->allow_extra_args(false);
  a.add_option("--frame", args.frame_alias, "Alias of --frames")->group("Aliases")->allow_extra_args(false);
}

ExtractOutcome run_extract(const ExtractArgs& args, const Globals& g, const ExtractStreams& io) {
  ExtractOutcome o;
  const Clock::time_point t0 = Clock::now();
  Plan plan;
  if (auto bad = make_plan(args, g, io, plan)) {
    o.usage = std::move(bad);
    return o;
  }
  if (!plan.unsupported.empty()) {
    return not_available(plan.unsupported);
  }
  Opened in;
  Run r;
  if (const ovt_status st = open_input(args, in); st != OVT_OK) {
    o.code = st == OVT_E_CANCELLED ? ExitCode::Cancelled : from_status(st);
    o.diagnostics.push_back(input_failure(args.file, st));
    return o;
  }
  r.index_ms = ms_since(t0);
  if (cancel_requested()) {
    o.code = ExitCode::Cancelled;
    return o;
  }
  if (!plan.decode) {
    if (auto why = resolve_format(in, plan)) {
      return not_available(*why);
    }
  }
  Selection sel;
  ExitCode failed = ExitCode::Ok;
  if (auto bad = select_units(plan, in, sel, o.diagnostics, failed)) {
    o.usage = std::move(bad);
    return o;
  }
  if (failed != ExitCode::Ok) {
    o.code = failed;
    return o;
  }
  if (plan.decode) {
    return run_decode(args, plan, g, io, in, sel);
  }

  const Clock::time_point t1 = Clock::now();
  ovt_Buffer raw{nullptr, 0};
  const ovt_status st = ovt_stream_extract(in.stream.get(), sel.units.data(), sel.units.size(), plan.to.c_str(), &raw);
  const std::unique_ptr<ovt_Buffer, BufferFree> owner(&raw);
  if (st != OVT_OK) {
    o.code = from_status(st);
    o.diagnostics.push_back(
        make_diag("Error", "CLI-0009", fmt::format("input '{}': extract: {}", args.file, ovt_status_string(st))));
    return o;
  }
  const std::span<const std::uint8_t> bytes(raw.data, raw.size);
  r.extract_ms = ms_since(t1);

  if (!write_stream(plan.path, bytes, io, o)) {
    return o;
  }
  fill_manifest(plan, in.idx(), sel, bytes.size(), r.manifest);
  report(args, plan, g, io, in, r, t0, o);
  return o;
}

}  // namespace ovt::cli::cmd

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt probe` (chapter 12 §12.2.2, WI-1.503): the box tree with every decoded field (steps 1, 2, 4, 5 and 6: --expand,
// the expansion driver, the text tree, the flattened CSV and --offset), the derived views of step 3, --bytes,
// --list-diagnostics and --validate, in json, text, csv and fb.
//
// JSON `result` (#829): with no view flag, the ContainerTree (`format`, `root`, `diagnostics`), written box by box (no
// DOM); with a view flag, the image of the ContainerRoot that -f fb writes (`tree` always, with `format`; `tree.root`
// only with --boxes; `tree.tracks` with --tracks; the view vectors of the flags given). --bytes (`{offset, length,
// data}`) and --list-diagnostics (the DiagnosticRegistry table) are standalone results. --hdr conflicts are
// `hdr[].box_vs_bitstream_mismatch` with the CNT-50xx rows of `hdr[].diagnostics` (§8.4.6 rule 4); --bitrate adds the
// CLI-only key `bitrate`, --enc the CLI-only key `key_rotation` (the KID runs of `samples[]`, derived by
// ovt/cxx/model/key_rotation.hpp, not a table field; WI-4.212b, #1309); --brands, --validate and --demux-check
// findings go to the root `diagnostics`.
// §12.2.2 (#829): a view whose core function answers OVT_E_UNSUPPORTED (--enc until WI-1.221, ovt_container_validate
// for a format without chapter 08 rules) is left out with one CLI-0012 Info; --edits reads ovt_container_edit_list
// (WI-4.216b, #1304: per --track, csv columns of §12.2.2). --validate reports the list of ovt_container_validate
// (WI-1.224g) at the --validate-level it names (ovt_container_validate_ex, WI-1.224h).

#include "cmd/probe.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include "app.h"
#include "container/diagnostics.h"
#include "container/hex_dump.h"
#include "input_open.h"
#include "output/csv_writer.h"
#include "output/fb_json.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "output/tree_flatten.h"
#include "ovt/container.h"
#include "ovt/cxx/model/key_rotation.hpp"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/status.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

constexpr std::uint32_t kMaxBytes = 1U << 20U;      // --bytes LEN limit (ovt_container_bytes)
constexpr std::uint64_t kSampleRowsWarn = 100'000;  // --samples warning threshold

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct JobFree {
  void operator()(ovt_Job* j) const noexcept {
    set_cancel_hook(nullptr, nullptr);
    ovt_job_free(j);
  }
};

std::vector<std::uint8_t> take(ovt_Buffer& b) {
  std::vector<std::uint8_t> v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return v;
}

std::string_view sv(const flatbuffers::String* s) {
  return s == nullptr ? std::string_view() : s->string_view();
}

Diagnostic diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

template <typename T>
bool parse_uint(std::string_view s, T& out) {
  const auto [p, ec] = std::from_chars(s.data(), std::next(s.data(), static_cast<std::ptrdiff_t>(s.size())), out);
  return ec == std::errc() && p == std::next(s.data(), static_cast<std::ptrdiff_t>(s.size())) && !s.empty();
}

// §12.2.2: a view the core cannot produce is left out with one CLI-0012 Info naming it.
Diagnostic not_available(std::string_view view, std::string_view reason) {
  return diag("Info", "CLI-0012", fmt::format("{} is not available: {}", view, reason));
}

}  // namespace

// ---- the §12.1.5 selector (probe.h; also `ovt dump --frames`) ---------------------------------------------------

std::optional<std::vector<SelectorPart>> parse_selector(std::string_view s) {
  std::vector<SelectorPart> parts;
  for (std::size_t at = 0; at <= s.size();) {
    const std::size_t comma = std::min(s.find(',', at), s.size());
    std::string_view p = s.substr(at, comma - at);
    at = comma + 1;
    SelectorPart part;
    if (p == "all") {
      parts.push_back(part);
      continue;
    }
    if (p == "rap") {
      part.kind = SelectorPart::Kind::Rap;
      parts.push_back(part);
      continue;
    }
    if (p.starts_with("every:")) {
      part.kind = SelectorPart::Kind::Every;
      if (!parse_uint(p.substr(6), part.step) || part.step == 0) {
        return std::nullopt;
      }
      parts.push_back(part);
      continue;
    }
    part.kind = SelectorPart::Kind::Range;
    if (const std::size_t slash = p.find('/'); slash != std::string_view::npos) {
      if (!parse_uint(p.substr(slash + 1), part.step) || part.step == 0) {
        return std::nullopt;
      }
      p = p.substr(0, slash);
    }
    const std::size_t dash = p.find('-');
    if (!parse_uint(p.substr(0, dash), part.first)) {
      return std::nullopt;
    }
    if (dash == std::string_view::npos) {
      part.last = part.first;
    } else if (dash + 1 < p.size() && (!parse_uint(p.substr(dash + 1), part.last) || part.last < part.first)) {
      return std::nullopt;
    }
    parts.push_back(part);
  }
  return parts;
}

bool selected(const std::vector<SelectorPart>& parts, std::uint64_t i, bool sync) {
  return std::ranges::any_of(parts, [&](const SelectorPart& p) {
    switch (p.kind) {
      case SelectorPart::Kind::All:
        return true;
      case SelectorPart::Kind::Rap:
        return sync;
      case SelectorPart::Kind::Every:
        return i % p.step == 0;
      case SelectorPart::Kind::Range:
        return i >= p.first && i <= p.last && (i - p.first) % p.step == 0;
    }
    return false;
  });
}

namespace {

// "100ms", "1s", "2.5s" -> milliseconds (> 0), truncated. Parsed with integer from_chars only:
// floating-point std::from_chars is unavailable in Apple libc++ before macOS 26 (the presets target 13.0),
// and strtod depends on the C locale.
std::optional<std::uint64_t> parse_window(std::string_view s) {
  std::uint64_t scale = 1000;
  if (s.ends_with("ms")) {
    scale = 1;
    s.remove_suffix(2);
  } else if (s.ends_with('s')) {
    s.remove_suffix(1);
  }
  const std::size_t dot = s.find('.');
  const std::string_view whole_s = s.substr(0, dot);
  const std::string_view frac_s = dot == std::string_view::npos ? std::string_view() : s.substr(dot + 1);
  constexpr std::size_t kMaxFracDigits = 9;
  std::uint64_t whole = 0;
  std::uint64_t frac = 0;
  if ((!whole_s.empty() && !parse_uint(whole_s, whole)) || (dot != std::string_view::npos && frac_s.empty()) ||
      (whole_s.empty() && frac_s.empty()) || frac_s.size() > kMaxFracDigits ||
      (!frac_s.empty() && !parse_uint(frac_s, frac)) || whole >= UINT64_MAX / scale) {
    return std::nullopt;
  }
  std::uint64_t denom = 1;
  for (std::size_t i = 0; i < frac_s.size(); ++i) {
    denom *= 10;
  }
  const std::uint64_t ms = (whole * scale) + (frac * scale / denom);
  return ms == 0 ? std::nullopt : std::optional(ms);
}

std::optional<std::pair<std::uint64_t, std::uint32_t>> parse_bytes(std::string_view s) {
  const std::size_t colon = s.find(':');
  std::uint64_t off = 0;
  std::uint32_t len = 0;
  if (colon == std::string_view::npos || !parse_uint(s.substr(0, colon), off) ||
      !parse_uint(s.substr(colon + 1), len) || len > kMaxBytes) {
    return std::nullopt;
  }
  return std::pair{off, len};
}

std::string base64(std::span<const std::uint8_t> b) {
  static constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((b.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < b.size(); i += 3) {
    const std::uint32_t n = (std::uint32_t{b[i]} << 16U) | (i + 1 < b.size() ? std::uint32_t{b[i + 1]} << 8U : 0U) |
                            (i + 2 < b.size() ? std::uint32_t{b[i + 2]} : 0U);
    out += kAlphabet[(n >> 18U) & 63U];
    out += kAlphabet[(n >> 12U) & 63U];
    out += i + 1 < b.size() ? kAlphabet[(n >> 6U) & 63U] : '=';
    out += i + 2 < b.size() ? kAlphabet[n & 63U] : '=';
  }
  return out;
}

bool view_flag(const ProbeArgs& a) {
  return a.tracks || a.samples_opt->count() > 0 || a.fragments || a.hdr || a.edits || a.enc || a.brands ||
         !a.bitrate.empty() || a.validate || a.demux_check;
}

std::string_view first_view_flag(const ProbeArgs& a) {
  for (const auto& [on, name] :
       {std::pair{a.tracks, "--tracks"}, std::pair{a.samples_opt->count() > 0, "--samples"},
        std::pair{a.fragments, "--fragments"}, std::pair{a.hdr, "--hdr"}, std::pair{a.edits, "--edits"},
        std::pair{a.enc, "--enc"}, std::pair{a.brands, "--brands"}, std::pair{!a.bitrate.empty(), "--bitrate"},
        std::pair{a.validate, "--validate"}, std::pair{a.demux_check, "--demux-check"}}) {
    if (on) {
      return name;
    }
  }
  return {};
}

struct BitrateRow {
  std::uint64_t t_ms;
  std::uint64_t bps;
};

// ---- --expand selector (step 1) ------------------------------------------------------------------------------

// §12.2.2: a top-level box is depth 1; boxes at depth <= N show fields and children. A fourcc list
// expands the listed boxes and their ancestors.
struct Expand {
  enum class Kind : std::uint8_t { All, Depth, List } kind = Kind::All;
  int depth = 0;
  std::set<std::string, std::less<>> fourccs;
};

std::optional<Expand> parse_expand(std::string_view s) {
  Expand e;
  if (s == "all") {
    return e;
  }
  e.kind = Expand::Kind::Depth;
  if (s == "none") {
    return e;
  }
  if (unsigned n = 0; parse_uint(s, n)) {
    e.depth = static_cast<int>(std::min(n, 1000U));
    return e;
  }
  e.kind = Expand::Kind::List;
  for (std::size_t at = 0; at <= s.size();) {
    const std::size_t comma = std::min(s.find(',', at), s.size());
    std::string cc(s.substr(at, comma - at));
    if (cc.empty() || cc.size() > 4) {
      return std::nullopt;
    }
    cc.resize(4, ' ');  // "url" names `url `
    e.fourccs.insert(std::move(cc));
    at = comma + 1;
  }
  return e;
}

// ---- the probe state ---------------------------------------------------------------------------------------------

struct Probe {
  ovt_Container* c = nullptr;
  std::string format;
  std::uint64_t size = 0;
  const fb::ContainerTree* tree = nullptr;  // valid until the next expand
  BoxList boxes;                            // the printed top level (all, or the --offset box)
  Expand expand;
  std::optional<std::uint64_t> offset;            // --offset
  std::set<const fb::BoxNode*> expanded;          // --expand <fourcc list>: the boxes that show fields and children
  bool show_boxes = true;                         // tree.root: always without a view flag, else only with --boxes
  std::vector<std::vector<std::uint8_t>> tracks;  // TrackInfo buffers (every view flag reads them)
  int track = -1;                                 // the track of the per-track views
  std::vector<std::uint8_t> samples;
  std::vector<std::uint64_t> sample_index;  // the original index of each kept row of `samples`
  std::vector<std::uint8_t> fragments;
  std::vector<std::uint8_t> edits;
  std::vector<std::uint8_t> encryption;
  std::vector<std::uint8_t> hdr;
  std::vector<BitrateRow> bitrate;
  std::vector<std::pair<std::string, bool>> brands;  // brand, known
  std::vector<Diagnostic> findings;                  // --brands, --validate, --demux-check: the root `diagnostics`
  std::vector<Diagnostic> validated;                 // --validate: ovt_container_validate_ex's list at the level
  std::vector<std::uint8_t> bytes;
  std::uint64_t bytes_offset = 0;
};

const fb::TrackInfo& info(const std::vector<std::uint8_t>& buf) {
  return *flatbuffers::GetRoot<fb::TrackInfo>(buf.data());
}

bool is_unexpanded(const fb::BoxNode& b) {
  return b.diagnostics() != nullptr &&
         std::ranges::any_of(*b.diagnostics(), [](const fb::Diagnostic* d) { return sv(d->code()) == "CNT-0007"; });
}

template <typename F>
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxBoxDepth in the reader
void walk(const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* v, int depth, const F& f) {
  if (v == nullptr) {
    return;
  }
  for (const fb::BoxNode* b : *v) {
    f(*b, depth);
    walk(b->children(), depth + 1, f);
  }
}

void refresh(Probe& p) {
  const ovt_Buffer b = ovt_container_tree(p.c);
  p.tree = b.data == nullptr ? nullptr : flatbuffers::GetRoot<fb::ContainerTree>(b.data);
}

bool contains(const fb::ByteSpan& s, std::uint64_t off) {
  return s.offset() <= off && off - s.offset() < s.length();
}

// With --offset (#835): the selected box is depth 1. Returns the depth of a box relative to the selected one (0 for a
// box outside it); a strict ancestor of the selected offset is depth 0 but always expanded, so the box can be found.
struct OffsetScope {
  std::optional<std::uint64_t> offset;
  int base = 0;                        // file depth of the selected box, 0 while it is not in the tree yet
  const fb::ByteSpan* span = nullptr;  // its file span

  OffsetScope(const Probe& p, std::optional<std::uint64_t> off) : offset(off) {
    if (offset) {
      walk(p.tree->root(), 1, [&](const fb::BoxNode& b, int depth) {
        if (base == 0 && b.file_span() != nullptr && b.file_span()->offset() == *offset) {
          base = depth;
          span = b.file_span();
        }
      });
    }
  }
  [[nodiscard]] bool ancestor(const fb::BoxNode& b) const {
    return offset && contains(*b.file_span(), *offset) && b.file_span()->offset() != *offset;
  }
  [[nodiscard]] int depth(const fb::BoxNode& b, int file_depth) const {
    if (!offset) {
      return file_depth;
    }
    return span != nullptr && contains(*span, b.file_span()->offset()) ? file_depth - base + 1 : 0;
  }
};

// The offsets of the boxes still carrying CNT-0007 (mdat never) that the depth or fourcc-list selector reaches and
// that were not tried yet. A fourcc list that names a box type not in the tree reaches every lazy box, since the type
// may sit inside one. With --offset, the ancestors of the selected box and the boxes below it count.
std::vector<std::uint64_t> expansion_round(const Probe& p, std::set<std::uint64_t>& tried) {
  std::set<std::string_view> present;
  walk(p.tree->root(), 1, [&](const fb::BoxNode& b, int) { present.insert(sv(b.fourcc())); });
  const bool any_missing = std::ranges::any_of(p.expand.fourccs, [&](const auto& cc) { return !present.contains(cc); });
  const OffsetScope scope(p, p.offset);
  std::vector<std::uint64_t> todo;
  walk(p.tree->root(), 1, [&](const fb::BoxNode& b, int file_depth) {
    if (!is_unexpanded(b) || sv(b.fourcc()) == "mdat" || b.file_span() == nullptr) {
      return;
    }
    const int depth = scope.depth(b, file_depth);
    const bool wanted =
        scope.ancestor(b) || (depth > 0 && (p.expand.kind == Expand::Kind::Depth
                                                ? depth <= p.expand.depth
                                                : any_missing || p.expand.fourccs.contains(sv(b.fourcc()))));
    if (wanted && tried.insert(b.file_span()->offset()).second) {
      todo.push_back(b.file_span()->offset());
    }
  });
  return todo;
}

// Step 2: expansion driver. `all` is ovt_container_expand_all; a depth or a fourcc list expands, round by round, what
// expansion_round() reaches, re-reading the tree once per round (not once per box).
ovt_status drive_expansion(Probe& p, ovt_Job* job) {
  if (p.expand.kind == Expand::Kind::All) {
    const ovt_status st = ovt_container_expand_all(p.c, job);
    refresh(p);
    return st == OVT_E_UNSUPPORTED ? OVT_OK : st;  // formats without lazy boxes
  }
  std::set<std::uint64_t> tried;
  for (refresh(p); p.tree != nullptr; refresh(p)) {
    const std::vector<std::uint64_t> todo = expansion_round(p, tried);
    if (todo.empty()) {
      break;
    }
    for (const std::uint64_t off : todo) {
      if (ovt_job_is_cancelled(job) != 0) {
        return OVT_E_CANCELLED;
      }
      static_cast<void>(ovt_container_expand(p.c, off));  // a box that cannot expand keeps its CNT-0007
    }
  }
  return OVT_OK;
}

// The boxes a fourcc list expands: the listed types and their ancestors.
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxBoxDepth in the reader
bool mark_expanded(Probe& p, const fb::BoxNode& b) {
  bool any = p.expand.fourccs.contains(sv(b.fourcc()));
  if (b.children() != nullptr) {
    for (const fb::BoxNode* c : *b.children()) {
      any = mark_expanded(p, *c) || any;
    }
  }
  if (any) {
    p.expanded.insert(&b);
  }
  return any;
}

BoxFilter make_filter(const Probe& p) {
  switch (p.expand.kind) {
    case Expand::Kind::All:
      return {};
    case Expand::Kind::Depth:
      return [d = p.expand.depth](const fb::BoxNode&, int depth) { return BoxShow{depth <= d, depth <= d}; };
    case Expand::Kind::List:
      break;
  }
  return [&p](const fb::BoxNode& b, int) {
    const bool on = p.expanded.contains(&b);
    return BoxShow{on, on};
  };
}

const fb::BoxNode* find_offset(const Probe& p, std::uint64_t off) {
  const fb::BoxNode* found = nullptr;
  walk(p.tree->root(), 1, [&](const fb::BoxNode& b, int) {
    if (found == nullptr && b.file_span() != nullptr && b.file_span()->offset() == off) {
      found = &b;
    }
  });
  return found;
}

// ---- derived views (step 3) ----------------------------------------------------------------------------------

// The brands of one ftyp or styp, each with whether the brand registry knows it (the `.derived` fields).
void box_brands(const fb::BoxNode* b, std::vector<std::pair<std::string, bool>>& out) {
  std::string major_known;
  std::string compat_known;
  for (const fb::Field* f : *b->fields()) {
    if (sv(f->name()) == "major_brand.derived") {
      major_known = "y";
    } else if (sv(f->name()) == "compatible_brands.derived") {
      compat_known = std::string(sv(f->svalue()));
    }
  }
  // NOLINTNEXTLINE(misc-no-recursion): array children are one level deep
  const auto visit = [&](const fb::Field& f, const auto& self) -> void {
    const std::string_view name = sv(f.name());
    if (name == "major_brand") {
      out.emplace_back(std::string(sv(f.svalue())), !major_known.empty());
    } else if (name.starts_with("compatible_brands[")) {
      const std::string brand(sv(f.svalue()));
      out.emplace_back(brand, compat_known.find(brand + ": ") != std::string::npos);
    }
    if (f.children() != nullptr) {
      for (const fb::Field* c : *f.children()) {
        self(*c, self);
      }
    }
  };
  for (const fb::Field* f : *b->fields()) {
    visit(*f, visit);
  }
}

void read_brands(Probe& p) {
  for (const fb::BoxNode* b : p.boxes) {
    const std::string_view cc = sv(b->fourcc());
    if ((cc != "ftyp" && cc != "styp") || b->fields() == nullptr) {
      continue;
    }
    box_brands(b, p.brands);
    if (cc == "ftyp") {
      break;  // ContainerRoot.brands: ftyp only, styp brands excluded
    }
  }
}

// Diagnostics already on the box tree (CNT-0007 excepted), each naming its box.
void tree_findings(const Probe& p, const std::function<bool(std::string_view)>& keep, std::vector<Diagnostic>& out) {
  walk(p.tree->root(), 1, [&](const fb::BoxNode& b, int) {
    if (b.diagnostics() == nullptr) {
      return;
    }
    for (const fb::Diagnostic* d : *b.diagnostics()) {
      const std::string_view code = sv(d->code());
      if (code == "CNT-0007" || !keep(code)) {
        continue;
      }
      out.push_back(Diagnostic{fb::EnumNameSeverity(d->severity()), std::string(code),
                               fmt::format("{} ({} @{})", sv(d->message()), sv(b.fourcc()),
                                           b.file_span() != nullptr ? b.file_span()->offset() : 0),
                               std::nullopt, std::string(sv(d->spec_ref()))});
    }
  });
}

void compute_bitrate(Probe& p, std::uint64_t window_ms) {
  const auto* t = flatbuffers::GetRoot<fb::SampleTable>(p.samples.data());
  if (t->dts() == nullptr || t->size() == nullptr || t->timescale() == 0) {
    return;
  }
  std::map<std::uint64_t, std::uint64_t> bins;  // window start -> bytes
  for (flatbuffers::uoffset_t i = 0; i < std::min(t->dts()->size(), t->size()->size()); ++i) {
    const std::int64_t dts = std::max<std::int64_t>(t->dts()->Get(i), 0);
    const auto ms = static_cast<std::uint64_t>(static_cast<double>(dts) * 1000.0 / t->timescale());
    bins[ms / window_ms * window_ms] += t->size()->Get(i);
  }
  for (const auto& [start, bytes] : bins) {
    p.bitrate.push_back({start, bytes * 8U * 1000U / window_ms});
  }
}

// The entries of a verified DiagnosticList whose code `keep` accepts, in list order.
void list_findings(const std::vector<std::uint8_t>& list, const std::function<bool(std::string_view)>& keep,
                   std::vector<Diagnostic>& out) {
  const auto* root = flatbuffers::GetRoot<fb::DiagnosticList>(list.data());
  if (root->diagnostics() == nullptr) {
    return;
  }
  for (const fb::Diagnostic* d : *root->diagnostics()) {
    if (!keep(sv(d->code()))) {
      continue;
    }
    std::optional<std::pair<std::uint64_t, std::uint32_t>> span;
    if (d->span() != nullptr) {
      span = std::pair{d->span()->bit_offset(), d->span()->bit_length()};
    }
    out.push_back(Diagnostic{fb::EnumNameSeverity(d->severity()), std::string(sv(d->code())),
                             std::string(sv(d->message())), span, std::string(sv(d->spec_ref()))});
  }
}

// --validate (§12.2.2, WI-1.224g, WI-1.224h): the list of ovt_container_validate_ex at --validate-level, which runs the
// rules over the whole tree (it expands every box, so it runs before the expansion driver and the tree is read after
// it). A format without rules (OVT_E_UNSUPPORTED) or a failed call is one CLI-0012 and no findings; a cancel stops the
// run.
ovt_status validate(const ProbeArgs& a, Probe& p, ovt_Job* job, std::vector<Diagnostic>& diags) {
  const ovt_ValidationLevel level = a.validate_level == "quick"  ? OVT_VALIDATION_QUICK
                                    : a.validate_level == "deep" ? OVT_VALIDATION_DEEP
                                                                 : OVT_VALIDATION_STANDARD;
  ovt_Buffer b{nullptr, 0};
  const ovt_status st = ovt_container_validate_ex(p.c, level, job, &b);
  const std::vector<std::uint8_t> list = take(b);
  if (st == OVT_E_CANCELLED) {
    return st;
  }
  if (st != OVT_OK) {
    diags.push_back(
        not_available("the ovt_container_validate rules", fmt::format("it returned {}", ovt_status_string(st))));
    return OVT_OK;
  }
  flatbuffers::Verifier verifier(list.data(), list.size());
  if (!verifier.VerifyBuffer<fb::DiagnosticList>("OVTD")) {
    diags.push_back(not_available("the ovt_container_validate rules", "it returned a malformed DiagnosticList"));
    return OVT_OK;
  }
  list_findings(list, [](std::string_view) { return true; }, p.validated);
  return OVT_OK;
}

// --demux-check (§12.2.2, WI-1.232b): the CNT-0901..0904 findings of ovt_container_demux_check go to the root
// `diagnostics` like the --validate findings. A format without a libavformat demuxer (OVT_E_UNSUPPORTED) is one
// CLI-0012 naming the format; any other failure is one CLI-0012 naming the status. Neither changes the exit code.
// The raw case (acceptance test 3) reaches this code only once `--raw-format` is wired into `ovt probe`; until then
// the C API test covers it.
void demux_check(Probe& p, std::vector<Diagnostic>& diags) {
  ovt_Buffer b{nullptr, 0};
  const ovt_status st = ovt_container_demux_check(p.c, &b);
  const std::vector<std::uint8_t> list = take(b);
  if (st == OVT_E_UNSUPPORTED) {
    diags.push_back(
        not_available("--demux-check", fmt::format("the '{}' format has no libavformat demuxer", p.format)));
    return;
  }
  if (st != OVT_OK) {
    diags.push_back(
        not_available("--demux-check", fmt::format("ovt_container_demux_check returned {}", ovt_status_string(st))));
    return;
  }
  flatbuffers::Verifier verifier(list.data(), list.size());
  if (!verifier.VerifyBuffer<fb::DiagnosticList>("OVTD")) {
    diags.push_back(not_available("--demux-check", "ovt_container_demux_check returned a malformed DiagnosticList"));
    return;
  }
  list_findings(list, [](std::string_view) { return true; }, p.findings);
}

// Reads the tracks and the views asked for. An unavailable view adds a CLI-0012 and stays empty.
// The default track of the per-track views: the first video track, else track 0.
int first_video(const Probe& p) {
  const auto video =
      std::ranges::find_if(p.tracks, [](const auto& t) { return info(t).handler() == fb::HandlerType::Video; });
  return video == p.tracks.end() ? 0 : static_cast<int>(std::distance(p.tracks.begin(), video));
}

// The TrackInfo of every track, in order.
void read_tracks(Probe& p) {
  for (int i = 0; i < ovt_container_track_count(p.c); ++i) {
    ovt_Buffer b{nullptr, 0};
    if (p.format == "ebml") {  // Matroska: sample_count is 0 until the SampleTable is built (#1358)
      ovt_Buffer table{nullptr, 0};
      static_cast<void>(ovt_container_sample_table(p.c, i, 0, 0, &table));
      static_cast<void>(take(table));
    }
    if (ovt_container_track_info(p.c, i, &b) == OVT_OK) {
      p.tracks.push_back(take(b));
    }
  }
}

ovt_status read_views(const ProbeArgs& a, Probe& p, ovt_Job* job, std::vector<Diagnostic>& diags) {
  read_tracks(p);
  if (a.demux_check) {
    demux_check(p, diags);
  }
  const bool per_track = a.samples_opt->count() > 0 || a.fragments || a.edits || a.hdr || a.enc || !a.bitrate.empty();
  if (!per_track) {
    return OVT_OK;
  }
  if (p.tracks.empty()) {
    diags.push_back(not_available("the per-track views", "the file has no tracks"));
    return OVT_OK;
  }
  p.track = a.track.value_or(first_video(p));
  // One view: its buffer, or a CLI-0012 when the core function cannot produce it. Only a cancel stops the run.
  const auto fetch = [&](std::string_view view, std::string_view fn, ovt_status st, ovt_Buffer& b,
                         std::vector<std::uint8_t>& out) {
    out = take(b);
    if (st != OVT_OK && st != OVT_E_CANCELLED) {
      out.clear();
      diags.push_back(not_available(view, fmt::format("{} returned {}", fn, ovt_status_string(st))));
    }
    return st == OVT_E_CANCELLED ? st : OVT_OK;
  };
  ovt_Buffer b{nullptr, 0};
  ovt_status st = OVT_OK;
  if (a.samples_opt->count() > 0 || !a.bitrate.empty()) {
    st = fetch("sample_tables", "ovt_container_sample_table", ovt_container_sample_table(p.c, p.track, 0, 0, &b), b,
               p.samples);
  }
  if (st == OVT_OK && a.fragments) {
    st = fetch("fragment_timelines", "ovt_container_fragments", ovt_container_fragments(p.c, p.track, job, &b), b,
               p.fragments);
  }
  if (st == OVT_OK && a.edits) {
    st = fetch("edit_lists", "ovt_container_edit_list", ovt_container_edit_list(p.c, p.track, job, &b), b, p.edits);
  }
  if (st == OVT_OK && a.enc) {
    st = fetch("encryption", "ovt_container_encryption", ovt_container_encryption(p.c, p.track, 0, 0, &b), b,
               p.encryption);
  }
  if (st == OVT_OK && a.hdr) {
    st = fetch("hdr", "ovt_container_hdr_metadata", ovt_container_hdr_metadata(p.c, p.track, job, &b, nullptr), b,
               p.hdr);
  }
  if (st == OVT_OK && !a.bitrate.empty() && !p.samples.empty()) {
    compute_bitrate(p, parse_window(a.bitrate).value_or(1000));
  }
  return st;
}

// --samples: the selected rows of the table (all of them for `all`), repacked.
void select_samples(const ProbeArgs& a, Probe& p, std::FILE* err, bool quiet) {
  if (p.samples.empty() || a.samples_opt->count() == 0) {
    p.samples.clear();
    return;
  }
  const auto parts = parse_selector(a.samples.empty() ? "all" : a.samples).value_or(std::vector<SelectorPart>{});
  fb::SampleTableT t;
  flatbuffers::GetRoot<fb::SampleTable>(p.samples.data())->UnPackTo(&t);
  std::vector<std::uint64_t>& keep = p.sample_index;
  for (std::size_t i = 0; i < t.count && i < t.offset.size(); ++i) {
    if (selected(parts, i, i < t.is_sync.size() && t.is_sync[i])) {
      keep.push_back(i);
    }
  }
  if (keep.size() > kSampleRowsWarn && !quiet) {
    fmt::print(err, "warning: --samples selects {} rows (more than {})\n", keep.size(), kSampleRowsWarn);
  }
  if (keep.size() != t.count) {
    const auto pick = [&](auto& v) {
      if (v.size() != t.count) {
        return;  // optional per-sample vectors left empty stay empty
      }
      std::remove_reference_t<decltype(v)> out;
      out.reserve(keep.size());
      for (const std::uint64_t i : keep) {
        out.push_back(v[i]);
      }
      v = std::move(out);
    };
    pick(t.dts), pick(t.cts_offset), pick(t.duration), pick(t.offset), pick(t.size), pick(t.is_sync);
    pick(t.is_partial_sync), pick(t.sample_description_index), pick(t.chunk_index), pick(t.fragment_index);
    pick(t.sdtp), pick(t.degradation_priority);
    for (auto& g : t.groups) {
      pick(g->description_index);
    }
    t.count = keep.size();
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::SampleTable::Pack(fbb, &t));
  p.samples.assign(fbb.GetBufferPointer(), std::next(fbb.GetBufferPointer(), fbb.GetSize()));
}

// ---- json ----------------------------------------------------------------------------------------------------

void write_json_registry(JsonWriter& w) {
  w.begin_object();
  w.key("family");
  w.string("CNT");
  w.key("entries");
  w.begin_array();
  for (const container::DiagInfo& d : container::all_diagnostics()) {
    w.begin_object();  // the Diagnostic table's key order; `span` is unset
    w.key("severity");
    w.string(fb::EnumNameSeverity(static_cast<fb::Severity>(d.severity)));
    w.key("code");
    w.string(d.code);
    w.key("message");
    w.string(d.message);
    w.key("spec_ref");
    w.string(d.spec_ref);
    w.end_object();
  }
  w.end_array();
  w.end_object();
}

void write_json_bytes(JsonWriter& w, const Probe& p) {
  w.begin_object();
  w.key("offset");
  w.unsigned_integer(p.bytes_offset);
  w.key("length");
  w.unsigned_integer(p.bytes.size());
  w.key("data");
  w.string(base64(p.bytes));
  w.end_object();
}

void write_json_tree(JsonWriter& w, const Probe& p) {
  const ContainerJson printer(make_filter(p));
  w.begin_object();
  w.key("format");
  w.string(p.format);
  w.key("root");
  w.begin_array();
  for (const fb::BoxNode* b : p.boxes) {
    printer.write(w, b, "ovt.fb.BoxNode", 1);
  }
  w.end_array();
  if (p.tree != nullptr && p.tree->diagnostics() != nullptr && !p.tree->diagnostics()->empty()) {
    w.key("diagnostics");
    w.begin_array();
    for (const fb::Diagnostic* d : *p.tree->diagnostics()) {
      printer.write(w, d, "ovt.fb.Diagnostic");
    }
    w.end_array();
  }
  w.end_object();
}

// ---- csv and text (step 5) -----------------------------------------------------------------------------------

struct Rows {
  std::vector<std::string> header;
  std::vector<std::vector<std::string>> rows;
};

// The §12.2.2 columns: chroma_format and the bit depths are not in TrackInfo and stay empty;
// crop_w/crop_h come from the clap rational, else the coded size; fps is empty when the duration is 0 or unknown
// (all-ones, §6.4) and bitrate_bps when it is 0.
Rows track_rows(const Probe& p) {
  Rows r{{"index", "handler", "codec", "codec_string", "coded_w", "coded_h", "crop_w", "crop_h", "chroma_format",
          "bit_depth_luma", "bit_depth_chroma", "fps", "sample_count", "bitrate_bps", "language", "encrypted"},
         {}};
  for (const auto& buf : p.tracks) {
    const fb::TrackInfo& t = info(buf);
    const auto* clap = t.clean_aperture();
    const bool has_clap = clap != nullptr && clap->size() >= 4 && clap->Get(1) != 0 && clap->Get(3) != 0;
    const std::string crop_w = has_clap ? CsvWriter::number(static_cast<double>(clap->Get(0)) / clap->Get(1))
                                        : std::to_string(t.coded_width());
    const std::string crop_h = has_clap ? CsvWriter::number(static_cast<double>(clap->Get(2)) / clap->Get(3))
                                        : std::to_string(t.coded_height());
    const bool unknown = t.duration() == 0 || t.duration() == 0xFFFFFFFFU || t.duration() == UINT64_MAX;  // all-ones
    const std::string fps = unknown || t.timescale() == 0
                                ? ""
                                : CsvWriter::number(static_cast<double>(t.sample_count()) * t.timescale() /
                                                    static_cast<double>(t.duration()));
    r.rows.push_back({std::to_string(t.index()), std::string(sv(t.handler_fourcc())), fb::EnumNameCodec(t.codec()),
                      std::string(sv(t.codec_string())), std::to_string(t.coded_width()),
                      std::to_string(t.coded_height()), crop_w, crop_h, "", "", "", fps,
                      std::to_string(t.sample_count()),
                      t.bitrate_avg_bps() == 0 ? "" : std::to_string(t.bitrate_avg_bps()),
                      std::string(sv(t.language())), std::string(CsvWriter::boolean(t.is_encrypted()))});
  }
  return r;
}

// One row per moof (AT1). earliest_dts is the first traf's tfdt, else its computed_dts_start.
Rows fragment_rows(const Probe& p) {
  Rows r{{"sequence_number", "moof_offset", "moof_size", "base_data_offset", "earliest_dts", "duration", "sample_count",
          "data_offset", "data_size"},
         {}};
  const auto* tl = p.fragments.empty() ? nullptr : flatbuffers::GetRoot<fb::FragmentTimeline>(p.fragments.data());
  if (tl == nullptr || tl->fragments() == nullptr) {
    return r;
  }
  for (const fb::FragmentInfo* f : *tl->fragments()) {
    std::uint64_t duration = 0;
    std::uint64_t count = 0;
    const fb::TrafInfo* first = f->trafs() == nullptr || f->trafs()->empty() ? nullptr : f->trafs()->Get(0);
    for (flatbuffers::uoffset_t i = 0; f->trafs() != nullptr && i < f->trafs()->size(); ++i) {
      const auto* truns = f->trafs()->Get(i)->truns();
      for (flatbuffers::uoffset_t j = 0; truns != nullptr && j < truns->size(); ++j) {
        duration += truns->Get(j)->duration_sum();
        count += truns->Get(j)->sample_count();
      }
    }
    r.rows.push_back(
        {std::to_string(f->sequence_number()), std::to_string(f->moof_offset()), std::to_string(f->moof_size()),
         first == nullptr ? "" : std::to_string(first->base_data_offset()),
         first == nullptr ? "" : std::to_string(first->has_tfdt() ? first->tfdt() : first->computed_dts_start()),
         std::to_string(duration), std::to_string(count), std::to_string(f->mdat_offset()),
         std::to_string(f->mdat_size())});
  }
  return r;
}

// --edits -f csv (§12.2.2, #1304): one row per EditSegment; media_rate in the §12.1.4 number format.
Rows edit_rows(const Probe& p) {
  Rows r{{"index", "kind", "segment_duration", "media_time", "media_rate", "presentation_start", "presentation_end",
          "first_sample", "last_sample"},
         {}};
  const auto* list = p.edits.empty() ? nullptr : flatbuffers::GetRoot<fb::EditList>(p.edits.data());
  if (list == nullptr || list->segments() == nullptr) {
    return r;
  }
  for (flatbuffers::uoffset_t i = 0; i < list->segments()->size(); ++i) {
    const fb::EditSegment* seg = list->segments()->Get(i);
    r.rows.push_back({std::to_string(i), std::string(sv(seg->kind())), std::to_string(seg->segment_duration()),
                      std::to_string(seg->media_time()), CsvWriter::number(seg->media_rate()),
                      std::to_string(seg->presentation_start()), std::to_string(seg->presentation_end()),
                      std::to_string(seg->first_sample()), std::to_string(seg->last_sample())});
  }
  return r;
}

Rows sample_rows(const Probe& p) {
  Rows r{{"index", "offset", "size", "dts", "pts", "duration", "sync", "chunk", "sample_group_flags"}, {}};
  if (p.samples.empty()) {
    return r;
  }
  fb::SampleTableT t;
  flatbuffers::GetRoot<fb::SampleTable>(p.samples.data())->UnPackTo(&t);
  // `index` is the sample's index in the whole table; sample_group_flags is the sdtp byte (empty when absent).
  for (std::size_t i = 0; i < t.offset.size(); ++i) {
    const auto at = [&](const auto& v) { return i < v.size() ? std::to_string(v[i]) : std::string(); };
    const std::int64_t dts = i < t.dts.size() ? t.dts[i] : 0;
    const std::int64_t cts = i < t.cts_offset.size() ? t.cts_offset[i] : 0;
    r.rows.push_back({std::to_string(i < p.sample_index.size() ? p.sample_index[i] : i), at(t.offset), at(t.size),
                      std::to_string(dts), std::to_string(dts + cts), at(t.duration),
                      i < t.is_sync.size() ? std::string(CsvWriter::boolean(t.is_sync[i])) : "", at(t.chunk_index),
                      at(t.sdtp)});
  }
  return r;
}

std::string hex_bytes(const flatbuffers::Vector<std::uint8_t>* v) {
  std::string s;
  for (std::size_t i = 0; v != nullptr && i < v->size(); ++i) {
    s += fmt::format("{:02x}", v->Get(static_cast<flatbuffers::uoffset_t>(i)));
  }
  return s;
}

// `--enc -f csv` (#1304, WI-4.216a): one row per EncryptionInfo.samples entry, the SampleEncryption fields in schema
// order with `subsamples` summarised as its length and the sums of its clear and protected bytes; kid and iv are
// lower-case hex without separators (empty when absent). A track without a per-sample map gives the header only.
Rows encryption_rows(const Probe& p) {
  Rows r{{"sample_index", "is_protected", "kid", "iv", "scheme", "crypt_byte_block", "skip_byte_block",
          "subsample_count", "clear_bytes", "protected_bytes", "senc_entry_offset"},
         {}};
  const auto* e = p.encryption.empty() ? nullptr : flatbuffers::GetRoot<fb::EncryptionInfo>(p.encryption.data());
  if (e == nullptr || e->samples() == nullptr) {
    return r;
  }
  for (const fb::SampleEncryption* s : *e->samples()) {
    std::uint64_t clear = 0;
    std::uint64_t prot = 0;
    const std::size_t n = s->subsamples() == nullptr ? 0 : s->subsamples()->size();
    for (flatbuffers::uoffset_t i = 0; i < n; ++i) {
      clear += s->subsamples()->Get(i)->clear_bytes();
      prot += s->subsamples()->Get(i)->protected_bytes();
    }
    r.rows.push_back({std::to_string(s->sample_index()), std::string(CsvWriter::boolean(s->is_protected())),
                      hex_bytes(s->kid()), hex_bytes(s->iv()), std::string(sv(s->scheme())),
                      std::to_string(s->crypt_byte_block()), std::to_string(s->skip_byte_block()), std::to_string(n),
                      std::to_string(clear), std::to_string(prot), std::to_string(s->senc_entry_offset())});
  }
  return r;
}

Rows brand_rows(const Probe& p) {
  Rows r{{"position", "brand", "known"}, {}};
  for (std::size_t i = 0; i < p.brands.size(); ++i) {
    r.rows.push_back({std::to_string(i), p.brands[i].first, std::string(CsvWriter::boolean(p.brands[i].second))});
  }
  return r;
}

Rows bitrate_rows(const Probe& p) {
  Rows r{{"t_ms", "bps"}, {}};
  for (const BitrateRow& b : p.bitrate) {
    r.rows.push_back({std::to_string(b.t_ms), std::to_string(b.bps)});
  }
  return r;
}

Rows registry_rows() {
  Rows r{{"code", "severity", "message", "spec_ref"}, {}};
  for (const container::DiagInfo& d : container::all_diagnostics()) {
    r.rows.push_back({std::string(d.code), fb::EnumNameSeverity(static_cast<fb::Severity>(d.severity)),
                      std::string(d.message), std::string(d.spec_ref)});
  }
  return r;
}

// The one table a `-f csv` run prints (check_probe_args allows at most one), else nullopt for the flattened tree.
std::optional<Rows> csv_table(const ProbeArgs& a, const Probe& p) {
  if (a.list_diagnostics) {
    return registry_rows();
  }
  if (a.tracks) {
    return track_rows(p);
  }
  if (a.samples_opt->count() > 0) {
    return sample_rows(p);
  }
  if (a.fragments) {
    return fragment_rows(p);
  }
  if (a.edits) {
    return edit_rows(p);
  }
  if (a.enc) {
    return encryption_rows(p);
  }
  if (a.brands) {
    return brand_rows(p);
  }
  if (!a.bitrate.empty()) {
    return bitrate_rows(p);
  }
  return std::nullopt;
}

bool write_csv(std::FILE* out, const ProbeArgs& a, const Probe& p) {
  CsvWriter csv(out);
  if (const auto t = csv_table(a, p)) {
    csv.row(t->header);
    for (const auto& row : t->rows) {
      csv.row(row);
    }
  } else {
    flatten_box_tree(csv, p.boxes, make_filter(p));
  }
  return csv.finish();
}

std::string table_text(const Rows& r, bool color) {
  Table t;
  for (const std::string& h : r.header) {
    t.add_column(h);
  }
  for (const auto& row : r.rows) {
    t.add_row(row);
  }
  return t.render(color);
}

// --hdr: the kind, the mismatch flag, each present signal and the HdrMetadata findings (the CNT-50xx conflicts).
std::string hdr_text(const Probe& p, const std::string& track) {
  if (p.hdr.empty()) {
    return {};
  }
  const auto* m = flatbuffers::GetRoot<fb::HdrMetadata>(p.hdr.data());
  std::string s = fmt::format("\nhdr {}\n  kind = {}\n  box_vs_bitstream_mismatch = {}\n", track,
                              fb::EnumNameHdrKind(m->kind()), m->box_vs_bitstream_mismatch() ? "true" : "false");
  for (flatbuffers::uoffset_t i = 0; m->signals() != nullptr && i < m->signals()->size(); ++i) {
    if (const fb::HdrSignal* sig = m->signals()->Get(i); sig->present()) {
      s += fmt::format("  {}: {}\n", sv(sig->source()), sv(sig->summary()));
    }
  }
  for (flatbuffers::uoffset_t i = 0; m->diagnostics() != nullptr && i < m->diagnostics()->size(); ++i) {
    const fb::Diagnostic* d = m->diagnostics()->Get(i);
    s += fmt::format("  ! {} {}: {}\n", fb::EnumNameSeverity(d->severity()), sv(d->code()), sv(d->message()));
  }
  return s;
}

std::string hex_bytes(std::span<const std::uint8_t> v) {
  std::string s;
  for (const std::uint8_t b : v) {
    s += fmt::format("{:02x}", b);
  }
  return s;
}

// The key-rotation lines of `--enc` text (§12.2.2, WI-4.212b): one per run, or the `none` line when the track does not
// rotate (§8.4.4 rule 7).
std::string key_rotation_text(const fb::EncryptionInfo& e) {
  const std::vector<model::KeyRun> runs = model::key_rotation(e);
  if (!model::rotates_keys(e, runs)) {
    // §12.2.2 `--enc` / §8.4.4 rule 7 (#1453, rc126): a track without a per-sample map says so instead of claiming a
    // single KID.
    return runs.empty() ? "  key_rotation: none (no samples)\n" : "  key_rotation: none (single KID = default_KID)\n";
  }
  std::string s;
  for (const model::KeyRun& r : runs) {
    // §12.2.2 `--enc` / §8.4.4 rule 7 (#1453, rc126): a run of unprotected samples prints `kid=clear` (the JSON key
    // carries "").
    s += fmt::format("  key_rotation: kid={} samples {}..{} ({})\n", r.kid.empty() ? "clear" : hex_bytes(r.kid),
                     r.first_sample, r.last_sample, r.last_sample - r.first_sample + 1U);
  }
  return s;
}

std::string encryption_text(const Probe& p, const std::string& track) {
  if (p.encryption.empty()) {
    return {};
  }
  const auto* e = flatbuffers::GetRoot<fb::EncryptionInfo>(p.encryption.data());
  return fmt::format("\nencryption {}\n  scheme = {}\n{}", track, sv(e->scheme_type()), key_rotation_text(*e));
}

bool write_text(std::FILE* out, const ProbeArgs& a, const Probe& p, bool color) {
  std::string s;
  if (a.list_diagnostics) {
    s = table_text(registry_rows(), color);
  } else if (!a.bytes.empty()) {
    s = container::format_hex_dump(p.bytes_offset, p.bytes);
  } else {
    if (p.show_boxes) {
      s = render_box_tree(p.boxes, make_filter(p));
    }
    const auto section = [&](std::string_view title, const Rows& r) {
      s += fmt::format("{}{}\n{}", s.empty() ? "" : "\n", title, table_text(r, color));
    };
    const std::string track = fmt::format("(track {})", p.track);
    if (a.tracks) {
      section("tracks", track_rows(p));
    }
    if (!p.samples.empty()) {
      section("samples " + track, sample_rows(p));
    }
    if (a.fragments) {
      section("fragments " + track, fragment_rows(p));
    }
    if (a.edits) {
      section("edits " + track, edit_rows(p));
    }
    if (a.brands) {
      section("brands", brand_rows(p));
    }
    if (!a.bitrate.empty()) {
      section("bitrate " + track, bitrate_rows(p));
    }
    s += hdr_text(p, track) + encryption_text(p, track);
    for (const Diagnostic& d : p.findings) {
      s += fmt::format("! {} {}: {}\n", d.severity, d.code, d.message);
    }
  }
  return std::fwrite(s.data(), 1, s.size(), out) == s.size();
}

// ---- fb ------------------------------------------------------------------------------------------------------

// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxBoxDepth in the reader
void prune(fb::BoxNodeT& b, const fb::BoxNode& src, int depth, const BoxFilter& filter) {
  const BoxShow show = filter ? filter(src, depth) : BoxShow{};
  if (!show.fields) {
    b.fields.clear();
  }
  if (!show.children) {
    b.children.clear();
    return;
  }
  for (flatbuffers::uoffset_t i = 0; i < b.children.size() && src.children() != nullptr; ++i) {
    prune(*b.children[i], *src.children()->Get(i), depth + 1, filter);
  }
}

std::unique_ptr<fb::DiagnosticT> to_fb(const Diagnostic& d) {
  auto t = std::make_unique<fb::DiagnosticT>();
  for (const fb::Severity sev : {fb::Severity::Info, fb::Severity::Warning, fb::Severity::Error, fb::Severity::Fatal}) {
    t->severity = d.severity == fb::EnumNameSeverity(sev) ? sev : t->severity;
  }
  t->code = d.code;
  t->message = d.message;
  t->spec_ref = d.spec_ref;
  return t;
}

flatbuffers::DetachedBuffer build_root(const ProbeArgs& a, const Probe& p, const std::string& path, bool prefixed) {
  fb::ContainerRootT root;
  root.schema_version = 1;
  root.tree = std::make_unique<fb::ContainerTreeT>();
  root.tree->format = p.format;
  const BoxFilter filter = make_filter(p);
  if (p.show_boxes) {
    for (const fb::BoxNode* b : p.boxes) {
      root.tree->root.emplace_back(b->UnPack());
      prune(*root.tree->root.back(), *b, 1, filter);
    }
  }
  if (p.tree != nullptr && p.tree->diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *p.tree->diagnostics()) {
      root.tree->diagnostics.emplace_back(d->UnPack());
    }
  }
  for (const auto& t : p.tracks) {
    root.is_fragmented = root.is_fragmented || info(t).is_fragmented();
    root.is_encrypted = root.is_encrypted || info(t).is_encrypted();
    if (a.tracks) {
      root.tree->tracks.emplace_back(info(t).UnPack());
    }
  }
  for (const auto& [brand, known] : p.brands) {
    root.brands.push_back(brand);
  }
  if (!p.samples.empty()) {
    root.sample_tables.emplace_back(flatbuffers::GetRoot<fb::SampleTable>(p.samples.data())->UnPack());
  }
  if (!p.fragments.empty()) {
    root.fragment_timelines.emplace_back(flatbuffers::GetRoot<fb::FragmentTimeline>(p.fragments.data())->UnPack());
  }
  if (!p.edits.empty()) {
    root.edit_lists.emplace_back(flatbuffers::GetRoot<fb::EditList>(p.edits.data())->UnPack());
  }
  if (!p.encryption.empty()) {
    root.encryption.emplace_back(flatbuffers::GetRoot<fb::EncryptionInfo>(p.encryption.data())->UnPack());
  }
  if (!p.hdr.empty()) {
    root.hdr.emplace_back(flatbuffers::GetRoot<fb::HdrMetadata>(p.hdr.data())->UnPack());
  }
  for (const Diagnostic& d : p.findings) {
    root.diagnostics.push_back(to_fb(d));
  }
  root.file_size = p.size;
  const std::size_t slash = path.find_last_of("/\\");
  root.file_name = slash == std::string::npos ? path : path.substr(slash + 1);
  flatbuffers::FlatBufferBuilder fbb;
  if (prefixed) {
    fbb.FinishSizePrefixed(fb::ContainerRoot::Pack(fbb, &root), "OVTC");
  } else {
    fbb.Finish(fb::ContainerRoot::Pack(fbb, &root), "OVTC");
  }
  return fbb.Release();
}

// `key_rotation` (§12.2.2, WI-4.212b): one entry per KID run of `samples[]`, `kid` hex ("" for unprotected runs).
void write_json_key_rotation(JsonWriter& w, const fb::EncryptionInfo& e) {
  w.key("key_rotation");
  w.begin_array();
  for (const model::KeyRun& r : model::key_rotation(e)) {
    w.begin_object();
    w.key("track_id");
    w.unsigned_integer(e.track_id());
    w.key("kid");
    w.string(hex_bytes(r.kid));
    w.key("first_sample");
    w.unsigned_integer(r.first_sample);
    w.key("last_sample");
    w.unsigned_integer(r.last_sample);
    w.key("sample_count");
    w.unsigned_integer(r.last_sample - r.first_sample + 1U);
    w.end_object();
  }
  w.end_array();
}

void write_json_result(JsonWriter& w, const ProbeArgs& a, const Probe& p, const std::string& path) {
  if (a.list_diagnostics) {
    write_json_registry(w);
  } else if (!a.bytes.empty()) {
    write_json_bytes(w, p);
  } else if (!view_flag(a)) {
    write_json_tree(w, p);
  } else {
    // The ContainerRoot image (#829): the same table -f fb writes, already pruned by the --expand filter, plus the
    // CLI-only `bitrate` and `key_rotation` (WI-4.212b, #1309).
    const flatbuffers::DetachedBuffer root = build_root(a, p, path, false);
    ContainerJson().write_root(w, root.data(), "ovt.fb.ContainerRoot", [&](JsonWriter& jw) {
      if (!a.bitrate.empty()) {
        jw.key("bitrate");
        jw.begin_array();
        for (const BitrateRow& r : p.bitrate) {
          jw.begin_object();
          jw.key("t_ms");
          jw.unsigned_integer(r.t_ms);
          jw.key("bps");
          jw.unsigned_integer(r.bps);
          jw.end_object();
        }
        jw.end_array();
      }
      if (a.enc && !p.encryption.empty()) {
        write_json_key_rotation(jw, *flatbuffers::GetRoot<fb::EncryptionInfo>(p.encryption.data()));
      }
    });
  }
}

bool emit(const ProbeArgs& a, const Globals& g, std::FILE* out, const Envelope& env, const Probe& p) {
  const std::string path = env.input ? env.input->path : std::string();
  if (g.format == Format::Json) {
    return write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) { write_json_result(w, a, p, path); });
  }
  if (g.format == Format::Fb) {
    FbStreamWriter w(out);
    const flatbuffers::DetachedBuffer rec = build_envelope_record(env, 1U);
    const flatbuffers::DetachedBuffer root = build_root(a, p, path, true);
    const bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size())) &&
                    w.write_record(std::span<const std::uint8_t>(root.data(), root.size()));
    return w.finish() && ok;
  }
  if (g.format == Format::Csv) {
    return write_csv(out, a, p);
  }
  return write_text(out, a, p, g.color == ColorMode::Always);
}

// The printed top level (all boxes, or the --offset box) and the fourcc-list marks; a usage issue (exit 2) for an
// --offset with no box or a --track past the last track.
std::optional<UsageIssue> select_boxes(const ProbeArgs& a, Probe& p) {
  if (p.tree->root() != nullptr) {
    p.boxes.assign(p.tree->root()->begin(), p.tree->root()->end());
  }
  if (a.offset) {
    const fb::BoxNode* b = find_offset(p, *a.offset);
    if (b == nullptr) {
      return UsageIssue{"CLI-0003", fmt::format("bad selector '{}': no box starts at this offset", *a.offset),
                        "ovt probe"};
    }
    p.boxes = {b};
  }
  if (p.expand.kind == Expand::Kind::List) {
    for (const fb::BoxNode* b : p.boxes) {
      mark_expanded(p, *b);
    }
  }
  if (const int n = ovt_container_track_count(p.c); a.track && *a.track >= n) {
    return UsageIssue{"CLI-0003", fmt::format("bad selector '{}': no such track ({} in the file)", *a.track, n),
                      "ovt probe"};
  }
  return std::nullopt;
}

// --brands and --validate: the findings of the root `diagnostics` (--validate's from validate(), already run); exit 5
// when --validate finds an Error.
void find(const ProbeArgs& a, Probe& p, ProbeOutcome& o) {
  if (a.brands) {
    read_brands(p);
    tree_findings(
        p, [](std::string_view c) { return c.starts_with("CNT-7") || c == "CNT-8010" || c == "CNT-4036"; }, p.findings);
  }
  if (!a.validate) {
    return;
  }
  p.findings.insert(p.findings.end(), p.validated.begin(), p.validated.end());
  if (std::ranges::any_of(p.findings,
                          [](const Diagnostic& d) { return d.severity == "Error" || d.severity == "Fatal"; })) {
    o.code = ExitCode::Corrupt;
  }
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
  diags.push_back(diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason)));
  return from_status(st);
}

}  // namespace

void add_probe_command(Cli& cli, ProbeArgs& args) {
  CLI::App* app = cli.app().add_subcommand("probe", "Container inspection: box tree, fields and derived views");
  args.app = app;
  app->add_option("file", args.file, "Input file (not needed with --list-diagnostics)");
  app->add_option("--expand", args.expand, "Boxes to expand: all, none, a depth N, or a fourcc list (moov,trak,stsd)");
  app->add_flag("--boxes", args.boxes, "Include the box tree (the default unless a view is asked for)");
  app->add_flag("--tracks", args.tracks, "Include tracks[] (TrackInfo)");
  args.samples_opt =
      app->add_option("--samples", args.samples, "Include the sample table of --track; optional selector (default all)")
          ->expected(0, 1);
  app->add_flag("--fragments", args.fragments, "Include the FragmentTimeline of --track (one row per moof)");
  app->add_flag("--hdr", args.hdr, "Include HdrMetadata (container vs bitstream mismatches as CNT-50xx findings)");
  app->add_flag("--edits", args.edits, "Include the EditList of --track (one row per edit segment)");
  app->add_flag("--enc", args.enc, "Include EncryptionInfo (never decrypts)");
  app->add_flag("--brands", args.brands, "Include the ftyp brands and the brand-rule findings");
  app->add_option("--offset", args.offset, "Print only the box at this file offset and its subtree");
  app->add_option("--bitrate", args.bitrate, "Add bitrate[] over windows of this duration (100ms, 1s)");
  app->add_option("--bytes", args.bytes, "Hex dump of LEN bytes at OFFSET (OFFSET:LEN, LEN <= 1 MiB)");
  app->add_flag("--demux-check", args.demux_check, "Compare the sample table with the libavformat demuxer");
  app->add_flag("--list-diagnostics", args.list_diagnostics, "Print the container diagnostic registry and exit");
  app->add_flag("--validate", args.validate, "Run the chapter 08 validation rules (exit 5 on Error)");
  cli.add_choice(*app, "--validate-level", args.validate_level, "Depth of --validate (default standard)",
                 {"quick", "standard", "deep"});
  app->add_option("-t,--track", args.track, "Track index for the per-track views (default: the first video track)");
  app->add_flag("--tree", args.tree, "Alias of --boxes --expand all")->group("Aliases");
}

namespace {

// -f csv prints one table: at most one table view, and no view without a table.
std::optional<UsageIssue> check_csv(const ProbeArgs& a) {
  std::vector<std::string_view> tables;
  for (const auto& [on, name] :
       {std::pair{a.tracks, "--tracks"}, std::pair{a.samples_opt->count() > 0, "--samples"},
        std::pair{a.fragments, "--fragments"}, std::pair{a.edits, "--edits"}, std::pair{a.enc, "--enc"},
        std::pair{a.brands, "--brands"}, std::pair{!a.bitrate.empty(), "--bitrate"}}) {
    if (on) {
      tables.emplace_back(name);
    }
  }
  const auto issue = [](std::string_view x, std::string_view y) {
    return UsageIssue{"CLI-0006", fmt::format("options {} and {} are mutually exclusive", x, y), "ovt probe"};
  };
  if (tables.size() > 1) {
    return issue(tables[0], fmt::format("{} with --format csv", tables[1]));
  }
  for (const auto& [on, name] : {std::pair{a.hdr, "--hdr"}, std::pair{!a.bytes.empty(), "--bytes"}}) {
    if (on) {
      return issue(name, "--format csv");
    }
  }
  return std::nullopt;
}

}  // namespace

std::optional<UsageIssue> check_probe_args(const ProbeArgs& a, const Globals& g) {
  const auto usage = [](std::string code, std::string msg) {
    return UsageIssue{std::move(code), std::move(msg), "ovt probe"};
  };
  const auto exclusive = [&](std::string_view x, std::string_view y) {
    return usage("CLI-0006", fmt::format("options {} and {} are mutually exclusive", x, y));
  };
  if (a.file.empty() && !a.list_diagnostics) {
    return usage("CLI-0001", "the input file is required for 'ovt probe'");
  }
  if (!a.tree && !parse_expand(a.expand)) {
    return usage("CLI-0001", fmt::format("invalid value '{}' for --expand", a.expand));
  }
  if (a.samples_opt->count() > 0 && !a.samples.empty() && !parse_selector(a.samples)) {
    return usage("CLI-0003", fmt::format("bad selector '{}': not in the §12.1.5 grammar", a.samples));
  }
  if (!a.bitrate.empty() && !parse_window(a.bitrate)) {
    return usage("CLI-0001", fmt::format("invalid value '{}' for --bitrate", a.bitrate));
  }
  if (!a.bytes.empty() && !parse_bytes(a.bytes)) {
    return usage("CLI-0001", fmt::format("invalid value '{}' for --bytes (OFFSET:LEN, LEN <= {})", a.bytes, kMaxBytes));
  }
  if (a.track && *a.track < 0) {
    return usage("CLI-0003", fmt::format("bad selector '{}': negative track index", *a.track));
  }
  // #829: --bytes and --list-diagnostics are standalone results.
  const std::string_view standalone = a.list_diagnostics ? "--list-diagnostics" : !a.bytes.empty() ? "--bytes" : "";
  if (a.list_diagnostics && !a.bytes.empty()) {
    return exclusive("--list-diagnostics", "--bytes");
  }
  if (!standalone.empty() && view_flag(a)) {
    return exclusive(standalone, first_view_flag(a));
  }
  if (!standalone.empty() && g.format == Format::Fb) {
    return exclusive(standalone, "--format fb");
  }
  return g.format == Format::Csv ? check_csv(a) : std::nullopt;
}

ProbeOutcome run_probe(const ProbeArgs& a, const Globals& g, std::FILE* out, std::FILE* err) {
  ProbeOutcome o;
  Envelope env;
  env.command = "probe";
  env.status = ExitCode::Ok;
  Probe p;
  if (a.list_diagnostics) {
    o.write_failed = !emit(a, g, out, env, p);
    return o;
  }
  ovt_File* file_raw = nullptr;
  if (const ovt_status st = ovt_file_open(a.file.c_str(), &file_raw); st != OVT_OK) {
    o.code = open_failure(st, a.file, o.diagnostics);
    return o;
  }
  const std::unique_ptr<ovt_File, FileClose> file(file_raw);
  ovt_Container* c_raw = nullptr;
  if (const ovt_status st = open_container(file.get(), &c_raw); st != OVT_OK) {
    o.code = open_failure(st, a.file, o.diagnostics);
    return o;
  }
  const std::unique_ptr<ovt_Container, ContainerClose> container(c_raw);
  p.c = container.get();
  const char* format = ovt_container_format(p.c);
  p.format = format == nullptr ? "" : format;
  p.size = ovt_container_size(p.c);
  env.input = EnvelopeInput{a.file, p.size, {}};

  ovt_Job* job_raw = nullptr;
  if (ovt_job_create(&job_raw) != OVT_OK) {
    o.code = ExitCode::Error;
    return o;
  }
  const std::unique_ptr<ovt_Job, JobFree> job(job_raw);
  set_cancel_hook([](void* j) { ovt_job_cancel(static_cast<ovt_Job*>(j)); }, job.get());
  const auto fail = [&](ovt_status st) {
    o.code = st == OVT_E_CANCELLED ? ExitCode::Cancelled : from_status(st);
    o.diagnostics.push_back(diag("Error", "CLI-0009", fmt::format("input '{}': {}", a.file, ovt_status_string(st))));
    return o;
  };

  if (!a.bytes.empty()) {
    const auto [off, len] = parse_bytes(a.bytes).value_or(std::pair<std::uint64_t, std::uint32_t>{});
    ovt_Buffer b{nullptr, 0};
    if (const ovt_status st = ovt_container_bytes(p.c, off, len, &b); st != OVT_OK) {
      return fail(st);
    }
    p.bytes = take(b);
    p.bytes_offset = off;
    o.write_failed = !emit(a, g, out, env, p);
    return o;
  }

  p.expand = a.tree ? Expand{} : parse_expand(a.expand).value_or(Expand{});  // checked by check_probe_args
  p.offset = a.offset;
  p.show_boxes = a.boxes || a.tree || a.offset || !view_flag(a);
  if (a.validate) {
    if (const ovt_status st = validate(a, p, job.get(), o.diagnostics); st != OVT_OK) {
      return fail(st);
    }
  }
  if (const ovt_status st = drive_expansion(p, job.get()); st != OVT_OK) {
    return fail(st);
  }
  if (p.tree == nullptr) {
    return fail(OVT_E_NOMEM);
  }
  if (auto issue = select_boxes(a, p)) {
    o.usage = std::move(issue);
    o.code = ExitCode::Usage;
    return o;
  }
  if (view_flag(a)) {
    if (const ovt_status st = read_views(a, p, job.get(), o.diagnostics); st != OVT_OK) {
      return fail(st);
    }
  }
  select_samples(a, p, err, g.quiet || g.log_level > 3);
  find(a, p, o);
  if (g.format == Format::Csv) {  // the csv table has no place for them: stderr
    o.diagnostics.insert(o.diagnostics.end(), p.findings.begin(), p.findings.end());
  }
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  o.write_failed = !emit(a, g, out, env, p);
  return o;
}

}  // namespace ovt::cli::cmd

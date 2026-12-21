// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Verify mode comparator and VerifyReport builder (chapter 7 §7.6.4, WI-4.106). See verify_mode.hpp.

#include "verify_mode.hpp"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "ovt/cxx/model/json.hpp"
#include "ovt/cxx/model/schema_id.hpp"
#include "picture_hash.hpp"

namespace ovt::analysis::verify {

namespace {

using ovt::fb::FrameAnalysis;
using ovt::fb::Severity;

constexpr std::string_view kSpecRef = "H.265 D.3.19";

const FrameAnalysis* parse(const FrameInput& input, const char* who) {
  // A FlatBuffer is read in place: its start must be aligned for its widest scalar (8 bytes), as a plugin's
  // ovt_Buffer, a cache record and a std::vector are. The Verifier reads a few fields before it checks alignment.
  if (input.frame_analysis.empty() || (reinterpret_cast<std::uintptr_t>(input.frame_analysis.data()) % 8U) !=
                                          0) {  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    throw std::invalid_argument(fmt::format("verify_mode: {} buffer is empty or not 8-byte aligned", who));
  }
  flatbuffers::Verifier verifier(input.frame_analysis.data(), input.frame_analysis.size());
  if (!ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    throw std::invalid_argument(fmt::format("verify_mode: {} buffer is not a valid FrameAnalysis", who));
  }
  return ovt::fb::GetFrameAnalysis(input.frame_analysis.data());
}

std::string plugin_name(const FrameInput& input, const FrameAnalysis* fa) {
  if (!input.plugin_id.empty()) {
    return input.plugin_id;
  }
  if (fa->plugin_id() != nullptr) {
    return fa->plugin_id()->str();
  }
  return "?";
}

void error(FrameResult& r, std::string code, std::string message) {
  r.diagnostics.push_back(Diag{Severity::Error, std::move(code), std::move(message), std::string(kSpecRef)});
  r.ok = false;
}

// The Reconstruction PlaneRef of plane p, or nullptr.
const ovt::fb::PlaneRef* reconstruction_ref(const FrameAnalysis* fa, uint8_t plane) {
  if (fa->planes() == nullptr) {
    return nullptr;
  }
  for (const ovt::fb::PlaneRef* ref : *fa->planes()) {
    if (ref != nullptr && ref->stage() == ovt::fb::PlaneStage::Reconstruction && ref->plane() == plane) {
      return ref;
    }
  }
  return nullptr;
}

// Resolves the Reconstruction plane p through the lookup and checks the view against its PlaneRef.
std::optional<ovt::model::PlaneView> resolve_plane(const FrameInput& input, const FrameAnalysis* fa, uint8_t plane) {
  const ovt::fb::PlaneRef* ref = reconstruction_ref(fa, plane);
  if (ref == nullptr || ref->blob_id() == nullptr || !input.plane) {
    return std::nullopt;
  }
  std::optional<ovt::model::PlaneView> view = input.plane(ref->blob_id()->string_view());
  if (!view.has_value() || view->data == nullptr) {
    return std::nullopt;
  }
  // The view describes the memory; the PlaneRef is the plugin's declaration. They must agree on the geometry,
  // else the plane is unusable.
  if (view->width == 0 || view->height == 0 || view->sample_bytes == 0 ||
      static_cast<uint64_t>(view->width) * view->sample_bytes > view->stride_bytes ||
      (view->sample_bytes != 1 && view->sample_bytes != 2 && view->sample_bytes != 4)) {
    return std::nullopt;
  }
  if (view->width != ref->width() || view->height != ref->height()) {
    return std::nullopt;
  }
  view->plane = plane;
  view->stage = static_cast<uint8_t>(ovt::fb::PlaneStage::Reconstruction);
  if (view->bit_depth == 0) {
    view->bit_depth = ref->bit_depth();
  }
  return view;
}

// The plane memory as a span: stride * (height - 1) + width * sample_bytes bytes (§6.6.1).
std::span<const uint8_t> plane_bytes(const ovt::model::PlaneView& v) noexcept {
  const std::size_t size =
      static_cast<std::size_t>(v.stride_bytes) * (v.height - 1) + static_cast<std::size_t>(v.width) * v.sample_bytes;
  return {v.data, size};
}

int64_t sample_at(const ovt::model::PlaneView& v, std::span<const uint8_t> bytes, uint32_t x, uint32_t y) noexcept {
  const std::size_t at = static_cast<std::size_t>(y) * v.stride_bytes + static_cast<std::size_t>(x) * v.sample_bytes;
  switch (v.sample_bytes) {
    case 1:
      return bytes[at];
    case 2: {
      const auto u = static_cast<uint16_t>(bytes[at] | (bytes[at + 1] << 8U));
      return v.format == ovt::model::SampleFormat::S16LE ? static_cast<int16_t>(u) : u;
    }
    default: {
      const auto u = static_cast<uint32_t>(bytes[at]) | (static_cast<uint32_t>(bytes[at + 1]) << 8U) |
                     (static_cast<uint32_t>(bytes[at + 2]) << 16U) | (static_cast<uint32_t>(bytes[at + 3]) << 24U);
      return static_cast<int32_t>(u);
    }
  }
}

struct MapGeometry {
  uint32_t coded_w = 0;
  uint32_t coded_h = 0;
  uint32_t cells_w = 0;
  uint32_t cells_h = 0;
};

// Largest coded dimension the heat map follows (H.265 level 6.2 caps a picture side at 16 888 luma samples,
// §A.4.1; AV1 at 65 536). FrameInfo.coded_size is plugin or cache data, so it bounds nothing by itself: a
// 65 535 x 65 535 claim would make a 268 MB map (fuzz finding on the WI-4.106 target). The map therefore never
// outgrows the luma plane actually compared, nor kMaxMapCodedDim per side (4 224 x 4 224 cells, 17.8 MB).
constexpr uint32_t kMaxMapCodedDim = 16896;

MapGeometry map_geometry(const FrameAnalysis* fa, const std::optional<ovt::model::PlaneView>& luma) {
  MapGeometry g;
  if (fa->frame() != nullptr && fa->frame()->coded_size() != nullptr && fa->frame()->coded_size()->w() > 0 &&
      fa->frame()->coded_size()->h() > 0) {
    g.coded_w = static_cast<uint32_t>(fa->frame()->coded_size()->w());
    g.coded_h = static_cast<uint32_t>(fa->frame()->coded_size()->h());
  } else if (luma.has_value()) {
    g.coded_w = luma->width;
    g.coded_h = luma->height;
  }
  if (luma.has_value()) {  // the reconstruction is the uncropped picture: coded_size cannot exceed it
    g.coded_w = std::min(g.coded_w, luma->width);
    g.coded_h = std::min(g.coded_h, luma->height);
  }
  g.coded_w = std::min(g.coded_w, kMaxMapCodedDim);
  g.coded_h = std::min(g.coded_h, kMaxMapCodedDim);
  g.cells_w = (g.coded_w + 3) / 4;
  g.cells_h = (g.coded_h + 3) / 4;
  return g;
}

struct PlaneCompare {
  const Options& options;
  const MapGeometry& geo;
  FrameResult& r;
  std::vector<uint8_t> map;
  bool want_map = false;
};

void note_geometry_mismatch(PlaneCompare& pc, uint8_t p, const ovt::model::PlaneView& va,
                            const ovt::model::PlaneView& vb) {
  FrameResult& r = pc.r;
  r.plane_mismatch_mask |= static_cast<uint8_t>(1U << p);
  const uint32_t depth = std::max(va.bit_depth, vb.bit_depth);
  r.max_abs_diff = std::max<uint32_t>(r.max_abs_diff, depth >= 32 ? 0xFFFFFFFFU : (1U << depth) - 1U);
  if (r.first_mismatch_x < 0) {
    r.first_mismatch_x = 0;
    r.first_mismatch_y = 0;
  }
  if (r.positions.size() < pc.options.max_positions) {
    r.positions.push_back(MismatchPosition{p, 0, 0, 0, 0});
  }
  error(r, "VER-0001",
        fmt::format("reconstruction mismatch at (0,0) plane {}: geometry {}x{}x{} != {}x{}x{}", p, va.width, va.height,
                    va.bit_depth, vb.width, vb.height, vb.bit_depth));
}

void note_sample_mismatch(PlaneCompare& pc, uint8_t p, uint32_t x, uint32_t y, int64_t sa, int64_t sb, uint32_t sx,
                          uint32_t sy) {
  FrameResult& r = pc.r;
  const int64_t diff = sa > sb ? sa - sb : sb - sa;
  r.plane_mismatch_mask |= static_cast<uint8_t>(1U << p);
  r.max_abs_diff = std::max<uint32_t>(r.max_abs_diff, static_cast<uint32_t>(std::min<int64_t>(diff, 0xFFFFFFFFLL)));
  if (r.first_mismatch_x < 0) {
    r.first_mismatch_x = static_cast<int32_t>(x);
    r.first_mismatch_y = static_cast<int32_t>(y);
  }
  if (r.positions.size() < pc.options.max_positions) {
    r.positions.push_back(MismatchPosition{p, x, y, sa, sb});
    error(r, "VER-0001", fmt::format("reconstruction mismatch at ({},{}) plane {}: {} != {}", x, y, p, sa, sb));
  } else {
    r.ok = false;  // beyond the kept positions the frame still fails
  }
  if (pc.want_map) {
    if (pc.map.empty()) {
      pc.map.assign(static_cast<std::size_t>(pc.geo.cells_w) * pc.geo.cells_h, 0);
    }
    const uint32_t cx = std::min(pc.geo.cells_w - 1, (x * sx) / 4);
    const uint32_t cy = std::min(pc.geo.cells_h - 1, (y * sy) / 4);
    pc.map[static_cast<std::size_t>(cy) * pc.geo.cells_w + cx] |= static_cast<uint8_t>(1U << p);
  }
}

// Compares one plane sample by sample.
void compare_one_plane(PlaneCompare& pc, uint8_t p, const ovt::model::PlaneView& va, const ovt::model::PlaneView& vb) {
  if (va.width != vb.width || va.height != vb.height || va.bit_depth != vb.bit_depth) {
    note_geometry_mismatch(pc, p, va, vb);
    return;
  }
  // Scale factors from this plane to luma coordinates, for the 4x4 cell map.
  const uint32_t sx = pc.geo.coded_w > 0 ? std::max<uint32_t>(1, pc.geo.coded_w / va.width) : 1;
  const uint32_t sy = pc.geo.coded_h > 0 ? std::max<uint32_t>(1, pc.geo.coded_h / va.height) : 1;
  const std::span<const uint8_t> ba = plane_bytes(va);
  const std::span<const uint8_t> bb = plane_bytes(vb);
  const auto tolerance = static_cast<int64_t>(pc.options.tolerance);
  for (uint32_t y = 0; y < va.height; ++y) {
    for (uint32_t x = 0; x < va.width; ++x) {
      const int64_t sa = sample_at(va, ba, x, y);
      const int64_t sb = sample_at(vb, bb, x, y);
      const int64_t diff = sa > sb ? sa - sb : sb - sa;
      if (diff > tolerance) {
        note_sample_mismatch(pc, p, x, y, sa, sb, sx, sy);
      }
    }
  }
}

void compare_planes(const FrameInput& primary, const FrameAnalysis* fa, const FrameInput& oracle,
                    const FrameAnalysis* fb, const Options& options, FrameResult& r) {
  std::array<std::optional<ovt::model::PlaneView>, 3> a;
  std::array<std::optional<ovt::model::PlaneView>, 3> b;
  for (uint8_t p = 0; p < 3; ++p) {
    a[p] = resolve_plane(primary, fa, p);
    b[p] = resolve_plane(oracle, fb, p);
  }
  const MapGeometry geo = map_geometry(fa, a[0].has_value() ? a[0] : b[0]);
  PlaneCompare pc{options, geo, r, {}, options.mismatch_map && geo.cells_w > 0 && geo.cells_h > 0};
  for (uint8_t p = 0; p < 3; ++p) {
    const std::optional<ovt::model::PlaneView>& pa = a[p];
    const std::optional<ovt::model::PlaneView>& pb = b[p];
    if (!pa.has_value() || !pb.has_value()) {
      continue;
    }
    r.planes_compared_mask |= static_cast<uint8_t>(1U << p);
    compare_one_plane(pc, p, *pa, *pb);
  }
  if (!pc.map.empty()) {
    r.mismatch_map = std::move(pc.map);
    r.mismatch_cells_w = geo.cells_w;
    r.mismatch_cells_h = geo.cells_h;
  }
}

// ---- grids ------------------------------------------------------------------------------------------------

// A FrameId of a ref index through refs[]: (decode_index, display_index); none = (-1, -1); out of range =
// (-2, -2).
std::pair<int32_t, int32_t> resolved_ref(const FrameAnalysis* fa, int8_t ref_index) {
  if (ref_index < 0) {
    return {-1, -1};
  }
  const auto* refs = fa->refs();
  const auto idx = static_cast<std::size_t>(static_cast<uint8_t>(ref_index));
  if (refs == nullptr) {
    return {-2, -2};
  }
  // RefSlot.index is the identity; search it rather than assuming refs are stored in index order.
  for (const ovt::fb::RefSlot* slot : *refs) {
    if (slot != nullptr && slot->index() == idx) {
      if (slot->frame() == nullptr) {
        return {-2, -2};
      }
      return {slot->frame()->decode_index(), slot->frame()->display_index()};
    }
  }
  return {-2, -2};
}

template <class Vec, class Get>
uint32_t count_differences(const Vec* va, const Vec* vb, std::size_t cells, Get&& get) {
  if (va == nullptr || vb == nullptr || va->size() != cells || vb->size() != cells) {
    return 0;  // not announced by both plugins (empty = not provided), or malformed length: not compared
  }
  uint32_t n = 0;
  for (std::size_t i = 0; i < cells; ++i) {
    if (get(va, i) != get(vb, i)) {
      ++n;
    }
  }
  return n;
}

void compare_grids(const FrameAnalysis* fa, const FrameAnalysis* fb, FrameResult& r) {
  const ovt::fb::CellGrid* ga = fa->grid();
  const ovt::fb::CellGrid* gb = fb->grid();
  if (ga == nullptr || gb == nullptr) {
    return;
  }
  const auto cells_a = static_cast<std::size_t>(ga->cells_w()) * ga->cells_h();
  const auto cells_b = static_cast<std::size_t>(gb->cells_w()) * gb->cells_h();
  if (ga->cells_w() != gb->cells_w() || ga->cells_h() != gb->cells_h()) {
    error(r, "VER-0002", fmt::format("cells_w/cells_h differs in {} cells", std::max(cells_a, cells_b)));
    return;
  }
  const std::size_t cells = cells_a;
  if (cells == 0) {
    return;
  }
  const auto scalar = [](const auto* v, std::size_t i) {
    return static_cast<int64_t>(v->Get(static_cast<flatbuffers::uoffset_t>(i)));
  };
  const auto report = [&r](std::string_view field, uint32_t n) {
    if (n > 0) {
      error(r, "VER-0002", fmt::format("{} differs in {} cells", field, n));
    }
  };
  report("qp", count_differences(ga->qp(), gb->qp(), cells, scalar));
  report("pred", count_differences(ga->pred(), gb->pred(), cells, scalar));
  report("intra_mode_y", count_differences(ga->intra_mode_y(), gb->intra_mode_y(), cells, scalar));
  report("intra_mode_c", count_differences(ga->intra_mode_c(), gb->intra_mode_c(), cells, scalar));
  report("mv0_x", count_differences(ga->mv0_x(), gb->mv0_x(), cells, scalar));
  report("mv0_y", count_differences(ga->mv0_y(), gb->mv0_y(), cells, scalar));
  report("mv1_x", count_differences(ga->mv1_x(), gb->mv1_x(), cells, scalar));
  report("mv1_y", count_differences(ga->mv1_y(), gb->mv1_y(), cells, scalar));
  // ref0/ref1 are slot indices local to each plugin: compare the frames they resolve to (§7.6.4).
  const auto ref_a = [fa](const auto* v, std::size_t i) {
    return resolved_ref(fa, v->Get(static_cast<flatbuffers::uoffset_t>(i)));
  };
  const auto ref_b = [fb](const auto* v, std::size_t i) {
    return resolved_ref(fb, v->Get(static_cast<flatbuffers::uoffset_t>(i)));
  };
  const auto count_refs = [cells](const auto* va, const auto* vb, auto&& ga_get, auto&& gb_get) {
    if (va == nullptr || vb == nullptr || va->size() != cells || vb->size() != cells) {
      return 0U;
    }
    uint32_t n = 0;
    for (std::size_t i = 0; i < cells; ++i) {
      if (ga_get(va, i) != gb_get(vb, i)) {
        ++n;
      }
    }
    return n;
  };
  report("ref0", count_refs(ga->ref0(), gb->ref0(), ref_a, ref_b));
  report("ref1", count_refs(ga->ref1(), gb->ref1(), ref_a, ref_b));
  report("tx_log2_w", count_differences(ga->tx_log2_w(), gb->tx_log2_w(), cells, scalar));
  report("tx_log2_h", count_differences(ga->tx_log2_h(), gb->tx_log2_h(), cells, scalar));
  report("cbf", count_differences(ga->cbf(), gb->cbf(), cells, scalar));
  report("filter_idx", count_differences(ga->filter_idx(), gb->filter_idx(), cells, scalar));
}

// ---- block trees ------------------------------------------------------------------------------------------

using Leaf = std::tuple<uint8_t, int32_t, int32_t, int32_t, int32_t>;  // kind, x, y, w, h

std::map<Leaf, uint32_t> leaves_of(const FrameAnalysis* fa) {
  std::map<Leaf, uint32_t> out;
  if (fa->blocks() == nullptr) {
    return out;
  }
  for (const ovt::fb::Block* b : *fa->blocks()) {
    if (b == nullptr || (b->children() != nullptr && !b->children()->empty()) || b->rect() == nullptr) {
      continue;
    }
    const ovt::fb::Rect* rc = b->rect();
    ++out[Leaf{static_cast<uint8_t>(b->kind()), rc->x(), rc->y(), rc->w(), rc->h()}];
  }
  return out;
}

void compare_trees(const FrameAnalysis* fa, const std::string& name_a, const FrameAnalysis* fb,
                   const std::string& name_b, FrameResult& r) {
  const std::map<Leaf, uint32_t> la = leaves_of(fa);
  const std::map<Leaf, uint32_t> lb = leaves_of(fb);
  if (la.empty() && lb.empty()) {
    return;
  }
  uint32_t only_a = 0;
  uint32_t only_b = 0;
  for (const auto& [leaf, n] : la) {
    const auto it = lb.find(leaf);
    const uint32_t m = it == lb.end() ? 0 : it->second;
    only_a += n > m ? n - m : 0;
  }
  for (const auto& [leaf, n] : lb) {
    const auto it = la.find(leaf);
    const uint32_t m = it == la.end() ? 0 : it->second;
    only_b += n > m ? n - m : 0;
  }
  if (only_a > 0) {
    error(r, "VER-0003", fmt::format("block tree differs ({} leaves only in {})", only_a, name_a));
  }
  if (only_b > 0) {
    error(r, "VER-0003", fmt::format("block tree differs ({} leaves only in {})", only_b, name_b));
  }
}

}  // namespace

// ---- public -----------------------------------------------------------------------------------------------

FrameResult compare_frame(const FrameInput& primary, const FrameInput& oracle, const Options& options) {
  const FrameAnalysis* fa = parse(primary, "primary");
  const FrameAnalysis* fb = parse(oracle, "oracle");
  FrameResult r;
  if (fa->frame() != nullptr && fa->frame()->id() != nullptr) {
    r.frame = *fa->frame()->id();
  }
  if (options.compare_planes) {
    compare_planes(primary, fa, oracle, fb, options, r);
  }
  if (options.compare_grids) {
    compare_grids(fa, fb, r);
  }
  if (options.compare_trees) {
    compare_trees(fa, plugin_name(primary, fa), fb, plugin_name(oracle, fb), r);
  }
  r.against = r.ok ? CheckStatus::Pass : CheckStatus::Fail;
  return r;
}

void check_picture_hash(const FrameInput& input, const ovt::syntax::h265::DecodedPictureHash& sei,
                        FrameResult& result) {
  const FrameAnalysis* fa = parse(input, "hash");
  if (result.frame.decode_index() < 0 && fa->frame() != nullptr && fa->frame()->id() != nullptr) {
    result.frame = *fa->frame()->id();
  }
  const std::optional<ovt::decode::PictureHashKind> kind = ovt::decode::kind_of(sei);
  if (!kind.has_value()) {
    return;  // reserved hash_type: nothing to compare
  }
  const auto components = static_cast<uint8_t>(std::clamp<uint32_t>(sei.num_components, 1, 3));
  std::vector<ovt::model::PlaneView> planes;
  planes.reserve(components);
  for (uint8_t p = 0; p < components; ++p) {
    std::optional<ovt::model::PlaneView> view = resolve_plane(input, fa, p);
    if (!view.has_value()) {
      return;  // plane missing: Skipped
    }
    planes.push_back(*view);
  }
  const ovt::decode::PictureHash declared = ovt::decode::from_sei(sei);
  const ovt::decode::PictureHash computed = ovt::decode::compute_picture_hash(*kind, planes);
  result.declared_hash = ovt::decode::to_string(declared);
  result.computed_hash = ovt::decode::to_string(computed);
  if (declared == computed) {
    result.hash = CheckStatus::Pass;
    return;
  }
  result.hash = CheckStatus::Fail;
  error(result, "VER-0004", fmt::format("decoded picture hash mismatch (plugin {})", plugin_name(input, fa)));
}

std::string_view to_string(CheckStatus status) noexcept {
  switch (status) {
    case CheckStatus::Pass:
      return "pass";
    case CheckStatus::Fail:
      return "fail";
    case CheckStatus::Skipped:
      break;
  }
  return "skipped";
}

ReportBuilder::ReportBuilder(std::string mode, std::string plugin, std::string oracle, uint32_t tolerance)
    : mode_(std::move(mode)), plugin_(std::move(plugin)), oracle_(std::move(oracle)), tolerance_(tolerance) {}

void ReportBuilder::add_frame(const FrameResult& result, std::string mismatch_map_blob) {
  if (result.ok) {
    ++frames_ok_;
  } else {
    ++frames_failed_;
  }
  frames_.push_back(Frame{result, std::move(mismatch_map_blob)});
}

void ReportBuilder::add_diagnostic(Diag diag) {
  diagnostics_.push_back(std::move(diag));
}

void ReportBuilder::set_check(std::string_view name, CheckStatus status, std::string detail) {
  Check c{status, std::move(detail)};
  if (name == "hash") {
    hash_ = std::move(c);
  } else if (name == "levels") {
    levels_ = std::move(c);
  } else if (name == "against") {
    against_ = std::move(c);
  } else {
    throw std::invalid_argument(fmt::format("ReportBuilder::set_check: unknown check '{}'", name));
  }
}

ReportBuilder::Check ReportBuilder::check_of(std::string_view name) const {
  if (name == "hash" && hash_.has_value()) {
    return *hash_;
  }
  if (name == "levels") {
    return levels_.value_or(Check{});
  }
  if (name == "against" && against_.has_value()) {
    return *against_;
  }
  // Derived from the frames.
  bool any_pass = false;
  bool any_fail = false;
  uint32_t failed = 0;
  for (const Frame& f : frames_) {
    const CheckStatus s = name == "hash" ? f.result.hash : f.result.against;
    any_pass = any_pass || s == CheckStatus::Pass;
    if (s == CheckStatus::Fail) {
      any_fail = true;
      ++failed;
    }
  }
  if (any_fail) {
    return Check{CheckStatus::Fail, fmt::format("{} of {} frames differ", failed, frames_.size())};
  }
  if (any_pass) {
    return Check{CheckStatus::Pass, fmt::format("{} frames", frames_.size())};
  }
  return Check{};
}

bool ReportBuilder::all_passed() const {
  const std::array<std::string_view, 3> names = {"hash", "levels", "against"};
  return std::ranges::none_of(names,
                              [this](std::string_view name) { return check_of(name).status == CheckStatus::Fail; });
}

namespace {

flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<ovt::fb::Diagnostic>>> build_diagnostics(
    flatbuffers::FlatBufferBuilder& fbb, const std::vector<Diag>& diags) {
  std::vector<flatbuffers::Offset<ovt::fb::Diagnostic>> out;
  out.reserve(diags.size());
  for (const Diag& d : diags) {
    const auto code = fbb.CreateString(d.code);
    const auto message = fbb.CreateString(d.message);
    const auto spec_ref =
        d.spec_ref.empty() ? flatbuffers::Offset<flatbuffers::String>() : fbb.CreateString(d.spec_ref);
    ovt::fb::DiagnosticBuilder b(fbb);
    b.add_severity(d.severity);
    b.add_code(code);
    b.add_message(message);
    if (!d.spec_ref.empty()) {
      b.add_spec_ref(spec_ref);
    }
    out.push_back(b.Finish());
  }
  return fbb.CreateVector(out);
}

}  // namespace

std::vector<uint8_t> ReportBuilder::finish() const {
  flatbuffers::FlatBufferBuilder fbb(4096);
  std::vector<flatbuffers::Offset<ovt::fb::VerifyFrame>> frames;
  frames.reserve(frames_.size());
  for (const Frame& f : frames_) {
    const FrameResult& r = f.result;
    const auto declared = fbb.CreateString(r.declared_hash);
    const auto computed = fbb.CreateString(r.computed_hash);
    const auto diags = build_diagnostics(fbb, r.diagnostics);
    const auto blob = fbb.CreateString(f.blob);
    ovt::fb::VerifyFrameBuilder b(fbb);
    b.add_frame(&r.frame);
    b.add_ok(r.ok);
    b.add_plane_mismatch_mask(r.plane_mismatch_mask);
    b.add_max_abs_diff(r.max_abs_diff);
    b.add_first_mismatch_x(r.first_mismatch_x);
    b.add_first_mismatch_y(r.first_mismatch_y);
    b.add_declared_hash(declared);
    b.add_computed_hash(computed);
    b.add_diagnostics(diags);
    b.add_mismatch_map_blob(blob);
    b.add_mismatch_cells_w(f.blob.empty() ? 0 : r.mismatch_cells_w);
    b.add_mismatch_cells_h(f.blob.empty() ? 0 : r.mismatch_cells_h);
    frames.push_back(b.Finish());
  }
  const auto frames_vec = fbb.CreateVector(frames);

  std::vector<flatbuffers::Offset<ovt::fb::VerifyCheck>> checks;
  for (const std::string_view name : {"hash", "levels", "against"}) {
    const Check c = check_of(name);
    const auto n = fbb.CreateString(name.data(), name.size());
    const auto s = fbb.CreateString(to_string(c.status).data(), to_string(c.status).size());
    const auto d = fbb.CreateString(c.detail);
    ovt::fb::VerifyCheckBuilder b(fbb);
    b.add_name(n);
    b.add_status(s);
    b.add_detail(d);
    checks.push_back(b.Finish());
  }
  const auto checks_vec = fbb.CreateVector(checks);
  const auto diags = build_diagnostics(fbb, diagnostics_);
  const auto mode = fbb.CreateString(mode_);
  const auto plugin = fbb.CreateString(plugin_);
  const auto oracle = fbb.CreateString(oracle_);

  ovt::fb::VerifyReportBuilder b(fbb);
  b.add_mode(mode);
  b.add_plugin(plugin);
  b.add_oracle(oracle);
  b.add_tolerance(tolerance_);
  b.add_frames(frames_vec);
  b.add_frames_ok(frames_ok_);
  b.add_frames_failed(frames_failed_);
  b.add_checks(checks_vec);
  b.add_diagnostics(diags);
  fbb.Finish(b.Finish());
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

std::string report_json(std::span<const uint8_t> report, bool compact, bool strict_numbers) {
  ovt::model::JsonOptions options;
  options.compact = compact;
  options.strict_numbers = strict_numbers;
  return ovt::model::to_json(report, ovt::model::SchemaId::Model, "ovt.fb.VerifyReport", options);
}

}  // namespace ovt::analysis::verify

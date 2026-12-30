// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// libovt_plugin_mock: a tiny H264 analysis plugin for the plugin-host and GUI tests (WI-2.150 step 4). Like every
// plugin it links no part of libovt-core (chapter 0 §0.6.2). Synthetic behaviour:
//  - push() completes a frame for its decode_index_hint at once (no frame delay); consecutive pushes with the same
//    hint add their unit to that frame until it is pulled; a unit starting with 0xFF returns OVT_E_CORRUPT;
//  - grid: cells_w = 1 + (total bytes % 16), cells_h = unit count, qp[i] = (total + i) % 52, Σ bits_x8 = total × 8;
//  - no planes. Knobs for the test variants: OVT_MOCK_ID, OVT_MOCK_VERSION, OVT_MOCK_ABI_VERSION, OVT_MOCK_CODEC,
//    OVT_MOCK_API_SIZE (struct_size), OVT_MOCK_NULL_FLUSH (a NULL flush entry).
//  - OVT_MOCK_PLANES (WI-2.151b): Reconstruction and Prediction planes (Y, U, V of a 4:2:0 picture of cells_w*4 ×
//    cells_h*4) for the stages any pull() requested so far (#449 standing request), 8-bit with a 16-byte row
//    padding, sample (x, y) = (x + 2y + decode_index + 7*stage + 13*plane) & 0xFF, under the plugin-local blob ids
//    "<decode_index>/<stage>/<plane>" (chapter 6 §6.6.2); OVT_MOCK_BAD_BLOB_ID emits "<stage>-<plane>" instead.
//    The environment variable OVT_MOCK_PLANE_SIZE=<width>x<height> (WI-2.523, read at every pull) replaces the luma
//    size, so a test can make the mock emit 4K planes over a tiny stream for the memory-budget checks.
//    OVT_MOCK_FLIP=<plugin id>:<decode_index>:<plane>:<x>:<y> (WI-2.521d, read at every pull) xors 0x10 into that
//    sample of the Reconstruction plane when <plugin id> is this variant's id (<decode_index> "*" = every frame): the
//    WI-4.106 "one flipped sample" hook for the verify-mode acceptance tests (chapter 12 WI-2.521d AT6), so two
//    variants can disagree on one sample.
//  - OVT_MOCK_PLAYBACK (WI-2.171): also exports ovt_playback_decoder_v1 with a table that supports no codec (every
//    open() is OVT_E_UNSUPPORTED); OVT_MOCK_PLAYBACK_ABI_VERSION / OVT_MOCK_PLAYBACK_API_SIZE break it for the
//    registry's "table ignored, plugin kept" test.
//  - OVT_MOCK_NONCANONICAL (#1796): blocks[1] (one MB) carries an AvcMb `ext` built with ForceDefaults and an unusual
//  add
//    order, and a Diagnostic whose BitSpan has non-zero padding bytes: a record that is valid but not in the
//    canonical form of chapter 6 §6.9 V-032, which the Session has to deliver canonically.
//  - OVT_MOCK_LAYERS=<layer_id>:<temporal_id> (#1841, read at every pull): the labels written into FrameInfo.
//  - OVT_MOCK_PARTITIONS (#1823): partitions with unit_index and file_span left unset, which the host fills in A6
//    from its index. H.264: one Slice per pushed unit whose NAL header has nal_unit_type 1, 2 or 5; H.265: one Slice
//    per pushed base-layer VCL NAL unit; AV1: two parentless Tiles per frame, as the aom plugin writes them.
//  - OVT_MOCK_REFS (WI-2.151b): RefSlots with names only (frame = -1): AV1 the eight slots of §6.3.1 with
//    slot = index - 1 (ALTREF: 7); H.26x "L0[0]", "L0[1]", "L1[0]" and the later-slice name "S1:L0[0]". H.26x:
//    $OVT_MOCK_REF_DECODE="<plugin id>:<d0>,<d1>,<d2>,<d3>" gives the four slots these decode indices with
//    display_index -1 (#1599).

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt_model_generated.h"

#ifndef OVT_MOCK_ID
#define OVT_MOCK_ID "mock"
#endif
#ifndef OVT_MOCK_VERSION
#define OVT_MOCK_VERSION "1.0.0"
#endif
#ifndef OVT_MOCK_ABI_VERSION
#define OVT_MOCK_ABI_VERSION OVT_ANALYSIS_ABI_VERSION
#endif
#ifndef OVT_MOCK_CODEC
#define OVT_MOCK_CODEC 1 /* ovt.fb.Codec.H264 */
#endif
#ifndef OVT_MOCK_API_SIZE
#define OVT_MOCK_API_SIZE sizeof(ovt_AnalysisDecoderApi)
#endif

struct ovt_AnalysisDecoder {
  struct Frame {
    int32_t decode_index = 0;
    int64_t pts = 0;
    std::vector<std::size_t> unit_sizes;
    std::size_t slices = 0;       // OVT_MOCK_PARTITIONS: pushed units that carry a slice (see slice_unit)
    std::vector<bool> dependent;  // OVT_MOCK_PARTITIONS, H.265: per slice unit, whether it is a dependent segment
    bool tiled = false;  // OVT_MOCK_PARTITIONS, H.265: the frame has two tiles beside its slice segments (see below)
    bool tiles_off = false;  // OVT_MOCK_PARTITIONS, H.265: the tiles' block counts disagree with the slices' (0x60)
    uint8_t tile_cols = 2;   // OVT_MOCK_PARTITIONS, AV1: the tile grid (frame header payload byte, see mock_push)
    uint8_t tile_rows = 1;
  };
  struct Out {
    std::unique_ptr<flatbuffers::FlatBufferBuilder> fbb;
    std::map<std::string, std::vector<uint8_t>> planes;  // blob_id → sample rows (valid until release())
  };
  std::deque<Frame> pending;          // completed frames not yet pulled
  std::map<const uint8_t*, Out> out;  // pulled, not yet released
  uint32_t requested_stages = 0;      // union of every pull() mask (#449)
};

namespace {

const ovt_AnalysisCaps kCaps = {
    sizeof(ovt_AnalysisCaps),
    static_cast<uint8_t>(OVT_MOCK_CODEC),
#ifdef OVT_MOCK_PLANES
    0x3U,  // plane_stages: Reconstruction, Prediction
#else
    0U,  // plane_stages: none
#endif
#ifdef OVT_MOCK_PRED
    OVT_GRID_QP | OVT_GRID_BITS_X8 | OVT_GRID_PRED,  // grid_fields
#else
    OVT_GRID_QP | OVT_GRID_BITS_X8,  // grid_fields
#endif
    0,  // has_symbol_accounting
    1,  // bit_exact: synthetic output is deterministic
    0,  // supports_threads
    OVT_MOCK_ID,
    OVT_MOCK_VERSION,
    "LGPL-2.1-or-later",
    "synthetic test plugin (core/tests/analysis/mock_plugin)",
};

const ovt_AnalysisCaps* mock_caps() noexcept {
  return &kCaps;
}

// codec_private is valid only during create(); the mock needs none of it. WI-4.215 AT3: when $OVT_MOCK_CREATE_LOG
// names a file, the bytes of the latest create() call are written there (an empty file for nullptr, 0).
ovt_status mock_create(const uint8_t* codec_private, size_t len, int /*threads*/, ovt_AnalysisDecoder** out) noexcept {
  if (const char* log = std::getenv("OVT_MOCK_CREATE_LOG"); log != nullptr) {  // NOLINT(concurrency-mt-unsafe)
    if (std::FILE* f = std::fopen(log, "wb"); f != nullptr) {
      if (codec_private != nullptr && len > 0) {
        std::fwrite(codec_private, 1, len, f);
      }
      std::fclose(f);
    }
  }
  *out = new (std::nothrow) ovt_AnalysisDecoder();
  return *out != nullptr ? OVT_OK : OVT_E_NOMEM;
}

void mock_destroy(ovt_AnalysisDecoder* dec) noexcept {
  delete dec;  // NOLINT(cppcoreguidelines-owning-memory): the ABI hands the instance over as a raw pointer
}

#ifdef OVT_MOCK_PARTITIONS
// Whether a pushed unit carries a slice: H.264 nal_unit_type 1, 2 (partition A) or 5; H.265 a VCL type (< 32) with
// nuh_layer_id 0. Other codecs: never (AV1 tiles are counted per frame).
bool slice_unit(const uint8_t* unit, size_t len) {
#if OVT_MOCK_CODEC == 1
  if (len < 1) {
    return false;
  }
  const unsigned type = unit[0] & 0x1FU;
  return type == 1 || type == 2 || type == 5;
#elif OVT_MOCK_CODEC == 2
  if (len < 2) {
    return false;
  }
  const unsigned type = (unit[0] >> 1U) & 0x3FU;
  const unsigned layer = ((unit[0] & 1U) << 5U) | (unit[1] >> 3U);
  return type < 32 && layer == 0;
#else
  (void)unit;
  (void)len;
  return false;
#endif
}
#endif

ovt_status mock_push(ovt_AnalysisDecoder* dec, const uint8_t* unit, size_t len, int32_t decode_index_hint,
                     int64_t pts) noexcept {
  if (len > 0 && unit[0] == 0xFF) {
    return OVT_E_CORRUPT;
  }
  try {
    if (dec->pending.empty() || dec->pending.back().decode_index != decode_index_hint) {
      ovt_AnalysisDecoder::Frame frame;
      frame.decode_index = decode_index_hint;
      frame.pts = pts;
      dec->pending.push_back(std::move(frame));
    }
    dec->pending.back().unit_sizes.push_back(len);
#ifdef OVT_MOCK_PARTITIONS
#if OVT_MOCK_CODEC == 3
    // Test convention (AV1): the first payload byte of the frame header (OBU_FRAME_HEADER or OBU_FRAME) gives the tile
    // grid, columns in the high nibble and rows in the low one; 0x0? keeps the default 2x1. The host pushes OBUs with
    // obu_has_size_field set, so the payload follows the header byte, the extension byte and the leb128 size.
    if (len >= 2 && (((unit[0] >> 3U) & 0x0FU) == 3 || ((unit[0] >> 3U) & 0x0FU) == 6)) {
      size_t pos = 1 + (((unit[0] & 0x04U) != 0) ? 1U : 0U);
      if ((unit[0] & 0x02U) != 0) {
        while (pos < len && (unit[pos] & 0x80U) != 0) {
          ++pos;
        }
        ++pos;
      }
      if (pos < len && (unit[pos] >> 4U) != 0) {
        dec->pending.back().tile_cols = static_cast<uint8_t>(unit[pos] >> 4U);
        dec->pending.back().tile_rows = static_cast<uint8_t>(unit[pos] & 0x0FU);
      }
    }
#endif
    if (slice_unit(unit, len)) {
      ++dec->pending.back().slices;
      // Test convention (H.265 only): a third byte 0x80 marks a dependent slice segment, the de265 plugin's
      // SliceSegment whose parent is the slice's independent segment (map_blocks.cpp partitions()).
      dec->pending.back().dependent.push_back(OVT_MOCK_CODEC == 2 && len >= 3 && unit[2] == 0x80);
      // Test convention (H.265 only): a third byte 0x40 marks a tiled picture: slice 0 holds two blocks, every other
      // slice one, and two parentless Tile partitions follow: tile 0 = slice 0, tile 1 = the other slices (de265 writes
      // tiles without a parent beside the slice segments, map_blocks.cpp partitions()).
      if (OVT_MOCK_CODEC == 2 && len >= 3 && (unit[2] & 0x40) != 0) {
        dec->pending.back().tiled = true;
        dec->pending.back().tiles_off = unit[2] == 0x60;  // the tiles claim one block more than the slices hold
      }
    }
#endif
  } catch (...) {
    return OVT_E_NOMEM;
  }
  return OVT_OK;
}

#ifdef OVT_MOCK_PLANES
constexpr uint32_t kPlanePadding = 16;
constexpr const char* kStageNames[] = {"recon", "pred"};  // NOLINT(*-avoid-c-arrays)
constexpr const char* kPlaneNames[] = {"y", "u", "v"};    // NOLINT(*-avoid-c-arrays)

// The luma size of the emitted planes: $OVT_MOCK_PLANE_SIZE ("<w>x<h>", both 1..16384) when set, else the grid's
// cells_w*4 × cells_h*4. Read at every call so a test can set it around one request.
struct LumaSize {
  uint32_t width = 0;
  uint32_t height = 0;
};
LumaSize luma_size(uint32_t cells_w, uint32_t cells_h) {
  const char* text = std::getenv("OVT_MOCK_PLANE_SIZE");  // NOLINT(concurrency-mt-unsafe): tests set it before the call
  if (text != nullptr) {
    char* end = nullptr;
    const unsigned long w = std::strtoul(text, &end, 10);  // NOLINT(google-runtime-int): strtoul's type
    if (end != text && *end == 'x') {
      const char* h_text = end + 1;                            // NOLINT(*-pro-bounds-pointer-arithmetic): past 'x'
      const unsigned long h = std::strtoul(h_text, &end, 10);  // NOLINT(google-runtime-int): strtoul's type
      if (end != h_text && *end == '\0' && w > 0 && h > 0 && w <= 16384 && h <= 16384) {
        return LumaSize{static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
      }
    }
  }
  return LumaSize{cells_w * 4, cells_h * 4};
}

// $OVT_MOCK_FLIP for this variant: the Reconstruction sample to xor with 0x10, or nullopt (WI-2.521d test hook).
struct Flip {
  int32_t decode_index = -1;
  uint32_t plane = 0;
  uint32_t x = 0;
  uint32_t y = 0;
};
std::optional<Flip> flip_sample() {
  const char* text = std::getenv("OVT_MOCK_FLIP");  // NOLINT(concurrency-mt-unsafe): tests set it before the call
  if (text == nullptr) {
    return std::nullopt;
  }
  const std::string_view spec(text);
  const std::size_t colon = spec.find(':');
  if (colon == std::string_view::npos || spec.substr(0, colon) != OVT_MOCK_ID) {
    return std::nullopt;
  }
  std::array<unsigned long, 4> v{};  // NOLINT(google-runtime-int): strtoul's type
  const char* p = text + colon + 1;  // NOLINT(*-pro-bounds-pointer-arithmetic): past the id
  bool every_frame = false;
  for (std::size_t i = 0; i < v.size(); ++i) {
    char* end = nullptr;
    if (i == 0 && *p == '*') {
      every_frame = true;
      end = const_cast<char*>(p) + 1;  // NOLINT(*-const-cast,*-pro-bounds-pointer-arithmetic): strtoul's contract
    } else {
      v.at(i) = std::strtoul(p, &end, 10);
    }
    if (end == p || (i + 1 < v.size() ? *end != ':' : *end != '\0')) {
      return std::nullopt;
    }
    p = end + 1;  // NOLINT(*-pro-bounds-pointer-arithmetic): past ':'
  }
  if (v[0] > static_cast<unsigned long>(INT32_MAX) || v[1] > 2) {  // NOLINT(google-runtime-int)
    return std::nullopt;
  }
  return Flip{every_frame ? -1 : static_cast<int32_t>(v[0]), static_cast<uint32_t>(v[1]), static_cast<uint32_t>(v[2]),
              static_cast<uint32_t>(v[3])};
}

// Appends the PlaneRefs of the requested stages to `refs` and their sample rows to `out.planes`.
void add_planes(flatbuffers::FlatBufferBuilder& fbb, const ovt_AnalysisDecoder::Frame& f, uint32_t cells_w,
                uint32_t cells_h, uint32_t stages, ovt_AnalysisDecoder::Out& out,
                std::vector<flatbuffers::Offset<ovt::fb::PlaneRef>>& refs) {
  const LumaSize luma = luma_size(cells_w, cells_h);
  const std::optional<Flip> flip = flip_sample();
  for (uint32_t stage = 0; stage < 2; ++stage) {
    if ((stages & (1U << stage)) == 0) {
      continue;
    }
    for (uint8_t plane = 0; plane < 3; ++plane) {
      const uint32_t w = plane == 0 ? luma.width : (luma.width + 1) / 2;
      const uint32_t h = plane == 0 ? luma.height : (luma.height + 1) / 2;
      const uint32_t stride = w + kPlanePadding;
      std::vector<uint8_t> rows(static_cast<std::size_t>(stride) * (h - 1) + w);
      for (uint32_t y = 0; y < h; ++y) {
        // sample(x, y) = (x + 2y + decode_index + 7 stage + 13 plane) & 0xFF: a per-row ramp the compiler vectorises.
        const uint32_t base = 2 * y + static_cast<uint32_t>(f.decode_index) + 7 * stage + 13 * plane;
        uint8_t* row = rows.data() + static_cast<std::size_t>(y) * stride;  // NOLINT(*-pro-bounds-pointer-arithmetic)
        for (uint32_t x = 0; x < w; ++x) {
          row[x] = static_cast<uint8_t>((x + base) & 0xFFU);  // NOLINT(*-pro-bounds-pointer-arithmetic)
        }
      }
      if (flip && stage == 0 && (flip->decode_index < 0 || flip->decode_index == f.decode_index) &&
          flip->plane == plane && flip->x < w && flip->y < h) {
        rows[static_cast<std::size_t>(flip->y) * stride + flip->x] ^= 0x10U;
      }
#ifdef OVT_MOCK_BAD_BLOB_ID
      const std::string id = std::string(kStageNames[stage]) + "-" + kPlaneNames[plane];
#else
      const std::string id = std::to_string(f.decode_index) + "/" + kStageNames[stage] + "/" + kPlaneNames[plane];
#endif
      refs.push_back(ovt::fb::CreatePlaneRef(fbb, static_cast<ovt::fb::PlaneStage>(stage), plane, w, h, stride, 8, 1,
                                             false, fbb.CreateString(id)));
      out.planes.emplace(id, std::move(rows));
    }
  }
}
#endif

#ifdef OVT_MOCK_REFS
flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<ovt::fb::RefSlot>>> build_refs(
    flatbuffers::FlatBufferBuilder& fbb) {
  const ovt::fb::FrameId none(-1, -1);
  std::vector<flatbuffers::Offset<ovt::fb::RefSlot>> refs;
  refs.reserve(8);
#if OVT_MOCK_CODEC == 3
  constexpr const char* kNames[] = {"INTRA",  "LAST",   "LAST2",   "LAST3",  // NOLINT(*-avoid-c-arrays)
                                    "GOLDEN", "BWDREF", "ALTREF2", "ALTREF"};
  for (uint8_t t = 0; t < 8; ++t) {
    // slot = ref_frame_idx[t - 1]: slots 0..5 for LAST..ALTREF2 and slot 7 for ALTREF; -1 for the INTRA placeholder.
    refs.push_back(ovt::fb::CreateRefSlot(fbb, t, &none, fbb.CreateString(kNames[t]), false, 0,
                                          static_cast<int8_t>(t == 0 ? -1 : (t == 7 ? 7 : t - 1))));
  }
#else
  constexpr const char* kNames[] = {"L0[0]", "L0[1]", "L1[0]", "S1:L0[0]"};  // NOLINT(*-avoid-c-arrays)
  // $OVT_MOCK_REF_DECODE="<plugin id>:<d0>,<d1>,<d2>,<d3>": the slots carry these decode indices with no display
  // index, as a plugin that resolves its own references does (the hm plugin; #1599 test hook).
  std::array<int32_t, 4> decode = {-1, -1, -1, -1};
  if (const char* text = std::getenv("OVT_MOCK_REF_DECODE"); text != nullptr) {  // NOLINT(concurrency-mt-unsafe)
    const std::string_view spec(text);
    const std::string_view prefix(OVT_MOCK_ID ":");
    if (spec.substr(0, prefix.size()) == prefix) {
      std::string rest(spec.substr(prefix.size()));
      std::replace(rest.begin(), rest.end(), ',', ' ');
      std::istringstream in(rest);
      for (int32_t& d : decode) {
        in >> d;
      }
    }
  }
  for (uint8_t i = 0; i < 4; ++i) {
    const ovt::fb::FrameId frame(decode[i], -1);
    refs.push_back(ovt::fb::CreateRefSlot(fbb, i, &frame, fbb.CreateString(kNames[i]), false, 0, -1));
  }
#endif
  return fbb.CreateVector(refs);
}
#endif

// OVT_MOCK_LAYERS=<layer_id>:<temporal_id> (#1841, read at every pull): the labels the plugin puts in FrameInfo.
void add_mock_layers(ovt::fb::FrameInfoBuilder& info) {
  const char* labels = std::getenv("OVT_MOCK_LAYERS");  // NOLINT(concurrency-mt-unsafe)
  if (labels == nullptr) {
    return;
  }
  char* end = nullptr;
  const unsigned long layer = std::strtoul(labels, &end, 10);  // NOLINT(google-runtime-int): strtoul's type
  if (*end == ':') {
    info.add_layer_id(static_cast<uint8_t>(layer));
    info.add_temporal_id(static_cast<uint8_t>(
        std::strtoul(end + 1, nullptr, 10)));  // NOLINT(*-pro-bounds-pointer-arithmetic,google-runtime-int)
  }
}

std::unique_ptr<flatbuffers::FlatBufferBuilder> build(const ovt_AnalysisDecoder::Frame& f,
                                                      [[maybe_unused]] uint32_t stages,
                                                      [[maybe_unused]] ovt_AnalysisDecoder::Out& out) {
  std::size_t total = 0;
  for (std::size_t s : f.unit_sizes) {
    total += s;
  }
  const auto cells_w = static_cast<uint32_t>(1 + (total % 16));
  const auto cells_h = static_cast<uint32_t>(f.unit_sizes.size());
  const std::size_t cells = static_cast<std::size_t>(cells_w) * cells_h;
  std::vector<int16_t> qp(cells);
  std::vector<uint32_t> bits(cells, static_cast<uint32_t>(total * 8 / cells));
  for (std::size_t i = 0; i < cells; ++i) {
    qp[i] = static_cast<int16_t>((total + i) % 52);
  }
  bits[0] += static_cast<uint32_t>(total * 8 % cells);

  auto fbb = std::make_unique<flatbuffers::FlatBufferBuilder>(1024);
#ifdef OVT_MOCK_PRED
  // OVT_MOCK_PRED (WI-2.524b): a pred grid for the `ovt stats --toolset` tests: cell i is PCM when
  // (decode_index + i) % 5 == 0, else Intra.
  std::vector<uint8_t> pred(cells);
  for (std::size_t i = 0; i < cells; ++i) {
    pred[i] = static_cast<uint8_t>((static_cast<std::size_t>(f.decode_index) + i) % 5 == 0 ? ovt::fb::PredKind::PCM
                                                                                           : ovt::fb::PredKind::Intra);
  }
  const auto pred_v = fbb->CreateVector(pred);
#endif
  const auto qp_v = fbb->CreateVector(qp);
  const auto bits_v = fbb->CreateVector(bits);
  ovt::fb::CellGridBuilder grid(*fbb);
  grid.add_cells_w(cells_w);
  grid.add_cells_h(cells_h);
  grid.add_qp(qp_v);
#ifdef OVT_MOCK_PRED
  grid.add_pred(pred_v);
#endif
  grid.add_bits_x8(bits_v);
  const auto grid_off = grid.Finish();

  const ovt::fb::FrameId id(f.decode_index, -1);
  const ovt::fb::Rect coded(0, 0, static_cast<int32_t>(cells_w * 4), static_cast<int32_t>(cells_h * 4));
  ovt::fb::FrameInfoBuilder info(*fbb);
  add_mock_layers(info);
  info.add_id(&id);
  info.add_pts(f.pts);
  info.add_coded_size(&coded);
  info.add_crop(&coded);
  info.add_chroma_format(1);  // WI-2.153: a record the validator accepts (V-002, V-023)
  info.add_bit_depth_luma(8);
  info.add_bit_depth_chroma(8);
  const auto info_off = info.Finish();

#ifdef OVT_MOCK_NONCANONICAL
  // A valid AvcMb that no object-API Pack would write: stored defaults, fields added smallest first.
  flatbuffers::FlatBufferBuilder ext_fbb(256);
  ext_fbb.ForceDefaults(true);
  const std::vector<int16_t> mv_x(16, static_cast<int16_t>(f.decode_index - 8));
  const auto mv_x_off = ext_fbb.CreateVector(mv_x);
  ovt::fb::AvcMbBuilder mb(ext_fbb);
  mb.add_mb_type_raw(255);  // the default, stored
  mb.add_QPY(static_cast<int8_t>(26 + f.decode_index % 10));
  mb.add_slice_index(1);
  mb.add_mb_addr(static_cast<uint32_t>(f.decode_index));
  mb.add_mvL0_x(mv_x_off);
  mb.add_bit_position_end(4096);
  ext_fbb.Finish(mb.Finish());
  const auto ext_type_off = fbb->CreateString("AvcMb");
  const auto ext_off = fbb->CreateVector(ext_fbb.GetBufferPointer(), ext_fbb.GetSize());
  ovt::fb::BitSpan span(8, 16);
  std::array<uint8_t, sizeof(ovt::fb::BitSpan)> dirty{};
  std::memcpy(dirty.data(), &span, dirty.size());
  dirty[12] = 0xDE;  // the four padding bytes after bit_length
  dirty[15] = 0xAD;
  std::memcpy(&span, dirty.data(), dirty.size());
  const auto diag_off = ovt::fb::CreateDiagnostic(*fbb, ovt::fb::Severity::Info, fbb->CreateString("ANA-MCK-0001"),
                                                  fbb->CreateString("mock: non-canonical record"), &span);
  const auto diagnostics_off = fbb->CreateVector(&diag_off, 1);
#endif
#ifdef OVT_MOCK_NONCANONICAL
  const uint32_t child_id = 1;
  const auto children_off = fbb->CreateVector(&child_id, 1);
#endif
  ovt::fb::BlockBuilder root(*fbb);  // blocks[0], the whole picture (V-004)
  root.add_id(0);
  root.add_parent(-1);
  root.add_kind(ovt::fb::BlockKind::Other);
  root.add_rect(&coded);
#ifdef OVT_MOCK_NONCANONICAL
  root.add_children(children_off);
#endif
  const auto root_off = root.Finish();
#ifdef OVT_MOCK_NONCANONICAL
  const ovt::fb::Rect mb_rect(0, 0, 16, 16);
  ovt::fb::BlockBuilder mb_block(*fbb);  // blocks[1]: one macroblock with the non-canonical ext
  mb_block.add_id(child_id);
  mb_block.add_parent(0);
  mb_block.add_kind(ovt::fb::BlockKind::MB);
  mb_block.add_rect(&mb_rect);
  mb_block.add_ext_type(ext_type_off);
  mb_block.add_ext(ext_off);
  const auto mb_off = mb_block.Finish();
  const std::array<flatbuffers::Offset<ovt::fb::Block>, 2> both{root_off, mb_off};
  const auto blocks_v = fbb->CreateVector(both.data(), both.size());
#else
  const auto blocks_v = fbb->CreateVector(&root_off, 1);
#endif

  const auto plugin_id = fbb->CreateString(kCaps.id);
  const auto plugin_version = fbb->CreateString(kCaps.version);
#ifdef OVT_MOCK_PARTITIONS
  std::vector<flatbuffers::Offset<ovt::fb::PartitionInfo>> parts;
#if OVT_MOCK_CODEC == 3
  // A grid of tiles (2x1 unless the frame header byte says otherwise), no TileGroup partition and no parent (aom
  // plugin, map_mi.cpp), in tile order with tile_row / tile_col.
  const int32_t tile_w = std::max<int32_t>(1, coded.w() / f.tile_cols);
  const int32_t tile_h = std::max<int32_t>(1, coded.h() / f.tile_rows);
  for (uint8_t tr = 0; tr < f.tile_rows; ++tr) {
    for (uint8_t tc = 0; tc < f.tile_cols; ++tc) {
      const bool last_c = tc + 1 == f.tile_cols;
      const bool last_r = tr + 1 == f.tile_rows;
      const ovt::fb::Rect rect(tc * tile_w, tr * tile_h, last_c ? coded.w() - tc * tile_w : tile_w,
                               last_r ? coded.h() - tr * tile_h : tile_h);
      ovt::fb::PartitionInfoBuilder p(*fbb);
      p.add_kind(ovt::fb::PartitionKind::Tile);
      p.add_index(static_cast<uint16_t>(tr * f.tile_cols + tc));
      p.add_rect(&rect);
      p.add_tile_row(tr);
      p.add_tile_col(tc);
      parts.push_back(p.Finish());
    }
  }
#else
  // One partition per slice unit, as the de265 plugin writes them: the independent segment is the Slice, a
  // dependent segment a SliceSegment whose parent is the last Slice (each segment is a VCL unit of its own).
  int16_t last_slice = -1;
  for (std::size_t k = 0; k < f.slices; ++k) {
    const bool dependent = k < f.dependent.size() && f.dependent[k] && last_slice >= 0;
    ovt::fb::PartitionInfoBuilder p(*fbb);
    p.add_kind(dependent ? ovt::fb::PartitionKind::SliceSegment : ovt::fb::PartitionKind::Slice);
    p.add_index(static_cast<uint16_t>(k));
    p.add_parent(dependent ? last_slice : int16_t{-1});
    p.add_rect(&coded);
    p.add_first_block_addr(static_cast<uint32_t>(k));
    p.add_block_count(f.tiled && k == 0 ? 2 : 1);
    parts.push_back(p.Finish());
    if (!dependent) {
      last_slice = static_cast<int16_t>(k);
    }
  }
  if (f.tiled) {
    // Tile 0 = slice 0 whole; tile 1 = the remaining slices (one slice with two slices in the frame, two with three).
    const int32_t half = coded.w() / 2;
    const std::array<ovt::fb::Rect, 2> tile_rects{ovt::fb::Rect(0, 0, half, coded.h()),
                                                  ovt::fb::Rect(half, 0, coded.w() - half, coded.h())};
    for (std::size_t k = 0; k < tile_rects.size(); ++k) {
      ovt::fb::PartitionInfoBuilder p(*fbb);
      p.add_kind(ovt::fb::PartitionKind::Tile);
      p.add_index(static_cast<uint16_t>(f.slices + k));
      p.add_parent(-1);
      p.add_rect(&tile_rects[k]);
      p.add_first_block_addr(static_cast<uint32_t>(k * 2));
      p.add_block_count(k == 0 ? 2U : static_cast<uint32_t>(f.slices - 1 + (f.tiles_off ? 1 : 0)));
      p.add_tile_col(static_cast<uint16_t>(k));
      parts.push_back(p.Finish());
    }
  }
#endif
  const auto partitions_off = fbb->CreateVector(parts);
#endif
#ifdef OVT_MOCK_PLANES
  std::vector<flatbuffers::Offset<ovt::fb::PlaneRef>> plane_refs;
  add_planes(*fbb, f, cells_w, cells_h, stages, out, plane_refs);
  const auto planes_off = fbb->CreateVector(plane_refs);
#endif
#ifdef OVT_MOCK_REFS
  const auto refs_off = build_refs(*fbb);
#endif
  ovt::fb::FrameAnalysisBuilder fa(*fbb);
  fa.add_schema_version(1);
  fa.add_plugin_id(plugin_id);
  fa.add_plugin_version(plugin_version);
  fa.add_frame(info_off);
  fa.add_grid(grid_off);
  fa.add_blocks(blocks_v);
#ifdef OVT_MOCK_PARTITIONS
  fa.add_partitions(partitions_off);
#endif
#ifdef OVT_MOCK_PLANES
  fa.add_planes(planes_off);
#endif
#ifdef OVT_MOCK_REFS
  fa.add_refs(refs_off);
#endif
#ifdef OVT_MOCK_NONCANONICAL
  fa.add_diagnostics(diagnostics_off);
#endif
  ovt::fb::FinishFrameAnalysisBuffer(*fbb, fa.Finish());
  return fbb;
}

ovt_status mock_pull(ovt_AnalysisDecoder* dec, uint32_t plane_stage_mask, ovt_Buffer* out_fb) noexcept {
  *out_fb = ovt_Buffer{nullptr, 0};
  dec->requested_stages |= plane_stage_mask;
  if (dec->pending.empty()) {
    return OVT_OK;
  }
  try {
    ovt_AnalysisDecoder::Out out;
    out.fbb = build(dec->pending.front(), dec->requested_stages & kCaps.plane_stages, out);
    dec->pending.pop_front();
    *out_fb = ovt_Buffer{out.fbb->GetBufferPointer(), out.fbb->GetSize()};
    dec->out.emplace(out_fb->data, std::move(out));
  } catch (...) {
    return OVT_E_NOMEM;
  }
  return OVT_OK;
}

ovt_status mock_plane(ovt_AnalysisDecoder* dec, const char* blob_id, const uint8_t** data, size_t* size) noexcept {
  *data = nullptr;
  *size = 0;
  for (const auto& [ptr, out] : dec->out) {
    if (const auto it = out.planes.find(blob_id); it != out.planes.end()) {
      *data = it->second.data();
      *size = it->second.size();  // stride × (height − 1) + width × sample_bytes (WI-2.158 step 4)
      return OVT_OK;
    }
  }
  return OVT_E_INVALID_ARG;  // not a plane of a pulled, unreleased frame (none at all without OVT_MOCK_PLANES)
}

void mock_release(ovt_AnalysisDecoder* dec, ovt_Buffer fb) noexcept {
  dec->out.erase(fb.data);
}

[[maybe_unused]] ovt_status mock_flush(ovt_AnalysisDecoder* /*dec*/) noexcept {
  return OVT_OK;  // no frame delay: nothing is held back
}

const ovt_AnalysisDecoderApi kApi = {
    static_cast<uint32_t>(OVT_MOCK_API_SIZE),
    OVT_MOCK_ABI_VERSION,
    mock_caps,
    mock_create,
    mock_destroy,
    mock_push,
    mock_pull,
    mock_plane,
    mock_release,
#ifdef OVT_MOCK_NULL_FLUSH
    nullptr,
#else
    mock_flush,
#endif
};

}  // namespace

extern "C" OVT_PLUGIN_EXPORT const ovt_AnalysisDecoderApi* ovt_analysis_decoder_v1(void) {
  return &kApi;
}

#ifdef OVT_MOCK_PLAYBACK
#ifndef OVT_MOCK_PLAYBACK_ABI_VERSION
#define OVT_MOCK_PLAYBACK_ABI_VERSION OVT_PLAYBACK_ABI_VERSION
#endif
#ifndef OVT_MOCK_PLAYBACK_API_SIZE
#define OVT_MOCK_PLAYBACK_API_SIZE sizeof(ovt_PlaybackDecoderApi)
#endif
struct ovt_PlaybackDecoder {};

namespace {

const char* mock_pb_describe() noexcept {
  return "mock playback " OVT_MOCK_VERSION;
}
int mock_pb_supports(uint8_t /*codec*/) noexcept {
  return 0;
}
ovt_status mock_pb_open(const ovt_PlaybackOpen* open, ovt_PlaybackDecoder** out) noexcept {
  if (out == nullptr || open == nullptr || open->struct_size < sizeof(ovt_PlaybackOpen)) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  return OVT_E_UNSUPPORTED;  // no codec is supported; the host falls back to its builtin table
}
void mock_pb_close(ovt_PlaybackDecoder* /*dec*/) noexcept {}
const char* mock_pb_info(const ovt_PlaybackDecoder* /*dec*/) noexcept {
  return "mock / none";
}
int mock_pb_is_hardware(const ovt_PlaybackDecoder* /*dec*/) noexcept {
  return 0;
}
ovt_status mock_pb_push(ovt_PlaybackDecoder* /*dec*/, const uint8_t* /*data*/, size_t /*size*/, int64_t /*pts*/,
                        int64_t /*dts*/, int64_t /*opaque*/, uint32_t /*flags*/) noexcept {
  return OVT_E_INVALID_ARG;
}
ovt_status mock_pb_flush_or_reset(ovt_PlaybackDecoder* /*dec*/) noexcept {
  return OVT_E_INVALID_ARG;
}
ovt_status mock_pb_next(ovt_PlaybackDecoder* /*dec*/, ovt_PlaybackFrame* /*out*/) noexcept {
  return OVT_E_INVALID_ARG;
}
void mock_pb_frame_release(void* /*ref*/) noexcept {}

const ovt_PlaybackDecoderApi kPlaybackApi = {
    static_cast<uint32_t>(OVT_MOCK_PLAYBACK_API_SIZE),
    OVT_MOCK_PLAYBACK_ABI_VERSION,
    mock_pb_describe,
    mock_pb_supports,
    mock_pb_open,
    mock_pb_close,
    mock_pb_info,
    mock_pb_is_hardware,
    mock_pb_push,
    mock_pb_flush_or_reset,
    mock_pb_flush_or_reset,
    mock_pb_next,
    mock_pb_frame_release,
    0,  // caps: the mock cannot disable film grain (WI-1.507d)
};

}  // namespace

extern "C" OVT_PLUGIN_EXPORT const ovt_PlaybackDecoderApi* ovt_playback_decoder_v1(void) {
  return &kPlaybackApi;
}
#endif  // OVT_MOCK_PLAYBACK

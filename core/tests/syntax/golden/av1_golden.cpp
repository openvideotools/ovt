// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Header-parser golden suite, AV1 (chapter 14 §14.4.1, §14.4.2, WI-1.572 part c): the temporal units of a corpus file
// as tools/goldens/gen_av1.py gives them to the oracles, and the whole-stream walk with OVT's AV1 parsers.

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/obu.hpp"
#include "demux/demuxer.h"
#include "index/av1_slots.h"
#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/syntax/av1/frame_header.hpp"
#include "ovt/cxx/syntax/av1/metadata.hpp"
#include "ovt/cxx/syntax/av1/obu_header.hpp"
#include "ovt/cxx/syntax/av1/sequence_header.hpp"
#include "ovt/cxx/syntax/av1/tile_list.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "syntax_golden.h"
#include "unit_tree.h"

namespace ovt::test::syntax_golden {

namespace {

namespace av1 = ovt::syntax::av1;
namespace oc = ovt::container;

constexpr size_t kIvfHeader = 32;
constexpr size_t kIvfFrameHeader = 12;
// A temporal delimiter OBU in Section 5 form: obu_type 2, obu_has_size_field 1, obu_size 0.
constexpr std::array<uint8_t, 2> kTemporalDelimiter = {0x12, 0x00};

uint32_t le32(std::span<const uint8_t> d, size_t pos) {
  return uint32_t{d[pos]} | (uint32_t{d[pos + 1]} << 8U) | (uint32_t{d[pos + 2]} << 16U) |
         (uint32_t{d[pos + 3]} << 24U);
}

bool full(const std::vector<std::vector<uint8_t>>& tus, unsigned limit) {
  return limit != 0 && tus.size() >= limit;
}

// gen_av1.py ivf_frames(): every complete frame record after the 32-byte file header.
std::vector<std::vector<uint8_t>> ivf_units(std::span<const uint8_t> data, unsigned limit) {
  std::vector<std::vector<uint8_t>> out;
  size_t pos = kIvfHeader;
  while (pos + kIvfFrameHeader <= data.size() && !full(out, limit)) {
    const size_t size = le32(data, pos);
    if (size > data.size() - pos - kIvfFrameHeader) {
      break;
    }
    const auto frame = data.subspan(pos + kIvfFrameHeader, size);
    out.emplace_back(frame.begin(), frame.end());
    pos += kIvfFrameHeader + size;
  }
  return out;
}

// A raw OBU file (Section 5 or Annex B) through the container walk; Annex B OBUs are re-framed to Section 5.
std::vector<std::vector<uint8_t>> obu_file_units(std::span<const uint8_t> data, oc::ObuFraming framing,
                                                 unsigned limit) {
  std::vector<std::vector<uint8_t>> out;
  std::vector<uint8_t> current;
  std::vector<uint8_t> reframed;
  oc::ObuVisitor visitor;
  visitor.on_obu = [&](const oc::ObuNode& n) {
    const auto obu = data.subspan(n.file_span.offset, n.file_span.length);
    if (framing == oc::ObuFraming::AnnexB) {
      if (!oc::reframe_annexb_obu(obu, reframed)) {
        throw std::runtime_error("cannot re-frame an Annex B OBU");
      }
      current.insert(current.end(), reframed.begin(), reframed.end());
    } else {
      current.insert(current.end(), obu.begin(), obu.end());
    }
  };
  visitor.on_temporal_unit = [&](const oc::TemporalUnitNode&) {
    if (!full(out, limit)) {
      out.push_back(std::move(current));
    }
    current.clear();
  };
  (void)oc::obu_walk(data, 0, framing, visitor);
  return out;
}

// The first OBU's obu_type, or 0xFF.
uint8_t first_obu_type(std::span<const uint8_t> tu) {
  return tu.empty() ? uint8_t{0xFF} : static_cast<uint8_t>((tu[0] >> 3U) & 0x0FU);
}

// The AV1 track of a container: one temporal unit per packet.
std::vector<std::vector<uint8_t>> container_units(const std::filesystem::path& path, unsigned limit) {
  std::shared_ptr<ovt::io::RandomAccessFile> file = ovt::io::RandomAccessFile::open(path.string());
  auto opened = ovt::demux::Demuxer::open(file, "");
  if (!opened) {
    throw std::runtime_error("cannot open " + path.string() + ": " + opened.message());
  }
  auto& demuxer = *opened.value();
  const auto& streams = demuxer.streams();
  const auto video = std::find_if(streams.begin(), streams.end(), [](const ovt::demux::StreamInfo& s) {
    return s.codec == ovt::fb::Codec::AV1 && s.media_type == AVMEDIA_TYPE_VIDEO;
  });
  if (video == streams.end()) {
    throw std::runtime_error("no AV1 track in " + path.string());
  }
  const int stream = video->avstream_index;
  demuxer.select_streams(std::span<const int>(&stream, 1));
  std::vector<std::vector<uint8_t>> out;
  while (!full(out, limit)) {
    auto r = demuxer.read_packet();
    if (!r) {
      throw std::runtime_error("read_packet: " + r.message());
    }
    if (!r.value()) {
      break;
    }
    const auto data = r.value()->data;
    std::vector<uint8_t> tu;
    if (first_obu_type(data) != oc::kObuTemporalDelimiter) {
      tu.assign(kTemporalDelimiter.begin(), kTemporalDelimiter.end());
    }
    tu.insert(tu.end(), data.begin(), data.end());
    out.push_back(std::move(tu));
  }
  return out;
}

// The OBUs of one Section 5 temporal unit (each with obu_has_size_field = 1, as every unit av1_temporal_units()
// returns has; an OBU without it runs to the end of the unit).
std::vector<std::span<const uint8_t>> section5_obus(std::span<const uint8_t> tu) {
  std::vector<std::span<const uint8_t>> out;
  size_t pos = 0;
  while (pos < tu.size()) {
    const auto rest = tu.subspan(pos);
    const oc::ObuHeader h = oc::parse_obu_header(rest);
    if (rest.size() < h.header_bytes) {
      throw std::runtime_error("truncated OBU header");
    }
    size_t length = rest.size();
    if (h.has_size_field) {
      const oc::Leb128 size = oc::read_leb128(rest.subspan(h.header_bytes));
      if (size.status != oc::LebStatus::Ok || size.value > rest.size() - h.header_bytes - size.bytes) {
        throw std::runtime_error("bad obu_size");
      }
      length = h.header_bytes + size.bytes + static_cast<size_t>(size.value);
    }
    out.push_back(rest.first(length));
    pos += length;
  }
  return out;
}

using Derived = std::map<std::string, std::vector<int64_t>>;

template <class Range>
std::vector<int64_t> ints(const Range& r) {
  std::vector<int64_t> out;
  out.reserve(std::size(r));
  for (const auto& v : r) {
    out.push_back(static_cast<int64_t>(v));
  }
  return out;
}

// GStreamer's GstAV1SequenceHeaderOBU values that OVT infers or derives rather than reads (chapter 14 §14.4.2: the
// golden holds them, the tree does not carry them as coded elements).
void add_sequence_derived(const av1::SequenceHeader& seq, Derived& d) {
  const av1::ColorConfig& cc = seq.color_config;
  d["color_primaries"] = {cc.color_primaries};
  d["transfer_characteristics"] = {cc.transfer_characteristics};
  d["matrix_coefficients"] = {cc.matrix_coefficients};
  d["subsampling_x"] = {cc.subsampling_x ? 1 : 0};
  d["subsampling_y"] = {cc.subsampling_y ? 1 : 0};
  d["seq_force_screen_content_tools"] = {seq.seq_force_screen_content_tools};
  d["seq_force_integer_mv"] = {seq.seq_force_integer_mv};
  std::vector<int64_t> idc;
  std::vector<int64_t> delay;
  for (const av1::OperatingPoint& op : seq.operating_points) {
    idc.push_back(op.operating_point_idc);
    // AV1 §6.4.1: initial_display_delay_minus_1 is BUFFER_POOL_MAX_SIZE - 1 when it is not coded.
    delay.push_back(op.initial_display_delay_present_for_this_op ? op.initial_display_delay_minus_1 : 9);
  }
  d["idc"] = idc;
  d["initial_display_delay_minus_1"] = delay;
}

// GStreamer's global-motion members: gm_params, then is_global / is_rot_zoom / is_translation / gm_type.
void add_global_motion_derived(const av1::FrameHeader& fh, Derived& d) {
  const auto flag = [](bool b) { return int64_t{b ? 1 : 0}; };
  // gm_params[8][6] of global_motion_params (row INTRA_FRAME zero, as GStreamer leaves it), then the 48 values of
  // ref_global_motion_params.
  std::vector<int64_t> gm;
  for (size_t ref = 0; ref < fh.state.gm_params.size(); ++ref) {
    for (const int32_t v : fh.state.gm_params[ref]) {
      gm.push_back(ref == 0 ? 0 : v);
    }
  }
  gm.resize(gm.size() * 2, 0);
  d["gm_params"] = gm;
  // is_global / is_rot_zoom / is_translation / gm_type per reference, entry 0 (INTRA_FRAME) IDENTITY.
  std::vector<int64_t> is_global;
  std::vector<int64_t> is_rot_zoom;
  std::vector<int64_t> is_translation;
  std::vector<int64_t> gm_type;
  for (size_t ref = 0; ref < fh.global_motion_params.GmType.size(); ++ref) {
    const auto t = ref == 0 ? av1::GlobalMotionType::Identity : fh.global_motion_params.GmType[ref];
    is_global.push_back(flag(t != av1::GlobalMotionType::Identity));
    is_rot_zoom.push_back(flag(t == av1::GlobalMotionType::RotZoom));
    is_translation.push_back(flag(t == av1::GlobalMotionType::Translation));
    gm_type.push_back(static_cast<int64_t>(t));
  }
  d["is_global"] = is_global;
  d["is_rot_zoom"] = is_rot_zoom;
  d["is_translation"] = is_translation;
  d["gm_type"] = gm_type;
}

void add_increment_tile_rows_derived(const av1::TileInfo& ti, Derived& d) {
  // GStreamer keeps one increment_tile_rows_log2 member (it has none for columns): the last bit of the unary run
  // (AV1 §5.9.15), 0 when the run stopped below maxLog2TileRows, 1 when it reached it; no bit is read when
  // minLog2TileRows equals maxLog2TileRows.
  if (ti.uniform_tile_spacing_flag) {
    const int64_t min_log2_tile_rows = std::max<int64_t>(int64_t{ti.minLog2Tiles} - ti.TileColsLog2, 0);
    if (ti.TileRowsLog2 < ti.maxLog2TileRows) {
      d["increment_tile_rows_log2"] = {0};
    } else if (ti.TileRowsLog2 > min_log2_tile_rows) {
      d["increment_tile_rows_log2"] = {1};
    }
  }
}

// GstAV1FrameHeaderOBU values OVT infers or derives (sizes, tile layout, inferred flags, filter tables after the
// defaults and the loads of AV1 §7.20 / §7.21).
void add_frame_derived(const av1::FrameHeader& fh, Derived& d) {
  const auto flag = [](bool b) { return int64_t{b ? 1 : 0}; };
  d["error_resilient_mode"] = {flag(fh.error_resilient_mode)};
  d["force_integer_mv"] = {flag(fh.force_integer_mv)};
  d["primary_ref_frame"] = {fh.primary_ref_frame};
  d["refresh_frame_flags"] = {fh.refresh_frame_flags};
  d["ref_frame_idx"] = ints(fh.ref_frame_idx);
  d["last_frame_idx"] = {fh.frame_refs_short_signaling ? int64_t{fh.last_frame_idx} : -1};
  d["gold_frame_idx"] = {fh.frame_refs_short_signaling ? int64_t{fh.gold_frame_idx} : -1};
  d["frame_width"] = {fh.frame_size.FrameWidth};
  d["frame_height"] = {fh.frame_size.FrameHeight};
  d["upscaled_width"] = {fh.frame_size.UpscaledWidth};
  d["render_width"] = {fh.render_size.RenderWidth};
  d["render_height"] = {fh.render_size.RenderHeight};

  const av1::TileInfo& ti = fh.tile_info;
  d["tile_cols"] = {ti.TileCols};
  d["tile_rows"] = {ti.TileRows};
  d["tile_cols_log2"] = {ti.TileColsLog2};
  d["tile_rows_log2"] = {ti.TileRowsLog2};
  d["mi_col_starts"] = ints(ti.MiColStarts);
  add_increment_tile_rows_derived(ti, d);
  d["mi_row_starts"] = ints(ti.MiRowStarts);
  // GStreamer stores TileSizeBytes only when tile_size_bytes_minus_1 is coded (more than one tile), 0 otherwise.
  d["tile_size_bytes"] = {ti.TileColsLog2 > 0 || ti.TileRowsLog2 > 0 ? ti.TileSizeBytes : 0};
  // The tile sizes in superblocks (AV1 §5.9.15: MiColStarts[i] = startSb << sbShift), also for uniform spacing.
  const auto sbs_minus_1 = [&ti](const std::vector<uint32_t>& starts) {
    std::vector<int64_t> out;
    const uint32_t sb = 1U << ti.sbShift;
    for (size_t i = 0; i + 1 < starts.size(); ++i) {
      out.push_back(static_cast<int64_t>((starts[i + 1] - starts[i] + sb - 1) / sb) - 1);
    }
    return out;
  };
  d["width_in_sbs_minus_1"] = sbs_minus_1(ti.MiColStarts);
  d["height_in_sbs_minus_1"] = sbs_minus_1(ti.MiRowStarts);

  const av1::LoopFilterParams& lf = fh.loop_filter_params;
  d["loop_filter_ref_deltas"] = ints(lf.loop_filter_ref_deltas);
  d["loop_filter_mode_deltas"] = ints(lf.loop_filter_mode_deltas);
  // Not coded (CodedLossless or allow_intrabc): GStreamer keeps loop_filter_delta_enabled = 1 with the default
  // deltas of AV1 §5.9.11.
  d["loop_filter_delta_enabled"] = {lf.coded ? flag(lf.loop_filter_delta_enabled) : 1};
  d["loop_filter_level"] = ints(lf.loop_filter_level);

  const av1::CdefParams& cdef = fh.cdef_params;
  d["cdef_damping"] = {cdef.CdefDamping};
  const auto sec = [](const std::array<uint8_t, 8>& a) {  // AV1 §6.10.14: a coded 3 means 4
    std::vector<int64_t> out;
    out.reserve(a.size());
    for (const uint8_t v : a) {
      out.push_back(v == 3 ? 4 : v);
    }
    return out;
  };
  d["cdef_y_pri_strength"] = ints(cdef.cdef_y_pri_strength);
  d["cdef_uv_pri_strength"] = ints(cdef.cdef_uv_pri_strength);
  d["cdef_y_sec_strength"] = sec(cdef.cdef_y_sec_strength);
  d["cdef_uv_sec_strength"] = sec(cdef.cdef_uv_sec_strength);

  const av1::LrParams& lr = fh.lr_params;
  d["lr_unit_shift"] = {lr.lr_unit_shift};
  d["loop_restoration_size"] = lr.UsesLr ? ints(lr.LoopRestorationSize) : std::vector<int64_t>{0, 0, 0};
  d["frame_restoration_type"] = ints(lr.FrameRestorationType);
  d["uses_lr"] = {flag(lr.UsesLr)};

  d["interpolation_filter"] = {static_cast<int64_t>(fh.interpolation_filter)};
  d["showable_frame"] = {flag(fh.showable_frame)};

  add_global_motion_derived(fh, d);

  d["update_grain"] = {flag(fh.state.film_grain_params.update_grain)};
}

// A show_existing_frame header: GStreamer fills the frame header from the loaded frame (AV1 §7.21).
void add_show_existing_derived(const av1::FrameState& s, Derived& d) {
  // GStreamer leaves the reference indices unset (-1) on a shown existing frame.
  d["ref_frame_idx"] = std::vector<int64_t>(7, -1);
  d["last_frame_idx"] = {-1};
  d["gold_frame_idx"] = {-1};
  d["frame_type"] = {static_cast<int64_t>(s.frame_type)};
  d["frame_width"] = {s.FrameWidth};
  d["frame_height"] = {s.FrameHeight};
  d["upscaled_width"] = {s.UpscaledWidth};
  d["render_width"] = {s.RenderWidth};
  d["render_height"] = {s.RenderHeight};
  const av1::FilmGrainParams& fg = s.film_grain_params;
  const auto flag = [](bool b) { return int64_t{b ? 1 : 0}; };
  d["apply_grain"] = {flag(fg.apply_grain)};
  d["grain_seed"] = {fg.grain_seed};
  d["update_grain"] = {flag(fg.update_grain)};
  d["num_y_points"] = {fg.num_y_points};
  d["point_y_value"] = ints(fg.point_y_value);
  d["point_y_scaling"] = ints(fg.point_y_scaling);
  d["chroma_scaling_from_luma"] = {flag(fg.chroma_scaling_from_luma)};
  d["num_cb_points"] = {fg.num_cb_points};
  d["point_cb_value"] = ints(fg.point_cb_value);
  d["point_cb_scaling"] = ints(fg.point_cb_scaling);
  d["num_cr_points"] = {fg.num_cr_points};
  d["point_cr_value"] = ints(fg.point_cr_value);
  d["point_cr_scaling"] = ints(fg.point_cr_scaling);
  d["grain_scaling_minus_8"] = {fg.grain_scaling_minus_8};
  d["ar_coeff_lag"] = {fg.ar_coeff_lag};
  d["ar_coeffs_y_plus_128"] = ints(fg.ar_coeffs_y_plus_128);
  d["ar_coeffs_cb_plus_128"] = ints(fg.ar_coeffs_cb_plus_128);
  d["ar_coeffs_cr_plus_128"] = ints(fg.ar_coeffs_cr_plus_128);
  d["ar_coeff_shift_minus_6"] = {fg.ar_coeff_shift_minus_6};
  d["grain_scale_shift"] = {fg.grain_scale_shift};
  d["cb_mult"] = {fg.cb_mult};
  d["cb_luma_mult"] = {fg.cb_luma_mult};
  d["cb_offset"] = {fg.cb_offset};
  d["cr_mult"] = {fg.cr_mult};
  d["cr_luma_mult"] = {fg.cr_luma_mult};
  d["cr_offset"] = {fg.cr_offset};
  d["overlap_flag"] = {flag(fg.overlap_flag)};
  d["clip_to_restricted_range"] = {flag(fg.clip_to_restricted_range)};
}

// `origin_bytes`: the OBU header and obu_size field, which OVT's byte offsets count and GStreamer's do not.
void add_tile_group_derived(const av1::TileGroup& tg, uint32_t num_tiles, uint64_t origin_bytes, Derived& d) {
  d["num_tiles"] = {num_tiles};
  // tg_start / tg_end are 0 and NumTiles - 1 when tile_start_and_end_present_flag is 0 (AV1 §5.11.1); GStreamer
  // stores them either way.
  d["tg_start"] = {tg.tg_start};
  d["tg_end"] = {tg.tg_end};
  std::vector<int64_t> offset(num_tiles, 0);
  std::vector<int64_t> size(num_tiles, 0);
  std::vector<int64_t> row(num_tiles, 0);
  std::vector<int64_t> col(num_tiles, 0);
  std::vector<int64_t> row_start(num_tiles, 0);
  std::vector<int64_t> row_end(num_tiles, 0);
  std::vector<int64_t> col_start(num_tiles, 0);
  std::vector<int64_t> col_end(num_tiles, 0);
  for (const av1::TileGroupTile& t : tg.tiles) {
    if (t.TileNum >= num_tiles) {
      continue;
    }
    offset[t.TileNum] = static_cast<int64_t>(t.byte_offset - origin_bytes);
    size[t.TileNum] = static_cast<int64_t>(t.tileSize);
    row[t.TileNum] = t.tileRow;
    col[t.TileNum] = t.tileCol;
    row_start[t.TileNum] = t.MiRowStart;
    row_end[t.TileNum] = t.MiRowEnd;
    col_start[t.TileNum] = t.MiColStart;
    col_end[t.TileNum] = t.MiColEnd;
  }
  d["tile_offset"] = offset;
  d["tile_size"] = size;
  d["tile_row"] = row;
  d["tile_col"] = col;
  d["mi_row_start"] = row_start;
  d["mi_row_end"] = row_end;
  d["mi_col_start"] = col_start;
  d["mi_col_end"] = col_end;
}

// The stream state the walk keeps between OBUs, as the index's Av1Dispatch keeps it (core/src/index/av1_units.cpp).
class Av1Walk {
 public:
  void obu(std::span<const uint8_t> bytes, ParsedUnit& unit) {
    unit_ = &unit;
    BitReader br(bytes);
    ovt::syntax::SyntaxBuilder b(br);
    try {
      const av1::ObuHeader h = av1::parse_obu_header(br, b);
      unit.type = h.obu_type;
      unit.origin_bits = h.header_bits;
      payload(br, b, h);
    } catch (const ovt::ParseError& e) {
      unit.parse_error = true;
      unit.diagnostics.push_back({e.code, "Error", e.bit_offset, 0});
    }
    finish_unit(b, unit, "open_bitstream_unit");
  }

 private:
  void payload(BitReader& br, ovt::syntax::SyntaxBuilder& b, const av1::ObuHeader& h) {
    switch (h.type()) {
      case av1::ObuType::SequenceHeader:
        seq_ = av1::parse_sequence_header(br, b);
        add_sequence_derived(*seq_, unit_->derived);
        slots_.set_sequence(seq_->enable_order_hint, seq_->OrderHintBits);
        break;
      case av1::ObuType::TemporalDelimiter:
        av1::parse_temporal_delimiter(br, b);
        break;
      case av1::ObuType::Metadata:
        (void)av1::parse_metadata(br, b);
        break;
      case av1::ObuType::Padding:
        (void)av1::parse_padding(br, b);
        break;
      case av1::ObuType::TileList:
        (void)av1::parse_tile_list(br, b);
        break;
      case av1::ObuType::Frame:
        if (seq_) {
          av1::FrameObu fo = av1::parse_frame_obu(br, b, h, *seq_, slots_.state());
          note_frame_header(fo.frame_header);
          if (!fo.tile_group.tiles.empty()) {
            add_tile_group_derived(fo.tile_group, fo.frame_header.tile_info.NumTiles, unit_->origin_bits / 8,
                                   unit_->derived);
          }
          const bool complete =
              fo.frame_header.show_existing_frame ||
              (!fo.tile_group.tiles.empty() && fo.tile_group.tg_end + 1U >= fo.frame_header.tile_info.NumTiles);
          open_ = std::move(fo.frame_header);
          if (complete) {
            close_frame();
          }
        }
        break;
      case av1::ObuType::FrameHeader:
        if (seq_) {
          open_ = av1::parse_frame_header(br, b, h, *seq_, slots_.state(), false);
          note_frame_header(*open_);
          if (open_->show_existing_frame) {
            close_frame();
          }
        }
        break;
      case av1::ObuType::RedundantFrameHeader:
        if (seq_) {
          note_frame_header(av1::parse_frame_header(br, b, h, *seq_, slots_.state(), true));
        }
        break;
      case av1::ObuType::TileGroup:
        if (open_) {
          const av1::TileGroup tg =
              av1::parse_tile_group_obu(br, b, open_->tile_info, static_cast<uint32_t>(br.bits_left() / 8));
          add_tile_group_derived(tg, open_->tile_info.NumTiles, unit_->origin_bits / 8, unit_->derived);
          if (tg.tg_end + 1U >= open_->tile_info.NumTiles) {
            close_frame();
          }
        }
        break;
      default:
        break;  // reserved types stay opaque
    }
  }

  // The reference update of the frame that just ended (AV1 §7.20 / §7.21), through the index's slot model.
  void close_frame() {
    const av1::FrameHeader& fh = *open_;
    ovt::index::Av1FrameHeaderValues v;
    v.show_existing_frame = fh.show_existing_frame;
    v.frame_to_show_map_idx = fh.frame_to_show_map_idx;
    v.show_frame = fh.show_frame;
    v.refresh_frame_flags = fh.refresh_frame_flags;
    v.ref_frame_idx = fh.ref_frame_idx;
    v.base_q_idx = fh.quantization_params.base_q_idx;
    v.state = fh.state;
    (void)slots_.step(v, decode_index_++);
    open_.reset();
  }

  // The values av1_adapt_ovt() needs from a frame header.
  void note_frame_header(const av1::FrameHeader& fh) {
    if (seq_ == std::nullopt) {
      return;
    }
    if (fh.show_existing_frame) {
      av1::FrameState loaded;
      if (av1::reference_frame_loading(slots_.state(), fh.frame_to_show_map_idx, loaded)) {
        add_show_existing_derived(loaded, unit_->derived);
      }
      return;
    }
    unit_->derived["trace.tile_cols_log2"] = {fh.tile_info.TileColsLog2};
    unit_->derived["trace.tile_rows_log2"] = {fh.tile_info.TileRowsLog2};
    unit_->derived["trace.use_128x128_superblock"] = {seq_->use_128x128_superblock ? 1 : 0};
    add_frame_derived(fh, unit_->derived);
  }

  ParsedUnit* unit_ = nullptr;
  ovt::index::Av1SlotModel slots_;
  std::optional<av1::SequenceHeader> seq_;
  std::optional<av1::FrameHeader> open_;  // the frame whose tile groups are still to come
  int64_t decode_index_ = 0;
};

}  // namespace

std::vector<std::vector<uint8_t>> av1_temporal_units(const std::filesystem::path& path, unsigned temporal_units) {
  const std::string text = read_text(path);
  const std::span<const uint8_t> data(reinterpret_cast<const uint8_t*>(text.data()),  // NOLINT: byte view of the text
                                      text.size());
  if (data.size() >= kIvfHeader && data[0] == 'D' && data[1] == 'K' && data[2] == 'I' && data[3] == 'F') {
    return ivf_units(data, temporal_units);
  }
  constexpr size_t kProbe = 65536;
  const oc::ObuDetectResult detected = oc::obu_detect(data.first(std::min(data.size(), kProbe)), data.size());
  if (detected.framing != oc::ObuFraming::NotAv1) {
    return obu_file_units(data, detected.framing, temporal_units);
  }
  return container_units(path, temporal_units);
}

std::set<std::string> av1_ignored_names() {
  return {"trailing_zero_bits", "tile_size_minus_1"};
}

std::vector<Element> av1_adapt_golden(std::vector<Element> golden) {
  std::erase_if(golden, [](const Element& e) { return e.name == "zero_bit"; });
  for (Element& e : golden) {
    if (e.name == "tx_mode" && e.bit_length == 1 && e.value.is_number_integer()) {
      e.name = "tx_mode_select";
      e.value = e.value.get<int64_t>() - 1;
    } else if (e.name == "tile_size_bytes_minus1") {
      e.name = "tile_size_bytes_minus_1";
    }
  }
  return golden;
}

namespace {

int64_t element_value(const Element& e) {
  return e.value.is_number() ? e.value.get<int64_t>() : int64_t{0};
}

bool follows(const Element& a, const Element& b) {
  return a.unit == b.unit && b.bit_offset == a.bit_offset + static_cast<int64_t>(a.bit_length);
}

// The first value OVT derived for `key` on unit `unit`.
std::optional<int64_t> derived_value(std::span<const ParsedUnit> units, uint32_t unit, const std::string& key) {
  const auto u = std::find_if(units.begin(), units.end(), [&](const ParsedUnit& p) { return p.index == unit; });
  if (u == units.end()) {
    return std::nullopt;
  }
  const auto it = u->derived.find(key);
  return it == u->derived.end() || it->second.empty() ? std::nullopt : std::optional<int64_t>(it->second.front());
}

// Folds the unary run of one-bit elements starting at ovt[i] into `e` (CBS traces a run as one element): the run
// ends after its first 0 bit. Returns the index of the run's last element.
size_t fold_unary_run(const std::vector<Element>& ovt, size_t i, Element& e, std::span<const ParsedUnit> units) {
  int64_t ones = element_value(e);
  while (i + 1 < ovt.size() && ovt[i + 1].name == e.name && follows(ovt[i], ovt[i + 1]) && element_value(ovt[i]) != 0) {
    ++i;
    e.bit_length += ovt[i].bit_length;
    ones += element_value(ovt[i]);
  }
  if (e.name == "subexp_more_bits") {
    e.value = ones;
  } else {  // increment_tile_{cols,rows}_log2: CBS names the run tile_{cols,rows}_log2 with the derived value
    e.name = e.name.substr(std::string_view("increment_").size());
    const auto v = derived_value(units, e.unit, "trace." + e.name);
    e.value = v ? nlohmann::json(*v) : nlohmann::json(nullptr);
  }
  return i;
}

}  // namespace

std::vector<Element> av1_adapt_ovt(const std::vector<Element>& ovt, std::span<const ParsedUnit> units) {
  std::vector<Element> out;
  out.reserve(ovt.size());
  for (size_t i = 0; i < ovt.size(); ++i) {
    Element e = ovt[i];
    if (e.name == "increment_tile_cols_log2" || e.name == "increment_tile_rows_log2" || e.name == "subexp_more_bits") {
      i = fold_unary_run(ovt, i, e, units);
    } else if (e.name == "lr_unit_shift") {
      // CBS traces lr_unit_shift as the sum with lr_unit_extra_shift, and as the shift + 1 with 128x128 superblocks.
      if (i + 1 < ovt.size() && ovt[i + 1].name == "lr_unit_extra_shift" && follows(e, ovt[i + 1])) {
        ++i;
        e.bit_length += ovt[i].bit_length;
        e.value = element_value(e) + element_value(ovt[i]);
      } else if (derived_value(units, e.unit, "trace.use_128x128_superblock").value_or(0) != 0) {
        e.value = element_value(e) + 1;
      }
    }
    out.push_back(std::move(e));
  }
  return out;
}

std::vector<ParsedUnit> parse_av1(std::span<const std::vector<uint8_t>> temporal_units) {
  std::vector<ParsedUnit> out;
  Av1Walk walk;
  uint32_t index = 0;
  for (const auto& tu : temporal_units) {
    for (const auto obu : section5_obus(tu)) {
      ParsedUnit unit;
      unit.index = index++;
      unit.rbsp.assign(obu.begin(), obu.end());
      unit.bit_length = unit.rbsp.size() * 8U;
      walk.obu(obu, unit);
      out.push_back(std::move(unit));
    }
  }
  return out;
}

}  // namespace ovt::test::syntax_golden

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The §8.4.6 bitstream probe core (WI-1.240a). The code is the step-2 half of container/isobmff/hdr_summary.cpp
// (WI-1.223) moved unchanged, so that summary's goldens do not move.

#include "color/bitstream_probe.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "ovt/color.h"
#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/rbsp.hpp"
#include "ovt/cxx/syntax/av1/metadata.hpp"
#include "ovt/cxx/syntax/av1/obu_header.hpp"
#include "ovt/cxx/syntax/av1/sequence_header.hpp"
#include "ovt/cxx/syntax/h264/nal_header.hpp"
#include "ovt/cxx/syntax/h264/sei.hpp"
#include "ovt/cxx/syntax/h264/sps.hpp"
#include "ovt/cxx/syntax/h265/nal_header.hpp"
#include "ovt/cxx/syntax/h265/sei.hpp"
#include "ovt/cxx/syntax/h265/sps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "syntax/common/user_data_registry.h"

namespace ovt::color::bitstream {

namespace {

constexpr uint8_t kHdr10PlusApplication = 4;

template <class Mdcv265or264>
Mdcv mdcv_of(const Mdcv265or264& s) {
  return make_mdcv(s.display_primaries_x, s.display_primaries_y, s.white_point_x, s.white_point_y,
                   s.max_display_mastering_luminance, s.min_display_mastering_luminance);
}

// HDR10+: country 0xB5, provider 0x003C, oriented code 0x0001, application_identifier 4 (§8.4.6 step 2). Dolby:
// provider 0x003B; in an AV1 metadata OBU that is the Dolby Vision RPU.
void t35(std::string_view carrier, UnitPos at, std::span<const uint8_t> message, Sink& sink) {
  const bool av1 = carrier == "obu_metadata_4";
  const syntax::T35Result r =
      syntax::parse_t35(message, av1 ? syntax::T35Carrier::Av1Metadata : syntax::T35Carrier::Sei);
  if (r.country_code != syntax::kT35CountryUs || !r.provider_code) {
    return;
  }
  if (*r.provider_code == 0x003C && r.provider_oriented_code.value_or(0) == 0x0001 && r.hdr10plus &&
      r.hdr10plus->application_identifier == kHdr10PlusApplication) {
    sink.hdr10plus(av1 ? "obu_metadata_4" : "sei_t35_hdr10plus", at, r.hdr10plus->application_version,
                   r.hdr10plus->num_windows,
                   fmt::format("HDR10+ (ST 2094-40) application_version {}, num_windows {}",
                               r.hdr10plus->application_version, r.hdr10plus->num_windows));
  } else if (*r.provider_code == 0x003B) {
    if (av1) {
      sink.dolby_rpu("obu_metadata_4_dolby", at, "Dolby Vision RPU in T.35");
    } else {
      sink.note("sei_t35_dolby", at, "Dolby T.35 (ST 2094-10)");
    }
  }
}

void sei_h265(UnitPos at, std::span<const uint8_t> nal, Sink& sink) {
  namespace h265 = syntax::h265;
  const Rbsp rbsp = rbsp_from_nal(nal);
  BitReader br(rbsp.rbsp);
  syntax::SyntaxBuilder b(br);
  b.set_recording(false);
  const h265::NalHeader h = h265::parse_nal_header(br, b);
  h265::SeiContext ctx;
  const h265::SeiRbsp sei = h265::parse_sei_rbsp(br, b, h, ctx);
  for (const h265::SeiMessage& m : sei.messages) {
    if (const auto* md = std::get_if<h265::MasteringDisplayColourVolume>(&m.payload); md != nullptr) {
      sink.mdcv("sei_137", at, mdcv_of(*md));
    } else if (const auto* cl = std::get_if<h265::ContentLightLevelInfo>(&m.payload); cl != nullptr) {
      sink.cll("sei_144", at,
               Cll{static_cast<uint16_t>(cl->max_content_light_level),
                   static_cast<uint16_t>(cl->max_pic_average_light_level)});
    } else if (m.payload_type == 4) {
      t35("sei", at, sub(rbsp.rbsp, m.payload_span.bit_offset / 8U, m.payload_size), sink);
    }
  }
}

void sei_h264(UnitPos at, std::span<const uint8_t> nal, Sink& sink) {
  namespace h264 = syntax::h264;
  const Rbsp rbsp = rbsp_from_nal(nal);
  BitReader br(rbsp.rbsp);
  syntax::SyntaxBuilder b(br);
  b.set_recording(false);
  (void)h264::parse_nal_header(br, b);
  h264::SeiContext ctx;
  const h264::SeiRbsp sei = h264::parse_sei_rbsp(br, b, ctx);
  for (const h264::SeiMessage& m : sei.messages) {
    if (const auto* md = std::get_if<h264::MasteringDisplayColourVolume>(&m.payload); md != nullptr) {
      sink.mdcv("sei_137", at, mdcv_of(*md));
    } else if (const auto* cl = std::get_if<h264::ContentLightLevelInfo>(&m.payload); cl != nullptr) {
      sink.cll("sei_144", at,
               Cll{static_cast<uint16_t>(cl->max_content_light_level),
                   static_cast<uint16_t>(cl->max_pic_average_light_level)});
    } else if (m.payload_type == 4) {
      t35("sei", at, sub(rbsp.rbsp, m.payload_span.bit_offset / 8U, m.payload_size), sink);
    }
  }
}

void unit_h265(UnitPos at, std::span<const uint8_t> nal, Sink& sink) {
  if (nal.size() < 2) {
    return;
  }
  const unsigned type = (nal[0] >> 1U) & 0x3FU;
  const unsigned layer = ((nal[0] & 1U) << 5U) | (nal[1] >> 3U);
  switch (type) {
    case 62:
      if (layer == 0) {
        sink.dolby_rpu("nal_62_rpu", at, fmt::format("Dolby Vision RPU, {} bytes", nal.size()));
      }
      break;
    case 63:
      sink.dolby_el("nal_63_el", at, fmt::format("Dolby Vision enhancement layer, {} bytes", nal.size()));
      break;
    case 33:
      if (sink.wants_colour()) {
        if (auto c = sps_colour_h265(nal); c) {
          sink.colour(std::move(*c), at);
        }
      }
      break;
    case 39:
    case 40:
      sei_h265(at, nal, sink);
      break;
    default:
      break;
  }
}

void unit_h264(UnitPos at, std::span<const uint8_t> nal, Sink& sink, bool nal28_is_rpu) {
  if (nal.empty()) {
    return;
  }
  const unsigned type = nal[0] & 0x1FU;
  if (type == 28 && nal28_is_rpu) {
    sink.dolby_rpu("nal_28_rpu", at, fmt::format("Dolby Vision RPU, {} bytes", nal.size()));
  } else if (type == 7 && sink.wants_colour()) {
    if (auto c = sps_colour_h264(nal); c) {
      sink.colour(std::move(*c), at);
    }
  } else if (type == 6) {
    sei_h264(at, nal, sink);
  }
}

void unit_av1(UnitPos at, std::span<const uint8_t> obu, Sink& sink) {
  if (obu.empty()) {
    return;
  }
  const auto type = static_cast<syntax::av1::ObuType>((obu[0] >> 3U) & 0xFU);
  if (type != syntax::av1::ObuType::SequenceHeader && type != syntax::av1::ObuType::Metadata) {
    return;
  }
  BitReader br(obu);
  syntax::SyntaxBuilder b(br);
  b.set_recording(false);
  (void)syntax::av1::parse_obu_header(br, b);
  if (type == syntax::av1::ObuType::SequenceHeader) {
    if (sink.wants_colour()) {
      sink.colour(colour_of(syntax::av1::parse_sequence_header(br, b)), at);
    }
    return;
  }
  const syntax::av1::Metadata m = syntax::av1::parse_metadata(br, b);
  if (m.hdr_cll) {
    sink.cll("obu_metadata_1", at, Cll{m.hdr_cll->max_cll, m.hdr_cll->max_fall});
  } else if (m.hdr_mdcv) {
    // The derived values, not the coded ones: AV1 codes chromaticity in 0.16 and luminance in 24.8 / 18.14 fixed
    // point (§6.7.4), the H.265 SEI and the mdcv box in 0.00002 and 0.0001 cd/m² units (#1678).
    const auto& h = *m.hdr_mdcv;
    const auto& p = h.mdcv_primaries;
    sink.mdcv("obu_metadata_2", at,
              make_mdcv({p[0][0], p[1][0], p[2][0]}, {p[0][1], p[1][1], p[2][1]}, h.mdcv_white_point[0],
                        h.mdcv_white_point[1], h.mdcv_max_luminance, h.mdcv_min_luminance));
  } else if (m.itut_t35) {
    t35("obu_metadata_4", at, m.itut_t35->t35_message, sink);
  } else if (m.timecode) {
    sink.note("obu_metadata_5", at, "timecode " + m.timecode->timecode_text);
  }
}

}  // namespace

std::string text(const Triple& t) {
  return fmt::format("{}/{}/{}", t.primaries, t.transfer, t.matrix);
}

Mdcv make_mdcv(const std::array<uint32_t, 3>& px, const std::array<uint32_t, 3>& py, uint32_t wx, uint32_t wy,
               uint32_t max, uint32_t min) {
  size_t g = 0;
  for (size_t i = 1; i < 3; ++i) {
    g = py.at(i) > py.at(g) ? i : g;
  }
  size_t r = (g + 1) % 3;
  if (const size_t other = (g + 2) % 3; px.at(other) > px.at(r)) {
    r = other;
  }
  const size_t b = 3 - g - r;
  Mdcv m;
  const std::array<size_t, 3> order{r, g, b};
  for (size_t i = 0; i < 3; ++i) {
    m.x.at(i) = static_cast<uint16_t>(px.at(order.at(i)));
    m.y.at(i) = static_cast<uint16_t>(py.at(order.at(i)));
  }
  m.wx = static_cast<uint16_t>(wx);
  m.wy = static_cast<uint16_t>(wy);
  m.max = max;
  m.min = min;
  return m;
}

std::string text(const Mdcv& m) {
  const auto c = [](uint32_t v) { return fmt::format("{:.4f}", v * 0.00002); };
  return fmt::format("R ({}, {}) G ({}, {}) B ({}, {}) WP ({}, {}) max {:.4f} min {:.4f} cd/m²", c(m.x[0]), c(m.y[0]),
                     c(m.x[1]), c(m.y[1]), c(m.x[2]), c(m.y[2]), c(m.wx), c(m.wy), m.max * 0.0001, m.min * 0.0001);
}

std::string text(const Cll& c) {
  return fmt::format("MaxCLL {} cd/m², MaxFALL {} cd/m²", c.max_cll, c.max_fall);
}

std::span<const uint8_t> sub(std::span<const uint8_t> s, size_t at, size_t len) {
  if (at > s.size() || len > s.size() - at) {
    throw ParseError("BR-0001", "length field past the end of the configuration record", at * 8U);
  }
  return s.subspan(at, len);
}

std::optional<StreamColour> sps_colour_h265(std::span<const uint8_t> nal) {
  const Rbsp rbsp = rbsp_from_nal(nal);
  BitReader br(rbsp.rbsp);
  syntax::SyntaxBuilder b(br);
  b.set_recording(false);
  const syntax::h265::NalHeader h = syntax::h265::parse_nal_header(br, b);
  if (h.nal_unit_type != 33) {
    return std::nullopt;
  }
  const syntax::h265::Sps sps = syntax::h265::parse_sps(br, b, h.nuh_layer_id);
  StreamColour s;
  s.source = "sps_vui";
  s.profile_idc = sps.profile_tier_level.general.profile_idc;
  s.chroma_format = sps.chroma_format_idc;
  s.bit_depth = static_cast<uint8_t>(sps.bit_depth_luma_minus8 + 8U);
  if (sps.vui) {
    s.description_present = sps.vui->colour_description_present_flag;
    s.triple = {sps.vui->colour_primaries, sps.vui->transfer_characteristics, sps.vui->matrix_coeffs,
                sps.vui->video_full_range_flag};
    s.chroma_siting = sps.vui->color.chroma_siting;
  }
  return s;
}

std::optional<StreamColour> sps_colour_h264(std::span<const uint8_t> nal) {
  const Rbsp rbsp = rbsp_from_nal(nal);
  BitReader br(rbsp.rbsp);
  syntax::SyntaxBuilder b(br);
  b.set_recording(false);
  const syntax::h264::NalHeader h = syntax::h264::parse_nal_header(br, b);
  if (h.nal_unit_type != 7) {
    return std::nullopt;
  }
  const syntax::h264::Sps sps = syntax::h264::parse_sps(br, b);
  StreamColour s;
  s.source = "sps_vui";
  s.profile_idc = sps.profile_idc;
  s.chroma_format = static_cast<uint8_t>(sps.chroma_format_idc);
  s.bit_depth = static_cast<uint8_t>(sps.bit_depth_luma_minus8 + 8U);
  if (sps.vui_parameters_present_flag) {
    const syntax::h264::VuiParameters& v = sps.vui;
    s.description_present = v.colour_description_present_flag;
    s.triple = {static_cast<uint8_t>(v.colour_primaries), static_cast<uint8_t>(v.transfer_characteristics),
                static_cast<uint8_t>(v.matrix_coefficients), v.video_full_range_flag};
    s.chroma_siting = sps.color_description.chroma_siting;
  }
  return s;
}

StreamColour colour_of(const syntax::av1::SequenceHeader& seq) {
  const syntax::av1::ColorConfig& c = seq.color_config;
  const ovt_ColorDescription d = syntax::av1::color_description(seq);
  StreamColour s;
  s.source = "color_config";
  s.description_present = c.color_description_present_flag;
  s.triple = {c.color_primaries, c.transfer_characteristics, c.matrix_coefficients, c.color_range};
  s.chroma_siting = d.chroma_siting;
  s.chroma_format = c.chroma_format;
  s.bit_depth = c.BitDepth;
  s.high_bitdepth = c.high_bitdepth;
  s.twelve_bit = c.twelve_bit;
  s.mono_chrome = c.mono_chrome;
  s.subsampling_x = c.subsampling_x;
  s.subsampling_y = c.subsampling_y;
  return s;
}

void probe_unit(Codec codec, std::span<const uint8_t> unit, UnitPos at, Sink& sink, bool nal28_is_rpu) {
  switch (codec) {
    case Codec::H265:
      unit_h265(at, unit, sink);
      break;
    case Codec::H264:
      unit_h264(at, unit, sink, nal28_is_rpu);
      break;
    case Codec::AV1:
      unit_av1(at, unit, sink);
      break;
  }
}

}  // namespace ovt::color::bitstream

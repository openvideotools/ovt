// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The container-independent core of the §8.4.6 bitstream probe (chapter 08, WI-1.240a, moved out of
// container/isobmff/hdr_summary.cpp): what one parameter set, SEI message or AV1 OBU declares about colour and HDR.
// The SPS VUI (H.264 §E.2.1, H.265 §E.3.1) and the AV1 color_config give a StreamColour; mastering display and
// content light level SEI (payload 137 / 144) and AV1 metadata OBUs give Mdcv / Cll; ITU-T T.35 headers give the
// HDR10+ and Dolby findings; H.265 NAL 62 / 63 the Dolby Vision RPU and enhancement layer. The parsers of chapter 7
// run with recording off. Callers: the ISOBMFF HdrMetadata summary (§8.4.6 step 2), ovt_stream_color (WI-1.240a)
// and the non-ISOBMFF front ends of WI-4.217. Internal to libovt-core.

#ifndef OVT_COLOR_BITSTREAM_PROBE_HPP
#define OVT_COLOR_BITSTREAM_PROBE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace ovt::syntax::av1 {
struct SequenceHeader;
}

namespace ovt::color::bitstream {

inline constexpr uint8_t kUnspecified = 2;  // H.273 "unspecified" for primaries, transfer and matrix

/// The colour triple and range a parameter set, sequence header or box declares.
struct Triple {
  uint8_t primaries = kUnspecified;
  uint8_t transfer = kUnspecified;
  uint8_t matrix = kUnspecified;
  bool full_range = false;
  friend bool operator==(const Triple& a, const Triple& b) {
    return a.primaries == b.primaries && a.transfer == b.transfer && a.matrix == b.matrix;
  }
};

/// "9/16/9".
[[nodiscard]] std::string text(const Triple& t);

/// Static mastering display metadata in ovt_ColorDescription order (R, G, B), 0.00002 and 0.0001 cd/m² units.
struct Mdcv {
  std::array<uint16_t, 3> x{};
  std::array<uint16_t, 3> y{};
  uint16_t wx = 0;
  uint16_t wy = 0;
  uint32_t max = 0;
  uint32_t min = 0;
  friend bool operator==(const Mdcv&, const Mdcv&) = default;
};

/// Orders three primaries R, G, B by their chromaticity (green has the largest y, red the largest x of the other
/// two), never by their position: the SEI and the box code G, B, R, AV1 codes R, G, B and some muxers reorder.
[[nodiscard]] Mdcv make_mdcv(const std::array<uint32_t, 3>& px, const std::array<uint32_t, 3>& py, uint32_t wx,
                             uint32_t wy, uint32_t max, uint32_t min);

/// "R (0.6800, 0.3200) G (…) B (…) WP (…) max 1000.0000 min 0.0001 cd/m²".
[[nodiscard]] std::string text(const Mdcv& m);

struct Cll {
  uint16_t max_cll = 0;
  uint16_t max_fall = 0;
  friend bool operator==(const Cll&, const Cll&) = default;
};

/// "MaxCLL 1000 cd/m², MaxFALL 400 cd/m²".
[[nodiscard]] std::string text(const Cll& c);

/// The colour and format a parameter set / sequence header declares (SPS VUI, AV1 color_config).
struct StreamColour {
  std::string source;  // "sps_vui" | "color_config"
  bool description_present = false;
  Triple triple;
  uint8_t chroma_siting = 0;
  uint8_t chroma_format = 1;
  uint8_t bit_depth = 8;
  uint32_t profile_idc = 0;  // H.264 profile_idc, H.265 general_profile_idc
  // AV1 color_config (CNT-5005)
  bool high_bitdepth = false;
  bool twelve_bit = false;
  bool mono_chrome = false;
  bool subsampling_x = true;
  bool subsampling_y = true;
};

/// `len` bytes of `s` from `at`; throws ParseError (BR-0001) when they are not all inside it.
[[nodiscard]] std::span<const uint8_t> sub(std::span<const uint8_t> s, size_t at, size_t len);

/// The colour of an H.265 SPS NAL unit (header included, emulation prevention bytes in place); std::nullopt for
/// another NAL type. Throws ParseError when the SPS is malformed.
[[nodiscard]] std::optional<StreamColour> sps_colour_h265(std::span<const uint8_t> nal);
/// The same for an H.264 SPS (nal_unit_type 7).
[[nodiscard]] std::optional<StreamColour> sps_colour_h264(std::span<const uint8_t> nal);
/// The colour of a parsed AV1 sequence header.
[[nodiscard]] StreamColour colour_of(const syntax::av1::SequenceHeader& seq);

enum class Codec : uint8_t { H264, H265, AV1 };

/// Where a unit was found: the caller's sample (or frame) and unit numbers, -1 when it has none.
struct UnitPos {
  int64_t sample = -1;
  int64_t unit = -1;
};

/// Receives what probe_unit() finds. `source` names the carrier as HdrSignal.source does ("sei_137",
/// "obu_metadata_2", "nal_62_rpu", …); `summary` is the HdrSignal text.
class Sink {
 public:
  Sink() = default;
  Sink(const Sink&) = delete;
  Sink& operator=(const Sink&) = delete;
  Sink(Sink&&) = delete;
  Sink& operator=(Sink&&) = delete;
  virtual ~Sink() = default;

  /// False once the sink keeps a parameter set's colour: later SPS / sequence headers are then not parsed.
  [[nodiscard]] virtual bool wants_colour() const = 0;
  virtual void colour(StreamColour s, UnitPos at) = 0;
  virtual void mdcv(std::string_view source, UnitPos at, const Mdcv& m) = 0;
  virtual void cll(std::string_view source, UnitPos at, const Cll& c) = 0;
  /// HDR10+ (ST 2094-40) T.35 header with application_identifier 4.
  virtual void hdr10plus(std::string_view source, UnitPos at, uint8_t application_version, uint8_t num_windows,
                         std::string summary) = 0;
  /// A Dolby Vision RPU: H.265 NAL 62 (layer 0), H.264 NAL 28 when the caller says so, AV1 Dolby T.35.
  virtual void dolby_rpu(std::string_view source, UnitPos at, std::string summary) = 0;
  /// A Dolby Vision enhancement layer NAL unit (H.265 NAL 63).
  virtual void dolby_el(std::string_view source, UnitPos at, std::string summary) = 0;
  /// Any other signal (Dolby ST 2094-10 T.35 SEI, AV1 timecode).
  virtual void note(std::string_view source, UnitPos at, std::string summary) = 0;
};

/// Hands one unit (NAL unit with its header, or AV1 OBU with its header; no start code or length prefix) to the
/// parser its type needs and reports the findings to `sink`. Units of other types are ignored. `nal28_is_rpu`: an
/// H.264 NAL 28 is the Dolby Vision RPU (dvav / dva1 sample entries). Throws ParseError for a malformed unit; what
/// the sink received before the throw stays.
void probe_unit(Codec codec, std::span<const uint8_t> unit, UnitPos at, Sink& sink, bool nal28_is_rpu = false);

}  // namespace ovt::color::bitstream

#endif  // OVT_COLOR_BITSTREAM_PROBE_HPP

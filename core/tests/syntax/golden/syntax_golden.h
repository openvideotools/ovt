// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Header-parser golden suite (chapter 14 §14.4.1, §14.4.2, WI-1.572): a whole-stream driver that runs OVT's header
// parsers over the units of a corpus file the way the oracle saw them, and the comparison of the resulting syntax
// trees with the committed oracle goldens.
//
// SPEC-ASSUMPTION(#603): names are compared without CBS's array subscripts; gstparse is compared per member key
// with GStreamer's zero-fill (see gst_compare()).
//
// The driver stands in for `ovt syntax <in> --format json --all-units` (chapter 12 §12.2.3, WI-1.504), which does not
// exist yet; when it does, the CTest entries switch to it and this file keeps only the comparison.

#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ovt::test::syntax_golden {

enum class Codec : std::uint8_t { kH264, kH265, kAv1 };

std::optional<Codec> codec_from_name(std::string_view name);

/// One diagnostic of a unit tree, as the chapter 7 Diagnostic carries it.
struct UnitDiagnostic {
  std::string code;
  std::string severity;
  uint64_t bit_offset = 0;
  uint32_t bit_length = 0;
};

/// One unit the oracle decomposes, with OVT's syntax tree of it as an ovt.fb.SyntaxNode FlatBuffer.
struct ParsedUnit {
  uint32_t index = 0;       // the oracle's unit index (units it does not decompose are not counted)
  uint32_t type = 0;        // nal_unit_type / obu_type
  uint64_t bit_length = 0;  // RBSP (NAL header included) or OBU length in bits
  /// Bits of the unit that precede the origin of the golden's bit offsets: 0 for H.26x (offsets count from the NAL
  /// header), the OBU header, extension and obu_size field for AV1 (offsets count from the first payload bit,
  /// chapter 0 §0.5.1; the header fields keep negative offsets as the normaliser writes them).
  uint64_t origin_bits = 0;
  bool parse_error = false;   // a ParseError stopped the unit's parser
  std::vector<uint8_t> rbsp;  // the bytes the tree's bit offsets count in
  std::vector<uint8_t> tree;
  std::vector<UnitDiagnostic> diagnostics;
  /// Values OVT derives or infers that the `gstparse` golden holds but the tree does not carry as coded elements
  /// (an inferred num_ref_idx_l0_active_minus1, the scaling matrices after the fall-back rule, the op counts of the
  /// modification and marking lists): member key (as gst_compare() keys them) -> array of integers.
  std::map<std::string, std::vector<int64_t>> derived;
};

/// The NAL units of an Annex B byte stream (start codes excluded, trailing zero bytes kept as the scanner keeps them).
std::vector<std::span<const uint8_t>> annexb_units(std::span<const uint8_t> stream);

/// The Annex B elementary stream of a container file (ISOBMFF, Matroska): the first video track of the codec, at
/// most `max_packets` packets, converted the way FFmpeg 7.1's `h264_mp4toannexb` / `hevc_mp4toannexb` bitstream
/// filters convert it (H.264: the avcC parameter sets go before the first IDR slice of a packet that carries none;
/// H.265: the hvcC arrays go before the first IRAP unit of every packet). This is the stream
/// `tools/goldens/gen_h26x.py` gives the oracles (`ffmpeg -frames:v 16 -bsf:v <codec>_mp4toannexb`).
std::vector<uint8_t> container_to_annexb(const std::filesystem::path& path, Codec codec, unsigned max_packets);

/// True when the bytes start like an Annex B stream (zero bytes, then 00 00 01).
bool looks_like_annexb(std::span<const uint8_t> head);

/// The NAL units that remain when the stream is cut before the access unit of picture `pictures + 1`, the same cut
/// as `tools/goldens/gen_h26x.py` truncate() makes before it runs the oracles. 0 keeps every unit.
std::vector<std::span<const uint8_t>> cut_to_pictures(std::span<const std::span<const uint8_t>> units, Codec codec,
                                                      unsigned pictures);

/// Parses the units in decode order with OVT's header parsers, keeping the parameter sets as the oracle does (the
/// latest one per id replaces the previous one at once). Units the oracle does not decompose are skipped and do not
/// take an index: H.264 CBS reads nal_unit_type 1, 5, 6, 7, 8, 9, 10, 11, 12, 13 and 19.
std::vector<ParsedUnit> parse_h264(std::span<const std::span<const uint8_t>> units);

/// The same for H.265. CBS reads nal_unit_type 0..9, 16..21, 32..35 and 38..40.
std::vector<ParsedUnit> parse_h265(std::span<const std::span<const uint8_t>> units);

/// The first `temporal_units` temporal units (0: all) of an AV1 corpus file in the form the oracles saw them:
/// `tools/goldens/gen_av1.py` gives them the file as IVF, copied with `ffmpeg -c copy -f ivf` when it is not IVF, so
/// every temporal unit is a Section 5 OBU sequence that starts with a temporal delimiter. IVF frames are used as they
/// are; a Section 5 OBU file is split at its temporal delimiters; an Annex B file has every OBU re-framed with
/// obu_has_size_field = 1 (FFmpeg's Annex B demuxer does the same); a container track (Matroska, ISOBMFF) gives one
/// temporal unit per packet, with a temporal delimiter put in front when the packet has none.
std::vector<std::vector<uint8_t>> av1_temporal_units(const std::filesystem::path& path, unsigned temporal_units);

/// Parses every OBU of the temporal units in decode order with OVT's AV1 parsers, as one stream: the sequence
/// header in force, the reference slots updated after every frame (AV1 §7.20, §7.21) as the index does. Every OBU
/// takes an index (CBS decomposes all of them).
std::vector<ParsedUnit> parse_av1(std::span<const std::vector<uint8_t>> temporal_units);

/// One `syntax-elements` record (chapter 14 §14.4.0) with the name reduced to its base (array subscripts dropped).
struct Element {
  uint32_t unit = 0;
  std::string name;
  int64_t bit_offset = 0;  // negative for the AV1 OBU header fields
  uint64_t bit_length = 0;
  nlohmann::json value;
  bool operator==(const Element&) const = default;
};

/// The syntax elements of OVT's trees, in (unit, bit_offset) order: every node with a value except the names in
/// `ignored`. Enum values are the coded integer. A Bytes node whose name is in `byte_arrays` (byte-array elements
/// such as uuid_iso_iec_11578 or user_data_payload_byte, which CBS prints one byte per element) becomes one u(8)
/// element per byte, read from the unit's RBSP; any other Bytes node (the opaque slice data, payload remainders) is
/// left out, as `trace_headers` does not print it. With `skip_valued_parents` a value node that has children (AV1
/// read_delta_q(): a node carrying the resulting DeltaQ over its delta_coded / delta_q reads) is left out and its
/// children are kept, as CBS prints only the reads.
std::vector<Element> ovt_elements(std::span<const ParsedUnit> units, const std::set<std::string>& ignored,
                                  const std::set<std::string>& byte_arrays, bool skip_valued_parents = false);

/// OVT element names that CBS never prints for AV1 (added to the ignore list for the AV1 comparison):
/// trailing_bits()'s zero run, which OVT reads as `trailing_zero_bits` in runs and CBS as `trailing_zero_bit`, and
/// the tile_size_minus_1 fields of a tile group, which CBS reads without tracing them.
std::set<std::string> av1_ignored_names();

/// The AV1 `trace_headers` golden brought to OVT's names: CBS's `zero_bit` reads of byte_alignment() are dropped
/// (OVT aligns the reader without a node); CBS's `tx_mode` (read as `increment(tx_mode, 1, 2)`, so its value is
/// 1 + the coded bit) becomes `tx_mode_select` with the coded bit; CBS's `tile_size_bytes_minus1` is the spec's
/// `tile_size_bytes_minus_1`.
std::vector<Element> av1_adapt_golden(std::vector<Element> golden);

/// OVT's AV1 elements brought to the shape CBS prints them in: where CBS reads a unary code with one
/// `increment()` call and prints one element over all its bits, OVT has one flag per bit. A contiguous run of
/// `increment_tile_cols_log2` / `increment_tile_rows_log2` becomes `tile_cols_log2` / `tile_rows_log2` with the
/// derived TileColsLog2 / TileRowsLog2; a run of `subexp_more_bits` becomes one element whose value is the number of
/// 1 bits; `lr_unit_shift` and a following `lr_unit_extra_shift` become one `lr_unit_shift` with their sum, and with
/// 128×128 superblocks `lr_unit_shift` carries 1 + the coded bit as CBS's `increment(lr_unit_shift, 1, 2)` does.
/// The values come from ParsedUnit::derived keys "trace.*" that parse_av1() fills.
std::vector<Element> av1_adapt_ovt(const std::vector<Element>& ovt, std::span<const ParsedUnit> units);

/// The `trace_headers` golden (a syntax-elements array) with subscripts dropped from the names and the CBS names
/// mapped to spec names by `rename` (tests/oracles/normalize/cbs_name_map.json, `rename.<codec>`).
std::vector<Element> golden_elements(const nlohmann::json& golden, const std::map<std::string, std::string>& rename);

/// Element-by-element comparison: every field equal, same count. Returns one line per difference (at most
/// `max_lines`, then a count of the rest); empty when equal.
std::vector<std::string> compare_elements(const std::vector<Element>& golden, const std::vector<Element>& ovt,
                                          size_t max_lines = 40);

/// The test-side map between the `gstparse` golden and OVT's trees (core/tests/syntax/golden/gst_map.json, one
/// object per codec).
struct GstMap {
  std::set<std::string> structs;                            // golden keys that hold a parsed structure (sps, pps, ...)
  std::map<std::string, std::vector<uint32_t>> unit_types;  // structure -> the unit types that carry it
  std::set<std::string> qualified_parents;                  // golden members whose name prefixes their leaves' keys
  std::map<std::string, std::string> rename;                // "<structure>.<key>" -> OVT key
  std::map<std::string, std::string> skip;                  // "<structure>.<key>" -> why it is not compared
  /// AV1: the golden holds one unit per OBU (its keys are the OBU indices) and a unit can hold several structures
  /// (obu_header, frame_header, tile_group); each golden unit is matched with the OVT unit of the same index and every
  /// structure it holds is compared.
  bool by_unit_index = false;
  /// AV1: GStreamer keeps fixed-size arrays (cdef strengths [8], film grain points [16], ...) of which the stream
  /// codes a prefix; a golden array equals OVT's when OVT's values are its prefix and the rest are zeros.
  bool zero_padded_arrays = false;
};

GstMap read_gst_map(const std::filesystem::path& path, Codec codec);

/// `gstparse` comparison (chapter 14 §14.4.2): the golden's units that hold a structure are matched in order with
/// OVT's units of the same types. In each, every golden member is reduced to a key (its name, or
/// "<parent>.<name>" for a qualified parent) and the integer values of all its occurrences in document order;
/// OVT's tree gives the same per key (a struct that follows a sibling "<X>_present_flag" is qualified as X),
/// overridden by ParsedUnit::derived. A key OVT has must hold equal values; a key OVT does not have must hold only
/// zeros (GStreamer zero-fills what is not coded) unless the map skips it. Returns one line per difference.
std::vector<std::string> gst_compare(const nlohmann::json& golden, std::span<const ParsedUnit> units, const GstMap& map,
                                     size_t max_lines = 40);

/// Text of a file, gunzipped when the name ends in ".gz".
std::string read_text(const std::filesystem::path& path);

/// The non-comment, non-blank lines of a list file (trace_headers_ignore.txt).
std::set<std::string> read_list(const std::filesystem::path& path);

/// `rename.<codec>` of cbs_name_map.json.
std::map<std::string, std::string> read_rename(const std::filesystem::path& path, Codec codec);

/// The spec names of every element CBS can print for the codec: `known.<codec>` of cbs_name_map.json, each mapped
/// through `rename.<codec>`.
std::set<std::string> read_known(const std::filesystem::path& path, Codec codec);

}  // namespace ovt::test::syntax_golden

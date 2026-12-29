// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/color.h
 * @brief Colour description shared by decode, metrics and render (backbone §0.5.6, chapter 12 §12.3.12).
 *
 * ovt_ColorDescription (WI-0.087; ovt/decode.h embeds it in ovt_Picture) and ovt_HdrMeasurement (WI-1.511) are
 * declared; ovt_hdr_measure (WI-3.532), ovt_color_hdr_kind (WI-1.240d), the JSON image pair ovt_color_to_json() /
 * ovt_color_from_json() and the three H.273 short-name lookups (WI-1.514, #1362) are declared and exported.
 */
/* SPEC-ASSUMPTION(#156): no work item produces ovt/color.h; WI-0.087 creates it with the §0.5.6
   struct only, because ovt_Picture (chapter 12 §12.3.9) contains an ovt_ColorDescription. */
#ifndef OVT_COLOR_H
#define OVT_COLOR_H

#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NOLINTBEGIN(modernize-avoid-c-arrays): a C11 header */
/* ovt/abi/metric_v1.h repeats this struct under the same guard (#156, #211). */
#ifndef OVT_COLOR_DESCRIPTION_DEFINED
#define OVT_COLOR_DESCRIPTION_DEFINED
/**
 * Colour description of a picture or stream (backbone §0.5.6). Code points are ITU-T H.273 values; 0 in a
 * static HDR metadata field means "absent". Frozen: ovt_Picture and ovt_MetricPlanes embed it by value (#156).
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_ColorDescription {
  uint32_t struct_size;          /**< sizeof(ovt_ColorDescription) = 44; set by the writer of the struct. */
  uint8_t primaries;             /**< H.273 ColourPrimaries: 1 BT.709, 9 BT.2020, 12 P3-D65, … */
  uint8_t transfer;              /**< H.273 TransferCharacteristics: 1 BT.709, 13 sRGB, 16 PQ, 18 HLG, … */
  uint8_t matrix;                /**< H.273 MatrixCoefficients: 1 BT.709, 9 BT.2020-NCL, 14 ICtCp, … */
  uint8_t full_range;            /**< 0 limited, 1 full. */
  uint8_t chroma_siting;         /**< 0 unknown, 1 left (MPEG-2), 2 center (MPEG-1/JPEG), 3 top-left (HEVC/AV1). */
  uint8_t chroma_format;         /**< 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4. */
  uint8_t bit_depth;             /**< Luma bit depth. */
  uint16_t mdcv_primaries[3][2]; /**< ST 2086 display primaries (x, y), 0.00002 units; 0 = absent. */
  uint16_t mdcv_white_point[2];  /**< ST 2086 white point (x, y), 0.00002 units; 0 = absent. */
  uint32_t mdcv_max_luminance;   /**< ST 2086 max luminance, 0.0001 cd/m² units; 0 = absent. */
  uint32_t mdcv_min_luminance;   /**< ST 2086 min luminance, 0.0001 cd/m² units; 0 = absent. */
  uint16_t max_cll;              /**< CTA-861.3 MaxCLL, cd/m²; 0 = absent. */
  uint16_t max_fall;             /**< CTA-861.3 MaxFALL, cd/m²; 0 = absent. */
  uint8_t has_hdr10plus;         /**< 1 when HDR10+ dynamic metadata was found. */
  uint8_t has_dolby_vision;      /**< 1 when a Dolby Vision configuration was found. */
  uint8_t dv_profile;            /**< Dolby Vision profile; 0 when has_dolby_vision is 0. */
  uint8_t dv_level;              /**< Dolby Vision level; 0 when has_dolby_vision is 0. */
} ovt_ColorDescription;
#endif /* OVT_COLOR_DESCRIPTION_DEFINED */

/**
 * Luminance measurement of one picture (chapter 12 §12.3.12; filled by ovt_hdr_measure, chapter 10 §10.6). Rule 7:
 * the caller sets struct_size to sizeof(ovt_HdrMeasurement) before the call; fields are only appended.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_HdrMeasurement {
  uint32_t struct_size;      /**< sizeof(ovt_HdrMeasurement), set by the caller. */
  float max_nits;            /**< Brightest sample (MaxCLL of this picture). */
  float fall_nits;           /**< Frame average light level over the active picture area. */
  float p99_nits;            /**< 99th percentile of per-pixel max(R, G, B) in cd/m² (nearest rank; chapter 12
                                  §12.2.11, #1295). */
  float min_nits;            /**< Darkest sample. */
  float pct_above_threshold; /**< Percentage of samples above the threshold passed to ovt_hdr_measure. */
  uint32_t histogram[64];    /**< Sample counts in 64 equal log-width bins (8 per decade) from 0.0001 to
                                  10 000 cd/m²; samples outside the range count in the end bins. */
} ovt_HdrMeasurement;

/* NOLINTEND(modernize-avoid-c-arrays) */

/**
 * HDR class of a colour description (chapter 08 §8.4.6 step 3, WI-1.240d). The values are those of ovt.fb.HdrKind
 * (chapter 06, ovt_container.fbs), so HdrMetadata.kind and this enum convert by value.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef enum ovt_HdrKind {
  OVT_HDR_KIND_UNKNOWN = 0,      /**< Neither HDR nor SDR signalling that §8.4.6 recognises. */
  OVT_HDR_KIND_SDR = 1,          /**< SDR transfer (1, 6, 13, 14, 15) or BT.709 / BT.601 primaries (1, 5, 6). */
  OVT_HDR_KIND_HDR10 = 2,        /**< PQ with ST 2086 mastering display metadata. */
  OVT_HDR_KIND_HDR10_PLUS = 3,   /**< PQ with ST 2094-40 dynamic metadata. */
  OVT_HDR_KIND_HLG = 4,          /**< HLG transfer (18). */
  OVT_HDR_KIND_DOLBY_VISION = 5, /**< A Dolby Vision configuration was found (wins over the transfer). */
  OVT_HDR_KIND_PQ_NO_STATIC = 6  /**< PQ without mastering display metadata. */
} ovt_HdrKind;

struct ovt_Picture; /* ovt/decode.h (§12.3.9) */

/**
 * Measures the light levels of one decoded picture on the CPU (chapter 12 §12.3.12, WI-3.532; the software twin of
 * the GPU measurement of chapter 10 §10.7, FR-HDR-006). Over every sample of the conformance window (crop_* of
 * @p picture, else the whole planes), in linear light: @c max_nits = the largest max(R, G, B) in cd/m² (the picture's
 * MaxCLL, CTA-861.3), @c fall_nits = the mean of max(R, G, B) (its frame average light level), @c min_nits, the 99th
 * percentile @c p99_nits, the share of samples above @p threshold_nits in percent and the 64-bin histogram of
 * max(R, G, B) over equal log steps from 0.0001 to 10 000 cd/m² (bin 0 also counts darker samples, bin 63 brighter
 * ones). Linearisation follows @c picture->color: the PQ EOTF (transfer 16); the HLG inverse OETF and BT.2100 OOTF
 * at Lw = mdcv_max_luminance, or 1000 cd/m² when absent (transfer 18); every other transfer is an SDR EOTF scaled so
 * that reference white is 203 cd/m². Chroma is repeated over its luma block (no interpolation), the H.273 matrix is
 * the description's (unspecified follows the primaries), R'G'B' are clipped to [0, 1]. Deterministic: on one build
 * the same picture gives the same bytes (§0.7 rule 5); platforms agree within the ±1 % band of chapter 14 §14.4.15.
 *
 * @param picture        a software or hardware picture of ovt/decode.h; the planes are read, nothing is kept.
 * @param threshold_nits the level of @c pct_above_threshold; finite and >= 0.
 * @param out            caller-owned; the caller sets @c struct_size to sizeof(ovt_HdrMeasurement) (rule 7).
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL argument, a @c struct_size smaller than the library's, a NaN or
 *         negative threshold, a crop outside the planes or a malformed picture; OVT_E_UNSUPPORTED for matrix
 *         coefficients the measurement does not convert (constant luminance 10, 11, chromaticity-derived 12/13,
 *         ICtCp 14, reserved codes) or sample layouts it does not read (bit depths outside 8..16, mixed luma and
 *         chroma depths).
 */
OVT_API ovt_status ovt_hdr_measure(const struct ovt_Picture* picture, float threshold_nits,
                                   ovt_HdrMeasurement* out) OVT_NOEXCEPT;

/**
 * Writes the JSON image of a colour description (chapter 12 §12.3.12, WI-1.514, #1362): one object with exactly the
 * member names of ovt_ColorDescription (§0.5.6), the key names `tracks[].color` of `ovt info` uses (§12.2.1), in
 * declaration order, every field present, compact (one line, no spaces), so that the same description always gives
 * the same bytes (§0.7.5). `struct_size` is not part of the image. The static-metadata arrays are flat in memory
 * order, as the ColorDescription table of chapter 06 §6.3 and the CLI JSON schema hold them: `mdcv_primaries` has
 * six values (Rx, Ry, Gx, Gy, Bx, By) and `mdcv_white_point` two, zeros when absent; `has_hdr10plus` and
 * `has_dolby_vision` are JSON booleans. Example:
 * `{"primaries":9,"transfer":16,"matrix":9,"full_range":0,"chroma_siting":3,"chroma_format":1,"bit_depth":10,
 * "mdcv_primaries":[34000,16000,13250,34500,7500,3000],"mdcv_white_point":[15635,16450],"mdcv_max_luminance":10000000,
 * "mdcv_min_luminance":1,"max_cll":1000,"max_fall":400,"has_hdr10plus":false,"has_dolby_vision":false,
 * "dv_profile":0,"dv_level":0}`.
 *
 * @param color    the description; `struct_size` is ignored, every other member is written.
 * @param out_text receives the UTF-8 text; `size` excludes a terminating NUL that the buffer also holds, so
 *                 `(const char*)out_text->data` is a C string. Free with ovt_buffer_free().
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL pointer; OVT_E_NOMEM when the text cannot be allocated.
 */
OVT_API ovt_status ovt_color_to_json(const ovt_ColorDescription* color, ovt_Buffer* out_text) OVT_NOEXCEPT;

/**
 * Reads the image ovt_color_to_json() writes (chapter 12 §12.3.12, WI-1.514, #1362): a JSON object whose known keys
 * fill the members of the same name; a missing key leaves its member 0, an unknown key is ignored (§12.1.4), numbers
 * may be quoted as `ovt_json_to_fb` accepts them. A key of the wrong type (a non-numeric string or a fraction for an
 * integer, a number for a boolean, a scalar for an array), an integer outside the member's range, or an array that has
 * neither zero nor its full length (six for `mdcv_primaries`, two for `mdcv_white_point`; an empty array means absent)
 * is OVT_E_INVALID_ARG and ovt_last_error() names the key. Text that is not one JSON object, over 1 MiB, or nested
 * deeper than 32 levels is OVT_E_INVALID_ARG too. `out->struct_size` is written as sizeof(ovt_ColorDescription) (44);
 * the round trip through ovt_color_to_json() is byte-exact. Untrusted text is safe here (fuzz target fuzz_color_json).
 *
 * @param json NUL-terminated UTF-8 text; owned by the caller, only read during the call.
 * @param out  caller-owned; fully overwritten on OVT_OK, left zeroed except `struct_size` on failure.
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL pointer or the conditions above.
 */
OVT_API ovt_status ovt_color_from_json(const char* json, ovt_ColorDescription* out) OVT_NOEXCEPT;

/**
 * Short names of the H.273 (07/2024) code points as `ovt info` and the OVT trees print them (chapter 12 §12.3.12,
 * WI-1.514, #1362): "BT.709", "BT.2020", "P3-D65" (primaries); "sRGB", "PQ", "HLG" (transfer); "BT.2020-NCL",
 * "Chroma-derived NCL", "ICtCp" (matrix); "unspecified" for code 2 and "reserved" for every code the tables
 * leave without a name. Static NUL-terminated strings, never NULL, valid for the life of the process. The long
 * names of the standards ("PQ (SMPTE ST 2084)") stay in the syntax trees and `ovt hdr`.
 */
OVT_API const char* ovt_color_primaries_name(uint8_t code) OVT_NOEXCEPT;
/** @copydoc ovt_color_primaries_name */
OVT_API const char* ovt_color_transfer_name(uint8_t code) OVT_NOEXCEPT;
/** @copydoc ovt_color_primaries_name */
OVT_API const char* ovt_color_matrix_name(uint8_t code) OVT_NOEXCEPT;

/**
 * Classifies @p desc by chapter 08 §8.4.6 step 3, the rule the ISOBMFF and Matroska HdrMetadata summaries use
 * (WI-1.240d): has_dolby_vision gives OVT_HDR_KIND_DOLBY_VISION; transfer 16 (PQ) gives OVT_HDR_KIND_HDR10_PLUS
 * when has_hdr10plus is set, else OVT_HDR_KIND_HDR10 when any ST 2086 field (mdcv_*) is non-zero, else
 * OVT_HDR_KIND_PQ_NO_STATIC; transfer 18 gives OVT_HDR_KIND_HLG; transfer 1, 6, 13, 14 or 15, or primaries 1, 5 or
 * 6, give OVT_HDR_KIND_SDR; anything else, and NULL, gives OVT_HDR_KIND_UNKNOWN. MaxCLL and MaxFALL alone do not
 * make HDR10. Pure: no allocation; ovt_last_error() is cleared. Use it on the description of ovt_stream_color() or of a
 * decoded picture; a container's HdrMetadata.kind may also see a DV RPU or HDR10+ SEI the description does not carry.
 */
OVT_API ovt_HdrKind ovt_color_hdr_kind(const ovt_ColorDescription* desc) OVT_NOEXCEPT;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* OVT_COLOR_H */

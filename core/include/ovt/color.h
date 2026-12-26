// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/color.h
 * @brief Colour description shared by decode, metrics and render (backbone §0.5.6, chapter 12 §12.3.12).
 *
 * ovt_ColorDescription (WI-0.087; ovt/decode.h embeds it in ovt_Picture) and ovt_HdrMeasurement (WI-1.511) are
 * declared; ovt_hdr_measure (WI-3.532) is declared and exported. The other functions of §12.3.12 (ovt_color_to_json,
 * ovt_color_from_json and the three H.273 name lookups) are declared, and added to core/ovt_core.map, by WI-1.514
 * (#1362), the item that implements them, so that no header declares a symbol the library does not export.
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

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* OVT_COLOR_H */

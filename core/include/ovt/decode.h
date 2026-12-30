// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/decode.h
 * @brief Decoded pictures and their plane views (chapter 12 §12.3.9, chapter 06 §6.6.1).
 *
 * WI-0.087 adds the view types ovt_PlaneView, ovt_FrameId and ovt_Picture. WI-2.171c adds the reference
 * counting of ovt_Picture (ovt_picture_ref/ovt_picture_release, D4 b) and the decoder handle (ovt_Decoder,
 * ovt_decoder_*) over the playback decoder table of chapter 07 §7.6.3. WI-2.488b adds ovt_picture_export_plane
 * (chapter 10 §10.8, #1238).
 *
 * Plane memory rules (§6.6.1): planar only; 8-bit samples are one byte, 9–16-bit samples are little-endian
 * 16-bit words with the value in the low bit_depth bits; Residual samples are signed 16-bit, Coefficients
 * signed 32-bit. Rows are stride_bytes apart; bytes past width * sample_bytes in a row are padding with
 * unspecified values.
 */
/* SPEC-ASSUMPTION(#156): the layouts are those of chapter 12 §12.3.9, a superset of backbone
   §0.6.1; the multi-plane ovt_PlaneView of chapter 09 §9.2.2 is a different type that needs another name. */
#ifndef OVT_DECODE_H
#define OVT_DECODE_H

#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/color.h"
#include "ovt/index.h"
#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NOLINTBEGIN(modernize-avoid-c-arrays): a C11 header */
/**
 * One plane of a picture (chapter 12 §12.3.9). Memory pointed to by @c data is owned by the picture or
 * store entry the view came from and is read-only for the caller.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_PlaneView {
  uint32_t struct_size;  /**< sizeof(ovt_PlaneView) (§12.3.1 rule 7); set by the library. */
  const uint8_t* data;   /**< First byte of row 0; NULL for an absent plane. */
  uint32_t width;        /**< In samples of this plane (chroma planes already subsampled). */
  uint32_t height;       /**< In rows of this plane. */
  uint32_t stride_bytes; /**< Row pitch in bytes, >= width * sample_bytes; always use it. */
  uint8_t bit_depth;     /**< 8..16 for samples, 16 for Residual, 32 for Coefficients. */
  uint8_t sample_bytes;  /**< 1 or 2 (little-endian), 4 for Coefficients (int32). */
  uint8_t is_signed;     /**< 1 for Residual and Coefficients, else 0. */
  uint8_t plane;         /**< 0 Y, 1 U, 2 V (3 alpha, future). */
  uint8_t stage;         /**< ovt.fb.PlaneStage, or 0xFE for a metric map. */
  uint8_t reserved[3];   /**< Zero. */
} ovt_PlaneView;

/* ovt/abi/metric_v1.h repeats this type under the same guard (#156, #211). */
#ifndef OVT_FRAME_ID_DEFINED
#define OVT_FRAME_ID_DEFINED
/**
 * Identity of a frame in a stream (backbone §0.5.3). A value type: never extended, no struct_size
 * (§12.3.1 rule 7). @c display_index is -1 for a frame that is never shown.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_FrameId {
  int32_t decode_index;  /**< 0-based position in decode order. */
  int32_t display_index; /**< 0-based position in display order; -1 when never shown. */
} ovt_FrameId;
#endif /* OVT_FRAME_ID_DEFINED */

/**
 * A decoded picture (chapter 12 §12.3.9). Reference counted (D4 b): a function that hands one out through an
 * out-parameter gives the caller one reference, released with ovt_picture_release(). The struct and its
 * planes stay valid, unchanged, until the last reference is released, whatever else happens to the handle
 * that produced it. Every member is read-only for the caller.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_Picture {
  uint32_t struct_size;       /**< sizeof(ovt_Picture) (§12.3.1 rule 7); set by the library. */
  ovt_PlaneView planes[3];    /**< Y, U, V; planes[1..2] are all zero for 4:0:0. */
  uint8_t chroma_format;      /**< 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4. */
  ovt_ColorDescription color; /**< As signalled for this picture. */
  ovt_FrameId id;             /**< Frame identity. */
  int64_t pts;                /**< Presentation time in timebase units. */
  int32_t timebase_num;       /**< Timebase numerator; 0 when unknown. */
  int32_t timebase_den;       /**< Timebase denominator; 0 when unknown. */
  int32_t crop_x;             /**< Conformance window, in luma samples; planes[] are the uncropped picture. */
  int32_t crop_y;             /**< See crop_x. */
  int32_t crop_w;             /**< See crop_x. */
  int32_t crop_h;             /**< See crop_x. */
  uint8_t hw_decoded;         /**< 1 if produced by a hardware decoder (not bit-exact across devices). */
  void* opaque;               /**< Library private: the plane memory owner and the reference count. */
} ovt_Picture;

/* NOLINTEND(modernize-avoid-c-arrays) */

/** +1 on the picture's reference count. Thread-safe. NULL is a no-op. */
OVT_API void ovt_picture_ref(ovt_Picture* picture) OVT_NOEXCEPT;
/** -1; frees the planes and the struct when the count reaches 0. NULL is a no-op. Thread-safe. */
OVT_API void ovt_picture_release(ovt_Picture* picture) OVT_NOEXCEPT;

/**
 * Writes one plane, or the whole picture, of @p picture to the file @p path (chapter 10 §10.8, §12.3.9; WI-2.488b,
 * #1238), from the CPU planes, cropped to the conformance window like `ovt dump --crop`. @p format is "pgm" or "y4m":
 *  - "pgm": @p plane is 0, 1 or 2 and names a present plane. The file is binary PGM: `P5\n<w> <h>\n<maxval>\n` with
 *    maxval = 2^bit_depth - 1 of that plane, then its samples, one byte each up to 8 bits, else two bytes big-endian.
 *  - "y4m": @p plane is negative (every plane). The file is a one-frame YUV4MPEG2 stream written by the builder `ovt
 *    dump --container y4m` uses (§12.2.6): FFmpeg yuv4mpeg chroma tags, `Ip A0:0`, `XCOLORRANGE=`, `XCSITING=` when
 *    known, every plane at the luma depth; so the bytes equal `ovt dump --frames <i> --container y4m` of that frame.
 *    One picture carries no frame rate, so the `F` tag is the §12.2.6 default `25:1`; for a container stream whose
 *    index has timing, `ovt dump` writes the stream rate instead and the two files differ in that tag only.
 * OVT_E_INVALID_ARG for a NULL argument, a format other than "pgm"/"y4m", a "pgm" plane outside 0..2 or absent, or a
 * "y4m" plane >= 0; OVT_E_UNSUPPORTED for signed or 32-bit planes (Residual, Coefficients); OVT_E_IO when the file
 * cannot be created or written (the last error carries the path and the system message; a partial file is removed).
 * The picture is read only; @p format and @p path are owned by the caller and read during the call.
 */
OVT_API ovt_status ovt_picture_export_plane(const ovt_Picture* picture, int plane, const char* format,
                                            const char* path) OVT_NOEXCEPT;

/**
 * A playback decoder over one indexed stream (chapter 12 §12.3.9, chapter 07 §7.6.3). Created by
 * ovt_decoder_open() / ovt_decoder_open_with(), released with ovt_decoder_close(). One thread at a time
 * (§12.3.1 rule 4). Pictures it handed out stay valid after ovt_decoder_close(): they own their planes.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_Decoder ovt_Decoder;

/**
 * Opens a decoder for @p stream, whose index must have been built (ovt_stream_build_index()). @p prefer_hw is 0 for
 * software only, 1 for the platform hardware path when it opens (else the software fallback, logged), 2 for
 * hardware required. The decoder table is libovt-core's builtin copy when it supports the codec, else the one of
 * the registered `ffmpeg` plugin; OVT_E_UNSUPPORTED with DEC-PLUGIN-0001 as the last error when neither has one.
 * A y4m or raw YUV stream (codec Unknown) needs no index and takes the host's raw path instead, decoder id "raw"
 * (chapter 07 §7.6.3 step 0, WI-1.132): every frame is a random access point, pictures own copies of the file's
 * planes, prefer_hw = 1 opens it and logs the fallback at level 2, prefer_hw = 2 is OVT_E_UNSUPPORTED with
 * DEC-PLAY-0003 ("raw pictures have no hardware path"), and a pix_fmt the raw reader refuses (packed, RGB) keeps its
 * OVT_E_UNSUPPORTED and message. OVT_E_INVALID_ARG for a NULL or unindexed stream (not a y4m / raw one) or a
 * prefer_hw outside 0..2.
 */
OVT_API ovt_status ovt_decoder_open(ovt_Stream* stream, int prefer_hw, ovt_Decoder** out) OVT_NOEXCEPT;
/**
 * ovt_decoder_open() with the decoder named: "ffmpeg" or "ffmpeg:\<codec\>" (software),
 * "ffmpeg:\<codec\>_videotoolbox", "ffmpeg:\<codec\>_mediacodec", "ffmpeg:\<codec\>_vaapi" (that hardware path,
 * required) or "dav1d" (AV1 software).
 * \<codec\> is h264, hevc, av1, vp9, vvc or mpeg2 and must match the stream. OVT_E_UNSUPPORTED for any other id.
 * "raw" for a y4m or raw YUV stream (WI-1.132): any other id there, or "raw" on a compressed stream, is
 * OVT_E_UNSUPPORTED with DEC-PLAY-0003.
 */
OVT_API ovt_status ovt_decoder_open_with(ovt_Stream* stream, const char* decoder_id, ovt_Decoder** out) OVT_NOEXCEPT;

/* Values of ovt_DecoderOptions.film_grain (WI-1.507d, #1207). */
#define OVT_FILM_GRAIN_APPLY 0 /**< default: synthesise AV1 film grain (the libaom test vectors, chapter 14 §14.3) */
#define OVT_FILM_GRAIN_SKIP 1  /**< output the pictures without grain (chapter 14 §14.5.3 grain-less references) */

/**
 * How ovt_decoder_open_ex() opens a decoder (§12.3.9; §12.3.1 rule 7: the caller sets struct_size to
 * sizeof(ovt_DecoderOptions), members are only ever appended, and the library reads only the members a smaller
 * struct_size covers). decoder_id, when not NULL, is owned by the caller and read only during the call.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_DecoderOptions {
  uint32_t struct_size;   /**< sizeof(ovt_DecoderOptions), set by the caller */
  uint8_t prefer_hw;      /**< 0 / 1 / 2 exactly as ovt_decoder_open() */
  uint8_t film_grain;     /**< OVT_FILM_GRAIN_APPLY / OVT_FILM_GRAIN_SKIP */
  uint8_t reserved[2];    /**< Zero. */
  const char* decoder_id; /**< NULL: the decoder is chosen as by ovt_decoder_open(); else as by ovt_decoder_open_with()
                               (prefer_hw is then ignored). At offset 8 on every ABI. */
} ovt_DecoderOptions;

/**
 * ovt_decoder_open() / ovt_decoder_open_with() with options (WI-1.507d, #1207): ovt_decoder_open(s, hw, out) is
 * open_ex with {prefer_hw = hw, film_grain = OVT_FILM_GRAIN_APPLY, decoder_id = NULL} and ovt_decoder_open_with(s, id,
 * out) is open_ex with {decoder_id = id, film_grain = OVT_FILM_GRAIN_APPLY}; both are implemented through this
 * function. OVT_E_INVALID_ARG for a NULL @p options or @p out, a NULL stream, an unindexed one (not a y4m / raw stream:
 * its SampleTable is the index, WI-1.132), a struct_size below the v1
 * size (a larger one is accepted and only the known members are read), prefer_hw or film_grain out of range, or
 * non-zero reserved bytes; otherwise the statuses of the two functions above. OVT_FILM_GRAIN_SKIP on a non-AV1 stream
 * is accepted and a no-op; on an AV1 stream the playback table must carry OVT_PLAYBACK_CAP_NO_FILM_GRAIN (chapter 07
 * §7.6.3), else OVT_E_UNSUPPORTED with DEC-PLAY-0003 ("decoder %s cannot disable film grain") as the last error, at
 * open and before any picture; with prefer_hw = 1 the AV1 path is then software only (the fallback is logged at level
 * 2), with prefer_hw = 2 it is OVT_E_UNSUPPORTED with DEC-PLAY-0003, since hardware AV1 paths apply grain.
 * @p options is owned by the caller and read only during the call; *out is owned by the caller (ovt_decoder_close()).
 */
OVT_API ovt_status ovt_decoder_open_ex(ovt_Stream* stream, const ovt_DecoderOptions* options,
                                       ovt_Decoder** out) OVT_NOEXCEPT;
/** The decoder in use, in the form ovt_decoder_open_with() takes ("ffmpeg:h264", "ffmpeg:hevc_videotoolbox",
 *  "dav1d"; "raw" for the host raw path of a y4m / raw stream, never hardware, WI-1.132), for the status bar. Owned by
 *  the handle; "" for NULL. */
OVT_API const char* ovt_decoder_id(const ovt_Decoder* decoder) OVT_NOEXCEPT;
/**
 * Positions the decoder so that the next ovt_decoder_next() returns the picture of @p display_index: decoding restarts
 * at the random access point at or before it (§7.6.3 Seeking), the pictures before the target are dropped. A display
 * index no picture carries (H.265 pictures discarded by NoOutputOfPriorPicsFlag = 1, C.5.2.2) positions on the next
 * output picture. OVT_E_INVALID_ARG outside the stream; OVT_E_UNSUPPORTED (DEC-PLAY-0002) with no random access point.
 * y4m / raw: every frame is a random access point, a direct lookup, outside 0 .. frame_count - 1 is OVT_E_INVALID_ARG
 * (WI-1.132).
 */
OVT_API ovt_status ovt_decoder_seek(ovt_Decoder* decoder, int display_index) OVT_NOEXCEPT;
/**
 * The next picture in display order; OVT_OK with *out == NULL at the end of the stream. *out carries one reference
 * (ovt_picture_release()). A damaged access unit is logged once as DEC-PLAY-0001 (Warn) and decoding goes on;
 * OVT_E_CORRUPT (null *out, DEC-PLAY-0001 in the last error) when the decoder rejected every access unit since the last
 * random access point, and at the end of the stream when access units were pushed since the last output frame and none
 * produced a picture, even if the decoder took them without an error (§7.6.3). A seek into a display index no picture
 * carries at the very end of a stream that did decode frames still ends with OVT_OK and a NULL picture.
 */
OVT_API ovt_status ovt_decoder_next(ovt_Decoder* decoder, ovt_Picture** out) OVT_NOEXCEPT;
/** ovt_decoder_seek() + ovt_decoder_next(); OVT_E_CORRUPT when the stream ends before the target. */
OVT_API ovt_status ovt_decoder_frame(ovt_Decoder* decoder, int display_index, ovt_Picture** out) OVT_NOEXCEPT;
/** Releases the decoder. Pictures still referenced by the caller remain valid. NULL is a no-op. */
OVT_API void ovt_decoder_close(ovt_Decoder* decoder) OVT_NOEXCEPT;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* OVT_DECODE_H */

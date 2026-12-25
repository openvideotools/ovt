/* SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
 * SPDX-License-Identifier: BSD-2-Clause */
/**
 * @file ovt/abi/playback_decoder_v1.h
 * @brief Playback decoder table, version 1 (chapter 7 §7.6.3 "Playback decoders", WI-2.171). OVT-private.
 *
 * The second entry point of ovt-plugin-ffmpeg: `ovt_playback_decoder_v1()` returns the table through which
 * libovt-core's `decode` module (ovt/decode.h, `ovt_decoder_*`) drives libavcodec's playback decoders with hardware
 * acceleration (VideoToolbox, MediaCodec, VA-API) and the software fallback (ADR-009). The same sources are compiled
 * into libovt-core against the core FFmpeg flavour (the default build keeps the playback decoders in core, ADR-015
 * owner decision of 2026-11-12), so the table is first looked up in core and then, for a codec the core flavour
 * cannot decode (the `OVT_PATENT_CODECS_IN_CORE=OFF` split build), resolved with `dlsym` from the loaded
 * `libovt_plugin_ffmpeg` (chapter 13 §13.3.3). It is OVT-private: no third-party plugin implements it, and a change
 * makes playback_decoder_v2.h (chapter 12 §12.3.2). Like the other ABI headers it is self-contained C11 and
 * BSD-2-Clause, so the plugin links no part of libovt-core (chapter 0 §0.6.2).
 *
 * Division of labour (chapter 7 §7.6.3, ruled in #1040 and #1055: the table takes packets instead of a stream): the
 * HOST owns the container and the StreamIndex (one packet per indexed frame in decode order with pts = dts = opaque =
 * decode_index, the §7.5.3 A3 parameter sets first, seeking to the RAP of §7.6.3, `FrameId` from `opaque`); the
 * DECODER owns the codec: it receives Annex B / OBU packets with no `codec_private` (or, from another host, libavformat
 * packets with the `avcC`/`hvcC` extradata), chooses the hardware or software path, and hands back decoded frames with
 * the packet timing (`pts`, `opaque`) the host gave it, so that the host never looks inside a codec and the decoder
 * never looks inside a container. One decoder instance is driven by one thread at a time; every entry point is
 * noexcept (a C++ implementation catches every exception and returns OVT_E_PLUGIN); malformed packets never crash
 * the decoder (OVT_E_CORRUPT, the stream goes on). Both structs begin with `uint32_t struct_size` (D4): the
 * implementation sets sizeof() of the struct it was compiled with, and the host checks it before reading a member.
 * Members are appended to the structs, never inserted (`open_flags`, `caps`: WI-1.507d, #1207), so a v1 table and a
 * later host, or the other way round, read each other's structs up to the size the peer declares; the version stays 1.
 */
#ifndef OVT_ABI_PLAYBACK_DECODER_V1_H
#define OVT_ABI_PLAYBACK_DECODER_V1_H

/* A C11 header (chapter 12 §12.3.1 rule 1): C typedefs, C headers and (void) prototypes on purpose. */
/* NOLINTBEGIN(modernize-use-using,modernize-deprecated-headers,modernize-redundant-void-arg,modernize-avoid-c-arrays)
 */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ovt_status and ovt_Buffer, identical to ovt/status.h (chapter 12 §12.3.3). They are repeated here so that
 * this header needs no LGPL header; the shared guard makes either include order work (#211, as in
 * ovt/abi/analysis_decoder_v1.h). A CTest check keeps the copies textually identical. */
#ifndef OVT_STATUS_TYPES_DEFINED
#define OVT_STATUS_TYPES_DEFINED
/** Result of every fallible call. Values are never renumbered; new values are appended. */
typedef enum ovt_status {
  OVT_OK = 0,
  OVT_E_INVALID_ARG,
  OVT_E_IO,
  OVT_E_UNSUPPORTED,
  OVT_E_CORRUPT,
  OVT_E_NOMEM,
  OVT_E_CANCELLED,
  OVT_E_PLUGIN,
  OVT_E_INTERNAL
} ovt_status;

/** A byte span. Exempt from the struct_size rule (chapter 12 §12.3.1 rule 7); never extended. */
typedef struct ovt_Buffer {
  const uint8_t* data;
  size_t size;
} ovt_Buffer;
#endif /* OVT_STATUS_TYPES_DEFINED */

/* ovt_ColorDescription, identical to ovt/color.h (backbone §0.5.6); same shared-guard scheme. */
#ifndef OVT_COLOR_DESCRIPTION_DEFINED
#define OVT_COLOR_DESCRIPTION_DEFINED
/**
 * Colour description of a picture or stream (backbone §0.5.6). Code points are ITU-T H.273 values; 0 in a
 * static HDR metadata field means "absent". Frozen: ovt_Picture and ovt_MetricPlanes embed it by value (#156).
 */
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

/** The ABI version this header describes; ovt_PlaybackDecoderApi.abi_version MUST equal it. */
#define OVT_PLAYBACK_ABI_VERSION 1

/* Values of ovt_PlaybackOpen.prefer_hw (chapter 12 §12.3.9 ovt_decoder_open). */
#define OVT_PLAYBACK_SOFTWARE 0   /**< software decoders only */
#define OVT_PLAYBACK_PREFER_HW 1  /**< the platform hardware path when it opens, else the software fallback */
#define OVT_PLAYBACK_REQUIRE_HW 2 /**< the hardware path or OVT_E_UNSUPPORTED (ovt doctor probes) */

/* Bits of ovt_PlaybackOpen.hw_mask: the hardware paths the host allows (chapter 7 §7.6.3 table). All bits set means
 * "whatever this platform has"; a test clears bits to force a fallback. */
#define OVT_PLAYBACK_HW_VIDEOTOOLBOX (1u << 0) /**< macOS: AV_HWDEVICE_TYPE_VIDEOTOOLBOX */
#define OVT_PLAYBACK_HW_MEDIACODEC (1u << 1)   /**< Android: the *_mediacodec decoders (NDK AMediaCodec) */
#define OVT_PLAYBACK_HW_VAAPI (1u << 2)        /**< Linux: AV_HWDEVICE_TYPE_VAAPI on /dev/dri/renderD128 */
#define OVT_PLAYBACK_HW_ALL 0xFFFFFFFFu        /**< every path this platform has (the normal value) */

/* Bits of ovt_PlaybackOpen.open_flags (WI-1.507d, #1207). */
#define OVT_PLAYBACK_OPEN_NO_FILM_GRAIN                                \
  (1u << 0) /**< AV1: output the pictures without film-grain synthesis \
                  (chapter 14 §14.5.3 grain-less references) */
/* Bits of ovt_PlaybackDecoderApi.caps (WI-1.507d, #1207). */
#define OVT_PLAYBACK_CAP_NO_FILM_GRAIN                                               \
  (1u << 0) /**< open() honours OVT_PLAYBACK_OPEN_NO_FILM_GRAIN for AV1 (libavcodec: \
                  export_side_data FILM_GRAIN; dav1d: apply_grain = 0) */

/* Bits of ovt_PlaybackDecoderApi.push() flags. */
#define OVT_PLAYBACK_PKT_KEY (1u << 0) /**< the packet starts at a random access point (AV_PKT_FLAG_KEY) */

/** One decoder instance, opaque to the host. Created by open(), released by close(). */
typedef struct ovt_PlaybackDecoder ovt_PlaybackDecoder;

/** The host's logger: @p level is the chapter 0 §0.6.1 level (0 trace .. 5 fatal); @p msg is NUL-terminated. */
typedef void (*ovt_playback_log_fn)(int level, const char* msg, void* user);

/**
 * How the host opens a decoder. Owned by the host and valid only during open(): the decoder copies what it keeps.
 * The host sets struct_size to sizeof(ovt_PlaybackOpen) (rule 7: a caller-allocated input struct).
 */
typedef struct ovt_PlaybackOpen {
  uint32_t struct_size;         /**< sizeof(ovt_PlaybackOpen), set by the host */
  uint8_t codec;                /**< ovt.fb.Codec of the stream: 1 H264, 2 H265, 3 AV1, 4 VP9, 5 H266, 6 MPEG2 */
  uint8_t prefer_hw;            /**< OVT_PLAYBACK_SOFTWARE / PREFER_HW / REQUIRE_HW */
  uint8_t reserved[2];          /**< Zero. */
  uint32_t hw_mask;             /**< OVT_PLAYBACK_HW_* bits the decoder may try; OVT_PLAYBACK_HW_ALL normally */
  const uint8_t* codec_private; /**< AVCodecParameters.extradata of the stream (avcC/hvcC/av1C/vpcC, or an Annex B
                                     parameter-set prefix); NULL for an elementary stream. Valid only during open(). */
  size_t codec_private_size;    /**< Length of codec_private in bytes. */
  int32_t timebase_num;         /**< Time base of every pts/dts passed to push(): seconds per tick = num/den. */
  int32_t timebase_den;         /**< 0/0 when the stream has no timing (elementary streams count packets). */
  int32_t threads;              /**< Worker-thread budget of the software decoder; 0 = libavcodec's automatic choice. */
  uint32_t coded_width;         /**< Hint from the StreamIndex / container (0 = unknown); only informative. */
  uint32_t coded_height;        /**< Hint like coded_width. */
  void* java_vm;                /**< Android: the JavaVM* MediaCodec needs (av_jni_set_java_vm); NULL elsewhere. */
  ovt_playback_log_fn log;      /**< Host logger for the "hardware path failed, falling back" lines; may be NULL. */
  void* log_user;               /**< Passed to log(). */
  uint32_t open_flags;          /**< OVT_PLAYBACK_OPEN_* bits (appended after v1 of this header, WI-1.507d, #1207): a
                                     decoder reads it only when struct_size covers it; a bit a decoder does not know
                                     is ignored by it, which is why the host checks caps before setting a bit here. */
} ovt_PlaybackOpen;

/**
 * One decoded frame handed out by next(). Filled by the decoder into the host's struct; the host sets struct_size
 * to sizeof(ovt_PlaybackFrame) before the call (rule 7). The sample memory is owned by the frame reference `ref`:
 * it stays valid, unchanged, until the host calls frame_release(ref), whatever happens to the decoder (close()
 * included), so that a reference-counted ovt_Picture outlives the ovt_Decoder (chapter 12 §12.3.9).
 *
 * Layout (chapter 6 §6.6.1 rules, with one relaxation): planar Y, U, V with `sample_bytes` 1 (8-bit) or 2
 * (little-endian 16-bit words holding the value in the low `bit_depth` bits); `data[1..2]` are NULL for 4:0:0.
 * `semi_planar == 1` is the hardware paths' NV12 / P010 output: `data[1]` holds interleaved Cb,Cr pairs with
 * `stride[1]` and `data[2]` is NULL; the host's `decode` module de-interleaves before anything crosses the C API
 * (§6.6.1 rule 1). Sizes are the coded (uncropped) picture; the crop_* fields are the conformance window.
 */
typedef struct ovt_PlaybackFrame {
  uint32_t struct_size;   /**< sizeof(ovt_PlaybackFrame), set by the host */
  const uint8_t* data[3]; /**< Row 0 of Y, U, V (or of Y and the interleaved UV plane). */
  uint32_t stride[3];     /**< Row pitch in bytes of each plane; always use it. */
  uint32_t width;         /**< Coded luma width in samples. */
  uint32_t height;        /**< Coded luma height in samples. */
  uint8_t chroma_format;  /**< 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4 (also for planar RGB, matrix 0). */
  uint8_t bit_depth;      /**< 8..16. */
  uint8_t sample_bytes;   /**< 1 or 2. */
  uint8_t semi_planar;    /**< 1: data[1] is interleaved Cb/Cr (NV12 / P010), else planar. */
  uint8_t hw_decoded;     /**< 1 when a hardware decoder produced the samples (not bit-exact across devices). */
  uint8_t key_frame;      /**< AVFrame.flags & AV_FRAME_FLAG_KEY. */
  uint8_t reserved[2];    /**< Zero. */
  uint32_t crop_left;     /**< Conformance window in luma samples (AVFrame.crop_left). */
  uint32_t crop_top;      /**< AVFrame.crop_top. */
  uint32_t crop_right;    /**< AVFrame.crop_right. */
  uint32_t crop_bottom;   /**< AVFrame.crop_bottom. */
  int64_t pts;            /**< Presentation time stamp of the packet that started this frame (push()'s pts). */
  int64_t pkt_dts;        /**< Decode time stamp of that packet (push()'s dts), INT64_MIN when none. */
  int64_t opaque; /**< push()'s opaque of that packet (the host's packet ordinal), via AV_CODEC_FLAG_COPY_OPAQUE. */
  ovt_ColorDescription color; /**< Context and frame scalars (§7.6.3 colour table; WI-2.172 adds the side data). */
  void* ref;                  /**< The frame reference to pass to frame_release(); NULL when no frame was ready. */
} ovt_PlaybackFrame;

/** The function table. Static and immutable; owned by the implementation and valid until process exit. */
typedef struct ovt_PlaybackDecoderApi {
  uint32_t struct_size; /**< sizeof(ovt_PlaybackDecoderApi) as compiled into the implementation (D4) */
  uint32_t abi_version; /**< OVT_PLAYBACK_ABI_VERSION */
  /** What this implementation is, for `ovt plugins` / `ovt doctor`: "ffmpeg n7.1.1 (libavcodec 61.19.100)";
   *  static, never NULL. */
  const char* (*describe)(void);
  /** True when @p codec (ovt.fb.Codec) has a decoder in the linked libavcodec (software or hardware), so that the
   *  host can pick the core table or the plugin's without opening a decoder. */
  int (*supports)(uint8_t codec);
  /** Opens a decoder for @p open. Hardware (prefer_hw 1) is attempted first on the paths of hw_mask the platform
   *  has; a failure to open it is logged at level 2 and the software decoder takes over (REQUIRE_HW returns
   *  OVT_E_UNSUPPORTED instead). OVT_E_UNSUPPORTED when no decoder exists for the codec, OVT_E_INVALID_ARG for a bad
   *  struct, OVT_E_NOMEM. On success *out is owned by the host and released with close(). */
  ovt_status (*open)(const ovt_PlaybackOpen* open, ovt_PlaybackDecoder** out);
  /** Releases a decoder; frames the host still references stay valid (they own their samples). */
  void (*close)(ovt_PlaybackDecoder*);
  /** The chosen path for the status bar, owned by the decoder: "h264 / videotoolbox", "av1 / libdav1d",
   *  "hevc / software". Never NULL for an open decoder. */
  const char* (*info)(const ovt_PlaybackDecoder*);
  /** 1 when the decoder runs on a hardware path, else 0. */
  int (*is_hardware)(const ovt_PlaybackDecoder*);
  /** Feeds one packet (one access unit / temporal unit as libavformat delivers it; the bytes are valid only during
   *  the call). @p pts / @p dts are in the open() time base (INT64_MIN = none), @p opaque travels to the frame
   *  this packet starts, @p flags are OVT_PLAYBACK_PKT_* bits. Decoded frames queue up for next(). Returns OVT_OK,
   *  OVT_E_CORRUPT when libavcodec rejected the packet (the decoder stays usable), OVT_E_NOMEM. */
  ovt_status (*push)(ovt_PlaybackDecoder*, const uint8_t* data, size_t size, int64_t pts, int64_t dts, int64_t opaque,
                     uint32_t flags);
  /** Signals end of input: the delayed frames come out of next(), then next() reports end of stream. A reset()
   *  makes the decoder accept packets again. */
  ovt_status (*flush)(ovt_PlaybackDecoder*);
  /** After a seek: avcodec_flush_buffers, every queued frame dropped; the next packet starts a random access
   *  point. Frames already handed out are unaffected. */
  ovt_status (*reset)(ovt_PlaybackDecoder*);
  /** The next decoded frame in output (display) order. Returns OVT_OK with out->ref == NULL when no frame is
   *  ready (push more, or the stream ended after flush()). A picture libavcodec dropped as damaged is skipped
   *  (push() reported it as OVT_E_CORRUPT). OVT_E_INVALID_ARG for a struct_size below v1, OVT_E_NOMEM. A hardware
   *  frame is copied to CPU memory here (av_hwframe_transfer_data); the copy is the frame's memory. */
  ovt_status (*next)(ovt_PlaybackDecoder*, ovt_PlaybackFrame* out);
  /** Returns a frame reference obtained from next(). Independent of the decoder: valid after close(). NULL is a
   *  no-op. */
  void (*frame_release)(void* ref);
  /** OVT_PLAYBACK_CAP_* bits (appended after v1 of this header, WI-1.507d, #1207): the host reads it only when
   *  struct_size covers it; a table compiled against v1 has no caps. */
  uint32_t caps;
} ovt_PlaybackDecoderApi;

/** Default visibility for the plugin's exported symbols, so plugins can build with hidden visibility. */
#ifndef OVT_PLUGIN_EXPORT
#if defined(__GNUC__) || defined(__clang__)
#define OVT_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define OVT_PLUGIN_EXPORT
#endif
#endif

/**
 * The playback entry point of ovt-plugin-ffmpeg (chapter 7 §7.6.3; next to ovt_analysis_decoder_v1 and
 * ovt_plugin_describe, chapter 13 §13.3.3). Returns the static table, owned by the plugin and valid until the
 * library is unloaded; never NULL for a working plugin. noexcept. libovt-core's own copy (built against the core
 * FFmpeg flavour) is not exported: the host reaches it as ovt_playback_decoder_v1_builtin() inside the library.
 */
OVT_PLUGIN_EXPORT const ovt_PlaybackDecoderApi* ovt_playback_decoder_v1(void);

#ifdef __cplusplus
}
#endif
/* NOLINTEND(modernize-use-using,modernize-deprecated-headers,modernize-redundant-void-arg,modernize-avoid-c-arrays) */

#endif /* OVT_ABI_PLAYBACK_DECODER_V1_H */

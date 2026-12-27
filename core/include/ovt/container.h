// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/container.h
 * @brief Container module C API: open a file, sniff its format, read the box tree and the byte service
 *        (chapter 12 §12.3.7, chapter 08 §8.8).
 *
 * WI-1.200 declares the whole §12.3.7 symbol set; every function except ovt_container_open(),
 * ovt_container_open_format(), ovt_container_format(), ovt_container_tree(), ovt_container_track_count(),
 * ovt_container_size() and ovt_container_close() returns OVT_E_UNSUPPORTED until the work item that owns it
 * lands (WI-1.201 onwards, WI-1.234). The header text is finalised by WI-1.511.
 *
 * Ownership (chapter 12 §12.3.1 rule 3): an ovt_Buffer returned through an out-parameter is owned by the
 * caller and released with ovt_buffer_free(); ovt_container_tree() is the single by-value return and its
 * buffer is owned by the handle.
 */
#ifndef OVT_CONTAINER_H
#define OVT_CONTAINER_H

#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/color.h"
#include "ovt/io.h"
#include "ovt/jobs.h"
#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque container handle. Created by ovt_container_open*(), released with ovt_container_close(). */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_Container ovt_Container;

/**
 * Sniffs the format of @p file (chapter 08 §8.6.1) and opens it. On success *@p out is owned by the caller.
 * Returns OVT_E_UNSUPPORTED when the format is unknown or not yet readable, and OVT_E_INVALID_ARG for a NULL
 * argument or for a headerless raw file (use ovt_container_open_format()). @p file must outlive the container.
 */
OVT_API ovt_status ovt_container_open(ovt_File* file, ovt_Container** out) OVT_NOEXCEPT;

/**
 * Opens @p file as @p format ("isobmff", "ivf", "annexb", "obu", "y4m", "raw"; phase 4: "ts", "mkv") without
 * sniffing. @p raw_format ("WxH:pix_fmt[:num/den]") is the explicit format of "raw" and ignored otherwise; NULL for
 * "raw" runs the sidecar and the filename/size heuristics (chapter 08 §8.6.6) and fails with OVT_E_INVALID_ARG unless
 * exactly one format remains; @p codec_hint
 * ("h264", "h265", "av1") may be NULL. Strings are borrowed for the call.
 */
OVT_API ovt_status ovt_container_open_format(ovt_File* file, const char* format, const char* raw_format,
                                             const char* codec_hint, ovt_Container** out) OVT_NOEXCEPT;

/** Phase 4 (WI-4.210): opens a DASH MPD or HLS playlist (local path, file:// or http(s) URL) as one virtual file of its
 * init and media segments. @p variant_selector is NULL (first video Representation; HLS: the highest-bandwidth
 * variant), a Representation id or a zero-based index. Returns OVT_E_INVALID_ARG for a NULL argument or an unknown
 * selector, OVT_E_IO when the manifest or a segment cannot be fetched (including any http(s) fetch under
 * OVT_OFFLINE=1), and OVT_E_CORRUPT when the manifest does not parse,
 * and OVT_E_UNSUPPORTED when the segments are neither ISOBMFF nor MPEG-TS. */
OVT_API ovt_status ovt_container_open_manifest(const char* url_or_path, const char* variant_selector,
                                               ovt_Container** out) OVT_NOEXCEPT;

/** The format name ("isobmff", "ivf", "annexb", "obu", "y4m", "raw"). Static string, never NULL for a valid handle. */
OVT_API const char* ovt_container_format(const ovt_Container* container) OVT_NOEXCEPT;

/**
 * The ContainerTree FlatBuffer. By-value return: owned by the handle, valid until the next expand or close;
 * MUST NOT be freed. Unexpanded boxes carry CNT-0007 (chapter 08 §8.5).
 */
OVT_API ovt_Buffer ovt_container_tree(ovt_Container* container) OVT_NOEXCEPT;

/** Decodes the fields and children of the box at @p box_offset. Invalidates the tree buffer. */
OVT_API ovt_status ovt_container_expand(ovt_Container* container, uint64_t box_offset) OVT_NOEXCEPT;
/** Expands everything except mdat payloads. @p job may be NULL. */
OVT_API ovt_status ovt_container_expand_all(ovt_Container* container, ovt_Job* job) OVT_NOEXCEPT;
/** Number of tracks (0 until the readers land). */
OVT_API int ovt_container_track_count(const ovt_Container* container) OVT_NOEXCEPT;
/** TrackInfo FlatBuffer of one track; *@p out is caller-owned. */
OVT_API ovt_status ovt_container_track_info(ovt_Container* container, int track_index, ovt_Buffer* out) OVT_NOEXCEPT;
/** SampleTable FlatBuffer; @p count 0 = all; *@p out is caller-owned.
 *  @p first > TrackInfo.sample_count: OVT_E_INVALID_ARG (ovt_last_error() names both numbers); @p first ==
 *  sample_count: an empty table and OVT_OK; a @p count past the end is clamped; OVT_E_UNSUPPORTED only when the
 *  format has no sample table (chapter 12 §12.3.7, #1671). */
OVT_API ovt_status ovt_container_sample_table(ovt_Container* container, int track_index, uint32_t first, uint32_t count,
                                              ovt_Buffer* out) OVT_NOEXCEPT;
/** FragmentTimeline FlatBuffer; @p job may be NULL; *@p out is caller-owned. */
OVT_API ovt_status ovt_container_fragments(ovt_Container* container, int track_index, ovt_Job* job,
                                           ovt_Buffer* out) OVT_NOEXCEPT;
/** EncryptionInfo FlatBuffer; @p count 0 = all; *@p out is caller-owned. @p first and @p count follow the
 *  ovt_container_sample_table rule (#1671): past the last sample is OVT_E_INVALID_ARG, at it an empty view. */
OVT_API ovt_status ovt_container_encryption(ovt_Container* container, int track_index, uint64_t first, uint64_t count,
                                            ovt_Buffer* out) OVT_NOEXCEPT;
/** HdrMetadata FlatBuffer; @p job and @p out_color may be NULL; *@p out is caller-owned. */
OVT_API ovt_status ovt_container_hdr_metadata(ovt_Container* container, int track_index, ovt_Job* job, ovt_Buffer* out,
                                              ovt_ColorDescription* out_color) OVT_NOEXCEPT;
/**
 * EditList FlatBuffer of one track (chapter 08 §8.4.2): the resolved presentation timeline with per-segment sample
 * ranges. OVT_OK for a track without `elst`: its list holds the one implicit normal segment of §8.4.2 step 1 (media
 * time 0, rate 1, `implied_start_offset` 0). Needs the sample table, so it
 * takes a job like ovt_container_fragments(); @p job may be NULL. OVT_E_INVALID_ARG for NULL or a bad track;
 * OVT_E_UNSUPPORTED for a format without edit lists; OVT_E_CANCELLED, OVT_E_NOMEM, OVT_E_IO as the siblings.
 * *@p out is caller-owned (chapter 12 §12.3.7, WI-4.216b, #1304).
 */
OVT_API ovt_status ovt_container_edit_list(ovt_Container* container, int track_index, ovt_Job* job,
                                           ovt_Buffer* out) OVT_NOEXCEPT;
/**
 * TsTiming FlatBuffer (chapter 06 §6.4; MPEG-TS only): the PCR points of `pcr_pid`, one TsPtsPoint per PES and the
 * bitrate per PID. OVT_E_UNSUPPORTED for every other format; @p job may be NULL; *@p out is caller-owned
 * (chapter 12 §12.3.7, WI-4.216b, #1304).
 */
OVT_API ovt_status ovt_container_ts_timing(ovt_Container* container, ovt_Job* job, ovt_Buffer* out) OVT_NOEXCEPT;
/** Phase 4 (WI-4.213): HEIF/AVIF items. *@p out is a ContainerRoot FlatBuffer that carries only `items` (the ItemInfo
 *  table; empty for an ISOBMFF file without HEIF items); OVT_E_UNSUPPORTED for other formats. Caller-owned. */
OVT_API ovt_status ovt_container_items(ovt_Container* container, ovt_Buffer* out) OVT_NOEXCEPT;
/** Phase 4 (WI-4.213): the bytes of one HEIF/AVIF item (its extents, concatenated); *@p out is caller-owned.
 *  OVT_OK; OVT_E_INVALID_ARG for a NULL argument or an @p item_id the file does not list; OVT_E_UNSUPPORTED for a
 *  format without items, an item with no extents (construction method 2, an external data reference) or an item
 *  over 1 GiB; OVT_E_CORRUPT when an extent lies outside the file or the `idat` (CNT-8003). A zero-length item is
 *  OVT_OK with an empty buffer; a read error gives OVT_E_IO, an allocation failure OVT_E_NOMEM. */
OVT_API ovt_status ovt_container_item_bytes(ovt_Container* container, uint32_t item_id, ovt_Buffer* out) OVT_NOEXCEPT;
/** The chapter 08 §8.5 validation levels (WI-1.224h). */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef enum ovt_ValidationLevel {
  OVT_VALIDATION_QUICK = 0,    /**< §8.5 groups 0 and 1 only (CNT-0xxx, CNT-1xxx). */
  OVT_VALIDATION_STANDARD = 1, /**< Every rule that needs no sample reads; what ovt_container_validate returns. */
  OVT_VALIDATION_DEEP = 2      /**< Standard plus the §8.5 Deep rows (sample and sidx target reads). */
} ovt_ValidationLevel;
/** Validation findings as a DiagnosticList; *@p out is caller-owned. Runs the chapter 08 validation rules of the
 *  container's format at @p level (§8.5) and returns every finding, the open-time diagnostics of the format's reader
 *  included (at OVT_VALIDATION_QUICK those of groups 0 and 1 only), in file order (offset, then code); the output is
 *  deterministic and does not depend on earlier calls. A list holds at most 10 000 entries at every level: when more
 *  findings exist, its last entry is CNT-0112 with the exact counts. OBU and MPEG-TS have no level-specific rows and
 *  return the Standard list at every level. @p job may be NULL; cancellation is observed between boxes (ISOBMFF) and
 *  between OBUs (OBU) and returns OVT_E_CANCELLED with *@p out left {NULL, 0}. Progress: ISOBMFF reports the expanded
 *  boxes ("expand"), then the rule passes ("rules"); OBU the walked bytes over the file size ("validate"). OVT_OK, with
 *  a possibly empty list, for a format with chapter 08 rules (isobmff, obu, mpegts); OVT_E_UNSUPPORTED for a format
 *  without (annexb, ivf, y4m, raw, ebml, hls, dash); OVT_E_INVALID_ARG for a NULL argument or a @p level outside
 *  0..2; OVT_E_NOMEM or OVT_E_IO as usual. */
OVT_API ovt_status ovt_container_validate_ex(ovt_Container* container, ovt_ValidationLevel level, ovt_Job* job,
                                             ovt_Buffer* out) OVT_NOEXCEPT;
/** ovt_container_validate_ex(@p container, OVT_VALIDATION_STANDARD, NULL, @p out). */
OVT_API ovt_status ovt_container_validate(ovt_Container* container, ovt_Buffer* out) OVT_NOEXCEPT;
/**
 * Track ↔ stream matching check (chapter 08 §8.1.4; `ovt probe --demux-check`, WI-1.232b). Opens the libavformat
 * demuxer over the container's file for the duration of the call, matches its streams to the tracks and reads the
 * packets of the matched streams against the sample tables; the CNT-0901..0904 findings come back as a DiagnosticList
 * (root identifier "OVTD", not size-prefixed), empty when everything matches. *@p out is caller-owned. Returns
 * OVT_E_UNSUPPORTED when the format has no libavformat demuxer (headerless raw video), OVT_E_CORRUPT when libavformat
 * rejects the bytes. Not thread-safe with other calls on @p container (chapter 12 §12.3.1 rule 4): the call shares the
 * handle's file.
 */
OVT_API ovt_status ovt_container_demux_check(ovt_Container* container, ovt_Buffer* out) OVT_NOEXCEPT;
/** The CNT-* registry of chapter 08 §8.5; no handle needed; *@p out is caller-owned. */
OVT_API ovt_status ovt_container_list_diagnostics(ovt_Buffer* out) OVT_NOEXCEPT;

/** Byte service (chapter 08 §8.8): copies up to @p len (at most 1 MiB) bytes at @p offset; *@p out is caller-owned. */
OVT_API ovt_status ovt_container_bytes(ovt_Container* container, uint64_t offset, uint32_t len,
                                       ovt_Buffer* out) OVT_NOEXCEPT;
/** Maps a file offset to the innermost box containing it. */
OVT_API ovt_status ovt_container_box_at(ovt_Container* container, uint64_t offset, uint64_t* out_box_offset,
                                        int* out_depth) OVT_NOEXCEPT;
/** Which segment a logical offset belongs to; JSON in *@p out_json (caller-owned). */
OVT_API ovt_status ovt_container_segment_for_offset(ovt_Container* container, uint64_t offset,
                                                    ovt_Buffer* out_json) OVT_NOEXCEPT;
/** File size in bytes; 0 for a NULL handle. Never fails. */
OVT_API uint64_t ovt_container_size(const ovt_Container* container) OVT_NOEXCEPT;
/** Page-cache and parse statistics as JSON in *@p out_json (caller-owned). */
OVT_API ovt_status ovt_container_stats_json(ovt_Container* container, ovt_Buffer* out_json) OVT_NOEXCEPT;

/** Releases the container. A NULL pointer is ignored. Only after every stream opened on it is closed. */
OVT_API void ovt_container_close(ovt_Container* container) OVT_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* OVT_CONTAINER_H */

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/analysis.h
 * @brief Block-level analysis C API: one GOP-local analysis session per stream and plugin (chapter 12 §12.3.10,
 *        chapter 07 §7.5, backbone §0.6.1).
 *
 * WI-2.151 declares the whole `ovt_Analysis` block of §12.3.10 and implements ovt_analysis_open(),
 * ovt_analysis_plugin_id(), ovt_analysis_caps(), ovt_analysis_frame(), ovt_analysis_plane(),
 * ovt_analysis_plane_copy() and ovt_analysis_close(). WI-2.523 implements ovt_analysis_range() and the
 * ANA-LRU-0001 diagnostic of the plane LRU. Plugin discovery (ovt/plugins.h, §12.3.11) is WI-2.520; until then the
 * search path is $OVT_PLUGIN_PATH and the platform defaults of chapter 07 §7.5.1. WI-2.521d adds the verify handle
 * (ovt_Verify, ovt_verify_open() … ovt_verify_close(); chapter 07 §7.6.4, #1289) over two ovt_Analysis handles.
 *
 * Ownership (chapter 12 §12.3.1 rule 3): the FrameAnalysis of ovt_analysis_frame() and the copy of
 * ovt_analysis_plane_copy() are owned by the caller and released with ovt_buffer_free(). The memory an
 * ovt_PlaneView of ovt_analysis_plane() points to is owned by the handle and stays valid until the next
 * ovt_analysis_frame() / ovt_analysis_range() call on that handle or ovt_analysis_close() (chapter 06 §6.6.3 and
 * backbone §0.7 rule 3: a plane LRU of 4 frames per open stream, 2 on Android, evicted frame by frame, so the
 * blob ids of one frame are all resident or all evicted). Thread-safety (rule 4, FR-API-005): an ovt_Analysis is
 * used by one thread at a time; a concurrent call aborts in debug builds with "ovt_Analysis used from two threads"
 * and returns OVT_E_INVALID_ARG in release builds.
 */
#ifndef OVT_ANALYSIS_H
#define OVT_ANALYSIS_H

#include <stddef.h> /* NOLINT(modernize-deprecated-headers): a C11 header */
#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/jobs.h"
#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque analysis handle: bound to one stream and one plugin. Released with ovt_analysis_close(). */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_Analysis ovt_Analysis;

/**
 * Opens an analysis session on @p stream, whose StreamIndex must have been built (ovt_stream_build_index());
 * OVT_E_INVALID_ARG otherwise. @p plugin_id names a registered plugin whose codec is the stream's, or is NULL for
 * the default plugin of the codec (chapter 07 §7.5.1 default_for; OVT_E_UNSUPPORTED with DEC-PLUGIN-0001 logged
 * when none is registered; an unknown id or a plugin for another codec is OVT_E_INVALID_ARG). The session owns
 * the stream's PictureStore (chapter 06 §6.6.3 budgets are per open stream). @p stream must outlive the session.
 */
OVT_API ovt_status ovt_analysis_open(ovt_Stream* stream, const char* plugin_id, ovt_Analysis** out) OVT_NOEXCEPT;
/** The id of the plugin the session uses (handle-owned string); NULL for NULL. */
OVT_API const char* ovt_analysis_plugin_id(const ovt_Analysis* analysis) OVT_NOEXCEPT;
/** The plugin's capabilities (owned by the plugin for the life of the process); NULL for NULL. */
OVT_API const ovt_AnalysisCaps* ovt_analysis_caps(const ovt_Analysis* analysis) OVT_NOEXCEPT;

/**
 * Decodes from the nearest random access point up to @p decode_index (GOP-local, ADR-009), reusing the warm
 * decoder when the request continues the current GOP (chapter 07 §7.5.3), and returns that frame's FrameAnalysis
 * (not size-prefixed) in *@p out, caller-owned. @p plane_stage_mask has one bit per ovt.fb.PlaneStage value; the
 * delivered planes are listed in FrameAnalysis.planes[] with the blob ids of chapter 06 §6.6.2 and are read with
 * ovt_analysis_plane(); a requested stage the plugin cannot deliver adds the Info diagnostic ANA-0001. @p job is
 * nullable; cancellation is observed between frames and returns OVT_E_CANCELLED with the decoder kept for reuse.
 * Errors: OVT_E_INVALID_ARG for a decode index outside the index; OVT_E_UNSUPPORTED with ANA-0005/0006/0007/0012
 * (no RAP, RASL after a CRA, no parameter sets, enhancement layer); OVT_E_CORRUPT with ANA-0003/0004 (the plugin
 * failed or produced nothing); OVT_E_PLUGIN with ANA-0009 (the plugin broke the FrameAnalysis contract);
 * OVT_E_NOMEM when the planes do not fit the store's hard cap. The diagnostics are logged under the `analysis`
 * module (chapter 07 §7.9.5).
 */
OVT_API ovt_status ovt_analysis_frame(ovt_Analysis* analysis, int decode_index, uint32_t plane_stage_mask, ovt_Job* job,
                                      ovt_Buffer* out) OVT_NOEXCEPT;

/**
 * Per-frame callback of ovt_analysis_range(): @p frame_analysis is a FrameAnalysis FlatBuffer (not size-prefixed)
 * owned by the library and valid only during the call (copy it to keep it). Called in decode order on the thread
 * that called ovt_analysis_range(), also when a job is given. Return 0 to continue; any other value stops the
 * range with OVT_E_CANCELLED. MUST NOT throw into the library (§12.3.1 rule 8: the library invokes it inside a
 * `noexcept` wrapper, so a C++ exception thrown from it terminates the process) and MUST NOT call back into OVT
 * on the same handle (its planes are read after ovt_analysis_range() returns, while they are resident).
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef int (*ovt_analysis_frame_fn)(const ovt_Buffer* frame_analysis, void* user);
/**
 * Range variant of ovt_analysis_frame() (WI-2.523): decodes decode indices @p first_decode_index to
 * @p last_decode_index (inclusive) through the analysis host, GOP-locally from the nearest random access point,
 * and invokes @p cb once per frame of the range in decode order with that frame's FrameAnalysis. The planes each
 * frame delivers (per @p plane_stage_mask) enter the handle's plane LRU as the frame is delivered, so after the call
 * the planes of the last 4 frames of the range (2 on Android) are resident for ovt_analysis_plane(), and the blob
 * ids of earlier frames answer OVT_E_INVALID_ARG with ANA-LRU-0001. Returns OVT_OK after the last frame;
 * OVT_E_CANCELLED when @p cb returned non-zero or @p job (nullable) was cancelled, which is observed between frames
 * with the decoder kept for reuse; OVT_E_INVALID_ARG for a NULL handle or callback, a negative first index, a last
 * index below the first or outside the index; otherwise the status of the frame that failed, with the diagnostics
 * of ovt_analysis_frame(), after the callbacks of the frames before it. @p job reports progress as frames of the
 * range done (FR-API-004).
 */
OVT_API ovt_status ovt_analysis_range(ovt_Analysis* analysis, int first_decode_index, int last_decode_index,
                                      uint32_t plane_stage_mask, ovt_Job* job, ovt_analysis_frame_fn cb,
                                      void* user) OVT_NOEXCEPT;

/**
 * The plane @p blob_id (a FrameAnalysis.planes[].blob_id of this session) as a read-only view into the handle's
 * store; *@p out is fully written (struct_size included). OVT_E_INVALID_ARG when the id is unknown or no longer
 * resident: a blob id this handle delivered whose frame a later ovt_analysis_frame() / ovt_analysis_range() call
 * evicted from the plane LRU sets the thread-local last error (ovt_last_error_json()) to the Error diagnostic
 * ANA-LRU-0001 "plane blob '<blob_id>' is no longer resident (evicted from the <n>-frame plane LRU)" (§12.3.10
 * registry); a blob id this handle never delivered leaves no last error.
 */
OVT_API ovt_status ovt_analysis_plane(ovt_Analysis* analysis, const char* blob_id, ovt_PlaneView* out) OVT_NOEXCEPT;
/**
 * Like ovt_analysis_plane() but returns a caller-owned, tightly packed copy (stride = width * sample_bytes,
 * rows back to back, little-endian samples) in *@p out.
 */
OVT_API ovt_status ovt_analysis_plane_copy(ovt_Analysis* analysis, const char* blob_id, ovt_Buffer* out) OVT_NOEXCEPT;

/** Destroys the decoder instance and the plane store, then frees the handle. NULL is a no-op. */
OVT_API void ovt_analysis_close(ovt_Analysis* analysis) OVT_NOEXCEPT;

/* ---- Verify mode (chapter 07 §7.6.4, WI-4.106; driver WI-2.521d, #1289) ------------------------------------------
 * A verify handle drives the plugin-vs-plugin comparator over two ovt_Analysis handles bound to the same stream:
 * the primary plugin's output and the oracle's (typically `hm`). The core resolves the plane blob ids itself, so
 * nothing of the comparator crosses the ABI. `ovt analyze --verify-with`, `ovt verify --against` (WI-4.543), the GUI
 * "Verify" action and the Python bindings share it. */

/**
 * Options of ovt_verify_open(). The caller sets struct_size to sizeof(ovt_VerifyOptions) (D4 d, §12.3.1 rule 7): a
 * smaller value is OVT_E_INVALID_ARG, a larger one (a later header) is accepted and only the members known here
 * are read.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_VerifyOptions {
  uint32_t struct_size;   /**< sizeof(ovt_VerifyOptions). */
  uint32_t tolerance;     /**< Maximum |a - b| accepted per sample; 0 = bit-exact (§12.2.12 --tolerance). */
  uint32_t max_positions; /**< VER-0001 positions kept per frame; 0 = the §7.6.4 default of 100. */
  uint32_t checks;        /**< OVT_VERIFY_* bits; 0 = OVT_VERIFY_ALL. An unknown bit is OVT_E_INVALID_ARG. */
} ovt_VerifyOptions;

#define OVT_VERIFY_PLANES 0x01u /**< (1) Reconstruction planes sample by sample: VER-0001 and the heat map. */
#define OVT_VERIFY_GRIDS 0x02u  /**< (2) the CellGrid vectors both plugins fill: VER-0002. */
#define OVT_VERIFY_TREES 0x04u  /**< (3) the block trees (same leaf rectangles and kinds): VER-0003. */
#define OVT_VERIFY_HASH_SEI \
  0x08u                      /**< (4) the decoded_picture_hash SEI vs each plugin: VER-0004; skipped without SEI. */
#define OVT_VERIFY_ALL 0x0Fu /**< Every check above; the default when ovt_VerifyOptions.checks is 0. */

/** Opaque verify handle. Released with ovt_verify_close(). */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_Verify ovt_Verify;

/**
 * Opens a verify run over @p primary and @p oracle, two analysis handles bound to the same ovt_Stream (else
 * OVT_E_INVALID_ARG). Both stay owned by the caller and must outlive the verify handle; the verify handle uses them
 * only inside ovt_verify_* calls, and the caller makes no other call on either while one runs (§12.3.1 rule 4).
 * The handle reads the stream's index (frame table, parameter sets) on open and at each frame: the index must not
 * be rebuilt (ovt_stream_build_index() again, or a reopen) while a verify handle is alive.
 * @p options is nullable (defaults: bit-exact, 100 positions, every check).
 */
OVT_API ovt_status ovt_verify_open(ovt_Analysis* primary, ovt_Analysis* oracle, const ovt_VerifyOptions* options,
                                   ovt_Verify** out) OVT_NOEXCEPT;
/**
 * Analyses @p decode_index on both handles (Reconstruction stage; ovt_analysis_frame() on each, so the frames are
 * then grid-cache hits for the caller), compares them per §7.6.4 and appends a VerifyFrame to the run. @p out is
 * nullable; when given it receives a VerifyReport (not size-prefixed) holding only this frame, caller-owned
 * (ovt_buffer_free()). Returns OVT_OK whether or not the frame matches (read VerifyFrame.ok), OVT_E_CANCELLED when
 * @p job (nullable) is cancelled, and the status of ovt_analysis_frame() when a plugin fails. A frame's
 * VerifyFrame.diagnostics carry its VER-0001..VER-0004; its mismatch_map_blob is "verify/<decode_index>" when a
 * plane differs and empty when none does.
 */
OVT_API ovt_status ovt_verify_frame(ovt_Verify* verify, int decode_index, ovt_Job* job, ovt_Buffer* out) OVT_NOEXCEPT;
/**
 * The mismatch heat map named by VerifyFrame.mismatch_map_blob: U8, one byte per 4x4 luma cell, row-major,
 * mismatch_cells_w x mismatch_cells_h, bit p set when plane p differs in that cell, stage 0xFE (a metric map). The
 * memory is owned by the handle and valid until the next ovt_verify_frame() call or ovt_verify_close(); the maps of
 * the last 4 verified frames stay resident (2 on Android). OVT_E_INVALID_ARG for an unknown id; for the id of a frame
 * this handle verified whose map has since been evicted, the thread-local last error is ANA-LRU-0001 (the rule of
 * ovt_analysis_plane()).
 */
OVT_API ovt_status ovt_verify_map(ovt_Verify* verify, const char* blob_id, ovt_PlaneView* out) OVT_NOEXCEPT;
/**
 * The VerifyReport of every frame verified so far (mode "against", plugin and oracle ids, tolerance, frames[],
 * frames_ok / frames_failed, checks[] "hash", "levels" and "against", run-level diagnostics), caller-owned.
 */
OVT_API ovt_status ovt_verify_report(const ovt_Verify* verify, ovt_Buffer* out) OVT_NOEXCEPT;
/** Frees the handle and its resident maps; the two analysis handles are untouched. NULL is a no-op. */
OVT_API void ovt_verify_close(ovt_Verify* verify) OVT_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* OVT_ANALYSIS_H */

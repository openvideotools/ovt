// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/hrd.h
 * @brief Hypothetical reference decoder (HRD) buffer model of chapter 07 §7.4.8 (chapter 12 §12.3.8; WI-4.112).
 *
 * ovt_index_hrd_trace() computes the coded picture buffer (CPB) arrival / removal trace of H.264 / H.265 Annex C
 * over a built StreamIndex from header trees and unit sizes alone, in 90 kHz integer ticks (chapter 0 §0.7.5).
 * `ovt hrd` (chapter 12 §12.2.21) and the GUI Buffer panel (FR-GUI-032) are thin consumers of it.
 */
#ifndef OVT_HRD_H
#define OVT_HRD_H

#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/index.h"
#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Options of ovt_index_hrd_trace(); the flags of `ovt hrd` (chapter 12 §12.2.21) map onto it 1:1. Public layout
 *  (chapter 12 §12.3 rule 7, D4 d): the caller sets struct_size to sizeof(ovt_HrdOptions); fields are only appended. */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_HrdOptions {
  uint32_t struct_size; /**< sizeof(ovt_HrdOptions), set by the caller. */
  /** HRD schedule / operating point (SchedSelIdx, `--sched-sel-idx`); 0..cpb_cnt_minus1 of the selected
   *  hrd_parameters(). Default 0. */
  int sched_sel_idx;
  /** 1 = type II conformance with the NAL HRD parameters (`--type nal`, the default); 0 = type I conformance with
   *  the VCL HRD parameters (`--type vcl`); chapter 07 §7.4.8 item 7. */
  int nal_hrd;
  /** `--initial-removal-delay`: replaces initial_cpb_removal_delay of every buffering period SEI (90 kHz ticks;
   *  chapter 07 §7.4.8 item 8). -1 = none (default): the SEI values are used. */
  int64_t initial_removal_delay_override;
} ovt_HrdOptions;

/**
 * The HrdTrace (chapter 06 §6.3) of @p stream, whose index must have been built (ovt_stream_build_index()).
 * One HrdPoint per access unit in decode order: init_arrival_time_90k, final_arrival_time_90k, removal_time_90k,
 * cpb_fullness_bits and the overflow / underflow flags, plus bit_rate_bps, cpb_size_bits, the selected schedule,
 * the conformance type, the counts and the Diagnostics DEC-HRD-0002 (pic_timing without a buffering period),
 * DEC-HRD-0003 (sub-picture HRD not modelled), DEC-HRD-0010 (CPB overflow) and DEC-HRD-0011 (CPB underflow).
 *
 * @param stream A stream with a built index.
 * @param opts   May be NULL: sched_sel_idx 0, NAL HRD (type II), no override.
 * @param out    Receives the finished ovt.fb.HrdTrace FlatBuffer (root table HrdTrace, no file identifier);
 *               owned by the caller and released with ovt_buffer_free() (chapter 12 §12.3.1 rule 3a). Zeroed when
 *               the call fails.
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL stream or out, an unbuilt index, a struct_size below the first
 *         version of ovt_HrdOptions, a negative sched_sel_idx or an override below -1; OVT_E_UNSUPPORTED for an AV1
 *         stream (DEC-HRD-0001: the AV1 decoder model is not implemented) and for a stream whose active sequence
 *         parameter sets carry no hrd_parameters() of the requested kind (SYN-HRD-0001), and when sched_sel_idx
 *         exceeds cpb_cnt_minus1; OVT_E_IO when the file no longer holds the units; OVT_E_NOMEM; OVT_E_INTERNAL.
 */
OVT_API ovt_status ovt_index_hrd_trace(ovt_Stream* stream, const ovt_HrdOptions* opts, ovt_Buffer* out) OVT_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* OVT_HRD_H */

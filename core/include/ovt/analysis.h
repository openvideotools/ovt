// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/analysis.h
 * @brief Block-level analysis of a stream through an analysis-decoder plugin (chapter 12 §12.3.10).
 *
 * WI-1.511 declares the types of §12.3.10: the opaque handle and the per-frame callback. The functions
 * (ovt_analysis_open, ovt_analysis_frame, ovt_analysis_range, ovt_analysis_plane, ovt_analysis_plane_copy,
 * ovt_analysis_caps, ovt_analysis_plugin_id, ovt_analysis_close) are declared, and added to core/ovt_core.map,
 * by the work items that implement them (WI-2.152 analysis host, WI-2.523 range API and plane LRU), so that
 * no header declares a symbol the library does not export.
 *
 * Threading (§12.3.1 rule 4): an ovt_Analysis handle is not thread-safe; different handles may be used from
 * different threads.
 */
#ifndef OVT_ANALYSIS_H
#define OVT_ANALYSIS_H

#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/** One analysis session over one ovt_Stream with one plugin (§12.3.10). */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_Analysis ovt_Analysis;

/**
 * Per-frame callback of ovt_analysis_range(): @p frame_analysis is a FrameAnalysis FlatBuffer owned by the
 * library and valid only during the call (copy it to keep it). Called in decode order on the calling thread.
 * Return 0 to continue; any other value stops the range with OVT_E_CANCELLED. MUST NOT throw into the library
 * (§12.3.1 rule 8) and MUST NOT call back into OVT on the same handle.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef int (*ovt_analysis_frame_fn)(const ovt_Buffer* frame_analysis, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* OVT_ANALYSIS_H */

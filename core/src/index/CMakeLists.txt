# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `index` module of libovt-core (chapter 0 §0.3, chapter 7 §7.4). Sources go into ovt_core_objects, which
# ovt_core absorbs (#62). Module-internal headers live next to the sources and are included as "index/<name>.h".

# WI-1.115: H.265 frame boundary, POC and RPS/DPB models (chapter 7 §7.3.9, §7.3.10.2, §7.4.4).
target_sources(ovt_core_objects PRIVATE h265_frame_boundary.cpp h265_poc.cpp h265_dpb.cpp)

# WI-1.119: AV1 frame / temporal-unit grouping (§7.3.9) and the slot model step of §7.4.3 / §7.4.4.
target_sources(ovt_core_objects PRIVATE av1_frame_boundary.cpp av1_slots.cpp)

# WI-1.111: H.264 frame boundary and POC models (chapter 7 §7.3.9, §7.3.10.1).
target_sources(ovt_core_objects PRIVATE h264_frame_boundary.cpp h264_poc.cpp)

# WI-1.122: H.264 DPB simulation (§7.4.4: reference lists, sliding window, MMCO, frame_num gaps).
target_sources(ovt_core_objects PRIVATE h264_dpb.cpp)

# WI-4.111: H.264 SVC / MVC layer pictures (§7.3.9 per dependency_id / view order index).
target_sources(ovt_core_objects PRIVATE h264_layers.cpp)

# WI-1.121: StreamIndex builder (§7.4.2): core state machine, AV1 dispatch, classification and display order.
target_sources(ovt_core_objects PRIVATE stream_index_builder.cpp av1_units.cpp h264_units.cpp h265_units.cpp
                                        frame_classify.cpp display_order.cpp rap_map.cpp source_hash.cpp)

# WI-1.125: lazy header trees and lazy EPB stripping (§7.4.5, §7.4.6), the on-demand re-parse of one unit.
target_sources(ovt_core_objects PRIVATE lazy_syntax.cpp)

# WI-1.125c: IndexSummary and the standalone FrameInfo buffer of the §12.3.8 frame-level accessors (#1361).
target_sources(ovt_core_objects PRIVATE index_summary.cpp)

# WI-4.112: HRD buffer model (§7.4.8), the HrdTrace builder behind ovt_index_hrd_trace() (ovt/hrd.h).
target_sources(ovt_core_objects PRIVATE hrd_model.cpp)

# WI-1.131: container-backed unit sources of ovt_Stream (ISOBMFF SampleTable walk, libavformat packets; #942).
target_sources(ovt_core_objects PRIVATE unit_source.cpp)

# WI-1.508: the min-CVS unit list and the Annex B / OBU / IVF re-framing behind ovt_stream_min_cvs_units() and
# ovt_stream_extract() (chapter 12 §12.2.7, §12.3.8).
target_sources(ovt_core_objects PRIVATE min_cvs.cpp extract.cpp)

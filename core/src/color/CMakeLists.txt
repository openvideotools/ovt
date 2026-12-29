# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `color` module of libovt-core (chapter 0 §0.3). WI-2.172: the §7.6.3 colour merge (container, VUI and decoded
# values; DEC-HDR-0001) the playback host applies to every picture.
target_sources(ovt_core_objects PRIVATE merge.cpp)
# WI-1.240a: the §8.4.6 bitstream probe core, shared by the ISOBMFF HdrMetadata summary, ovt_stream_color, WI-4.217.
target_sources(ovt_core_objects PRIVATE bitstream_probe.cpp)
# WI-1.240a: ovt_stream_color (chapter 12 §12.3.8): the stream's VUI / SEI description merged with its container's.
target_sources(ovt_core_objects PRIVATE stream_color.cpp)
# WI-3.532: ovt_hdr_measure (chapter 12 §12.3.12), the CPU MaxCLL / FALL / percentile / histogram measurement of one
# decoded picture behind `ovt hdr --measure`.
target_sources(ovt_core_objects PRIVATE hdr_measure.cpp)
# WI-1.514 (#1362): the §12.3.12 helpers: the JSON image of ovt_ColorDescription and the H.273 short names.
target_sources(ovt_core_objects PRIVATE color_json.cpp h273_names.cpp)
# WI-1.240d: the §8.4.6 step 3 HDR classifier shared by the ISOBMFF and Matroska summaries, and ovt_color_hdr_kind.
target_sources(ovt_core_objects PRIVATE hdr_kind.cpp)

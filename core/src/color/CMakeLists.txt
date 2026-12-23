# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `color` module of libovt-core (chapter 0 §0.3). WI-2.172: the §7.6.3 colour merge (container, VUI and decoded
# values; DEC-HDR-0001) the playback host applies to every picture.
target_sources(ovt_core_objects PRIVATE merge.cpp)
# WI-3.532: ovt_hdr_measure (chapter 12 §12.3.12), the CPU MaxCLL / FALL / percentile / histogram measurement of one
# decoded picture behind `ovt hdr --measure`.
target_sources(ovt_core_objects PRIVATE hdr_measure.cpp)

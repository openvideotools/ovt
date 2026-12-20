# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `color` module of libovt-core (chapter 0 §0.3). WI-2.172: the §7.6.3 colour merge (container, VUI and decoded
# values; DEC-HDR-0001) the playback host applies to every picture.
target_sources(ovt_core_objects PRIVATE merge.cpp)

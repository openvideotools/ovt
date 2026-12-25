# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `io` module of libovt-core (chapter 0 §0.3, chapter 7 §7.1): ovt::io::RandomAccessFile and its mmap
# and pread backends (WI-1.100). WI-2.488b adds y4m_header.cpp, the YUV4MPEG2 header and plane-bytes builder that
# ovt_picture_export_plane() and `ovt dump` share (the CLI compiles it into itself). Sources go into
# ovt_core_objects, which ovt_core absorbs.

target_sources(ovt_core_objects PRIVATE random_access_file.cpp mmap_file.cpp pread_file.cpp y4m_header.cpp)

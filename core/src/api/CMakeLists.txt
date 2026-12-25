# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `api` module of libovt-core (chapter 0 §0.3): the noexcept C entry points of chapter 12 §12.3
# (§12.3.1 rule 8). WI-1.512 adds ovt/jobs.h and ovt/log.h; WI-1.101 adds ovt/io.h. Sources go into
# ovt_core_objects. WI-3.300 adds buffer.cpp, the allocator of caller-owned ovt_Buffers (rule 3a); WI-1.511 adds
# last_error.cpp, the thread-local last error of §12.3.3 and the boundary guard of rule 8 (last_error.hpp).
# json_api.cpp (ovt/syntax.h) and validate_api.cpp (ovt/validate.h) wrap the WI-0.088 / WI-0.086 helpers (#673, #674).

target_sources(ovt_core_objects PRIVATE buffer.cpp cache_api.cpp file_api.cpp jobs_api.cpp json_api.cpp last_error.cpp
                                        log_api.cpp validate_api.cpp)
# WI-1.513 (#1362, #1615): ovt_syntax_parse_unit, the stateless one-unit parse over the index builder's engine.
target_sources(ovt_core_objects PRIVATE syntax_api.cpp)

# WI-1.121: ovt/index.h (§12.3.8), the ovt_Stream handle and ovt_stream_build_index().
target_sources(ovt_core_objects PRIVATE stream_api.cpp)

# WI-2.151b: ovt/analysis.h (§12.3.10), the ovt_Analysis handle over the analysis Session. WI-2.521d: the ovt_Verify
# handle of the same header over two ovt_Analysis handles and the WI-4.106 comparator (verify_api.cpp, #1289).
target_sources(ovt_core_objects PRIVATE analysis_api.cpp verify_api.cpp)

# WI-2.520: ovt/plugins.h (§12.3.11), the plugin host over the analysis and metric registries.
target_sources(ovt_core_objects PRIVATE plugins_api.cpp)

# WI-2.171c: ovt/decode.h (§12.3.9), the ovt_Decoder handle over the playback host and the ovt_Picture reference count.
target_sources(ovt_core_objects PRIVATE decode_api.cpp)

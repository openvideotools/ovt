# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Unit tests of the index module (chapter 7 §7.4). They link the module objects directly because ovt_core
# exports only the C API (#62); the module-internal headers are included as "index/<name>.h".

# WI-1.119: AV1 reference slot model, set_frame_refs, frame / temporal-unit grouping.
add_executable(ovt_tests_index_av1_slots test_index_av1_slots.cpp)
target_link_libraries(ovt_tests_index_av1_slots PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_index_av1_slots PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
ovt_set_license(ovt_tests_index_av1_slots "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_index_av1_slots)

# WI-1.115: H.265 ActiveSets, frame boundary, POC, RPS/DPB; WI-1.123: the same through the StreamIndex builder.
add_executable(ovt_tests_index_h265 test_index_h265_rps.cpp)
target_link_libraries(ovt_tests_index_h265 PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
# WI-1.123: the x265 open-GOP seed of the index_builder fuzz target runs through the builder without the corpus.
target_include_directories(ovt_tests_index_h265 PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(
  ovt_tests_index_h265 PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder"
                               "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
ovt_set_license(ovt_tests_index_h265 "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_index_h265)

# WI-1.111: H.264 ActiveSets (part a), frame boundary and POC (part b).
add_executable(ovt_tests_index_h264 test_index_h264_active_sets.cpp test_index_h264_poc.cpp)
target_link_libraries(ovt_tests_index_h264 PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_index_h264 PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
# The hand-made Annex B streams of the h264_index fuzz seeds double as a corpus-free end-to-end test.
target_compile_definitions(ovt_tests_index_h264
                           PRIVATE OVT_H264_INDEX_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/h264_index")
ovt_set_license(ovt_tests_index_h264 "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_index_h264)

# WI-1.122: H.264 DPB simulation (§7.4.4). h264_reflist_vs_jm reads the JM goldens of tests/golden/h264.
add_executable(ovt_tests_index_h264_dpb test_index_h264_dpb.cpp)
target_link_libraries(ovt_tests_index_h264_dpb PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_index_h264_dpb PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(ovt_tests_index_h264_dpb
                           PRIVATE OVT_GOLDEN_H264_DIR="${PROJECT_SOURCE_DIR}/tests/golden/h264")
ovt_set_license(ovt_tests_index_h264_dpb "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_index_h264_dpb)

# WI-1.121: StreamIndex builder (§7.4.2). The libaom-encoded streams of the index_builder fuzz seeds double as a
# corpus-free end-to-end test.
# test_index_vs_ffprobe.cpp (H.264 / H.265, acceptance test 1) runs ffprobe through the helpers of
# core/tests/container/units_oracle.hpp. test_index_lazy.cpp is WI-1.125 (lazy trees, lazy EPB stripping, the job
# wiring and the partial index of ovt_stream_build_index()).
# test_index_av1_index.cpp is WI-1.124 (AV1 declared_refs / dpb_after, operating point, Annex B).
# container_stream_test.cpp is WI-1.131 (container-backed ovt_Stream; fixtures in core/tests/data/container_stream/).
# test_unit_cursor.cpp is WI-2.171e (unit cursors over the same fixtures).
# test_index_timing.cpp is #1539 (the §6.2.6 elementary-stream time base and the assumed rate).
add_executable(
  ovt_tests_index_builder test_index_builder.cpp test_index_vs_ffprobe.cpp test_stream_api.cpp test_index_lazy.cpp
                          test_index_av1_index.cpp container_stream_test.cpp test_unit_cursor.cpp test_index_timing.cpp
                          test_stream_encrypted.cpp)
target_link_libraries(ovt_tests_index_builder PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_index_builder PRIVATE "${PROJECT_SOURCE_DIR}/core/src"
                                                           "${PROJECT_SOURCE_DIR}/core/tests")
target_compile_definitions(
  ovt_tests_index_builder
  PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder"
          "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"" "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
ovt_set_license(ovt_tests_index_builder "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_index_builder)

# WI-4.112: HRD buffer model (§7.4.8) and ovt_index_hrd_trace() (ovt/hrd.h); golden in core/tests/golden/hrd.
add_executable(ovt_tests_index_hrd test_index_hrd.cpp)
target_link_libraries(ovt_tests_index_hrd PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_index_hrd PRIVATE "${PROJECT_SOURCE_DIR}/core/src"
                                                       "${PROJECT_SOURCE_DIR}/core/tests")
target_compile_definitions(
  ovt_tests_index_hrd PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder"
                              OVT_GOLDEN_HRD_DIR="${PROJECT_SOURCE_DIR}/core/tests/golden/hrd")
ovt_set_license(ovt_tests_index_hrd "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_index_hrd)

# WI-1.573 (part a, split note 1.0-rc83): the StreamIndex of corpus streams against the committed oracle goldens (libaom inspect for
# AV1) and the acceptance tests on RAP / hidden-frame handling. HM and JM POC / reference-list parity lives in the
# H.265 and H.264 DPB targets above.
add_executable(ovt_tests_index_golden test_index_golden.cpp)
target_link_libraries(ovt_tests_index_golden PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET}
                                                     ${nlohmann_json_TARGET})
target_include_directories(ovt_tests_index_golden PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(ovt_tests_index_golden PRIVATE OVT_GOLDEN_AV1_DIR="${PROJECT_SOURCE_DIR}/tests/golden/av1")
ovt_set_license(ovt_tests_index_golden "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_index_golden)

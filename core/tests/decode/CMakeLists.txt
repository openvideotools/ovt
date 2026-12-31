# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-2.171c: tests of ovt/decode.h (ovt_decoder_*, ovt_picture_ref / ovt_picture_release) over the playback host;
# WI-2.172: the colour of its pictures (test_decode_color.cpp, the §7.6.3 merge and the HDR fixtures).
# They link the module objects (ovt_core exports only the C API, #62) and reach libavformat / libavcodec of the core
# FFmpeg flavour through them for the in-test framemd5 oracle of acceptance test 1.
# WI-1.574: the decoded-picture MD5 suite (§14.5.3, ovt_decode_md5_run) and the hardware-vs-software test (§14.5.5).
# WI-4.106a: the D.3.19 picture hashes (test_decode_picture_hash.cpp). WI-1.132: the raw path of y4m / raw YUV
# streams (test_decode_raw.cpp).

# md5_support.cpp is compiled into each executable: a static library carrying ovt_core_objects would turn the module
# objects into archive members, and the self-registering ones (box decoders) would not be linked.
add_executable(ovt_tests_decode test_decode_playback.cpp test_decode_hw_vs_sw.cpp test_decode_color.cpp
                                test_decode_picture_hash.cpp test_decode_raw.cpp md5_support.cpp)
target_link_libraries(ovt_tests_decode PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
# playback_hw.hpp: lsb_justify() of the playback decoder, compiled into libovt-core from the plugin's sources.
target_include_directories(
  ovt_tests_decode PRIVATE "${PROJECT_SOURCE_DIR}/core/src" "${PROJECT_SOURCE_DIR}/core/src/decode"
                           "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-ffmpeg/src")
target_compile_definitions(
  ovt_tests_decode PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder"
                           "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
ovt_set_license(ovt_tests_decode "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_decode)
# #1158: WI-2.171 acceptance test 2 times the first VideoToolbox picture against 500 ms; under the parallel ctest of
# the macOS CI job the machine's load decided the result (508 and 540 ms on the Mini). RUN_SERIAL measures it with
# nothing else running; the budget is unchanged. The test is added at ctest time by the discovery include above, so
# its property goes in a second include file that ctest reads after that one (an unknown name is ignored).
set(_ovt_decode_serial "${CMAKE_CURRENT_BINARY_DIR}/ovt_tests_decode_serial.cmake")
file(
  WRITE "${_ovt_decode_serial}"
  "set_tests_properties(\"ovt_decoder: prefer_hw = 1 opens on every platform (hardware path or software fallback)\"\n"
  "  PROPERTIES RUN_SERIAL TRUE)\n")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${_ovt_decode_serial}")

# WI-1.574 acceptance test 1: one CTest `decode_md5_<id>` per corpus manifest entry whose "tests" list "md5"
# (`ctest -R decode_md5`). The reference is the package hash fetched next to the stream (manifest
# `extract.md5_member`), else the committed per-frame list tests/golden/md5/<id>.md5 (AOM test data), else the FFmpeg
# decode (§14.5.2). Labels follow the entry's `fast` tag, like the syntax goldens; a stream not fetched is skipped (77),
# and fails under OVT_REQUIRE_CORPORA=1. The reference order is §14.5.2's (#1086).
add_executable(ovt_decode_md5_run test_decode_md5_corpus.cpp md5_support.cpp)
target_link_libraries(ovt_decode_md5_run PRIVATE ovt_core_objects ovt_test_support ovt::flags)
ovt_set_license(ovt_decode_md5_run "LGPL-2.1-or-later")

# #1538: streams that use a tool the playback decoder does not support (libavcodec has no FMO). Their test expects
# ovt_decoder_open's refusal with that diagnostic instead of an MD5. Karl approved this for FMO only (2026-12-25), as an
# exception to FR-DEC-007; every other entry must decode to its reference.
set(_md5_refused "jvt_FM1_BT_B=DEC-PLAY-0004")
set(_md5_manifest "${PROJECT_SOURCE_DIR}/tests/corpora/manifest.json")
set(_md5_goldens "${PROJECT_SOURCE_DIR}/tests/golden/md5")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_md5_manifest}")
file(READ "${_md5_manifest}" _md5_text)
string(JSON _md5_entries GET "${_md5_text}" entries)
string(JSON _md5_count LENGTH "${_md5_entries}")
math(EXPR _md5_last "${_md5_count} - 1")
foreach(i RANGE ${_md5_last})
  string(JSON _entry GET "${_md5_entries}" ${i})
  string(JSON _tests ERROR_VARIABLE _no_tests GET "${_entry}" tests)
  if(_no_tests OR NOT _tests MATCHES "\"md5\"")
    continue()
  endif()
  string(JSON _id GET "${_entry}" id)
  set(_ref "")
  string(JSON _member ERROR_VARIABLE _no_member GET "${_entry}" extract md5_member)
  if(NOT _no_member)
    get_filename_component(_member "${_member}" NAME)
    set(_ref --yuv-md5-member "${_member}")
  elseif(EXISTS "${_md5_goldens}/${_id}.md5")
    set(_ref --frame-md5 "${_md5_goldens}/${_id}.md5")
  endif()
  foreach(_refusal IN LISTS _md5_refused)
    if(_refusal MATCHES "^${_id}=(.+)$")
      set(_ref --expect-refusal "${CMAKE_MATCH_1}")
    endif()
  endforeach()
  string(JSON _tags ERROR_VARIABLE _no_tags GET "${_entry}" tags)
  set(_labels "golden;needs_corpus;decode_md5")
  if(NOT _no_tags AND _tags MATCHES "\"fast\"")
    list(APPEND _labels fast)
  else()
    list(APPEND _labels slow)
  endif()
  add_test(NAME decode_md5_${_id} COMMAND ovt_decode_md5_run --corpus ${_id} ${_ref})
  set_tests_properties(decode_md5_${_id} PROPERTIES LABELS "${_labels}" SKIP_RETURN_CODE 77)
endforeach()

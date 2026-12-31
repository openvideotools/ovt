# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Fuzz harness (chapter 14 §14.7, chapter 13 §13.2.1, WI-0.557).
#
#   ovt_add_fuzz_target(<name> <source>)
#       <source> defines `extern "C" int LLVMFuzzerTestOneInput(const uint8_t*, size_t)`. It creates:
#         ovt_fuzz_<name>          the libFuzzer executable, in ${CMAKE_BINARY_DIR}/fuzz/ (so
#                                  build/linux-x64-fuzz/fuzz/ovt_fuzz_<name>). Only with OVT_ENABLE_FUZZ=ON
#                                  on Clang; it links ${OVT_FUZZ_ENGINE} (default -fsanitize=fuzzer).
#         ovt_fuzz_<name>_regress  the same source with the replay main of test_fuzz_regressions.cpp, built on
#                                  every compiler (GCC and Apple Clang have no libFuzzer), plus the ctest entry
#                                  fuzz_<name>_regress (labels fast, fuzz-regress). It replays
#                                  regressions/<name>/* (minimised crash inputs) and corpus/<name>/* (seeds).
#
# SPEC-ASSUMPTION(#90): the replay directory is regressions/<name>/ (name without the fuzz_ prefix), as in §14.7.1.
#
# The targets link the module objects (ovt_core_objects; the libFuzzer ones through ovt_fuzz_core), not ovt::core:
# ovt_core exports only the C API (#62).
# fuzz_container_sniff is WI-1.200; the other splitter and parser targets (fuzz_container_*, fuzz_syntax_*) are
# added by the work items that own those parsers (WI-1.238 and the syntax WIs).

# The libFuzzer executables link the module objects through one shared library instead of each statically: 68 copies of
# the instrumented core made the fuzz-smoke pack 1.63 GB of the 10 GB Actions cache (#1445). Same objects, same
# instrumentation (-fsanitize=fuzzer-no-link,address,undefined); libFuzzer collects coverage from every loaded module.
# The _regress executables keep linking the objects directly.
if(OVT_ENABLE_FUZZ AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_library(ovt_fuzz_core SHARED) # the objects come in through the direct link below
  target_link_libraries(ovt_fuzz_core PUBLIC ovt_core_objects ovt_schemas ${flatbuffers_TARGET} ${pugixml_TARGET}
                        PRIVATE ovt::flags)
  set_target_properties(ovt_fuzz_core PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/fuzz")
  ovt_set_license(ovt_fuzz_core "${OVT_CORE_LICENSE}")
endif()

function(ovt_add_fuzz_target name source)
  set(regress_dir "${CMAKE_CURRENT_SOURCE_DIR}/regressions/${name}")
  set(corpus_dir "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name}")

  add_executable(ovt_fuzz_${name}_regress "${source}" test_fuzz_regressions.cpp)
  target_link_libraries(ovt_fuzz_${name}_regress PRIVATE ovt_core_objects ovt_schemas ${flatbuffers_TARGET}
                                                         ${pugixml_TARGET} ovt::flags)
  target_include_directories(ovt_fuzz_${name}_regress PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
  ovt_set_license(ovt_fuzz_${name}_regress "LGPL-2.1-or-later")
  add_test(NAME fuzz_${name}_regress COMMAND ovt_fuzz_${name}_regress "${regress_dir}" "${corpus_dir}")
  set_tests_properties(fuzz_${name}_regress PROPERTIES LABELS "fast;fuzz-regress")

  if(OVT_ENABLE_FUZZ AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_executable(ovt_fuzz_${name} "${source}")
    target_link_libraries(ovt_fuzz_${name} PRIVATE ovt_fuzz_core ovt::flags ${OVT_FUZZ_ENGINE})
    target_include_directories(ovt_fuzz_${name} PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
    set_target_properties(ovt_fuzz_${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/fuzz")
    ovt_set_license(ovt_fuzz_${name} "LGPL-2.1-or-later")
  endif()
endfunction()

ovt_add_fuzz_target(annexb_split fuzz_annexb_split.cpp)
ovt_add_fuzz_target(bitreader fuzz_bitreader.cpp)
ovt_add_fuzz_target(canonical fuzz_canonical.cpp) # WI-0.085: canonicalize / structural_diff
ovt_add_fuzz_target(container_sniff fuzz_container_sniff.cpp)
ovt_add_fuzz_target(container_isobmff fuzz_container_isobmff.cpp) # WI-1.571c: ISOBMFF reader + every view
ovt_add_fuzz_target(isobmff_box_decoders fuzz_isobmff_box_decoders.cpp) # WI-1.205: ISOBMFF hand box decoders
ovt_add_fuzz_target(isobmff_tree fuzz_isobmff_tree.cpp) # WI-1.204: ISOBMFF open + tree + expand of every box
ovt_add_fuzz_target(isobmff_fragments fuzz_isobmff_fragments.cpp) # WI-1.219: FragmentTimeline builder
ovt_add_fuzz_target(isobmff_sample_table fuzz_isobmff_sample_table.cpp) # WI-1.238: moov SampleTable expansion + slices
ovt_add_fuzz_target(isobmff_hdr_summary fuzz_isobmff_hdr_summary.cpp) # WI-1.223: HdrMetadata summary and probe
ovt_add_fuzz_target(heif_items fuzz_heif_items.cpp) # WI-4.213: HEIF/AVIF item index, grid/iovl payloads, item bytes
ovt_add_fuzz_target(ivf fuzz_ivf.cpp)
ovt_add_fuzz_target(m3u8 fuzz_m3u8.cpp) # WI-4.209: the HLS M3U8 parser
ovt_add_fuzz_target(mpd fuzz_mpd.cpp) # WI-4.208: the DASH MPD parser
ovt_add_fuzz_target(mpegts fuzz_mpegts.cpp)
ovt_add_fuzz_target(ebml_tree fuzz_ebml_tree.cpp) # WI-4.201: the EBML/Matroska element walk
ovt_add_fuzz_target(obu_split fuzz_obu_split.cpp)
ovt_add_fuzz_target(rbsp fuzz_rbsp.cpp)
ovt_add_fuzz_target(y4m fuzz_y4m.cpp)
ovt_add_fuzz_target(raw_format_string fuzz_raw_format_string.cpp) # WI-1.229: raw YUV format string, sidecar, heuristics
ovt_add_fuzz_target(raw_frames fuzz_raw_frames.cpp) # WI-3.322: raw YUV / Y4M frames as planar pictures
ovt_add_fuzz_target(unit_scan fuzz_unit_scan.cpp)
ovt_add_fuzz_target(user_data fuzz_user_data.cpp)
# WI-0.091: the cache record reader (zstd frame + FlatBuffer verify) and the meta.json parser.
ovt_add_fuzz_target(cache_blob fuzz_cache_blob.cpp)
ovt_add_fuzz_target(cache_meta fuzz_cache_meta.cpp)
# WI-1.230: the libavformat Demuxer over the custom AVIOContext (byte 0 picks the hint_format).
ovt_add_fuzz_target(demuxer_open fuzz_demuxer_open.cpp)
ovt_add_fuzz_target(yuview_csv fuzz_yuview_csv.cpp) # WI-0.089: the YUView CSV importer
# WI-0.088: the JSON importer (untrusted text) and the JSON exporter (untrusted stored records).
ovt_add_fuzz_target(json_import fuzz_json_import.cpp)
ovt_add_fuzz_target(json_export fuzz_json_export.cpp)
# #673 / #674: the C wrappers of the importer, exporter and validator (ovt/syntax.h, ovt/validate.h; byte 0 selects).
ovt_add_fuzz_target(c_api_model fuzz_c_api_model.cpp)
# ovt_buffer_free is defined in ovt_core itself (core/src/status.cpp), not in the module objects, so this one target
# also links the shared library; the module code it calls still resolves to the objects linked above.
target_link_libraries(ovt_fuzz_c_api_model_regress PRIVATE ovt::core)
if(TARGET ovt_fuzz_c_api_model)
  target_link_libraries(ovt_fuzz_c_api_model PRIVATE ovt::core)
endif()
# WI-1.513 (#1362, #1615): ovt_syntax_parse_unit over both of its buffers (byte 0 codec + has_prefix, bytes 1-2 the
# context length). Links ovt::core for ovt_buffer_free like c_api_model.
ovt_add_fuzz_target(syntax_parse_unit fuzz_syntax_parse_unit.cpp)
target_link_libraries(ovt_fuzz_syntax_parse_unit_regress PRIVATE ovt::core)
if(TARGET ovt_fuzz_syntax_parse_unit)
  target_link_libraries(ovt_fuzz_syntax_parse_unit PRIVATE ovt::core)
endif()
# WI-1.514 (#1362): ovt_color_from_json over the whole input as text (its own target: fuzz_json_import is bound to the
# FrameAnalysis root of ovt::model::from_json, not to this hand-written reader). Links ovt::core like c_api_model.
ovt_add_fuzz_target(color_json fuzz_color_json.cpp)
target_link_libraries(ovt_fuzz_color_json_regress PRIVATE ovt::core)
if(TARGET ovt_fuzz_color_json)
  target_link_libraries(ovt_fuzz_color_json PRIVATE ovt::core)
endif()
# WI-1.116: the AV1 OBU header, sequence header, metadata, tile list, padding and temporal delimiter parsers.
ovt_add_fuzz_target(syntax_av1 fuzz_syntax_av1.cpp)
# WI-1.117: the AV1 uncompressed_header() sub-structure parsers (part a: frame size, tile_info); the selector byte
# grows with parts b (quantization, segmentation, delta q / lf) and c (the whole header).
ovt_add_fuzz_target(syntax_av1_frame_header fuzz_syntax_av1_frame_header.cpp)
# WI-1.118: the uncompressed_header() rows 20–27 parsers (loop filter … film grain) and tile_group_obu(), in order.
ovt_add_fuzz_target(syntax_av1_frame_header2 fuzz_syntax_av1_frame_header2.cpp)
# WI-1.504a: ovt_syntax_trace (verifier on raw bytes; rebuilt bits on SyntaxBuilder trees).
ovt_add_fuzz_target(syntax_trace fuzz_syntax_trace.cpp)
# WI-1.112: H.265 header parsers (the selector byte grows with each part of the work item).
ovt_add_fuzz_target(h265_ps fuzz_h265_ps.cpp)
# WI-1.113: H.265 slice_segment_header(), ref_pic_lists_modification(), pred_weight_table() and entry points.
ovt_add_fuzz_target(h265_slice fuzz_h265_slice.cpp)
# WI-1.114: the H.265 SEI framing and payload parsers.
ovt_add_fuzz_target(h265_sei fuzz_h265_sei.cpp)
# WI-1.112 follow-up: the H.265 AUD, end of sequence / bitstream and filler data parsers (byte 0 selects the parser).
ovt_add_fuzz_target(h265_aud fuzz_h265_aud.cpp)
# WI-3.300: the two JSON option parsers of the metrics module (chapter 14 §14.1.2 item 3).
ovt_add_fuzz_target(normalization_config fuzz_normalization_config.cpp)
ovt_add_fuzz_target(metrics_jobspec fuzz_metrics_jobspec.cpp)
# WI-3.312: the §9.9 exporters over an untrusted MetricsReport buffer.
ovt_add_fuzz_target(metrics_export fuzz_metrics_export.cpp)
# WI-3.316: the .ovtmap header and §9.4.7 map key readers of the map store.
ovt_add_fuzz_target(metrics_ovtmap fuzz_metrics_ovtmap.cpp)
# WI-3.316b: the .ovtm reader (zstd frame + FlatBuffers verify) over an untrusted file.
ovt_add_fuzz_target(metrics_ovtm fuzz_metrics_ovtm.cpp)
# WI-1.231: the unit splitter of §8.7.4 over every framing.
ovt_add_fuzz_target(unit_split fuzz_unit_split.cpp)
# WI-0.094: the FrameAnalysis and StreamIndex readers (Verifier + validator).
ovt_add_fuzz_target(frame_analysis fuzz_frame_analysis.cpp)
# WI-4.106: the verify-mode comparator over two FrameAnalysis buffers (plugin and cache records) with synthetic planes.
ovt_add_fuzz_target(verify_mode fuzz_verify_mode.cpp)
ovt_add_fuzz_target(stream_index fuzz_stream_index.cpp)
# WI-1.108: H.264 NAL header, SPS and PPS parsers (byte 0 selects the mode).
ovt_add_fuzz_target(h264_ps fuzz_h264_ps.cpp)
# WI-1.109a/b: H.264 slice header, AUD, end of sequence / stream, filler data and data partitions.
ovt_add_fuzz_target(h264_slice fuzz_h264_slice.cpp)
# WI-1.110: the H.264 SEI framing and payload parsers.
ovt_add_fuzz_target(h264_sei fuzz_h264_sei.cpp)
# WI-1.111: the H.264 index chain (ActiveSets with the PPS re-parse, frame boundary, POC) over Annex B bytes.
ovt_add_fuzz_target(h264_index fuzz_h264_index.cpp)

# WI-1.238: one target per hand box decoder row (fuzz_box_cases.inc), written by tools/gen_fuzz_targets.py into gen/.
# Seeds: corpus/box_<name>/ (tools/extract_box_payloads.py). Ruled in #880: the per-box executables
# are opt-in (OVT_FUZZ_PER_BOX, default OFF). With ~80 rows they add ~160 sanitizer executables of ~170 MB each, which
# would multiply the fuzz-smoke build, its binary cache and its 60 s per target; fuzz_isobmff_box_decoders already
# runs every row from the same seeds (selector byte) in the default lane and on every platform's regress replay.
option(OVT_FUZZ_PER_BOX "Build the generated one-executable-per-box fuzz targets (core/tests/fuzz/gen)" OFF)
if(OVT_FUZZ_PER_BOX)
  file(GLOB _gen_box_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gen/fuzz_box_*.cpp")
  foreach(_src IN LISTS _gen_box_sources)
    get_filename_component(_stem "${_src}" NAME_WE)
    string(REGEX REPLACE "^fuzz_" "" _name "${_stem}")
    ovt_add_fuzz_target(${_name} "${_src}")
    foreach(_target ovt_fuzz_${_name}_regress ovt_fuzz_${_name})
      if(TARGET ${_target})
        target_include_directories(${_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
      endif()
    endforeach()
  endforeach()
  unset(_gen_box_sources)
endif()
# Generated files and seeds stay in step with the decoder registrations and the committed multiplexed seeds.
find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME fuzz_box_gen_check COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tools/gen_fuzz_targets.py"
                                           --check)
  add_test(NAME fuzz_box_seeds_check COMMAND "${Python3_EXECUTABLE}" -I
                                             "${PROJECT_SOURCE_DIR}/tools/extract_box_payloads.py" --check)
  # WI-0.569b: the libFuzzer dictionaries (dictionaries/ovt_fuzz_<target>.dict) match their generator.
  add_test(NAME fuzz_dicts_check COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tools/gen_fuzz_dicts.py"
                                         --check)
  set_tests_properties(fuzz_box_gen_check fuzz_box_seeds_check fuzz_dicts_check PROPERTIES LABELS "fast;fuzz-regress")
endif()

# WI-2.583: push() of ovt-plugin-ffmpeg (chapter 14 §14.7.1). The source lives with the plugin; the target loads the built
# plugin module from its output directory, so it follows the plugin's own option.
if(OVT_BUILD_PLUGIN_FFMPEG)
  set(_ffmpeg_plugin_tests "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-ffmpeg/tests")
  ovt_add_fuzz_target(plugin_push_ffmpeg "${_ffmpeg_plugin_tests}/fuzz/fuzz_plugin_push_ffmpeg.cpp")
  foreach(_target ovt_fuzz_plugin_push_ffmpeg_regress ovt_fuzz_plugin_push_ffmpeg)
    if(TARGET ${_target})
      target_compile_definitions(${_target} PRIVATE "OVT_FFMPEG_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_ffmpeg>\"")
      add_dependencies(${_target} ovt_plugin_ffmpeg)
    endif()
  endforeach()
endif()

# #1810: the ffmpeg_hevc plugin's own SPS / PPS / slice segment reading and its CTU grouping (pure: no libavcodec).
if(OVT_BUILD_PLUGIN_FFMPEG)
  ovt_add_fuzz_target(plugin_ffmpeg_hevc_layout "${_ffmpeg_plugin_tests}/fuzz/fuzz_plugin_ffmpeg_hevc_layout.cpp")
  foreach(_target ovt_fuzz_plugin_ffmpeg_hevc_layout_regress ovt_fuzz_plugin_ffmpeg_hevc_layout)
    if(TARGET ${_target})
      target_sources(${_target} PRIVATE "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-ffmpeg/src/hevc_ctb_layout.cpp")
      target_include_directories(${_target} PRIVATE "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-ffmpeg/src")
    endif()
  endforeach()
endif()

# WI-2.171: push()/next() of the playback decoder table of ovt-plugin-ffmpeg (chapter 7 §7.6.3, chapter 14 §14.7.1).
# Same shape as plugin_push_ffmpeg above; input byte 0 picks the codec (H.264 or HEVC) and the thread count.
if(OVT_BUILD_PLUGIN_FFMPEG)
  ovt_add_fuzz_target(plugin_playback_ffmpeg "${_ffmpeg_plugin_tests}/fuzz/fuzz_plugin_playback_ffmpeg.cpp")
  foreach(_target ovt_fuzz_plugin_playback_ffmpeg_regress ovt_fuzz_plugin_playback_ffmpeg)
    if(TARGET ${_target})
      target_compile_definitions(${_target} PRIVATE "OVT_FFMPEG_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_ffmpeg>\"")
      add_dependencies(${_target} ovt_plugin_ffmpeg)
    endif()
  endforeach()
endif()

# WI-2.581: push() of ovt-plugin-aom (chapter 14 §14.7.1). Same shape as plugin_push_ffmpeg above; the plugin exists only
# with the bundled libaom (OVT_SYSTEM_LIBAOM=OFF), so the target does too.
if(OVT_BUILD_PLUGIN_AOM AND NOT OVT_SYSTEM_LIBAOM)
  ovt_add_fuzz_target(plugin_push_aom
                      "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-aom/tests/fuzz/fuzz_plugin_push_aom.cpp")
  foreach(_target ovt_fuzz_plugin_push_aom_regress ovt_fuzz_plugin_push_aom)
    if(TARGET ${_target})
      target_compile_definitions(${_target} PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\"")
      add_dependencies(${_target} ovt_plugin_aom)
    endif()
  endforeach()
endif()

# Issue #649 (WI-2.434 follow-up): the overlay builder's CPU side over untrusted FrameAnalysis bytes. The libovt-render
# builder files are compiled in directly (they need FlatBuffers only, no libplacebo), so the target exists in the
# linux-x64-fuzz preset, which sets OVT_BUILD_RENDER=OFF.
set(_render_dir "${PROJECT_SOURCE_DIR}/render")
ovt_add_fuzz_target(overlay_builder fuzz_overlay_builder.cpp)
foreach(_target ovt_fuzz_overlay_builder_regress ovt_fuzz_overlay_builder)
  if(TARGET ${_target})
    target_sources(
      ${_target} PRIVATE "${_render_dir}/src/overlay/builder.cpp" "${_render_dir}/src/overlay/heatmap_source.cpp"
                         "${_render_dir}/src/overlay/arrow_instances.cpp" "${_render_dir}/src/overlay/label_text.cpp")
    target_include_directories(${_target} PRIVATE "${_render_dir}/src" "${_render_dir}/include")
  endif()
endforeach()
unset(_render_dir)

# WI-2.582: push() of ovt-plugin-de265 (chapter 14 §14.7.1). Same shape as plugin_push_aom above; the target loads the
# built plugin module from its output directory, so it follows the plugin's own option.
if(OVT_BUILD_PLUGIN_DE265)
  ovt_add_fuzz_target(plugin_push_de265
                      "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-de265/tests/fuzz/fuzz_plugin_push_de265.cpp")
  foreach(_target ovt_fuzz_plugin_push_de265_regress ovt_fuzz_plugin_push_de265)
    if(TARGET ${_target})
      target_compile_definitions(${_target} PRIVATE "OVT_DE265_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_de265>\"")
      add_dependencies(${_target} ovt_plugin_de265)
    endif()
  endforeach()
endif()

# WI-1.119: AV1 frame-header peek, frame / temporal-unit grouping and the slot model over a Section 5 OBU stream.
ovt_add_fuzz_target(av1_frame_boundary fuzz_av1_frame_boundary.cpp)

# WI-1.121: the StreamIndex builder end to end (unit scan -> add_unit -> finish -> validate_stream_index).
ovt_add_fuzz_target(index_builder fuzz_index_builder.cpp)
# WI-1.121: the Stream C API (bytes -> ovt_container_open -> ovt_stream_open -> ovt_stream_build_index); WI-1.125
# adds the lazy-tree threshold and ovt_stream_unit_syntax() to it.
ovt_add_fuzz_target(stream_api fuzz_stream_api.cpp)
# WI-1.240a: the bitstream probe core on one bare unit (the elementary-stream path of ovt_stream_color).
ovt_add_fuzz_target(bitstream_probe fuzz_bitstream_probe.cpp)
# WI-1.131: the container-backed Stream (ISOBMFF bytes -> SampleTable walk -> split_units -> index -> unit bytes).
ovt_add_fuzz_target(container_stream fuzz_container_stream.cpp)
# WI-1.125: lazy EPB stripping in chunks against rbsp_from_nal().
ovt_add_fuzz_target(lazy_rbsp fuzz_lazy_rbsp.cpp)
# WI-4.112: the HRD buffer model over a built index (bytes -> index -> ovt_index_hrd_trace, twice, verified).
ovt_add_fuzz_target(hrd_trace fuzz_hrd_trace.cpp)
# WI-1.129: one unit through every header parser that accepts its type, against fresh canned contexts
# (fuzz_unit_contexts.inc, generated by tools/fuzz_seed.py --contexts). The index target of WI-1.129 is index_builder.
ovt_add_fuzz_target(h264_units fuzz_h264_units.cpp)
ovt_add_fuzz_target(h265_units fuzz_h265_units.cpp)
# WI-1.572 part d: the golden suite's whole-stream driver (core/tests/syntax/golden/) over the index_builder seed
# framings; it links the driver library, which core/tests/syntax defines.
ovt_add_fuzz_target(syntax_stream fuzz_syntax_stream.cpp)
target_link_libraries(ovt_fuzz_syntax_stream_regress PRIVATE ovt_syntax_golden)
target_include_directories(ovt_fuzz_syntax_stream_regress PRIVATE "${PROJECT_SOURCE_DIR}/core/tests/syntax/golden")
if(TARGET ovt_fuzz_syntax_stream)
  target_link_libraries(ovt_fuzz_syntax_stream PRIVATE ovt_syntax_golden)
  target_include_directories(ovt_fuzz_syntax_stream PRIVATE "${PROJECT_SOURCE_DIR}/core/tests/syntax/golden")
endif()
ovt_add_fuzz_target(av1_obus fuzz_av1_obus.cpp)
ovt_add_fuzz_target(sidx fuzz_sidx.cpp) # WI-4.210b: sidx reader of DASH SegmentBase resolution
# WI-4.304a: the sidecar protocol's JSON Lines framing, message parser and manifest parser (chapter 9 §9.7.1).
if(NOT ANDROID)
  ovt_add_fuzz_target(sidecar_messages fuzz_sidecar_messages.cpp)
endif()

# The canary (WI-0.033): inert unless OVT_FUZZ_CANARY is set, then it aborts on its seed. fuzz_canary_trips passes
# only if that replay crashes (expect_crash.cmake; WILL_FAIL cannot invert a signal). Label `canary`: no lane runs it.
ovt_add_fuzz_target(canary fuzz_canary.cpp)
add_test(NAME fuzz_canary_trips
         COMMAND "${CMAKE_COMMAND}" "-DEXE=$<TARGET_FILE:ovt_fuzz_canary_regress>"
                 "-DDIR=${CMAKE_CURRENT_SOURCE_DIR}/corpus/canary" -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_crash.cmake")
set_tests_properties(fuzz_canary_trips PROPERTIES LABELS "canary")

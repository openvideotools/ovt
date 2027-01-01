# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `metrics` module of libovt-core (chapter 0 §0.3, chapter 9 §9.2.1). WI-3.300: the plugin registry, the
# MetricJob state machine, the NormalizationConfig resolver, the JobSpec parser and the ovt/metrics.h entry
# points. WI-3.301: normalize/ (crop, bit depth, frame pairing). WI-3.302: normalize/ zimg_convert and resample_area (scale, chroma, range, colour). WI-3.303: normalize/ working domains. WI-3.311: pool/ (pooling, scene detection, frame-type grouping). WI-3.313: bd/ (BD-rate and BD-metric). WI-3.312: export/ (the §9.9 exporters; part a: CSV and FlatBuffers, part b: JSON; WI-3.310a: the libvmaf JSON). Sources go into ovt_core_objects, which ovt_core absorbs. Later work items add their directories here
# (normalize/, align/, kernels/, vmaf/, uvq/, sidecar/, pool/, bd/, export/).

# The NormalizationConfig JSON Schema (core/schema/normalization_config.schema.json) is embedded as a string
# literal, written below ${OVT_GENERATED_DIR} at configure time; an edit of the schema re-runs configure.
set(_ovt_norm_schema "${PROJECT_SOURCE_DIR}/core/schema/normalization_config.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ovt_norm_schema}")
file(READ "${_ovt_norm_schema}" OVT_NORMALIZATION_SCHEMA_TEXT)
configure_file(normalize/normalization_schema.inc.in "${OVT_GENERATED_DIR}/metrics/normalize/normalization_schema.inc"
               @ONLY)
unset(_ovt_norm_schema)
unset(OVT_NORMALIZATION_SCHEMA_TEXT)

target_sources(
  ovt_core_objects
  PRIVATE align/crop_detect.cpp
          align/signature.cpp
          align/spatial.cpp
          align/temporal.cpp
          bd/akima.cpp
          bd/bjontegaard.cpp
          bd/convex_hull.cpp
          bd/cubic.cpp
          bd/pchip.cpp
          host/align_inputs.cpp
          host/c_api.cpp
          host/chunked_scoring.cpp
          host/coded_frame_source.cpp
          host/display_defaults.cpp
          host/frame_source.cpp
          host/job_maps.cpp
          host/map_store.cpp
          host/planes_for_frame.cpp
          host/metric_job.cpp
          host/normalization_table.cpp
          host/plugin_registry.cpp
          host/run_id.cpp
          host/scene_feed.cpp
          host/score_loop.cpp
          host/sequence_combine.cpp
          export/csv.cpp
          export/fb.cpp
          export/json.cpp
          export/libvmaf_json.cpp
          jobspec_json.cpp
          kernels/de_itp.cpp
          kernels/identity.cpp
          kernels/psnr_hwy.cpp
          kernels/psnr_metric.cpp
          kernels/psnr_scalar.cpp
          kernels/pu21_metrics.cpp
          kernels/si_ti.cpp
          kernels/ssim_hwy.cpp
          kernels/ssim_metric.cpp
          kernels/ssim_scalar.cpp
          kernels/ssim_x264.cpp
          normalize/bit_depth.cpp
          normalize/bit_depth_hwy.cpp
          normalize/crop.cpp
          normalize/display_model.cpp
          normalize/domain.cpp
          normalize/eetf.cpp
          normalize/frame_pairing.cpp
          normalize/ictcp.cpp
          normalize/matrices.cpp
          normalize/matrices_hwy.cpp
          normalize/model_rgb.cpp
          normalize/normalization_config.cpp
          normalize/pipeline.cpp
          normalize/pu21.cpp
          normalize/resample_area.cpp
          normalize/transfer.cpp
          normalize/transfer_hwy.cpp
          normalize/zimg_convert.cpp
          pool/grouping.cpp
          pool/pooling.cpp
          pool/scene_cut.cpp
          vmaf/cambi_maps.cpp
          vmaf/vmaf_host.cpp)
# The ssim kernels promise bit-identical scalar and SIMD results: no fused multiply-add (WI-3.307). ssim_x264's float
# branch (bit depth > 9) must be bit-identical across architectures (chapter 9 §9.4.1, WI-3.590 acceptance test 4):
# clang contracts a*b+c into an FMA on arm64 by default, which x86_64 without -mfma does not.
set_source_files_properties(kernels/ssim_hwy.cpp kernels/ssim_scalar.cpp kernels/ssim_x264.cpp TARGET_DIRECTORY
                            ovt_core_objects PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
# The Y'CbCr → R'G'B' kernels (scalar and Highway) promise the same double arithmetic on every architecture: no fused
# multiply-add (#1737), as for the ssim kernels.
set_source_files_properties(normalize/matrices.cpp normalize/matrices_hwy.cpp TARGET_DIRECTORY ovt_core_objects
                            PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
# Google Highway (Apache-2.0, vcpkg port highway, found in core/CMakeLists.txt) for the SIMD kernels (WI-3.306).
target_link_libraries(ovt_core_objects PRIVATE "$<BUILD_INTERFACE:${hwy_TARGET}>")
# zimg (WTFPL, WI-3.302): resize, chroma, range and colour conversion of the normalisation stage (found in
# core/CMakeLists.txt).
target_link_libraries(ovt_core_objects PRIVATE "$<BUILD_INTERFACE:${zimg_TARGET}>")
# libvmaf (WI-3.309, chapter 9 §9.5): the static library of third_party/libvmaf.cmake (or the system library),
# linked into libovt-core. vmaf/vmaf_models.inc is generated by tools/gen_vmaf_ids.py and checked in.
target_link_libraries(ovt_core_objects PRIVATE "$<BUILD_INTERFACE:tp::vmaf>")
# nlohmann_json (the module headers expose nlohmann::json in their signatures, core-objects rule 1, #62) and
# the JSON Schema validator (WI-3.300 step 5; vcpkg port json-schema-validator, MIT). Both found by
# core/CMakeLists.txt; BUILD_INTERFACE keeps them out of the export set.
target_link_libraries(ovt_core_objects PUBLIC "$<BUILD_INTERFACE:${nlohmann_json_TARGET}>"
                      PRIVATE "$<BUILD_INTERFACE:${nlohmann_json_schema_validator_TARGET}>")
# MetricsReport.ovt_version (§9.9.3) carries the product version. ovt_version_string() lives in ovt_core only
# (version.cpp is not part of ovt_core_objects), so the report takes the value from the same definition.
set_source_files_properties(
  host/c_api.cpp TARGET_DIRECTORY ovt_core_objects
  PROPERTIES COMPILE_DEFINITIONS "OVT_VERSION_STRING_VALUE=\"${PROJECT_VERSION}${OVT_VERSION_SUFFIX}\"")
# WI-4.304: the sidecar protocol host (chapter 9 §9.7). POSIX shared memory and posix_spawn(); Android has no Python
# runtime for sidecars (§9.7) and no shm_open(), so the host is not built there.
if(NOT ANDROID)
  target_sources(ovt_core_objects PRIVATE sidecar/jsonl.cpp sidecar/shm_posix.cpp sidecar/sidecar_host.cpp)
  # WI-4.304c: sidecars as metric ids (the ovt_MetricApi adapter, its slots and the descriptor cache).
  target_sources(ovt_core_objects PRIVATE sidecar/sidecar_metric.cpp)
  # glibc before 2.34 keeps shm_open()/shm_unlink() in librt. Link it by its bare name, which the licence manifest
  # treats as a platform library (cmake/OvtLicenseTags.cmake), and only where libc lacks shm_open.
  include(CheckSymbolExists)
  check_symbol_exists(shm_open "sys/mman.h" OVT_HAVE_SHM_OPEN_IN_LIBC)
  if(NOT OVT_HAVE_SHM_OPEN_IN_LIBC)
    target_link_libraries(ovt_core_objects PRIVATE "$<BUILD_INTERFACE:rt>")
  endif()
  # posix_spawn_file_actions_addchdir_np() is glibc 2.29+ and macOS 10.15+; the manylinux_2_28 wheels have 2.28, so
  # sidecar_host.cpp falls back to a /bin/sh trampoline where it is missing.
  include(CheckCXXSymbolExists)
  set(CMAKE_REQUIRED_DEFINITIONS -D_GNU_SOURCE)
  check_cxx_symbol_exists(posix_spawn_file_actions_addchdir_np "spawn.h" OVT_HAVE_SPAWN_ADDCHDIR)
  unset(CMAKE_REQUIRED_DEFINITIONS)
  if(OVT_HAVE_SPAWN_ADDCHDIR)
    set_property(SOURCE sidecar/sidecar_host.cpp TARGET_DIRECTORY ovt_core_objects APPEND
                 PROPERTY COMPILE_DEFINITIONS OVT_HAVE_SPAWN_ADDCHDIR=1)
  endif()
endif()

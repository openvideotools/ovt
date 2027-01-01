# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `container` module of libovt-core (chapter 0 §0.3, chapter 08, WI-1.200): format sniffer, CNT-*
# diagnostic registry and the ovt_container_* entry points. Sources go into ovt_core_objects, which
# ovt_core absorbs. Per-format readers (WI-1.201 onwards) add their sources here.

target_sources(
  ovt_core_objects
  PRIVATE annexb.cpp
          byte_service.cpp
          c_api.cpp
          container.cpp
          validate_list.cpp
          isobmff/box_registry.cpp
          isobmff/box_registry.gen.cpp
          isobmff/box_walk.cpp
          isobmff/brands.cpp
          isobmff/cenc.cpp
          isobmff/cenc_report.cpp
          isobmff/brands_samples.cpp
          isobmff/decoders/fragment_boxes.cpp
          isobmff/decoders/index_boxes.cpp
          isobmff/decoders/codec_config.cpp
          isobmff/decoders/colour_hdr.cpp
          isobmff/decoders/encryption.cpp
          isobmff/decoders/meta_items.cpp
          isobmff/decoders/movie.cpp
          isobmff/decoders/phase4_misc.cpp
          isobmff/decoders/pssh_systems.cpp
          isobmff/decoders/quicktime.cpp
          isobmff/decoders/sample_entries.cpp
          isobmff/decoders/sample_groups.cpp
          isobmff/decoders/sample_tables.cpp
          isobmff/decoders/udta.cpp
          isobmff/decoders/uuid_boxes.cpp
          isobmff/edit_list.cpp
          isobmff/field_builder.cpp
          isobmff/fragments.cpp
          isobmff/hdr_summary.cpp
          isobmff/heif_items.cpp
          isobmff/lazy.cpp
          isobmff/paged_span.cpp
          isobmff/sample_table.cpp
          isobmff/tracks.cpp
          isobmff/validate.cpp
          isobmff/validate_samples.cpp
          diagnostics.cpp
          hdr_probe.cpp
          ebml/ebml_schema.cpp
          ebml/ebml_schema.gen.cpp
          ebml/ebml_walk.cpp
          ebml/codec_private.cpp
          ebml/matroska_model.cpp
          ebml/matroska_reader.cpp
          format_sniff.cpp
          hex_dump.cpp
          hex_format.cpp
          ivf.cpp
          mpegts/descriptors.cpp
          mpegts/hdr_probe_ts.cpp
          mpegts/pes.cpp
          mpegts/psi.cpp
          mpegts/timing.cpp
          mpegts/tr101290.cpp
          mpegts/ts_packets.cpp
          mxf_placeholder.cpp
          obu.cpp
          page_cache.cpp
          pix_fmt_grammar.cpp
          raw_frames.cpp
          rawyuv.cpp
          unit_source.cpp
          virtual_file/fetcher.cpp
          virtual_file/http_fetcher.cpp
          virtual_file/m3u8.cpp
          virtual_file/manifest_open.cpp
          virtual_file/mpd.cpp
          virtual_file/segment_cache.cpp
          virtual_file/virtual_file.cpp
          y4m.cpp)
# ovt_schemas orders the build after flatc and puts ovt_container_generated.h on the include path.
target_link_libraries(ovt_core_objects PRIVATE ovt_schemas)
# nlohmann_json parses the raw-YUV sidecar (WI-1.229); header-only, an implementation detail.
target_link_libraries(ovt_core_objects PRIVATE "$<BUILD_INTERFACE:${nlohmann_json_TARGET}>")
# The DASH MPD parser (WI-4.208) reads XML with pugixml (MIT); the target is found in core/CMakeLists.txt.
target_link_libraries(ovt_core_objects PRIVATE "$<BUILD_INTERFACE:${pugixml_TARGET}>")
# The HTTP(S) fetcher of the DASH/HLS virtual file (WI-4.210) uses libcurl (curl licence).
target_link_libraries(ovt_core_objects PRIVATE "$<BUILD_INTERFACE:${CURL_TARGET}>")
target_compile_definitions(ovt_core_objects PRIVATE OVT_HAVE_CURL=1)

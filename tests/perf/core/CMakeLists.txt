# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Core-module benchmarks (chapter 14 §14.9.3 names `bench_core_*` for new rows; WI-0.560 adds only the smoke
# benchmark that validates the harness).

ovt_add_benchmark(core bench_smoke LIBRARIES ovt_core_objects)
ovt_add_benchmark(core bench_container_open_moov_1h LIBRARIES ovt_core_objects)
ovt_add_benchmark(core bench_container_sample_table_1h LIBRARIES ovt_core_objects)
ovt_add_benchmark(core bench_container_fragments_3600 LIBRARIES ovt_core_objects)
# The demuxer is a module class (not exported by ovt_core), so the benchmark links the module objects and their
# generated schema headers like the demux unit tests do.
ovt_add_benchmark(core bench_demux_packets_1h LIBRARIES ovt_core_objects ovt_schemas)
# WI-1.573b: ovt_stream_build_index() over a container-backed stream. It reads the schema headers of the StreamIndex
# (frame count check), hence ovt_schemas.
ovt_add_benchmark(core bench_index LIBRARIES ovt_core_objects ovt_schemas)

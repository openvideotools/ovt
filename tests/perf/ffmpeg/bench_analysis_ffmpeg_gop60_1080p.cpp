// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// bench_analysis_ffmpeg_gop60_1080p: GOP analysis time of ovt-plugin-ffmpeg through the host (chapter 14 §14.9.3, issue
// #1822): corpus entry syn_h264_gop60_1080p (recipe 26), decode index 59 with the Reconstruction plane, a fresh
// analysis handle per iteration. The body is shared with the other plugin benchmarks in tests/perf/analysis_gop.hpp.

#include "analysis_gop.hpp"

int main(int argc, char** argv) {
  return ovt::perf::analysis::main_for(argc, argv, "bench_analysis_ffmpeg_gop60_1080p", OVT_FFMPEG_PLUGIN_DIR,
                                       "syn_h264_gop60_1080p", "ffmpeg");
}

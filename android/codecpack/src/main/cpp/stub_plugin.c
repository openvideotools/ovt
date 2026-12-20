// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// TEST-ONLY stub analysis plugin (WI-0.053): a well-formed ovt_AnalysisDecoderApi table whose decoder never produces
// a frame. It lets the emulator tests see a plugin appear (or not appear) in ovt_plugins_list depending on the
// codec-pack signature rule and the "Allow user plugins" toggle of chapter 13 §13.4.6. Never shipped.

#include <stddef.h>
#include <stdint.h>

#include "ovt/abi/analysis_decoder_v1.h"

static const ovt_AnalysisCaps kCaps = {
    .struct_size = sizeof(ovt_AnalysisCaps),
    .codec = 4, /* ovt.fb.Codec.VP9: no other plugin claims it, so the stub never becomes a default */
    .plane_stages = 0,
    .grid_fields = 0,
    .has_symbol_accounting = 0,
    .bit_exact = 0,
    .supports_threads = 0,
    .id = "stub",
    .version = "0.0.0-test",
    .license = "GPL-3.0-or-later",
    .notes = "test-only stub of the codec pack skeleton (WI-0.053)",
};

static const ovt_AnalysisCaps* stub_caps(void) {
  return &kCaps;
}

static ovt_status stub_create(const uint8_t* codec_private, size_t len, int threads, ovt_AnalysisDecoder** out) {
  (void)codec_private;
  (void)len;
  (void)threads;
  if (out != NULL) *out = NULL;
  return OVT_E_UNSUPPORTED;
}

static void stub_destroy(ovt_AnalysisDecoder* dec) {
  (void)dec;
}

static ovt_status stub_push(ovt_AnalysisDecoder* dec, const uint8_t* unit, size_t len, int32_t hint, int64_t pts) {
  (void)dec;
  (void)unit;
  (void)len;
  (void)hint;
  (void)pts;
  return OVT_E_UNSUPPORTED;
}

static ovt_status stub_pull(ovt_AnalysisDecoder* dec, uint32_t mask, ovt_Buffer* out_fb) {
  (void)dec;
  (void)mask;
  if (out_fb != NULL) {
    out_fb->data = NULL;
    out_fb->size = 0;
  }
  return OVT_OK;
}

static ovt_status stub_plane(ovt_AnalysisDecoder* dec, const char* blob_id, const uint8_t** data, size_t* size) {
  (void)dec;
  (void)blob_id;
  (void)data;
  (void)size;
  return OVT_E_UNSUPPORTED;
}

static void stub_release(ovt_AnalysisDecoder* dec, ovt_Buffer fb) {
  (void)dec;
  (void)fb;
}

static ovt_status stub_flush(ovt_AnalysisDecoder* dec) {
  (void)dec;
  return OVT_OK;
}

static const ovt_AnalysisDecoderApi kApi = {
    .struct_size = sizeof(ovt_AnalysisDecoderApi),
    .abi_version = OVT_ANALYSIS_ABI_VERSION,
    .caps = stub_caps,
    .create = stub_create,
    .destroy = stub_destroy,
    .push = stub_push,
    .pull = stub_pull,
    .plane = stub_plane,
    .release = stub_release,
    .flush = stub_flush,
};

const ovt_AnalysisDecoderApi* ovt_analysis_decoder_v1(void) {
  return &kApi;
}

/* SPDX-FileCopyrightText: 2026 The Open Video Tools contributors */
/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* WI-2.151b: ovt/analysis.h compiles as C11 (chapter 12 §12.3.1 rule 1); a compile-only check. WI-2.521d adds the
 * ovt_verify_* declarations. */
#include "ovt/analysis.h"

static int frame_cb(const ovt_Buffer* fa, void* user) {
  (void)fa;
  (void)user;
  return 0;
}

int ovt_c_api_analysis_compiles(ovt_Stream* stream) {
  ovt_Analysis* analysis = NULL;
  ovt_Buffer fa = {NULL, 0};
  ovt_PlaneView view;
  ovt_analysis_frame_fn cb = frame_cb;
  if (ovt_analysis_open(stream, NULL, &analysis) != OVT_OK) {
    return 1;
  }
  (void)ovt_analysis_plugin_id(analysis);
  (void)ovt_analysis_caps(analysis);
  (void)ovt_analysis_frame(analysis, 0, 1U, NULL, &fa);
  (void)ovt_analysis_range(analysis, 0, 1, 0U, NULL, cb, NULL);
  (void)ovt_analysis_plane(analysis, "id", &view);
  (void)ovt_analysis_plane_copy(analysis, "id", &fa);
  ovt_buffer_free(&fa);
  /* WI-2.521d: the verify handle (chapter 12 §12.3.10). */
  {
    ovt_VerifyOptions options = {sizeof(ovt_VerifyOptions), 0U, 0U, OVT_VERIFY_PLANES | OVT_VERIFY_GRIDS};
    ovt_Verify* verify = NULL;
    ovt_Buffer report = {NULL, 0};
    if (ovt_verify_open(analysis, analysis, &options, &verify) == OVT_OK) {
      (void)ovt_verify_frame(verify, 0, NULL, &report);
      (void)ovt_verify_map(verify, "verify/0", &view);
      (void)ovt_verify_report(verify, &report);
      ovt_buffer_free(&report);
    }
    ovt_verify_close(verify);
  }
  ovt_analysis_close(analysis);
  return 0;
}

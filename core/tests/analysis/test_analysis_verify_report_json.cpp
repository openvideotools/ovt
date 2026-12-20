// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.106 step 4: the JSON of a VerifyReport (chapter 7 §7.6.4 "VerifyReport FlatBuffer + JSON") through the
// §6.8.1 exporter, with the appended fields (diagnostics, mismatch map) present and the text deterministic.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <vector>

#include "ovt_model_generated.h"
#include "verify_mode.hpp"

namespace verify = ovt::analysis::verify;

TEST_CASE("verify_mode: VerifyReport JSON carries the checks, frames and diagnostics",
          "[fast][unit][analysis][verify]") {
  verify::FrameResult r;
  r.frame = ovt::fb::FrameId(3, 3);
  r.ok = false;
  r.plane_mismatch_mask = 1;
  r.max_abs_diff = 16;
  r.first_mismatch_x = 5;
  r.first_mismatch_y = 3;
  r.mismatch_map = {0, 1, 0, 0, 0, 0, 0, 0};
  r.mismatch_cells_w = 4;
  r.mismatch_cells_h = 2;
  r.against = verify::CheckStatus::Fail;
  r.diagnostics.push_back(verify::Diag{ovt::fb::Severity::Error, "VER-0001",
                                       "reconstruction mismatch at (5,3) plane 0: 1 != 17", "H.265 D.3.19"});
  verify::ReportBuilder rb("against", "de265", "hm", 0);
  rb.add_frame(r, "map-3");
  const std::vector<uint8_t> buf = rb.finish();

  const std::string pretty = verify::report_json(buf);
  CHECK(pretty.find("\"mode\": \"against\"") != std::string::npos);
  CHECK(pretty.find("\"plugin\": \"de265\"") != std::string::npos);
  CHECK(pretty.find("\"oracle\": \"hm\"") != std::string::npos);
  CHECK(pretty.find("\"frames_failed\": 1") != std::string::npos);
  CHECK(pretty.find("\"code\": \"VER-0001\"") != std::string::npos);
  CHECK(pretty.find("reconstruction mismatch at (5,3) plane 0: 1 != 17") != std::string::npos);
  CHECK(pretty.find("\"first_mismatch_x\": 5") != std::string::npos);
  CHECK(pretty.find("\"mismatch_map_blob\": \"map-3\"") != std::string::npos);
  CHECK(pretty.find("\"mismatch_cells_w\": 4") != std::string::npos);
  CHECK(pretty.find("\"name\": \"against\"") != std::string::npos);
  CHECK(pretty.find("\"status\": \"fail\"") != std::string::npos);
  CHECK(pretty.find("\"status\": \"skipped\"") != std::string::npos);
  CHECK(pretty.back() == '\n');
  CHECK(verify::report_json(buf) == pretty);  // deterministic (§0.7.5)
  const std::string compact = verify::report_json(buf, /*compact=*/true);
  CHECK(compact.find('\n') == std::string::npos);
  CHECK(compact.find("\"code\": \"VER-0001\"") != std::string::npos);  // compact keeps the `": "` separator
}

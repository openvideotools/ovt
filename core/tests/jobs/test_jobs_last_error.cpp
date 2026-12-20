// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.511 follow-up: an exception that ovt::jobs::run converts (chapter 12 §12.3.1 rule 8) leaves the Diagnostic of
// §12.3.3 as the last error of the thread that called run(), not of the pool worker that ran the body.

#include <catch2/catch_test_macros.hpp>

#include <new>
#include <stdexcept>
#include <string>
#include <string_view>

#include "jobs/job_internal.hpp"
#include "ovt/cxx/cancel.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/jobs.h"
#include "ovt/status.h"

namespace {

using ovt::jobs::Cancel;
using ovt::jobs::Pool;

// The last error's JSON without its whitespace (ovt_last_error_json() is the pretty §6.8.1 text).
std::string json() {
  std::string text;
  for (const char c : std::string_view{ovt_last_error_json()}) {
    if (c != ' ' && c != '\n') {
      text.push_back(c);
    }
  }
  return text;
}

bool has(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

ovt_status run_throwing_runtime_error() {
  return ovt::jobs::run(nullptr, "test", [](Cancel&, const Pool::ProgressSink&) -> ovt_status {
    throw std::runtime_error("boom-in-job");
  });
}

ovt_status run_throwing_bad_alloc() {
  return ovt::jobs::run(nullptr, "test",
                        [](Cancel&, const Pool::ProgressSink&) -> ovt_status { throw std::bad_alloc(); });
}

ovt_status run_throwing_int() {
  return ovt::jobs::run(nullptr, "test", [](Cancel&, const Pool::ProgressSink&) -> ovt_status { throw 7; });
}

}  // namespace

TEST_CASE("jobs::run: a std::exception in the body is API-0001 with its text", "[fast][jobs]") {
  REQUIRE(run_throwing_runtime_error() == OVT_E_INTERNAL);
  const std::string text = json();
  REQUIRE(has(text, "\"code\":\"API-0001\""));
  REQUIRE(has(text, "boom-in-job"));
  REQUIRE(ovt_last_error().size > 0);
}

TEST_CASE("jobs::run: std::bad_alloc in the body is API-0002", "[fast][jobs]") {
  REQUIRE(run_throwing_bad_alloc() == OVT_E_NOMEM);
  REQUIRE(has(json(), "\"code\":\"API-0002\""));
}

TEST_CASE("jobs::run: a non-standard exception is API-0001", "[fast][jobs]") {
  REQUIRE(run_throwing_int() == OVT_E_INTERNAL);
  const std::string text = json();
  REQUIRE(has(text, "\"code\":\"API-0001\""));
  REQUIRE(has(text, "unknownexceptioninajob"));
}

TEST_CASE("jobs::run: cancellation records no last error", "[fast][jobs]") {
  ovt_job_set_progress_callback(nullptr, nullptr, nullptr);  // enters the boundary guard, which clears the last error
  const ovt_status st =
      ovt::jobs::run(nullptr, "test", [](Cancel&, const Pool::ProgressSink&) -> ovt_status { throw ovt::Cancelled(); });
  REQUIRE(st == OVT_E_CANCELLED);
  REQUIRE(json() == "null");
}

TEST_CASE("jobs::run: the error is the calling thread's when the body runs inline on a worker", "[fast][jobs]") {
  Pool pool(1);
  ovt_status inner = OVT_OK;
  std::string inner_json;
  const ovt::jobs::JobHandle h = pool.submit("outer", [&](Cancel&, const Pool::ProgressSink&) {
    inner = run_throwing_runtime_error();  // on a worker: run() executes the body inline
    inner_json = json();
    return OVT_OK;
  });
  h.wait();
  REQUIRE(inner == OVT_E_INTERNAL);
  REQUIRE(has(inner_json, "boom-in-job"));
}

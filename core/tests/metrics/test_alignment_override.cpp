// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.309: the manual alignment override (MetricJob::set_alignment behind ovt_metrics_job_set_alignment) and the
// `segments` key of the alignment JSON (chapter 9 §9.3.1 step 7, §9.10 item 2; ruling on #2141). Acceptance test 1:
// a job cancelled during Scoring through its ovt_Job, then given the override and run again, re-runs from Probing with
// temporal.mode = fixed and reports normalization.alignment.status == "fixed". Acceptance test 2: `segments` of the
// WI-3.304 AT2 fixture. The fixtures are core/tests/data/metrics_job (make_metrics_job_fixtures.sh).

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/psnr_metric.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt/jobs.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace {

using ovt::metrics::AlignmentReport;
using ovt::metrics::JobEvent;
using ovt::metrics::JobSpec;
using ovt::metrics::JobState;
using ovt::metrics::MetricJob;
using ovt::metrics::PluginRegistry;

std::string fixture(const char* name) {
  return (std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/metrics_job" / name).string();
}

PluginRegistry::Options no_files() {
  PluginRegistry::Options o;
  o.ovt_metric_path = std::string();
  o.ovt_plugin_path = std::string();
  o.defaults = std::vector<std::string>{};
  return o;
}

// The in-tree kernels only (no plugin directory is scanned). `cancel_at` cancels `cancel_job` (thread-safe,
// ovt/jobs.h) the first time that state is entered, the way a GUI thread does while the worker runs the job.
struct Fixture {
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_files()};
  std::vector<JobEvent> events;
  std::optional<JobState> cancel_at;
  ovt_Job* cancel_job = nullptr;
  Fixture() { ovt::metrics::register_builtin_kernels(registry); }

  std::unique_ptr<MetricJob> make(const JobSpec& spec) {
    return MetricJob::create(
        spec, pool,
        [this](const JobEvent& e) {
          events.push_back(e);
          if (cancel_at && e.state == *cancel_at && cancel_job != nullptr) {
            ovt_job_cancel(cancel_job);
          }
        },
        registry);
  }

  std::vector<JobState> states() const {
    std::vector<JobState> out;
    for (const JobEvent& e : events) {
      if (out.empty() || out.back() != e.state) {
        out.push_back(e.state);
      }
    }
    return out;
  }
};

JobSpec drop7_spec(const char* normalization = "{}") {
  JobSpec spec;
  spec.ref_path = fixture("long_ref_h264.mp4");
  spec.dist_path = fixture("long_drop7_h264.mp4");
  spec.metrics.push_back({"psnr", "{}"});
  spec.normalization_json = normalization;
  return spec;
}

bool has_code(const ovt::fb::MetricsResultT& r, const std::string& code) {
  return std::any_of(r.diagnostics.begin(), r.diagnostics.end(), [&](const auto& d) { return d->code == code; });
}

nlohmann::json alignment_of(const ovt::fb::MetricsResultT& r) {
  return nlohmann::json::parse(r.normalization).at("alignment");
}

const std::vector<JobState> kOnePass{JobState::Probing, JobState::Aligning, JobState::Scoring, JobState::Pooling,
                                     JobState::Done};

// What every fixed re-run of the drop-7 pair must report (the auto run of WI-3.321b finds the same 89 pairs).
void check_fixed_drop7(const MetricJob& job, int offset) {
  const AlignmentReport& a = job.alignment();
  CHECK(a.status == "fixed");
  CHECK(a.offset_frames == offset);
  CHECK(a.confidence == 0.0);  // nothing was searched
  REQUIRE(job.results().size() == 1);
  const ovt::fb::MetricsResultT& r = job.results().front();
  const nlohmann::json norm = nlohmann::json::parse(r.normalization);
  CHECK(norm.at("alignment").at("status") == "fixed");
  CHECK(norm.at("alignment").at("offset_frames") == offset);
  CHECK(norm.at("alignment").at("segments") == nlohmann::json::array());
  CHECK(norm.at("temporal").at("mode") == "fixed");
  CHECK(norm.at("temporal").at("offset_frames") == offset);
  CHECK(norm.at("spatial").at("mode") == "none");
  CHECK(r.alignment_offset_frames == offset);
  REQUIRE(r.normalization_config);
  CHECK(r.normalization_config->alignment == ovt::fb::AlignmentMode::FixedOffset);
  CHECK(r.normalization_config->alignment_offset_frames == offset);
  CHECK(r.normalization_config->alignment_search_range == 0);
  CHECK(r.frames.size() == 89);
  CHECK(r.frames_total == 89);
  CHECK_FALSE(has_code(r, "VQ-ALIGN-0004"));  // fixed mode: the user chose the offset (§9.3.1 step 6)
  CHECK_FALSE(has_code(r, "VQ-ALIGN-0001"));
}

}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("WI-4.309 AT1: a job cancelled in Scoring, given the override and run again, re-runs with a fixed alignment",
          "[metrics][job][run][alignment][fast]") {
  Fixture f;
  ovt_Job* cancel = nullptr;
  REQUIRE(ovt_job_create(&cancel) == OVT_OK);
  f.cancel_job = cancel;
  f.cancel_at = JobState::Scoring;
  auto job = f.make(drop7_spec());
  // The GUI's sequence of §9.10 item 2: cancel through the ovt_Job ...
  CHECK(job->run(cancel) == OVT_E_CANCELLED);
  CHECK(job->state() == JobState::Cancelled);
  CHECK(job->status() == OVT_E_CANCELLED);
  CHECK(f.states() ==
        std::vector<JobState>{JobState::Probing, JobState::Aligning, JobState::Scoring, JobState::Cancelled});
  CHECK(job->results().empty());
  CHECK(job->run(cancel) == OVT_E_INVALID_ARG);  // a job runs once per arming
  // ... set the override, which re-arms the job and reports the fixed alignment right away ...
  job->set_alignment(7, 0, 0);
  CHECK(job->state() == JobState::Created);
  CHECK(job->alignment().offset_frames == 7);
  CHECK(job->alignment().status == "fixed");
  // ... and run again, from Probing, with temporal.mode = fixed.
  ovt_job_reset(cancel);
  f.cancel_at.reset();
  f.events.clear();
  REQUIRE(job->run(cancel) == OVT_OK);
  CHECK(job->state() == JobState::Done);
  CHECK(f.states() == kOnePass);
  check_fixed_drop7(*job, 7);
  CHECK(job->run(cancel) == OVT_E_INVALID_ARG);
  ovt_job_free(cancel);
}

TEST_CASE("WI-4.309: the override before run() is the fixed alignment of §9.3.1 step 8",
          "[metrics][job][run][alignment][fast]") {
  Fixture f;
  SECTION("temporal offset") {
    auto job = f.make(drop7_spec());
    job->set_alignment(7, 0, 0);
    CHECK(job->alignment().status == "fixed");  // reported before the run, like a configured fixed offset
    CHECK(job->alignment().offset_frames == 7);
    REQUIRE(job->run(nullptr) == OVT_OK);
    CHECK(f.states() == kOnePass);
    check_fixed_drop7(*job, 7);
  }
  SECTION("a later call replaces the earlier one, and the user's other normalisation keys stay") {
    auto job = f.make(drop7_spec(R"({"temporal":{"search_frames":5},"scale":{"kernel":"lanczos"}})"));
    job->set_alignment(3, 0, 0);
    job->set_alignment(7, 0, 0);
    REQUIRE(job->run(nullptr) == OVT_OK);
    const nlohmann::json norm = nlohmann::json::parse(job->results().front().normalization);
    CHECK(norm.at("temporal").at("offset_frames") == 7);
    CHECK(norm.at("temporal").at("mode") == "fixed");
    CHECK(norm.at("temporal").at("search_frames") == 5);
    CHECK(norm.at("scale").at("kernel") == "lanczos");
  }
  SECTION("spatial shift: the given shift replaces the search and scores like the found one") {
    const auto run = [&f](const char* cfg, bool override) {
      JobSpec spec;
      spec.ref_path = fixture("lb_ref_h264.mp4");
      spec.dist_path = fixture("lb_shift2_h264.mp4");
      spec.metrics.push_back({"psnr", "{}"});
      spec.normalization_json = cfg;
      auto job = f.make(spec);
      if (override) {
        job->set_alignment(0, 2, 0);  // dist(x + 2, y) matches ref(x, y), as the search of WI-3.321b finds
      }
      REQUIRE(job->run(nullptr) == OVT_OK);
      return std::make_pair(job->alignment(), job->results().front());
    };
    const auto [found, found_r] = run(R"({"temporal":{"mode":"fixed"},"spatial":{"mode":"search"}})", false);
    const auto [given, given_r] = run(R"({"spatial":{"mode":"search"}})", true);
    REQUIRE(found.shift_x == 2);
    CHECK(given.shift_x == 2);
    CHECK(given.shift_y == 0);
    CHECK(given.status == "fixed");
    const nlohmann::json norm = nlohmann::json::parse(given_r.normalization);
    CHECK(norm.at("spatial").at("mode") == "none");
    CHECK(norm.at("spatial").at("shift_x") == 2);
    CHECK(norm.at("temporal").at("mode") == "fixed");
    CHECK_FALSE(has_code(given_r, "VQ-ALIGN-0002"));  // the user chose the shift: no warning
    REQUIRE(given_r.frames.size() == found_r.frames.size());
    for (size_t k = 0; k < given_r.frames.size(); ++k) {
      CHECK(given_r.frames[k]->values == found_r.frames[k]->values);
    }
  }
  SECTION("an invalid normalisation text still fails in Probing with the override set") {
    auto job = f.make(drop7_spec("[1,2"));
    job->set_alignment(7, 0, 0);
    CHECK(job->run(nullptr) == OVT_E_INVALID_ARG);
    CHECK(job->state() == JobState::Failed);
    // A failed job is re-armed too; the text is still invalid, so it fails the same way.
    job->set_alignment(7, 0, 0);
    CHECK(job->state() == JobState::Created);
    CHECK(job->run(nullptr) == OVT_E_INVALID_ARG);
  }
}

TEST_CASE("WI-4.309: the override after Done re-arms one more run that replaces the results",
          "[metrics][job][run][alignment][fast]") {
  Fixture f;
  auto job = f.make(drop7_spec());
  REQUIRE(job->run(nullptr) == OVT_OK);
  CHECK(job->alignment().status == "ok");
  CHECK(job->run(nullptr) == OVT_E_INVALID_ARG);  // runs once ...
  job->set_alignment(7, 0, 0);
  CHECK(job->state() == JobState::Created);  // ... until re-armed: back to Created, the report is gone
  CHECK(job->results().empty());
  CHECK(job->alignment().status == "fixed");
  f.events.clear();
  REQUIRE(job->run(nullptr) == OVT_OK);
  CHECK(f.states() == kOnePass);
  check_fixed_drop7(*job, 7);
  CHECK(job->run(nullptr) == OVT_E_INVALID_ARG);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("WI-4.309 AT2: segments appear in the alignment JSON when realign_per_gop follows an offset change",
          "[metrics][job][run][alignment][fast]") {
  Fixture f;
  JobSpec spec;
  spec.ref_path = fixture("long_ref_h264.mp4");
  spec.dist_path = fixture("long_dup3_h264.mp4");
  spec.metrics.push_back({"psnr", "{}"});
  spec.normalization_json = R"({"temporal":{"realign_per_gop":true}})";
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const AlignmentReport& a = job->alignment();
  REQUIRE(a.segments.size() >= 2);  // (0, 0) then (48, -3): the WI-3.304 AT2 fixture (WI-3.321b)
  const std::string text = ovt::metrics::alignment_json(a);
  const nlohmann::json doc = nlohmann::json::parse(text);
  // Keys sorted: confidence, offset_frames, segments, shift_x, shift_y, status.
  CHECK(text.find("\"offset_frames\"") < text.find("\"segments\""));
  CHECK(text.find("\"segments\"") < text.find("\"shift_x\""));
  REQUIRE(doc.at("segments").is_array());
  REQUIRE(doc.at("segments").size() == a.segments.size());
  CHECK(doc.at("segments")[0] == nlohmann::json{{"offset_frames", 0}, {"ref_frame", 0}});
  bool found = false;
  for (const nlohmann::json& s : doc.at("segments")) {
    CHECK(s.size() == 2);
    found = found || s == nlohmann::json{{"offset_frames", -3}, {"ref_frame", 48}};
  }
  CHECK(found);
  // The same object is normalization.alignment of the result (§9.2.4), and a fixed job has an empty array.
  CHECK(alignment_of(job->results().front()).at("segments") == doc.at("segments"));
  auto fixed = f.make(drop7_spec(R"({"temporal":{"mode":"fixed","offset_frames":7,"realign_per_gop":true}})"));
  REQUIRE(fixed->run(nullptr) == OVT_OK);
  CHECK(alignment_of(fixed->results().front()).at("segments") == nlohmann::json::array());
}

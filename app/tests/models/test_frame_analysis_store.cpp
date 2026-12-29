// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of FrameAnalysisStore (WI-2.480; chapter 11 §11.3.2, chapter 0 §0.7.3) against a fake FrameAnalyzer, so they
// need no plugin. Acceptance test 1: 30 frames sought in rapid succession start at most two jobs (the last two).
// Acceptance test 2: `A` on an unanalysed frame shows the pending band, which goes away when the FlatBuffer arrives.

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QObject>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "flatbuffers/flatbuffers.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::FrameAnalysisStore;
using ovt::app::FrameId;
using ovt::app::JobsModel;
using ovt::app::testing::spin_until;

FrameId frame(int decode_index) {
  FrameId id;
  id.decode_index = decode_index;
  id.display_index = decode_index;
  return id;
}

// Delivers a minimal FrameAnalysis whose plugin_version names the frame; can be held back until released.
class FakeAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  std::atomic<bool> hold{false};
  std::atomic<bool> corrupt{false};
  std::atomic<ovt_status> fail{OVT_OK};  // returned as is (#1876), with `error` as the last error
  Error error;

  Error last_error() override { return error; }

  ovt_status analyse(int decode_index, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      calls_.push_back(decode_index);
    }
    while (hold.load()) {
      if (ovt_job_is_cancelled(job) != 0) {
        return OVT_E_CANCELLED;
      }
      std::this_thread::sleep_for(1ms);
    }
    if (fail.load() != OVT_OK) {
      return fail.load();
    }
    if (corrupt.load()) {
      out.assign(8, 0xFF);
      return OVT_OK;
    }
    flatbuffers::FlatBufferBuilder builder;
    const auto version = builder.CreateString(std::to_string(decode_index));
    ovt::fb::FrameAnalysisBuilder analysis(builder);
    analysis.add_schema_version(1);
    analysis.add_plugin_version(version);
    builder.Finish(analysis.Finish());
    const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
    out.assign(bytes.begin(), bytes.end());
    return OVT_OK;
  }

  [[nodiscard]] std::vector<int> calls() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return calls_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<int> calls_;
};

// Delivers a FrameAnalysis that lists one plane when the request carried any plane bit, and records every mask.
class PlaneMaskAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  ovt_status analyse(int decode_index, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    return analyse_with_planes(decode_index, 0, job, out);
  }
  ovt_status analyse_with_planes(int decode_index, std::uint32_t mask, ovt_Job* /*job*/,
                                 std::vector<std::uint8_t>& out) override {
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      requests_.emplace_back(decode_index, mask);
    }
    ovt::fb::FrameAnalysisT fa;
    fa.schema_version = 1;
    if (mask != 0) {
      auto ref = std::make_unique<ovt::fb::PlaneRefT>();
      ref->stage = ovt::fb::PlaneStage::Reconstruction;
      ref->width = 16;
      ref->height = 16;
      ref->sample_bytes = 1;
      ref->blob_id = "plane";
      fa.planes.push_back(std::move(ref));
    }
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(ovt::fb::FrameAnalysis::Pack(builder, &fa));
    const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
    out.assign(bytes.begin(), bytes.end());
    return OVT_OK;
  }

  [[nodiscard]] std::vector<std::pair<int, std::uint32_t>> requests() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return requests_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<std::pair<int, std::uint32_t>> requests_;
};

bool has_planes(FrameAnalysisStore& store, int index) {
  const auto* a = store.get(frame(index));
  return a != nullptr && a->planes() != nullptr && !a->planes()->empty();
}

bool idle(const JobsModel& jobs) {
  return jobs.activeCount() == 0;
}

}  // namespace

TEST_CASE("FrameAnalysisStore: a scrub of 30 frames starts at most two jobs, the last two", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  std::vector<int> arrived;
  QObject::connect(&store, &FrameAnalysisStore::arrived, &store,
                   [&](FrameId id) { arrived.push_back(id.decode_index); });

  for (int i = 0; i < 30; ++i) {
    store.request(frame(i));
  }
  REQUIRE(spin_until([&] { return arrived.size() == 2; }, 3s));
  REQUIRE(spin_until([&] { return idle(jobs); }, 1s));
  CHECK(store.jobsStarted() == 2);
  CHECK(store.contains(frame(28)));
  CHECK(store.contains(frame(29)));
  CHECK_FALSE(store.contains(frame(0)));
  CHECK(store.size() == 2);
}

TEST_CASE("FrameAnalysisStore: A shows the pending band until the FlatBuffer arrives", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  analyzer.hold = true;
  FrameAnalysisStore store(&jobs, &analyzer);
  int arrivals = 0;
  QObject::connect(&store, &FrameAnalysisStore::arrived, &store, [&](FrameId) { ++arrivals; });

  store.setCurrentFrame(frame(7));
  CHECK_FALSE(store.pending());
  store.request(frame(7), true);  // the A key: no coalescing wait
  CHECK(store.pending());
  CHECK(store.text().contains(QStringLiteral("press A")));
  REQUIRE(spin_until([&] { return !analyzer.calls().empty(); }, 2s));
  CHECK(store.pending());
  CHECK(store.get(frame(7)) == nullptr);

  analyzer.hold = false;
  REQUIRE(spin_until([&] { return arrivals == 1; }, 3s));
  CHECK_FALSE(store.pending());
  const auto* analysis = store.get(frame(7));
  REQUIRE(analysis != nullptr);
  CHECK(analysis->plugin_version()->str() == "7");
}

TEST_CASE("FrameAnalysisStore: the LRU holds 64 grids and get() refreshes recency", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  for (int i = 0; i < 64; ++i) {
    store.request(frame(i), true);
    REQUIRE(spin_until([&] { return store.contains(frame(i)); }, 3s));
  }
  CHECK(store.size() == 64);
  CHECK(store.get(frame(0)) != nullptr);  // frame 0 is now the most recently used; frame 1 the oldest
  store.request(frame(64), true);
  REQUIRE(spin_until([&] { return store.contains(frame(64)); }, 3s));
  CHECK(store.size() == 64);
  CHECK(store.contains(frame(0)));
  CHECK_FALSE(store.contains(frame(1)));
  CHECK(store.jobsStarted() == 65);
  // A resident frame is not analysed again.
  store.request(frame(5), true);
  CHECK(store.jobsStarted() == 65);
}

TEST_CASE("FrameAnalysisStore: cancelAll stops the running job and drops queued requests", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  analyzer.hold = true;
  FrameAnalysisStore store(&jobs, &analyzer);
  int arrivals = 0;
  QObject::connect(&store, &FrameAnalysisStore::arrived, &store, [&](FrameId) { ++arrivals; });
  store.setCurrentFrame(frame(3));
  store.request(frame(3), true);
  store.request(frame(4));  // still coalescing
  REQUIRE(spin_until([&] { return !analyzer.calls().empty(); }, 2s));
  store.cancelAll();
  REQUIRE(spin_until([&] { return idle(jobs); }, 3s));
  CHECK_FALSE(store.pending());
  CHECK(arrivals == 0);
  CHECK(store.jobsStarted() == 1);  // frame 4 never started
  CHECK(store.size() == 0);
}

TEST_CASE("FrameAnalysisStore: auto-analyse off ignores requestIfAuto; a corrupt buffer is not stored",
          "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.setAutoAnalyse(false);
  store.requestIfAuto(frame(1));
  CHECK_FALSE(store.pending());
  CHECK(store.jobsStarted() == 0);

  analyzer.corrupt = true;
  int status = OVT_OK;
  QObject::connect(&store, &FrameAnalysisStore::failed, &store, [&](FrameId, int s) { status = s; });
  store.request(frame(2), true);
  REQUIRE(spin_until([&] { return status != OVT_OK; }, 3s));
  CHECK(status == OVT_E_CORRUPT);
  CHECK_FALSE(store.contains(frame(2)));
}

TEST_CASE("FrameAnalysisStore: a requested overlay shows the band before any job (press A)", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.setAutoAnalyse(false);
  store.setCurrentDecodeIndex(9);
  CHECK_FALSE(store.pending());
  store.setOverlaysRequested(true);
  CHECK(store.pending());
  CHECK(store.text().contains(QStringLiteral("press A")));
  CHECK(store.jobsStarted() == 0);
  store.request(frame(9), true);
  REQUIRE(spin_until([&] { return store.contains(frame(9)); }, 3s));
  CHECK_FALSE(store.pending());
}

TEST_CASE("FrameAnalysisStore: the plane mask follows the Block Samples panel (WI-2.483b)", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  PlaneMaskAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  constexpr std::uint32_t kAll = 0x7F;

  // AT1: panel closed (mask 0, the default): the request carries 0 and the record has no planes.
  CHECK(store.planeStageMask() == 0);
  store.request(frame(1), true);
  REQUIRE(spin_until([&] { return store.contains(frame(1)); }, 3s));
  CHECK(analyzer.requests().back() == std::pair<int, std::uint32_t>{1, 0});
  CHECK_FALSE(has_planes(store, 1));
  store.request(frame(1), true);  // nothing is missing: no second job
  CHECK(store.jobsStarted() == 1);

  // AT2: panel open, Analyse on the selected frame: the request carries all seven bits and replaces the record.
  store.setPlaneStageMask(kAll);
  store.request(frame(1), true);
  REQUIRE(spin_until([&] { return has_planes(store, 1); }, 3s));
  CHECK(analyzer.requests().back() == std::pair<int, std::uint32_t>{1, kAll});
  CHECK(store.size() == 1);
  store.request(frame(1), true);  // already analysed with every bit
  CHECK(store.jobsStarted() == 2);

  // AT3: panel closed again: the next frame is analysed with 0; the earlier record is not re-analysed.
  store.setPlaneStageMask(0);
  store.request(frame(2), true);
  REQUIRE(spin_until([&] { return store.contains(frame(2)); }, 3s));
  CHECK(analyzer.requests().back() == std::pair<int, std::uint32_t>{2, 0});
  CHECK_FALSE(has_planes(store, 2));
  CHECK(has_planes(store, 1));
  CHECK(store.jobsStarted() == 3);
}

TEST_CASE("FrameAnalysisStore: reanalyse replaces a stale record", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  PlaneMaskAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.reanalyse(frame(4));  // unknown frame: nothing
  CHECK(store.jobsStarted() == 0);
  store.request(frame(4), true);
  REQUIRE(spin_until([&] { return store.contains(frame(4)); }, 3s));
  REQUIRE(spin_until([&] { return idle(jobs); }, 1s));
  store.reanalyse(frame(4));
  REQUIRE(spin_until([&] { return analyzer.requests().size() == 2; }, 3s));
  REQUIRE(spin_until([&] { return idle(jobs); }, 1s));
  CHECK(store.size() == 1);
  CHECK(store.contains(frame(4)));
  store.request(frame(4), true);  // no longer stale
  CHECK(store.jobsStarted() == 2);
}

// Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): a failed job leaves the "press A" state for an error badge with the code;
// automatic requests leave the frame alone, `A` retries it.
TEST_CASE("FrameAnalysisStore: a failed frame shows its code, not press A, until A retries it",
          "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.setCurrentDecodeIndex(5);
  store.setOverlaysRequested(true);
  analyzer.fail = OVT_E_UNSUPPORTED;
  analyzer.error = {"ANA-0005", "no random access point before frame 5"};
  QString code;
  QString message;
  int status = OVT_OK;
  QObject::connect(&store, &FrameAnalysisStore::failed, &store,
                   [&](FrameId, int s, const QString& c, const QString& m) {
                     status = s;
                     code = c;
                     message = m;
                   });
  store.request(frame(5), true);
  REQUIRE(spin_until([&] { return status != OVT_OK; }, 3s));
  CHECK(status == OVT_E_UNSUPPORTED);
  CHECK(code == QStringLiteral("ANA-0005"));
  CHECK(message == QStringLiteral("no random access point before frame 5"));
  CHECK(store.hasFailed(frame(5)));
  CHECK_FALSE(store.pending());  // no "press A" band for a job that already failed
  CHECK(store.failedText() == QStringLiteral("Analysis of frame 5 failed (ANA-0005)"));
  // The Jobs panel keeps the job as failed, with its status (§11.3.18).
  REQUIRE(jobs.rowCount() == 1);
  CHECK(jobs.data(jobs.index(0), JobsModel::StateRole).toString() == QStringLiteral("failed"));
  CHECK(jobs.data(jobs.index(0), JobsModel::ErrorRole).toString() == QStringLiteral("OVT_E_UNSUPPORTED"));

  store.requestIfAuto(frame(5));  // the overlay feed's automatic request does not retry
  CHECK(store.jobsStarted() == 1);
  store.setCurrentDecodeIndex(6);
  CHECK(store.failedText().isEmpty());  // the badge belongs to frame 5
  store.setCurrentDecodeIndex(5);
  CHECK_FALSE(store.failedText().isEmpty());

  analyzer.fail = OVT_OK;
  store.request(frame(5), true);  // `A`
  CHECK(store.failedText().isEmpty());
  REQUIRE(spin_until([&] { return store.contains(frame(5)); }, 3s));
  CHECK_FALSE(store.hasFailed(frame(5)));
  CHECK(store.jobsStarted() == 2);
}

namespace {

QStringList& warnings() {  // ovt.analysis warnings caught by the test below
  static QStringList caught;
  return caught;
}

void catch_warning(QtMsgType type, const QMessageLogContext& context, const QString& text) {
  if (type == QtWarningMsg && context.category != nullptr && QByteArray(context.category) == "ovt.analysis") {
    warnings() << text;
  }
}

}  // namespace

TEST_CASE("FrameAnalysisStore: a failure without core detail names the status", "[fast][gui][analysis]") {
  ovt::app::testing::qt_app();
  warnings().clear();
  const QtMessageHandler previous = qInstallMessageHandler(catch_warning);
  JobsModel jobs(2, nullptr);
  FakeAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.setCurrentDecodeIndex(2);
  analyzer.fail = OVT_E_CORRUPT;
  store.request(frame(2), true);
  REQUIRE(spin_until([&] { return store.hasFailed(frame(2)); }, 3s));
  CHECK(store.failedText() == QStringLiteral("Analysis of frame 2 failed (OVT_E_CORRUPT)"));
  qInstallMessageHandler(previous);
  REQUIRE(warnings().size() == 1);  // one warning line per failure
  CHECK(warnings().front() == QStringLiteral("analysis of frame 2 failed: OVT_E_CORRUPT (no detail)"));
  store.clear();
  CHECK_FALSE(store.hasFailed(frame(2)));
}

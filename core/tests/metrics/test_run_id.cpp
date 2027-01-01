// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.312 (accepted spec-question #2144): the run_id of chapter 06 §6.7.1, keyed by the engine strings.

#include <cstdint>
#include <numeric>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "metrics/host/run_id.h"

using ovt::metrics::JobSpec;
using ovt::metrics::MetricRequest;
using ovt::metrics::run_id;
using ovt::metrics::run_id_document;

namespace {

std::vector<uint8_t> hash_from(uint8_t first) {
  std::vector<uint8_t> h(32);
  std::iota(h.begin(), h.end(), first);
  return h;
}

JobSpec make_spec() {
  JobSpec s;
  s.ref_path = "/data/ref.y4m";
  s.dist_path = "/data/dist.y4m";
  s.dist_track = 1;
  s.metrics = {MetricRequest{"psnr", "{}"}, MetricRequest{"vmaf", R"({"model":"vmaf_v0.6.1"})"}};
  s.normalization_json = R"({"subsample":1})";
  s.subsample = 2;
  s.frame_begin = 0;
  s.frame_end = 100;
  return s;
}

const std::vector<std::string> kEngines = {"libvmaf 3.0.0", "ovt-kernels 1.0", "zimg 3.0.5"};

std::string id_of(const JobSpec& s, std::vector<std::string> engines = kEngines) {
  return run_id(s, hash_from(0), {hash_from(32)}, std::move(engines));
}

}  // namespace

TEST_CASE("WI-4.312 AT1: the id ignores paths and threads and repeats", "[metrics][run_id][fast]") {
  const JobSpec a = make_spec();
  JobSpec b = make_spec();
  b.ref_path = "/elsewhere/copy/ref.y4m";
  b.dist_path = "/elsewhere/copy/dist.y4m";
  b.threads = 8;
  b.map_dir = "/tmp/maps";
  b.group_by = 3;
  CHECK(id_of(a) == id_of(a));
  CHECK(id_of(a) == id_of(b));
  CHECK(id_of(a).size() == 16);
}

TEST_CASE("WI-4.312 AT2: an engine string, a raw format or an input hash changes the id", "[metrics][run_id][fast]") {
  const JobSpec a = make_spec();
  CHECK(id_of(a) != id_of(a, {"libvmaf 3.0.1", "ovt-kernels 1.0", "zimg 3.0.5"}));
  JobSpec raw = make_spec();
  raw.ref_raw_format = "352x288:yuv420p";
  CHECK(id_of(a) != id_of(raw));
  JobSpec opt = make_spec();
  opt.metrics[1].options_json = R"({"model":"vmaf_4k_v0.6.1"})";
  CHECK(id_of(a) != id_of(opt));
  CHECK(run_id(a, hash_from(0), {hash_from(33)}, kEngines) != id_of(a));
  CHECK(run_id(a, {}, {hash_from(32)}, kEngines) != id_of(a));  // NoReference job: "ref":null
}

TEST_CASE("WI-4.312 AT3: the engines are sorted and de-duplicated", "[metrics][run_id][fast]") {
  const JobSpec a = make_spec();
  CHECK(id_of(a) == id_of(a, {"zimg 3.0.5", "ovt-kernels 1.0", "libvmaf 3.0.0", "ovt-kernels 1.0"}));
}

TEST_CASE("WI-4.312 AT4: a fixed document gives a committed id", "[metrics][run_id][fast]") {
  const JobSpec a = make_spec();
  const std::string doc = run_id_document(a, hash_from(0), {hash_from(32)}, kEngines);
  CHECK(doc == R"({"dist":["202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f"],)"
               R"("engines":["libvmaf 3.0.0","ovt-kernels 1.0","zimg 3.0.5"],)"
               R"("ref":"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",)"
               R"("spec":{"dist_raw_format":null,"dist_track":1,"frame_begin":0,"frame_end":100,)"
               R"("metrics":[{"id":"psnr","options":{}},{"id":"vmaf","options":{"model":"vmaf_v0.6.1"}}],)"
               R"("normalization_json":{"subsample":1},"ref_raw_format":null,"ref_track":0,"subsample":2}})");
  CHECK(id_of(a) == "9cc05bc1ac9fe08b");
}

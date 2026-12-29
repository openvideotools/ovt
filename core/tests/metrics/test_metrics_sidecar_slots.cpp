// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.304c, #1586 (comment 8066640944): at most 64 sidecars take a function table per process. Its own executable,
// because the slots are process-wide and this test takes all of them.

#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/sidecar/sidecar_metric.h"

namespace fs = std::filesystem;
using ovt::metrics::PluginRegistry;

namespace {

std::string two(int i) {
  return (i < 10 ? "0" : "") + std::to_string(i);
}

}  // namespace

TEST_CASE("sidecar slots: 64 manifests in path and file-name order take a slot, the rest are rejected (#1586)",
          "[metrics][sidecar][fast]") {
  const fs::path root = fs::temp_directory_path() / ("ovt-sidecar-slots-" + std::to_string(::getpid()));
  fs::remove_all(root);
  fs::create_directories(root / "a");
  fs::create_directories(root / "b");
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);  // NOLINT(concurrency-mt-unsafe): test set-up
  // 66 valid manifests, written in reverse order: f00..f59 in directory a, f60..f65 in b. A file's id runs the
  // other way (f00 is id65), so only the file names can produce the order checked below.
  auto write = [&root](int i, const std::string& name, const std::string& text) {
    std::ofstream(root / (i < 60 ? "a" : "b") / (name + ".ovt-sidecar.json")) << text;
  };
  for (int i = 65; i >= 0; --i) {
    write(i, "f" + two(i), R"({"schema":1,"id":"id)" + two(65 - i) + R"(","exec":["/bin/false"]})");
  }
  write(10, "f10x", R"({"schema":1,"id":"id55","exec":["/bin/false"]})");  // the duplicate of f10's id
  write(5, "f05x", "{");                                                   // invalid
  write(62, "f62x", R"({"schema":1,"id":"psnr","exec":["/bin/false"]})");  // clashes with a built-in

  PluginRegistry reg(PluginRegistry::Options{std::string(), std::string(), std::vector<std::string>{}});
  ovt::metrics::register_builtin_kernels(reg);
  reg.set_sidecar_dirs((root / "a").string() + ":" + (root / "b").string(), std::string());
  for (int pass = 0; pass < 2; ++pass) {
    CAPTURE(pass);
    if (pass == 1) {
      REQUIRE(reg.rescan() == OVT_OK);
    }
    std::vector<std::string> bound;
    std::set<std::string> ids;
    for (const auto* p : reg.plugins()) {  // plugins() never starts a sidecar (#1585)
      if (ovt::metrics::sidecar::slot_manifest(p->api) != nullptr) {
        bound.push_back(fs::path(p->path).filename().string());
        ids.insert(p->id);
      }
    }
    std::sort(bound.begin(), bound.end());
    REQUIRE(bound.size() == ovt::metrics::sidecar::kMaxSidecars);
    CHECK(bound.front() == "f00.ovt-sidecar.json");
    CHECK(bound.back() == "f63.ovt-sidecar.json");  // f05x, f10x and f62x took no slot
    CHECK(ids.contains("id65"));                    // f00
    CHECK(ids.contains("id02"));                    // f63
    CHECK(!ids.contains("id01"));                   // f64: no slot left
    CHECK(!ids.contains("id00"));                   // f65
  }
  // Every pass rejects the same four files, with the reasons of #1586.
  auto rejected_with = [&reg](const std::string& file, const std::string& code, const std::string& text) {
    size_t n = 0;
    for (const auto& r : reg.rejections()) {
      if (fs::path(r.path).filename() == file + ".ovt-sidecar.json" && r.code == code &&
          r.message.find(text) != std::string::npos) {
        ++n;
      }
    }
    return n;
  };
  CHECK(rejected_with("f64", "VQ-PLUG-0001", "more than 64 sidecars are installed") == 2);
  CHECK(rejected_with("f65", "VQ-PLUG-0001", "more than 64 sidecars are installed") == 2);
  CHECK(rejected_with("f05x", "VQ-PLUG-0001", "rejected") == 2);
  CHECK(rejected_with("f10x", "", "duplicate id id55") == 2);
  CHECK(rejected_with("f62x", "", "already registered") == 2);
  fs::remove_all(root);
}

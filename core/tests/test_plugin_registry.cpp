// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.520: ovt/plugins.h (chapter 12 §12.3.11) through the exported C API alone, over the mock plugins of
// core/tests/analysis/mock_plugin and the fake plugin (abi_version 2) of core/tests/plugins. The plugin host is a
// process singleton that keeps every directory and registration it was given, so each test case runs in its own
// process under ctest (a whole-binary run sees earlier cases' plugins and fails the default-order checks).

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"
#include "ovt_model_generated.h"

namespace {

#if defined(__APPLE__)
const std::string kExt = ".dylib";
#else
const std::string kExt = ".so";
#endif

std::string mock_dir(const char* sub) {
  return std::string(OVT_MOCK_PLUGIN_ROOT) + "/" + sub;
}
std::string mock_file(const char* sub, const char* id) {
  return mock_dir(sub) + "/libovt_plugin_" + id + kExt;
}

struct Buffer {
  ovt_Buffer b{};
  Buffer() = default;
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  Buffer(Buffer&&) = delete;
  Buffer& operator=(Buffer&&) = delete;
  ~Buffer() { ovt_buffer_free(&b); }
};

std::string str(const flatbuffers::String* s) {
  return s == nullptr ? std::string() : s->str();
}
std::vector<std::string> strings(const flatbuffers::Vector<flatbuffers::Offset<flatbuffers::String>>* v) {
  std::vector<std::string> out;
  for (const auto* s : *v) {
    out.push_back(str(s));
  }
  return out;
}
bool is_hex64(std::string_view s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(),
                                       [](unsigned char c) { return std::isdigit(c) != 0 || (c >= 'a' && c <= 'f'); });
}

// ovt_plugins_list() as a verified "OVTP" root, kept alive by `buf`.
const ovt::fb::PluginList* list(Buffer& buf) {
  REQUIRE(ovt_plugins_list(&buf.b) == OVT_OK);
  flatbuffers::Verifier v(buf.b.data, buf.b.size);
  REQUIRE(v.VerifyBuffer<ovt::fb::PluginList>("OVTP"));
  return flatbuffers::GetRoot<ovt::fb::PluginList>(buf.b.data);
}
const ovt::fb::PluginInfo* find(const ovt::fb::PluginList* l, std::string_view id) {
  for (const auto* p : *l->plugins()) {
    if (str(p->id()) == id) {
      return p;
    }
  }
  return nullptr;
}
const ovt::fb::Diagnostic* last_diagnostic() {
  const ovt_Buffer b = ovt_last_error();
  REQUIRE(b.data != nullptr);
  flatbuffers::Verifier v(b.data, b.size);
  REQUIRE(v.VerifyBuffer<ovt::fb::Diagnostic>(nullptr));
  return flatbuffers::GetRoot<ovt::fb::Diagnostic>(b.data);
}

// A static analysis decoder table (every entry non-null; none is ever called here) and a static metric table.
const ovt_AnalysisCaps kStaticCaps = {
    sizeof(ovt_AnalysisCaps), 2 /* H265 */, 0U, OVT_GRID_QP, 0, 0, 0, "statictest", "0.1", "MIT", nullptr};
const ovt_AnalysisCaps* s_caps() noexcept {
  return &kStaticCaps;
}
ovt_status s_create(const uint8_t* /*unused*/, size_t /*unused*/, int /*unused*/,
                    ovt_AnalysisDecoder** /*unused*/) noexcept {
  return OVT_E_UNSUPPORTED;
}
void s_destroy(ovt_AnalysisDecoder* /*unused*/) noexcept {}
ovt_status s_push(ovt_AnalysisDecoder* /*unused*/, const uint8_t* /*unused*/, size_t /*unused*/, int32_t /*unused*/,
                  int64_t /*unused*/) noexcept {
  return OVT_E_UNSUPPORTED;
}
ovt_status s_pull(ovt_AnalysisDecoder* /*unused*/, uint32_t /*unused*/, ovt_Buffer* /*unused*/) noexcept {
  return OVT_E_UNSUPPORTED;
}
ovt_status s_plane(ovt_AnalysisDecoder* /*unused*/, const char* /*unused*/, const uint8_t** /*unused*/,
                   size_t* /*unused*/) noexcept {
  return OVT_E_UNSUPPORTED;
}
void s_release(ovt_AnalysisDecoder* /*unused*/, ovt_Buffer /*unused*/) noexcept {}
ovt_status s_flush(ovt_AnalysisDecoder* /*unused*/) noexcept {
  return OVT_OK;
}
ovt_AnalysisDecoderApi static_api(uint32_t abi_version) {
  return ovt_AnalysisDecoderApi{sizeof(ovt_AnalysisDecoderApi),
                                abi_version,
                                s_caps,
                                s_create,
                                s_destroy,
                                s_push,
                                s_pull,
                                s_plane,
                                s_release,
                                s_flush};
}

// Built once at start-up so that the noexcept ABI callback below cannot throw (bugprone-exception-escape).
std::vector<uint8_t> build_metric_descriptor() {
  flatbuffers::FlatBufferBuilder fbb;
  const auto id = fbb.CreateString("cmetric");
  const auto name = fbb.CreateString("C API test metric");
  const auto version = fbb.CreateString("0.2");
  const auto license = fbb.CreateString("MIT");
  ovt::fb::MetricDescriptorBuilder d(fbb);
  d.add_id(id);
  d.add_display_name(name);
  d.add_version(version);
  d.add_license(license);
  d.add_kind(ovt::fb::MetricKind::NoReference);
  d.add_domain(ovt::fb::WorkingDomain::PU21);
  fbb.Finish(d.Finish());
  return std::vector<uint8_t>(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
}
const std::vector<uint8_t> kMetricDescriptor = build_metric_descriptor();

ovt_Buffer m_descriptor() noexcept {
  return ovt_Buffer{kMetricDescriptor.data(), kMetricDescriptor.size()};
}
ovt_status m_create(const char* /*unused*/, ovt_Metric** /*unused*/) noexcept {
  return OVT_E_UNSUPPORTED;
}
void m_destroy(ovt_Metric* /*unused*/) noexcept {}
ovt_status m_score(ovt_Metric* /*unused*/, const ovt_MetricPlanes* /*unused*/, const ovt_MetricPlanes* /*unused*/,
                   ovt_FrameId /*unused*/, ovt_Buffer* /*unused*/) noexcept {
  return OVT_E_UNSUPPORTED;
}
ovt_status m_finish(ovt_Metric* /*unused*/, ovt_Buffer* /*unused*/) noexcept {
  return OVT_OK;
}
const ovt_MetricApi kMetricApi = {
    sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, m_descriptor, m_create, m_destroy, m_score, m_finish};

}  // namespace

TEST_CASE("a directory added through the API is scanned and the mock plugin is listed with its caps",
          "[api][plugins][fast]") {
  const std::string dir = mock_dir("mock");
  REQUIRE(ovt_plugins_add_search_path(dir.c_str()) == OVT_OK);
  REQUIRE(ovt_plugins_add_search_path(dir.c_str()) == OVT_OK);  // a second time keeps the first position
  CHECK(ovt_plugins_add_search_path(nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_plugins_add_search_path("") == OVT_E_INVALID_ARG);
  REQUIRE(ovt_plugins_scan() == OVT_OK);
  Buffer buf;
  const ovt::fb::PluginList* l = list(buf);
  const std::vector<std::string> paths = strings(l->search_paths());
  CHECK(std::find(paths.begin(), paths.end(), dir) != paths.end());
  const ovt::fb::PluginInfo* mock = find(l, "mock");
  REQUIRE(mock != nullptr);
  CHECK(str(mock->kind()) == "analysis");
  CHECK(mock->codec() == ovt::fb::Codec::H264);
  CHECK(str(mock->version()) == "1.0.0");
  CHECK(str(mock->license()) == "LGPL-2.1-or-later");
  CHECK(mock->abi_version() == OVT_ANALYSIS_ABI_VERSION);
  CHECK(str(mock->path()) == mock_file("mock", "mock"));
  CHECK(is_hex64(str(mock->sha256())));
  CHECK(mock->plane_stages() == nullptr);  // the object API omits empty vectors
  CHECK(strings(mock->grid_fields()) == std::vector<std::string>{"qp", "bits_x8"});
  CHECK(mock->bit_exact());
  CHECK_FALSE(mock->has_symbol_accounting());
  CHECK(str(mock->notes()) == "synthetic test plugin (core/tests/analysis/mock_plugin)");
  // The in-tree metrics are registered statically and listed after the analysis decoders.
  const ovt::fb::PluginInfo* psnr = find(l, "psnr");
  REQUIRE(psnr != nullptr);
  CHECK(str(psnr->kind()) == "metric");
  CHECK(psnr->codec() == ovt::fb::Codec::Unknown);
  CHECK(str(psnr->path()) == "(built-in)");
  CHECK(psnr->sha256() == nullptr);
  CHECK(ovt_plugins_list(nullptr) == OVT_E_INVALID_ARG);
}

// WI-2.520 acceptance test 1 (part a).
TEST_CASE("the fake plugin on an added directory is rejected with ANA-PLG-0001 and the directory is listed first",
          "[api][plugins][fast]") {
  const std::string fake_dir = OVT_FAKE_PLUGIN_DIR;
  const std::string fake = fake_dir + "/libovt_plugin_fake" + kExt;
  REQUIRE(ovt_plugins_add_search_path(fake_dir.c_str()) == OVT_OK);
  REQUIRE(ovt_plugins_scan() == OVT_OK);  // the scan rejects the fake plugin too, and still succeeds
  {
    Buffer buf;
    const std::vector<std::string> paths = strings(list(buf)->search_paths());
    REQUIRE_FALSE(paths.empty());
    CHECK(paths.front() == fake_dir);  // API-added directories precede OVT_PLUGIN_PATH and the platform defaults
  }
  Buffer out;
  REQUIRE(ovt_plugins_load_file(fake.c_str(), &out.b) == OVT_E_PLUGIN);
  CHECK(out.b.data == nullptr);
  const ovt::fb::Diagnostic* d = last_diagnostic();
  CHECK(str(d->code()) == "ANA-PLG-0001");
  CHECK(str(d->message()).find("libovt_plugin_fake") != std::string::npos);
  CHECK(str(d->message()).find("rejected: abi_version 2, host expects 1") != std::string::npos);
  Buffer buf;
  CHECK(find(list(buf), "fake") == nullptr);  // not registered
  // Names that are not plugin files, NULLs, and a missing file of a valid name (a dlopen() failure, no code).
  CHECK(ovt_plugins_load_file("/nonexistent/libnotaplugin.so", &out.b) == OVT_E_INVALID_ARG);
  CHECK(ovt_plugins_load_file("/nonexistent/libovt_plugin_Bad.so", &out.b) == OVT_E_INVALID_ARG);
  CHECK(ovt_plugins_load_file(nullptr, &out.b) == OVT_E_INVALID_ARG);
  CHECK(ovt_plugins_load_file(fake.c_str(), nullptr) == OVT_E_INVALID_ARG);
  REQUIRE(ovt_plugins_load_file(("/nonexistent/libovt_plugin_missing" + kExt).c_str(), &out.b) == OVT_E_PLUGIN);
  CHECK(str(last_diagnostic()->code()).empty());
  CHECK(str(last_diagnostic()->message()).find("dlopen failed") != std::string::npos);
}

TEST_CASE("load_file registers a plugin off the search path and returns its PluginInfo", "[api][plugins][fast]") {
  const std::string path = mock_file("av1", "mockav1");
  Buffer info;
  REQUIRE(ovt_plugins_load_file(path.c_str(), &info.b) == OVT_OK);
  flatbuffers::Verifier v(info.b.data, info.b.size);
  REQUIRE(v.VerifyBuffer<ovt::fb::PluginInfo>(nullptr));
  const auto* p = flatbuffers::GetRoot<ovt::fb::PluginInfo>(info.b.data);
  CHECK(str(p->id()) == "mockav1");
  CHECK(p->codec() == ovt::fb::Codec::AV1);
  CHECK(str(p->path()) == path);
  CHECK(is_hex64(str(p->sha256())));
  Buffer again;  // the same file again: no second dlopen, the same digest
  REQUIRE(ovt_plugins_load_file(path.c_str(), &again.b) == OVT_OK);
  CHECK(str(flatbuffers::GetRoot<ovt::fb::PluginInfo>(again.b.data)->sha256()) == str(p->sha256()));
  CHECK(ovt_plugins_default(3 /* AV1 */) == std::string("mockav1"));
  // Another file with the same id loses to the first one: ANA-PLG-0002.
  Buffer a;
  REQUIRE(ovt_plugins_load_file(mock_file("mock", "mock").c_str(), &a.b) == OVT_OK);
  Buffer b;
  REQUIRE(ovt_plugins_load_file(mock_file("mock_dup", "mock").c_str(), &b.b) == OVT_E_PLUGIN);
  CHECK(str(last_diagnostic()->code()) == "ANA-PLG-0002");
  CHECK(str(last_diagnostic()->message()).find("already registered from " + mock_file("mock", "mock")) !=
        std::string::npos);
}

TEST_CASE("static registration lists an analysis decoder and a metric as (built-in)", "[api][plugins][fast]") {
  static const ovt_AnalysisDecoderApi api = static_api(OVT_ANALYSIS_ABI_VERSION);
  static const ovt_AnalysisDecoderApi bad = static_api(2);
  CHECK(ovt_plugins_register_analysis_decoder(nullptr, nullptr) == OVT_E_INVALID_ARG);
  REQUIRE(ovt_plugins_register_analysis_decoder(&api, nullptr) == OVT_OK);
  CHECK(ovt_plugins_register_analysis_decoder(&api, "twice") == OVT_E_PLUGIN);     // ANA-PLG-0002
  CHECK(ovt_plugins_register_analysis_decoder(&bad, "bad") == OVT_E_INVALID_ARG);  // fails validation
  CHECK(ovt_plugins_register_metric(nullptr, nullptr) == OVT_E_INVALID_ARG);
  REQUIRE(ovt_plugins_register_metric(&kMetricApi, "core/tests/test_plugin_registry.cpp") == OVT_OK);
  CHECK(ovt_plugins_register_metric(&kMetricApi, nullptr) == OVT_E_PLUGIN);
  Buffer buf;
  const ovt::fb::PluginList* l = list(buf);
  const ovt::fb::PluginInfo* p = find(l, "statictest");
  REQUIRE(p != nullptr);
  CHECK(str(p->kind()) == "analysis");
  CHECK(p->codec() == ovt::fb::Codec::H265);
  CHECK(str(p->path()) == "(built-in)");
  CHECK(p->sha256() == nullptr);
  CHECK(str(p->license()) == "MIT");
  CHECK(strings(p->grid_fields()) == std::vector<std::string>{"qp"});
  CHECK(ovt_plugins_default(2 /* H265 */) == std::string("statictest"));  // the only H265 plugin here
  const ovt::fb::PluginInfo* m = find(l, "cmetric");
  REQUIRE(m != nullptr);
  CHECK(str(m->kind()) == "metric");
  CHECK(m->codec() == ovt::fb::Codec::Unknown);
  CHECK(str(m->version()) == "0.2");
  CHECK(str(m->license()) == "MIT");
  CHECK(m->abi_version() == OVT_METRIC_ABI_VERSION);
  CHECK(str(m->path()) == "core/tests/test_plugin_registry.cpp");
  CHECK(str(m->notes()) == "C API test metric");
}

TEST_CASE("set_default and default follow the §12.3.11 order", "[api][plugins][fast]") {
  REQUIRE(ovt_plugins_add_search_path(mock_dir("mock").c_str()) == OVT_OK);
  REQUIRE(ovt_plugins_add_search_path(mock_dir("hevc").c_str()) == OVT_OK);
  REQUIRE(ovt_analysis_rescan_plugins() == OVT_OK);
  REQUIRE(ovt_plugins_default(1 /* H264 */) != nullptr);
  CHECK(ovt_plugins_default(1) == std::string("mock"));
  REQUIRE(ovt_plugins_default(2 /* H265 */) != nullptr);
  CHECK(ovt_plugins_default(2) == std::string("mockhevc"));
  CHECK(ovt_plugins_default(0) == nullptr);
  CHECK(ovt_plugins_default(200) == nullptr);
  // An override naming another codec's plugin is skipped; an invalid id is refused; NULL and "" clear.
  CHECK(ovt_plugins_set_default(1, "mockhevc") == OVT_OK);
  CHECK(ovt_plugins_default(1) == std::string("mock"));
  CHECK(ovt_plugins_set_default(1, "Not-An-Id") == OVT_E_INVALID_ARG);
  CHECK(ovt_plugins_set_default(1, nullptr) == OVT_OK);
  CHECK(ovt_plugins_set_default(1, "") == OVT_OK);
  CHECK(ovt_plugins_default(1) == std::string("mock"));
}

TEST_CASE("scan is idempotent and rescan picks up a directory added later", "[api][plugins][fast]") {
  REQUIRE(ovt_plugins_scan() == OVT_OK);
  REQUIRE(ovt_plugins_add_search_path(mock_dir("hevc_planes").c_str()) == OVT_OK);
  REQUIRE(ovt_plugins_scan() == OVT_OK);  // idempotent: the new directory is not read yet
  Buffer before;
  CHECK(find(list(before), "mockhevcp") == nullptr);
  REQUIRE(ovt_analysis_rescan_plugins() == OVT_OK);
  Buffer after;
  const ovt::fb::PluginInfo* p = find(list(after), "mockhevcp");
  REQUIRE(p != nullptr);
  CHECK(strings(p->plane_stages()) == std::vector<std::string>{"Reconstruction", "Prediction"});
}

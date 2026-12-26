// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Sidecar metrics in the metric job (chapter 9 §9.7; WI-4.304c): the ovt_MetricApi adapter over SidecarHost, the
// slot tables (#1586) and the descriptor cache (#1585). See sidecar_metric.h.

#include "metrics/sidecar/sidecar_metric.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

#include <flatbuffers/flatbuffers.h>
#include <nlohmann/json.hpp>

#include "metrics/kernels/diag_sink.h"
#include "metrics/kernels/map_sink.h"
#include "metrics/normalize/domain.h"
#include "ovt/cxx/log.hpp"
#include "ovt_metrics_generated.h"

namespace ovt::metrics::sidecar {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::string_view kModule = "metrics";
constexpr uint16_t kMapBlock = 16;               // §9.7.3: sidecar maps are always B = 16
constexpr size_t kMaxCacheEntryBytes = 1 << 16;  // a descriptor is small; a larger file is not ours

thread_local JobContext* t_context = nullptr;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
thread_local std::string t_failure;            // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

// ---- Descriptor JSON -> FlatBuffer --------------------------------------------------------------------------

template <class E>
std::optional<E> enum_from_name(const json& v, const char* const* names, E max) {
  if (!v.is_string()) {
    return std::nullopt;
  }
  for (int i = 0; i <= static_cast<int>(max); ++i) {
    if (v.get_ref<const std::string&>() == names[i]) {  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      return static_cast<E>(i);
    }
  }
  return std::nullopt;
}

// ---- Slots (#1586) ------------------------------------------------------------------------------------------

struct Slot {
  std::mutex mu;
  std::optional<Manifest> manifest;
  std::deque<std::vector<uint8_t>> descriptors;  // every version descriptor() returned stays valid
};

std::array<Slot, kMaxSidecars>& slots() {
  static auto* const s = new std::array<Slot, kMaxSidecars>();  // NOLINT(cppcoreguidelines-owning-memory)
  return *s;                                                    // never destroyed: plugins are never unloaded
}
std::mutex g_bind_mu;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
size_t g_bound = 0;    // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): guarded by g_bind_mu

// The instance behind the opaque ovt_Metric* of the ABI (another name than psnr_metric.cpp's struct ovt_Metric).
struct SidecarInstance {
  size_t slot = 0;
  Manifest manifest;
  std::string options_json;
  std::unique_ptr<SidecarHost> host;
  bool configured = false;
  bool higher_is_better = true;
  size_t diagnostics_reported = 0;
  std::unique_ptr<flatbuffers::FlatBufferBuilder> last;  // the FrameScore of the last score()/finish() (rule 4)
};

// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): ovt_Metric is opaque to the ABI's callers.
ovt_Metric* handle(SidecarInstance* s) noexcept {
  return reinterpret_cast<ovt_Metric*>(s);
}
SidecarInstance* state(ovt_Metric* m) noexcept {
  return reinterpret_cast<SidecarInstance*>(m);
}
const SidecarInstance* state(const ovt_Metric* m) noexcept {
  return reinterpret_cast<const SidecarInstance*>(m);
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

ovt_status failed(std::string message, ovt_status st = OVT_E_PLUGIN) {
  OVT_LOG(ovt::log::Level::Warn, kModule, "{}", message);
  t_failure = std::move(message);
  return st;
}

// The diagnostics the host recorded since the last call (VQ-SIDE-0005 warnings), onto the job's DiagSink.
void forward_diagnostics(SidecarInstance& s) {
  const auto& all = s.host->diagnostics();
  DiagSink* sink = diag_sink();
  for (; s.diagnostics_reported < all.size(); ++s.diagnostics_reported) {
    const Diagnostic& d = all[s.diagnostics_reported];
    if (sink != nullptr) {
      sink->report(KernelDiagnostic{s.manifest.id, d.severity, d.code, d.message});
    }
  }
}

// §9.7.2 step 2 from the first delivered pair and the thread's JobContext.
Configure configure_for(const SidecarInstance& s, const ovt_MetricPlanes& dist) {
  Configure c;
  c.options_json = s.options_json;
  c.width = dist.width[0];
  c.height = dist.height[0];
  c.planes = dist.planes;
  c.bit_depth = dist.bit_depth;
  c.sample_format = dist.sample_format;
  c.domain = dist.domain;
  c.color = dist.color;
  if (dist.planes == 1) {
    c.chroma_format = 0;
  } else if (dist.domain != OVT_METRIC_DOMAIN_CODE_VALUE) {
    c.chroma_format = 3;
  } else {
    const bool half_w = dist.width[1] < dist.width[0];
    const bool half_h = dist.height[1] < dist.height[0];
    c.chroma_format = half_w && half_h ? 1U : (half_w ? 2U : 3U);
  }
  const JobContext* ctx = t_context;
  c.fps = ctx != nullptr ? ctx->fps : 0.0;
  if (dist.domain != OVT_METRIC_DOMAIN_CODE_VALUE) {
    if (ctx != nullptr && ctx->display != nullptr) {
      const DisplayModel& m = *ctx->display;
      const std::string_view p = m.preset;
      const char* eotf = p.starts_with("pq") ? "pq" : (p.starts_with("hlg") ? "hlg" : "bt1886");
      c.display_model = {
          {"preset", m.preset}, {"peak_nits", m.peak_nits}, {"black_nits", m.black_nits}, {"eotf", eotf}};
    } else {
      c.display_model = {{"peak_nits", dist.display_peak_nits}};
    }
  }
  return c;
}

std::string map_blob_id(const std::string& id, int32_t decode_index) {
  std::string num = std::to_string(decode_index);
  if (num.size() < 6) {
    num.insert(0, 6 - num.size(), '0');
  }
  return id + "/all/" + num + "/" + std::to_string(kMapBlock);
}

// The .ovtmap of a map reply on the MapSink; returns the FrameScore's map_blob_id ("" without a sink or map).
std::string emit_map(const SidecarInstance& s, const FrameResult& r, const ovt_MetricPlanes& dist) {
  MapSink* sink = map_sink();
  const uint32_t bw = (dist.width[0] + kMapBlock - 1) / kMapBlock;
  const uint32_t bh = (dist.height[0] + kMapBlock - 1) / kMapBlock;
  if (sink == nullptr || r.map_values.size() < size_t{bw} * bh) {
    return {};
  }
  const std::vector<float> values(r.map_values.begin(),
                                  r.map_values.begin() + static_cast<std::ptrdiff_t>(size_t{bw} * bh));
  float lo = std::numeric_limits<float>::infinity();
  float hi = -lo;
  for (const float v : values) {
    if (std::isfinite(v)) {
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  }
  if (lo > hi) {
    lo = hi = 0.0F;
  }
  std::string blob = map_blob_id(s.manifest.id, r.id.decode_index);
  sink->put(blob, encode_ovtmap(bw, bh, kMapBlock, 3, s.higher_is_better ? 0 : 1, lo, hi, values));
  return blob;
}

// ---- The ABI functions --------------------------------------------------------------------------------------

ovt_status create_in(size_t slot, const char* options_json, ovt_Metric** out) noexcept {
  if (out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  t_failure.clear();
  try {
    auto s = std::make_unique<SidecarInstance>();
    s->slot = slot;
    {
      Slot& sl = slots().at(slot);
      const std::lock_guard lock(sl.mu);
      if (!sl.manifest) {
        return OVT_E_INVALID_ARG;
      }
      s->manifest = *sl.manifest;
    }
    const json options = json::parse(options_json != nullptr ? options_json : "{}", nullptr, false);
    if (!options.is_object()) {
      return failed("sidecar " + s->manifest.id + ": options are not a JSON object", OVT_E_INVALID_ARG);
    }
    s->options_json = options.dump();
    auto started = SidecarHost::start(s->manifest);
    if (!started) {
      return failed(started.message(), started.status());
    }
    s->host = std::move(started).value();
    const json& d = s->host->descriptor();
    if (!d.is_object() || d.value("id", std::string()) != s->manifest.id) {
      return failed("sidecar " + s->manifest.id + ": the handshake descriptor id differs from the manifest's");
    }
    s->higher_is_better = d.value("higher_is_better", true);
    write_cached_descriptor(s->manifest, d);
    *out = handle(s.release());
    return OVT_OK;
  } catch (const std::exception& e) {
    return failed(std::string("sidecar: ") + e.what(), OVT_E_INTERNAL);
  }
}

void destroy_instance(ovt_Metric* m) noexcept {
  const std::unique_ptr<SidecarInstance> s(state(m));  // ~SidecarHost stops the child and unlinks every object
}

ovt_status score_instance(ovt_Metric* m, const ovt_MetricPlanes* ref, const ovt_MetricPlanes* dist, ovt_FrameId id,
                          ovt_Buffer* out) noexcept {
  if (m == nullptr || dist == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  t_failure.clear();
  SidecarInstance& s = *state(m);
  try {
    if (!s.configured) {
      if (auto c = s.host->configure(configure_for(s, *dist)); !c) {
        return failed(c.message(), c.status());
      }
      s.configured = true;
    }
    auto submitted = s.host->submit(ref, *dist, id);
    if (!submitted) {
      forward_diagnostics(s);
      return failed(submitted.message(), submitted.status());
    }
    auto drained = s.host->drain();  // one frame at a time: the reply of this frame is the only one left
    forward_diagnostics(s);
    if (!drained) {
      return failed(drained.message(), drained.status());
    }
    std::vector<FrameResult> results = std::move(submitted).value();
    for (FrameResult& r : drained.value()) {
      results.push_back(std::move(r));
    }
    if (results.size() != 1 || results[0].id.decode_index != id.decode_index) {
      return failed("sidecar " + s.manifest.id + ": expected the reply of frame " + std::to_string(id.decode_index),
                    OVT_E_INTERNAL);
    }
    const FrameResult& r = results[0];
    const std::string blob = emit_map(s, r, *dist);
    auto fbb = std::make_unique<flatbuffers::FlatBufferBuilder>(256);
    const ovt::fb::FrameId fid(id.decode_index, id.display_index);
    const auto values = fbb->CreateVector(r.values);
    const auto blob_off = blob.empty() ? flatbuffers::Offset<flatbuffers::String>() : fbb->CreateString(blob);
    fbb->Finish(ovt::fb::CreateFrameScore(*fbb, &fid, values, blob_off, blob.empty() ? 0 : kMapBlock));
    s.last = std::move(fbb);
    *out = ovt_Buffer{s.last->GetBufferPointer(), s.last->GetSize()};
    return OVT_OK;
  } catch (const std::exception& e) {
    return failed(std::string("sidecar ") + s.manifest.id + ": " + e.what(), OVT_E_INTERNAL);
  }
}

ovt_status finish_instance(ovt_Metric* m, ovt_Buffer* out) noexcept {
  if (m == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  t_failure.clear();
  SidecarInstance& s = *state(m);
  if (!s.configured) {
    return OVT_OK;  // no frame was scored: nothing to finish
  }
  try {
    auto fin = s.host->finish();
    forward_diagnostics(s);
    if (!fin) {
      return failed(fin.message(), fin.status());
    }
    if (!fin.value().frames.empty()) {
      return failed("sidecar " + s.manifest.id + ": a frame was still in flight at finish", OVT_E_INTERNAL);
    }
    if (const auto& sequence = fin.value().sequence; sequence) {
      auto fbb = std::make_unique<flatbuffers::FlatBufferBuilder>(128);
      const auto values = fbb->CreateVector(*sequence);
      fbb->Finish(ovt::fb::CreateFrameScore(*fbb, nullptr, values));
      s.last = std::move(fbb);
      *out = ovt_Buffer{s.last->GetBufferPointer(), s.last->GetSize()};
    }
    s.host->stop(/*graceful=*/true);
    return OVT_OK;
  } catch (const std::exception& e) {
    return failed(std::string("sidecar ") + s.manifest.id + ": " + e.what(), OVT_E_INTERNAL);
  }
}

ovt_Buffer descriptor_of(size_t slot) noexcept {
  try {  // at() and lock() throw only on a bug (slot >= 64) or a broken mutex: report no descriptor
    Slot& sl = slots().at(slot);
    const std::lock_guard lock(sl.mu);
    if (sl.descriptors.empty()) {
      return ovt_Buffer{nullptr, 0};
    }
    return ovt_Buffer{sl.descriptors.back().data(), sl.descriptors.back().size()};
  } catch (...) {
    return ovt_Buffer{nullptr, 0};
  }
}

template <size_t N>
ovt_Buffer descriptor_n() noexcept {
  return descriptor_of(N);
}
template <size_t N>
ovt_status create_n(const char* options_json, ovt_Metric** out) noexcept {
  return create_in(N, options_json, out);
}

template <size_t... N>
constexpr std::array<ovt_MetricApi, sizeof...(N)> make_tables(std::index_sequence<N...> /*unused*/) {
  return {ovt_MetricApi{sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, &descriptor_n<N>, &create_n<N>,
                        &destroy_instance, &score_instance, &finish_instance}...};
}
constexpr std::array<ovt_MetricApi, kMaxSidecars> kTables = make_tables(std::make_index_sequence<kMaxSidecars>{});

std::optional<size_t> slot_of(const ovt_MetricApi* api) noexcept {
  // Equality only: ordering pointers that may not point into kTables is unspecified.
  size_t i = 0;
  for (const ovt_MetricApi& table : kTables) {
    if (&table == api) {
      return i;
    }
    ++i;
  }
  return std::nullopt;
}

// ---- Cache (#1585) ------------------------------------------------------------------------------------------

std::string env_or_empty(const char* name) {
  const char* v = std::getenv(name);  // NOLINT(concurrency-mt-unsafe): read-only
  return v != nullptr ? std::string(v) : std::string();
}

std::string cache_root() {
  if (std::string xdg = env_or_empty("XDG_CACHE_HOME"); !xdg.empty()) {
    return xdg;
  }
  const std::string home = env_or_empty("HOME");
  if (home.empty()) {
    return {};
  }
#if defined(__APPLE__)
  return home + "/Library/Caches";
#else
  return home + "/.cache";
#endif
}

}  // namespace

ScopedJobContext::ScopedJobContext(JobContext* context) noexcept : previous_(t_context) {
  t_context = context;
}
ScopedJobContext::~ScopedJobContext() {
  t_context = previous_;
}

Result<std::vector<uint8_t>> descriptor_from_json(const json& d) {
  using R = Result<std::vector<uint8_t>>;
  auto bad = [](const char* field) { return R::error(OVT_E_CORRUPT, std::string("descriptor ") + field); };
  if (!d.is_object()) {
    return bad("is not an object");
  }
  auto text = [&d](const char* key) -> std::optional<std::string> {
    const auto it = d.find(key);
    if (it == d.end() || it->is_null()) {
      return std::string();
    }
    return it->is_string() ? std::optional<std::string>(it->get<std::string>()) : std::nullopt;
  };
  const auto id = text("id");
  const auto display_name = text("display_name");
  const auto license = text("license");
  const auto version = text("version");
  if (!id || id->empty()) {
    return bad("id is missing");
  }
  if (!display_name || !license || !version) {
    return bad("display_name, license and version must be strings");
  }
  const auto kind =
      enum_from_name(d.value("kind", json("FullReference")), ovt::fb::EnumNamesMetricKind(), ovt::fb::MetricKind::MAX);
  const auto domain = enum_from_name(d.value("domain", json("LinearLight")), ovt::fb::EnumNamesWorkingDomain(),
                                     ovt::fb::WorkingDomain::MAX);
  if (!kind || !domain) {
    return bad("kind or domain is not an enum name");
  }
  const json outputs = d.value("outputs", json::array());
  if (!outputs.is_array() || outputs.empty() ||
      !std::all_of(outputs.begin(), outputs.end(), [](const json& o) { return o.is_string(); })) {
    return bad("outputs must be a non-empty array of strings (#1585)");
  }
  const json tuf = d.value("temporal_unit_frames", json(1U));
  const json lo = d.value("range_min", json(0.0));
  const json hi = d.value("range_max", json(0.0));
  const json per_plane = d.value("per_plane", json(false));
  const json higher = d.value("higher_is_better", json(true));
  if (!tuf.is_number_unsigned() || !lo.is_number() || !hi.is_number() || !per_plane.is_boolean() ||
      !higher.is_boolean()) {
    return bad("has a field of the wrong type");
  }
  if (tuf.get<uint64_t>() == 0 || tuf.get<uint64_t>() > std::numeric_limits<uint32_t>::max()) {
    return bad("temporal_unit_frames must be 1 to 4294967295");
  }
  flatbuffers::FlatBufferBuilder fbb(512);
  const auto id_off = fbb.CreateString(*id);
  const auto name_off = fbb.CreateString(*display_name);
  const auto outputs_off = fbb.CreateVectorOfStrings(outputs.get<std::vector<std::string>>());
  const auto license_off = fbb.CreateString(*license);
  const auto version_off = fbb.CreateString(*version);
  fbb.Finish(ovt::fb::CreateMetricDescriptor(fbb, id_off, name_off, *kind, *domain, per_plane.get<bool>(),
                                             higher.get<bool>(), lo.get<double>(), hi.get<double>(),
                                             tuf.get<uint32_t>(), outputs_off, license_off, version_off));
  const auto built = fbb.GetBufferSpan();
  return R::ok(std::vector<uint8_t>(built.begin(), built.end()));
}

std::vector<uint8_t> placeholder_descriptor(const std::string& id) {
  flatbuffers::FlatBufferBuilder fbb(128);
  const auto id_off = fbb.CreateString(id);
  const auto name_off = fbb.CreateString(id);
  const auto outputs_off = fbb.CreateVectorOfStrings(std::vector<std::string>{});
  ovt::fb::MetricDescriptorBuilder b(fbb);
  b.add_id(id_off);
  b.add_display_name(name_off);
  b.add_outputs(outputs_off);
  fbb.Finish(b.Finish());
  const auto built = fbb.GetBufferSpan();
  return {built.begin(), built.end()};
}

std::string descriptor_cache_path(const std::string& id) {
  const std::string root = cache_root();
  return root.empty() ? std::string() : root + "/ovt/sidecars/" + id + ".json";
}

std::optional<json> read_cached_descriptor(const Manifest& manifest) {
  const std::string path = descriptor_cache_path(manifest.id);
  std::error_code ec;
  if (manifest.sha256.empty() || path.empty() || !fs::is_regular_file(path, ec) ||
      fs::file_size(path, ec) > kMaxCacheEntryBytes || ec) {
    return std::nullopt;
  }
  const std::ifstream in(path, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  const json entry = json::parse(text.str(), nullptr, false);
  if (!entry.is_object() || entry.value("cache_version", json()) != json(kDescriptorCacheVersion) ||
      entry.value("manifest_sha256", json()) != json(manifest.sha256) ||
      entry.value("id", json()) != json(manifest.id) || !entry.contains("descriptor") ||
      !entry["descriptor"].is_object() || entry["descriptor"].value("id", json()) != json(manifest.id)) {
    return std::nullopt;
  }
  // in_place: nlohmann 3.12's converting operator makes the json -> optional<json> conversion ambiguous.
  return std::optional<json>(std::in_place, entry["descriptor"]);
}

void write_cached_descriptor(const Manifest& manifest, const json& descriptor) {
  const std::string path = descriptor_cache_path(manifest.id);
  if (manifest.sha256.empty() || path.empty()) {
    return;
  }
  static std::atomic<uint32_t> counter{0};
  const std::string tmp = path + ".tmp." + std::to_string(::getpid()) + "." + std::to_string(counter++);
  std::error_code ec;
  fs::create_directories(fs::path(path).parent_path(), ec);
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << json{{"cache_version", kDescriptorCacheVersion},
                {"id", manifest.id},
                {"manifest_sha256", manifest.sha256},
                {"descriptor", descriptor}}
               .dump();
    if (!out) {
      ec = std::make_error_code(std::errc::io_error);
    }
  }
  if (!ec) {
    fs::rename(tmp, path, ec);  // atomic: a reader sees the old entry or the new one
  }
  if (ec) {
    fs::remove(tmp, ec);
    OVT_LOG(ovt::log::Level::Debug, kModule, "sidecar {}: cannot write the descriptor cache {}", manifest.id, path);
  }
}

Result<std::vector<uint8_t>> handshake_descriptor(const Manifest& manifest) {
  using R = Result<std::vector<uint8_t>>;
  auto started = SidecarHost::start(manifest);
  if (!started) {
    return R::error(started.status(), started.message());
  }
  const json d = started.value()->descriptor();
  started.value()->stop(/*graceful=*/true);
  if (!d.is_object() || d.value("id", json()) != json(manifest.id)) {
    return R::error(OVT_E_PLUGIN,
                    "sidecar " + manifest.id + ": the handshake descriptor id differs from the manifest's");
  }
  auto fb = descriptor_from_json(d);
  if (!fb) {
    return R::error(OVT_E_PLUGIN, "sidecar " + manifest.id + ": " + fb.message());
  }
  write_cached_descriptor(manifest, d);
  return fb;
}

const ovt_MetricApi* bind_slot(const Manifest& manifest, std::vector<uint8_t> descriptor) {
  const std::lock_guard bind_lock(g_bind_mu);
  if (g_bound >= kMaxSidecars) {
    return nullptr;
  }
  const size_t n = g_bound++;
  Slot& sl = slots().at(n);
  const std::lock_guard lock(sl.mu);
  sl.manifest = manifest;
  sl.descriptors.push_back(std::move(descriptor));
  return &kTables.at(n);
}

void set_slot_descriptor(const ovt_MetricApi* api, std::vector<uint8_t> descriptor) {
  if (const auto n = slot_of(api); n) {
    Slot& sl = slots().at(*n);
    const std::lock_guard lock(sl.mu);
    sl.descriptors.push_back(std::move(descriptor));
  }
}

const Manifest* slot_manifest(const ovt_MetricApi* api) noexcept {
  const auto n = slot_of(api);
  if (!n) {
    return nullptr;
  }
  try {  // as in descriptor_of()
    Slot& sl = slots().at(*n);
    const std::lock_guard lock(sl.mu);
    return sl.manifest ? &*sl.manifest : nullptr;  // set once, never changed: stable after the lock
  } catch (...) {
    return nullptr;
  }
}

std::optional<std::string> instance_engine(const ovt_MetricApi* api, const ovt_Metric* instance) {
  if (!slot_of(api) || instance == nullptr) {
    return std::nullopt;
  }
  const SidecarInstance& s = *state(instance);
  if (!s.configured || !s.host) {
    return std::nullopt;
  }
  return s.host->engine();
}

std::string last_failure() {
  return t_failure;
}

}  // namespace ovt::metrics::sidecar

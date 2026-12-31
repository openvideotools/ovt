// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt metrics` (chapter 12 §12.2.9, WI-3.530 part a). Every --distorted path gets its own ovt_MetricsJob (#1621):
// the flags become one MetricsJobSpec (§12.3.13) per path, the jobs run one after another, and their
// MetricsReport buffers are rendered together:
//   json   the §12.1.4 envelope; `result` = one {distorted, status, report} entry per --distorted, `report` = the
//          ovt_metrics_export_json document of §9.9.2 unchanged (absent unless status is OK)
//   fb     the envelope record, then one size-prefixed "OVTR" record (ovt_metrics_export_fb) per successful path
//   csv    distorted,metric,model,display_index,plane,value: the per-frame values, then the pooled_<method> rows of
//          --pool, then the finish() values with display_index "sequence"
//   text   one table per distorted file (mean, harmonic, min, ... as --pool selects, frames, engine)
// Exit codes: 9 when some paths failed and others succeeded, the first failure's code when all failed, 8 when a
// --fail-below threshold is not met. -f vmaf-json / --vmaf-json wait for ovt_metrics_export_vmaf_json (WI-3.310a,
// part b); --maps, --csv, the {distorted}/{metric}/{model} path templates and the normalisation shorthands (--roi,
// --scale-kernel, ...) are part d.

#include "cmd/metrics.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/probe.h"  // parse_selector (§12.1.5)
#include "input_open.h"
#include "metrics/pool/pooling.h"  // pooling_results: --pool methods the job does not store
#include "output/csv_writer.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/jobs.h"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace ovt::cli::cmd {

namespace {

namespace fb = ovt::fb;
using nlohmann::json;
using Bytes = std::vector<std::uint8_t>;

constexpr const char* kCommand = "ovt metrics";

// The libvmaf models built into the host (chapter 9 §9.5.3): metric id → model version (`--model version=`).
struct VmafModel {
  std::string_view id;
  std::string_view version;
};
// NOLINTBEGIN(cppcoreguidelines-macro-usage): the generated table is an X-macro list
#define OVT_VMAF_MODEL(id, version, ...) VmafModel{id, version},
constexpr std::array kVmafModels = {
#include "metrics/vmaf/vmaf_models.inc"
};
#undef OVT_VMAF_MODEL
// NOLINTEND(cppcoreguidelines-macro-usage)

struct JobFree {
  void operator()(ovt_Job* j) const noexcept {
    set_cancel_hook(nullptr, nullptr);
    ovt_job_free(j);
  }
};
struct MetricsJobRelease {
  void operator()(ovt_MetricsJob* j) const noexcept { ovt_metrics_job_release(j); }
};

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

UsageIssue usage(std::string code, std::string message) {
  return UsageIssue{std::move(code), std::move(message), kCommand};
}

Bytes take(ovt_Buffer& b) {
  Bytes v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return v;
}

std::string_view sv(const flatbuffers::String* s) {
  return s == nullptr ? std::string_view() : s->string_view();
}

// The message of the thread's last error, or "" (ovt_last_error_json: {"code":…,"message":…} or "null").
std::string last_error_message() {
  const char* text = ovt_last_error_json();
  if (text == nullptr) {
    return {};
  }
  const json j = json::parse(text, nullptr, false);
  if (!j.is_object()) {
    return {};
  }
  std::string m;
  if (const auto c = j.find("code"); c != j.end() && c->is_string() && !c->get_ref<const std::string&>().empty()) {
    m = c->get<std::string>() + " ";
  }
  if (const auto msg = j.find("message"); msg != j.end() && msg->is_string()) {
    m += msg->get<std::string>();
  }
  return m;
}

std::vector<std::string> split(std::string_view s, char sep) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= s.size()) {
    const std::size_t end = s.find(sep, start);
    const std::string_view part = s.substr(start, end == std::string_view::npos ? s.size() - start : end - start);
    if (!part.empty()) {
      out.emplace_back(part);
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return out;
}

// ---- the metric registry -------------------------------------------------------------------------------------

struct Descriptor {
  std::string id;
  std::string kind;  // "FullReference", "NoReference", ...
  std::vector<std::string> outputs;
};

std::optional<std::vector<Descriptor>> list_descriptors(std::string& error) {
  ovt_Buffer b{};
  if (const ovt_status st = ovt_metrics_list_descriptors(&b); st != OVT_OK) {
    error = fmt::format("ovt_metrics_list_descriptors: {}", ovt_status_string(st));
    return std::nullopt;
  }
  const Bytes text = take(b);
  const json doc = json::parse(text.begin(), text.end(), nullptr, false);
  if (!doc.is_array()) {
    error = "ovt_metrics_list_descriptors: not a JSON array";
    return std::nullopt;
  }
  std::vector<Descriptor> out;
  for (const json& d : doc) {
    Descriptor desc;
    desc.id = d.value("id", std::string());
    desc.kind = d.value("kind", std::string());
    if (const auto o = d.find("outputs"); o != d.end() && o->is_array()) {
      for (const json& s : *o) {
        desc.outputs.push_back(s.is_string() ? s.get<std::string>() : std::string());
      }
    }
    out.push_back(std::move(desc));
  }
  return out;
}

const Descriptor* find_descriptor(const std::vector<Descriptor>& ds, std::string_view id) {
  const auto it = std::find_if(ds.begin(), ds.end(), [&](const Descriptor& d) { return d.id == id; });
  return it == ds.end() ? nullptr : &*it;
}

std::string_view model_version_of(std::string_view metric_id) {
  for (const VmafModel& m : kVmafModels) {
    if (m.id == metric_id) {
      return m.version;
    }
  }
  return {};
}

// ---- flags → MetricsJobSpec ----------------------------------------------------------------------------------

// The resolved request shared by every job of the run.
struct Plan {
  std::vector<std::string> metric_ids;  // in request order, duplicates removed
  json options = json::object();        // id → options object
  json normalize = json::object();
  json align;  // "auto" | "none" | integer
  std::optional<std::string> frames;
  std::vector<std::string> group_by;
  std::vector<std::string> pool;  // pooled methods printed in text/csv
  std::vector<FailBelow> fail_below;
  bool needs_reference = false;
};

// --model specs → libvmaf model metric ids (one MetricsResult per model, §12.2.9).
std::optional<UsageIssue> resolve_models(const MetricsArgs& a, std::vector<std::string>& ids) {
  for (const std::string& spec : a.models) {
    if (spec.starts_with("path=")) {
      return usage("CLI-0001", fmt::format("--model: '{}': model files are not supported; use version=<name>", spec));
    }
    const std::string_view name =
        std::string_view(spec).starts_with("version=") ? std::string_view(spec).substr(8) : std::string_view(spec);
    const auto* it = std::find_if(kVmafModels.begin(), kVmafModels.end(),
                                  [&](const VmafModel& m) { return m.version == name || m.id == name; });
    if (it == kVmafModels.end()) {
      return usage("CLI-0001", fmt::format("--model: unknown built-in model '{}'", spec));
    }
    ids.emplace_back(it->id);
  }
  return std::nullopt;
}

void add_unique(std::vector<std::string>& ids, const std::string& id) {
  if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
    ids.push_back(id);
  }
}

std::optional<UsageIssue> resolve_metric_ids(const MetricsArgs& a, const std::vector<Descriptor>& ds, Plan& p) {
  std::vector<std::string> requested;
  for (const std::string& m : a.metrics) {
    const std::vector<std::string> ids = split(m, ',');
    requested.insert(requested.end(), ids.begin(), ids.end());
  }
  if (requested.empty()) {
    requested = {"psnr", "ssim"};
  }
  std::vector<std::string> models;
  if (auto bad = resolve_models(a, models)) {
    return bad;
  }
  if (!models.empty() && std::find(requested.begin(), requested.end(), "vmaf") == requested.end()) {
    requested.emplace_back("vmaf");
  }
  for (const std::string& id : requested) {
    if (id == "vmaf" && !models.empty()) {  // --model replaces the default model of `vmaf`
      std::for_each(models.begin(), models.end(), [&](const std::string& m) { add_unique(p.metric_ids, m); });
    } else if (id == "all-fr") {
      for (const Descriptor& d : ds) {
        if (d.kind == "FullReference") {
          add_unique(p.metric_ids, d.id);
        }
      }
    } else {
      add_unique(p.metric_ids, id);
    }
  }
  for (const std::string& id : p.metric_ids) {
    const Descriptor* d = find_descriptor(ds, id);
    if (d == nullptr) {
      return usage("CLI-0001", fmt::format("--metric: unknown metric id '{}' (VQ-JOB-0002; see --list)", id));
    }
    p.needs_reference = p.needs_reference || d->kind != "NoReference";
  }
  return std::nullopt;
}

// `--opt <id>.<key>=<json>` and the option aliases into p.options.
std::optional<UsageIssue> resolve_options(const MetricsArgs& a, Plan& p) {
  const std::vector<std::string>& opts = a.opts;
  for (const std::string& o : opts) {
    const std::size_t dot = o.find('.');
    const std::size_t eq = o.find('=');
    if (dot == std::string::npos || eq == std::string::npos || dot == 0 || eq <= dot + 1) {
      return usage("CLI-0001", fmt::format("--opt: '{}' is not <id>.<key>=<json>", o));
    }
    const std::string id = o.substr(0, dot);
    const std::string key = o.substr(dot + 1, eq - dot - 1);
    json value = json::parse(o.substr(eq + 1), nullptr, false);
    if (value.is_discarded()) {
      return usage(
          "CLI-0001",
          fmt::format("--opt: '{}': the value is not JSON (strings need quotes, e.g. uvq.version=\"1.0\")", o));
    }
    if (std::find(p.metric_ids.begin(), p.metric_ids.end(), id) == p.metric_ids.end()) {
      return usage("CLI-0001", fmt::format("--opt: '{}' names metric '{}', which is not requested with -m", o, id));
    }
    p.options[id][key] = std::move(value);
  }
  return std::nullopt;
}

// A JSON object from `--normalize <json>` or `--normalize @file.json`.
std::optional<UsageIssue> read_normalize(const std::string& arg, json& out) {
  if (arg.empty()) {
    return std::nullopt;
  }
  std::string text = arg;
  if (arg.starts_with('@')) {
    const std::ifstream in(arg.substr(1), std::ios::binary);
    if (!in) {
      return usage("CLI-0001", fmt::format("--normalize: cannot read '{}'", arg.substr(1)));
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    text = ss.str();
  }
  json j = json::parse(text, nullptr, false);
  if (!j.is_object()) {
    return usage("CLI-0001", "--normalize: must be a JSON object (NormalizationConfig, chapter 09 §9.2.4)");
  }
  out = std::move(j);
  return std::nullopt;
}

// The NormalizationConfig shorthands of §12.2.9 written into p.normalize.
std::optional<UsageIssue> resolve_normalize(const MetricsArgs& a, Plan& p) {
  if (auto bad = read_normalize(a.normalize, p.normalize)) {
    return bad;
  }
  const auto object_at = [&](const char* key) -> json& {
    json& v = p.normalize[key];
    if (!v.is_object()) {
      v = json::object();
    }
    return v;
  };
  if (!a.display_model.empty()) {
    object_at("display_model")["preset"] = a.display_model;
  }
  return std::nullopt;
}

std::optional<UsageIssue> resolve_align(const MetricsArgs& a, Plan& p) {
  std::string align = a.align;
  if (a.no_align) {
    align = "none";
  }
  if (a.offset) {
    align = std::to_string(*a.offset);
  }
  if (align == "auto" || align == "none") {
    p.align = align;
    return std::nullopt;
  }
  char* end = nullptr;
  errno = 0;
  const long n = std::strtol(align.c_str(), &end, 10);
  if (errno != 0 || end == align.c_str() || *end != '\0' || n < std::numeric_limits<int>::min() ||
      n > std::numeric_limits<int>::max()) {
    return usage("CLI-0001", fmt::format("--align: invalid value '{}' (auto, none or a frame offset)", align));
  }
  p.align = static_cast<int>(n);
  return std::nullopt;
}

// --frames: the MetricsJobSpec carries one inclusive range of reference display indices.
std::optional<UsageIssue> resolve_frames(const MetricsArgs& a, Plan& p) {
  if (a.frames.empty()) {
    return std::nullopt;
  }
  const auto parts = parse_selector(a.frames);
  if (!parts || parts->size() != 1 || (*parts)[0].kind != SelectorPart::Kind::Range || (*parts)[0].step != 1) {
    return usage(
        "CLI-0001",
        fmt::format("--frames: '{}': ovt metrics takes one range N or A-B of reference display indices", a.frames));
  }
  const SelectorPart& r = (*parts)[0];
  if (r.last == UINT64_MAX) {
    // "A-": open end; max_frames bounds nothing, so the job's own end applies.
    p.frames = fmt::format("{}-{}", r.first, std::numeric_limits<int>::max() - 1);
  } else {
    p.frames = fmt::format("{}-{}", r.first, r.last);
  }
  return std::nullopt;
}

std::optional<UsageIssue> resolve_pool_and_groups(const MetricsArgs& a, Plan& p) {
  static constexpr std::array<std::string_view, 7> kMethods = {"mean", "harmonic_mean", "min",   "max",
                                                               "p5",   "p95",           "median"};
  for (std::string m : split(a.pool, ',')) {
    if (m == "harmonic") {
      m = "harmonic_mean";
    }
    if (m == "all") {
      p.pool.assign(kMethods.begin(), kMethods.end());
      continue;
    }
    if (std::find(kMethods.begin(), kMethods.end(), m) == kMethods.end()) {
      return usage("CLI-0001",
                   fmt::format("--pool: unknown method '{}' (mean,harmonic_mean,min,max,p5,p95,median,all)", m));
    }
    if (std::find(p.pool.begin(), p.pool.end(), m) == p.pool.end()) {
      p.pool.push_back(m);
    }
  }
  for (const std::string& gname : split(a.group_by, ',')) {
    if (gname != "type" && gname != "tid" && gname != "scene") {
      return usage("CLI-0001", fmt::format("--group-by: unknown group '{}' (type, tid, scene)", gname));
    }
    p.group_by.push_back(gname);
  }
  return std::nullopt;
}

std::optional<UsageIssue> resolve_fail_below(const MetricsArgs& a, Plan& p) {
  for (const std::string& s : a.fail_below) {
    std::optional<FailBelow> f = parse_fail_below(s);
    if (!f) {
      return usage("CLI-0001", fmt::format("--fail-below: '{}' is not <metric>=<value>", s));
    }
    if (std::find(p.metric_ids.begin(), p.metric_ids.end(), f->metric) == p.metric_ids.end()) {
      return usage("CLI-0001", fmt::format("--fail-below: metric '{}' is not requested with -m", f->metric));
    }
    p.fail_below.push_back(std::move(*f));
  }
  return std::nullopt;
}

std::optional<UsageIssue> check_args(const MetricsArgs& a, const Globals& g) {
  if (a.distorted.empty()) {
    return usage("CLI-0001", "--distorted is required");
  }
  if (g.format == Format::VmafJson || !a.vmaf_json.empty()) {
    // SPEC-ASSUMPTION(#2107): the libvmaf JSON layout arrives with ovt_metrics_export_vmaf_json (WI-3.310a) and the
    // second part of this work item.
    return usage("CLI-0006", "--format vmaf-json and --vmaf-json are not available yet (needs WI-3.310a)");
  }
  return std::nullopt;
}

std::optional<UsageIssue> resolve_plan(const MetricsArgs& a, const std::vector<Descriptor>& ds, Plan& p) {
  using Step = std::optional<UsageIssue> (*)(const MetricsArgs&, Plan&);
  if (auto bad = resolve_metric_ids(a, ds, p)) {
    return bad;
  }
  for (const Step step : {&resolve_options, &resolve_normalize, &resolve_align, &resolve_frames,
                          &resolve_pool_and_groups, &resolve_fail_below}) {
    if (auto bad = step(a, p)) {
      return bad;
    }
  }
  if (p.needs_reference && a.reference.empty()) {
    return usage("CLI-0001", "--reference is required for full-reference metrics");
  }
  return std::nullopt;
}

// The MetricsJobSpec of one distorted path (§12.3.13): the keys the parser of WI-3.312 accepts.
std::string job_spec(const MetricsArgs& a, const Globals& g, const Plan& p, const std::string& distorted) {
  json spec = json::object();
  if (!a.reference.empty()) {
    spec["reference"] = a.reference;
  }
  spec["distorted"] = json::array({distorted});
  json metrics = json::array();
  for (const std::string& id : p.metric_ids) {
    const auto opt = p.options.find(id);
    if (opt != p.options.end()) {
      metrics.push_back(json{{"id", id}, {"options", *opt}});
    } else {
      metrics.push_back(id);
    }
  }
  spec["metrics"] = std::move(metrics);
  if (!p.normalize.empty()) {
    spec["normalize"] = p.normalize;
  }
  spec["align"] = p.align;
  if (a.subsample != 1 || a.quick) {
    spec["subsample"] = a.quick ? 5 : a.subsample;
  }
  if (a.max_frames > 0) {
    spec["max_frames"] = a.max_frames;
  }
  if (p.frames) {
    spec["frames"] = *p.frames;
  }
  if (!p.group_by.empty()) {
    spec["group_by"] = p.group_by;
  }
  const std::string& raw = input_options().raw_format;
  const std::string ref_raw = !a.reference_raw.empty() ? a.reference_raw : raw;
  const std::string dist_raw = !a.distorted_raw.empty() ? a.distorted_raw : raw;
  if (!ref_raw.empty() && !a.reference.empty()) {
    spec["ref_raw_format"] = ref_raw;
  }
  if (!dist_raw.empty()) {
    spec["dist_raw_format"] = dist_raw;
  }
  spec["threads"] = static_cast<int>(effective_threads(g));
  return spec.dump();
}

// ---- running the jobs -----------------------------------------------------------------------------------------

struct Run {
  std::string distorted;  // as given
  ExitCode status = ExitCode::Ok;
  Bytes report;  // the MetricsReport ("OVTR", size-prefixed) when status is Ok
  std::unique_ptr<ovt_MetricsJob, MetricsJobRelease> job;
};

Diagnostic input_failure(const std::string& path, ovt_status st, const std::string& detail) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "format not supported"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  return make_diag("Error", "CLI-0009",
                   fmt::format("input '{}': {}{}", path, reason, detail.empty() ? "" : " (" + detail + ")"));
}

// One job: create, run, results. A spec the library rejects is a usage error for every path (exit 2).
ovt_status run_one(const std::string& spec, ovt_Job* cancel, Run& r, std::string& detail) {
  ovt_MetricsJob* raw = nullptr;
  ovt_status st = ovt_metrics_job_create(spec.c_str(), nullptr, nullptr, &raw);
  r.job.reset(raw);
  if (st != OVT_OK) {
    detail = last_error_message();
    return st;
  }
  st = ovt_metrics_job_run(r.job.get(), cancel);
  if (st != OVT_OK) {
    detail = last_error_message();
    return st;
  }
  ovt_Buffer b{};
  st = ovt_metrics_job_results(r.job.get(), &b);
  if (st != OVT_OK) {
    detail = last_error_message();
    return st;
  }
  r.report = take(b);
  return OVT_OK;
}

// A size-prefixed MetricsReport; nullptr when the buffer does not verify.
const fb::MetricsReport* report_of(const Bytes& b) {
  flatbuffers::Verifier v(b.data(), b.size());
  if (!fb::VerifySizePrefixedMetricsReportBuffer(v)) {
    return nullptr;
  }
  return fb::GetSizePrefixedMetricsReport(b.data());
}

// ---- shared report helpers ------------------------------------------------------------------------------------

std::vector<std::string> outputs_of(const fb::MetricsResult& r) {
  std::vector<std::string> out;
  if (r.descriptor() != nullptr && r.descriptor()->outputs() != nullptr) {
    for (const auto* s : *r.descriptor()->outputs()) {
      out.emplace_back(sv(s));
    }
  }
  return out;
}

std::string value_name(const std::vector<std::string>& outputs, std::size_t k) {
  return k < outputs.size() ? outputs[k] : fmt::format("v{}", k);
}

double at(const flatbuffers::Vector<double>* v, std::size_t k) {
  return v != nullptr && k < v->size() ? v->Get(static_cast<flatbuffers::uoffset_t>(k))
                                       : std::numeric_limits<double>::quiet_NaN();
}

// The pooled_* vector the job stores for a --pool method, or nullptr.
const flatbuffers::Vector<double>* stored_pooling(const fb::MetricsResult& r, std::string_view m) {
  if (m == "mean") {
    return r.pooled_mean();
  }
  if (m == "harmonic_mean") {
    return r.pooled_harmonic();
  }
  if (m == "min") {
    return r.pooled_min();
  }
  return m == "p5" ? r.pooled_p5() : nullptr;
}

metrics::pool::PoolRequest pool_request(std::string_view m) {
  if (m == "max") {
    return {fb::PoolingMethod::Max, 0.0F};
  }
  if (m == "median") {
    return {fb::PoolingMethod::Median, 0.0F};
  }
  return {fb::PoolingMethod::Percentile, 95.0F};  // p95, the one remaining --pool method
}

// The --pool values of `r`, one vector per method: the fixed pooled_* vectors where the job stores the method, else
// the core's own pooling (§9.8, pool::pooling_results) over the frames, so every route pools the same way.
std::vector<std::vector<double>> pooled_rows(const fb::MetricsResult& r, const std::vector<std::string>& methods) {
  std::vector<std::vector<double>> rows;
  rows.reserve(methods.size());
  std::unique_ptr<fb::MetricsResultT> unpacked;
  for (const std::string& m : methods) {
    if (const flatbuffers::Vector<double>* fixed = stored_pooling(r, m); fixed != nullptr) {
      rows.emplace_back(fixed->begin(), fixed->end());
      continue;
    }
    if (!unpacked) {
      unpacked.reset(r.UnPack());
    }
    const metrics::pool::PoolRequest req = pool_request(m);
    auto pooled = metrics::pool::pooling_results(*unpacked, std::span(&req, 1));
    rows.push_back(pooled.empty() || !pooled[0] ? std::vector<double>{} : pooled[0]->values);
  }
  return rows;
}

double at(const std::vector<double>& v, std::size_t k) {
  return k < v.size() ? v[k] : std::numeric_limits<double>::quiet_NaN();
}

std::int32_t pair_index(const fb::FrameScore& f) {
  if (f.ref_frame() != nullptr) {
    return f.ref_frame()->display_index();
  }
  return f.frame() != nullptr ? f.frame()->display_index() : 0;
}

// ---- csv (SPEC-ASSUMPTION(#2110): the chapter 12 single-file layout) --------------------------------------------

void csv_result(CsvWriter& w, const std::string& distorted, const fb::MetricsResult& r, const Plan& p) {
  const std::string id(r.descriptor() != nullptr ? sv(r.descriptor()->id()) : std::string_view());
  const std::string model(model_version_of(id));
  const std::vector<std::string> outputs = outputs_of(r);
  const auto row = [&](const std::string& index, std::size_t k, double v) {
    w.row({distorted, id, model, index, value_name(outputs, k), std::isnan(v) ? std::string() : CsvWriter::number(v)});
  };
  for (flatbuffers::uoffset_t i = 0; r.frames() != nullptr && i < r.frames()->size(); ++i) {
    const fb::FrameScore* f = r.frames()->Get(i);
    for (std::size_t k = 0; f != nullptr && f->values() != nullptr && k < f->values()->size(); ++k) {
      row(std::to_string(pair_index(*f)), k, at(f->values(), k));
    }
  }
  const std::vector<std::vector<double>> pooled = pooled_rows(r, p.pool);
  for (std::size_t m = 0; m < p.pool.size(); ++m) {
    for (std::size_t k = 0; k < pooled[m].size(); ++k) {
      row("pooled_" + p.pool[m], k, pooled[m][k]);
    }
  }
  const fb::FrameScore* seq = r.sequence();
  for (std::size_t k = 0; seq != nullptr && seq->values() != nullptr && k < seq->values()->size(); ++k) {
    row("sequence", k, at(seq->values(), k));
  }
}

bool write_csv(std::FILE* out, const std::vector<const Run*>& runs, const Plan& p) {
  CsvWriter w(out);
  w.row({"distorted", "metric", "model", "display_index", "plane", "value"});
  for (const Run* run : runs) {
    const fb::MetricsReport* rep = run->status == ExitCode::Ok ? report_of(run->report) : nullptr;
    for (flatbuffers::uoffset_t i = 0; rep != nullptr && rep->results() != nullptr && i < rep->results()->size(); ++i) {
      if (const fb::MetricsResult* r = rep->results()->Get(i); r != nullptr) {
        csv_result(w, run->distorted, *r, p);
      }
    }
  }
  return w.finish();
}

// ---- --fail-below ----------------------------------------------------------------------------------------------

// One --fail-below test of one result: a Warning when the output is unknown, an Error and exit 8 when the pooled
// mean is below the threshold (or NaN).
void check_threshold(const FailBelow& f, const Run& run, const fb::MetricsResult& r, MetricsOutcome& o) {
  const std::vector<std::string> outputs = outputs_of(r);
  std::size_t k = 0;
  if (!f.output.empty()) {
    const auto it = std::find(outputs.begin(), outputs.end(), f.output);
    if (it == outputs.end()) {
      o.diagnostics.push_back(make_diag(
          "Warning", "CLI-0001", fmt::format("--fail-below: metric '{}' has no output '{}'", f.metric, f.output)));
      return;
    }
    k = static_cast<std::size_t>(std::distance(outputs.begin(), it));
  }
  const double mean = at(r.pooled_mean(), k);
  if (!std::isnan(mean) && mean >= f.value) {
    return;
  }
  const std::string name = f.output.empty() ? f.metric : fmt::format("{}.{}", f.metric, f.output);
  o.diagnostics.push_back(
      make_diag("Error", "CLI-0015",  // SPEC-ASSUMPTION(#2110): the threshold code proposed on the issue
                fmt::format("'{}': pooled mean {} {} is below --fail-below {}", run.distorted, name,
                            std::isnan(mean) ? std::string("nan") : fmt::format("{:.6f}", mean), f.value)));
  if (o.code == ExitCode::Ok) {
    o.code = ExitCode::Mismatch;
  }
}

void check_thresholds(const std::vector<Run>& runs, const Plan& p, MetricsOutcome& o) {
  for (const FailBelow& f : p.fail_below) {
    for (const Run& run : runs) {
      const fb::MetricsReport* rep = run.status == ExitCode::Ok ? report_of(run.report) : nullptr;
      for (flatbuffers::uoffset_t i = 0; rep != nullptr && rep->results() != nullptr && i < rep->results()->size();
           ++i) {
        const fb::MetricsResult* r = rep->results()->Get(i);
        if (r != nullptr && r->descriptor() != nullptr && sv(r->descriptor()->id()) == f.metric) {
          check_threshold(f, run, *r, o);
        }
      }
    }
  }
}

// ---- json / fb / text ---------------------------------------------------------------------------------------------

Envelope envelope_of(const MetricsArgs& a, const std::vector<Run>& runs, const MetricsOutcome& o) {
  Envelope env;
  env.command = "metrics";
  const std::string& input = a.reference.empty() ? a.distorted.front() : a.reference;
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(input, ec);
  env.input = EnvelopeInput{input, ec ? 0U : static_cast<std::uint64_t>(size), {}};
  for (const Run& r : runs) {
    const fb::MetricsReport* rep = r.status == ExitCode::Ok ? report_of(r.report) : nullptr;
    if (rep == nullptr || rep->results() == nullptr || rep->results()->empty()) {
      continue;
    }
    const auto* hash = a.reference.empty() ? rep->results()->Get(0)->distorted_source_hash()
                                           : rep->results()->Get(0)->reference_source_hash();
    if (hash != nullptr) {
      env.input->source_hash.assign(hash->begin(), hash->end());
    }
    break;
  }
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  return env;
}

// SPEC-ASSUMPTION(#2110): `result` = one {distorted, status, report} per --distorted; report = §9.9.2 unchanged.
bool write_json(std::FILE* out, bool pretty, const Envelope& env, const std::vector<Run>& runs,
                const std::vector<std::string>& documents) {
  return write_json_envelope(out, pretty, env, [&](JsonWriter& w) {
    w.begin_array();
    for (std::size_t i = 0; i < runs.size(); ++i) {
      w.begin_object();
      w.key("distorted");
      w.string(runs[i].distorted);
      w.key("status");
      w.string(exit_code_name(runs[i].status));
      if (runs[i].status == ExitCode::Ok && !documents[i].empty()) {
        w.key("report");
        w.raw(documents[i]);
      }
      w.end_object();
    }
    w.end_array();
  });
}

// SPEC-ASSUMPTION(#2110): the envelope record, then one OVTR record per successful path; record_count counts them.
bool write_fb(std::FILE* out, const Envelope& env, const std::vector<Bytes>& records) {
  FbStreamWriter w(out);
  const flatbuffers::DetachedBuffer rec = build_envelope_record(env, static_cast<std::uint32_t>(records.size()));
  bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size()));
  for (const Bytes& r : records) {
    ok = ok && w.write_record(std::span<const std::uint8_t>(r.data(), r.size()));
  }
  return w.finish() && ok;
}

std::string text_number(double v) {
  if (std::isnan(v)) {
    return "-";
  }
  const double mag = std::fabs(v);
  return mag != 0.0 && mag < 10.0 ? fmt::format("{:.4f}", v) : fmt::format("{:.3f}", v);
}

std::string normalisation_summary(std::string_view normalization) {
  const json n = json::parse(normalization, nullptr, false);
  if (!n.is_object()) {
    return "defaults";
  }
  std::vector<std::string> parts;
  if (const auto s = n.find("scale"); s != n.end() && s->is_object()) {
    parts.push_back(fmt::format("scale=ref {}", s->value("kernel", std::string("bicubic"))));
  }
  if (const auto r = n.find("range"); r != n.end() && r->is_string()) {
    parts.push_back("range=" + r->get<std::string>());
  }
  std::string out;
  for (const std::string& part : parts) {
    out.append(out.empty() ? "" : ", ").append(part);
  }
  return out.empty() ? "defaults" : out;
}

// The headline rows of one result (the model score, the per-plane values); json and csv carry every output.
void add_text_rows(Table& t, const fb::MetricsResult& r, const Plan& p) {
  const std::string id(r.descriptor() != nullptr ? sv(r.descriptor()->id()) : std::string_view());
  const std::vector<std::string> outputs = outputs_of(r);
  const std::size_t n = r.pooled_mean() != nullptr ? r.pooled_mean()->size() : 0;
  std::string engine(sv(r.engine()));
  if (const std::string_view model = model_version_of(id); !model.empty()) {
    engine += fmt::format(" ({})", model);
  }
  const std::vector<std::vector<double>> pooled = pooled_rows(r, p.pool);
  for (std::size_t k = 0; k < n; ++k) {
    const std::string name = value_name(outputs, k);
    const bool plane = name == "y" || name == "u" || name == "v";
    if ((k != 0 && !plane) || std::isnan(at(r.pooled_mean(), k))) {
      continue;
    }
    std::vector<std::string> row{plane ? fmt::format("{}_{}", id, name) : id};
    for (const std::vector<double>& values : pooled) {
      row.push_back(text_number(at(values, k)));
    }
    row.push_back(std::to_string(r.frames_scored()));
    row.push_back(engine);
    t.add_row(std::move(row));
  }
}

bool write_text_run(std::FILE* out, const Run& run, const Plan& p, bool color) {
  std::string head = fmt::format("distorted: {}", run.distorted);
  const fb::MetricsReport* rep = run.status == ExitCode::Ok ? report_of(run.report) : nullptr;
  if (rep == nullptr || rep->results() == nullptr || rep->results()->empty()) {
    head += fmt::format("   {}\n", exit_code_name(run.status));
    return std::fputs(head.c_str(), out) >= 0;
  }
  const fb::MetricsResult& first = *rep->results()->Get(0);
  head +=
      fmt::format("   aligned {:+d} frames (confidence {:.2f})   normalisation: {}\n", first.alignment_offset_frames(),
                  first.alignment_confidence(), normalisation_summary(sv(first.normalization())));
  Table t;
  t.add_column("metric");
  for (const std::string& m : p.pool) {
    t.add_column(m == "harmonic_mean" ? "harmonic" : m, Align::Right);
  }
  t.add_column("frames", Align::Right);
  t.add_column("engine");
  for (flatbuffers::uoffset_t i = 0; i < rep->results()->size(); ++i) {
    if (const fb::MetricsResult* r = rep->results()->Get(i); r != nullptr) {
      add_text_rows(t, *r, p);
    }
  }
  return std::fputs(head.c_str(), out) >= 0 && t.write(out, color);
}

bool write_text(std::FILE* out, const std::vector<Run>& runs, const Plan& p, bool color) {
  bool ok = true;
  for (std::size_t i = 0; i < runs.size() && ok; ++i) {
    ok = (i == 0 || std::fputs("\n", out) >= 0) && write_text_run(out, runs[i], p, color);
  }
  return ok;
}

// --list: the metric ids of ovt_metrics_list_descriptors (built-in, plugin, sidecar).
bool write_list(std::FILE* out, const Globals& g, const std::vector<Descriptor>& ds) {
  if (g.format == Format::Json) {
    Envelope env;
    env.command = "metrics";
    return write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) {
      w.begin_array();
      for (const Descriptor& d : ds) {
        w.begin_object();
        w.key("id");
        w.string(d.id);
        w.key("kind");
        w.string(d.kind);
        w.end_object();
      }
      w.end_array();
    });
  }
  std::string text;
  for (const Descriptor& d : ds) {
    text += fmt::format("{}  {}\n", d.id, d.kind);
  }
  return std::fputs(text.c_str(), out) >= 0;
}

// The exit code of the run: Ok, the first failure's code when every path failed, Partial otherwise (§12.1.3).
ExitCode combined_status(const std::vector<Run>& runs) {
  std::optional<ExitCode> first_failure;
  bool any_ok = false;
  for (const Run& r : runs) {
    if (r.status == ExitCode::Ok) {
      any_ok = true;
    } else if (!first_failure) {
      first_failure = r.status;
    }
  }
  if (!first_failure) {
    return ExitCode::Ok;
  }
  return any_ok ? ExitCode::Partial : *first_failure;
}

bool emit(const Globals& g, std::FILE* out, const Envelope& env, const std::vector<Run>& runs, const Plan& p,
          MetricsOutcome& o) {
  switch (g.format) {
    case Format::Json: {
      std::vector<std::string> docs(runs.size());
      for (std::size_t i = 0; i < runs.size(); ++i) {
        if (runs[i].status != ExitCode::Ok) {
          continue;
        }
        ovt_Buffer b{};
        if (const ovt_status st = ovt_metrics_export_json(runs[i].report.data(), runs[i].report.size(), 0, &b);
            st != OVT_OK) {
          o.diagnostics.push_back(
              make_diag("Error", "CLI-0004", fmt::format("ovt_metrics_export_json: {}", ovt_status_string(st))));
          o.code = ExitCode::Error;
          return false;
        }
        const Bytes text = take(b);
        docs[i].assign(text.begin(), text.end());
      }
      return write_json(out, g.pretty, env, runs, docs);
    }
    case Format::Fb: {
      std::vector<Bytes> records;
      for (const Run& r : runs) {
        if (r.status != ExitCode::Ok) {
          continue;
        }
        ovt_Buffer b{};
        if (const ovt_status st = ovt_metrics_export_fb(r.report.data(), r.report.size(), 0, &b); st != OVT_OK) {
          o.diagnostics.push_back(
              make_diag("Error", "CLI-0004", fmt::format("ovt_metrics_export_fb: {}", ovt_status_string(st))));
          o.code = ExitCode::Error;
          return false;
        }
        records.push_back(take(b));
      }
      return write_fb(out, env, records);
    }
    case Format::Csv: {
      std::vector<const Run*> all;
      all.reserve(runs.size());
      for (const Run& r : runs) {
        all.push_back(&r);
      }
      return write_csv(out, all, p);
    }
    default:
      return write_text(out, runs, p, g.color == ColorMode::Always);
  }
}

}  // namespace

std::optional<FailBelow> parse_fail_below(std::string_view spec) {
  const std::size_t eq = spec.find('=');
  if (eq == std::string_view::npos || eq == 0 || eq + 1 >= spec.size()) {
    return std::nullopt;
  }
  FailBelow f;
  const std::string_view name = spec.substr(0, eq);
  const std::size_t dot = name.find('.');
  f.metric = std::string(name.substr(0, dot));
  if (dot != std::string_view::npos) {
    f.output = std::string(name.substr(dot + 1));
    if (f.output.empty()) {
      return std::nullopt;
    }
  }
  const std::string value(spec.substr(eq + 1));
  char* end = nullptr;
  errno = 0;
  f.value = std::strtod(value.c_str(), &end);
  if (errno != 0 || end == value.c_str() || *end != '\0' || !std::isfinite(f.value) || f.metric.empty()) {
    return std::nullopt;
  }
  return f;
}

void add_metrics_command(Cli& cli, MetricsArgs& args) {
  args.app = cli.app().add_subcommand("metrics", "Quality metrics (PSNR, SSIM, VMAF, ...) of distorted streams");
  CLI::App& a = *args.app;
  a.add_option("-r,--reference,--ref", args.reference, "Reference stream (full-reference metrics)");
  a.add_option("--reference-raw", args.reference_raw, "Raw format WxH:pix_fmt[:fps] of a headerless reference");
  a.add_option("-d,--distorted,--dist", args.distorted, "Distorted stream, repeatable");
  a.add_option("--distorted-raw", args.distorted_raw, "Raw format WxH:pix_fmt[:fps] of headerless distorted inputs");
  a.add_option("-m,--metric,--metrics", args.metrics, "Metric id (repeatable or a,b,c; all-fr = every FR metric)");
  a.add_option("--model", args.models, "libvmaf model, e.g. version=vmaf_v0.6.1neg; repeatable");
  a.add_option_function<std::string>(
       "--vmaf-model", [&args](const std::string& name) { args.models.push_back("version=" + name); },
       "Alias of --model version=<name>")
      ->group("Aliases");
  a.add_option("--normalize", args.normalize, "NormalizationConfig JSON or @file.json (chapter 09 §9.2.4)");
  a.add_option("--align", args.align, "Temporal alignment: auto, N or none (default auto)");
  a.add_flag("--no-align", args.no_align, "Alias of --align none")->group("Aliases");
  a.add_option("--offset", args.offset, "Alias of --align <n>")->group("Aliases");
  a.add_option("--pool", args.pool, "Pooled values to print: mean,harmonic_mean,min,max,p5,p95,median,all");
  a.add_option("--vmaf-json", args.vmaf_json, "Also write the libvmaf-compatible JSON (vmaf --json layout)");
  a.add_option("--fail-below", args.fail_below, "Exit 8 when the pooled mean of <metric> is below <value>");
  a.add_option("--subsample", args.subsample, "Score every n-th frame (default 1)");
  a.add_flag("--quick", args.quick, "Alias of --subsample 5")->group("Aliases");
  a.add_option("--opt", args.opts, "Per-metric option <id>.<key>=<json>, repeatable");
  a.add_option("--group-by", args.group_by, "Pooled rows per frame type / temporal layer / scene: type,tid,scene");
  cli.add_choice(a, "--display-model", args.display_model, "Display model of HDR-aware metrics",
                 {"pq_1000", "pq_4000", "pq_10000", "hlg_1000", "bt1886_100"});
  a.add_option("--frames", args.frames, "Reference display indices to score: N or A-B (§12.1.5)");
  a.add_option("--max-frames", args.max_frames, "Stop after n scored frames (0 = all)");
  a.add_flag("--list", args.list, "List the available metric ids and exit");
}

// Scores every -d against -r, one job each, in order; a library rejection of the spec is a usage error (§12.1.3).
std::vector<Run> run_all(const MetricsArgs& args, const Globals& g, const Plan& plan, ovt_Job* job, MetricsOutcome& o) {
  std::vector<Run> runs;
  runs.reserve(args.distorted.size());
  for (const std::string& d : args.distorted) {
    Run& r = runs.emplace_back();
    r.distorted = d;
    std::string detail;
    std::error_code ec;
    const std::string missing = !args.reference.empty() && !std::filesystem::exists(args.reference, ec)
                                    ? args.reference
                                    : (d != "-" && !std::filesystem::exists(d, ec) ? d : std::string());
    if (!missing.empty()) {
      r.status = ExitCode::Io;
      o.diagnostics.push_back(input_failure(missing, OVT_E_IO, "no such file"));
      continue;
    }
    const ovt_status st = run_one(job_spec(args, g, plan, d), job, r, detail);
    if (st == OVT_OK) {
      continue;
    }
    if (st == OVT_E_INVALID_ARG && r.report.empty() && ovt_job_is_cancelled(job) == 0) {
      // A MetricsJobSpec the library rejects (VQ-JOB-0001/0002, an unknown option): the same for every path.
      o.usage = usage("CLI-0001", detail.empty() ? std::string("the library rejected the metrics request (a "
                                                               "--subsample, --max-frames, --opt or --normalize value)")
                                                 : detail);
      return runs;
    }
    r.status = st == OVT_E_CANCELLED ? ExitCode::Cancelled : from_status(st);
    o.diagnostics.push_back(input_failure(d, st, detail));
    if (st == OVT_E_CANCELLED) {
      break;
    }
  }
  return runs;
}

MetricsOutcome run_metrics(const MetricsArgs& args, const Globals& g, std::FILE* out) {
  MetricsOutcome o;
  std::string error;
  const std::optional<std::vector<Descriptor>> ds = list_descriptors(error);
  if (!ds) {
    o.code = ExitCode::Error;
    o.diagnostics.push_back(make_diag("Error", "CLI-0010", error));
    return o;
  }
  if (args.list) {
    o.write_failed = !write_list(out, g, *ds);
    return o;
  }
  o.usage = check_args(args, g);
  Plan plan;
  if (!o.usage) {
    o.usage = resolve_plan(args, *ds, plan);
  }
  if (o.usage) {
    return o;
  }

  ovt_Job* j = nullptr;
  if (const ovt_status jst = ovt_job_create(&j); jst != OVT_OK) {
    o.code = from_status(jst);
    return o;
  }
  const std::unique_ptr<ovt_Job, JobFree> cancel(j);
  set_cancel_hook([](void* p) { ovt_job_cancel(static_cast<ovt_Job*>(p)); }, cancel.get());

  const std::vector<Run> runs = run_all(args, g, plan, cancel.get(), o);
  if (o.usage) {
    return o;
  }
  o.code = combined_status(runs);
  if (o.code == ExitCode::Partial) {
    std::size_t failed = 0;
    for (const Run& r : runs) {
      failed += r.status == ExitCode::Ok ? 0U : 1U;
    }
    o.diagnostics.push_back(
        make_diag("Warning", "CLI-0005", fmt::format("partial result: {} of {} items failed", failed, runs.size())));
  }
  if (o.code == ExitCode::Ok) {
    check_thresholds(runs, plan, o);
  }
  const Envelope env = envelope_of(args, runs, o);
  if (!emit(g, out, env, runs, plan, o)) {
    o.write_failed = o.code != ExitCode::Error;
  }
  return o;
}

}  // namespace ovt::cli::cmd

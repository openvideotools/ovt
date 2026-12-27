// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The CSV exporter of chapter 9 §9.9.1 (WI-3.312 steps 2 and 5): ovt_metrics_export_csv and exporter::csv_tables
// (export.h). RFC 4180: fields are quoted only when they hold a comma, a quote or a line break, a quote doubles;
// records end in CRLF; numbers are `%.6f` with NaN as an empty field. The two files are written atomically through
// cache::write_file_atomic (`<file>.tmp`, fsync, rename), so a crash leaves at most the `.tmp` file.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "api/last_error.hpp"
#include "cache/atomic_file.hpp"
#include "metrics/export/export.h"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics::exporter {

namespace {

constexpr std::string_view kCrlf = "\r\n";
constexpr std::string_view kFramesHeader =
    "decode_index,display_index,frame_type,temporal_id,pts_seconds,scene,metric,component,value,map_blob_id";
constexpr std::string_view kSummaryHeader =
    "group,metric,component,count,mean,harmonic_mean,min,p1,p5,std,apsnr_or_sequence_value";

// A field under RFC 4180 §2 rules 5 to 7.
void append_field(std::string& out, std::string_view field) {
  if (field.find_first_of(",\"\r\n") == std::string_view::npos) {
    out.append(field);
    return;
  }
  out.push_back('"');
  for (const char c : field) {
    if (c == '"') {
      out.push_back('"');
    }
    out.push_back(c);
  }
  out.push_back('"');
}

// `%.6f`, or nothing for NaN (§9.9.1). Infinities keep printf's text ("inf").
void append_number(std::string& out, double v) {
  if (std::isnan(v)) {
    return;
  }
  std::array<char, 64> buf{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): the format the spec fixes
  const int n = std::snprintf(buf.data(), buf.size(), "%.6f", v);
  if (n > 0) {
    out.append(buf.data(), std::min(static_cast<std::size_t>(n), buf.size() - 1));
  }
}

void append_uint(std::string& out, uint64_t v) {
  out.append(std::to_string(v));
}

void append_int(std::string& out, int64_t v) {
  out.append(std::to_string(v));
}

std::string_view str(const flatbuffers::String* s) noexcept {
  return s != nullptr ? std::string_view(s->c_str(), s->size()) : std::string_view();
}

// The component name of `values[k]`: descriptor.outputs[k] when the descriptor names it (§9.4 "the order of values
// is declared in descriptor.outputs"), else the index.
std::string component_name(const ovt::fb::MetricDescriptor* d, flatbuffers::uoffset_t k) {
  if (d != nullptr && d->outputs() != nullptr && k < d->outputs()->size() && d->outputs()->Get(k) != nullptr) {
    return d->outputs()->Get(k)->str();
  }
  return std::to_string(k);
}

// The §9.8.2 scene a frame belongs to, by its reference display index (`frame` stands in for a NoReference job);
// 0 when the result has no segments or none matches (§9.9.1 "otherwise scene = 0").
uint32_t scene_of(const ovt::fb::MetricsResult& r, const ovt::fb::FrameScore& f) noexcept {
  if (r.scenes() == nullptr) {
    return 0;
  }
  const ovt::fb::FrameId* id = f.ref_frame() != nullptr ? f.ref_frame() : f.frame();
  if (id == nullptr) {
    return 0;
  }
  for (const ovt::fb::SceneSegment* s : *r.scenes()) {
    if (s != nullptr && id->display_index() >= s->first_display_index() &&
        id->display_index() <= s->last_display_index()) {
      return s->index();
    }
  }
  return 0;
}

double at(const flatbuffers::Vector<double>* v, flatbuffers::uoffset_t k) noexcept {
  return v != nullptr && k < v->size() ? v->Get(k) : std::nan("");
}

// Components of a pooled row: the longest of its six vectors.
flatbuffers::uoffset_t components_of(const flatbuffers::Vector<double>* a, const flatbuffers::Vector<double>* b,
                                     const flatbuffers::Vector<double>* c, const flatbuffers::Vector<double>* d,
                                     const flatbuffers::Vector<double>* e, const flatbuffers::Vector<double>* f) {
  flatbuffers::uoffset_t n = 0;
  for (const auto* v : {a, b, c, d, e, f}) {
    if (v != nullptr && v->size() > n) {
      n = v->size();
    }
  }
  return n;
}

// Frames of `r` whose component k is not NaN (the `count` column of the `all` row).
uint64_t count_of(const ovt::fb::MetricsResult& r, flatbuffers::uoffset_t k) noexcept {
  uint64_t n = 0;
  if (r.frames() == nullptr) {
    return 0;
  }
  for (const ovt::fb::FrameScore* f : *r.frames()) {
    if (f != nullptr && !std::isnan(at(f->values(), k))) {
      ++n;
    }
  }
  return n;
}

template <typename Row>
void append_pooled(std::string& out, const Row& row, flatbuffers::uoffset_t k) {
  for (const auto* v : {row.pooled_mean(), row.pooled_harmonic(), row.pooled_min(), row.pooled_p1(), row.pooled_p5(),
                        row.pooled_std()}) {
    out.push_back(',');
    append_number(out, at(v, k));
  }
}

// One `_frames.csv` record: component k of FrameScore `f` of result `r`. decode_index, display_index, frame_type,
// temporal_id and pts_seconds are the distorted picture's (§9.9.1; #1621 addendum 5): a source without an index
// leaves the "not available" values Unknown, 0 and an empty pts.
void frame_row(std::string& out, const ovt::fb::MetricsResult& r, std::string_view metric, const ovt::fb::FrameScore& f,
               flatbuffers::uoffset_t k) {
  if (f.frame() != nullptr) {
    append_int(out, f.frame()->decode_index());
    out.push_back(',');
    append_int(out, f.frame()->display_index());
  } else {
    out.push_back(',');
  }
  out.push_back(',');
  out.append(ovt::fb::EnumNameFrameType(f.frame_type()));
  out.push_back(',');
  append_uint(out, f.temporal_id());
  out.push_back(',');
  append_number(out, f.pts_seconds());
  out.push_back(',');
  append_uint(out, scene_of(r, f));
  out.push_back(',');
  append_field(out, metric);
  out.push_back(',');
  append_field(out, component_name(r.descriptor(), k));
  out.push_back(',');
  append_number(out, f.values()->Get(k));
  out.push_back(',');
  append_field(out, k == 0 ? str(f.map_blob_id()) : std::string_view());
  out.append(kCrlf);
}

void frames_table(const ovt::fb::MetricsReport& report, std::string& out) {
  out.append(kFramesHeader).append(kCrlf);
  if (report.results() == nullptr) {
    return;
  }
  for (const ovt::fb::MetricsResult* r : *report.results()) {
    if (r == nullptr || r->frames() == nullptr) {
      continue;
    }
    const std::string_view metric = r->descriptor() != nullptr ? str(r->descriptor()->id()) : std::string_view();
    for (const ovt::fb::FrameScore* f : *r->frames()) {
      if (f == nullptr || f->values() == nullptr) {
        continue;
      }
      for (flatbuffers::uoffset_t k = 0; k < f->values()->size(); ++k) {
        frame_row(out, *r, metric, *f, k);
      }
    }
  }
}

void summary_table(const ovt::fb::MetricsReport& report, std::string& out) {
  out.append(kSummaryHeader).append(kCrlf);
  if (report.results() == nullptr) {
    return;
  }
  for (flatbuffers::uoffset_t i = 0; i < report.results()->size(); ++i) {
    const ovt::fb::MetricsResult* r = report.results()->Get(i);
    if (r == nullptr) {
      continue;
    }
    const std::string_view metric = r->descriptor() != nullptr ? str(r->descriptor()->id()) : std::string_view();
    const flatbuffers::uoffset_t n = components_of(r->pooled_mean(), r->pooled_harmonic(), r->pooled_min(),
                                                   r->pooled_p1(), r->pooled_p5(), r->pooled_std());
    for (flatbuffers::uoffset_t k = 0; k < n; ++k) {
      out.append("all,");
      append_field(out, metric);
      out.push_back(',');
      append_field(out, component_name(r->descriptor(), k));
      out.push_back(',');
      append_uint(out, count_of(*r, k));
      append_pooled(out, *r, k);
      out.push_back(',');
      // The sequence-level value of finish() (APSNR, sequence XPSNR, UVQ MOS; MetricsResult.sequence, #1394).
      if (r->sequence() != nullptr) {
        append_number(out, at(r->sequence()->values(), k));
      }
      out.append(kCrlf);
    }
    if (report.groups() == nullptr) {
      continue;
    }
    for (const ovt::fb::PoolingGroup* g : *report.groups()) {
      if (g == nullptr || g->result_index() != i) {
        continue;
      }
      const flatbuffers::uoffset_t gn = components_of(g->pooled_mean(), g->pooled_harmonic(), g->pooled_min(),
                                                      g->pooled_p1(), g->pooled_p5(), g->pooled_std());
      for (flatbuffers::uoffset_t k = 0; k < gn; ++k) {
        append_field(out, str(g->key()));
        out.push_back(',');
        append_field(out, metric);
        out.push_back(',');
        append_field(out, component_name(r->descriptor(), k));
        out.push_back(',');
        append_uint(out, g->frame_count());
        append_pooled(out, *g, k);
        out.push_back(',');  // no sequence value for a group
        out.append(kCrlf);
      }
    }
  }
}

}  // namespace

CsvTables csv_tables(const ovt::fb::MetricsReport& report) {
  CsvTables t;
  frames_table(report, t.frames);
  summary_table(report, t.summary);
  return t;
}

}  // namespace ovt::metrics::exporter

extern "C" {

OVT_API ovt_status ovt_metrics_export_csv(const void* report_fb, size_t report_size, const char* base_path) noexcept {
  ovt::api::clear_last_error();
  if (report_fb == nullptr || base_path == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return ovt::api::guarded("metrics", [&]() -> ovt_status {
    const std::span<const uint8_t> buf(static_cast<const uint8_t*>(report_fb), report_size);
    const auto report = ovt::metrics::exporter::verify_report(buf);
    if (!report) {
      ovt::api::set_last_error("API-0003", report.message(), "chapter 9 §9.9.1");
      return report.status();
    }
    const ovt::metrics::exporter::CsvTables tables = ovt::metrics::exporter::csv_tables(report.value().root());
    const std::string base(base_path);
    // write_file_atomic throws CacheError(OVT_E_IO) on a failure, which guarded() records with that status.
    const auto bytes = [](const std::string& s) {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): text to bytes
      return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    };
    ovt::cache::write_file_atomic(std::filesystem::path(base + "_frames.csv"), bytes(tables.frames));
    ovt::cache::write_file_atomic(std::filesystem::path(base + "_summary.csv"), bytes(tables.summary));
    return OVT_OK;
  });
}

}  // extern "C"

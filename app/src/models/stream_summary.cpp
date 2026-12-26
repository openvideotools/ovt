// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/stream_summary.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <span>
#include <string_view>

namespace ovt::app {

namespace {

constexpr int kMaxNodeDepth = 24;

// The first node named `name` in `n`, depth first (bounded), or nullptr.
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxNodeDepth
const fb::SyntaxNode* find_node(const fb::SyntaxNode& n, std::string_view name, int depth = 0) {
  if (n.name() != nullptr && n.name()->string_view() == name) {
    return &n;
  }
  if (n.children() == nullptr || depth >= kMaxNodeDepth) {
    return nullptr;
  }
  for (const fb::SyntaxNode* c : *n.children()) {
    if (const fb::SyntaxNode* found = find_node(*c, name, depth + 1)) {
      return found;
    }
  }
  return nullptr;
}

// The first node named `name` of any parameter set, or nullptr.
const fb::SyntaxNode* find_in_parameter_sets(const fb::StreamIndex& idx, std::string_view name) {
  if (idx.parameter_sets() == nullptr) {
    return nullptr;
  }
  for (const fb::Unit* u : *idx.parameter_sets()) {
    if (u->header() == nullptr) {
      continue;
    }
    if (const fb::SyntaxNode* n = find_node(*u->header(), name)) {
      return n;
    }
  }
  return nullptr;
}

QString derived_of(const fb::SyntaxNode* n) {
  return n != nullptr && n->derived() != nullptr ? QString::fromUtf8(n->derived()->c_str()) : QString();
}

// "profile = High (100)" -> "High"; "level = 5.1 Main" -> "5.1 Main": the text after "<name> = ".
QString after_equals(const QString& derived) {
  const qsizetype eq = derived.indexOf(QLatin1String(" = "));
  return eq < 0 ? QString() : derived.mid(eq + 3).trimmed();
}

std::uint64_t value_of(const fb::SyntaxNode& n) {
  return n.kind() == fb::SyntaxValueKind::Int ? static_cast<std::uint64_t>(n.ivalue()) : n.uvalue();
}

QString codec_name(fb::Codec codec) {
  switch (codec) {
    case fb::Codec::H264:
      return QStringLiteral("H.264");
    case fb::Codec::H265:
      return QStringLiteral("H.265");
    case fb::Codec::AV1:
      return QStringLiteral("AV1");
    default:
      return QString::fromLatin1(fb::EnumNameCodec(codec));
  }
}

struct ProfileParts {
  QString profile;
  QString level;
  QString tier;
};

ProfileParts h264_profile(const fb::StreamIndex& idx) {
  ProfileParts p;
  p.profile = after_equals(derived_of(find_in_parameter_sets(idx, "profile")));
  if (const qsizetype paren = p.profile.lastIndexOf(QLatin1String(" (")); paren > 0) {
    p.profile.truncate(paren);
  }
  if (const fb::SyntaxNode* n = find_in_parameter_sets(idx, "level_idc")) {
    p.level = n->enum_name() != nullptr ? QString::fromUtf8(n->enum_name()->c_str())
                                        : QString::number(static_cast<double>(value_of(*n)) / 10.0, 'g', 3);
  }
  return p;
}

ProfileParts h265_profile(const fb::StreamIndex& idx) {
  ProfileParts p;
  p.profile = derived_of(find_in_parameter_sets(idx, "profile_name"));
  p.level = after_equals(derived_of(find_in_parameter_sets(idx, "level")));
  if (const fb::SyntaxNode* n = find_in_parameter_sets(idx, "general_tier_flag")) {
    p.tier = value_of(*n) != 0 || n->bvalue() ? QStringLiteral("High") : QStringLiteral("Main");
  }
  return p;
}

ProfileParts av1_profile(const fb::StreamIndex& idx) {
  ProfileParts p;
  if (const fb::SyntaxNode* n = find_in_parameter_sets(idx, "seq_profile")) {
    static constexpr std::array<const char*, 3> kNames = {"Main", "High", "Professional"};
    const std::uint64_t v = value_of(*n);
    p.profile = v < kNames.size() ? QString::fromLatin1(kNames.at(v)) : QStringLiteral("profile %1").arg(v);
  }
  const QString lvl = after_equals(derived_of(find_in_parameter_sets(idx, "level")));  // "5.1 Main"
  const qsizetype sp = lvl.indexOf(QLatin1Char(' '));
  p.level = sp < 0 ? lvl : lvl.left(sp);
  p.tier = sp < 0 ? QString() : lvl.mid(sp + 1);
  return p;
}

// "Main 10 @ L5.1 Main tier" from the names the core's parser recorded in the first parameter set that has them.
QString profile_text(const fb::StreamIndex& idx) {
  ProfileParts p;
  switch (idx.codec()) {
    case fb::Codec::H264:
      p = h264_profile(idx);
      break;
    case fb::Codec::H265:
      p = h265_profile(idx);
      break;
    case fb::Codec::AV1:
      p = av1_profile(idx);
      break;
    default:
      break;
  }
  if (p.profile.isEmpty()) {
    return {};
  }
  QString out = p.profile;
  if (!p.level.isEmpty()) {
    out += QStringLiteral(" @ L%1").arg(p.level);
  }
  if (!p.tier.isEmpty()) {
    out += QStringLiteral(" %1 tier").arg(p.tier);
  }
  return out;
}

// The frame rate the parameter sets declare ("frame_rate = 25 fps" nodes of the core), if any.
std::optional<double> vui_fps(const fb::StreamIndex& idx) {
  const QString text = after_equals(derived_of(find_in_parameter_sets(idx, "frame_rate")));
  bool ok = false;
  const double v = text.left(text.indexOf(QLatin1Char(' '))).toDouble(&ok);
  if (!ok || v <= 0.0) {
    return std::nullopt;
  }
  return v;
}

struct Timed {
  std::int64_t pts = 0;
  std::uint64_t bytes = 0;
};

// Seconds per tick of the shown frames' time base, 0 when they carry none.
double tick_seconds(const fb::StreamIndex& idx) {
  for (const fb::FrameInfo* f : *idx.frames()) {
    if (f->shown() && f->timebase_num() > 0 && f->timebase_den() > 0) {
      return static_cast<double>(f->timebase_num()) / f->timebase_den();
    }
  }
  return 0.0;
}

QString bits_per_second(double bps) {
  if (bps >= 1e6) {
    return QStringLiteral("%1 Mb/s").arg(bps / 1e6, 0, 'f', 2);
  }
  if (bps >= 1e3) {
    return QStringLiteral("%1 kb/s").arg(bps / 1e3, 0, 'f', 1);
  }
  return QStringLiteral("%1 b/s").arg(bps, 0, 'f', 0);
}

QString count_text(std::uint64_t n) {
  return QLocale(QLocale::English).toString(static_cast<qulonglong>(n));
}

QString fps_text(double fps) {
  return QStringLiteral("%1 fps").arg(fps, 0, 'g', 6);
}

QString yes_no(bool v) {
  return v ? QStringLiteral("yes") : QStringLiteral("no");
}

}  // namespace

namespace {

constexpr std::string_view kNoTimingCode = "SYN-GEN-0104";

bool has_diagnostic(const fb::StreamIndex& idx, std::string_view code) {
  if (idx.diagnostics() == nullptr) {
    return false;
  }
  return std::ranges::any_of(*idx.diagnostics(), [code](const fb::Diagnostic* d) {
    return d->code() != nullptr && d->code()->string_view() == code;
  });
}

// What the frame loop gathers beyond the totals of StreamSummary.
struct Scan {
  std::vector<Timed> shown;
  std::set<std::uint8_t> tids;
  std::int64_t lo = std::numeric_limits<std::int64_t>::max();
  std::int64_t hi = std::numeric_limits<std::int64_t>::min();
  std::int64_t first_rap = -1;
  std::int64_t gops = 0;
};

void note_picture_format(StreamSummary& s, const fb::FrameInfo& f) {
  s.chroma_format = f.chroma_format();
  s.bit_depth = f.bit_depth_luma();
  if (f.coded_size() != nullptr) {
    s.coded_w = f.coded_size()->w();
    s.coded_h = f.coded_size()->h();
  }
  if (f.crop() != nullptr) {
    s.crop_w = f.crop()->w();
    s.crop_h = f.crop()->h();
  }
}

void scan_frame(StreamSummary& s, Scan& sc, const fb::FrameInfo& f, std::int64_t position, bool timed) {
  ++s.frames;
  s.hidden_frames += f.shown() ? 0U : 1U;
  if (f.is_rap()) {
    ++s.raps;
    ++sc.gops;
    if (sc.first_rap < 0) {
      sc.first_rap = position;
    }
  }
  TypeCount& t = s.types.at(std::min<std::size_t>(static_cast<std::size_t>(f.type()), s.types.size() - 1));
  ++t.count;
  t.bytes += f.size_bytes();
  t.qp_sum += f.qp_base();
  s.total_bytes += f.size_bytes();
  s.min_frame_bytes = std::min<std::uint64_t>(s.min_frame_bytes, f.size_bytes());
  s.max_frame_bytes = std::max<std::uint64_t>(s.max_frame_bytes, f.size_bytes());
  sc.tids.insert(f.temporal_id());
  if (f.shown() && timed) {
    sc.shown.push_back({f.pts(), f.size_bytes()});
    sc.lo = std::min(sc.lo, f.pts());
    sc.hi = std::max(sc.hi, f.pts());
  }
}

// The largest sum of bytes in any sliding window of `window` ticks over the frames sorted by pts, in bits.
double peak_bits(std::vector<Timed>& shown, double window) {
  std::ranges::sort(shown, {}, &Timed::pts);
  std::uint64_t sum = 0;
  std::uint64_t peak = 0;
  std::size_t tail = 0;
  for (std::size_t head = 0; head < shown.size(); ++head) {
    sum += shown[head].bytes;
    while (static_cast<double>(shown[head].pts - shown[tail].pts) >= window) {
      sum -= shown[tail].bytes;
      ++tail;
    }
    peak = std::max(peak, sum);
  }
  return static_cast<double>(peak) * 8.0;
}

// Seconds per tick for the shown frames; the assumed-timing rule of #1539 when the 1/1 base stands in for a clock.
double resolve_tick(StreamSummary& s, const fb::StreamIndex& idx) {
  double tick = tick_seconds(idx);
  s.rate_assumed = s.timing_assumed;
  if (s.timing_assumed && tick == 1.0) {  // the frame counter stands in for time: one tick per frame
    const double fps = s.container_fps ? *s.container_fps : (s.vui_fps ? *s.vui_fps : kAssumedFrameRate);
    tick = 1.0 / fps;
    s.rate_assumed = !s.container_fps && !s.vui_fps;
  }
  return tick;
}

void apply_timing(StreamSummary& s, Scan& sc, double tick) {
  if (sc.shown.size() < 2 || sc.hi <= sc.lo) {
    return;
  }
  // n frames span n intervals: the last frame lasts as long as the average one (the `ovt index --summary` rule).
  const auto n = static_cast<double>(sc.shown.size());
  const double seconds = static_cast<double>(sc.hi - sc.lo) * tick * n / (n - 1.0);
  s.mean_bitrate_bps = static_cast<double>(s.total_bytes) * 8.0 / seconds;
  s.duration_s = seconds;
  s.peak_bitrate_bps = peak_bits(sc.shown, 1.0 / tick);
}

}  // namespace

StreamSummary summarize_stream(const fb::StreamIndex& index, const fb::TrackInfo* track) {
  StreamSummary s;
  s.codec = codec_name(index.codec());
  s.profile = profile_text(index);
  s.vui_fps = vui_fps(index);
  if (track != nullptr && track->sample_count() > 0 && track->duration_seconds() > 0.0) {
    s.container_fps = static_cast<double>(track->sample_count()) / track->duration_seconds();
  }
  if (index.frames() == nullptr || index.frames()->empty()) {
    if (track != nullptr && track->duration_seconds() >= 0.0) {
      s.duration_s = track->duration_seconds();
    }
    return s;
  }
  s.has_index = true;
  s.timing_assumed = has_diagnostic(index, kNoTimingCode);
  const double tick = resolve_tick(s, index);
  Scan sc;
  s.min_frame_bytes = std::numeric_limits<std::uint64_t>::max();
  std::int64_t position = 0;
  for (const fb::FrameInfo* f : *index.frames()) {
    if (position == 0) {
      note_picture_format(s, *f);
    }
    scan_frame(s, sc, *f, position, tick > 0.0);
    ++position;
  }
  s.temporal_layers = static_cast<int>(sc.tids.size());
  if (sc.gops > 0) {
    s.mean_gop = static_cast<double>(static_cast<std::int64_t>(s.frames) - sc.first_rap) / static_cast<double>(sc.gops);
  }
  apply_timing(s, sc, tick);
  return s;
}

namespace {

constexpr std::array<const char*, 8> kTypeNames = {"I", "P", "B", "Key", "Inter", "IntraOnly", "Switch", "?"};

void add_row(SummaryGroup& g, const QString& key, const QString& value, const QString& link = {},
             const QString& tip = {}) {
  g.rows.push_back({key, value.isEmpty() ? QStringLiteral("—") : value, link, tip});
}

// "12.3 Mb/s (assumed)" while the rate behind the time base is an assumption.
QString timed(const StreamSummary& s, const QString& text) {
  return text.isEmpty() || !s.rate_assumed ? text : QStringLiteral("%1 (assumed)").arg(text);
}

QString chroma_text(const StreamSummary& s) {
  static constexpr std::array<const char*, 4> kChroma = {"4:0:0", "4:2:0", "4:2:2", "4:4:4"};
  if (s.chroma_format < 0 || s.chroma_format >= static_cast<int>(kChroma.size())) {
    return {};
  }
  return QStringLiteral("%1 %2-bit")
      .arg(QString::fromLatin1(kChroma.at(static_cast<std::size_t>(s.chroma_format))))
      .arg(s.bit_depth);
}

QString rate_text(const StreamSummary& s) {
  if (s.container_fps && s.vui_fps) {
    if (std::abs(*s.container_fps - *s.vui_fps) <= 0.01 * *s.vui_fps) {
      return fps_text(*s.container_fps);
    }
    return QStringLiteral("%1 (container) · %2 (VUI)").arg(fps_text(*s.container_fps), fps_text(*s.vui_fps));
  }
  if (s.container_fps) {
    return QStringLiteral("%1 (container only)").arg(fps_text(*s.container_fps));
  }
  if (s.vui_fps) {
    return QStringLiteral("%1 (stream timing only)").arg(fps_text(*s.vui_fps));
  }
  return s.rate_assumed ? QStringLiteral("%1 (assumed)").arg(fps_text(kAssumedFrameRate)) : QString();
}

QString type_counts_text(const StreamSummary& s) {
  QStringList counts;
  for (std::size_t t = 0; t < s.types.size(); ++t) {
    if (s.types.at(t).count > 0) {
      counts << QStringLiteral("%1 %2").arg(QString::fromLatin1(kTypeNames.at(t))).arg(s.types.at(t).count);
    }
  }
  return counts.join(QStringLiteral(" · "));
}

QString mean_qp_text(const StreamSummary& s) {
  QStringList qps;
  for (std::size_t t = 0; t < s.types.size(); ++t) {
    const TypeCount& c = s.types.at(t);
    if (c.count > 0) {
      qps << QStringLiteral("%1 %2")
                 .arg(QString::fromLatin1(kTypeNames.at(t)))
                 .arg(static_cast<double>(c.qp_sum) / static_cast<double>(c.count), 0, 'f', 1);
    }
  }
  return qps.join(QStringLiteral(" · "));
}

// The rows that need the index: picture format, counts, timing and bit rates.
void add_index_rows(SummaryGroup& g, const StreamSummary& s) {
  const QString chroma = chroma_text(s);
  add_row(g, QStringLiteral("Chroma format / depth"), chroma);
  add_row(g, QStringLiteral("Coded size"), QStringLiteral("%1×%2").arg(s.coded_w).arg(s.coded_h));
  add_row(g, QStringLiteral("Crop size"), QStringLiteral("%1×%2").arg(s.crop_w).arg(s.crop_h));
  add_row(g, QStringLiteral("Frame rate"), rate_text(s), {},
          s.timing_assumed ? QStringLiteral("The stream states no timing (SYN-GEN-0104); frames are timed at an "
                                            "assumed rate.")
                           : QString());
  add_row(g, QStringLiteral("Frames"), QStringLiteral("%1  (%2)").arg(s.frames).arg(type_counts_text(s)));
  if (s.codec == QLatin1String("AV1") || s.hidden_frames > 0) {
    add_row(g, QStringLiteral("Hidden frames"), QString::number(s.hidden_frames));
  }
  add_row(g, QStringLiteral("RAPs"),
          s.mean_gop ? QStringLiteral("%1 · mean GOP %2 frames").arg(s.raps).arg(*s.mean_gop, 0, 'f', 1)
                     : QString::number(s.raps));
  add_row(g, QStringLiteral("Temporal layers"), QString::number(s.temporal_layers));
  add_row(g, QStringLiteral("Duration"),
          timed(s, s.duration_s ? QStringLiteral("%1 s").arg(*s.duration_s, 0, 'f', 3) : QString()), {},
          QStringLiteral("The span of the shown frames' presentation times; the Container group has the container's."));
  add_row(g, QStringLiteral("Total bytes"), count_text(s.total_bytes));
  add_row(
      g, QStringLiteral("Mean bit rate"),
      timed(s, s.mean_bitrate_bps ? bits_per_second(*s.mean_bitrate_bps) : QString()), QStringLiteral("timeline"),
      QStringLiteral("Total access-unit bytes over the shown frames' presentation span, as `ovt index --summary`."));
  add_row(g, QStringLiteral("Peak bit rate (1 s)"),
          timed(s, s.peak_bitrate_bps ? bits_per_second(*s.peak_bitrate_bps) : QString()), QStringLiteral("timeline"),
          QStringLiteral("The largest sum of access-unit bytes in any sliding 1 s window of presentation time. "
                         "`ovt probe --bitrate` uses fixed 1 s bins, so its busiest bin can be lower."));
  add_row(g, QStringLiteral("Frame bytes min / mean / max"),
          QStringLiteral("%1 / %2 / %3")
              .arg(count_text(s.min_frame_bytes), count_text(s.total_bytes / std::max<std::uint64_t>(s.frames, 1)),
                   count_text(s.max_frame_bytes)));
  add_row(g, QStringLiteral("Mean qp_base by type"), mean_qp_text(s));
}

SummaryGroup stream_group(const StreamSummary& s) {
  SummaryGroup g{QStringLiteral("Stream"), {}};
  add_row(g, QStringLiteral("Codec"), s.codec);
  add_row(g, QStringLiteral("Profile / level"), s.profile, QStringLiteral("syntax"));
  if (s.has_index) {
    add_index_rows(g, s);
  } else {
    add_row(g, QStringLiteral("Frame rate"), rate_text(s));
  }
  return g;
}

SummaryGroup colour_group(const ColourBrief& colour) {
  SummaryGroup g{QStringLiteral("Colour"), {}};
  if (!colour.valid) {
    add_row(g, QStringLiteral("Format"), QString());
    return g;
  }
  add_row(g, QStringLiteral("Primaries"), colour.primaries);
  add_row(g, QStringLiteral("Transfer"), colour.transfer);
  add_row(g, QStringLiteral("Matrix"), colour.matrix);
  add_row(g, QStringLiteral("Range"), colour.range);
  add_row(g, QStringLiteral("Format"), colour.hdr_format, QStringLiteral("hdr"));
  if (!colour.dolby.isEmpty()) {
    add_row(g, QStringLiteral("Dolby Vision"), colour.dolby, QStringLiteral("hdr"));
  }
  return g;
}

SummaryGroup container_group(const fb::TrackInfo* track, const ContainerBrief& container) {
  SummaryGroup g{QStringLiteral("Container"), {}};
  add_row(g, QStringLiteral("Format"), container.format);
  if (container.valid && !container.brands.isEmpty()) {
    add_row(g, QStringLiteral("Brands"), container.brands.join(QLatin1Char(' ')));
  }
  if (container.valid && container.track_count > 0) {
    add_row(g, QStringLiteral("Tracks"), QString::number(container.track_count));
  }
  if (track != nullptr) {
    add_row(g, QStringLiteral("Fragmented"), yes_no(track->is_fragmented()));
    add_row(g, QStringLiteral("Encrypted"), yes_no(track->is_encrypted()));
    add_row(g, QStringLiteral("Edit list"), yes_no(track->edit_list_present()));
    add_row(g, QStringLiteral("Duration"),
            track->duration_seconds() >= 0.0 ? QStringLiteral("%1 s").arg(track->duration_seconds(), 0, 'f', 3)
                                             : QString());
  }
  return g;
}

SummaryGroup analysis_group(const StreamSummary& s, const AnalysisBrief& analysis) {
  SummaryGroup g{QStringLiteral("Analysis"), {}};
  add_row(g, QStringLiteral("Analysis plugin"),
          analysis.available ? QStringLiteral("available") : QStringLiteral("none for this codec"));
  add_row(g, QStringLiteral("Analysed frames"),
          s.has_index ? QStringLiteral("%1 of %2").arg(analysis.analysed_frames).arg(s.frames) : QString());
  return g;
}

}  // namespace

// §11.3.8 and WI-1.461b (#1544, rc126): rows left out until their source exists, with no placeholder row: chroma siting
// (HdrColor drops HdrMetadata.color.chroma_siting; follow-up WI), the Analysis group's default plugin id/version
// (AnalysisHost reading ovt/plugins.h, WI-2.520a) and cache status (app wiring of ovt/cache.h).
std::vector<SummaryGroup> summary_groups(const StreamSummary& s, const fb::TrackInfo* track,
                                         const ContainerBrief& container, const ColourBrief& colour,
                                         const AnalysisBrief& analysis) {
  std::vector<SummaryGroup> groups;
  groups.push_back(stream_group(s));
  groups.push_back(colour_group(colour));
  groups.push_back(container_group(track, container));
  groups.push_back(analysis_group(s, analysis));
  return groups;
}

QString summary_text(const std::vector<SummaryGroup>& groups) {
  QStringList lines;
  for (const SummaryGroup& g : groups) {
    lines << g.title;
    for (const SummaryRow& r : g.rows) {
      lines << QStringLiteral("  %1: %2").arg(r.key, r.value);
    }
  }
  return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString summary_json(const std::vector<SummaryGroup>& groups) {
  QJsonObject root;
  for (const SummaryGroup& g : groups) {
    QJsonObject o;
    for (const SummaryRow& r : g.rows) {
      o.insert(r.key, r.value);
    }
    root.insert(g.title, o);
  }
  return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QVariantList summary_variants(const std::vector<SummaryGroup>& groups) {
  QVariantList out;
  for (const SummaryGroup& g : groups) {
    QVariantList rows;
    for (const SummaryRow& r : g.rows) {
      rows.push_back(QVariantMap{{QStringLiteral("key"), r.key},
                                 {QStringLiteral("value"), r.value},
                                 {QStringLiteral("link"), r.link},
                                 {QStringLiteral("tip"), r.tip}});
    }
    out.push_back(QVariantMap{{QStringLiteral("title"), g.title}, {QStringLiteral("rows"), rows}});
  }
  return out;
}

}  // namespace ovt::app

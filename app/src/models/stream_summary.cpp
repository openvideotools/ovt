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

// "Main 10 @ L5.1 Main tier" from the names the core's parser recorded in the first parameter set that has them.
QString profile_text(const fb::StreamIndex& idx) {
  QString profile;
  QString level;
  QString tier;
  if (idx.codec() == fb::Codec::H264) {
    profile = after_equals(derived_of(find_in_parameter_sets(idx, "profile")));
    if (const qsizetype paren = profile.lastIndexOf(QLatin1String(" (")); paren > 0) {
      profile.truncate(paren);
    }
    if (const fb::SyntaxNode* n = find_in_parameter_sets(idx, "level_idc")) {
      level = n->enum_name() != nullptr ? QString::fromUtf8(n->enum_name()->c_str())
                                        : QString::number(static_cast<double>(value_of(*n)) / 10.0, 'g', 3);
    }
  } else if (idx.codec() == fb::Codec::H265) {
    profile = derived_of(find_in_parameter_sets(idx, "profile_name"));
    level = after_equals(derived_of(find_in_parameter_sets(idx, "level")));
    if (const fb::SyntaxNode* n = find_in_parameter_sets(idx, "general_tier_flag")) {
      tier = value_of(*n) != 0 || n->bvalue() ? QStringLiteral("High") : QStringLiteral("Main");
    }
  } else if (idx.codec() == fb::Codec::AV1) {
    if (const fb::SyntaxNode* n = find_in_parameter_sets(idx, "seq_profile")) {
      static constexpr std::array<const char*, 3> kNames = {"Main", "High", "Professional"};
      const std::uint64_t v = value_of(*n);
      profile = v < kNames.size() ? QString::fromLatin1(kNames[v]) : QStringLiteral("profile %1").arg(v);
    }
    const QString lvl = after_equals(derived_of(find_in_parameter_sets(idx, "level")));  // "5.1 Main"
    const qsizetype sp = lvl.indexOf(QLatin1Char(' '));
    level = sp < 0 ? lvl : lvl.left(sp);
    tier = sp < 0 ? QString() : lvl.mid(sp + 1);
  }
  if (profile.isEmpty()) {
    return {};
  }
  QString out = profile;
  if (!level.isEmpty()) {
    out += QStringLiteral(" @ L%1").arg(level);
  }
  if (!tier.isEmpty()) {
    out += QStringLiteral(" %1 tier").arg(tier);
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

StreamSummary summarize_stream(const fb::StreamIndex& idx, const fb::TrackInfo* track) {
  StreamSummary s;
  s.codec = codec_name(idx.codec());
  s.profile = profile_text(idx);
  s.vui_fps = vui_fps(idx);
  if (track != nullptr && track->sample_count() > 0 && track->duration_seconds() > 0.0) {
    s.container_fps = static_cast<double>(track->sample_count()) / track->duration_seconds();
  }
  if (idx.frames() == nullptr || idx.frames()->size() == 0) {
    if (track != nullptr && track->duration_seconds() >= 0.0) {
      s.duration_s = track->duration_seconds();
    }
    return s;
  }
  s.has_index = true;
  if (idx.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *idx.diagnostics()) {
      if (d->code() != nullptr && d->code()->string_view() == "SYN-GEN-0104") {
        s.timing_assumed = true;
      }
    }
  }
  double tick = tick_seconds(idx);
  s.rate_assumed = s.timing_assumed;
  if (s.timing_assumed && tick == 1.0) {  // the frame counter stands in for time: one tick per frame
    const double fps = s.container_fps ? *s.container_fps : (s.vui_fps ? *s.vui_fps : kAssumedFrameRate);
    tick = 1.0 / fps;
    s.rate_assumed = !s.container_fps && !s.vui_fps;
  }
  std::vector<Timed> shown;
  std::set<std::uint8_t> tids;
  std::int64_t lo = std::numeric_limits<std::int64_t>::max();
  std::int64_t hi = std::numeric_limits<std::int64_t>::min();
  std::int64_t first_rap = -1;
  std::int64_t gops = 0;
  s.min_frame_bytes = std::numeric_limits<std::uint64_t>::max();
  std::int64_t i = 0;
  for (const fb::FrameInfo* f : *idx.frames()) {
    if (i == 0) {
      s.chroma_format = f->chroma_format();
      s.bit_depth = f->bit_depth_luma();
      if (f->coded_size() != nullptr) {
        s.coded_w = f->coded_size()->w();
        s.coded_h = f->coded_size()->h();
      }
      if (f->crop() != nullptr) {
        s.crop_w = f->crop()->w();
        s.crop_h = f->crop()->h();
      }
    }
    ++s.frames;
    s.hidden_frames += f->shown() ? 0U : 1U;
    if (f->is_rap()) {
      ++s.raps;
      ++gops;
      if (first_rap < 0) {
        first_rap = i;
      }
    }
    TypeCount& t = s.types[std::min<std::size_t>(static_cast<std::size_t>(f->type()), s.types.size() - 1)];
    ++t.count;
    t.bytes += f->size_bytes();
    t.qp_sum += f->qp_base();
    s.total_bytes += f->size_bytes();
    s.min_frame_bytes = std::min<std::uint64_t>(s.min_frame_bytes, f->size_bytes());
    s.max_frame_bytes = std::max<std::uint64_t>(s.max_frame_bytes, f->size_bytes());
    tids.insert(f->temporal_id());
    if (f->shown() && tick > 0.0) {
      shown.push_back({f->pts(), f->size_bytes()});
      lo = std::min(lo, f->pts());
      hi = std::max(hi, f->pts());
    }
    ++i;
  }
  s.temporal_layers = static_cast<int>(tids.size());
  if (gops > 0) {
    s.mean_gop = static_cast<double>(static_cast<std::int64_t>(s.frames) - first_rap) / static_cast<double>(gops);
  }
  if (shown.size() >= 2 && hi > lo) {
    // n frames span n intervals: the last frame lasts as long as the average one (the `ovt index --summary` rule).
    const double n = static_cast<double>(shown.size());
    const double seconds = static_cast<double>(hi - lo) * tick * n / (n - 1.0);
    s.mean_bitrate_bps = static_cast<double>(s.total_bytes) * 8.0 / seconds;
    s.duration_s = seconds;
    std::ranges::sort(shown, {}, &Timed::pts);
    const double window = 1.0 / tick;  // ticks per second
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
    s.peak_bitrate_bps = static_cast<double>(peak) * 8.0;
  }
  return s;
}

std::vector<SummaryGroup> summary_groups(const StreamSummary& s, const fb::TrackInfo* track,
                                         const ContainerBrief& container, const ColourBrief& colour,
                                         const AnalysisBrief& analysis) {
  static const QString kDash = QStringLiteral("—");
  std::vector<SummaryGroup> groups;

  SummaryGroup stream{QStringLiteral("Stream"), {}};
  const auto add = [](SummaryGroup& g, const QString& key, const QString& value, const QString& link = {},
                      const QString& tip = {}) {
    g.rows.push_back({key, value.isEmpty() ? QStringLiteral("—") : value, link, tip});
  };
  // "12.3 Mb/s (assumed)" while the rate behind the time base is an assumption.
  const auto timed = [&s](const QString& text) {
    return text.isEmpty() || !s.rate_assumed ? text : QStringLiteral("%1 (assumed)").arg(text);
  };
  add(stream, QStringLiteral("Codec"), s.codec);
  add(stream, QStringLiteral("Profile / level"), s.profile, QStringLiteral("syntax"));
  if (s.has_index) {
    static constexpr std::array<const char*, 4> kChroma = {"4:0:0", "4:2:0", "4:2:2", "4:4:4"};
    const QString chroma = s.chroma_format >= 0 && s.chroma_format < 4
                               ? QString::fromLatin1(kChroma[static_cast<std::size_t>(s.chroma_format)])
                               : QString();
    add(stream, QStringLiteral("Chroma format / depth"),
        chroma.isEmpty() ? QString() : QStringLiteral("%1 %2-bit").arg(chroma).arg(s.bit_depth));
    add(stream, QStringLiteral("Coded size"), QStringLiteral("%1×%2").arg(s.coded_w).arg(s.coded_h));
    add(stream, QStringLiteral("Crop size"), QStringLiteral("%1×%2").arg(s.crop_w).arg(s.crop_h));
  }
  QString rate;
  if (s.container_fps && s.vui_fps) {
    if (std::abs(*s.container_fps - *s.vui_fps) <= 0.01 * *s.vui_fps) {
      rate = fps_text(*s.container_fps);
    } else {
      rate = QStringLiteral("%1 (container) · %2 (VUI)").arg(fps_text(*s.container_fps), fps_text(*s.vui_fps));
    }
  } else if (s.container_fps) {
    rate = QStringLiteral("%1 (container only)").arg(fps_text(*s.container_fps));
  } else if (s.vui_fps) {
    rate = QStringLiteral("%1 (stream timing only)").arg(fps_text(*s.vui_fps));
  }
  QString rate_tip;
  if (s.timing_assumed) {
    rate_tip = QStringLiteral("The stream states no timing (SYN-GEN-0104); frames are timed at an assumed rate.");
    if (s.rate_assumed && rate.isEmpty()) {
      rate = QStringLiteral("%1 (assumed)").arg(fps_text(kAssumedFrameRate));
    }
  }
  add(stream, QStringLiteral("Frame rate"), rate, {}, rate_tip);
  if (s.has_index) {
    static constexpr std::array<const char*, 8> kTypes = {"I", "P", "B", "Key", "Inter", "IntraOnly", "Switch", "?"};
    QStringList counts;
    for (std::size_t t = 0; t < s.types.size(); ++t) {
      if (s.types[t].count > 0) {
        counts << QStringLiteral("%1 %2").arg(QString::fromLatin1(kTypes[t])).arg(s.types[t].count);
      }
    }
    add(stream, QStringLiteral("Frames"),
        QStringLiteral("%1  (%2)").arg(s.frames).arg(counts.join(QStringLiteral(" · "))));
    if (s.codec == QLatin1String("AV1") || s.hidden_frames > 0) {
      add(stream, QStringLiteral("Hidden frames"), QString::number(s.hidden_frames));
    }
    add(stream, QStringLiteral("RAPs"),
        s.mean_gop ? QStringLiteral("%1 · mean GOP %2 frames").arg(s.raps).arg(*s.mean_gop, 0, 'f', 1)
                   : QString::number(s.raps));
    add(stream, QStringLiteral("Temporal layers"), QString::number(s.temporal_layers));
    add(stream, QStringLiteral("Duration"),
        timed(s.duration_s ? QStringLiteral("%1 s").arg(*s.duration_s, 0, 'f', 3) : QString()), {},
        QStringLiteral("The span of the shown frames' presentation times; the Container group has the container's."));
    add(stream, QStringLiteral("Total bytes"), count_text(s.total_bytes));
    add(stream, QStringLiteral("Mean bit rate"),
        timed(s.mean_bitrate_bps ? bits_per_second(*s.mean_bitrate_bps) : QString()), QStringLiteral("timeline"),
        QStringLiteral("Total access-unit bytes over the shown frames' presentation span, as `ovt index --summary`."));
    add(stream, QStringLiteral("Peak bit rate (1 s)"),
        timed(s.peak_bitrate_bps ? bits_per_second(*s.peak_bitrate_bps) : QString()), QStringLiteral("timeline"),
        QStringLiteral("The largest sum of access-unit bytes in any sliding 1 s window of presentation time. "
                       "`ovt probe --bitrate` uses fixed 1 s bins, so its busiest bin can be lower."));
    add(stream, QStringLiteral("Frame bytes min / mean / max"),
        QStringLiteral("%1 / %2 / %3")
            .arg(count_text(s.min_frame_bytes), count_text(s.total_bytes / std::max<std::uint64_t>(s.frames, 1)),
                 count_text(s.max_frame_bytes)));
    QStringList qps;
    for (std::size_t t = 0; t < s.types.size(); ++t) {
      if (s.types[t].count > 0) {
        qps << QStringLiteral("%1 %2")
                   .arg(QString::fromLatin1(kTypes[t]))
                   .arg(static_cast<double>(s.types[t].qp_sum) / static_cast<double>(s.types[t].count), 0, 'f', 1);
      }
    }
    add(stream, QStringLiteral("Mean qp_base by type"), qps.join(QStringLiteral(" · ")));
  }
  groups.push_back(std::move(stream));

  // SPEC-ASSUMPTION(#1544): §11.3.8 rows left out until their source exists, with no placeholder row: chroma siting
  // (HdrColor drops HdrMetadata.color.chroma_siting; follow-up WI), the Analysis group's default plugin id/version
  // (AnalysisHost reading ovt/plugins.h, WI-2.520a) and cache status (app wiring of ovt/cache.h).
  SummaryGroup col{QStringLiteral("Colour"), {}};
  if (colour.valid) {
    add(col, QStringLiteral("Primaries"), colour.primaries);
    add(col, QStringLiteral("Transfer"), colour.transfer);
    add(col, QStringLiteral("Matrix"), colour.matrix);
    add(col, QStringLiteral("Range"), colour.range);
    add(col, QStringLiteral("Format"), colour.hdr_format, QStringLiteral("hdr"));
    if (!colour.dolby.isEmpty()) {
      add(col, QStringLiteral("Dolby Vision"), colour.dolby, QStringLiteral("hdr"));
    }
  } else {
    add(col, QStringLiteral("Format"), QString());
  }
  groups.push_back(std::move(col));

  SummaryGroup cont{QStringLiteral("Container"), {}};
  add(cont, QStringLiteral("Format"), container.format);
  if (container.valid && !container.brands.isEmpty()) {
    add(cont, QStringLiteral("Brands"), container.brands.join(QLatin1Char(' ')));
  }
  if (container.valid && container.track_count > 0) {
    add(cont, QStringLiteral("Tracks"), QString::number(container.track_count));
  }
  if (track != nullptr) {
    add(cont, QStringLiteral("Fragmented"), yes_no(track->is_fragmented()));
    add(cont, QStringLiteral("Encrypted"), yes_no(track->is_encrypted()));
    add(cont, QStringLiteral("Edit list"), yes_no(track->edit_list_present()));
    add(cont, QStringLiteral("Duration"),
        track->duration_seconds() >= 0.0 ? QStringLiteral("%1 s").arg(track->duration_seconds(), 0, 'f', 3)
                                         : QString());
  }
  groups.push_back(std::move(cont));

  SummaryGroup an{QStringLiteral("Analysis"), {}};
  add(an, QStringLiteral("Analysis plugin"),
      analysis.available ? QStringLiteral("available") : QStringLiteral("none for this codec"));
  add(an, QStringLiteral("Analysed frames"),
      s.has_index ? QStringLiteral("%1 of %2").arg(analysis.analysed_frames).arg(s.frames) : QString());
  groups.push_back(std::move(an));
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

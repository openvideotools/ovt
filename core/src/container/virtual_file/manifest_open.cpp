// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "container/virtual_file/manifest_open.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <new>
#include <span>

#include "container/container.hpp"
#include "container/format.hpp"
#include "container/virtual_file/m3u8.hpp"
#include "container/virtual_file/mpd.hpp"
#include "io/ovt_file.hpp"
#include "ovt/cache.h"
#include "ovt_container_generated.h"

namespace ovt::container::vfile {
namespace {

constexpr uint64_t kMaxManifestBytes = 16ULL << 20;  // a playlist larger than this is not a playlist

uint32_t be32(std::span<const uint8_t> b, size_t at) {
  const auto p = b.subspan(at, 4);
  return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | uint32_t{p[3]};
}
uint64_t be64(std::span<const uint8_t> b, size_t at) {
  return (uint64_t{be32(b, at)} << 32) | be32(b, at + 4);
}

std::string fetch_text(Fetcher& fetcher, const std::string& url) {
  if (const auto n = fetcher.size(url); n && *n > kMaxManifestBytes) {
    throw io::IoError(OVT_E_IO, 0, "manifest is larger than 16 MiB: " + url);
  }
  const auto bytes = fetcher.fetch(url, {});
  if (bytes.size() > kMaxManifestBytes) {
    throw io::IoError(OVT_E_IO, 0, "manifest is larger than 16 MiB: " + url);
  }
  return {bytes.begin(), bytes.end()};
}

std::optional<size_t> parse_index(std::string_view s) {
  size_t v = 0;
  const char* const end =
      s.data() + s.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): from_chars range
  const auto [ptr, ec] = std::from_chars(s.data(), end, v);
  if (s.empty() || ec != std::errc() || ptr != end) {
    return std::nullopt;
  }
  return v;
}

// A DASH Representation with where it sits.
struct DashPick {
  const mpd::Period* period = nullptr;
  const mpd::AdaptationSet* set = nullptr;
  const mpd::Representation* rep = nullptr;
};

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one flat selection over periods, sets and representations
std::optional<std::vector<SegmentSpec>> select_dash(const mpd::Manifest& m, std::string_view selector) {
  std::vector<DashPick> all;
  for (const auto& p : m.periods) {
    for (const auto& as : p.adaptation_sets) {
      for (const auto& r : as.representations) {
        all.push_back({&p, &as, &r});
      }
    }
  }
  if (all.empty()) {
    return std::nullopt;
  }
  const DashPick* pick = nullptr;
  if (selector.empty()) {
    const auto it = std::ranges::find_if(all, [](const DashPick& d) { return d.set->content_type == "video"; });
    pick = it == all.end() ? &all.front() : &*it;
  } else if (const auto it = std::ranges::find_if(all, [&](const DashPick& d) { return d.rep->id == selector; });
             it != all.end()) {
    pick = &*it;
  } else if (const auto idx = parse_index(selector); idx && *idx < all.size()) {
    pick = &all[*idx];
  } else {
    return std::nullopt;
  }
  // The same Representation id of the same kind in every period, in period order.
  std::vector<SegmentSpec> specs;
  for (const auto& p : m.periods) {
    for (const auto& as : p.adaptation_sets) {
      if (as.content_type != pick->set->content_type) {
        continue;
      }
      for (const auto& r : as.representations) {
        if (r.id != pick->rep->id) {
          continue;
        }
        for (const auto& s : r.segments) {
          specs.push_back({s.url, s.byte_range, s.is_init, p.id, 0});
        }
      }
    }
  }
  return specs;
}

std::vector<SegmentSpec> specs_of(const m3u8::MediaPlaylist& media) {
  std::vector<SegmentSpec> specs;
  specs.reserve(media.segments.size());
  for (const auto& s : media.segments) {
    specs.push_back({s.url, s.byte_range, s.is_init, "", s.discontinuity_sequence});
  }
  return specs;
}

// Delegates everything to the format reader and labels the top-level boxes of its tree with their segment.
class SegmentAnnotatingReader final : public Reader {
 public:
  SegmentAnnotatingReader(std::unique_ptr<Reader> inner, const VirtualFile& file)
      : inner_(std::move(inner)), file_(file) {}
  [[nodiscard]] int track_count() const noexcept override { return inner_->track_count(); }
  [[nodiscard]] std::vector<uint8_t> tree() const override { return annotate_segments(inner_->tree(), file_); }
  ovt_status expand(uint64_t box_offset) override { return inner_->expand(box_offset); }
  [[nodiscard]] std::optional<uint64_t> tree_revision() const noexcept override { return inner_->tree_revision(); }
  [[nodiscard]] std::vector<uint8_t> raw_format() const override { return inner_->raw_format(); }
  [[nodiscard]] std::vector<uint8_t> sample_table(int track_index, uint32_t first, uint32_t count) const override {
    return inner_->sample_table(track_index, first, count);
  }
  [[nodiscard]] std::vector<uint8_t> fragments(int track_index, jobs::Cancel& cancel) const override {
    return inner_->fragments(track_index, cancel);
  }
  [[nodiscard]] std::vector<uint8_t> track_info(int track_index) const override {
    return inner_->track_info(track_index);
  }
  [[nodiscard]] std::vector<uint8_t> hdr_metadata(int track_index, jobs::Cancel& cancel) const override {
    return inner_->hdr_metadata(track_index, cancel);
  }
  [[nodiscard]] std::vector<uint8_t> items() const override { return inner_->items(); }
  [[nodiscard]] std::vector<uint8_t> ts_timing() const override { return inner_->ts_timing(); }
  [[nodiscard]] std::vector<uint8_t> ts_report() const override { return inner_->ts_report(); }

 private:
  std::unique_ptr<Reader> inner_;
  const VirtualFile& file_;
};

}  // namespace

std::optional<mpd::SidxIndex> parse_sidx(std::span<const uint8_t> bytes) {
  if (bytes.size() < 12 || std::string_view(reinterpret_cast<const char*>(bytes.subspan(4, 4).data()), 4) != "sidx") {
    return std::nullopt;
  }
  const uint8_t version = bytes[8];
  if (version > 1) {
    return std::nullopt;
  }
  const size_t fixed = version == 0 ? 12 + 4 + 4 + 8 + 4 : 12 + 4 + 4 + 16 + 4;  // through reference_count
  if (bytes.size() < fixed) {
    return std::nullopt;
  }
  mpd::SidxIndex out;
  size_t p = 16;  // after the full-box header and reference_ID
  out.timescale = be32(bytes, p);
  p += 4;
  if (version == 0) {
    out.earliest_presentation_time = be32(bytes, p);
    out.first_offset = be32(bytes, p + 4);
    p += 8;
  } else {
    out.earliest_presentation_time = be64(bytes, p);
    out.first_offset = be64(bytes, p + 8);
    p += 16;
  }
  p += 2;  // reserved
  const size_t count = (size_t{bytes[p]} << 8) | bytes[p + 1];
  p += 2;
  if (bytes.size() - p < count * 12) {
    return std::nullopt;
  }
  for (size_t i = 0; i < count; ++i, p += 12) {
    out.references.push_back({be32(bytes, p) & 0x7FFFFFFFU, be32(bytes, p + 4)});
  }
  return out;
}

std::vector<uint8_t> annotate_segments(std::span<const uint8_t> tree, const VirtualFile& segments) {
  if (tree.empty()) {
    return {};
  }
  const std::unique_ptr<fb::ContainerTreeT> unpacked(flatbuffers::GetRoot<fb::ContainerTree>(tree.data())->UnPack());
  for (auto& node : unpacked->root) {
    if (node->file_span == nullptr) {
      continue;
    }
    if (const SegmentEntry* e = segments.segment_for_offset(node->file_span->offset())) {
      const std::string tag = "[seg " + std::to_string(e->segment_index) + "]";
      node->description = node->description.empty() ? tag : node->description + " " + tag;
    }
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::ContainerTree::Pack(fbb, unpacked.get()));
  const std::span<const uint8_t> out(fbb.GetBufferPointer(), fbb.GetSize());
  return {out.begin(), out.end()};
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the open sequence, one step per try block
ovt_status open_manifest_with(std::string_view url_or_path, const char* variant_selector, const OpenOptions& options,
                              ovt_Container** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  if (out == nullptr || url_or_path.empty() || options.fetcher == nullptr || options.cache == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const std::string_view selector = variant_selector == nullptr ? std::string_view() : variant_selector;
  try {
    const std::string url(url_or_path);
    const std::string text = fetch_text(*options.fetcher, url);
    std::string_view head = text;
    if (head.starts_with("\xEF\xBB\xBF")) {
      head.remove_prefix(3);
    }
    while (!head.empty() && std::isspace(static_cast<unsigned char>(head.front())) != 0) {
      head.remove_prefix(1);
    }

    std::vector<SegmentSpec> specs;
    if (head.starts_with("#EXTM3U")) {
      auto parsed = m3u8::parse(text, {url});
      if (!parsed.ok) {
        return OVT_E_CORRUPT;
      }
      if (parsed.manifest.is_master) {
        std::vector<const m3u8::Variant*> variants;
        for (const auto& v : parsed.manifest.variants) {
          if (!v.is_iframe) {
            variants.push_back(&v);
          }
        }
        if (variants.empty()) {
          return OVT_E_UNSUPPORTED;
        }
        const m3u8::Variant* pick = nullptr;
        if (selector.empty()) {
          pick = *std::ranges::max_element(variants, {}, [](const m3u8::Variant* v) { return v->bandwidth; });
        } else if (const auto idx = parse_index(selector); idx && *idx < variants.size()) {
          pick = variants[*idx];
        } else {
          return OVT_E_INVALID_ARG;
        }
        const std::string media_text = fetch_text(*options.fetcher, pick->uri);
        auto media = m3u8::parse(media_text, {pick->uri});
        if (!media.ok || media.manifest.is_master) {
          return OVT_E_CORRUPT;
        }
        specs = specs_of(media.manifest.media);
      } else {
        if (!selector.empty() && selector != "0") {
          return OVT_E_INVALID_ARG;
        }
        specs = specs_of(parsed.manifest.media);
      }
    } else if (head.starts_with("<")) {
      mpd::Options mo;
      mo.manifest_url = url;
      Fetcher* fetcher = options.fetcher.get();
      mo.sidx_resolver = [fetcher](const std::string& u, mpd::ByteRange r) -> std::optional<mpd::SidxIndex> {
        try {
          const auto bytes = fetcher->fetch(u, r);
          return parse_sidx(bytes);
        } catch (const io::IoError&) {
          return std::nullopt;
        }
      };
      auto parsed = mpd::parse(text, mo);
      if (!parsed.ok) {
        return OVT_E_CORRUPT;
      }
      auto picked = select_dash(parsed.manifest, selector);
      if (!picked) {
        return selector.empty() ? OVT_E_CORRUPT : OVT_E_INVALID_ARG;
      }
      specs = std::move(*picked);
    } else {
      return OVT_E_CORRUPT;
    }
    if (specs.empty()) {
      return OVT_E_CORRUPT;
    }

    auto vf = VirtualFile::create(std::move(specs), options.fetcher, options.cache, url);
    const VirtualFile* vfp = vf.get();
    const Format format = sniff(*vf);
    if (format != Format::Isobmff && format != Format::Mpegts) {
      return OVT_E_UNSUPPORTED;  // segments that are neither ISOBMFF nor MPEG-TS (e.g. packed audio, WebVTT)
    }
    ovt_status why = OVT_E_CORRUPT;
    auto reader = make_reader(format, *vf, &why);
    if (!reader) {
      return why;
    }
    if (format == Format::Isobmff) {
      reader = std::make_unique<SegmentAnnotatingReader>(std::move(reader), *vfp);
    }
    auto file = std::make_shared<ovt_File>();
    file->file = std::move(vf);
    auto tree = reader->tree();
    if (tree.empty()) {
      flatbuffers::FlatBufferBuilder fbb;
      const auto name = fbb.CreateString(std::string(format_name(format)));
      fbb.Finish(ovt::fb::CreateContainerTree(fbb, name));
      const std::span<const uint8_t> built(fbb.GetBufferPointer(), fbb.GetSize());
      tree.assign(built.begin(), built.end());
    }
    *out = new ovt_Container{file.get(), format, std::move(reader), std::move(tree), {}, false, file, vfp};
    return OVT_OK;
  } catch (...) {
    return status_of_current_exception();
  }
}

ovt_status open_manifest_default(const char* url_or_path, const char* variant_selector, ovt_Container** out) {
  try {
    namespace fs = std::filesystem;
    const char* cache_root = ovt_cache_dir();
    const fs::path root =
        cache_root != nullptr && *cache_root != '\0' ? fs::path(cache_root) : fs::temp_directory_path() / "ovt-cache";
    OpenOptions options;
    options.fetcher = make_default_fetcher();
    options.cache = std::make_shared<SegmentCache>(root / "segments");
    return open_manifest_with(url_or_path, variant_selector, options, out);
  } catch (...) {
    return status_of_current_exception();
  }
}

}  // namespace ovt::container::vfile

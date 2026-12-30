// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// GOP-local analysis driver (chapter 7 §7.5.3 steps A0–A7, §7.5.4; WI-2.151). See session.hpp.

#include "session.hpp"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "decode/unsupported_tools.hpp"
#include "fb_rewrite.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/model/units.hpp"
#include "ovt/cxx/model/verifier_options.hpp"
#include "ovt/cxx/syntax/av1/frame_header.hpp"
#include "ovt/cxx/syntax/av1/obu_header.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"

namespace ovt::analysis {
namespace {

// #1538: the analysis plugin whose H.264 decoder is libavcodec (plugins/ovt-plugin-ffmpeg, caps.id).
constexpr std::string_view kLibavcodecH264Plugin = "ffmpeg";

constexpr std::string_view kModule = "analysis";
constexpr int kMaxConsecutiveCorrupt = 32;  // §7.5.3 A4, §7.5.4
// §7.5.3 A4 and A5 (#1832): the look-ahead of A4 is at most 16 pictures past the target (the DPB size of H.264 and
// H.265; a complementary field pair is one picture). The early queue holds at most 8 pictures and 256 MiB of records
// and held planes on desktop (4 and 128 MiB on Android): a 4K 10-bit picture is about 12 MB of record and 25 MB per
// plane stage. Past the entry limit the highest decode indices go, past the byte limit an entry loses its planes.
constexpr int kMaxLookaheadPictures = 16;
#ifdef __ANDROID__
constexpr std::size_t kEarlyMaxEntries = 4;
constexpr std::size_t kEarlyMaxBytes = std::size_t{128} << 20U;
#else
constexpr std::size_t kEarlyMaxEntries = 8;
constexpr std::size_t kEarlyMaxBytes = std::size_t{256} << 20U;
#endif
constexpr uint8_t kH265Cra = 21;
constexpr uint32_t kReconstructionBit = 1U;  // 1 << PlaneStage.Reconstruction
constexpr uint8_t kH265RaslN = 8;
constexpr uint8_t kH265RaslR = 9;
constexpr uint8_t kH265FirstNonVcl = 32;
constexpr uint8_t kAv1SequenceHeader = 1;
constexpr uint8_t kAv1TileGroup = 4;    // OBU_TILE_GROUP
constexpr uint8_t kAv1Frame = 6;        // OBU_FRAME
constexpr uint8_t kH264Slice = 1;       // coded slice of a non-IDR picture
constexpr uint8_t kH264PartitionA = 2;  // data partition A carries the slice (B = 3 and C = 4 belong to it)
constexpr uint8_t kH264IdrSlice = 5;    // 14 / 20 are enhancement layers the plugins drop
constexpr uint8_t kObuExtensionFlag = 0x04;
constexpr uint8_t kObuHasSizeField = 0x02;
constexpr std::size_t kSourceHashBytes = 32;
constexpr int kAv1Slots = 8;

using ovt::fb::Codec;
using ovt::fb::Severity;

const char* stage_name(unsigned stage) {
  static constexpr std::array<const char*, 7> kNames = {"recon",      "pred",  "resid", "predeblock",
                                                        "presaocdef", "prelr", "coeff"};
  return stage < kNames.size() ? kNames.at(stage) : "unknown";
}

// The parameter-set id of a parsed header (#253 rule 2), or nullopt when the header is absent or carries none.
std::optional<uint64_t> header_ps_id(const ovt::fb::SyntaxNode* root) {
  static constexpr std::array<std::string_view, 5> kIdNames = {"vps_video_parameter_set_id", "seq_parameter_set_id",
                                                               "sps_seq_parameter_set_id", "pic_parameter_set_id",
                                                               "pps_pic_parameter_set_id"};
  std::vector<const ovt::fb::SyntaxNode*> stack;  // depth-first, children in order
  if (root != nullptr) {
    stack.push_back(root);
  }
  while (!stack.empty()) {
    const auto* node = stack.back();
    stack.pop_back();
    if (node->name() != nullptr &&
        std::find(kIdNames.begin(), kIdNames.end(), node->name()->string_view()) != kIdNames.end()) {
      return node->uvalue();
    }
    if (node->children() != nullptr) {
      for (uint32_t i = node->children()->size(); i > 0; --i) {
        stack.push_back(node->children()->Get(i - 1));
      }
    }
  }
  return std::nullopt;
}

void write_leb128(std::vector<uint8_t>& out, uint64_t value) {
  do {
    auto byte = static_cast<uint8_t>(value & 0x7FU);
    value >>= 7U;
    if (value != 0) {
      byte |= 0x80U;
    }
    out.push_back(byte);
  } while (value != 0);
}

// (type, id) of a parameter set; without a parsed header (type, its bytes), so only identical copies merge.
// AV1 keeps one sequence header.
using ParameterSetKey = std::tuple<uint8_t, std::optional<uint64_t>, std::string>;
ParameterSetKey parameter_set_key(const ovt::fb::Unit& unit, bool av1, const ovt::io::RandomAccessFile& file) {
  if (av1) {
    return {unit.type(), 0, {}};
  }
  if (auto id = header_ps_id(unit.header())) {
    return {unit.type(), id, {}};
  }
  const auto* span = unit.file_span();
  std::string bytes(span != nullptr ? span->length() : 0U, '\0');
  if (!bytes.empty()) {
    auto* dst = reinterpret_cast<uint8_t*>(bytes.data());  // NOLINT(*-pro-type-reinterpret-cast)
    bytes.resize(file.read(span->offset(), bytes.size(), dst));
  }
  return {unit.type(), std::nullopt, std::move(bytes)};
}

using detail::copy_table_with;
using detail::FieldOverrides;
using detail::model_object;

// Generated tables derive privately from flatbuffers::Table; reflection works on the base.
template <class T>
const flatbuffers::Table* as_table(const T* t) {
  return reinterpret_cast<const flatbuffers::Table*>(t);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

template <class T>
bool is_empty(const flatbuffers::Vector<T>* v) {
  return v == nullptr || v->begin() == v->end();
}

// Replaces vector field `name` by `src` when the plugin left it empty.
template <class T>
void fill_vector(FieldOverrides& ov, const std::string& name, const flatbuffers::Vector<T>* plugin,
                 const flatbuffers::Vector<T>* src) {
  if (is_empty(plugin) && !is_empty(src)) {
    ov.offsets[name] = [src](flatbuffers::FlatBufferBuilder& fbb) {
      return fbb.CreateVector(src->data(), src->size()).o;
    };
  }
}

// Finishes `fbb` with a copy of the FrameAnalysis `fa` whose fields in `root` are replaced, into `out`.
void finish_rewrite(flatbuffers::FlatBufferBuilder& fbb, const ovt::fb::FrameAnalysis& fa, const FieldOverrides& root,
                    std::vector<uint8_t>& out) {
  const auto off = copy_table_with(fbb, *detail::model_schema().root_table(), as_table(&fa), root);
  ovt::fb::FinishFrameAnalysisBuffer(fbb, flatbuffers::Offset<ovt::fb::FrameAnalysis>(off));
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  out.assign(bytes.begin(), bytes.end());
}

// §7.5.3 A6 and A1 (#1841): A6 fills FrameInfo.layer_id and temporal_id from the index where the plugin left 0 (no
// plugin can know them: they come from the unit headers). A non-zero plugin value stays; when it differs from the
// index's the record gets ANA-0015. The fill is a pure function of (record, index), so it is applied on a cache hit
// too.
struct LayerLabels {
  bool fill_layer = false;
  bool fill_temporal = false;
  bool disagree = false;
};

LayerLabels layer_labels(const ovt::fb::FrameInfo& plugin, const ovt::fb::FrameInfo& f) {
  LayerLabels l;
  l.fill_layer = plugin.layer_id() == 0 && f.layer_id() != 0;
  l.fill_temporal = plugin.temporal_id() == 0 && f.temporal_id() != 0;
  l.disagree = (plugin.layer_id() != 0 && plugin.layer_id() != f.layer_id()) ||
               (plugin.temporal_id() != 0 && plugin.temporal_id() != f.temporal_id());
  return l;
}

// The record's diagnostics[] with the host's `added` after the plugin's own.
void append_diagnostics(const ovt::fb::FrameAnalysis& fa_ref, const std::vector<HostDiagnostic>& added,
                        FieldOverrides& root) {
  if (added.empty()) {
    return;
  }
  const auto* fa = &fa_ref;
  root.offsets["diagnostics"] = [fa, &added](flatbuffers::FlatBufferBuilder& b) {
    std::vector<flatbuffers::Offset<flatbuffers::Table>> all;
    if (fa->diagnostics() != nullptr) {
      for (const auto* d : *fa->diagnostics()) {
        all.emplace_back(copy_table_with(b, model_object("ovt.fb.Diagnostic"), as_table(d), {}));
      }
    }
    for (const auto& d : added) {
      // Children in field-id order (V-032): the code before the message, not in argument-evaluation order.
      const auto code = b.CreateString(d.code);
      const auto text = b.CreateString(d.message);
      all.emplace_back(ovt::fb::CreateDiagnostic(b, d.severity, code, text).o);
    }
    return b.CreateVector(all).o;
  };
}

// A6: the index is authoritative for identity; other FrameInfo fields only where the plugin left them empty.
flatbuffers::uoffset_t rebuild_frame_info(flatbuffers::FlatBufferBuilder& fbb, const ovt::fb::FrameInfo& plugin,
                                          const ovt::fb::FrameInfo& f, int t) {
  FieldOverrides ov;
  const LayerLabels labels = layer_labels(plugin, f);
  if (labels.fill_layer) {
    ov.scalars["layer_id"] = f.layer_id();
  }
  if (labels.fill_temporal) {
    ov.scalars["temporal_id"] = f.temporal_id();
  }
  ov.set_struct("id", ovt::fb::FrameId(t, f.id() != nullptr ? f.id()->display_index() : -1));
  ov.scalars["is_rap"] = f.is_rap() ? 1 : 0;
  if (plugin.pts() == 0) {
    ov.scalars["pts"] = f.pts();
  }
  if (plugin.dts() == 0) {
    ov.scalars["dts"] = f.dts();
  }
  if (plugin.timebase_den() == 0) {
    ov.scalars["timebase_num"] = f.timebase_num();
    ov.scalars["timebase_den"] = f.timebase_den();
  }
  if (plugin.size_bytes() == 0) {
    ov.scalars["size_bytes"] = static_cast<int64_t>(f.size_bytes());
  }
  fill_vector(ov, "units", plugin.units(), f.units());
  fill_vector(ov, "declared_refs", plugin.declared_refs(), f.declared_refs());
  fill_vector(ov, "dpb_after", plugin.dpb_after(), f.dpb_after());
  return copy_table_with(fbb, model_object("ovt.fb.FrameInfo"), as_table(&plugin), ov);
}

// A1 (#1539, rc126): a cached record keeps the FrameInfo fields A6 took from the index it was analysed
// against. When the index has changed since (a raw stream re-indexed by a newer builder, §6.7.3 I4b), the record no
// longer describes the frame: it is a miss, and the frame is analysed again and its record replaced. Compared: the
// fields A6 sets from the index (id, is_rap) or fills from it (pts, which plugins echo from the push, dts, time base,
// size_bytes, the first unit; the record holds unit indices, not offsets). Not compared: type and shown, which the
// plugin reports and A6 keeps (a mock plugin leaves them unset, so every hit would miss).
// @p fa has been verified by the caller (once per hit, usable_hit).
bool matches_index(const ovt::fb::FrameAnalysis& fa, const ovt::fb::FrameInfo& f) {
  const ovt::fb::FrameInfo* c = fa.frame();
  if (c == nullptr || c->id() == nullptr || f.id() == nullptr) {
    return false;
  }
  const auto first_unit = [](const ovt::fb::FrameInfo& x) -> int64_t {
    return x.units() == nullptr || x.units()->empty() ? -1 : static_cast<int64_t>(x.units()->Get(0));
  };
  return c->id()->decode_index() == f.id()->decode_index() && c->id()->display_index() == f.id()->display_index() &&
         c->pts() == f.pts() && c->dts() == f.dts() && c->timebase_num() == f.timebase_num() &&
         c->timebase_den() == f.timebase_den() && c->is_rap() == f.is_rap() && c->size_bytes() == f.size_bytes() &&
         first_unit(*c) == first_unit(f);
}

// qp_hist (chapter 6 §6.3, V-028): qp + 128 for H.26x, qindex for AV1 where -1 cells are "not applicable".
std::vector<uint32_t> qp_hist_of(const flatbuffers::Vector<int16_t>& qp, bool av1) {
  std::vector<uint32_t> hist(256, 0);
  for (const int16_t q : qp) {
    if (!av1 || q >= 0) {
      ++hist[static_cast<std::size_t>(std::clamp(q + (av1 ? 0 : 128), 0, 255))];
    }
  }
  return hist;
}

// The nested FlatBuffer `bytes` as a verified `Table`, or nullptr.
template <class Table>
const Table* nested_root(const flatbuffers::Vector<uint8_t>* bytes) {
  if (bytes == nullptr || bytes->empty()) {
    return nullptr;
  }
  flatbuffers::Verifier verifier(bytes->data(), bytes->size());
  return verifier.VerifyBuffer<Table>(nullptr) ? flatbuffers::GetRoot<Table>(bytes->data()) : nullptr;
}

// FrameInfo.ref_state as the codec table `Table` when ref_state_type names it (chapter 6 §6.3).
template <class Table>
const Table* ref_state_as(const ovt::fb::FrameInfo& f, std::string_view type_name) {
  if (f.ref_state_type() == nullptr || f.ref_state_type()->string_view() != type_name) {
    return nullptr;
  }
  return nested_root<Table>(f.ref_state());
}

// The lower-case hex of a 32-byte source hash (§6.6.2 source-hash); empty when the index carries none.
std::string source_hash_hex(const ovt::fb::StreamIndex& index) {
  const auto* hash = index.source_hash();
  if (hash == nullptr || hash->size() != kSourceHashBytes) {
    return {};
  }
  std::string hex;
  for (const uint8_t b : *hash) {
    fmt::format_to(std::back_inserter(hex), "{:02x}", b);
  }
  return hex;
}

// "L0[i]" / "L1[i]" (§6.3.1 H.26x RefSlot names; the "S<slice>:" forms of later slices are not resolved) → (list, i).
std::optional<std::pair<int, uint32_t>> parse_list_entry(std::string_view name) {
  if (name.size() < 5 || name[0] != 'L' || (name[1] != '0' && name[1] != '1') || name[2] != '[' || name.back() != ']') {
    return std::nullopt;
  }
  uint32_t i = 0;
  for (const char c : name.substr(3, name.size() - 4)) {
    if (c < '0' || c > '9' || i > 1000) {
      return std::nullopt;
    }
    i = i * 10 + static_cast<uint32_t>(c - '0');
  }
  return std::make_pair(name[1] - '0', i);
}

// FrameId of decode index `d` of the index, or nullopt when it names no frame.
std::optional<ovt::fb::FrameId> frame_id_of(const ovt::fb::StreamIndex& index, int d) {
  if (d < 0 || static_cast<uint32_t>(d) >= index.frames()->size()) {
    return std::nullopt;
  }
  const auto* id = index.frames()->Get(static_cast<uint32_t>(d))->id();
  return ovt::fb::FrameId(d, id != nullptr ? id->display_index() : -1);
}

// The AV1 DPB slot of RefSlot `slot` of frame `f`: its own `slot` field, else ref_frame_idx[index - 1] of the frame's
// Av1RefState; -1 for the INTRA placeholder (index 0), an intra frame or an unknown slot.
int av1_slot_of(const ovt::fb::RefSlot& slot, const ovt::fb::FrameInfo& f) {
  if (slot.index() == 0 || slot.index() > 7) {
    return -1;
  }
  const auto raw = static_cast<unsigned char>(slot.slot());  // byte: -1 (0xFF) = not mapped
  int s = raw < kAv1Slots ? raw : -1;
  if (s < 0) {
    if (const auto* st = ref_state_as<ovt::fb::Av1RefState>(f, "Av1RefState");
        st != nullptr && st->ref_frame_idx() != nullptr && st->ref_frame_idx()->size() == 7) {
      s = st->ref_frame_idx()->Get(slot.index() - 1U);
    }
  }
  return s < kAv1Slots ? s : -1;
}

// The frame a "L0[i]" / "L1[i]" RefSlot of the H.26x frame `f` names, through the index's first-slice lists
// (§7.4.4: H.264 lists index AvcRefMarking.dpb_after, H.265 lists carry the frame); nullptr when unresolved.
const ovt::fb::FrameId* h26x_list_entry(const ovt::fb::RefSlot& slot, const ovt::fb::FrameInfo& f) {
  const auto entry = slot.name() != nullptr ? parse_list_entry(slot.name()->string_view()) : std::nullopt;
  if (!entry) {
    return nullptr;
  }
  const auto [list, i] = *entry;
  if (const auto* m = ref_state_as<ovt::fb::AvcRefMarking>(f, "AvcRefMarking"); m != nullptr) {
    const auto* pics = list == 0 ? m->RefPicList0() : m->RefPicList1();
    if (pics == nullptr || i >= pics->size() || m->dpb_after() == nullptr) {
      return nullptr;
    }
    const auto e = static_cast<unsigned char>(pics->Get(i));  // byte: -1 (0xFF) = no reference picture
    return e < m->dpb_after()->size() ? m->dpb_after()->Get(e)->frame() : nullptr;
  }
  if (const auto* r = ref_state_as<ovt::fb::HevcRps>(f, "HevcRps"); r != nullptr) {
    const auto* pics = list == 0 ? r->RefPicList0() : r->RefPicList1();
    return pics != nullptr && i < pics->size() ? pics->Get(i)->frame() : nullptr;
  }
  return nullptr;
}

ovt::model::SampleFormat sample_format_of(const ovt::fb::PlaneRef& p) {
  switch (p.sample_bytes()) {
    case 1:
      return ovt::model::SampleFormat::U8;
    case 2:
      return p.is_signed() ? ovt::model::SampleFormat::S16LE : ovt::model::SampleFormat::U16LE;
    default:
      return ovt::model::SampleFormat::S32LE;
  }
}

}  // namespace

std::vector<uint32_t> parameter_set_units_before(const ovt::fb::StreamIndex& index, uint32_t first_unit,
                                                 const ovt::io::RandomAccessFile& file) {
  const auto* sets = index.parameter_sets();
  if (sets == nullptr) {
    return {};
  }
  const bool av1 = index.codec() == Codec::AV1;
  // key → unit index of the last occurrence; the value pushed in stream order.
  std::map<ParameterSetKey, uint32_t> last;
  for (const auto* unit : *sets) {
    if (unit->index() >= first_unit || (av1 && unit->type() != kAv1SequenceHeader)) {
      continue;
    }
    last[parameter_set_key(*unit, av1, file)] = unit->index();
  }
  std::vector<uint32_t> order;
  order.reserve(last.size());
  for (const auto& [key, idx] : last) {
    order.push_back(idx);
  }
  std::sort(order.begin(), order.end());
  return order;
}

std::vector<uint8_t> av1_obu_with_size_field(std::span<const uint8_t> obu) {
  if (obu.empty() || (obu[0] & kObuHasSizeField) != 0) {
    return {obu.begin(), obu.end()};
  }
  const std::size_t header_len = (obu[0] & kObuExtensionFlag) != 0 ? 2 : 1;
  if (obu.size() < header_len) {
    return {obu.begin(), obu.end()};  // truncated; the plugin reports it
  }
  std::vector<uint8_t> out;
  out.reserve(obu.size() + 8);
  out.push_back(static_cast<uint8_t>(obu[0] | kObuHasSizeField));
  if (header_len == 2) {
    out.push_back(obu[1]);
  }
  write_leb128(out, obu.size() - header_len);
  out.insert(out.end(), obu.begin() + static_cast<std::ptrdiff_t>(header_len), obu.end());
  return out;
}

Session::Session(const ovt::io::RandomAccessFile& file, std::span<const uint8_t> stream_index,
                 const LoadedPlugin& plugin, SessionOptions options)
    : file_(file),
      index_bytes_(stream_index.begin(), stream_index.end()),
      plugin_(plugin),
      options_(std::move(options)) {
  flatbuffers::Verifier verifier(index_bytes_.data(), index_bytes_.size(),
                                 ovt::model::verifier_options(index_bytes_.size()));
  if (index_bytes_.empty() || !verifier.VerifyBuffer<ovt::fb::StreamIndex>(nullptr)) {
    throw std::invalid_argument("StreamIndex buffer fails verification");
  }
  index_ = flatbuffers::GetRoot<ovt::fb::StreamIndex>(index_bytes_.data());
  if (index_->codec() == Codec::Unknown || plugin_.api == nullptr || plugin_.caps == nullptr) {
    throw std::invalid_argument("Session needs a codec and a loaded plugin");
  }
  const auto n = index_->frames() != nullptr ? index_->frames()->size() : 0U;
  rap_before_.resize(n, -1);
  int last = -1;
  for (uint32_t d = 0; d < n; ++d) {
    if (index_->frames()->Get(d)->is_rap() && !enhancement_layer(d)) {
      last = static_cast<int>(d);
    }
    rap_before_[d] = last;
  }
  frame_state_.assign(n, 0);
}

Session::~Session() {
  destroy_decoder();
}

void Session::diag(Severity severity, std::string code, std::string message) {
  ovt::log::write(severity >= Severity::Error ? ovt::log::Level::Warn : ovt::log::Level::Debug, kModule, code, message);
  // #1832: what the host raises while it pushes a look-ahead frame belongs to that frame's call, not to the target's.
  if (diag_for_ >= 0 && early_.contains(diag_for_)) {
    return;  // a run that pushes a frame again which the queue kept: the kept entry has these already
  }
  auto& sink = diag_for_ >= 0 ? look_diags_[diag_for_] : diagnostics_;
  sink.push_back({severity, std::move(code), std::move(message)});
}

void Session::deliver_look_diags(int d) {
  const auto found = look_diags_.find(d);
  if (found == look_diags_.end()) {
    return;
  }
  diagnostics_.insert(diagnostics_.end(), found->second.begin(), found->second.end());
  look_diags_.erase(found);
}

void Session::clear_early(bool to_cache) noexcept {
  if (to_cache && options_.cache != nullptr) {
    // §7.5.5: a picture the queue gives up is stored as an A4 intermediate (record only, never replacing an entry), so
    // the request for it finds an A1 hit instead of decoding the GOP again.
    for (const auto& [idx, entry] : early_) {
      cache_intermediate(idx, entry.pulled.fb);
    }
  }
  early_.clear();
  early_rap_ = -1;
  early_bytes_ = 0;
  look_diags_.clear();
}

void Session::destroy_decoder(bool keep_early) noexcept {
  if (dec_ != nullptr) {
    plugin_.api->destroy(dec_);
    dec_ = nullptr;
  }
  if (current_rap_ >= 0) {
    const auto first = static_cast<std::size_t>(current_rap_);
    const auto last = std::min(frame_state_.size(), static_cast<std::size_t>(std::max(last_decoded_, -1) + 1));
    if (first < last) {
      std::fill(frame_state_.begin() + static_cast<std::ptrdiff_t>(first),
                frame_state_.begin() + static_cast<std::ptrdiff_t>(last), uint8_t{0});
    }
  }
  last_decoded_ = -1;
  current_rap_ = -1;
  consecutive_corrupt_ = 0;
  if (!keep_early) {
    clear_early(false);  // an error or the Session's end: nothing is cached from a decoder in an unknown state
  }
}

ovt_status Session::frame(int decode_index, uint32_t plane_stage_mask, const ovt::jobs::Cancel* cancel,
                          std::vector<uint8_t>& out, FrameRequest request) {
  diagnostics_.clear();
  out.clear();
  try {
    return frame_impl(decode_index, plane_stage_mask, cancel, out, request);
  } catch (const std::bad_alloc&) {
    destroy_decoder();
    return OVT_E_NOMEM;
  } catch (const ovt::model::NoMemError& e) {
    destroy_decoder();  // §6.6.3: the planes do not fit the store's hard cap; the GOP is decoded again on demand
    diag(Severity::Error, "ANA-0008", e.what());
    return OVT_E_NOMEM;
  } catch (const ovt::io::IoError& e) {
    destroy_decoder();
    diag(Severity::Error, "ANA-0008", e.what());
    return OVT_E_IO;
  } catch (const std::exception& e) {
    destroy_decoder();
    diag(Severity::Error, "ANA-0008", e.what());
    return OVT_E_INTERNAL;
  }
}

int Session::rap_for(int t, bool from_previous_rap) const {
  int r = rap_before_[static_cast<std::size_t>(t)];
  if (from_previous_rap && r > 0) {
    r = rap_before_[static_cast<std::size_t>(r - 1)];
  } else if (from_previous_rap) {
    r = -1;
  }
  if (r >= 0 && index().codec() == Codec::AV1) {
    // A show_existing KEY (forward key frame) starts decoding at the hidden key frame it shows (§7.4.3).
    const int shown = index().frames()->Get(static_cast<uint32_t>(r))->show_existing_of();
    if (shown >= 0) {
      r = shown;
    }
  }
  return r;
}

ovt_status Session::frame_impl(int t, uint32_t stage_mask, const ovt::jobs::Cancel* cancel, std::vector<uint8_t>& out,
                               FrameRequest request) {
  const auto* frames = index().frames();
  // A0
  if (frames == nullptr || t < 0 || static_cast<uint32_t>(t) >= frames->size()) {
    return OVT_E_INVALID_ARG;
  }
  const auto* f = frames->Get(static_cast<uint32_t>(t));
  const int shown = f->show_existing_of();
  if (shown < 0) {
    return decode_target(t, stage_mask, cancel, out, request);
  }
  // AV1 show_existing_frame: analyse the shown frame, then give the result this frame's identity.
  if (shown >= t || frames->Get(static_cast<uint32_t>(shown))->show_existing_of() >= 0) {
    diag(Severity::Error, "ANA-0010", fmt::format("frame {} shows frame {}, which is not a decoded frame", t, shown));
    return OVT_E_CORRUPT;
  }
  std::vector<uint8_t> decoded;
  if (const ovt_status st = decode_target(shown, stage_mask, cancel, decoded, request); st != OVT_OK) {
    return st;
  }
  const auto* fa = ovt::fb::GetFrameAnalysis(decoded.data());
  flatbuffers::FlatBufferBuilder fbb(decoded.size() + 256);
  FieldOverrides info;
  info.set_struct("id", ovt::fb::FrameId(t, f->id() != nullptr ? f->id()->display_index() : -1));
  info.scalars["shown"] = 1;
  info.scalars["show_existing_of"] = shown;
  info.scalars["pts"] = f->pts();
  info.scalars["dts"] = f->dts();
  info.scalars["poc"] = f->poc();
  info.scalars["size_bytes"] = static_cast<int64_t>(f->size_bytes());
  if (f->units() != nullptr) {
    info.offsets["units"] = [units = f->units()](flatbuffers::FlatBufferBuilder& b) {
      return b.CreateVector(units->data(), units->size()).o;
    };
  }
  FieldOverrides root;
  root.offsets["frame"] = [fa, &info](flatbuffers::FlatBufferBuilder& b) {
    return copy_table_with(b, model_object("ovt.fb.FrameInfo"), as_table(fa->frame()), info);
  };
  // #1840: partitions[] stay the hidden frame's, unit_index and file_span included (its tiles' bytes); V-017
  // exempts a show_existing record from the frame.units check.
  finish_rewrite(fbb, *fa, root, out);
  cache_store(static_cast<uint32_t>(t), out, stage_mask);
  return OVT_OK;
}

bool Session::second_field_of_previous(int d) const {
  const auto* frames = index().frames();
  if (index().codec() != Codec::H264 || d < 1) {
    return false;
  }
  const auto* first = frames->Get(static_cast<uint32_t>(d) - 1U);
  const auto* second = frames->Get(static_cast<uint32_t>(d));
  const auto is_field = [](ovt::fb::PictureStructure st) {
    return st == ovt::fb::PictureStructure::TopField || st == ovt::fb::PictureStructure::BottomField;
  };
  // Both fields of a complementary pair carry the same display_index; an unpaired field has its own (§7.3.9).
  return is_field(first->structure()) && is_field(second->structure()) && first->structure() != second->structure() &&
         first->id() != nullptr && second->id() != nullptr && first->id()->display_index() >= 0 &&
         first->id()->display_index() == second->id()->display_index();
}

int Session::lookahead_bound(int t, int rap) const {
  const auto* frames = index().frames();
  // A frame the index marks not shown never comes out, and an unpaired field is not output either (#1815): a flush
  // at t tells so (A5), pushing more would only cost.
  if (!frames->Get(static_cast<uint32_t>(t))->shown() || unpaired_field(t)) {
    return t;
  }
  int bound = t;
  int pictures = 0;
  // Never into the next GOP: its frames are decoded from their own RAP (an open GOP's RASL pictures follow it).
  for (auto d = static_cast<std::size_t>(t) + 1; d < frames->size() && rap_before_[d] == rap; ++d) {
    if (!second_field_of_previous(static_cast<int>(d)) && ++pictures > kMaxLookaheadPictures) {
      break;
    }
    bound = static_cast<int>(d);
  }
  return bound;
}

ovt_status Session::flush_for(int t, uint32_t stage_mask, Pulled& result) {
  if (plugin_.api->flush(dec_) == OVT_OK) {
    if (const ovt_status st = drain(t, stage_mask, result, true); st != OVT_OK) {
      return st;
    }
  }
  destroy_decoder(true);  // after a flush the decoder cannot continue; the queue stays for the requests that follow
  if (!result.have && !index().frames()->Get(static_cast<uint32_t>(t))->shown()) {
    // §7.5.3 A5 (#1839, issue #251): a frame the index marks not output (pic_output_flag = 0, a RASL picture of a
    // BLA or of a CRA that starts the stream, no_output_of_prior_pics_flag) is not corrupt when nothing comes out.
    std::string message = fmt::format("frame {} is not output by the decoder; no block data", t);
    result = not_output_record(t, message);
    diag(Severity::Info, "ANA-0011", std::move(message));
    return OVT_OK;
  }
  if (!result.have) {
    // #1815: an unpaired field is not corrupt; libavcodec does not output one that no field follows.
    diag(Severity::Error, "ANA-0004",
         unpaired_field(t) ? fmt::format("frame {} is an unpaired field; the decoder does not output it", t)
                           : fmt::format("plugin produced no analysis for frame {}", t));
    return OVT_E_CORRUPT;
  }
  return OVT_OK;
}

Session::Pulled Session::not_output_record(int t, const std::string& message) const {
  // §7.5.3 A5 (#1901, spec pass 101): "the index's FrameInfo, no block data" as a record §6.9 accepts: schema
  // version 1 and the plugin's id and version (V-001), the index's FrameInfo (V-002), a grid of the coded size with
  // every vector empty (V-003) and the virtual root block only (V-004). No partition, plane, motion vector or reference
  // beyond the FrameInfo. ANA-0011 is also in the record's diagnostics[], as ANA-0014 and ANA-0015 are, so a cache
  // hit and `ovt analyze` carry it (#1904).
  const ovt::fb::FrameInfo& f = *index().frames()->Get(static_cast<uint32_t>(t));
  const int32_t w = f.coded_size() != nullptr ? f.coded_size()->w() : 0;
  const int32_t h = f.coded_size() != nullptr ? f.coded_size()->h() : 0;
  flatbuffers::FlatBufferBuilder fbb(1024);
  const auto frame = copy_table_with(fbb, model_object("ovt.fb.FrameInfo"), as_table(&f), {});
  const auto plugin_id = fbb.CreateString(plugin_.caps->id);
  const auto plugin_version = fbb.CreateString(plugin_.caps->version);
  const auto grid = ovt::fb::CreateCellGrid(fbb, static_cast<uint32_t>(w + 3) / 4U, static_cast<uint32_t>(h + 3) / 4U);
  ovt::fb::BlockBuilder root(fbb);
  root.add_id(0);
  root.add_parent(-1);
  root.add_kind(ovt::fb::BlockKind::Other);
  const ovt::fb::Rect rect(0, 0, w, h);
  root.add_rect(&rect);
  root.add_level(0);
  root.add_partition_type(255);  // none (V-027)
  const std::array<flatbuffers::Offset<ovt::fb::Block>, 1> roots{root.Finish()};
  const auto blocks = fbb.CreateVector(roots.data(), roots.size());
  const auto code = fbb.CreateString("ANA-0011");
  const auto text = fbb.CreateString(message);
  const std::array<flatbuffers::Offset<ovt::fb::Diagnostic>, 1> diagnostics{
      ovt::fb::CreateDiagnostic(fbb, Severity::Info, code, text)};
  const auto diagnostics_off = fbb.CreateVector(diagnostics.data(), diagnostics.size());
  ovt::fb::FrameAnalysisBuilder fa(fbb);
  fa.add_schema_version(1);
  fa.add_plugin_id(plugin_id);
  fa.add_plugin_version(plugin_version);
  fa.add_frame(flatbuffers::Offset<ovt::fb::FrameInfo>(frame));
  fa.add_grid(grid);
  fa.add_blocks(blocks);
  fa.add_diagnostics(diagnostics_off);
  ovt::fb::FinishFrameAnalysisBuffer(fbb, fa.Finish());
  Pulled out;
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  out.fb.assign(bytes.begin(), bytes.end());
  out.have = true;
  out.not_output = true;
  return out;
}

bool Session::unpaired_field(int t) const {
  const auto* frames = index().frames();
  if (index().codec() != Codec::H264) {
    return false;
  }
  const auto* f = frames->Get(static_cast<uint32_t>(t));
  const auto s = f->structure();
  if ((s != ovt::fb::PictureStructure::TopField && s != ovt::fb::PictureStructure::BottomField) || f->id() == nullptr ||
      f->id()->display_index() < 0) {
    return false;
  }
  const auto shares_slot = [&](int n) {
    return n >= 0 && static_cast<uint32_t>(n) < frames->size() && frames->Get(static_cast<uint32_t>(n))->id() &&
           frames->Get(static_cast<uint32_t>(n))->id()->display_index() == f->id()->display_index();
  };
  return !shares_slot(t - 1) && !shares_slot(t + 1);
}

bool Session::take_early(int t, int r, uint32_t stage_mask, std::vector<uint8_t>& out, ovt_status* st) {
  const auto found = early_.find(t);
  // S2: a request decoded from another RAP (from_previous_rap) does not take it; nor one wanting more stages. The entry
  // stays: the decoder run that replaces the queue stores it for the cache.
  if (found == early_.end() || early_rap_ != r || (found->second.stage_mask & stage_mask) != stage_mask) {
    return false;
  }
  Carry carry = std::move(found->second);
  early_bytes_ -= std::min(early_bytes_, carry.bytes);
  early_.erase(found);
  deliver_look_diags(t);
  // The held planes go into the store only now, and only the requested stages (drop_unrequested_planes drops the rest).
  for (const auto& blob : carry.planes) {
    if ((stage_mask & ovt::model::stage_bit(static_cast<ovt::fb::PlaneStage>(blob->view().stage))) != 0) {
      options_.store->put(blob->blob_id(), blob->view());  // copies; NoMemError propagates to frame()
    }
  }
  Pulled result = std::move(carry.pulled);
  // A6, A7 as for a decoded target; the decoder, if any, stays where A4 left it.
  *st = post_process(t, stage_mask, result);
  if (*st == OVT_OK) {
    out = std::move(result.fb);
    drop_unrequested_planes(stage_mask, out);
    cache_store(static_cast<uint32_t>(t), out, stage_mask);
  }
  return true;
}

bool Session::enhancement_layer(uint32_t d) const {
  return index().codec() == Codec::H264 && index().frames()->Get(d)->layer_id() > 0;
}

bool Session::refuses_tool() {
  // Spec rc126 (#1538): the ffmpeg H.264 analysis plugin decodes through libavcodec (h264_analysis.cpp), so a tool
  // libavcodec does not decode refuses every frame with the playback host's DEC-PLAY-0004, reported once per session;
  // the index and syntax views stay. Other plugins (a JM-based oracle, the mocks) decide for themselves.
  if (!unsupported_tool_) {
    unsupported_tool_ = plugin_.id == kLibavcodecH264Plugin ? std::string(ovt::decode::unsupported_tool(index(), file_))
                                                            : std::string();
    if (!unsupported_tool_->empty()) {
      diag(Severity::Error, std::string(ovt::decode::kUnsupportedToolCode),
           ovt::decode::unsupported_tool_message(*unsupported_tool_));
    }
  }
  return !unsupported_tool_->empty();
}

ovt_status Session::decode_target(int t, uint32_t stage_mask, const ovt::jobs::Cancel* cancel,
                                  std::vector<uint8_t>& out, FrameRequest request) {
  if (refuses_tool()) {
    return OVT_E_UNSUPPORTED;
  }
  // WI-4.111: the decoder plugins decode the H.264 base layer / base view only (§7.3.4 row 22, "headers-only").
  if (enhancement_layer(static_cast<uint32_t>(t))) {
    diag(Severity::Info, "ANA-0012",
         fmt::format("frame {} is in layer {}; block analysis covers the base layer only", t,
                     index().frames()->Get(static_cast<uint32_t>(t))->layer_id()));
    return OVT_E_UNSUPPORTED;
  }
  if (index().frames()->Get(static_cast<uint32_t>(t))->type() == ovt::fb::FrameType::Unknown) {
    diag(Severity::Error, "ANA-0007", fmt::format("frame {} has no parameter sets", t));
    return OVT_E_UNSUPPORTED;
  }
  // A1
  if (options_.cache != nullptr) {
    if (auto hit = options_.cache->lookup(static_cast<uint32_t>(t));
        hit && (hit->stage_mask & stage_mask) == stage_mask &&
        usable_hit(static_cast<uint32_t>(t), hit->frame_analysis, stage_mask)) {
      out = std::move(hit->frame_analysis);
      repair_partitions(t, stage_mask, hit->stage_mask, out);
      repair_layer_labels(t, out);
      repair_refs(t, out);
      drop_unrequested_planes(stage_mask, out);
      return OVT_OK;
    }
  }
  // A2
  const int r = rap_for(t, request.from_previous_rap);
  if (r < 0) {
    diag(Severity::Error, "ANA-0005", fmt::format("no random access point before frame {}", t));
    return OVT_E_UNSUPPORTED;
  }
  // A3 (#1831): a picture the decoder output ahead of its request is served from the queue, whether or not a decoder is
  // alive; else the warm decoder goes on when it has not passed t, or has pushed t and not yet got it out (a cancel
  // in the look-ahead leaves it so).
  if (ovt_status st = OVT_OK; take_early(t, r, stage_mask, out, &st)) {
    return st;
  }
  const auto slot = static_cast<std::size_t>(t);
  const bool pending = last_decoded_ >= t && frame_state_[slot] == 1;
  const bool continue_ok =
      dec_ != nullptr && current_rap_ == r && last_decoded_ >= r - 1 && (last_decoded_ < t || pending);
  if (!continue_ok) {
    destroy_decoder(true);  // the queue is replaced by the new run (create_decoder)
    if (const ovt_status st = create_decoder(r, stage_mask); st != OVT_OK) {
      return st;
    }
  }
  // A4
  Pulled result;
  const std::size_t diag_mark = diagnostics_.size();
  ovt_status decoded = decode_range(r, t, lookahead_bound(t, r), stage_mask, cancel, result);
  if (decoded != OVT_OK && decoded != OVT_E_CANCELLED && look_failed_) {
    // #1832: the look-ahead destroyed the decoder (a failure at a frame after t): t's result must not depend on t + k,
    // so t is decoded again the old way, R..t without look-ahead and a flush at t. What the look-ahead kept, said or
    // raised is discarded; the request for the frame that failed fails the same way when it is made.
    clear_early(false);
    diagnostics_.resize(diag_mark);
    destroy_decoder();
    if (const ovt_status st = create_decoder(r, stage_mask); st != OVT_OK) {
      return st;
    }
    result = Pulled{};
    decoded = decode_range(r, t, t, stage_mask, cancel, result);
  }
  if (decoded != OVT_OK) {
    return decoded;
  }
  deliver_look_diags(t);
  // A5
  if (!result.have) {
    if (const ovt_status st = flush_for(t, stage_mask, result); st != OVT_OK) {
      return st;
    }
  }
  // A6, A7. A frame the decoder does not output has no planes: mask 0, so no ANA-0001 and a cache entry of no stages.
  const uint32_t delivered_mask = result.not_output ? 0 : stage_mask;
  if (const ovt_status st = post_process(t, delivered_mask, result); st != OVT_OK) {
    return st;
  }
  out = std::move(result.fb);
  // Every delivery path gives the stages asked for and no others: a warm decoder's standing request (#449) may have
  // added planes, and the record must not depend on the request before.
  drop_unrequested_planes(stage_mask, out);
  cache_store(static_cast<uint32_t>(t), out, delivered_mask);
  return OVT_OK;
}

// §7.5.3 A4 (#1815, rc137): a decoder may hold the first field of a field pair until the second field is decoded, and
// then return the pair as one picture: libavcodec queues a field picture for output only with its second field
// (h264_field_start() calls h264_select_output_frame() for a frame or a second field, n7.1.1), so after a lone first
// field a flush outputs nothing. A4 therefore goes on to the second field while the target has not come out, instead
// of flushing at T (A5), which would end in ANA-0004 for every first field.
ovt_status Session::decode_range(int rap, int t, int through, uint32_t stage_mask, const ovt::jobs::Cancel* cancel,
                                 Pulled& result) {
  look_failed_ = false;
  if (last_decoded_ >= t) {
    // t was pushed by an earlier call that did not see it come out (cancelled in the look-ahead): look again first.
    if (const ovt_status st = drain(t, stage_mask, result, true); st != OVT_OK) {
      return st;
    }
  }
  for (int d = last_decoded_ + 1; d <= through; ++d) {
    if (d > t && result.have) {
      break;  // the target came out with its own field: the second field is not needed
    }
    if (cancel != nullptr && cancel->requested()) {
      return OVT_E_CANCELLED;  // between frames: the decoder stays consistent and is kept for reuse
    }
    if (is_rasl_of(d, rap)) {
      if (d == t) {
        diag(Severity::Error, "ANA-0006",
             "RASL picture after random access cannot be decoded; decode from the previous RAP");
        return OVT_E_UNSUPPORTED;
      }
      last_decoded_ = d;
      continue;
    }
    if (enhancement_layer(static_cast<uint32_t>(d))) {
      last_decoded_ = d;  // never pushed: the plugin would drop its NAL units and output nothing for it
      continue;
    }
    if (const ovt_status st = push_and_drain(d, t, stage_mask, result); st != OVT_OK) {
      return st;
    }
    last_decoded_ = d;
  }
  return OVT_OK;
}

ovt_status Session::push_and_drain(int d, int t, uint32_t stage_mask, Pulled& result) {
  diag_for_ = d > t ? d : -1;  // a look-ahead frame's host diagnostics are its own (#1832)
  ovt_status st = push_frame(d);
  diag_for_ = -1;  // what the drain finds in a picture it pulls belongs to the call that pulls it
  if (st == OVT_OK) {
    if (frame_state_[static_cast<std::size_t>(d)] == 0) {
      frame_state_[static_cast<std::size_t>(d)] = 1;
    }
    st = drain(t, d >= t ? stage_mask : 0U, result, d >= t);
  }
  look_failed_ = st != OVT_OK && d > t;
  return st;
}

ovt_status Session::push_frame(int d) {
  const auto* fd = index().frames()->Get(static_cast<uint32_t>(d));
  if (fd->units() != nullptr) {
    for (const uint32_t u : *fd->units()) {
      if (const ovt_status st = push_unit(u, d, fd->pts()); st != OVT_OK) {
        return st;
      }
    }
  }
  return OVT_OK;
}

ovt_status Session::create_decoder(int rap, uint32_t stage_mask) {
  int threads = options_.threads;
  if (threads <= 0) {
#ifdef __ANDROID__
    threads = 2;
#else
    threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1U, 4U));
#endif
  }
  const uint8_t* cp = options_.codec_private.empty() || record_rejected_ ? nullptr : options_.codec_private.data();
  ovt_AnalysisDecoder* dec = nullptr;
  ovt_status st = plugin_.api->create(cp, cp != nullptr ? options_.codec_private.size() : 0U, threads, &dec);
  if (st == OVT_E_CORRUPT && cp != nullptr) {
    // A damaged avcC / hvcC record must not stop the analysis of a file whose parameter sets are in the stream: the
    // index's sets (A3) feed the decoder anyway. Only a rejected record retries; any other create() error stands.
    // The rejection is remembered, so later decoder starts (seeks) skip the failing call, and reported once.
    // ANA-0013 (Warning) of the §7.9 ledger (#1363, rc122).
    record_rejected_ = true;
    diag(Severity::Warning, "ANA-0013",
         fmt::format("plugin {} rejected the {} record ({} bytes); decoding without it", plugin_.id,
                     options_.codec_private_fourcc.empty() ? "codec_private" : options_.codec_private_fourcc,
                     options_.codec_private.size()));
    dec = nullptr;
    st = plugin_.api->create(nullptr, 0, threads, &dec);
  }
  if (st != OVT_OK || dec == nullptr) {
    return st != OVT_OK ? st : OVT_E_PLUGIN;
  }
  dec_ = dec;
  current_rap_ = rap;
  last_decoded_ = rap - 1;
  if (rap != early_rap_) {
    // A run of another RAP replaces the queue (what it still held goes to the cache). A run of the same RAP pushes the
    // same units in the same order, so what the queue holds is valid for it too (#1832).
    clear_early(true);
    early_rap_ = rap;
  }
  consecutive_corrupt_ = 0;
  // §7.5.3 A3 (#449): the pull() mask is the only channel for the plane stage request, so a plugin treats it as a
  // standing request for pictures decoded afterwards. Prime it before the first push when it names a stage beyond
  // Reconstruction (bit 0); the call returns no frame.
  if ((stage_mask & ~kReconstructionBit) != 0U) {
    ovt_Buffer primed{nullptr, 0};
    if (const ovt_status pst = plugin_.api->pull(dec_, stage_mask, &primed); pst != OVT_OK) {
      destroy_decoder();
      return pst;
    }
    if (primed.data != nullptr) {
      plugin_.api->release(dec_, primed);
    }
  }
  return feed_parameter_sets(rap);
}

// SPEC-ASSUMPTION(#253): the ActiveSets snapshot at R is the last parameter set per (type, id) before R's first unit.
ovt_status Session::feed_parameter_sets(int rap) {
  const auto* f = index().frames()->Get(static_cast<uint32_t>(rap));
  const auto* sets = index().parameter_sets();
  const int64_t rap_pts = f->pts();
  std::vector<uint32_t> from_index;
  if (sets != nullptr && f->units() != nullptr) {
    const auto first_it = std::min_element(f->units()->begin(), f->units()->end());
    if (first_it != f->units()->end()) {
      from_index = parameter_set_units_before(index(), *first_it, file_);
    }
  }
  // WI-4.215 step 4 (#1060): the Annex B extradata sets go first, so that the index's own sets (A3, which may repeat
  // them or replace them by later ones) follow; a set whose bytes the index pushes anyway is not pushed twice.
  if (!options_.parameter_sets.empty()) {
    std::vector<std::vector<uint8_t>> pushed_by_a3;
    for (const uint32_t u : from_index) {
      const auto* span = index().units()->Get(u)->file_span();
      std::vector<uint8_t> bytes(span != nullptr ? span->length() : 0U);
      bytes.resize(bytes.empty() ? 0U : file_.read(span->offset(), bytes.size(), bytes.data()));
      pushed_by_a3.push_back(std::move(bytes));
    }
    for (const auto& set : options_.parameter_sets) {
      if (std::ranges::find(pushed_by_a3, set) != pushed_by_a3.end()) {
        continue;
      }
      if (const ovt_status st = push_bytes(set, rap, rap_pts, "container parameter set"); st != OVT_OK) {
        return st;
      }
    }
  }
  for (const uint32_t u : from_index) {
    if (const ovt_status st = push_unit(u, rap, rap_pts); st != OVT_OK) {
      return st;
    }
  }
  return OVT_OK;
}

ovt_status Session::push_unit(uint32_t unit_index, int32_t decode_index, int64_t pts) {
  const auto* units = index().units();
  if (units == nullptr || unit_index >= units->size()) {
    destroy_decoder();
    diag(Severity::Error, "ANA-0010",
         fmt::format("frame {} names unit {} outside the index", decode_index, unit_index));
    return OVT_E_CORRUPT;
  }
  const auto* unit = units->Get(unit_index);
  const auto* span = unit->file_span();
  scratch_.resize(span != nullptr ? span->length() : 0U);
  if (!scratch_.empty()) {
    scratch_.resize(file_.read(span->offset(), scratch_.size(), scratch_.data()));
  }
  if (index().codec() == Codec::AV1) {
    scratch_ = av1_obu_with_size_field(scratch_);
  }
  return push_bytes(scratch_, decode_index, pts, fmt::format("unit {}", unit_index));
}

ovt_status Session::push_bytes(std::span<const uint8_t> bytes, int32_t decode_index, int64_t pts,
                               const std::string& what) {
  const ovt_status st = plugin_.api->push(dec_, bytes.data(), bytes.size(), decode_index, pts);
  if (st == OVT_OK) {
    consecutive_corrupt_ = 0;
    return OVT_OK;
  }
  if (st == OVT_E_CORRUPT) {
    diag(Severity::Warning, "ANA-0002", fmt::format("push failed for {} (frame {})", what, decode_index));
    if (++consecutive_corrupt_ < kMaxConsecutiveCorrupt) {
      return OVT_OK;
    }
    diag(Severity::Error, "ANA-0003",
         fmt::format("{} consecutive push failures at frame {}", consecutive_corrupt_, decode_index));
  }
  destroy_decoder();  // §7.5.4: the plugin is assumed to be in an undefined state
  return st;
}

ovt_status Session::drain(int target, uint32_t stage_mask, Pulled& result, bool keep) {
  for (;;) {
    ovt_Buffer fb{nullptr, 0};
    const ovt_status st = plugin_.api->pull(dec_, stage_mask, &fb);
    if (st != OVT_OK) {
      destroy_decoder();
      return st;
    }
    if (fb.data == nullptr) {
      return OVT_OK;
    }
    flatbuffers::Verifier verifier(fb.data, fb.size);
    if (!ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
      plugin_.api->release(dec_, fb);
      destroy_decoder();
      diag(Severity::Error, "ANA-0009", fmt::format("plugin {} returned an invalid FrameAnalysis", plugin_.id));
      return OVT_E_PLUGIN;
    }
    const auto* fa = ovt::fb::GetFrameAnalysis(fb.data);
    const int idx = fa->frame() != nullptr && fa->frame()->id() != nullptr ? fa->frame()->id()->decode_index() : -1;
    if (const ovt_status rst = route_pulled(*fa, {fb.data, fb.size}, idx, target, stage_mask, result, keep);
        rst != OVT_OK) {
      plugin_.api->release(dec_, fb);
      destroy_decoder();
      return rst;
    }
    if (idx >= 0 && static_cast<std::size_t>(idx) < frame_state_.size()) {
      frame_state_[static_cast<std::size_t>(idx)] = 2;
    }
    plugin_.api->release(dec_, fb);
  }
}

// One pulled picture: the target's record and planes, or a look-ahead / late picture that is kept (#1832) or cached.
ovt_status Session::route_pulled(const ovt::fb::FrameAnalysis& fa, std::span<const uint8_t> bytes, int idx, int target,
                                 uint32_t stage_mask, Pulled& result, bool keep) {
  if (idx == target) {
    result.fb.assign(bytes.begin(), bytes.end());
    result.have = true;
    // The planes are valid only until release(): copy them into the store now (§7.5.3 A4).
    return copy_planes(fa, result);
  }
  if (idx >= 0 && idx < target && options_.cache != nullptr) {
    cache_intermediate(idx, bytes);  // A4: no planes
  }
  // #1832: a picture that comes out after the target was pushed (a late one below it, or one above it) is kept for
  // the request for it.
  return keep && idx >= 0 ? keep_early(fa, bytes, idx, stage_mask) : OVT_OK;
}

ovt_status Session::keep_early(const ovt::fb::FrameAnalysis& fa, std::span<const uint8_t> bytes, int idx,
                               uint32_t stage_mask) {
  if (early_.contains(idx)) {
    return OVT_OK;
  }
  const auto to_cache = [this](int d, std::span<const uint8_t> record) {
    if (options_.cache != nullptr) {
      cache_intermediate(d, record);  // the request for it then hits A1 (§7.5.5)
    }
  };
  if (early_.size() >= kEarlyMaxEntries) {
    // The highest decode indices go: the one that would be requested last.
    const auto last = std::prev(early_.end());
    if (idx > last->first) {
      to_cache(idx, bytes);
      return OVT_OK;
    }
    to_cache(last->first, last->second.pulled.fb);
    early_bytes_ -= std::min(early_bytes_, last->second.bytes);
    early_.erase(last);
  }
  Pulled kept;
  kept.fb.assign(bytes.begin(), bytes.end());
  kept.have = true;
  std::vector<std::shared_ptr<const ovt::model::PlaneBlob>> planes;
  std::size_t held = bytes.size();
  uint32_t mask = stage_mask;
  if (fa.planes() != nullptr && !fa.planes()->empty()) {
    // The planes are held outside the store; they count against the queue's limit before they are copied. Past it the
    // entry keeps its record and loses its planes, so only a request for no stage is served from it.
    std::size_t wanted = 0;
    for (const ovt::fb::PlaneRef* p : *fa.planes()) {
      wanted += static_cast<std::size_t>(p->stride_bytes()) * p->height();
    }
    if (early_bytes_ + held + wanted > kEarlyMaxBytes) {
      mask = 0;
    } else {
      if (const ovt_status cst = copy_planes(fa, kept, &planes); cst != OVT_OK) {
        return cst;
      }
      held += wanted;
    }
  }
  early_.emplace(idx, Carry{idx, mask, held, std::move(kept), std::move(planes)});
  early_bytes_ += held;
  return OVT_OK;
}

ovt_status Session::copy_planes(const ovt::fb::FrameAnalysis& fa, Pulled& result,
                                std::vector<std::shared_ptr<const ovt::model::PlaneBlob>>* hold) {
  result.blob_ids.clear();
  const std::string hash = source_hash_hex(index());
  if (fa.planes() == nullptr || hash.empty()) {
    return OVT_OK;  // nothing to copy, or an index without a source hash: the plugin-local ids stay
  }
  for (const ovt::fb::PlaneRef* p : *fa.planes()) {
    // §6.6.2: the plugin emits the plugin-local form "<decode-index>/<stage>/<plane>"; the host prefixes the source
    // hash and rejects anything else.
    const std::string full = fmt::format("{}/{}", hash, p->blob_id() != nullptr ? p->blob_id()->string_view() : "");
    ovt::model::BlobIdParts parts;
    const bool well_formed = ovt::model::parse_blob_id(full, parts) && parts.kind == ovt::model::BlobKind::Plane &&
                             parts.stage == p->stage() && parts.plane == p->plane();
    const ovt_status st = well_formed ? store_plane(*p, full, hold) : OVT_E_PLUGIN;
    if (st != OVT_OK) {
      diag(Severity::Error, "ANA-0009", fmt::format("plugin {} returned an invalid FrameAnalysis", plugin_.id));
      return st;
    }
    result.blob_ids.push_back(full);
  }
  return OVT_OK;
}

ovt_status Session::store_plane(const ovt::fb::PlaneRef& p, const std::string& full_id,
                                std::vector<std::shared_ptr<const ovt::model::PlaneBlob>>* hold) {
  if (options_.store == nullptr) {
    return OVT_OK;
  }
  const uint8_t* data = nullptr;
  std::size_t size = 0;
  const ovt_status st = plugin_.api->plane(dec_, p.blob_id()->c_str(), &data, &size);
  const std::size_t stride = p.stride_bytes();
  const std::size_t needed =
      p.height() == 0 ? 0 : stride * (p.height() - 1) + static_cast<std::size_t>(p.width()) * p.sample_bytes();
  if (st != OVT_OK) {
    return st == OVT_E_CORRUPT ? OVT_E_PLUGIN : st;
  }
  if ((needed > 0 && data == nullptr) || size < needed) {
    return OVT_E_PLUGIN;  // WI-2.158 step 4: size >= stride × (height − 1) + width × sample_bytes
  }
  ovt::model::PlaneView view;
  view.data = data;
  view.width = p.width();
  view.height = p.height();
  view.stride_bytes = p.stride_bytes();
  view.bit_depth = p.bit_depth();
  view.sample_bytes = p.sample_bytes();
  view.format = sample_format_of(p);
  view.plane = p.plane();
  view.stage = static_cast<uint8_t>(p.stage());
  try {
    if (hold != nullptr) {
      hold->push_back(ovt::model::PlaneBlob::copy_of(full_id, view));  // copies; bad_alloc propagates to frame()
    } else {
      options_.store->put(full_id, view);  // copies; NoMemError propagates to frame()
    }
  } catch (const std::invalid_argument&) {
    return OVT_E_PLUGIN;  // a malformed PlaneRef (check_plane_view)
  }
  return OVT_OK;
}

std::shared_ptr<const ovt::model::PlaneBlob> Session::plane(std::string_view blob_id) const {
  return options_.store != nullptr ? options_.store->get(blob_id) : nullptr;
}

bool Session::restore_plane(uint32_t t, const ovt::fb::PlaneRef& p) const {
  if (p.blob_id() == nullptr) {
    return true;
  }
  const std::string_view blob_id = p.blob_id()->string_view();
  if (options_.store->get(blob_id) != nullptr) {
    return true;  // still resident from the first analysis
  }
  const auto view = options_.cache->lookup_plane(t, p.stage(), p.plane());
  if (!view || view->width != p.width() || view->height != p.height() || view->sample_bytes != p.sample_bytes() ||
      view->plane != p.plane() || view->stage != static_cast<uint8_t>(p.stage())) {
    return false;  // not on disk (or not what the PlaneRef describes): decode again
  }
  try {
    options_.store->put(std::string(blob_id), *view);
  } catch (const std::exception&) {
    return false;  // NoMemError or a malformed id: decode again (and report through that path)
  }
  return true;
}

bool Session::usable_hit(uint32_t t, const std::vector<uint8_t>& fa_bytes, uint32_t stage_mask) const {
  flatbuffers::Verifier verifier(fa_bytes.data(), fa_bytes.size());  // once per hit (reviewer D on #1549)
  if (!ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    return false;
  }
  const ovt::fb::FrameAnalysis& fa = *ovt::fb::GetFrameAnalysis(fa_bytes.data());
  return matches_index(fa, *index().frames()->Get(t)) && restore_planes(t, fa, stage_mask);
}

bool Session::restore_planes(uint32_t t, const ovt::fb::FrameAnalysis& fa, uint32_t stage_mask) const {
  if (fa.planes() == nullptr || options_.store == nullptr) {
    return true;  // nothing to restore, or nowhere to put it (plane() answers nullptr either way)
  }
  return std::ranges::all_of(*fa.planes(), [&](const ovt::fb::PlaneRef* p) {
    return (stage_mask & ovt::model::stage_bit(p->stage())) == 0 || restore_plane(t, *p);
  });
}

// §7.5.3 A1 (#1794): a cache hit returns the cached buffer with its `planes` reduced to the PlaneRefs of the requested
// stages, as a fresh decode of the same request would answer, so PlaneRefs of other stages are dropped (their blobs
// were not restored either, restore_planes); else the answer depended on who stored the record, and `ovt analyze`
// without a plane stage listed another run's planes. Since #1796 the Session delivers every record in canonical form
// (§6.9 V-032), so a hit and a fresh decode of the same request are byte-identical.
void Session::drop_unrequested_planes(uint32_t stage_mask, std::vector<uint8_t>& fb) {
  const auto* fa = ovt::fb::GetFrameAnalysis(fb.data());
  if (fa->planes() == nullptr) {
    return;
  }
  const auto requested = [stage_mask](const ovt::fb::PlaneRef* p) {
    return (stage_mask & ovt::model::stage_bit(p->stage())) != 0;
  };
  if (std::ranges::all_of(*fa->planes(), requested)) {
    return;
  }
  flatbuffers::FlatBufferBuilder fbb(fb.size() + 256);
  FieldOverrides root;
  root.offsets["planes"] = [fa, &requested](flatbuffers::FlatBufferBuilder& b) {
    std::vector<flatbuffers::Offset<flatbuffers::Table>> kept;
    for (const ovt::fb::PlaneRef* p : *fa->planes()) {
      if (requested(p)) {
        kept.emplace_back(copy_table_with(b, model_object("ovt.fb.PlaneRef"), as_table(p), {}));
      }
    }
    return kept.empty() ? 0 : b.CreateVector(kept).o;  // canonical form: no empty vector
  };
  finish_rewrite(fbb, *fa, root, fb);
}

void Session::cache_store(uint32_t t, const std::vector<uint8_t>& fa_bytes, uint32_t stage_mask) const {
  if (options_.cache == nullptr) {
    return;
  }
  std::vector<std::shared_ptr<const ovt::model::PlaneBlob>> blobs;  // keep the views alive across store()
  std::vector<ovt::model::PlaneView> views;
  flatbuffers::Verifier verifier(fa_bytes.data(), fa_bytes.size());
  if (options_.store != nullptr && stage_mask != 0 && ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    const auto* fa = ovt::fb::GetFrameAnalysis(fa_bytes.data());
    if (fa->planes() != nullptr) {
      for (const ovt::fb::PlaneRef* p : *fa->planes()) {
        if (p->blob_id() == nullptr) {
          continue;
        }
        if (auto blob = options_.store->get(p->blob_id()->string_view()); blob != nullptr) {
          views.push_back(blob->view());
          blobs.push_back(std::move(blob));
        }
      }
    }
  }
  options_.cache->store(t, fa_bytes, stage_mask, views);
}

std::optional<ovt::fb::FrameId> Session::ref_slot_frame(const ovt::fb::RefSlot& slot, int t) const {
  const ovt::fb::FrameInfo& f = *index().frames()->Get(static_cast<uint32_t>(t));
  if (index().codec() == Codec::AV1) {
    // §6.3.1: refs[1..7] name LAST..ALTREF; the frame is the one in DPB slot ref_frame_idx[index - 1] before T,
    // i.e. the nearest earlier frame's dpb_after[slot] (§7.5.3 A6). refs[0] is the INTRA placeholder.
    const int s = av1_slot_of(slot, f);
    if (s < 0) {
      return std::nullopt;
    }
    for (int d = t - 1; d >= 0; --d) {
      const auto* dpb = index().frames()->Get(static_cast<uint32_t>(d))->dpb_after();
      if (dpb != nullptr && dpb->size() == kAv1Slots) {
        return frame_id_of(index(), dpb->Get(static_cast<uint32_t>(s)));
      }
    }
    return std::nullopt;
  }
  const ovt::fb::FrameId* ref = h26x_list_entry(slot, f);
  if (ref == nullptr || ref->decode_index() < 0) {
    return std::nullopt;
  }
  return *ref;
}

bool Session::is_rasl_of(int d, int rap) const {
  if (index().codec() != Codec::H265 || d == rap || rap_before_[static_cast<std::size_t>(d)] != rap) {
    return false;
  }
  const auto first_vcl_type = [this](int frame) -> int {
    const auto* f = index().frames()->Get(static_cast<uint32_t>(frame));
    const auto* units = index().units();
    if (f->units() == nullptr || units == nullptr) {
      return -1;
    }
    for (const uint32_t u : *f->units()) {
      if (u < units->size() && units->Get(u)->type() < kH265FirstNonVcl) {
        return units->Get(u)->type();
      }
    }
    return -1;
  };
  if (first_vcl_type(rap) != kH265Cra) {
    return false;
  }
  const int type = first_vcl_type(d);
  return type == kH265RaslN || type == kH265RaslR;
}

// PlaneRef.blob_id in the full §6.6.2 form the planes were stored under (copy_planes).
void Session::rewrite_planes(const ovt::fb::FrameAnalysis& fa, const std::vector<std::string>& blob_ids,
                             FieldOverrides& root) {
  if (fa.planes() == nullptr || blob_ids.empty() || blob_ids.size() != fa.planes()->size()) {
    return;
  }
  root.offsets["planes"] = [&fa, &blob_ids](flatbuffers::FlatBufferBuilder& fbb) {
    std::vector<flatbuffers::Offset<flatbuffers::Table>> planes;
    planes.reserve(blob_ids.size());
    for (uint32_t i = 0; i < fa.planes()->size(); ++i) {
      FieldOverrides ov;
      ov.offsets["blob_id"] = [&id = blob_ids[i]](flatbuffers::FlatBufferBuilder& b) { return b.CreateString(id).o; };
      planes.emplace_back(copy_table_with(fbb, model_object("ovt.fb.PlaneRef"), as_table(fa.planes()->Get(i)), ov));
    }
    return fbb.CreateVector(planes).o;
  };
}

// RefSlot.frame from the host's DPB model where the plugin only gave names / slots (§6.3.1, A6), and its
// display_index from the index where the plugin gave the decode index alone (the hm plugin does; #1599).
void Session::rewrite_refs(const ovt::fb::FrameAnalysis& fa, int t, FieldOverrides& root) const {
  if (fa.refs() == nullptr) {
    return;
  }
  // Decided before anything is built: a copy made and then not used would stay in the buffer as dead bytes (#1796).
  std::vector<std::optional<ovt::fb::FrameId>> ids;
  ids.reserve(fa.refs()->size());
  bool changed = false;
  for (const ovt::fb::RefSlot* slot : *fa.refs()) {
    const bool unset = slot->frame() == nullptr || slot->frame()->decode_index() < 0;
    std::optional<ovt::fb::FrameId> id = unset ? ref_slot_frame(*slot, t) : std::nullopt;
    if (!unset && slot->frame()->display_index() < 0) {
      id = frame_id_of(index(), slot->frame()->decode_index());
    }
    ids.push_back(id);
    changed = changed || ids.back().has_value();
  }
  if (!changed) {
    return;
  }
  root.offsets["refs"] = [&fa, ids = std::move(ids)](flatbuffers::FlatBufferBuilder& fbb) {
    std::vector<flatbuffers::Offset<flatbuffers::Table>> refs;
    refs.reserve(ids.size());
    for (uint32_t i = 0; i < ids.size(); ++i) {
      FieldOverrides ov;
      if (ids[i]) {
        ov.set_struct("frame", *ids[i]);
      }
      refs.emplace_back(copy_table_with(fbb, model_object("ovt.fb.RefSlot"), as_table(fa.refs()->Get(i)), ov));
    }
    return fbb.CreateVector(refs).o;
  };
}

std::vector<uint32_t> Session::carrier_units(const ovt::fb::FrameInfo& f) const {
  std::vector<uint32_t> out;
  const auto* units = index().units();
  if (f.units() == nullptr || units == nullptr) {
    return out;
  }
  for (const uint32_t u : *f.units()) {
    if (u >= units->size()) {
      continue;  // ANA-0010 territory; not a carrier
    }
    const ovt::fb::Unit& unit = *units->Get(u);
    const uint8_t type = unit.type();
    const bool base_layer = unit.layer_id() == 0;  // SHVC / MV-HEVC layers: the base-layer plugins drop them
    bool carrier = false;
    switch (index().codec()) {
      case Codec::H264:
        carrier = base_layer && (type == kH264Slice || type == kH264PartitionA || type == kH264IdrSlice);
        break;
      case Codec::H265:
        carrier = base_layer && type < kH265FirstNonVcl;
        break;
      case Codec::AV1:
        carrier = type == kAv1TileGroup || type == kAv1Frame;
        break;
      default:
        break;
    }
    if (carrier) {
      out.push_back(u);
    }
  }
  return out;
}

namespace {

bool partition_unset(const ovt::fb::PartitionInfo& p) {
  return p.unit_index() == 0 && (p.file_span() == nullptr || p.file_span()->length() == 0);
}

// A partition that is a unit of its own: H.264 Slice, H.265 Slice or SliceSegment, AV1 TileGroup.
bool carrier_partition(bool av1, ovt::fb::PartitionKind k) {
  using Kind = ovt::fb::PartitionKind;
  return av1 ? k == Kind::TileGroup : (k == Kind::Slice || k == Kind::SliceSegment);
}

// A partition the plugin left to the host that is neither a carrier nor a child: a Tile or Substream without a parent.
bool orphan(bool av1, const ovt::fb::PartitionInfo& p) {
  using Kind = ovt::fb::PartitionKind;
  return (p.kind() == Kind::Tile || p.kind() == Kind::Substream) && !carrier_partition(av1, p.kind()) &&
         p.parent() < 0 && partition_unset(p);
}

using Partitions = flatbuffers::Vector<flatbuffers::Offset<ovt::fb::PartitionInfo>>;

// The unit of every partition under the A6 rule (resolved for all, so a child of a partition the plugin set itself
// still inherits): the k-th carrier partition takes the k-th carrier unit, a child its parent's unit, anything else the
// frame's only carrier unit when there is one. The plugin's own unit_index stands.
std::vector<std::optional<uint32_t>> resolve_partition_units(const Partitions& parts, bool av1,
                                                             const std::vector<uint32_t>& carriers) {
  std::vector<std::optional<uint32_t>> resolved(parts.size());
  std::size_t k = 0;
  for (uint32_t p = 0; p < parts.size(); ++p) {
    const auto* part = parts.Get(p);
    if (carrier_partition(av1, part->kind())) {
      resolved[p] = carriers[k++];
    } else if (part->parent() >= 0 && static_cast<uint32_t>(part->parent()) < p) {
      resolved[p] = resolved[static_cast<std::size_t>(part->parent())];
    } else if (carriers.size() == 1) {
      resolved[p] = carriers[0];
    }
    if (part->unit_index() != 0) {
      resolved[p] = part->unit_index();
    }
  }
  return resolved;
}

struct BlockRange {
  uint64_t begin;
  uint64_t end;
  uint32_t partition;
};

struct Placement {
  bool inconsistent = false;  // the carriers and the orphans do not cover the same number of blocks
  uint64_t carrier_blocks = 0;
  uint64_t orphan_blocks = 0;
};

// Tiles and Substreams without a parent in a frame of several carrier units (#1827): the carrier partitions are
// contiguous block ranges in decode order and the orphans contiguous block ranges in tile order, and a slice segment
// either holds whole tiles or lies inside one (H.265 6.3.1), so the running `block_count` sums tell which carrier
// holds an orphan whole; one made of several segments takes the carrier that holds its first block (#1840, second
// ruling). Nothing is placed when the two sums disagree (an inconsistent record) or there are no carrier partitions
// (AV1 tiles over several tile groups go through place_av1_tiles instead, #1827).
Placement place_orphans(const Partitions& parts, bool av1, std::vector<std::optional<uint32_t>>& resolved) {
  std::vector<BlockRange> carriers;
  std::vector<BlockRange> orphans;
  Placement out;
  for (uint32_t p = 0; p < parts.size(); ++p) {
    const auto* part = parts.Get(p);
    if (carrier_partition(av1, part->kind())) {
      carriers.push_back({out.carrier_blocks, out.carrier_blocks + part->block_count(), p});
      out.carrier_blocks += part->block_count();
    } else if (orphan(av1, *part)) {
      orphans.push_back({out.orphan_blocks, out.orphan_blocks + part->block_count(), p});
      out.orphan_blocks += part->block_count();
    }
  }
  if (carriers.empty()) {
    return out;
  }
  out.inconsistent = out.carrier_blocks != out.orphan_blocks;
  if (out.inconsistent) {
    return out;
  }
  for (const BlockRange& o : orphans) {
    auto holder = std::find_if(carriers.begin(), carriers.end(),
                               [&o](const BlockRange& c) { return c.begin <= o.begin && o.end <= c.end; });
    if (holder == carriers.end()) {
      holder = std::find_if(carriers.begin(), carriers.end(),
                            [&o](const BlockRange& c) { return c.begin <= o.begin && o.begin < c.end; });
    }
    if (holder != carriers.end()) {
      resolved[o.partition] = resolved[holder->partition];
    }
  }
  return out;
}

constexpr uint16_t kTileUnset = 65535;  // PartitionInfo.tile_row / tile_col default

// ceil(log2(n)) for n >= 1. AV1 5.9.15 makes TileColsLog2 exactly this of TileCols (and TileRowsLog2 of TileRows), in
// both spacings: with uniform_tile_spacing_flag = 0, TileColsLog2 = tile_log2(1, TileCols), which is ceil(log2) by
// definition; with the flag set, TileColsLog2 = L <= maxLog2TileCols = ceil(log2(min(sbCols, 64))), so 2^(L-1) <
// sbCols, and sizeSb = ceil(sbCols / 2^L) gives TileCols = ceil(sbCols / sizeSb) in (2^(L-1), 2^L], whence
// ceil(log2(TileCols)) = L. So the record's tile grid yields tileBits without the frame header. This relies on the
// plugin writing tile_row / tile_col for every parentless tile (the aom plugin does, map_mi.cpp); one that leaves them
// unset collapses the grid to 1x1, which "do not form their grid" (ANA-0014) reports.
unsigned ceil_log2(uint32_t n) {
  unsigned bits = 0;
  while ((1U << bits) < n) {
    ++bits;
  }
  return bits;
}

// AV1 5.11.1: [tg_start, tg_end] of an OBU_TILE_GROUP unit, from the unit's first bytes (the OBU header with its
// extension byte and obu_size when flagged, then the tile group header), parsed by the syntax library
// (parse_obu_header, parse_tile_group_range: the syntax_av1* fuzz targets cover them). nullopt when the unit cannot be
// read or the header is out of range. 24 bytes hold the longest header: 1 + 1 + 8 (leb128) + 1 + 2 * 12 bits.
// §7.5.3 A6 (#1827): the bytes are read here, not taken from Unit.header, because §7.4.5 keeps VCL headers for the
// first 10 000 frames only.
std::optional<std::pair<uint32_t, uint32_t>> tile_group_range(const ovt::io::RandomAccessFile& file,
                                                              const ovt::fb::Unit& unit, uint32_t cols, uint32_t rows) {
  std::array<uint8_t, 24> buf{};
  const auto* span = unit.file_span();
  if (span == nullptr) {
    return std::nullopt;
  }
  const std::size_t n = file.read(span->offset(), std::min<std::size_t>(buf.size(), span->length()), buf.data());
  if (n == 0) {
    return std::nullopt;
  }
  ovt::syntax::av1::TileInfo ti;
  ti.TileCols = cols;
  ti.TileRows = rows;
  ti.NumTiles = cols * rows;
  ti.TileColsLog2 = static_cast<uint8_t>(ceil_log2(cols));
  ti.TileRowsLog2 = static_cast<uint8_t>(ceil_log2(rows));
  try {
    ovt::BitReader br(buf.data(), n);
    ovt::syntax::SyntaxBuilder b(br);
    (void)ovt::syntax::av1::parse_obu_header(br, b);
    const auto range = ovt::syntax::av1::parse_tile_group_range(br, b, ti);
    return std::make_pair(range.tg_start, range.tg_end);
  } catch (const std::exception&) {
    return std::nullopt;  // truncated unit (BR-0001) or a range outside the frame's tiles (SYN-GEN-0003)
  }
}

// AV1 (#1827): tile k of a frame whose plugin wrote no TileGroup partitions (the aom plugin) is in the OBU_TILE_GROUP
// unit whose header has tg_start <= k <= tg_end; an OBU_FRAME (its tile group follows the frame header, which is not
// parsed here) holds the tiles before the first OBU_TILE_GROUP's tg_start. The tile count and grid come from the
// record's Tile partitions, in tile order. Returns why nothing was placed when the headers and the record disagree.
using TileRanges = std::vector<std::pair<uint32_t, uint32_t>>;

// The tile range of every carrier unit of an AV1 frame, from the tile group headers; an OBU_FRAME (first only) holds
// the tiles before the next group's tg_start. Returns why when a header cannot be read or the units are out of order.
std::variant<TileRanges, std::string> tile_group_ranges(const ovt::io::RandomAccessFile& file,
                                                        const ovt::fb::StreamIndex& index,
                                                        const std::vector<uint32_t>& carriers, uint32_t num,
                                                        uint32_t cols, uint32_t rows) {
  TileRanges ranges(carriers.size());
  for (std::size_t c = 0; c < carriers.size(); ++c) {
    const auto* unit = index.units()->Get(carriers[c]);
    if (unit->type() == kAv1Frame) {
      if (c != 0) {
        return fmt::format("unit {} is an OBU_FRAME after a tile group", carriers[c]);
      }
      continue;  // its range follows from the next tile group's tg_start
    }
    const auto range = tile_group_range(file, *unit, cols, rows);
    if (!range) {
      return fmt::format("the tile group header of unit {} cannot be read", carriers[c]);
    }
    ranges[c] = *range;
  }
  if (index.units()->Get(carriers[0])->type() == kAv1Frame) {
    if (carriers.size() > 1 && ranges[1].first == 0) {
      return fmt::format("unit {} leaves no tile to the OBU_FRAME before it", carriers[1]);
    }
    ranges[0] = {0U, carriers.size() > 1 ? ranges[1].first - 1 : num - 1};
  }
  uint32_t next = 0;
  for (std::size_t c = 0; c < carriers.size(); ++c) {
    if (ranges[c].first != next) {
      return fmt::format("the tile group header of unit {} starts at tile {}, not {}", carriers[c], ranges[c].first,
                         next);
    }
    next = ranges[c].second + 1;
  }
  if (next != num) {
    return fmt::format("its tile group headers cover {} tiles", next);
  }
  return ranges;
}

std::optional<std::string> place_av1_tiles(const ovt::io::RandomAccessFile& file, const ovt::fb::StreamIndex& index,
                                           const Partitions& parts, const std::vector<uint32_t>& carriers,
                                           std::vector<std::optional<uint32_t>>& resolved) {
  std::vector<uint32_t> tiles;
  uint32_t cols = 1;
  uint32_t rows = 1;
  for (uint32_t p = 0; p < parts.size(); ++p) {
    const auto* part = parts.Get(p);
    if (part->kind() == ovt::fb::PartitionKind::Tile && orphan(true, *part)) {
      tiles.push_back(p);
      cols = std::max<uint32_t>(cols, part->tile_col() == kTileUnset ? 1U : part->tile_col() + 1U);
      rows = std::max<uint32_t>(rows, part->tile_row() == kTileUnset ? 1U : part->tile_row() + 1U);
    }
  }
  const auto num = static_cast<uint32_t>(tiles.size());
  if (cols * rows != num) {
    return fmt::format("its {} tile partitions do not form their {}x{} tile grid", num, cols, rows);
  }
  auto ranges = tile_group_ranges(file, index, carriers, num, cols, rows);
  if (const auto* why = std::get_if<std::string>(&ranges)) {
    return *why;
  }
  for (uint32_t k = 0; k < num; ++k) {
    for (std::size_t c = 0; c < carriers.size(); ++c) {
      const auto& range = std::get<TileRanges>(ranges)[c];
      if (range.first <= k && k <= range.second) {
        resolved[tiles[k]] = carriers[c];
      }
    }
  }
  return std::nullopt;
}

}  // namespace

// A6 (#1823): the plugin knows a partition's blocks, the host its bytes (§7.6.1). The k-th carrier partition (in
// `partitions` order) is the frame's k-th carrier unit (a field pair of #1820 is two VCL units with one slice each,
// mapped in order); a Tile or Substream with a parent takes the parent's unit; one without a parent (the aom plugin
// writes tiles only, the de265 plugin tiles beside the slice segments) takes the frame's only carrier unit or, in a
// frame of several, the unit of the carrier partition that holds it whole or, failing that, holds its first block
// (place_orphans); an AV1 tile of a frame without TileGroup partitions the OBU_TILE_GROUP unit whose header names it
// (place_av1_tiles, #1827). Only partitions the plugin left unset (unit_index 0, no file_span) are filled. When the
// record is inconsistent with the index (a lost or repeated unit, a redundant coded slice the decoder dropped, a plugin
// merging slices: the counts differ; or the block sums of carriers and orphans disagree) nothing is filled and
// ANA-0014 says so, in the Session's diagnostics and in the record's (`added`): V-017 then reports the unset
// partitions instead of a wrong mapping being invented.
// Returns the unit to fill into each partition (nullopt: leave it), or an empty vector when nothing changes.
std::vector<std::optional<uint32_t>> Session::partition_fill(const ovt::fb::FrameAnalysis& fa, int t,
                                                             std::vector<HostDiagnostic>& added) {
  const auto* parts = fa.partitions();
  const bool av1 = index().codec() == Codec::AV1;
  const std::vector<uint32_t> carriers = carrier_units(*index().frames()->Get(static_cast<uint32_t>(t)));
  const auto warn = [this, &added](std::string message) {
    added.push_back({Severity::Warning, "ANA-0014", message});
    diag(Severity::Warning, "ANA-0014", std::move(message));
  };
  std::size_t carrier_parts = 0;
  std::size_t orphans = 0;
  for (const auto* p : *parts) {
    carrier_parts += carrier_partition(av1, p->kind()) ? 1U : 0U;
    orphans += orphan(av1, *p) ? 1U : 0U;
  }
  if (carrier_parts != 0 && carrier_parts != carriers.size()) {
    warn(
        fmt::format("frame {} has {} {} partitions but {} {} units (a lost, repeated or redundant unit, or merged "
                    "slices); partition units left unfilled",
                    t, carrier_parts, av1 ? "tile group" : "slice", carriers.size(), av1 ? "tile group" : "VCL"));
    return {};
  }
  std::vector<std::optional<uint32_t>> resolved = resolve_partition_units(*parts, av1, carriers);
  if (av1 && carrier_parts == 0 && orphans > 0 && carriers.size() > 1) {
    // #1827: tiles over several tile groups, placed from the tile group headers (no TileGroup partitions to go by).
    if (const auto why = place_av1_tiles(file_, index(), *parts, carriers, resolved)) {
      warn(fmt::format("frame {} has {} tile partitions but {}; partition units left unfilled", t, orphans, *why));
      return {};
    }
  } else if (orphans > 0 && carriers.size() != 1) {
    const Placement placed = place_orphans(*parts, av1, resolved);
    if (placed.inconsistent) {
      warn(
          fmt::format("frame {} has {} tile partitions covering {} blocks but its {} carrier partitions cover {}; "
                      "partition units left unfilled",
                      t, orphans, placed.orphan_blocks, carrier_parts, placed.carrier_blocks));
      return {};
    }
  }
  std::vector<std::optional<uint32_t>> fill(parts->size());
  bool changed = false;
  for (uint32_t p = 0; p < parts->size(); ++p) {
    if (partition_unset(*parts->Get(p)) && resolved[p]) {
      fill[p] = resolved[p];
      changed = true;
    }
  }
  return changed ? fill : std::vector<std::optional<uint32_t>>{};
}

// file_span is the carrier's Unit.file_span (§6.2: "PartitionInfo.file_span for a slice is the slice NAL's
// Unit.file_span"; #1825); a tile's bytes inside its unit are not known here and stay empty.
void Session::rewrite_partitions(const ovt::fb::FrameAnalysis& fa, int t, FieldOverrides& root,
                                 std::vector<HostDiagnostic>& added) {
  const auto* parts = fa.partitions();
  if (is_empty(parts)) {
    return;
  }
  std::vector<std::optional<uint32_t>> fill = partition_fill(fa, t, added);
  if (fill.empty()) {
    return;
  }
  const bool av1 = index().codec() == Codec::AV1;
  root.offsets["partitions"] = [this, parts, fill = std::move(fill), av1](flatbuffers::FlatBufferBuilder& b) {
    std::vector<flatbuffers::Offset<flatbuffers::Table>> out;
    out.reserve(parts->size());
    for (uint32_t p = 0; p < parts->size(); ++p) {
      const auto* part = parts->Get(p);
      FieldOverrides ov;
      if (fill[p]) {
        ov.scalars["unit_index"] = *fill[p];
        const auto* span = carrier_partition(av1, part->kind()) ? index().units()->Get(*fill[p])->file_span() : nullptr;
        if (span != nullptr) {
          ov.set_struct("file_span", *span);
        }
      }
      out.emplace_back(copy_table_with(b, model_object("ovt.fb.PartitionInfo"), as_table(part), ov));
    }
    return b.CreateVector(out).o;
  };
}

// ANA-0015 (§7.9.5, #1841): the plugin's non-zero layer or temporal id disagrees with the index; the plugin's
// values are kept. In the record's diagnostics (`added`) and in the Session's.
void Session::note_layer_disagreement(const ovt::fb::FrameAnalysis& fa, const ovt::fb::FrameInfo& f, int t,
                                      std::vector<HostDiagnostic>& added) {
  const ovt::fb::FrameInfo& plugin = *fa.frame();
  if (!layer_labels(plugin, f).disagree) {
    return;
  }
  std::string message =
      fmt::format("frame {}: plugin {} reports layer {} temporal {}, the index {}/{}; the plugin's values are kept", t,
                  plugin_.id, plugin.layer_id(), plugin.temporal_id(), f.layer_id(), f.temporal_id());
  added.push_back({Severity::Warning, "ANA-0015", message});
  diag(Severity::Warning, "ANA-0015", std::move(message));
}

// A1: a record cached before the fill (or by a plugin that left the labels 0) receives the same A6 fill as a fresh
// decode, so a hit and a decode deliver the same bytes (#1841).
void Session::repair_layer_labels(int t, std::vector<uint8_t>& fb) {
  const auto* fa = ovt::fb::GetFrameAnalysis(fb.data());
  if (fa->frame() == nullptr) {
    return;
  }
  const ovt::fb::FrameInfo& f = *index().frames()->Get(static_cast<uint32_t>(t));
  const LayerLabels labels = layer_labels(*fa->frame(), f);
  const bool has_note =
      fa->diagnostics() != nullptr &&
      std::any_of(fa->diagnostics()->begin(), fa->diagnostics()->end(),
                  [](const ovt::fb::Diagnostic* d) { return d->code() != nullptr && d->code()->str() == "ANA-0015"; });
  const bool add_note = labels.disagree && !has_note;
  if (!labels.fill_layer && !labels.fill_temporal && !add_note) {
    return;
  }
  FieldOverrides root;
  root.offsets["frame"] = [fa, &f, t](flatbuffers::FlatBufferBuilder& b) {
    return rebuild_frame_info(b, *fa->frame(), f, t);
  };
  std::vector<HostDiagnostic> added;
  if (add_note) {
    note_layer_disagreement(*fa, f, t, added);
  }
  append_diagnostics(*fa, added, root);
  flatbuffers::FlatBufferBuilder fbb(fb.size() + 256);
  std::vector<uint8_t> filled;
  finish_rewrite(fbb, *fa, root, filled);
  fb = std::move(filled);
}

// A1 (#1925): a record cached while the index had no ref_state (every index built before #1599) has its L0[i] / L1[i]
// slots at (-1, -1); an I4b rebuild of index.fb keeps frames/, so the slots are resolved here, from the index the
// hit is served against, with the same rewrite A6 applies to a fresh decode. A resolved slot is never touched, so
// the fill is idempotent and a hit equals a fresh decode.
void Session::repair_refs(int t, std::vector<uint8_t>& fb) const {
  const auto* fa = ovt::fb::GetFrameAnalysis(fb.data());
  FieldOverrides root;
  rewrite_refs(*fa, t, root);
  if (root.offsets.empty()) {
    return;  // every slot resolved, or nothing to resolve it from
  }
  flatbuffers::FlatBufferBuilder fbb(fb.size() + 256);
  std::vector<uint8_t> filled;
  finish_rewrite(fbb, *fa, root, filled);
  fb = std::move(filled);
}

void Session::repair_partitions(int t, uint32_t stage_mask, uint32_t stored_mask, std::vector<uint8_t>& fb) {
  const auto* fa = ovt::fb::GetFrameAnalysis(fb.data());
  if (fa->frame() != nullptr && fa->frame()->show_existing_of() >= 0) {
    return;  // #1840: the hidden frame's partitions, filled when that frame was analysed; nothing to repair
  }
  if (is_empty(fa->partitions()) || std::none_of(fa->partitions()->begin(), fa->partitions()->end(),
                                                 [](const ovt::fb::PartitionInfo* p) { return partition_unset(*p); })) {
    return;
  }
  FieldOverrides root;
  std::vector<HostDiagnostic> added;  // an ANA-0014 of a record from before the fill: in the Session's list only
  rewrite_partitions(*fa, t, root, added);
  if (root.offsets.empty()) {
    return;  // nothing to fill, or an inconsistent record (ANA-0014 reported)
  }
  flatbuffers::FlatBufferBuilder fbb(fb.size() + 256);
  std::vector<uint8_t> filled;
  finish_rewrite(fbb, *fa, root, filled);
  fb = std::move(filled);
  if ((stage_mask & stored_mask) == stored_mask) {
    cache_store(static_cast<uint32_t>(t), fb, stored_mask);  // every stored plane is in the store again
  }
}

ovt_status Session::post_process(int t, uint32_t stage_mask, Pulled& result) {
  std::vector<uint8_t>& fb = result.fb;
  const auto* fa = ovt::fb::GetFrameAnalysis(fb.data());
  if (fa->frame() == nullptr || fa->frame()->id() == nullptr || fa->frame()->id()->decode_index() != t) {
    destroy_decoder();
    diag(Severity::Error, "ANA-0009", fmt::format("plugin {} returned the wrong frame for {}", plugin_.id, t));
    return OVT_E_PLUGIN;
  }
  rewrite_delivered(t, stage_mask, result.blob_ids, fb);
  return OVT_OK;
}

// §7.5.3 A4 / §7.5.5 (#1298): an intermediate frame is stored in the form A6 delivers, never as the plugin returned
// it (a raw record served from a later A1 hit lacked the index identity, qp_hist and RefSlot.frame, so a frame's
// bytes depended on what had been decoded before), and an A4 store never replaces a record the cache already holds,
// in particular one a target stored with its planes.
void Session::cache_intermediate(int idx, std::span<const uint8_t> plugin_bytes) noexcept {
  try {
    if (options_.cache->lookup(static_cast<uint32_t>(idx))) {
      return;
    }
    std::vector<uint8_t> fb(plugin_bytes.begin(), plugin_bytes.end());
    rewrite_delivered(idx, 0, {}, fb);  // no stage requested: no ANA-0001
    options_.cache->store(static_cast<uint32_t>(idx), fb, 0, {});
  } catch (const std::exception&) {
    // std::bad_alloc while copying or rewriting: the frame is simply not cached (the plugin buffer is released by
    // the caller either way)
  }
}

void Session::rewrite_delivered(int t, uint32_t stage_mask, const std::vector<std::string>& blob_ids,
                                std::vector<uint8_t>& fb) {
  const auto* fa = ovt::fb::GetFrameAnalysis(fb.data());
  flatbuffers::FlatBufferBuilder fbb(fb.size() + 1024);
  FieldOverrides root;
  const ovt::fb::FrameInfo& f = *index().frames()->Get(static_cast<uint32_t>(t));
  root.offsets["frame"] = [fa, &f, t](flatbuffers::FlatBufferBuilder& b) {
    return rebuild_frame_info(b, *fa->frame(), f, t);
  };
  rewrite_planes(*fa, blob_ids, root);
  rewrite_refs(*fa, t, root);
  std::vector<HostDiagnostic> added;  // host diagnostics appended to the record's diagnostics[] (ANA-0014, ANA-0001)
  rewrite_partitions(*fa, t, root, added);
  note_layer_disagreement(*fa, f, t, added);
  std::vector<uint32_t> qp_hist;
  if (is_empty(fa->qp_hist()) && fa->grid() != nullptr && !is_empty(fa->grid()->qp())) {
    qp_hist = qp_hist_of(*fa->grid()->qp(), index().codec() == Codec::AV1);
    root.offsets["qp_hist"] = [&qp_hist](flatbuffers::FlatBufferBuilder& b) { return b.CreateVector(qp_hist).o; };
  }
  // ANA-0001 for requested stages the plugin did not deliver (§7.5.3).
  for (unsigned stage = 0; stage < 32; ++stage) {
    const bool delivered = fa->planes() != nullptr &&
                           std::any_of(fa->planes()->begin(), fa->planes()->end(), [stage](const ovt::fb::PlaneRef* p) {
                             return static_cast<unsigned>(p->stage()) == stage;
                           });
    if ((stage_mask & (1U << stage)) == 0 || delivered) {
      continue;
    }
    added.push_back({Severity::Info, "ANA-0001",
                     fmt::format("stage {} not available from plugin {}", stage_name(stage), plugin_.id)});
    diagnostics_.push_back(added.back());
  }
  append_diagnostics(*fa, added, root);
  finish_rewrite(fbb, *fa, root, fb);
}

}  // namespace ovt::analysis

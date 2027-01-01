// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt::analysis::Session: the GOP-local analysis driver behind one ovt_Analysis handle (chapter 7 §7.5.2–§7.5.4,
// WI-2.151). Internal to libovt-core; the C entry points of §12.3.10 are core/src/api/analysis_api.cpp (WI-2.151b),
// which also owns the stream's PictureStore the plane path copies into.
//
// SPEC-ASSUMPTION(#253): the Session reads the StreamIndex FlatBuffer (ovt.fb.StreamIndex) and the stream's file
// instead of the index module's C++ objects, so the ActiveSets snapshot at R is derived from
// StreamIndex.parameter_sets; the cache is reached through the SessionCache seam that WI-2.152 fills with
// FrameCache; host diagnostics use the codes ANA-0002..ANA-0010 proposed in the issue.

#ifndef OVT_SRC_ANALYSIS_SESSION_HPP
#define OVT_SRC_ANALYSIS_SESSION_HPP

#include <flatbuffers/flatbuffers.h>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "fb_rewrite.hpp"
#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/model/picture_store.hpp"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::analysis {

// A diagnostic raised by the host while serving one frame() call (§7.9.5 codes).
struct HostDiagnostic {
  ovt::fb::Severity severity = ovt::fb::Severity::Info;
  std::string code;
  std::string message;
};

// What SessionCache::lookup returns: a FrameAnalysis buffer (not size-prefixed) and the PlaneStage bits whose
// planes the cache also holds for that frame.
struct CachedAnalysis {
  std::vector<uint8_t> frame_analysis;
  uint32_t stage_mask = 0;
};

// The cache seam of §7.5.5. The key's source hash and plugin id/version are fixed per Session, so only the decode
// index varies; SessionFrameCache (analysis_cache.hpp, WI-2.152) implements it over FrameCache. Implementations never
// throw: a failure is a miss (lookup, lookup_plane) or a logged no-op (store).
class SessionCache {
 public:
  SessionCache() = default;
  SessionCache(const SessionCache&) = delete;
  SessionCache& operator=(const SessionCache&) = delete;
  SessionCache(SessionCache&&) = delete;
  SessionCache& operator=(SessionCache&&) = delete;
  virtual ~SessionCache() = default;
  virtual std::optional<CachedAnalysis> lookup(uint32_t decode_index) noexcept = 0;
  // One cached plane of a frame (§6.7.3 I6). The view's memory belongs to the cache and stays valid until the next
  // lookup_plane() or store() call; the Session copies it into the PictureStore at once.
  virtual std::optional<ovt::model::PlaneView> lookup_plane(uint32_t decode_index, ovt::fb::PlaneStage stage,
                                                            uint8_t plane) noexcept = 0;
  // `planes` are the views of the frame's planes as the PictureStore holds them (empty for intermediate frames and
  // when the Session has no store); each carries its stage and plane.
  virtual void store(uint32_t decode_index, std::span<const uint8_t> frame_analysis, uint32_t stage_mask,
                     std::span<const ovt::model::PlaneView> planes) noexcept = 0;
};

struct SessionOptions {
  std::vector<uint8_t> codec_private;  // avcC/hvcC/av1C from the container; empty for elementary streams
  std::string codec_private_fourcc;    // "avcC", "hvcC" or "av1C": names the record in ANA-0013
  // Annex B tracks (WI-4.215 step 4, #1060): the parameter-set NAL units (no start code) the stream's extradata
  // carries; pushed before the first slice of every decoder start unless the index holds the same bytes (§7.5.3 A3).
  std::vector<std::vector<uint8_t>> parameter_sets;
  int threads = 0;                // 0 = min(4, hardware threads) (2 on Android), §7.5.3 A3
  SessionCache* cache = nullptr;  // not owned; nullptr = no caching (--no-cache)
  // Not owned; receives the target frame's planes under their §6.6.2 blob ids (§7.5.3 A4 "copied into the Picture
  // store"). nullptr: PlaneRef.blob_id is still rewritten to the full form but no plane bytes are kept.
  ovt::model::PictureStore* store = nullptr;
};

struct FrameRequest {
  // Decode from the RAP before rap_before(T) (§7.5.3 A4 `force_rap`): the GUI's "decode from previous RAP" for a
  // RASL picture after a CRA.
  bool from_previous_rap = false;
};

class Session {
 public:
  // `stream_index` is a StreamIndex FlatBuffer (not size-prefixed), copied here; `file` and `plugin` must outlive
  // the Session. Throws std::invalid_argument when the index fails verification or names no codec.
  Session(const ovt::io::RandomAccessFile& file, std::span<const uint8_t> stream_index, const LoadedPlugin& plugin,
          SessionOptions options);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  Session(Session&&) = delete;
  Session& operator=(Session&&) = delete;

  // §7.5.3: the FrameAnalysis of decode index T in `out` (a finished, not size-prefixed buffer). Not thread-safe;
  // one job at a time (§7.5.4). `cancel` may be null. Diagnostics of the call are in diagnostics().
  ovt_status frame(int decode_index, uint32_t plane_stage_mask, const ovt::jobs::Cancel* cancel,
                   std::vector<uint8_t>& out, FrameRequest request = {});

  // §7.5.2 plane(): the plane blob `blob_id` (full §6.6.2 form) if it is resident in the store; nullptr when the
  // Session has no store or the blob was never stored or has been evicted.
  [[nodiscard]] std::shared_ptr<const ovt::model::PlaneBlob> plane(std::string_view blob_id) const;

  // Diagnostics raised by the last frame() call, in order.
  [[nodiscard]] const std::vector<HostDiagnostic>& diagnostics() const noexcept { return diagnostics_; }

  // Decoder state, for the tests.
  [[nodiscard]] bool has_decoder() const noexcept { return dec_ != nullptr; }
  [[nodiscard]] int last_decoded() const noexcept { return last_decoded_; }

 private:
  struct Pulled {
    std::vector<uint8_t> fb;            // the target's FrameAnalysis bytes, copied before release()
    std::vector<std::string> blob_ids;  // full §6.6.2 id of planes[i], copied into the store before release()
    bool have = false;
    // §7.5.3 A5 (#1839): the index's FrameInfo for a frame the decoder does not output, not a plugin record. It is
    // post-processed and cached with stage mask 0: it has no planes, and no ANA-0001 is raised for it.
    bool not_output = false;
  };
  // #1831 (#1815 for one field): a picture the decoder output while A4 looked ahead for the target, above the target's
  // decode index. Its planes are held here, outside the store, so the plane LRU can neither evict them before the
  // request for it nor give up another frame's slot for them early.
  struct Carry {
    int index = -1;
    uint32_t stage_mask = 0;
    std::size_t bytes = 0;  // the record and the held planes, for the queue's limit
    Pulled pulled;
    std::vector<std::shared_ptr<const ovt::model::PlaneBlob>> planes;
  };

  ovt_status frame_impl(int t, uint32_t stage_mask, const ovt::jobs::Cancel* cancel, std::vector<uint8_t>& out,
                        FrameRequest request);
  ovt_status decode_target(int t, uint32_t stage_mask, const ovt::jobs::Cancel* cancel, std::vector<uint8_t>& out,
                           FrameRequest request);
  // A4 over rap..t, and on to `through` (> t) only while the target has not come out (#1811, #1831).
  ovt_status decode_range(int rap, int t, int through, uint32_t stage_mask, const ovt::jobs::Cancel* cancel,
                          Pulled& result);
  /// #1831: the last frame A4 may push to get frame t out of a decoder with output delay: t for a frame the index
  /// marks not shown or an unpaired field; else the last frame of t's GOP within kMaxLookahead frames of t.
  [[nodiscard]] int lookahead_bound(int t, int rap) const;
  /// Frame d is the second field of the complementary field pair that starts at d - 1 (one picture with it).
  [[nodiscard]] bool second_field_of_previous(int d) const;
  /// #1815: frame t is an H.264 field that pairs with neither neighbour (its own display_index).
  [[nodiscard]] bool unpaired_field(int t) const;
  // A3 (#1831): frame t from the early queue when an entry for it was kept by a decoder run from rap r and covers
  // stage_mask; false otherwise. The entry is consumed, and so is every entry below t either way (a request moves on).
  bool take_early(int t, int r, uint32_t stage_mask, std::vector<uint8_t>& out, ovt_status* st);
  // #1832: the queue's entries go to the cache as intermediates when `to_cache`, then it is emptied.
  void clear_early(bool to_cache) noexcept;
  // #1832: the host diagnostics raised while a look-ahead frame d was pushed, appended to the call that delivers d.
  void deliver_look_diags(int d);
  // A4 (#1831): keep the record of an output picture above the target for the request for it; dropped without a
  // trace (a re-decode later) when the queue is full. May throw ovt::model::NoMemError like copy_planes.
  ovt_status push_and_drain(int d, int t, uint32_t stage_mask, Pulled& result);
  ovt_status route_pulled(const ovt::fb::FrameAnalysis& fa, std::span<const uint8_t> bytes, int idx, int target,
                          uint32_t stage_mask, Pulled& result, bool keep);
  ovt_status keep_early(const ovt::fb::FrameAnalysis& fa, std::span<const uint8_t> bytes, int idx, uint32_t stage_mask);
  // A5: flush, drain again, destroy the decoder. When frame t still did not come out: the index's FrameInfo with Info
  // ANA-0011 if the index marks t not shown (#1839), else OVT_E_CORRUPT with ANA-0004.
  ovt_status flush_for(int t, uint32_t stage_mask, Pulled& result);
  // A5 (#1839): a record of frame t that holds only the index's FrameInfo (no blocks, no planes) and ANA-0011 with
  // `message` in its diagnostics[].
  [[nodiscard]] Pulled not_output_record(int t, const std::string& message) const;
  [[nodiscard]] int rap_for(int t, bool from_previous_rap) const;
  /// WI-4.111: an H.264 frame of an SVC enhancement layer or MVC non-base view (layer_id > 0), which is never pushed
  /// to the plugin and is not a random access point for the base layer.
  // #1538: true when this plugin cannot decode a tool the stream uses (DEC-PLAY-0004, reported once per session).
  bool refuses_tool();
  [[nodiscard]] bool enhancement_layer(uint32_t d) const;
  ovt_status create_decoder(int rap, uint32_t stage_mask);
  // `keep_early`: the end-of-GOP flush of A5 keeps the queue, which the decoder's output filled, for the requests
  // after.
  void destroy_decoder(bool keep_early = false) noexcept;
  ovt_status feed_parameter_sets(int rap);
  // Every unit of frame d, in index order (A4).
  ovt_status push_frame(int d);
  ovt_status push_unit(uint32_t unit_index, int32_t decode_index, int64_t pts);
  // Hands `bytes` to the plugin's push() with the §7.5.4 handling of a failure; `what` names the unit in diagnostics.
  ovt_status push_bytes(std::span<const uint8_t> bytes, int32_t decode_index, int64_t pts, const std::string& what);
  ovt_status drain(int target, uint32_t stage_mask, Pulled& result, bool keep = false);
  // A4: copies the planes of the target's FrameAnalysis `fa` (still owned by the plugin) into the store under
  // their full blob ids, which it appends to `result.blob_ids`. Throws ovt::model::NoMemError.
  // `hold` != nullptr: the planes are copied into it instead of the store (the #1815 carry).
  ovt_status copy_planes(const ovt::fb::FrameAnalysis& fa, Pulled& result,
                         std::vector<std::shared_ptr<const ovt::model::PlaneBlob>>* hold = nullptr);
  // One plane of copy_planes: read through api->plane and put into the store under `full_id` (no-op without a
  // store). OVT_E_PLUGIN when the plugin's answer does not match the PlaneRef.
  ovt_status store_plane(const ovt::fb::PlaneRef& p, const std::string& full_id,
                         std::vector<std::shared_ptr<const ovt::model::PlaneBlob>>* hold);
  static void rewrite_planes(const ovt::fb::FrameAnalysis& fa, const std::vector<std::string>& blob_ids,
                             detail::FieldOverrides& root);
  void rewrite_refs(const ovt::fb::FrameAnalysis& fa, int t, detail::FieldOverrides& root) const;
  // A6 (#1823): PartitionInfo.unit_index and file_span from the frame's units where the plugin left them unset; a
  // count mismatch fills nothing and raises ANA-0014.
  void rewrite_partitions(const ovt::fb::FrameAnalysis& fa, int t, detail::FieldOverrides& root,
                          std::vector<HostDiagnostic>& added);
  // The unit each partition of `fa` (frame `t`, partitions non-empty) receives, nullopt where it keeps its own;
  // empty when nothing is to be filled (all set, or a count mismatch, which raises ANA-0014).
  [[nodiscard]] std::vector<std::optional<uint32_t>> partition_fill(const ovt::fb::FrameAnalysis& fa, int t,
                                                                    std::vector<HostDiagnostic>& added);
  // The units of frame `f` that carry slice or tile data (H.264 slice NAL units 1, 2 and 5, H.265 VCL NAL units,
  // both of the base layer only; AV1 OBU_TILE_GROUP and OBU_FRAME), in frame.units order.
  [[nodiscard]] std::vector<uint32_t> carrier_units(const ovt::fb::FrameInfo& f) const;
  // A1 (#1823): a cached record whose partitions still lack their units (cached before the host filled them) is
  // filled in place and, when every stored stage was restored (`stage_mask` covers `stored_mask`), stored again.
  void note_layer_disagreement(const ovt::fb::FrameAnalysis& fa, const ovt::fb::FrameInfo& f, int t,
                               std::vector<HostDiagnostic>& added);
  void repair_layer_labels(int t, std::vector<uint8_t>& fb);
  // A1 (#1925): a cached record whose reference slots are unresolved is resolved from the index's ref_state in place.
  void repair_refs(int t, std::vector<uint8_t>& fb) const;
  void repair_partitions(int t, uint32_t stage_mask, uint32_t stored_mask, std::vector<uint8_t>& fb);
  [[nodiscard]] bool is_rasl_of(int d, int rap) const;
  // A1 on a cache hit: the record verifies (checked once here), matches the index's frame (#1539) and has its planes.
  [[nodiscard]] bool usable_hit(uint32_t t, const std::vector<uint8_t>& fa, uint32_t stage_mask) const;
  // A1 on a cache hit: every plane of `fa` whose stage is in `stage_mask` is in the store, or is fetched from the
  // cache into it. false (treat the hit as a miss) when one cannot be had. `fa` has been verified by the caller.
  [[nodiscard]] bool restore_planes(uint32_t t, const ovt::fb::FrameAnalysis& fa, uint32_t stage_mask) const;
  // One plane of restore_planes(): true when it is resident or was copied from the cache into the store.
  [[nodiscard]] bool restore_plane(uint32_t t, const ovt::fb::PlaneRef& p) const;
  // §7.5.3 A1 on a cache hit (#1792, #1794): `fb` loses the PlaneRefs of stages `stage_mask` did not ask
  // for, so that a record is served as a fresh decode would deliver it, whatever stages the run that stored it asked.
  static void drop_unrequested_planes(uint32_t stage_mask, std::vector<uint8_t>& fb);
  // A4/A6: `fa` (the finished buffer of frame `t`) and, when the store holds them, the planes it names go to the
  // cache. A no-op without a cache.
  void cache_store(uint32_t t, const std::vector<uint8_t>& fa, uint32_t stage_mask) const;
  ovt_status post_process(int t, uint32_t stage_mask, Pulled& result);
  // A6 on the verified FrameAnalysis `fb` of frame `t`, in place: identity and FrameInfo fill from the index, plane
  // blob ids, RefSlot.frame, qp_hist; and, when `stage_mask` names stages the plugin did not deliver, ANA-0001.
  void rewrite_delivered(int t, uint32_t stage_mask, const std::vector<std::string>& blob_ids,
                         std::vector<uint8_t>& fb);
  // A4: the cache record of an intermediate frame `idx` (verified plugin bytes, still owned by the plugin), in the
  // form A6 delivers, unless the cache already holds one for `idx` (#1298). A failure only skips the store.
  void cache_intermediate(int idx, std::span<const uint8_t> plugin_bytes) noexcept;
  // A6: RefSlot.frame from the index's reference lists / slot state when the plugin only gave names (§6.3.1).
  [[nodiscard]] std::optional<ovt::fb::FrameId> ref_slot_frame(const ovt::fb::RefSlot& slot, int t) const;
  void diag(ovt::fb::Severity severity, std::string code, std::string message);
  [[nodiscard]] const ovt::fb::StreamIndex& index() const noexcept { return *index_; }

  const ovt::io::RandomAccessFile& file_;
  std::vector<uint8_t> index_bytes_;
  const ovt::fb::StreamIndex* index_ = nullptr;
  const LoadedPlugin& plugin_;
  SessionOptions options_;
  std::vector<int> rap_before_;  // §7.4.2 S11

  ovt_AnalysisDecoder* dec_ = nullptr;  // current decoder instance, or null
  int last_decoded_ = -1;               // last decode index whose units were all pushed to dec_
  int current_rap_ = -1;                // RAP the current decoder instance started from
  int consecutive_corrupt_ = 0;
  // #1831 (§7.5.3 A3-A5): the early queue, by decode index, kept by the decoder run from `early_rap_`, and the bytes it
  // holds (records and held planes). Cleared with the decoder, except by the end-of-GOP flush.
  std::map<int, Carry> early_;
  int early_rap_ = -1;
  std::size_t early_bytes_ = 0;
  // Per frame of the live decoder run: 0 not pushed, 1 pushed and not yet output, 2 output (kept, used or dropped).
  std::vector<uint8_t> frame_state_;
  // #1832: host diagnostics of look-ahead frames by decode index (diag_for_ >= 0 routes diag() there), the failure
  // flag of the look-ahead of one decode_range() call.
  std::map<int, std::vector<HostDiagnostic>> look_diags_;
  int diag_for_ = -1;
  bool look_failed_ = false;
  std::vector<HostDiagnostic> diagnostics_;
  std::vector<uint8_t> scratch_;  // unit bytes being pushed
  bool record_rejected_ = false;  // create() rejected options_.codec_private: later decoder starts skip it (ANA-0013)
  std::optional<std::string> unsupported_tool_;  // DEC-PLAY-0004 (#1538): checked on the first decode; empty: none
};

// The parameter-set units a decoder starting at the unit `first_unit` needs (SPEC-ASSUMPTION(#253): the last one per
// (type, id) before that unit; AV1: sequence headers only), as unit indices in stream order (WI-2.171c shares it).
[[nodiscard]] std::vector<uint32_t> parameter_set_units_before(const ovt::fb::StreamIndex& index, uint32_t first_unit,
                                                               const ovt::io::RandomAccessFile& file);

// Rewrites one AV1 OBU without obu_has_size_field (Annex B) to the Section 5 form with obu_size (§7.5.3 A4);
// returns the input unchanged when the field is already present. Exposed for the tests.
[[nodiscard]] std::vector<uint8_t> av1_obu_with_size_field(std::span<const uint8_t> obu);

}  // namespace ovt::analysis

#endif  // OVT_SRC_ANALYSIS_SESSION_HPP

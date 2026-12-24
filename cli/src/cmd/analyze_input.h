// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The parts of `ovt analyze` (chapter 12 §12.2.8) that WI-2.521b adds and that need no analysis handle: the §6.9
// validation of one record (`--validate`, over ovt_validate_frame_analysis), the stored inputs `--validate` accepts
// instead of a stream (a `.fa`/`.fa.zst` record, an `fb` stream, a cache entry or a directory of records), and the
// `--yuview-types` names of chapter 06 §6.8.2.
#ifndef OVT_CLI_CMD_ANALYZE_INPUT_H
#define OVT_CLI_CMD_ANALYZE_INPUT_H

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "cmd/dump_diff.h"  // DiffLoadError
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

// The §6.9 findings of one FrameAnalysis record, as the Diagnostic tables to append to its `diagnostics[]`.
struct Validation {
  ovt_status status = OVT_OK;  // of the validator call itself; the findings are empty when it is not OVT_OK
  std::vector<std::unique_ptr<fb::DiagnosticT>> found;
  bool error = false;  // a finding of severity Error or Fatal (exit 5, §12.2.8)
};

// Runs ovt_validate_frame_analysis on `record` (plain or size-prefixed). `expected_hash` is null or 32 bytes.
[[nodiscard]] Validation validate_record(std::span<const std::uint8_t> record, const std::uint8_t* expected_hash);

// True when `path` is one of the stored inputs of `--validate`: a directory, or a file whose bytes begin with the
// zstd magic or the `fb` stream magic or are a FrameAnalysis record. Anything else is opened as a stream.
[[nodiscard]] bool is_stored_input(const std::string& path);

struct StoredInput {
  std::vector<std::vector<std::uint8_t>> records;  // plain when they verify (else as read); in decode order
  std::vector<std::uint8_t> index;                 // the cache entry's StreamIndex (plain), empty when there is none
  std::optional<std::array<std::uint8_t, 32>> source_hash;  // the expected source hash, when one is known (#1401 7)
  std::vector<std::string> bad_members;  // `*.fa`/`*.fa.zst` members of a directory that are not records (exit 4)
};

// Loads a stored input. A file holds one record (any form `ovt dump --diff` reads) or an `fb` stream of them; a
// directory is a cache entry (`frames/*.fa.zst`, `index.fb`, `meta.json`; file-name order is decode order), its
// `frames/` directory or any directory of `*.fa` and `*.fa.zst` files (ordered by FrameInfo.decode_index). An error
// is fatal (unreadable input, broken stream framing, two records with one decode index); zero records is the
// caller's CLI-0009.
[[nodiscard]] std::optional<DiffLoadError> load_stored_input(const std::string& path, StoredInput& out);

// The codec of a record by the validator's rule: blocks[1].kind, else filter_params_type, else
// frame.ref_state_type. Unknown when none decides it; verified is false for a buffer that does not verify.
struct RecordCodec {
  bool verified = false;
  bool has_blocks = false;  // blocks[0..1] present, as write_aom_inspect_json needs
  fb::Codec codec = fb::Codec::Unknown;
};
[[nodiscard]] RecordCodec record_codec(std::span<const std::uint8_t> record);

// `--yuview-types`: comma lists of §6.8.2 type names (case-insensitive, `OVT_` prefix optional, `BlockGrid_<Kind>`)
// or numeric ids, appended to `out`. Returns the first name it does not know.
[[nodiscard]] std::optional<std::string> parse_yuview_types(const std::vector<std::string>& lists,
                                                            std::vector<std::uint16_t>& out);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_ANALYZE_INPUT_H

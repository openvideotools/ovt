// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// H.264 field pictures and MBAFF frames (chapter 06 §6.2.4, chapter 07 §7.6.3, WI-4.110). libavcodec stores the
// macroblocks of a frame, of an MBAFF frame and of both fields of a PAFF pair in one table indexed by frame macroblock
// row: a field macroblock of row 2k + parity covers the lines of that parity in the 32 lines that start at row 32k.
// The mapping of map_h264_sidedata() / map_h264_blockparams() therefore places every macroblock at its table position
// ("layout" coordinates). The functions here turn that layout into what the data model says for the picture structure:
// the MBAFF pair rects, pair_parity and mb_addr of an MBAFF frame, or one half-height picture per field.
// Pure data transforms: no libavcodec.
#ifndef OVT_PLUGIN_FFMPEG_MAP_H264_FIELDS_HPP
#define OVT_PLUGIN_FFMPEG_MAP_H264_FIELDS_HPP

#include <cstdint>

#include "map_h264_blockparams.hpp"
#include "map_h264_sidedata.hpp"

namespace ovt::ffmpeg {

/// ovt.fb.PictureStructure values.
enum class PicStructure : uint8_t { Frame = 0, TopField = 1, BottomField = 2, Mbaff = 3 };

inline bool is_field(PicStructure s) {
  return s == PicStructure::TopField || s == PicStructure::BottomField;
}

/// Adapts a frame-layout mapping to a frame picture (@p s Frame or Mbaff); does nothing without block params, which
/// tell field macroblocks from frame macroblocks.
///  - Frame: AvcMb.mb_field_decoding_flag is 255 ("MBAFF only"), vectors carry no field flag.
///  - Mbaff: macroblock n gets mb_addr = 2 * pair + bottom; a field macroblock pair gets the pair rect (x, y, 16, 32)
///    on both blocks and pair_parity 0 (top-field macroblock, the even table row) / 1; the slice rects follow. Cells
///    stay with the macroblock of their frame row (chapter 06 §6.2.4), and vectors keep the rect of the layout, so
///    that every cell of a vector's rect still carries it (V-015).
void apply_frame_structure(PicStructure s, SideData* side, BlockParams* blocks);

/// Extracts the field of @p parity (0 top, 1 bottom) from a frame-layout mapping into @p side / @p blocks: coordinates
/// and cells of the field picture (half the height), macroblock n of field row k being table row 2k + parity,
/// mb_addr and block ids of the field, slice indices of the field (the layout keeps them as 2 * slice_id + parity,
/// see map_h264_blockparams()), vectors of the field macroblocks with the field flag, mb_field_decoding_flag 255.
/// Returns false (outputs untouched) when @p side is not valid or its height is not a whole number of macroblock pairs.
bool extract_field(const SideData& side, const BlockParams& blocks, int parity, SideData* out_side,
                   BlockParams* out_blocks);

/// The Diagnostic of a field picture whose second field the stream does not supply (the pairing rules of
/// PictureStructureTracker::second_field_of found no partner): the picture is reported alone, as an unpaired field.
/// Warning, empty code like the other plugin-side warnings, so the registry of chapter 7 §7.9.5 is not touched.
Diag unpaired_field_diag(int parity);

}  // namespace ovt::ffmpeg

#endif  // OVT_PLUGIN_FFMPEG_MAP_H264_FIELDS_HPP

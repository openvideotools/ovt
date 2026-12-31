// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// hm_rps_dump: the reference picture set and reference lists of every picture as HM parsed them (WI-4.113
// acceptance tests 1 and 2; follow-up #2042).
//
//   hm_rps_dump -b <input>.bit > <id>.hm-rps.json
//
// Same decoder loop as hm_rps_dump.cpp (HM-18.0 TAppDecTop::decode minus the output writer; no HM source patch). After
// each picture is reconstructed it prints, in decode order, one object read from the picture's first slice:
//
//   {"pictures": [{"decode_index": N, "poc": P, "nal_unit_type": T, "temporal_id": I, "slice_type": S,
//                  "rps": {"negative": [{"delta_poc": D, "used": U}, ...],     // HM order: closest first
//                          "positive": [{"delta_poc": D, "used": U}, ...],
//                          "long_term": [{"poc": P, "used": U, "msb_present": M, "delta_msb_flag_raw": R}, ...]},
//                  "ref_pic_list0_poc": [...], "ref_pic_list1_poc": [...],
//                  "collocated_from_l0": 0|1|-1, "collocated_ref_idx": N|-1, "pic_output_flag": 0|1,
//                  "dpb_fullness": F, "dpb_referenced": R, "dpb_pending_output": W,
//                  "sps_max_dec_pic_buffering": A, "sps_max_num_reorder_pics": B, "sps_max_latency_increase_plus1": C,
//                  "log2_max_poc_lsb": L}]}
//
// "msb_present" is TComReferencePictureSet::getCheckLTMSBPresent (the delta_poc_msb_present_flag the decoder acts on;
// the entry's "poc" is the full POC when it is 1 and the signalled LSB when it is 0); "delta_msb_flag_raw" is
// getDeltaPocMSBPresentFlag, which the HM-18.0 decoder does not appear to set (every value was 0 in the first run); it
// is kept so that the golden shows both. A BLA picture's RPS is empty in HM's dump (HM clears it).
//
// The three dpb_* counts are taken right after this picture's bumping, over HM's decoded picture buffer, with HM's own
// output process emulated without writing files (write_output below is TAppDecTop::xWriteOutput's frame branch: a
// picture is output while the number of pictures waiting for output exceeds sps_max_num_reorder_pics or the DPB
// fullness exceeds sps_max_dec_pic_buffering; xFlushOutput at an IDR or BLA picture and at the end of the stream; and
// the extra bumping after every slice NAL unit that TAppDecTop does for C.5.2.3). "dpb_referenced" is the number of
// pictures whose first slice is still marked as referenced (the current picture included), "dpb_pending_output" the
// number with the output mark set and a POC above the last output one, and "dpb_fullness" is HM's own DPB fullness: the
// pictures that are pending output or, if not, still referenced. A test compares dpb_fullness with OVT's
// dpb_fullness_after (C.5.2); the last picture of a stream is bumped too (see the end of the decoder loop). Frame
// coding only (no field_seq_flag branch of xWriteOutput). sps_max_* are those of the highest temporal sub-layer.
// Oracle-only like hm_rps_dump.cpp (HM-18.0, BSD-3-Clause-Clear): built into the oracle image by build_hm.sh, never
// part of OVT. Exit status: 0 success, 1 unreadable or undecodable stream, 2 usage.

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <list>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "TLibCommon/CommonDef.h"
#include "TLibCommon/NAL.h"
#include "TLibCommon/TComList.h"
#include "TLibCommon/TComPic.h"
#include "TLibCommon/TComSlice.h"
#include "TLibDecoder/AnnexBread.h"
#include "TLibDecoder/NALread.h"

#define private public
#include "TLibDecoder/TDecTop.h"
#undef private

namespace {

// The JSON goes to the original stdout through this stream. HM prints a log line per picture (and other chatter) with
// printf, so main() points file descriptor 1 at stderr and keeps the original stdout for the JSON only.
FILE* g_json = nullptr;

// Prints one picture as a JSON object (no trailing newline).
void dump_picture(TComPic* pic, TComList<TComPic*>* pic_list, Int poc_last_display, bool first, int decode_index) {
  TComSlice* slice = pic->getSlice(0);
  const TComSPS* sps = slice->getSPS();
  const TComReferencePictureSet* rps = slice->getRPS();
  const int num_neg = rps->getNumberOfNegativePictures();
  const int num_pos = rps->getNumberOfPositivePictures();
  const int num_lt = rps->getNumberOfLongtermPictures();
  std::fprintf(g_json, "%s\n  {\"decode_index\": %d, \"poc\": %d, \"nal_unit_type\": %d, \"temporal_id\": %d, ",
               first ? "" : ",", decode_index, pic->getPOC(), static_cast<int>(slice->getNalUnitType()),
               static_cast<int>(slice->getTLayer()));
  std::fprintf(g_json, "\"slice_type\": %d,\n   \"rps\": {\"negative\": [", static_cast<int>(slice->getSliceType()));
  for (int i = 0; i < num_neg; ++i) {
    std::fprintf(g_json, "%s{\"delta_poc\": %d, \"used\": %d}", i == 0 ? "" : ", ", rps->getDeltaPOC(i),
                 rps->getUsed(i) ? 1 : 0);
  }
  std::fprintf(g_json, "], \"positive\": [");
  for (int i = num_neg; i < num_neg + num_pos; ++i) {
    std::fprintf(g_json, "%s{\"delta_poc\": %d, \"used\": %d}", i == num_neg ? "" : ", ", rps->getDeltaPOC(i),
                 rps->getUsed(i) ? 1 : 0);
  }
  std::fprintf(g_json, "], \"long_term\": [");
  for (int i = num_neg + num_pos; i < num_neg + num_pos + num_lt; ++i) {
    std::fprintf(g_json, "%s{\"poc\": %d, \"used\": %d, \"msb_present\": %d, \"delta_msb_flag_raw\": %d}",
                 i == num_neg + num_pos ? "" : ", ", rps->getPOC(i), rps->getUsed(i) ? 1 : 0,
                 rps->getCheckLTMSBPresent(i) ? 1 : 0, rps->getDeltaPocMSBPresentFlag(i) ? 1 : 0);
  }
  std::fprintf(g_json, "]},\n   ");
  for (int list = 0; list < 2; ++list) {
    std::fprintf(g_json, "\"ref_pic_list%d_poc\": [", list);
    const int entries = list == 0 || slice->getSliceType() == B_SLICE ? slice->getNumRefIdx(RefPicList(list)) : 0;
    for (int k = 0; k < entries && slice->getSliceType() != I_SLICE; ++k) {
      std::fprintf(g_json, "%s%d", k == 0 ? "" : ",", slice->getRefPOC(RefPicList(list), k));
    }
    std::fprintf(g_json, "], ");
  }
  const bool inter = slice->getSliceType() != I_SLICE;
  std::fprintf(g_json, "\"collocated_from_l0\": %d, \"collocated_ref_idx\": %d, \"pic_output_flag\": %d,\n   ",
               inter && slice->getEnableTMVPFlag() ? (slice->getColFromL0Flag() ? 1 : 0) : -1,
               inter && slice->getEnableTMVPFlag() ? static_cast<int>(slice->getColRefIdx()) : -1,
               slice->getPicOutputFlag() ? 1 : 0);
  int referenced = 0;
  int pending = 0;
  int fullness = 0;
  if (pic_list != nullptr) {
    for (TComPic* p : *pic_list) {
      const bool waiting = p->getOutputMark() && p->getPOC() > poc_last_display;
      const bool ref = p->getSlice(0)->isReferenced();
      referenced += ref ? 1 : 0;
      pending += waiting ? 1 : 0;
      fullness += (waiting || ref) ? 1 : 0;
    }
  }
  const int tid = static_cast<int>(sps->getMaxTLayers()) - 1;
  std::fprintf(g_json,
               "\"dpb_fullness\": %d, \"dpb_referenced\": %d, \"dpb_pending_output\": %d, "
               "\"sps_max_dec_pic_buffering\": %d, "
               "\"sps_max_num_reorder_pics\": %d, \"sps_max_latency_increase_plus1\": %d, \"log2_max_poc_lsb\": %d}",
               fullness, referenced, pending, static_cast<int>(sps->getMaxDecPicBuffering(tid)),
               static_cast<int>(sps->getNumReorderPics(tid)), static_cast<int>(sps->getMaxLatencyIncreasePlus1(tid)),
               static_cast<int>(sps->getBitsForPOC()));
}

// TAppDecTop::xWriteOutput (HM-18.0, frame coding, all temporal layers) minus the file writes: counts the pictures that
// wait for output and the DPB fullness, then outputs pictures (in POC order, the list is sorted) while there are more
// waiting than sps_max_num_reorder_pics or the fullness exceeds sps_max_dec_pic_buffering.
void write_output(TComList<TComPic*>* pic_list, Int* poc_last_display) {
  if (pic_list == nullptr || pic_list->empty()) {
    return;
  }
  const TComSPS* sps = &(pic_list->front()->getPicSym()->getSPS());
  const UInt max_sublayers = sps->getMaxTLayers();
  const Int num_reorder = static_cast<Int>(sps->getNumReorderPics(max_sublayers - 1));
  const Int max_dec_buffering = static_cast<Int>(sps->getMaxDecPicBuffering(max_sublayers - 1));
  Int waiting = 0;
  Int fullness = 0;
  for (TComPic* pic : *pic_list) {
    if (pic->getOutputMark() && pic->getPOC() > *poc_last_display) {
      ++waiting;
      ++fullness;
    } else if (pic->getSlice(0)->isReferenced()) {
      ++fullness;
    }
  }
  for (TComPic* pic : *pic_list) {
    if (pic->getOutputMark() && pic->getPOC() > *poc_last_display &&
        (waiting > num_reorder || fullness > max_dec_buffering)) {
      --waiting;
      if (!pic->getSlice(0)->isReferenced()) {
        --fullness;
      }
      *poc_last_display = pic->getPOC();
      if (!pic->getSlice(0)->isReferenced()) {
        pic->setReconMark(false);
        pic->getPicYuvRec()->setBorderExtension(false);
      }
      pic->setOutputMark(false);
    }
  }
}

// TAppDecTop releases a picture once it has written it (xWriteOutput, xFlushOutput): the picture is no longer needed
// for output and, unless it is still a reference, no longer holds a reconstruction. Used by the flush only.
void release_pictures(TComList<TComPic*>* pic_list) {
  if (pic_list == nullptr) {
    return;
  }
  for (TComPic* pic : *pic_list) {
    if (pic->getOutputMark() && pic->getReconMark() && !pic->getSlice(0)->isReferenced()) {
      pic->setReconMark(false);
      pic->getPicYuvRec()->setBorderExtension(false);
    }
    pic->setOutputMark(false);
  }
}

// TAppDecTop::xFlushOutput minus the writes: release every picture, then destroy them and empty the decoded picture
// buffer. TAppDecTop flushes at an IDR or BLA picture and at the end of the stream; without the flush at an IDR the
// pictures of the previous coded video sequence stay marked as reconstructed with POCs above the IDR's, and HM's
// TComSlice::checkLeadingPictureRestrictions asserts (rpcPic->getPOC() < this->getPOC()).
void flush_pictures(TComList<TComPic*>* pic_list, Int* poc_last_display) {
  if (pic_list == nullptr || pic_list->empty()) {
    return;
  }
  release_pictures(pic_list);
  for (TComPic*& pic : *pic_list) {
    pic->destroy();
    delete pic;
    pic = nullptr;
  }
  pic_list->clear();
  *poc_last_display = -MAX_INT;  // as xFlushOutput resets m_iPOCLastDisplay
}

bool is_idr_or_bla(NalUnitType type) {
  return type == NAL_UNIT_CODED_SLICE_IDR_W_RADL || type == NAL_UNIT_CODED_SLICE_IDR_N_LP ||
         type == NAL_UNIT_CODED_SLICE_BLA_N_LP || type == NAL_UNIT_CODED_SLICE_BLA_W_RADL ||
         type == NAL_UNIT_CODED_SLICE_BLA_W_LP;
}

}  // namespace

// Older HM releases (16.0 .. 16.15) define this decode-hash flag in TAppDecTop.cpp, which is not linked here, and
// reference it from TDecGop.cpp. A weak definition keeps the program linkable against them; newer releases do not
// reference the symbol and ignore it.
__attribute__((weak)) bool g_md5_mismatch = false;

int main(int argc, char** argv) {
  const char* path = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "-b") == 0 && i + 1 < argc && path == nullptr) {
      path = argv[++i];
    } else {
      std::fprintf(stderr, "usage: hm_rps_dump -b <input>.bit > <id>.hm-rps.json\n");
      return 2;
    }
  }
  if (path == nullptr) {
    std::fprintf(stderr, "usage: hm_rps_dump -b <input>.bit > <id>.hm-rps.json\n");
    return 2;
  }
  std::ifstream bitstream_file(path, std::ifstream::in | std::ifstream::binary);
  if (!bitstream_file) {
    std::fprintf(stderr, "hm_rps_dump: cannot open %s\n", path);
    return 1;
  }

  // Keep HM's stdout chatter out of the JSON: duplicate the real stdout for the JSON, then send fd 1 to stderr.
  std::fflush(stdout);
  const int json_fd = dup(STDOUT_FILENO);
  g_json = json_fd >= 0 ? fdopen(json_fd, "w") : nullptr;
  if (g_json == nullptr || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
    std::fprintf(stderr, "hm_rps_dump: cannot redirect stdout\n");
    return 1;
  }

  TDecTop dec;
  dec.create();
  dec.init();
  InputByteStream bytestream(bitstream_file);

  std::fprintf(g_json, "{\"pictures\": [");
  bool first = true;
  bool loop_filtered = false;
  int poc = 0;
  int decode_index = 0;
  TComList<TComPic*>* pic_list = nullptr;
  Int skip_frame = 0;
  Int poc_last_display = -MAX_INT;

  // The decoder loop of TAppDecTop::decode (HM-18.0). A picture is complete when the first slice of the next one
  // arrives (decode() returns true and the NAL unit is read again) or at the end of the stream or sequence.
  while (!!bitstream_file) {
    std::streampos location = bitstream_file.tellg();
    AnnexBStats stats = AnnexBStats();
    InputNALUnit nalu;
    byteStreamNALUnit(bytestream, nalu.getBitstream().getFifo(), stats);

    bool new_picture = false;
    if (!nalu.getBitstream().getFifo().empty()) {
      read(nalu);
      new_picture = dec.decode(nalu, skip_frame, poc_last_display);
      if (new_picture) {
        bitstream_file.clear();
        // location points to the current NAL unit payload[1] because the Annex B parser reads three extra bytes
        bitstream_file.seekg(location - std::streamoff(3));
        bytestream.reset();
      }
    } else if (!!bitstream_file) {
      std::fprintf(stderr, "hm_rps_dump: warning: empty NAL unit\n");
    }

    // TAppDecTop::decode, block 1: a picture is complete, so its loop filters run (which set its output mark).
    TComPic* done = nullptr;
    if ((new_picture || !bitstream_file || nalu.m_nalUnitType == NAL_UNIT_EOS) && !dec.getFirstSliceInSequence()) {
      if (!loop_filtered || bitstream_file) {
        dec.executeLoopFilters(poc, pic_list);
        done = dec.m_pcPic;
      }
      loop_filtered = (nalu.m_nalUnitType == NAL_UNIT_EOS);
      if (nalu.m_nalUnitType == NAL_UNIT_EOS) {
        dec.setFirstSliceInSequence(true);
      }
    } else if ((new_picture || !bitstream_file || nalu.m_nalUnitType == NAL_UNIT_EOS) &&
               dec.getFirstSliceInSequence()) {
      dec.setFirstSliceInPicture(true);
    }
    // The picture is dumped after the bumping of the step that completes it, and before an IDR/BLA flush destroys it.
    const auto dump_done = [&]() {
      if (done != nullptr) {
        dump_picture(done, pic_list, poc_last_display, first, decode_index++);
        first = false;
        done = nullptr;
      }
    };

    // Block 2: the output steps of TAppDecTop::decode (the writes left out).
    if (pic_list != nullptr) {
      if (new_picture) {
        write_output(pic_list, &poc_last_display);
        dump_done();
      }
      if ((new_picture || nalu.m_nalUnitType == NAL_UNIT_CODED_SLICE_CRA) && dec.getNoOutputPriorPicsFlag()) {
        dec.checkNoOutputPriorPics(pic_list);
        dec.setNoOutputPriorPicsFlag(false);
      }
      if (new_picture && is_idr_or_bla(nalu.m_nalUnitType)) {
        flush_pictures(pic_list, &poc_last_display);
      }
      if (nalu.m_nalUnitType == NAL_UNIT_EOS) {
        write_output(pic_list, &poc_last_display);
        dump_done();
        dec.setFirstSliceInPicture(false);
      }
      // The extra bumping of C.5.2.3 that TAppDecTop does after every slice NAL unit.
      if (!new_picture && nalu.m_nalUnitType >= NAL_UNIT_CODED_SLICE_TRAIL_N &&
          nalu.m_nalUnitType <= NAL_UNIT_RESERVED_VCL31) {
        write_output(pic_list, &poc_last_display);
      }
    }
    // The last picture of the stream. TAppDecTop's control flow goes from it straight to xFlushOutput and never runs
    // xWriteOutput for it, but C.5.2.3 applies the additional bumping to every picture, the last one included. So the
    // same bumping loop (HM's own condition, order and limits) is applied here, where TAppDecTop leaves it out, and
    // only then is the picture printed. It matters for RPS_C_ericsson_5 (decode index 39) and RPS_D_ericsson_6 (67):
    // without it HM's count there is one above the C.5.2 one (docs/acceptance/wi/WI-4.113.md).
    if (done != nullptr) {
      write_output(pic_list, &poc_last_display);
      dump_done();
    }
  }

  flush_pictures(pic_list, &poc_last_display);
  std::fprintf(g_json, "\n]}\n");
  dec.deletePicBuffer();
  std::fflush(stdout);
  const bool write_error = std::ferror(g_json) != 0;  // a failed write of an earlier, buffered flush
  return (std::fclose(g_json) == 0 && !write_error) ? 0 : 1;
}

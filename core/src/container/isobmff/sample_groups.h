// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The one hook the box walk calls into the sample group decoders (chapter 08 §8.3.4, WI-1.210).

#ifndef OVT_CONTAINER_ISOBMFF_SAMPLE_GROUPS_H
#define OVT_CONTAINER_ISOBMFF_SAMPLE_GROUPS_H

#include <memory>
#include <vector>

#include "container/isobmff/box_context.h"
#include "ovt_container_generated.h"

namespace ovt::container::isobmff {

// Called when the children of a box have been walked; `ctx` is the sibling context they were walked in. For the
// children of an `stbl` or a `traf` it runs the checks between `sbgp` and `sgpd` whatever their order: CNT-2021
// (a description index above the entries of the `sgpd` of the same grouping type; in a `traf` only the local indices
// 0x10001 and up are checked, the others name the `sgpd` of the `moov`) and CNT-2022 (the runs of an `sbgp` do not sum
// to the sample count of the `stsz` / `stz2`, or of the `trun`s of the `traf`).
void finish_sample_groups(std::vector<std::unique_ptr<fb::BoxNodeT>>& children, const BoxContext& ctx);

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_SAMPLE_GROUPS_H

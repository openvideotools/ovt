// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Group F hand decoders (chapter 08 §8.3.6, WI-1.214): the one entry point other code needs. The decoders themselves
// register through OVT_BOX_DECODER in meta_items.cpp.

#ifndef OVT_CONTAINER_ISOBMFF_DECODERS_META_ITEMS_H
#define OVT_CONTAINER_ISOBMFF_DECODERS_META_ITEMS_H

#include "ovt_container_generated.h"

namespace ovt::container::isobmff {

// The checks that need the decoded children of a box (SPEC-ASSUMPTION(#592): a decoder cannot see its siblings, so the
// walker calls this once `node.children` is filled): `iinf` CNT-8001; `iprp` CNT-8004 plus the resolved property list
// of every `ipma` entry and the 1-based index in each `ipco` child's description; `meta` CNT-8005 (`pitm`/`iref` naming
// an item no `infe` declares) and CNT-8003 for `idat` extents. The `meta` checks visit only the elements the decoders
// materialised (§8.2.5); the `iloc` file-bound check and the `ipma` maximum index see every element.
void check_item_boxes(fb::BoxNodeT& node);

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_DECODERS_META_ITEMS_H

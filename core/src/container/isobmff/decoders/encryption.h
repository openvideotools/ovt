// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Entry points of the group H decoders that the PIFF `uuid` boxes reuse (chapter 08 §8.3.9, WI-1.216): the PIFF
// `SampleEncryptionBox` has the layout of `senc`, and the PIFF `ProtectionSystemSpecificHeaderBox` that of a `pssh`.

#ifndef OVT_CONTAINER_ISOBMFF_DECODERS_ENCRYPTION_H
#define OVT_CONTAINER_ISOBMFF_DECODERS_ENCRYPTION_H

#include <cstdint>

#include "container/isobmff/box_context.h"
#include "container/isobmff/field_builder.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::isobmff {

// The `senc` decoder (23001-7 §7.2), for a node whose FullBox version/flags the walker has read.
uint64_t decode_senc_fields(BoxContext& ctx, BitReader& br, FieldBuilder& fb);
// The `pssh` decoder (23001-7 §8.1).
uint64_t decode_pssh_fields(BoxContext& ctx, BitReader& br, FieldBuilder& fb);

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_DECODERS_ENCRYPTION_H

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The report parts of EncryptionInfo that sit on top of the per-sample map (chapter 08 §8.10, WI-4.212): the
// `pssh` payload summaries. Internal header (not installed).

#ifndef OVT_CONTAINER_ISOBMFF_CENC_REPORT_H
#define OVT_CONTAINER_ISOBMFF_CENC_REPORT_H

#include <cstdint>
#include <span>

#include "ovt_container_generated.h"

namespace ovt::container::isobmff {

// Sets `info.summary` from the system id and the `Data` bytes of a `pssh` box (`info.system_id`, `info.system_name`
// and `info.kids` are already filled): the Widevine and PlayReady payload decoders' one-line texts (see
// `pssh_data_summary`); for any other system the system name (or the SystemID when it has none) and, for a v1 box,
// ` key_ids=[<uuid>,...]`. Never throws.
void fill_pssh_summary(fb::PsshInfoT& info, std::span<const uint8_t> data);

// The key-rotation summary (§8.4.4 rule 7) was re-homed as `ovt/cxx/model/key_rotation.hpp` by WI-4.212b (#1309).

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_CENC_REPORT_H

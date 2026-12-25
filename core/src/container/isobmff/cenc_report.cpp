// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `pssh` payload summaries of EncryptionInfo (chapter 08 §8.10, WI-4.212). The key-rotation summary moved to
// ovt/cxx/model/key_rotation.hpp (WI-4.212b, #1309).

#include "container/isobmff/cenc_report.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "container/isobmff/decoders/encryption.h"
#include "container/isobmff/decoders/pssh_systems.h"

namespace ovt::container::isobmff {

void fill_pssh_summary(fb::PsshInfoT& info, std::span<const uint8_t> data) {
  info.summary.clear();
  if (info.system_id.size() != 16) {
    return;
  }
  const std::span<const uint8_t, 16> system(info.system_id.data(), 16);
  info.summary = pssh_data_summary(system, data);
  if (!info.summary.empty()) {
    return;
  }
  info.summary = info.system_name.empty() ? uuid_text(system) : info.system_name;
  if (info.kids.size() >= 16) {
    std::string kids;
    for (size_t i = 0; i + 16 <= info.kids.size(); i += 16) {
      kids += (kids.empty() ? "" : ",") +
              uuid_text(std::span<const uint8_t, 16>(std::span<const uint8_t>(info.kids).subspan(i, 16)));
    }
    info.summary += " key_ids=[" + kids + "]";
  }
}

}  // namespace ovt::container::isobmff

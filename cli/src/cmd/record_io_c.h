// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The RecordIo backed by the C API (ovt_json_to_fb, ovt_validate_*): what `ovt cache import` uses.

#ifndef OVT_CLI_CMD_RECORD_IO_C_H
#define OVT_CLI_CMD_RECORD_IO_C_H

#include "cmd/record_io.h"

namespace ovt::cli::cmd {

[[nodiscard]] const RecordIo& c_api_record_io();

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_RECORD_IO_C_H

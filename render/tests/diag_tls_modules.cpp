// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// TEMPORARY diagnostics for #1681's asan crash (remove before merge): at exit, before LeakSanitizer's check, list
// the loaded modules that have a TLS block, with their TLS module id, so the crash's "DTLS <id>" can be named.

#if defined(__linux__) && !defined(__ANDROID__)

#include <link.h>

#include <cstdio>
#include <cstdlib>

namespace {

int print_module(struct dl_phdr_info* info, size_t /*size*/, void* /*data*/) {
  if (info->dlpi_tls_modid != 0) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): diagnostics
    (void)std::fprintf(stderr, "[diag-tls] modid %zu data %p name %s\n", info->dlpi_tls_modid, info->dlpi_tls_data,
                       info->dlpi_name != nullptr && info->dlpi_name[0] != '\0' ? info->dlpi_name : "(main)");
  }
  return 0;
}

void dump() {
  (void)std::fprintf(stderr, "[diag-tls] modules with TLS at exit:\n");  // NOLINT(cppcoreguidelines-pro-type-vararg)
  dl_iterate_phdr(print_module, nullptr);
}

[[maybe_unused]] const int registered = std::atexit(dump);  // NOLINT(cert-err58-cpp): diagnostics

}  // namespace

#endif

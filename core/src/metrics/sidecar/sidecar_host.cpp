// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The sidecar protocol host (chapter 9 §9.7.1; WI-4.304 step 1): manifest parsing and discovery, and the restricted
// environment of the child (§0.7 rule 8). See sidecar_host.h.

#include "metrics/sidecar/sidecar_host.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ovt/cxx/log.hpp"
#include "ovt/status.h"

namespace ovt::metrics::sidecar {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;
constexpr std::string_view kModule = "metrics";
constexpr std::string_view kManifestSuffix = ".ovt-sidecar.json";
constexpr size_t kMaxManifestBytes = size_t{64} << 10;

bool valid_id(std::string_view id) noexcept {
  return !id.empty() && id.size() <= 32 && std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

bool inherited(std::string_view name) noexcept {
  static constexpr std::array<std::string_view, 6> kExact = {
      "PATH", "HOME", "LANG", "TMPDIR", "CUDA_VISIBLE_DEVICES", "OMP_NUM_THREADS"};
  return std::find(kExact.begin(), kExact.end(), name) != kExact.end() || name.rfind("XDG_", 0) == 0 ||
         name.rfind("PYTHON", 0) == 0;
}

}  // namespace

// ---- Manifests ---------------------------------------------------------------------------------------------------

namespace {

bool valid_env_name(std::string_view n) noexcept {
  const auto word = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
  return !n.empty() && word(n[0]) &&
         std::all_of(n.begin(), n.end(), [&word](char c) { return word(c) || (c >= '0' && c <= '9'); });
}

bool all_strings(const json& v) {
  return std::all_of(v.begin(), v.end(), [](const json& a) { return a.is_string(); });
}

using KeyFn = std::optional<std::string> (*)(Manifest&, const json&);
using Why = std::optional<std::string>;

Why set_schema(Manifest& /*m*/, const json& v) {
  return v.is_number_integer() && v.get<int64_t>() == 1 ? Why() : Why("must be 1");
}

Why set_id(Manifest& m, const json& v) {
  if (!v.is_string() || !valid_id(v.get<std::string>())) {
    return "must match [a-z0-9_]{1,32}";
  }
  m.id = v.get<std::string>();
  return {};
}

Why set_exec(Manifest& m, const json& v) {
  if (!v.is_array() || v.empty() || !all_strings(v) || v[0].get<std::string>().empty()) {
    return "must be a non-empty array of strings";
  }
  m.exec = v.get<std::vector<std::string>>();
  return {};
}

Why set_cwd(Manifest& m, const json& v) {
  if (!v.is_null() && !v.is_string()) {
    return "must be a string or null";
  }
  m.cwd = v.is_string() ? std::optional<std::string>(v.get<std::string>()) : std::nullopt;
  return {};
}

Why set_env(Manifest& m, const json& v) {
  if (!v.is_object() || !all_strings(v)) {
    return "must be an object of strings";
  }
  for (const auto& item : v.items()) {
    if (!valid_env_name(item.key())) {
      return "has a variable name that is not [A-Za-z_][A-Za-z0-9_]*";
    }
    m.env.emplace_back(item.key(), item.value().get<std::string>());
  }
  return {};
}

Why seconds_value(const json& v, double& out) {
  if (!v.is_number() || !(v.get<double>() > 0.0) || v.get<double>() > 86400.0) {
    return "must be a number of seconds in (0, 86400]";
  }
  out = v.get<double>();
  return {};
}

Why set_handshake(Manifest& m, const json& v) {
  return seconds_value(v, m.handshake_timeout_s);
}

Why set_frame(Manifest& m, const json& v) {
  return seconds_value(v, m.frame_timeout_s);
}

Why set_shm(Manifest& /*m*/, const json& v) {
  return v == "posix" ? Why() : Why("must be \"posix\"");
}

constexpr std::array<std::pair<std::string_view, KeyFn>, 8> kManifestKeys = {{{"schema", set_schema},
                                                                              {"id", set_id},
                                                                              {"exec", set_exec},
                                                                              {"cwd", set_cwd},
                                                                              {"env", set_env},
                                                                              {"handshake_timeout_s", set_handshake},
                                                                              {"frame_timeout_s", set_frame},
                                                                              {"shm", set_shm}}};

// Applies one manifest key; the reason when its value is invalid or the key is unknown.
Why apply_manifest_key(Manifest& m, const std::string& key, const json& v) {
  const auto* it =
      std::find_if(kManifestKeys.begin(), kManifestKeys.end(), [&key](const auto& e) { return e.first == key; });
  return it == kManifestKeys.end() ? Why("is unknown") : it->second(m, v);
}

// The text of a manifest file, or the reason it is refused: only a regular file (a symlink to one is fine) of at most
// kMaxManifestBytes, so that a FIFO or device cannot block discovery and a huge file cannot exhaust memory. The type
// is checked on the opened descriptor (O_NONBLOCK, so opening a FIFO returns at once), not on the path.
Result<std::string> read_manifest(const fs::path& file) {
  using R = Result<std::string>;
  const int fd =
      ::open(file.c_str(), O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);  // NOLINT(cppcoreguidelines-pro-type-vararg)
  if (fd < 0) {
    return R::error(OVT_E_IO, "sidecar manifest cannot be opened");
  }
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest is not a regular file");
  }
  std::string text(kMaxManifestBytes + 1, '\0');
  size_t used = 0;
  while (used < text.size()) {
    const ssize_t n = ::read(fd, std::span(text).subspan(used).data(), text.size() - used);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break;
    }
    used += static_cast<size_t>(n);
  }
  ::close(fd);
  if (used > kMaxManifestBytes) {
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest is larger than 64 KiB");
  }
  text.resize(used);
  return R::ok(std::move(text));
}

// A manifest file read and parsed, or the reason it is refused.
Result<Manifest> load_manifest(const fs::path& file) {
  const auto text = read_manifest(file);
  return text ? parse_manifest(text.value(), file.string()) : Result<Manifest>::error(text.status(), text.message());
}

// The *.ovt-sidecar.json files of `dir`, sorted; none when it cannot be listed.
std::vector<fs::path> manifest_files(const std::string& dir) {
  std::vector<fs::path> files;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    const std::string name = entry.path().filename().string();
    if (name.size() > kManifestSuffix.size() && name.ends_with(kManifestSuffix)) {
      files.push_back(entry.path());  // the type and size are checked when it is read (read_manifest)
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

}  // namespace

Result<Manifest> parse_manifest(std::string_view text, std::string path) {
  using R = Result<Manifest>;
  const json j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest is not a JSON object");
  }
  Manifest m;
  m.path = std::move(path);
  for (const auto& item : j.items()) {
    if (auto why = apply_manifest_key(m, item.key(), item.value())) {
      return R::error(OVT_E_INVALID_ARG, "sidecar manifest key " + item.key() + " " + *why);
    }
  }
  if (!j.contains("schema") || m.id.empty() || m.exec.empty()) {
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest: schema, id and exec are required");
  }
  return R::ok(std::move(m));
}

std::vector<std::string> manifest_dirs(const char* ovt_sidecar_path, const std::string& share_dir) {
  std::vector<std::string> dirs;
  if (ovt_sidecar_path != nullptr) {
    std::string_view rest(ovt_sidecar_path);
    while (!rest.empty()) {
      const size_t colon = rest.find(':');
      if (colon != 0) {
        dirs.emplace_back(rest.substr(0, colon));
      }
      rest = colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
    }
  }
  if (!share_dir.empty()) {
    dirs.push_back(share_dir);
  }
  return dirs;
}

Discovery discover_manifests(const std::vector<std::string>& dirs) {
  Discovery d;
  std::map<std::string, Manifest> by_id;
  for (const std::string& dir : dirs) {
    for (const fs::path& file : manifest_files(dir)) {
      auto m = load_manifest(file);
      if (!m) {
        d.rejected.emplace_back(file.string(), m.message());
        OVT_LOG(ovt::log::Level::Warn, kModule, "sidecar manifest {} rejected: {}", file.string(), m.message());
        continue;
      }
      std::string id = m.value().id;
      if (by_id.contains(id)) {
        d.rejected.emplace_back(file.string(), "duplicate id " + id);
        continue;
      }
      by_id.emplace(std::move(id), std::move(m).value());
    }
  }
  d.manifests.reserve(by_id.size());
  for (auto& entry : by_id) {
    d.manifests.push_back(std::move(entry.second));
  }
  return d;
}

std::vector<std::string> restricted_environment(const char* const* parent, const Manifest& manifest) {
  std::map<std::string, std::string> vars;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): environ is a null-terminated C array
  for (const char* const* e = parent; e != nullptr && *e != nullptr; ++e) {
    const std::string_view kv(*e);
    const size_t eq = kv.find('=');
    if (eq != std::string_view::npos && eq > 0 && inherited(kv.substr(0, eq))) {
      vars[std::string(kv.substr(0, eq))] = std::string(kv.substr(eq + 1));
    }
  }
  for (const auto& [name, value] : manifest.env) {
    vars[name] = value;
  }
  vars["OVT_SIDECAR_PROTOCOL"] = "1";
  std::vector<std::string> out;
  out.reserve(vars.size());
  for (const auto& [name, value] : vars) {
    std::string kv;
    kv.reserve(name.size() + 1 + value.size());
    kv.append(name).append("=").append(value);
    out.push_back(std::move(kv));
  }
  return out;
}

}  // namespace ovt::metrics::sidecar

// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pieces of the ovt._core extension that more than one translation unit uses (WI-4.541): status errors, the
// GIL-releasing call helper, caller-owned buffers and the busy guard (§12.4.2 thread rule). _core.cpp defines the
// handle classes; _analysis.cpp adds the analysis session to the same module.

#ifndef OVT_PYTHON_COMMON_HPP
#define OVT_PYTHON_COMMON_HPP

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "ovt/ovt.h"

namespace py = pybind11;

namespace ovt_py {

// ---- errors (§12.4.2 OvtError, FR-API-103) ----------------------------------------------------------------------

/// A failed C call: the status and the thread's last error, read right after the call (the next call clears it).
struct StatusError : std::runtime_error {
  StatusError(ovt_status s, const std::string& what, std::string diag)
      : std::runtime_error(what), status(s), diagnostic_json(std::move(diag)) {}
  ovt_status status;
  std::string diagnostic_json;
};

[[noreturn]] inline void raise_status(ovt_status s, const char* call) {
  const char* json = ovt_last_error_json();
  std::string diag = json != nullptr ? json : "null";
  throw StatusError(s, std::string(call) + ": " + ovt_status_string(s), std::move(diag));
}

inline void check(ovt_status s, const char* call) {
  if (s != OVT_OK) {
    raise_status(s, call);
  }
}

/// Runs a C call with the GIL released and raises on failure.
template <typename F>
void call_nogil(const char* name, F&& f) {
  ovt_status s = OVT_OK;
  std::string diag;
  {
    const py::gil_scoped_release nogil;
    s = f();
    if (s != OVT_OK) {
      const char* json = ovt_last_error_json();
      diag = json != nullptr ? json : "null";
    }
  }
  if (s != OVT_OK) {
    throw StatusError(s, std::string(name) + ": " + ovt_status_string(s), std::move(diag));
  }
}

// ---- caller-owned buffers --------------------------------------------------------------------------------------

/// A caller-owned ovt_Buffer exposed through the buffer protocol (read-only, zero copy).
class Buffer {
 public:
  Buffer() = default;
  explicit Buffer(ovt_Buffer b) : buf_(b) {}
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  Buffer(Buffer&&) = delete;
  Buffer& operator=(Buffer&&) = delete;
  ~Buffer() { ovt_buffer_free(&buf_); }
  [[nodiscard]] const uint8_t* data() const { return buf_.data; }
  [[nodiscard]] size_t size() const { return buf_.size; }
  ovt_Buffer* out() { return &buf_; }

 private:
  ovt_Buffer buf_{};
};

inline std::shared_ptr<Buffer> new_buffer() {
  return std::make_shared<Buffer>();
}

inline py::bytes copy_bytes(ovt_Buffer b) {
  return {reinterpret_cast<const char*>(b.data), b.size};  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

// ---- busy guard (one thread at a time, §12.3.1 rule 4) -----------------------------------------------------------

class BusyGuard {
 public:
  BusyGuard(std::atomic<bool>& flag, const char* what) : flag_(flag) {
    if (flag_.exchange(true)) {
      throw std::runtime_error(std::string(what) + " is busy in another thread");
    }
  }
  BusyGuard(const BusyGuard&) = delete;
  BusyGuard& operator=(const BusyGuard&) = delete;
  BusyGuard(BusyGuard&&) = delete;
  BusyGuard& operator=(BusyGuard&&) = delete;
  ~BusyGuard() { flag_.store(false); }

 private:
  std::atomic<bool>& flag_;
};

/// The NumPy dtype of the samples of @p pv (1, 2 or 4 bytes, signed for residuals and coefficients).
inline py::dtype plane_dtype(const ovt_PlaneView& pv) {
  if (pv.sample_bytes == 1) {
    return py::dtype::of<uint8_t>();
  }
  if (pv.sample_bytes == 2) {
    return pv.is_signed != 0 ? py::dtype::of<int16_t>() : py::dtype::of<uint16_t>();
  }
  if (pv.sample_bytes == 4) {
    return pv.is_signed != 0 ? py::dtype::of<int32_t>() : py::dtype::of<uint32_t>();
  }
  throw std::runtime_error("unsupported plane sample size");
}

/// The native handle of a Python `_core.Stream` and its busy flag (defined in _core.cpp). Throws `TypeError` for any
/// other object. The caller keeps @p stream alive for as long as it uses the pointers.
struct StreamRef {
  ovt_Stream* handle;
  std::atomic<bool>* busy;
};
StreamRef stream_ref(const py::object& stream);

/// Adds the analysis session classes to the module (_analysis.cpp).
void register_analysis(py::module_& m);

}  // namespace ovt_py

#endif  // OVT_PYTHON_COMMON_HPP

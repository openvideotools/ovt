// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ovt._core analysis session (chapter 12 §12.4.2 `Stream.analyze`, §12.3.10, WI-4.541a): `Analysis` over
// ovt_analysis_* and zero-copy plane views.
//
// Plane lifetime (ovt/analysis.h): the memory an ovt_PlaneView points to is the handle's and is reclaimed by the next
// ovt_analysis_frame()/_range() call. A NumPy view must never outlive that, so every view's base is a PlaneHolder
// that counts itself in its Analysis, and frame()/range()/close() refuse to run while a view is alive.
// SPEC-ASSUMPTION(#1243): that refusal; §12.4.2 does not say how long a zero-copy analysis plane view stays valid.

#include <pybind11/functional.h>
#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common.hpp"
#include "ovt/analysis.h"

namespace ovt_py {
namespace {

/// One ovt_Analysis. Keeps the Python Stream alive (and so the container and file); not for two threads at once.
class Analysis {
 public:
  Analysis(py::object stream, ovt_Analysis* a) : stream_(std::move(stream)), a_(a) {}
  Analysis(const Analysis&) = delete;
  Analysis& operator=(const Analysis&) = delete;
  Analysis(Analysis&&) = delete;
  Analysis& operator=(Analysis&&) = delete;
  ~Analysis() { ovt_analysis_close(a_); }

  static std::shared_ptr<Analysis> open(const py::object& stream, const std::optional<std::string>& plugin) {
    const StreamRef ref = stream_ref(stream);
    const BusyGuard g(*ref.busy, "Stream");
    ovt_Analysis* a = nullptr;
    call_nogil("ovt_analysis_open",
               [&] { return ovt_analysis_open(ref.handle, plugin ? plugin->c_str() : nullptr, &a); });
    return std::make_shared<Analysis>(stream, a);
  }

  [[nodiscard]] std::string plugin_id() const {
    const char* id = ovt_analysis_plugin_id(a_);
    return id != nullptr ? id : "";
  }

  /// FrameAnalysis of decode index @p decode_index (caller-owned buffer, zero-copy under the buffer protocol).
  std::shared_ptr<Buffer> frame(int decode_index, uint32_t plane_stage_mask) {
    const Exclusive ex = exclusive();
    auto out = new_buffer();
    call_nogil("ovt_analysis_frame",
               [&] { return ovt_analysis_frame(a_, decode_index, plane_stage_mask, nullptr, out->out()); });
    return out;
  }

  /// Decode indices first..last in one native call; @p fn(bytes) gets each FrameAnalysis (a copy: the library's
  /// buffer is only valid during the callback) and may return False to stop. An exception from @p fn stops the range
  /// and is re-raised here (never thrown across the C ABI, §0.7 rule 8).
  void range(int first, int last, uint32_t plane_stage_mask, const py::function& fn) {
    const Exclusive ex = exclusive();
    RangeContext ctx{fn, {}, false};
    ovt_status s = OVT_OK;
    std::string diag;
    {
      const py::gil_scoped_release nogil;
      s = ovt_analysis_range(a_, first, last, plane_stage_mask, nullptr, &RangeContext::trampoline, &ctx);
      if (s != OVT_OK) {
        const char* json = ovt_last_error_json();
        diag = json != nullptr ? json : "null";
      }
    }
    if (ctx.error) {
      py::error_already_set e = std::move(*ctx.error);
      ctx.error.reset();
      throw e;  // NOLINT(cert-err09-cpp,cert-err61-cpp,misc-throw-by-value-catch-by-reference): the callable's error
    }
    if (s == OVT_E_CANCELLED && ctx.stopped) {
      return;
    }
    if (s != OVT_OK) {
      throw StatusError(s, std::string("ovt_analysis_range: ") + ovt_status_string(s), std::move(diag));
    }
  }

  /// A read-only NumPy view of plane @p blob_id; its base object is a PlaneHolder (see the file comment).
  py::object plane(const std::shared_ptr<Analysis>& self, const std::string& blob_id);

  [[nodiscard]] int live_views() const { return views_.load(); }
  void view_added() { ++views_; }
  void view_released() { --views_; }

 private:
  /// Held for the duration of a call that may reclaim planes or use the session: one thread, no live views.
  struct Exclusive {
    explicit Exclusive(Analysis& a)
        : stream_guard(*stream_ref(a.stream_).busy, "Stream"), self_guard(a.busy_, "Analysis") {
      if (a.views_.load() != 0) {
        // A view may only be waiting for the cycle collector (an exception traceback, a notebook's output history).
        py::module_::import("gc").attr("collect")();
      }
      if (const int live = a.views_.load(); live != 0) {
        throw std::runtime_error(
            std::to_string(live) +
            " plane view(s) of an earlier analysis are still alive, and the next analysis call reclaims their memory. "
            "Release them first: del the array (and any slice of it), or keep a copy with .copy(); an IPython/Jupyter "
            "Out[] or _ history entry also holds a view (%reset -f out, or del Out[n]); gc.collect() clears reference "
            "cycles");
      }
    }
    BusyGuard stream_guard;
    BusyGuard self_guard;
  };

  [[nodiscard]] Exclusive exclusive() { return Exclusive(*this); }

  struct RangeContext {
    py::function fn;
    std::optional<py::error_already_set> error;
    bool stopped;

    static int trampoline(const ovt_Buffer* fa, void* user) noexcept {
      auto* self = static_cast<RangeContext*>(user);
      try {
        const py::gil_scoped_acquire gil;
        try {
          const py::bytes copy(reinterpret_cast<const char*>(fa->data), fa->size);  // NOLINT(*-reinterpret-cast)
          const py::object keep_going = self->fn(copy);
          if (!keep_going.is_none() && !keep_going.cast<bool>()) {
            self->stopped = true;
            return 1;
          }
          return 0;
        } catch (py::error_already_set& e) {
          self->error.emplace(std::move(e));
          return 1;
        }
      } catch (...) {  // never throw across the C ABI (§0.7 rule 8)
        return 1;
      }
    }
  };

  py::object stream_;
  ovt_Analysis* a_;
  std::atomic<bool> busy_{false};
  std::atomic<int> views_{0};
};

/// The base object of a plane view: counts one live view in its Analysis and keeps the Analysis alive.
class PlaneHolder {
 public:
  explicit PlaneHolder(std::shared_ptr<Analysis> a) : a_(std::move(a)) { a_->view_added(); }
  PlaneHolder(const PlaneHolder&) = delete;
  PlaneHolder& operator=(const PlaneHolder&) = delete;
  PlaneHolder(PlaneHolder&&) = delete;
  PlaneHolder& operator=(PlaneHolder&&) = delete;
  ~PlaneHolder() { a_->view_released(); }

 private:
  std::shared_ptr<Analysis> a_;
};

py::object Analysis::plane(const std::shared_ptr<Analysis>& self, const std::string& blob_id) {
  const BusyGuard g(busy_, "Analysis");
  ovt_PlaneView pv{};
  pv.struct_size = sizeof(ovt_PlaneView);
  check(ovt_analysis_plane(a_, blob_id.c_str(), &pv), "ovt_analysis_plane");
  if (pv.data == nullptr) {
    return py::none();
  }
  const py::dtype dt = plane_dtype(pv);
  const std::vector<py::ssize_t> shape{static_cast<py::ssize_t>(pv.height), static_cast<py::ssize_t>(pv.width)};
  const std::vector<py::ssize_t> strides{static_cast<py::ssize_t>(pv.stride_bytes),
                                         static_cast<py::ssize_t>(pv.sample_bytes)};
  const py::object holder = py::cast(std::make_shared<PlaneHolder>(self));
  py::array arr(dt, shape, strides, pv.data, holder);
  arr.attr("setflags")(py::arg("write") = false);
  return arr;
}

}  // namespace

void register_analysis(py::module_& m) {
  // NOLINTNEXTLINE(bugprone-unused-raii): registering the class is the effect, as with every pybind11 class_
  py::class_<PlaneHolder, std::shared_ptr<PlaneHolder>>(m, "_PlaneHolder");

  py::class_<Analysis, std::shared_ptr<Analysis>>(m, "Analysis")
      .def_static("open", &Analysis::open, py::arg("stream"), py::arg("plugin") = py::none())
      .def_property_readonly("plugin_id", &Analysis::plugin_id)
      .def("frame", &Analysis::frame, py::arg("decode_index"), py::arg("plane_stage_mask") = 0)
      .def("range", &Analysis::range, py::arg("first"), py::arg("last"), py::arg("plane_stage_mask"), py::arg("fn"))
      .def(
          "plane", [](const std::shared_ptr<Analysis>& a, const std::string& blob) { return a->plane(a, blob); },
          py::arg("blob_id"))
      .def_property_readonly("live_views", &Analysis::live_views);
}

}  // namespace ovt_py

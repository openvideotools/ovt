// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ovt._core: pybind11 bindings over the OVT C API (chapter 12 §12.4.1, WI-4.540). Only <ovt/*.h> is included:
// the extension sees libovt_core through its exported C functions, never through C++ internals. The Python
// object model of §12.4.2 lives in python/ovt/*.py on top of these thin handle classes.
//
// Ownership (chapter 12 §12.3.1 rule 3): caller-owned ovt_Buffer results become Buffer objects that free the bytes
// with ovt_buffer_free() when the last Python reference (including any memoryview or numpy view) goes; buffers the
// library owns (ovt_container_tree, ovt_stream_index) are copied into bytes, because the next call may invalidate
// them. Handles keep their parents alive (Stream -> Container -> File) so they are closed in the order the C API
// requires. Pictures are reference counted (D4 b): a plane view holds the Picture object, whose destructor calls
// ovt_picture_release().
//
// Threads (§12.4.2 thread rule): the GIL is released around every C call that can block or report progress, and
// Stream/Decoder refuse a second concurrent caller with RuntimeError("... is busy in another thread").

#include <pybind11/functional.h>
#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ovt/ovt.h"

namespace py = pybind11;

namespace {

// ---- errors (§12.4.2 OvtError, FR-API-103) ----------------------------------------------------------------------

/// A failed C call: the status and the thread's last error, read right after the call (the next call clears it).
struct StatusError : std::runtime_error {
  StatusError(ovt_status s, const std::string& what, std::string diag)
      : std::runtime_error(what), status(s), diagnostic_json(std::move(diag)) {}
  ovt_status status;
  std::string diagnostic_json;
};

[[noreturn]] void raise_status(ovt_status s, const char* call) {
  const char* json = ovt_last_error_json();
  std::string diag = json != nullptr ? json : "null";
  throw StatusError(s, std::string(call) + ": " + ovt_status_string(s), std::move(diag));
}

void check(ovt_status s, const char* call) {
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

std::shared_ptr<Buffer> new_buffer() {
  return std::make_shared<Buffer>();
}

py::bytes copy_bytes(ovt_Buffer b) {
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

// ---- colour ------------------------------------------------------------------------------------------------------

py::dict color_dict(const ovt_ColorDescription& c) {
  py::dict d;
  d["primaries"] = c.primaries;
  d["transfer"] = c.transfer;
  d["matrix"] = c.matrix;
  d["full_range"] = c.full_range != 0;
  d["chroma_siting"] = c.chroma_siting;
  d["chroma_format"] = c.chroma_format;
  d["bit_depth"] = c.bit_depth;
  py::list prim;
  for (const auto& xy : c.mdcv_primaries) {
    prim.append(py::make_tuple(xy[0], xy[1]));
  }
  d["mdcv_primaries"] = prim;
  d["mdcv_white_point"] = py::make_tuple(c.mdcv_white_point[0], c.mdcv_white_point[1]);
  d["mdcv_max_luminance"] = c.mdcv_max_luminance;
  d["mdcv_min_luminance"] = c.mdcv_min_luminance;
  d["max_cll"] = c.max_cll;
  d["max_fall"] = c.max_fall;
  d["has_hdr10plus"] = c.has_hdr10plus != 0;
  d["has_dolby_vision"] = c.has_dolby_vision != 0;
  d["dv_profile"] = c.dv_profile;
  d["dv_level"] = c.dv_level;
  return d;
}

ovt_ColorDescription empty_color() {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  return c;
}

// ---- jobs: progress callbacks and cancellation -------------------------------------------------------------------

/// An ovt_Job whose progress callback calls a Python callable with (fraction, done, total, stage). The callback
/// runs on a library worker thread: it takes the GIL, and an exception from the callable (KeyboardInterrupt too)
/// cancels the job instead of crossing the C ABI (§0.7 rule 8); the call then fails with OVT_E_CANCELLED and the
/// stored exception is re-raised in its place.
class ProgressJob {
 public:
  explicit ProgressJob(std::optional<py::function> fn) : fn_(std::move(fn)) {
    check(ovt_job_create(&job_), "ovt_job_create");
    if (fn_) {
      ovt_job_set_progress_callback(job_, &ProgressJob::trampoline, this);
    }
  }
  ProgressJob(const ProgressJob&) = delete;
  ProgressJob& operator=(const ProgressJob&) = delete;
  ProgressJob(ProgressJob&&) = delete;
  ProgressJob& operator=(ProgressJob&&) = delete;
  ~ProgressJob() { ovt_job_free(job_); }

  [[nodiscard]] ovt_Job* get() const { return job_; }

  /// Re-raises an exception the callable threw, if any (call with the GIL held).
  void rethrow() {
    const std::lock_guard<std::mutex> lock(mu_);
    if (error_) {
      py::error_already_set e = std::move(*error_);
      error_.reset();
      throw e;  // NOLINT(cert-err09-cpp,cert-err61-cpp,misc-throw-by-value-catch-by-reference): the callable's error
    }
  }

 private:
  static void trampoline(const ovt_JobProgress* p, void* user) noexcept {
    auto* self = static_cast<ProgressJob*>(user);
    try {
      const py::gil_scoped_acquire gil;
      try {
        if (self->fn_) {
          (*self->fn_)(p->fraction, p->done, p->total, std::string(p->stage != nullptr ? p->stage : ""));
        }
      } catch (py::error_already_set& e) {
        const std::lock_guard<std::mutex> lock(self->mu_);
        if (!self->error_) {
          self->error_.emplace(std::move(e));
        }
        ovt_job_cancel(self->job_);
      }
    } catch (...) {  // never throw across the C ABI (§0.7 rule 8)
      ovt_job_cancel(self->job_);
    }
  }

  ovt_Job* job_ = nullptr;
  std::optional<py::function> fn_;
  std::mutex mu_;
  std::optional<py::error_already_set> error_;
};

// ---- handles -----------------------------------------------------------------------------------------------------

class File {
 public:
  explicit File(ovt_File* f) : f_(f) {}
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  File(File&&) = delete;
  File& operator=(File&&) = delete;
  ~File() { ovt_file_close(f_); }

  static std::shared_ptr<File> open(const std::string& path) {
    ovt_File* f = nullptr;
    call_nogil("ovt_file_open", [&] { return ovt_file_open(path.c_str(), &f); });
    return std::make_shared<File>(f);
  }
  static std::shared_ptr<File> open_fd(int fd, uint64_t size, bool take_ownership, const std::string& name) {
    ovt_File* f = nullptr;
    call_nogil("ovt_file_open_fd", [&] {
      return ovt_file_open_fd(fd, size, take_ownership ? 1 : 0, name.empty() ? nullptr : name.c_str(), &f);
    });
    return std::make_shared<File>(f);
  }

  [[nodiscard]] ovt_File* get() const { return f_; }
  [[nodiscard]] uint64_t size() const { return ovt_file_size(f_); }
  [[nodiscard]] std::string display_name() const {
    const char* n = ovt_file_display_name(f_);
    return n != nullptr ? n : "";
  }
  [[nodiscard]] py::bytes read(uint64_t offset, size_t len) const {
    std::string out(len, '\0');
    size_t got = 0;
    call_nogil("ovt_file_read", [&] {
      return ovt_file_read(f_, offset, reinterpret_cast<uint8_t*>(out.data()),  // NOLINT(*-reinterpret-cast)
                           len, &got);
    });
    out.resize(got);
    return out;
  }

 private:
  ovt_File* f_;
};

class Container {
 public:
  Container(std::shared_ptr<File> file, ovt_Container* c) : file_(std::move(file)), c_(c) {}
  Container(const Container&) = delete;
  Container& operator=(const Container&) = delete;
  Container(Container&&) = delete;
  Container& operator=(Container&&) = delete;
  ~Container() { ovt_container_close(c_); }

  static std::shared_ptr<Container> open(const std::shared_ptr<File>& file, const std::optional<std::string>& format,
                                         const std::optional<std::string>& raw,
                                         const std::optional<std::string>& codec) {
    ovt_Container* c = nullptr;
    if (format) {
      call_nogil("ovt_container_open_format", [&] {
        return ovt_container_open_format(file->get(), format->c_str(), raw ? raw->c_str() : nullptr,
                                         codec ? codec->c_str() : nullptr, &c);
      });
    } else {
      call_nogil("ovt_container_open", [&] { return ovt_container_open(file->get(), &c); });
    }
    return std::make_shared<Container>(file, c);
  }

  [[nodiscard]] ovt_Container* get() const { return c_; }
  [[nodiscard]] const std::shared_ptr<File>& file() const { return file_; }
  [[nodiscard]] std::string format() const {
    const char* f = ovt_container_format(c_);
    return f != nullptr ? f : "";
  }
  [[nodiscard]] uint64_t size() const { return ovt_container_size(c_); }
  [[nodiscard]] int track_count() const { return ovt_container_track_count(c_); }
  [[nodiscard]] py::bytes tree() const { return copy_bytes(ovt_container_tree(c_)); }
  void expand(uint64_t box_offset) const {
    call_nogil("ovt_container_expand", [&] { return ovt_container_expand(c_, box_offset); });
  }
  void expand_all() const {
    call_nogil("ovt_container_expand_all", [&] { return ovt_container_expand_all(c_, nullptr); });
  }

  template <typename F>
  std::shared_ptr<Buffer> buffer_call(const char* name, F&& f) const {
    auto b = new_buffer();
    call_nogil(name, [&] { return f(b->out()); });
    return b;
  }

  [[nodiscard]] std::pair<std::shared_ptr<Buffer>, py::dict> hdr_metadata(int track) const {
    ovt_ColorDescription color = empty_color();
    auto b = buffer_call("ovt_container_hdr_metadata",
                         [&](ovt_Buffer* o) { return ovt_container_hdr_metadata(c_, track, nullptr, o, &color); });
    return {b, color_dict(color)};
  }

 private:
  std::shared_ptr<File> file_;
  ovt_Container* c_;
};

class Stream {
 public:
  Stream(std::shared_ptr<Container> container, ovt_Stream* s) : container_(std::move(container)), s_(s) {}
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  Stream(Stream&&) = delete;
  Stream& operator=(Stream&&) = delete;
  ~Stream() { ovt_stream_close(s_); }

  static std::shared_ptr<Stream> open(const std::shared_ptr<Container>& c, int track) {
    ovt_Stream* s = nullptr;
    call_nogil("ovt_stream_open", [&] { return ovt_stream_open(c->get(), track, &s); });
    return std::make_shared<Stream>(c, s);
  }

  [[nodiscard]] ovt_Stream* get() const { return s_; }
  std::atomic<bool>& busy() { return busy_; }
  [[nodiscard]] int codec() const { return ovt_stream_codec(s_); }

  void set_index_flags(uint32_t flags) {
    const BusyGuard g(busy_, "Stream");
    check(ovt_stream_set_index_flags(s_, flags), "ovt_stream_set_index_flags");
  }

  /// Builds the index; returns nothing (index() reads the handle's copy). @p progress may be None.
  void build_index(std::optional<py::function> progress) {
    const BusyGuard g(busy_, "Stream");
    ProgressJob job(std::move(progress));
    ovt_status s = OVT_OK;
    std::string diag;
    {
      const py::gil_scoped_release nogil;
      ovt_Buffer out{};
      s = ovt_stream_build_index(s_, job.get(), &out);
      if (s != OVT_OK) {
        const char* json = ovt_last_error_json();
        diag = json != nullptr ? json : "null";
      }
      ovt_buffer_free(&out);
    }
    job.rethrow();
    if (s != OVT_OK) {
      throw StatusError(s, std::string("ovt_stream_build_index: ") + ovt_status_string(s), std::move(diag));
    }
  }

  py::bytes index() {
    const BusyGuard g(busy_, "Stream");
    return copy_bytes(ovt_stream_index(s_));
  }

  template <typename F>
  std::shared_ptr<Buffer> buffer_call(const char* name, F&& f) {
    const BusyGuard g(busy_, "Stream");
    auto b = new_buffer();
    call_nogil(name, [&] { return f(b->out()); });
    return b;
  }

  std::pair<std::shared_ptr<Buffer>, std::shared_ptr<Buffer>> unit_bytes(uint32_t unit) {
    const BusyGuard g(busy_, "Stream");
    auto raw = new_buffer();
    auto rbsp = new_buffer();
    call_nogil("ovt_stream_unit_bytes", [&] { return ovt_stream_unit_bytes(s_, unit, raw->out(), rbsp->out()); });
    return {raw, rbsp};
  }

  py::dict color() {
    const BusyGuard g(busy_, "Stream");
    ovt_ColorDescription c = empty_color();
    call_nogil("ovt_stream_color", [&] { return ovt_stream_color(s_, &c); });
    return color_dict(c);
  }

 private:
  std::shared_ptr<Container> container_;
  ovt_Stream* s_;
  std::atomic<bool> busy_{false};
};

/// One reference to an ovt_Picture (D4 b); the planes stay valid until this object and every view are gone.
class Picture {
 public:
  explicit Picture(ovt_Picture* p) : p_(p) {}
  Picture(const Picture&) = delete;
  Picture& operator=(const Picture&) = delete;
  Picture(Picture&&) = delete;
  Picture& operator=(Picture&&) = delete;
  ~Picture() { ovt_picture_release(p_); }
  [[nodiscard]] const ovt_Picture& pic() const { return *p_; }

 private:
  ovt_Picture* p_;
};

/// A read-only numpy view of plane @p index whose base object is the Picture (so `del pic` keeps it alive).
py::object plane_view(const py::object& self, int index) {
  const auto& pic = self.cast<const Picture&>().pic();
  if (index < 0 || index > 2) {
    throw py::index_error("plane index must be 0, 1 or 2");
  }
  const ovt_PlaneView& pv = pic.planes[index];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
  if (pv.data == nullptr) {
    return py::none();
  }
  py::dtype dt;
  if (pv.sample_bytes == 1) {
    dt = py::dtype::of<uint8_t>();
  } else if (pv.sample_bytes == 2) {
    dt = pv.is_signed != 0 ? py::dtype::of<int16_t>() : py::dtype::of<uint16_t>();
  } else if (pv.sample_bytes == 4) {
    dt = pv.is_signed != 0 ? py::dtype::of<int32_t>() : py::dtype::of<uint32_t>();
  } else {
    throw std::runtime_error("unsupported plane sample size");
  }
  const std::vector<py::ssize_t> shape{static_cast<py::ssize_t>(pv.height), static_cast<py::ssize_t>(pv.width)};
  const std::vector<py::ssize_t> strides{static_cast<py::ssize_t>(pv.stride_bytes),
                                         static_cast<py::ssize_t>(pv.sample_bytes)};
  py::array arr(dt, shape, strides, pv.data, self);
  arr.attr("setflags")(py::arg("write") = false);
  return arr;
}

class Decoder {
 public:
  Decoder(std::shared_ptr<Stream> stream, ovt_Decoder* d) : stream_(std::move(stream)), d_(d) {}
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;
  Decoder(Decoder&&) = delete;
  Decoder& operator=(Decoder&&) = delete;
  ~Decoder() { ovt_decoder_close(d_); }

  static std::shared_ptr<Decoder> open(const std::shared_ptr<Stream>& s, int prefer_hw,
                                       const std::optional<std::string>& id) {
    const BusyGuard g(s->busy(), "Stream");
    ovt_Decoder* d = nullptr;
    if (id) {
      call_nogil("ovt_decoder_open_with", [&] { return ovt_decoder_open_with(s->get(), id->c_str(), &d); });
    } else {
      call_nogil("ovt_decoder_open", [&] { return ovt_decoder_open(s->get(), prefer_hw, &d); });
    }
    return std::make_shared<Decoder>(s, d);
  }

  [[nodiscard]] std::string id() const { return ovt_decoder_id(d_); }
  void seek(int display_index) {
    const BusyGuard g(busy_, "Decoder");
    const BusyGuard gs(stream_->busy(), "Stream");  // the decoder reads the Stream's index and unit bytes
    call_nogil("ovt_decoder_seek", [&] { return ovt_decoder_seek(d_, display_index); });
  }
  std::shared_ptr<Picture> next() {
    const BusyGuard g(busy_, "Decoder");
    const BusyGuard gs(stream_->busy(), "Stream");  // the decoder reads the Stream's index and unit bytes
    ovt_Picture* p = nullptr;
    call_nogil("ovt_decoder_next", [&] { return ovt_decoder_next(d_, &p); });
    return p != nullptr ? std::make_shared<Picture>(p) : nullptr;
  }
  std::shared_ptr<Picture> frame(int display_index) {
    const BusyGuard g(busy_, "Decoder");
    const BusyGuard gs(stream_->busy(), "Stream");  // the decoder reads the Stream's index and unit bytes
    ovt_Picture* p = nullptr;
    call_nogil("ovt_decoder_frame", [&] { return ovt_decoder_frame(d_, display_index, &p); });
    return std::make_shared<Picture>(p);
  }

 private:
  std::shared_ptr<Stream> stream_;
  ovt_Decoder* d_;
  std::atomic<bool> busy_{false};
};

// ---- logging -----------------------------------------------------------------------------------------------------

std::mutex g_log_mu;
py::object* g_logger = nullptr;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): process-wide sink

void log_trampoline(int level, const char* module, const char* msg, void* /*user*/) noexcept {
  if (Py_IsInitialized() == 0) {
    return;
  }
  try {
    const py::gil_scoped_acquire gil;
    const std::lock_guard<std::mutex> lock(g_log_mu);
    if (g_logger == nullptr) {
      return;
    }
    try {
      (*g_logger)(level, module != nullptr ? module : "", msg != nullptr ? msg : "");
    } catch (py::error_already_set& e) {
      e.discard_as_unraisable("ovt logger");
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch): never throw across the C ABI (§0.7 rule 8)
  }
}

void set_logger(const std::optional<py::function>& fn) {
  if (fn) {
    {
      const std::lock_guard<std::mutex> lock(g_log_mu);
      delete g_logger;                 // NOLINT(cppcoreguidelines-owning-memory)
      g_logger = new py::object(*fn);  // NOLINT(cppcoreguidelines-owning-memory)
    }
    ovt_set_logger(&log_trampoline, nullptr);
  } else {
    ovt_set_logger(nullptr, nullptr);
    const std::lock_guard<std::mutex> lock(g_log_mu);
    delete g_logger;  // NOLINT(cppcoreguidelines-owning-memory)
    g_logger = nullptr;
  }
}

}  // namespace

PYBIND11_MODULE(_core, m) {  // NOLINT(misc-use-anonymous-namespace,readability-function-cognitive-complexity)
  m.doc() = "OVT C API bindings (chapter 12 §12.4.1). Use the ovt package, not this module.";
  check(ovt_check_version(OVT_API_VERSION), "ovt_check_version");

  // Python's exception classes live in ovt._errors; the translator raises the subclass named by the status.
  // NOLINTNEXTLINE(performance-unnecessary-value-param): pybind11's translator signature takes it by value
  py::register_exception_translator([](std::exception_ptr p) {
    try {
      if (p) {
        std::rethrow_exception(p);
      }
    } catch (const StatusError& e) {
      const py::object errors = py::module_::import("ovt._errors");
      const py::object exc = errors.attr("_from_status")(ovt_status_string(e.status), e.what(), e.diagnostic_json);
      PyErr_SetObject(reinterpret_cast<PyObject*>(Py_TYPE(exc.ptr())),  // NOLINT(*-reinterpret-cast)
                      exc.ptr());
    }
  });

  m.attr("API_VERSION") = py::make_tuple(OVT_API_VERSION_MAJOR, OVT_API_VERSION_MINOR, OVT_API_VERSION_PATCH);
  m.def("version_string", [] { return std::string(ovt_version_string()); });
  m.def("build_info_json", [] { return std::string(ovt_build_info_json()); });
  m.def(
      "status_string", [](int s) { return std::string(ovt_status_string(static_cast<ovt_status>(s))); },
      py::arg("status"));
  m.def("last_error_json", [] { return std::string(ovt_last_error_json()); });
  m.def("set_thread_count", [](int n) { check(ovt_set_thread_count(n), "ovt_set_thread_count"); }, py::arg("threads"));
  m.def("thread_count", [] { return ovt_thread_count(); });
  m.def("set_log_level", [](int level) { ovt_set_log_level(level); }, py::arg("level"));
  m.def("set_logger", &set_logger, py::arg("fn"));
  m.def(
      "fb_to_json",
      [](const py::buffer& fb, const std::string& root_type, bool pretty) {
        const py::buffer_info info = fb.request();
        auto out = new_buffer();
        call_nogil("ovt_fb_to_json", [&] {
          return ovt_fb_to_json(static_cast<const uint8_t*>(info.ptr), static_cast<size_t>(info.size * info.itemsize),
                                root_type.c_str(), pretty ? 1 : 0, out->out());
        });
        return std::string(reinterpret_cast<const char*>(out->data()), out->size());  // NOLINT(*-reinterpret-cast)
      },
      py::arg("fb"), py::arg("root_type"), py::arg("pretty") = false);
  m.def(
      "syntax_trace",
      [](const py::buffer& fb) {
        const py::buffer_info info = fb.request();
        auto out = new_buffer();
        call_nogil("ovt_syntax_trace", [&] {
          return ovt_syntax_trace(static_cast<const uint8_t*>(info.ptr), static_cast<size_t>(info.size * info.itemsize),
                                  out->out());
        });
        return std::string(reinterpret_cast<const char*>(out->data()), out->size());  // NOLINT(*-reinterpret-cast)
      },
      py::arg("fb"));

  py::class_<Buffer, std::shared_ptr<Buffer>>(m, "Buffer", py::buffer_protocol())
      .def_buffer([](const Buffer& b) {
        return py::buffer_info(const_cast<uint8_t*>(b.data()),  // NOLINT(cppcoreguidelines-pro-type-const-cast)
                               1, py::format_descriptor<uint8_t>::format(), 1, {static_cast<py::ssize_t>(b.size())},
                               {1}, /*readonly=*/true);
      })
      .def("__len__", &Buffer::size)
      .def("__bytes__", [](const Buffer& b) { return copy_bytes(ovt_Buffer{b.data(), b.size()}); });

  py::class_<File, std::shared_ptr<File>>(m, "File")
      .def_static("open", &File::open, py::arg("path"))
      .def_static("open_fd", &File::open_fd, py::arg("fd"), py::arg("size") = 0, py::arg("take_ownership") = false,
                  py::arg("display_name") = "")
      .def_property_readonly("size", &File::size)
      .def_property_readonly("display_name", &File::display_name)
      .def("read", &File::read, py::arg("offset"), py::arg("length"));

  py::class_<Container, std::shared_ptr<Container>>(m, "Container")
      .def_static("open", &Container::open, py::arg("file"), py::arg("format") = py::none(),
                  py::arg("raw") = py::none(), py::arg("codec") = py::none())
      .def_property_readonly("file", &Container::file)
      .def_property_readonly("format", &Container::format)
      .def_property_readonly("size", &Container::size)
      .def_property_readonly("track_count", &Container::track_count)
      .def("tree", &Container::tree)
      .def("expand", &Container::expand, py::arg("box_offset"))
      .def("expand_all", &Container::expand_all)
      .def(
          "track_info",
          [](const Container& c, int t) {
            return c.buffer_call("ovt_container_track_info",
                                 [&](ovt_Buffer* o) { return ovt_container_track_info(c.get(), t, o); });
          },
          py::arg("track"))
      .def(
          "sample_table",
          [](const Container& c, int t, uint32_t first, uint32_t count) {
            return c.buffer_call("ovt_container_sample_table", [&](ovt_Buffer* o) {
              return ovt_container_sample_table(c.get(), t, first, count, o);
            });
          },
          py::arg("track"), py::arg("first") = 0, py::arg("count") = 0)
      .def(
          "fragments",
          [](const Container& c, int t) {
            return c.buffer_call("ovt_container_fragments",
                                 [&](ovt_Buffer* o) { return ovt_container_fragments(c.get(), t, nullptr, o); });
          },
          py::arg("track"))
      .def("hdr_metadata", &Container::hdr_metadata, py::arg("track"))
      .def("validate", [](const Container& c) {
        return c.buffer_call("ovt_container_validate",
                             [&](ovt_Buffer* o) { return ovt_container_validate(c.get(), o); });
      });

  py::class_<Stream, std::shared_ptr<Stream>>(m, "Stream")
      .def_static("open", &Stream::open, py::arg("container"), py::arg("track") = -1)
      .def_property_readonly("codec", &Stream::codec)
      .def("set_index_flags", &Stream::set_index_flags, py::arg("flags"))
      .def("build_index", &Stream::build_index, py::arg("progress") = py::none())
      .def("index", &Stream::index)
      .def(
          "rap_before", [](const Stream& s, int i) { return ovt_stream_rap_before(s.get(), i); },
          py::arg("decode_index"))
      .def("unit_bytes", &Stream::unit_bytes, py::arg("unit"))
      .def(
          "unit_syntax",
          [](Stream& s, uint32_t u) {
            return s.buffer_call("ovt_stream_unit_syntax",
                                 [&](ovt_Buffer* o) { return ovt_stream_unit_syntax(s.get(), u, o); });
          },
          py::arg("unit"))
      .def("color", &Stream::color);

  py::class_<Picture, std::shared_ptr<Picture>>(m, "Picture")
      .def("plane", &plane_view, py::arg("index"))
      .def_property_readonly("chroma_format", [](const Picture& p) { return p.pic().chroma_format; })
      .def_property_readonly("color", [](const Picture& p) { return color_dict(p.pic().color); })
      .def_property_readonly(
          "id", [](const Picture& p) { return py::make_tuple(p.pic().id.decode_index, p.pic().id.display_index); })
      .def_property_readonly("pts", [](const Picture& p) { return p.pic().pts; })
      .def_property_readonly(
          "timebase", [](const Picture& p) { return py::make_tuple(p.pic().timebase_num, p.pic().timebase_den); })
      .def_property_readonly("crop",
                             [](const Picture& p) {
                               const auto& q = p.pic();
                               return py::make_tuple(q.crop_x, q.crop_y, q.crop_w, q.crop_h);
                             })
      .def_property_readonly("hw_decoded", [](const Picture& p) { return p.pic().hw_decoded != 0; });

  py::class_<Decoder, std::shared_ptr<Decoder>>(m, "Decoder")
      .def_static("open", &Decoder::open, py::arg("stream"), py::arg("prefer_hw") = 0, py::arg("id") = py::none())
      .def_property_readonly("id", &Decoder::id)
      .def("seek", &Decoder::seek, py::arg("display_index"))
      .def("next", &Decoder::next)
      .def("frame", &Decoder::frame, py::arg("display_index"));

  // Drop the Python logger before the interpreter goes away; a late library log line then finds no sink.
  py::module_::import("atexit").attr("register")(py::cpp_function([] { set_logger(std::nullopt); }));
}

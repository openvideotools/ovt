// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/jobs.h entry points (chapter 12 §12.3.5, WI-1.512). No exception leaves these functions (§12.3.1
// rule 8): every one that calls into the jobs module enters the boundary guard (WI-1.511b). ovt_job_cancel and
// ovt_job_is_cancelled stay trivial, so that a signal handler may call them.

#include <new>

#include "api/last_error.hpp"
#include "jobs/job_internal.hpp"
#include "ovt/jobs.h"

extern "C" {

OVT_API ovt_status ovt_job_create(ovt_Job** out) noexcept {
  return ovt::api::guarded("jobs", [&] {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = new (std::nothrow) ovt_Job();
    return *out != nullptr ? OVT_OK : OVT_E_NOMEM;
  });
}

OVT_API void ovt_job_set_progress_callback(ovt_Job* job, ovt_progress_fn fn, void* user) noexcept {
  (void)ovt::api::guarded("jobs", [&] {
    if (job != nullptr) {
      ovt::jobs::set_callback(*job, fn, user);
    }
    return OVT_OK;
  });
}

// Only an atomic store: callable from any thread and from a signal handler (WI-1.512 notes).
OVT_API void ovt_job_cancel(ovt_Job* job) noexcept {
  if (job != nullptr) {
    job->cancel.request();
  }
}

OVT_API int ovt_job_is_cancelled(const ovt_Job* job) noexcept {
  return job != nullptr && job->cancel.requested() ? 1 : 0;
}

OVT_API void ovt_job_progress(const ovt_Job* job, ovt_JobProgress* out) noexcept {
  (void)ovt::api::guarded("jobs", [&] {
    if (job != nullptr && out != nullptr) {
      ovt::jobs::snapshot(*job, *out);
    }
    return OVT_OK;
  });
}

OVT_API void ovt_job_reset(ovt_Job* job) noexcept {
  (void)ovt::api::guarded("jobs", [&] {
    if (job != nullptr) {
      ovt::jobs::reset(*job);
    }
    return OVT_OK;
  });
}

OVT_API void ovt_job_free(ovt_Job* job) noexcept {
  delete job;  // NOLINT(cppcoreguidelines-owning-memory): C handle
}

OVT_API ovt_status ovt_set_thread_count(int threads) noexcept {
  return ovt::api::guarded("jobs", [&] { return ovt::jobs::detail::set_global_thread_count(threads); });
}

OVT_API int ovt_thread_count(void) noexcept {
  return ovt::api::guarded_or("jobs", 0, [] { return ovt::jobs::detail::global_thread_count(); });
}

}  // extern "C"

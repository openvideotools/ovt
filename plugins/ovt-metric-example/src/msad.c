/* SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
 * SPDX-License-Identifier: MIT */
/*
 * libovt_metric_msad: an example third-party metric plugin for Open Video Tools (WI-3.318).
 *
 * The metric is the mean absolute difference between the reference and the distorted picture, per plane, divided
 * by the largest sample value of the bit depth, so that every value lies in [0, 1] and 0 means identical:
 *
 *     msad(plane) = sum over the plane of |ref - dist|  /  (width * height * (2^bit_depth - 1))
 *
 * `values` of a frame score are [Y, U, V] (or [Y] for a 4:0:0 picture); finish() returns the same three means over
 * all scored frames as the sequence-level score.
 *
 * This file is written in C11 and includes nothing but ovt/abi/metric_v1.h and the small writer in fbmin.h, to show
 * that the ABI is usable without any OVT C++ header and without linking libovt-core. Read it next to
 * docs/dev/metric_plugins.md, which explains every step.
 *
 * Determinism: the sums are exact 64-bit integers and each plane value is one division, so the same input gives
 * the same bytes on every machine and thread count. The running sequence sums add per-frame doubles in the host's
 * pair order (ABI rule 2), which is fixed.
 */
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fbmin.h"
#include "ovt/abi/metric_v1.h"

/* Field positions (slots) in core/schema/ovt_metrics.fbs, counted from 0 in declaration order. */
enum {
  DESC_ID = 0,
  DESC_DISPLAY_NAME,
  DESC_KIND,
  DESC_DOMAIN,
  DESC_PER_PLANE,
  DESC_HIGHER_IS_BETTER,
  DESC_RANGE_MIN,
  DESC_RANGE_MAX,
  DESC_TEMPORAL_UNIT_FRAMES,
  DESC_OUTPUTS,
  DESC_LICENSE,
  DESC_VERSION,
  DESC_SLOTS
};
enum { SCORE_FRAME = 0, SCORE_VALUES, SCORE_SLOTS = 8 }; /* FrameScore has 8 fields; we only write the first two */

#define MSAD_KIND_FULL_REFERENCE 0 /* ovt.fb.MetricKind */

/* ---- The descriptor ---------------------------------------------------------------------------------------- */

/* Built once, on first use, into a static buffer. The state variable makes that safe if the host calls
 * descriptor() from two threads at the same moment: 0 = not built, 1 = being built, 2 = ready. */
static _Alignas(8) uint8_t g_descriptor[512];
static size_t g_descriptor_size;
static atomic_int g_descriptor_state;

static void build_descriptor(void) {
  static const char* const outputs[] = {"score"};
  fb_writer w;
  fb_table t;
  fb_init(&w, g_descriptor, sizeof g_descriptor);
  fb_start(&w);
  fb_begin_table(&w, &t, DESC_SLOTS);
  fb_add_ref(&w, &t, DESC_ID);
  fb_add_ref(&w, &t, DESC_DISPLAY_NAME);
  const uint8_t kind = MSAD_KIND_FULL_REFERENCE;
  fb_add_scalar(&w, &t, DESC_KIND, &kind, 1);
  const uint8_t domain = OVT_METRIC_DOMAIN_CODE_VALUE; /* we score the code values as decoded */
  fb_add_scalar(&w, &t, DESC_DOMAIN, &domain, 1);
  const uint8_t per_plane = 1;
  fb_add_scalar(&w, &t, DESC_PER_PLANE, &per_plane, 1);
  /* higher_is_better is false = the schema default, so the field is simply left out. */
  const double range_min = 0.0;
  const double range_max = 1.0;
  fb_add_scalar(&w, &t, DESC_RANGE_MIN, &range_min, 8);
  fb_add_scalar(&w, &t, DESC_RANGE_MAX, &range_max, 8);
  const uint32_t unit = 1; /* one FrameScore per frame pair */
  fb_add_scalar(&w, &t, DESC_TEMPORAL_UNIT_FRAMES, &unit, 4);
  fb_add_ref(&w, &t, DESC_OUTPUTS);
  fb_add_ref(&w, &t, DESC_LICENSE);
  fb_add_ref(&w, &t, DESC_VERSION);
  fb_end_table(&w, &t);
  /* The file is libovt_metric_<id> with this id, so libovt_metric_msad (ch. 9 §9.2.2; the host rejects a mismatch). */
  fb_resolve(&w, t.ref_pos[DESC_ID], fb_string(&w, "msad")); /* must equal <id> of libovt_metric_<id> */
  fb_resolve(&w, t.ref_pos[DESC_DISPLAY_NAME], fb_string(&w, "Mean absolute difference (example plugin)"));
  fb_resolve(&w, t.ref_pos[DESC_OUTPUTS], fb_string_vector(&w, outputs, 1));
  fb_resolve(&w, t.ref_pos[DESC_LICENSE], fb_string(&w, "MIT"));
  fb_resolve(&w, t.ref_pos[DESC_VERSION], fb_string(&w, "1.0.0"));
  g_descriptor_size = fb_ok(&w) ? fb_finish(&w, &t) : 0;
}

static ovt_Buffer msad_descriptor(void) {
  int expected = 0;
  if (atomic_compare_exchange_strong(&g_descriptor_state, &expected, 1)) {
    build_descriptor();
    atomic_store(&g_descriptor_state, 2);
  } else {
    while (atomic_load(&g_descriptor_state) != 2) { /* another thread is building it: a few microseconds */
    }
  }
  ovt_Buffer b = {g_descriptor, g_descriptor_size}; /* size 0 = the host rejects the plugin */
  return b;
}

/* ---- One metric instance ------------------------------------------------------------------------------------ */

struct ovt_Metric {
  double sum[3];   /* running sums of the per-frame plane values, for the sequence score */
  uint32_t planes; /* planes seen in the first frame; later frames must match */
  uint64_t frames;
  /* The FrameScore returned by score()/finish() is owned by the instance until the next call (ABI rule 4). */
  _Alignas(8) uint8_t out[160];
};

/* options_json must be a JSON object, and unknown keys are an error (ABI rule 6). msad has no options, so only
 * "{}" (with optional white space), a NULL pointer or an empty string are accepted. A plugin with options parses
 * them here and returns OVT_E_INVALID_ARG for a key it does not know. */
static int options_ok(const char* json) {
  if (json == NULL) {
    return 1;
  }
  const char* p = json;
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
    ++p;
  }
  if (*p == '\0') {
    return 1;
  }
  if (*p++ != '{') {
    return 0;
  }
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
    ++p;
  }
  if (*p++ != '}') {
    return 0;
  }
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
    ++p;
  }
  return *p == '\0';
}

static ovt_status msad_create(const char* options_json, ovt_Metric** out) {
  if (out == NULL) {
    return OVT_E_INVALID_ARG;
  }
  *out = NULL;
  if (!options_ok(options_json)) {
    return OVT_E_INVALID_ARG;
  }
  ovt_Metric* m = (ovt_Metric*)calloc(1, sizeof *m);
  if (m == NULL) {
    return OVT_E_NOMEM;
  }
  *out = m;
  return OVT_OK;
}

static void msad_destroy(ovt_Metric* m) {
  free(m);
}

/* Validates one picture the host delivered. The host already normalised both pictures into the descriptor's domain
 * and to the same size, but a plugin should still refuse input it cannot score instead of reading out of bounds. */
static int planes_ok(const ovt_MetricPlanes* p) {
  if (p == NULL || p->struct_size < sizeof(ovt_MetricPlanes) || (p->planes != 1 && p->planes != 3) ||
      p->domain != OVT_METRIC_DOMAIN_CODE_VALUE || p->sample_format != OVT_METRIC_SAMPLE_UINT || p->bit_depth < 8 ||
      p->bit_depth > 16 || (p->sample_bytes != 1 && p->sample_bytes != 2) ||
      (p->bit_depth > 8) != (p->sample_bytes == 2)) {
    return 0;
  }
  for (unsigned i = 0; i < p->planes; ++i) {
    if (p->data[i] == NULL || p->width[i] == 0 || p->height[i] == 0 ||
        p->stride_bytes[i] < (int32_t)(p->width[i] * p->sample_bytes)) {
      return 0;
    }
  }
  return 1;
}

static int same_geometry(const ovt_MetricPlanes* a, const ovt_MetricPlanes* b) {
  if (a->planes != b->planes || a->bit_depth != b->bit_depth) {
    return 0;
  }
  for (unsigned i = 0; i < a->planes; ++i) {
    if (a->width[i] != b->width[i] || a->height[i] != b->height[i]) {
      return 0;
    }
  }
  return 1;
}

/* Sum of |a - b| over one plane, exact in 64 bits (a 16-bit 8K plane sums to well under 2^63). */
static uint64_t plane_sad(const ovt_MetricPlanes* a, const ovt_MetricPlanes* b, unsigned i) {
  uint64_t sad = 0;
  for (uint32_t y = 0; y < a->height[i]; ++y) {
    const uint8_t* ra = a->data[i] + (size_t)y * (size_t)a->stride_bytes[i];
    const uint8_t* rb = b->data[i] + (size_t)y * (size_t)b->stride_bytes[i];
    if (a->sample_bytes == 1) {
      for (uint32_t x = 0; x < a->width[i]; ++x) {
        sad += (uint64_t)(ra[x] > rb[x] ? ra[x] - rb[x] : rb[x] - ra[x]);
      }
    } else { /* 16-bit little-endian, assembled byte by byte so that alignment and endianness never matter */
      for (uint32_t x = 0; x < a->width[i]; ++x) {
        const int va = ra[2 * x] | (ra[2 * x + 1] << 8);
        const int vb = rb[2 * x] | (rb[2 * x + 1] << 8);
        sad += (uint64_t)(va > vb ? va - vb : vb - va);
      }
    }
  }
  return sad;
}

/* Writes a FrameScore with `values` (and, for a per-frame score, `frame`) into the instance's buffer. */
static ovt_status write_score(ovt_Metric* m, const double* values, uint32_t n, const ovt_FrameId* frame,
                              ovt_Buffer* out) {
  fb_writer w;
  fb_table t;
  fb_init(&w, m->out, sizeof m->out);
  fb_start(&w);
  fb_begin_table(&w, &t, SCORE_SLOTS);
  if (frame != NULL) {
    const int32_t id[2] = {frame->decode_index, frame->display_index}; /* struct FrameId, 8 bytes, 4-aligned */
    fb_add_struct(&w, &t, SCORE_FRAME, id, sizeof id, 4);
  }
  fb_add_ref(&w, &t, SCORE_VALUES);
  fb_end_table(&w, &t);
  fb_resolve(&w, t.ref_pos[SCORE_VALUES], fb_double_vector(&w, values, n));
  if (!fb_ok(&w)) {
    return OVT_E_INTERNAL;
  }
  out->data = m->out;
  out->size = fb_finish(&w, &t);
  return OVT_OK;
}

static ovt_status msad_score(ovt_Metric* m, const ovt_MetricPlanes* ref, const ovt_MetricPlanes* dist, ovt_FrameId id,
                             ovt_Buffer* out) {
  if (m == NULL || out == NULL) {
    return OVT_E_INVALID_ARG;
  }
  out->data = NULL;
  out->size = 0;
  if (!planes_ok(ref) || !planes_ok(dist) || !same_geometry(ref, dist) ||
      (m->frames != 0 && m->planes != ref->planes)) {
    return OVT_E_INVALID_ARG;
  }
  const double max_value = (double)((1u << ref->bit_depth) - 1u);
  double values[3] = {0.0, 0.0, 0.0};
  for (unsigned i = 0; i < ref->planes; ++i) {
    const double samples = (double)ref->width[i] * (double)ref->height[i];
    values[i] = (double)plane_sad(ref, dist, i) / (samples * max_value);
  }
  const ovt_status st = write_score(m, values, ref->planes, &id, out);
  if (st != OVT_OK) {
    return st;
  }
  m->planes = ref->planes;
  for (unsigned i = 0; i < ref->planes; ++i) {
    m->sum[i] += values[i];
  }
  ++m->frames;
  return OVT_OK;
}

/* The sequence score: the mean of every plane over all frames, `frame` left out (ABI rule 3). */
static ovt_status msad_finish(ovt_Metric* m, ovt_Buffer* out) {
  if (m == NULL || out == NULL) {
    return OVT_E_INVALID_ARG;
  }
  out->data = NULL;
  out->size = 0;
  if (m->frames == 0) {
    return OVT_OK; /* nothing was scored, so there is no sequence score */
  }
  double values[3] = {0.0, 0.0, 0.0};
  for (unsigned i = 0; i < m->planes; ++i) {
    values[i] = m->sum[i] / (double)m->frames;
  }
  return write_score(m, values, m->planes, NULL, out);
}

/* ---- The one exported symbol -------------------------------------------------------------------------------- */

static const ovt_MetricApi k_api = {
    sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, msad_descriptor, msad_create, msad_destroy, msad_score, msad_finish,
};

const ovt_MetricApi* ovt_metric_v1(void) {
  return &k_api;
}

/* SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
 * SPDX-License-Identifier: MIT */
/*
 * fbmin.h: a deliberately tiny FlatBuffers writer in C11, enough for the two buffers a metric plugin returns.
 *
 * Why it exists: ovt_MetricApi.descriptor() and score() return FlatBuffers (core/schema/ovt_metrics.fbs), and a
 * plugin written in C cannot use the C++ builder. If you write your plugin in C++, use the generated
 * `ovt_metrics_generated.h` and flatbuffers::FlatBufferBuilder instead and ignore this file.
 *
 * What it does, in one paragraph: it writes the buffer front to back, which the format allows. Layout:
 *   [root offset][vtable][table][strings, vectors ...]
 * A table field that points at a string or vector is written as a 4-byte placeholder; once the child exists, its
 * position is known and the placeholder is patched with the distance to it (an offset always points forward). Every
 * scalar is aligned to its own size relative to the start of the buffer, so the buffer start must itself be
 * 8-byte aligned (the arrays in msad.c are declared with _Alignas(8)). The host runs the real FlatBuffers verifier
 * over what you return and rejects a malformed buffer, so mistakes show up at load time and in the tests.
 *
 * Everything is little-endian, as FlatBuffers requires; this code assumes a little-endian host (every platform OVT
 * supports is). Nothing here allocates: the caller passes a fixed buffer and checks fb_ok() once at the end.
 */
#ifndef OVT_METRIC_EXAMPLE_FBMIN_H
#define OVT_METRIC_EXAMPLE_FBMIN_H

/* This is C11 that plugin authors copy into their C plugins. OVT's clang-tidy also parses headers as C++ and would ask
 * for C++ spellings of every line, so the checks that only say "write this as C++" are silenced for the file, by
 * name, as core/include/ovt/abi/metric_v1.h does. */
/* NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-avoid-c-arrays,modernize-deprecated-headers) */
/* NOLINTBEGIN(modernize-use-auto,modernize-use-nullptr,modernize-use-using) */
/* NOLINTBEGIN(readability-implicit-bool-conversion,readability-uppercase-literal-suffix) */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#error "fbmin.h writes little-endian FlatBuffers by copying native integers; it needs a little-endian host"
#endif

#define FB_MAX_SLOTS 12 /* MetricDescriptor has 12 fields; FrameScore has 8 */

typedef struct fb_writer {
  uint8_t* buf;
  size_t cap;
  size_t len;
  int overflow; /* set when something did not fit; check with fb_ok() */
} fb_writer;

/* The table being written: where its vtable and body start and where each field landed. */
typedef struct fb_table {
  size_t vtable_pos;
  size_t table_pos;
  unsigned slots;                   /* number of vtable slots = number of fields of the schema table */
  uint16_t field_off[FB_MAX_SLOTS]; /* offset of field i from table_pos; 0 = absent (default value) */
  size_t ref_pos[FB_MAX_SLOTS];     /* where the 4-byte placeholder of a string/vector field sits; 0 = none */
} fb_table;

static inline void fb_init(fb_writer* w, void* buf, size_t cap) {
  w->buf = (uint8_t*)buf;
  w->cap = cap;
  w->len = 0;
  w->overflow = 0;
}

static inline int fb_ok(const fb_writer* w) {
  return !w->overflow;
}

static inline size_t fb_put(fb_writer* w, const void* src, size_t n) {
  const size_t pos = w->len;
  if (w->overflow || n > w->cap - w->len) {
    w->overflow = 1;
    return pos;
  }
  if (src != NULL) {
    memcpy(w->buf + w->len, src, n);
  } else {
    memset(w->buf + w->len, 0, n);
  }
  w->len += n;
  return pos;
}

/* Pads with zeros until the write position is a multiple of `a` (a power of two). */
static inline void fb_align(fb_writer* w, size_t a) {
  const size_t pad = (a - (w->len & (a - 1))) & (a - 1);
  if (pad != 0) {
    (void)fb_put(w, NULL, pad);
  }
}

static inline void fb_patch_u16(fb_writer* w, size_t pos, uint16_t v) {
  if (!w->overflow) {
    memcpy(w->buf + pos, &v, sizeof v);
  }
}

static inline void fb_patch_u32(fb_writer* w, size_t pos, uint32_t v) {
  if (!w->overflow) {
    memcpy(w->buf + pos, &v, sizeof v);
  }
}

/* Starts the buffer: the 4-byte root offset (patched by fb_finish), then the vtable, then the table's soffset. */
static inline void fb_begin_table(fb_writer* w, fb_table* t, unsigned slots) {
  memset(t, 0, sizeof *t);
  t->slots = slots <= FB_MAX_SLOTS ? slots : FB_MAX_SLOTS;
  if (slots > FB_MAX_SLOTS) {
    w->overflow = 1; /* the schema table has more fields than this writer supports */
  }
  fb_align(w, 4);
  t->vtable_pos = fb_put(w, NULL, 4u + 2u * t->slots); /* patched in fb_end_table */
  fb_align(w, 4);
  t->table_pos = fb_put(w, NULL, 4); /* int32 soffset to the vtable, patched in fb_end_table */
}

/* A field offset is 16 bits: a table body of 64 KiB or more cannot be described. Also rejects a slot the table has not.
 */
static inline int fb_slot_ok(fb_writer* w, const fb_table* t, unsigned slot) {
  if (slot >= t->slots || w->len - t->table_pos > 0xffffu) {
    w->overflow = 1;
    return 0;
  }
  return 1;
}

/* Writes a scalar field (1, 2, 4 or 8 bytes) of table slot `slot`. Fields equal to the schema default may simply
 * be left out; the reader then sees the default. */
static inline void fb_add_scalar(fb_writer* w, fb_table* t, unsigned slot, const void* v, size_t size) {
  if (!fb_slot_ok(w, t, slot)) {
    return;
  }
  fb_align(w, size);
  t->field_off[slot] = (uint16_t)(w->len - t->table_pos);
  (void)fb_put(w, v, size);
}

/* A struct field (FrameId is two int32): `align` is the largest member alignment. */
static inline void fb_add_struct(fb_writer* w, fb_table* t, unsigned slot, const void* v, size_t size, size_t align) {
  if (!fb_slot_ok(w, t, slot)) {
    return;
  }
  fb_align(w, align);
  t->field_off[slot] = (uint16_t)(w->len - t->table_pos);
  (void)fb_put(w, v, size);
}

/* Reserves the 4-byte offset of a string/vector field; fb_resolve() fills it in once the child is written. */
static inline void fb_add_ref(fb_writer* w, fb_table* t, unsigned slot) {
  if (!fb_slot_ok(w, t, slot)) {
    return;
  }
  fb_align(w, 4);
  t->field_off[slot] = (uint16_t)(w->len - t->table_pos);
  t->ref_pos[slot] = fb_put(w, NULL, 4);
}

/* Closes the table body: fills the vtable (its size, the table's size, one 16-bit offset per slot). */
static inline void fb_end_table(fb_writer* w, fb_table* t) {
  fb_patch_u32(w, t->table_pos, (uint32_t)(t->table_pos - t->vtable_pos)); /* soffset = table_pos - vtable_pos */
  fb_patch_u16(w, t->vtable_pos, (uint16_t)(4u + 2u * t->slots));
  fb_patch_u16(w, t->vtable_pos + 2, (uint16_t)(w->len - t->table_pos));
  for (unsigned i = 0; i < t->slots; ++i) {
    fb_patch_u16(w, t->vtable_pos + 4 + 2 * (size_t)i, t->field_off[i]);
  }
}

/* Points the reference at `field_pos` to the child that starts at `child_pos`. */
static inline void fb_resolve(fb_writer* w, size_t field_pos, size_t child_pos) {
  fb_patch_u32(w, field_pos, (uint32_t)(child_pos - field_pos));
}

/* A string: uint32 length, the bytes, a terminating NUL. Returns its position. */
static inline size_t fb_string(fb_writer* w, const char* s) {
  const uint32_t n = (uint32_t)strlen(s);
  fb_align(w, 4);
  const size_t pos = fb_put(w, &n, sizeof n);
  (void)fb_put(w, s, (size_t)n + 1u);
  return pos;
}

/* A vector of doubles: uint32 count, then the values; the values must be 8-byte aligned, so the count is placed
 * at an address that is 4 modulo 8. */
static inline size_t fb_double_vector(fb_writer* w, const double* v, uint32_t n) {
  fb_align(w, 4);
  if ((w->len & 7u) != 4u) {
    (void)fb_put(w, NULL, 4); /* now len is 4 modulo 8 */
  }
  const size_t pos = fb_put(w, &n, sizeof n);
  (void)fb_put(w, v, (size_t)n * sizeof(double)); /* starts at a multiple of 8 */
  return pos;
}

/* A vector of strings: the count and one offset per element, then the strings. */
static inline size_t fb_string_vector(fb_writer* w, const char* const* s, uint32_t n) {
  fb_align(w, 4);
  const size_t pos = fb_put(w, &n, sizeof n);
  const size_t first_ref = fb_put(w, NULL, 4u * (size_t)n);
  for (uint32_t i = 0; i < n; ++i) {
    const size_t child = fb_string(w, s[i]);
    fb_resolve(w, first_ref + 4u * (size_t)i, child);
  }
  return pos;
}

/* Ends the buffer: the first 4 bytes become the offset of the root table. Returns the used length. */
static inline size_t fb_finish(fb_writer* w, const fb_table* root) {
  fb_patch_u32(w, 0, (uint32_t)root->table_pos);
  return w->len;
}

/* The first call must reserve the root offset: write it before anything else. */
static inline void fb_start(fb_writer* w) {
  (void)fb_put(w, NULL, 4);
}

/* NOLINTEND(readability-implicit-bool-conversion,readability-uppercase-literal-suffix) */
/* NOLINTEND(modernize-use-auto,modernize-use-nullptr,modernize-use-using) */
/* NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,modernize-avoid-c-arrays,modernize-deprecated-headers) */

#endif /* OVT_METRIC_EXAMPLE_FBMIN_H */

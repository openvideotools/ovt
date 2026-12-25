// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/syntax.h
 * @brief Stateless syntax functions of chapter 12 §12.3.8: the generic FlatBuffer <-> JSON pair of chapter 06
 *        §6.8.1 (WI-0.088, `ovt::model::to_json` / `from_json`, #674), ovt_syntax_trace() (WI-1.504) and the
 *        structural diff of `ovt dump --diff` (WI-1.507b, #1189) and the stateless one-unit parse
 *        ovt_syntax_parse_unit() (WI-1.513, #1362, #1615).
 *
 * The JSON and diff functions take a root table name of one of the three schemas (ovt_model.fbs, ovt_container.fbs,
 * ovt_metrics.fbs), with or without the `ovt.fb.` prefix: "FrameAnalysis", "StreamIndex", "SyntaxNode",
 * "ovt.fb.MetricsReport", ... An unknown name is OVT_E_INVALID_ARG. SPEC-ASSUMPTION(#674): the name
 * lookup, the status codes and the text form.
 */
#ifndef OVT_SYNTAX_H
#define OVT_SYNTAX_H

#include <stddef.h> /* NOLINT(modernize-deprecated-headers): a C11 header */
#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The JSON text of a finished, not size-prefixed FlatBuffer (chapter 06 §6.8.1 field rules; RFC 8259 text, NaN
 * and the infinities as the strings "nan", "inf", "-inf", chapter 12 §12.1.4).
 *
 * @param fb        The buffer; owned by the caller, only read during the call.
 * @param len       Its size in bytes.
 * @param root_type Name of its root table (see the file comment). Owned by the caller.
 * @param pretty    Non-zero: 2-space indentation, one field per line, a final newline. Zero: one line.
 * @param out_text  Receives the UTF-8 text; `size` excludes a terminating NUL that the buffer also holds, so
 *                  `data` reads as a C string. Owned by the caller and released with ovt_buffer_free()
 *                  (chapter 12 §12.3.1 rule 3a). Zeroed when the call fails.
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL pointer or an unknown @p root_type; OVT_E_CORRUPT when the
 *         buffer does not verify as @p root_type (or breaks one of the §6.8.1 limits); OVT_E_NOMEM;
 *         OVT_E_INTERNAL.
 */
OVT_API ovt_status ovt_fb_to_json(const uint8_t* fb, size_t len, const char* root_type, int pretty,
                                  ovt_Buffer* out_text) OVT_NOEXCEPT;

/**
 * The reverse of ovt_fb_to_json(): parses JSON text (either layout, numbers plain or quoted, hashes as hex
 * strings or arrays, nested buffers as objects; unknown keys ignored) and returns the canonical FlatBuffer
 * (chapter 06 WI-0.085 canonicalize()), so that importing an export gives the same bytes again. The schema's
 * file identifier is written when @p root_type is the schema's own root type (FrameAnalysis, ContainerRoot,
 * MetricsReport); other tables are written without one. Not size-prefixed (§6.1.1).
 *
 * @param json      NUL-terminated UTF-8 text; owned by the caller, only read during the call.
 * @param root_type Name of the table the text describes (see the file comment). Owned by the caller.
 * @param out_fb    Receives the buffer; owned by the caller and released with ovt_buffer_free(). Zeroed when the
 *                  call fails.
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL pointer or an unknown @p root_type; OVT_E_CORRUPT when the
 *         importer rejects the text (the reason, with line and column, goes to the debug log); OVT_E_NOMEM;
 *         OVT_E_INTERNAL.
 */
OVT_API ovt_status ovt_json_to_fb(const char* json, const char* root_type, ovt_Buffer* out_fb) OVT_NOEXCEPT;

/**
 * The structural difference of two FlatBuffers of the same root table (chapter 06 WI-0.085; `ovt dump --diff`,
 * chapter 12 §12.2.6). Both trees are walked in schema field-id order: an absent field equals its default and an
 * absent string or vector an empty one, so two buffers with the same canonical form have no difference. The result is
 * one compact JSON document
 * `{"root_type":"ovt.fb.FrameAnalysis","differences":[{"path":"grid.qp[5]","a":"26","b":"27"}]}`, with
 * `differences` empty when the buffers are structurally equal. `path` is a FlatBuffers-style path (`grid.qp[5]`;
 * nested buffers continue it: `blocks[2].ext.QpY`; a vector whose lengths differ gets a `<path>.length` entry and
 * its common prefix is compared element by element); `a` and `b` render the two values as text: numbers in decimal,
 * enums by value name, strings in double quotes, `<absent>` / `<present>` for a table present on one side only.
 * `path + ": " + a + " != " + b` is the line `ovt dump --diff` prints. Deterministic (§0.7.5).
 * The rendering of `a` and `b` is #1199 (rc107).
 *
 * @param a          The first buffer: finished, not size-prefixed; owned by the caller, only read during the call.
 * @param a_len      Its size in bytes.
 * @param b          The second buffer, likewise.
 * @param b_len      Its size in bytes.
 * @param root_type  Name of the root table of both (see the file comment). Owned by the caller.
 * @param out_json   Receives the UTF-8 text, NUL-terminated past `size`; owned by the caller and released with
 *                   ovt_buffer_free() (chapter 12 §12.3.1 rule 3a). Zeroed when the call fails.
 * @return OVT_OK (also when there are differences); OVT_E_INVALID_ARG for a NULL pointer, an unknown @p root_type or
 *         a buffer that does not carry the file identifier of a root type that has one (FrameAnalysis "OVTA",
 *         ContainerRoot "OVTC", MetricsReport "OVTR"); OVT_E_CORRUPT with the last error API-0003 when either buffer
 *         fails the FlatBuffers verifier or the diff limits (nested buffers more than 4 levels deep, work past
 *         16 x (a_len + b_len) + 1 MiB); OVT_E_NOMEM; OVT_E_INTERNAL.
 */
OVT_API ovt_status ovt_fb_structural_diff(const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len,
                                          const char* root_type, ovt_Buffer* out_json) OVT_NOEXCEPT;

/**
 * The trace text of chapter 12 §12.2.3.1 for one parsed unit: one `[ovt]` line per syntax element (bit offset from
 * the start of the unit's RBSP, name, the bits as read, `=`, value, then ` (enum_name)` and ` -> derived` when set),
 * a `[ovt] ---- <title> ----  (<spec_ref>)` line before each syntax structure and a `[ovt] !! <SEVERITY> <code>
 * <message>` line after the element, or structure, that carries a diagnostic, and a `[ovt] <bit offset>  -> <derived>`
 * line for a derived variable that has no bits of its own. The `[ovt] Unit ...` line that
 * names the unit is the caller's (it needs the Unit record). Deterministic (§0.7.5).
 *
 * The bits are rebuilt from the descriptor, the value and the span: `u(n)`, `f(n)`, `b(8)`, `i(n)`, `su(n)`,
 * `le(n)`, `ue(v)`, `se(v)`, `te(v)`, `uvlc()`, `leb128()`. A descriptor that cannot be rebuilt (`ns(n)`, strings,
 * byte arrays) prints `--` in the bits column. SPEC-ASSUMPTION(#822): this rule, and the `--` for ns(n).
 *
 * @param syntax_node_fb A finished ovt.fb.SyntaxNode FlatBuffer as ovt_stream_unit_syntax() returns it (no file
 *                       identifier, not size-prefixed); owned by the caller, only read during the call.
 * @param len            Its size in bytes. A zero length gives an empty text.
 * @param out_text       Receives the UTF-8 text, NUL-terminated past `size`; owned by the caller and released with
 *                       ovt_buffer_free() (chapter 12 §12.3.1 rule 3a). Zeroed when the call fails.
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL pointer; OVT_E_CORRUPT when the buffer does not verify as a
 *         SyntaxNode; OVT_E_NOMEM; OVT_E_INTERNAL.
 */
OVT_API ovt_status ovt_syntax_trace(const uint8_t* syntax_node_fb, size_t len, ovt_Buffer* out_text) OVT_NOEXCEPT;

/**
 * Stateless parsing of one unit, for tools and tests (the stream API of ovt/index.h does this for you). The unit
 * goes through the same parsers as ovt_stream_unit_syntax(): @p context holds the units it depends on, replayed in
 * order before it. For H.264 / H.265 that is an Annex B byte stream (start codes; the active VPS / SPS / PPS,
 * optionally the earlier units of the picture); for AV1 Section 5 OBUs each carrying obu_size (the sequence header,
 * optionally every OBU since the nearest coded key frame). The context's framing is fixed by the codec; @p has_prefix
 * describes @p unit only. A later parameter set with the same id replaces an earlier one, as in the index. The
 * normative definition: for unit u of an indexed stream, parsing its bytes with the context the index itself
 * replays for u gives the SyntaxNode bytes ovt_stream_unit_syntax() returns for u (WI-1.513, #1362;
 * SPEC-ASSUMPTION(#1615): the context's form, the limits and the error rules below).
 *
 * @param codec       An ovt.fb.Codec value: H264 (1), H265 (2) or AV1 (3).
 * @param unit        Exactly one unit: with its start code (H.26x) or with obu_size (AV1) when @p has_prefix is
 *                    non-zero, else the bare NAL unit or an OBU whose obu_size may be absent. Owned by the caller,
 *                    only read during the call.
 * @param len         Its size in bytes, at most 64 MiB.
 * @param has_prefix  Non-zero when @p unit starts with its start code / carries its obu_size field.
 * @param context     Nullable: the units described above, in the codec's self-delimiting framing. Owned by the
 *                    caller, only read during the call. Required for a slice (H.26x VCL unit) and for an AV1 frame
 *                    header, frame, tile group or redundant frame header. At most 64 MiB and 4 096 units.
 * @param context_len Its size in bytes; 0 for no context.
 * @param out         Receives the SyntaxNode FlatBuffer of the unit's header (root table, no file identifier, as
 *                    ovt_stream_unit_syntax() returns it), owned by the caller and released with ovt_buffer_free()
 *                    (chapter 12 §12.3.1 rule 3a). Zeroed when the call fails, and left zeroed with OVT_OK when the
 *                    unit records no tree (an unparsed unit type). Error diagnostics of context units that did not
 *                    parse join the root's `diagnostics` with the prefix "context unit <i>: ".
 * @return OVT_OK; OVT_E_INVALID_ARG for a NULL pointer, an empty @p unit, a buffer over 64 MiB or over 4 096
 *         context units ("context too large" / "unit too large" in ovt_last_error()), a @p context or a prefixed
 *         @p unit that the codec's scanner cannot split ("context: not Annex B framed", ...), a @p unit holding
 *         more than one unit, or a slice / frame header with no @p context; OVT_E_CORRUPT when the unit's own
 *         header does not parse, including a parameter set the context lacks (the §7 SYN diagnostic in
 *         ovt_last_error(), SYN-GEN-0102 for an AV1 frame header without a sequence header); OVT_E_UNSUPPORTED
 *         for another @p codec; OVT_E_NOMEM; OVT_E_INTERNAL.
 */
OVT_API ovt_status ovt_syntax_parse_unit(uint8_t codec, const uint8_t* unit, size_t len, int has_prefix,
                                         const uint8_t* context, size_t context_len, ovt_Buffer* out) OVT_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* OVT_SYNTAX_H */

#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""WI-4.113 / #2042 AT2: extend the JM scratch print (tests/oracles/patches/jm-reflist-print.patch) with the DPB after marking.

Usage: python3 -I tests/oracles/patches/jm-marking-print.py <JM tree>/ldecod/src/mbuffer.c

Edits mbuffer.c in place at six exact anchors of the pinned JM 19.0 (ef2362d); each must occur exactly once or nothing
is written. Env-gated: with OVT_MARKING_OUT=<file> unset, JM behaves exactly as before. Output, per base-view picture
that store_picture_in_dpb handles (non-existing gap frames and non-base views are skipped, so the PIC index equals the
index of the reflist print):

  PIC <index> <F|T|B> poc=<p->poc> frame_num=<p->frame_num> idr=<0|1> mmco5=<0|1> upd=<0|1> stores=<used_size>
   S <slot> fn=<frame_num> fnw=<frame_num_wrap> used=<is_used> ref=<is_reference> lt=<is_long_term> ltidx=<long_term_frame_idx> nonex=<0|1> poc=<fs->poc> [F|T|B[poc= pn= ltpn= ltidx= lt= ref=]]...

Before a picture's PIC line, one line per memory_management_control_operation JM parsed for it (the list JM then consumes):

  MMCO <index of the next PIC> op=<n> diff=<difference_of_pic_nums_minus1> ltpn=<long_term_pic_num> ltidx=<long_term_frame_idx> maxidx1=<max_long_term_frame_idx_plus1>

upd=1 says update_pic_num ran since the previous picture was printed (it recomputes frame_num_wrap and pic_num of the
stores relative to the current picture): compare FrameNumWrap and PicNum only where upd=1; LongTermPicNum and the marks
always. The print is made at the three exits of store_picture_in_dpb (second field of a pair, direct output of a
non-reference picture before JM frees it, normal end), i.e. after marking.
"""

import sys

STATE = r"""/* OVT scratch (WI-4.113 #2042 AT2): state shared by the marking print. */
static int ovt_upd_count = 0;      /* number of update_pic_num calls */
static int ovt_pic_index = 0;      /* index of the next base-view picture, as in the reflist print */
static FILE *ovt_marking_out = NULL;

static FILE *ovt_open_marking(void)
{
  const char *path = getenv("OVT_MARKING_OUT");
  if (path == NULL)
    return NULL;
  if (ovt_marking_out == NULL)
    ovt_marking_out = fopen(path, "w");
  return ovt_marking_out;
}

static void ovt_dump_mmco(DecodedPictureBuffer *p_Dpb, StorablePicture *p, DecRefPicMarking_t *d)
{
  FILE *out = ovt_open_marking();
  if (out == NULL || p->non_existing || p_Dpb->layer_id != 0)
    return;
  fprintf(out, "MMCO %d op=%d diff=%d ltpn=%d ltidx=%d maxidx1=%d\n", ovt_pic_index, d->memory_management_control_operation,
          d->difference_of_pic_nums_minus1, d->long_term_pic_num, d->long_term_frame_idx,
          d->max_long_term_frame_idx_plus1);
}

"""

HELPER = r"""
/* OVT scratch print (WI-4.113 #2042 AT2): the DPB after marking, one block per base-view picture. */
static void ovt_print_pic(FILE *f, const char *tag, StorablePicture *s)
{
  if (s != NULL)
    fprintf(f, " %s[poc=%d pn=%d ltpn=%d ltidx=%d lt=%d ref=%d]", tag, s->poc, s->pic_num, s->long_term_pic_num,
            s->long_term_frame_idx, (int) s->is_long_term, s->used_for_reference);
}

static void ovt_dump_marking(DecodedPictureBuffer *p_Dpb, StorablePicture *p)
{
  static int last_upd = 0;
  FILE *out = ovt_open_marking();
  unsigned i;
  int updated;
  if (out == NULL || p->non_existing || p_Dpb->layer_id != 0)
    return;
  updated = (ovt_upd_count != last_upd);
  last_upd = ovt_upd_count;
  fprintf(out, "PIC %d %c poc=%d frame_num=%u idr=%d mmco5=%d upd=%d stores=%u\n", ovt_pic_index++,
          p->structure == FRAME ? 'F' : (p->structure == TOP_FIELD ? 'T' : 'B'), p->poc, p->frame_num, p->idr_flag,
          p_Dpb->p_Vid->last_has_mmco_5, updated, p_Dpb->used_size);
  for (i = 0; i < p_Dpb->used_size; i++)
  {
    FrameStore *fs = p_Dpb->fs[i];
    if (fs->is_used == 0)
      continue;
    fprintf(out, " S %u fn=%u fnw=%d used=%d ref=%d lt=%d ltidx=%d nonex=%d poc=%d", i, fs->frame_num,
            fs->frame_num_wrap, fs->is_used, fs->is_reference, fs->is_long_term, fs->long_term_frame_idx,
            fs->is_non_existent, fs->poc);
    ovt_print_pic(out, "F", fs->frame);
    ovt_print_pic(out, "T", fs->top_field);
    ovt_print_pic(out, "B", fs->bottom_field);
    fprintf(out, "\n");
  }
  fflush(out);
}

"""

EDITS = [
    # (anchor, replacement); the anchor occurs exactly once in mbuffer.c
    (
        "void update_pic_num(Slice *currSlice)\n{\n  unsigned int i;",
        STATE + "void update_pic_num(Slice *currSlice)\n{\n  unsigned int i;\n  ovt_upd_count++;",
    ),
    (
        "  while (p->dec_ref_pic_marking_buffer)\n  {\n    tmp_drpm = p->dec_ref_pic_marking_buffer;\n",
        "  while (p->dec_ref_pic_marking_buffer)\n  {\n    tmp_drpm = p->dec_ref_pic_marking_buffer;\n    ovt_dump_mmco(p_Dpb, p, tmp_drpm);\n",
    ),
    (
        "void store_picture_in_dpb(DecodedPictureBuffer *p_Dpb, StorablePicture* p)\n{",
        HELPER + "void store_picture_in_dpb(DecodedPictureBuffer *p_Dpb, StorablePicture* p)\n{",
    ),
    (
        "            dump_dpb(p_Dpb);\n            p_Dpb->last_picture = NULL;\n            return;",
        "            dump_dpb(p_Dpb);\n            ovt_dump_marking(p_Dpb, p);\n            p_Dpb->last_picture = NULL;\n            return;",
    ),
    (
        "#endif\n#if (MVC_EXTENSION_ENABLE)\n        direct_output(p_Vid, p, p_Vid->p_out_mvc[p_Dpb->layer_id]);",
        "#endif\n        ovt_dump_marking(p_Dpb, p); /* before direct_output frees p */\n"
        "#if (MVC_EXTENSION_ENABLE)\n        direct_output(p_Vid, p, p_Vid->p_out_mvc[p_Dpb->layer_id]);",
    ),
    (
        "  check_num_ref(p_Dpb);\n\n  dump_dpb(p_Dpb);\n}",
        "  check_num_ref(p_Dpb);\n\n  dump_dpb(p_Dpb);\n  ovt_dump_marking(p_Dpb, p);\n}",
    ),
]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    text = open(path, encoding="utf-8", errors="surrogateescape").read()
    if "ovt_dump_marking" in text:
        print("already applied")
        return 0
    for n, (anchor, _) in enumerate(EDITS, 1):
        if text.count(anchor) != 1:
            print(f"anchor {n} occurs {text.count(anchor)} times in {path}; nothing written")
            return 1
    for anchor, repl in EDITS:
        text = text.replace(anchor, repl, 1)
    open(path, "w", encoding="utf-8", errors="surrogateescape").write(text)
    print("applied 6 edits")
    return 0


if __name__ == "__main__":
    sys.exit(main())

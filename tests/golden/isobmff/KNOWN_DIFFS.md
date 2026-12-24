<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->
# Known differences between the ISOBMFF oracles

Chapter 14 §14.4.6-§14.4.9, WI-0.564. The five oracles (MP4Box `-diso`, MP4Box `-dts`, `mp4ff-info`, MediaInfo
trace, mp4box.js) run on every `fast` ISOBMFF corpus file that can be fetched; `python -I
tools/goldens/gen_isobmff.py check` compares their `box-tree` goldens on `path` and `size` (all four box trees),
on `offset` and `header_length` (MediaInfo against mp4box.js, the only two that print them) and checks that every
`-dts` sample lies inside an `mdat`. Every disagreement is a row below; the check fails on a disagreement that
has no row and on a row that matches nothing. OVT is compared to these goldens only after this file is final.

Columns: corpus id (fnmatch), kind, box path (fnmatch, `?` stands for the `[` and `]` of a sibling index),
reason. Kinds: `no-golden:<oracle>` the oracle refused the file and there is no golden; `only-in:<oracle>` and
`missing-in:<oracle>` the box is listed by one oracle only or by all but one; `size`, `offset`,
`header_length` the numbers differ.

| id | kind | path | reason |
|---|---|---|---|
| `mpegff_10_fragments` | `no-golden:mp4ff-info` | `-` | mp4ff-info v0.48.0 refuses a file with more than one non-empty `mdat` ("only one non-empty mdat box supported"). |
| `mpegff_*` | `missing-in:mp4ff-info` | `*/stsd/mp4?/esds` | mp4ff does not parse the `esds` child of the MPEG-4 Visual and Systems sample entries `mp4v` and `mp4s`; it lists the unparsed entry without children. |
| `mpegff_hev1_clg1_header` | `only-in:mp4box-diso` | `*/hev1/colr` | The sample entry carries two `colr` boxes; GPAC keeps only one and prints it without a sibling index, the other three oracles list both (`colr[1]`, `colr[2]`). |
| `mpegff_hev1_clg1_header` | `missing-in:mp4box-diso` | `*/hev1/colr?1?` | Same file: the first `colr` as the other oracles list it. |
| `mpegff_hev1_clg1_header` | `missing-in:mp4box-diso` | `*/hev1/colr?2?` | Same file: the second `colr`. |
| `mpegff_hev1_clg1_segment` | `no-golden:mp4box-dts` | `-` | The file is a media segment without `moov`; MP4Box needs the initialisation segment (`mpegff_hev1_clg1_header`) to dump its timing. |
| `mpegff_hev1_clg1_segment` | `size` | `mdat` | MediaInfo's trace prints the `mdat` block with the 8-byte header only, all other oracles use the box size. |
| `mpegff_video_cenc_*` | `missing-in:mediainfo-trace` | `*/schi/tenc` | MediaInfo's trace does not print the `tenc` box inside `schi` as a block. |
| `gpac_*` | `missing-in:mediainfo-trace` | `*/schi/tenc` | Same as above. |
| `gpac_*` | `missing-in:mediainfo-trace` | `*/schi/uuid` | MediaInfo's trace does not print the `uuid` box inside `schi` as a block. |
| `ytugc_clip0[13]` | `missing-in:mp4boxjs` | `moov/udta/meta/ilst/*too` | mp4box.js 1.5.0 does not parse the children of `ilst`: the `©too` item is not in `boxes` or `entries`. |
| `ytugc_clip0[13]` | `missing-in:mp4boxjs` | `moov/udta/meta/ilst/*too/data` | Same: the `data` box of the item. |
| `gpac_*` | `header_length` | `*/uuid` | mp4box.js counts the 16-byte `usertype` of a `uuid` box in `hdr_size` (24); MediaInfo's Header block is 8 bytes. Whether OVT's `header_length` includes `usertype` is for the container chapter to say (spec question #226). |
| `syn_mov_text_chapters` | `only-in:mp4box-diso` | `*/gmhd/gmin` | mp4ff v0.48.0 lists the QuickTime `gmhd` box without its children; only MP4Box descends into it (WI-4.214c; `syn_*` phase-4 ids are checked with these two oracles only). |
| `syn_mov_text_chapters` | `only-in:mp4box-diso` | `*/gmhd/text` | Same: the `text` media-information child of `gmhd`. |
| `syn_mp4_sv3d_equi` | `only-in:mp4box-diso` | `*/sv3d/svhd` | mp4ff v0.48.0 has no `sv3d` decoder and lists the box without children; MP4Box decodes `svhd`, `proj`, `prhd` and `equi`. |
| `syn_mp4_sv3d_equi` | `only-in:mp4box-diso` | `*/sv3d/proj` | Same: `proj` under `sv3d`. |
| `syn_mp4_sv3d_equi` | `only-in:mp4box-diso` | `*/sv3d/proj/prhd` | Same: `prhd` under `proj`. |
| `syn_mp4_sv3d_equi` | `only-in:mp4box-diso` | `*/sv3d/proj/equi` | Same: `equi` under `proj`. |

## OVT against one oracle (WI-1.571)

The `golden_isobmff_<oracle>_<id>` tests compare `ovt probe` with each golden through `tools/box_tree_diff.py`
(chapter 8 §8.9.2). The rows above say which boxes an oracle does not list; the rows below are documented
differences between OVT and one oracle, suppressed per `(oracle, path, field)`: the golden value is used for that
field. `field` is `offset`, `size`, `header_length`, `fields.<name>`, or `box`: a golden box that OVT does not
list under that path is copied into OVT's side (and listed on stderr); without such a row it fails the test. A
row that suppresses nothing (the values now agree, or nothing matches) fails the test, so this table cannot rot.
Fields an oracle prints and OVT does not decode are not compared (§8.9.2 rule 3); the test lists them on stderr.

| oracle | id | path | field | reason |
|---|---|---|---|---|
| `mediainfo-trace` | `gpac_*` | `*/uuid` | `header_length` | MediaInfo's Header block is the 8-byte box header; OVT's `header_length` includes the 16-byte `usertype` (§8.2.3 step 7, FR-CNT-001; SPEC-ASSUMPTION(#1321)). |
| `mediainfo-trace` | `mpegff_hev1_clg1_segment` | `mdat` | `size` | MediaInfo prints the `mdat` block with its 8-byte header only (the oracle row above). |
| `mp4boxjs` | `mpegff_fragment_random_access_2` | `moov/trak/mdia/mdhd` | `fields.language` | The packed language is 0, which is no ISO 639-2/T code: OVT reads it as `und` (§8.2.6 `mdhd` row, like MP4Box), mp4box.js decodes the three zero 5-bit codes as `` ``` ``. |
| `mp4ff-info` | `mpegff_fragment_random_access_2` | `moov/trak/mdia/mdhd` | `fields.language` | Same as above for mp4ff. |
| `mp4box-diso` | `mpegff_hev1_clg1_header` | `*/hev1/colr` | `box` | The sample entry carries two 19-byte `colr` boxes. OVT lists both as `colr[1]` and `colr[2]`, like mp4box.js, mp4ff and MediaInfo; GPAC prints one, unindexed (the oracle rows above). |
| `mp4box-diso` | `syn_mov_text_chapters` | `moov/trak?1?/mdia/mdhd` | `fields.language` | QuickTime writes 0x7FFF, "unspecified": OVT reads it as `und` (§8.2.6 `mdhd` row); MP4Box decodes the three 5-bit codes as `0x7f` characters. |
| `mp4ff-info` | `syn_mov_text_chapters` | `*/mdhd` | `fields.language` | Track 1 as above (0x7FFF); track 2's packed 0 is no ISO 639-2/T code, also `und` in OVT, `` ``` `` in mp4ff. |
| `mp4ff-info` | `syn_mov_text_chapters` | `*/hdlr` | `fields.name` | A QuickTime `hdlr` name is a counted (Pascal) string: OVT drops the length byte (§8.2.6 `hdlr` row, #567); mp4ff prints it as the first character (`\f`, `\v`, `\x0f`). MP4Box drops it too. |

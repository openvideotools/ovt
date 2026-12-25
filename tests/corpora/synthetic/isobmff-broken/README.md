<!-- SPDX-FileCopyrightText: 2026 The Open Video Tools contributors -->
<!-- SPDX-License-Identifier: CC-BY-SA-4.0 -->
# isobmff-broken

Small ISOBMFF files (about 20 KiB each, 450 KiB in all) with one deliberate defect in the box headers, used by
`core/tests/container/box_walk_test.cpp` (chapter 08 §8.2.3, §8.9.3, WI-1.201); the last three files, with a defect
in the sample tables, are used by `core/tests/container/decoders_sample_tables_test.cpp` (WI-1.209); the six
before the `syn_mp4_broken_*` files, with a defect in the box rules of chapter 8 §8.5, are used by
`core/tests/container/diag_coverage_test.cpp` (WI-1.224a); the three `syn_mp4_broken_*` files (recipes 35 to 37, a
defect the brand checks of §8.4.5 find) are used by the same test (WI-1.222a); the nine sample-table and sample-layout
files at the end of the table (WI-1.224b) are used by it too, and every file counts towards the registry ledger of that
test (`core/tests/container/diag_coverage_pending.txt`). The thirty files after the Deep-level ones (WI-1.224c)
each raise one more code of the walk, a box decoder or the sample-table expansion and leave the ledger with it.
The 27 files after them (WI-1.224c part 2) raise a code of the edit list or the fragment timeline; all but the four
`elst_*` files are fragmented files that `tools/make_broken.py` builds from its `Frag` description.
The files of the second table (WI-1.224c parts 3 and 4) each break one brand rule of §8.4.5 that `check_brands` checks at
the Standard level. The CMAF ones are built with the `mehd`, `colr` and `btrt` CMAF asks for, and each file raises its
code and nothing else at Info or above, except where the last column names a code the defect itself implies.
Since part 4 `diag_coverage_test.cpp` checks this for every file of both tables, `SYN-*` findings included: a second
code a defect implies is named in the row and expected by the manifest entry.
`diag_coverage_test.cpp` checks the `hls_*.mp4` files as segments of an HLS playlist (`BrandOptions::hls_context`).
Each is the base file of `tools/make_broken.py` (the fragmented file for `traf_no_tfhd.mp4`) with one change;
regenerate a file with the command in the table (the output is byte-for-byte reproducible).

| File | `tools/make_broken.py` arguments | Expected code |
|---|---|---|
| `size7_in_moov.mp4` | `--box-size 7 --in moov` | `CNT-0106` |
| `size0_in_moov.mp4` | `--box-size 0 --in moov` | `CNT-0104` |
| `largesize_lt16_in_moov.mp4` | `--box-size 1 --in moov` | `CNT-0103` |
| `sizeffff_in_moov.mp4` | `--box-size 0xFFFFFFFF --in moov` | `CNT-0108` |
| `size0_top_level.mp4` | `--box-size 0 --in top` | none (legal at the top level) |
| `moov_exceeds_eof_by_1000.mp4` | `--moov-oversize 1000` | `CNT-0108` |
| `moov_after_mdat.mp4` | `--moov-after-mdat` | `CNT-0003` |
| `trak_overlaps_end_of_moov.mp4` | `--overlap` | `CNT-0108` |
| `nesting_33_deep.mp4` | `--nest 33` | `CNT-0105` |
| `uuid_size7.mp4` | `--uuid-size7` | `CNT-0106` |
| `uuid_short.mp4` | `--uuid-short` | `CNT-0107` |
| `nonprintable_type.mp4` | `--nonprintable` | `CNT-0109` |
| `trailing_5_bytes.mp4` | `--trailing 5` | `CNT-0101` |
| `truncated_at_1000.mp4` | `--truncate 1000` | `CNT-0108` |
| `stsc_descending.mp4` | `--stsc-descending` | `CNT-2003` |
| `ctts_v0_negative.mp4` | `--ctts-v0-negative` | `CNT-2002` |
| `stco_beyond_eof.mp4` | `--stco-beyond-eof` | `CNT-2007` |
| `missing_stsd.mp4` | `--missing-stsd` | `CNT-1011` |
| `traf_no_tfhd.mp4` | `--traf-no-tfhd` | `CNT-1011` |
| `dup_stts.mp4` | `--dup-stts` | `CNT-1012` |
| `elst_in_moov.mp4` | `--elst-in-moov` | `CNT-1013` |
| `stts_count_overflow.mp4` | `--stts-count-overflow` | `CNT-1014` |
| `tkhd_padded.mp4` | `--tkhd-padded` | `CNT-1015` |
| `samples_overlap.mp4` | `--samples-overlap` | `CNT-2016` |
| `sample_outside_mdat.mp4` | `--sample-outside-mdat` | `CNT-2017` (and `CNT-2016`) |
| `stsz_count_short.mp4` | `--stsz-count-short` | `CNT-2005`, `CNT-2014` |
| `stz2_bad_field_size.mp4` | `--stz2-bad-field-size` | `CNT-2006` |
| `stss_out_of_range.mp4` | `--stss-out-of-range` | `CNT-2009` |
| `sdtp_short.mp4` | `--sdtp-short` | `CNT-2010` |
| `ctts_short.mp4` | `--ctts-short` | `CNT-2011` |
| `stsz_zero_size.mp4` | `--stsz-zero-size` | `CNT-2013` |
| `co64_near_max.mp4` | `--co64-near-max` | `CNT-2017` (and `CNT-2030`) |
| `syn_mp4_broken_cmfc_two_tracks.mp4` | `--cmfc-two-tracks` | `CNT-7010` (and `CNT-7014`: each `moof` has a `traf` per track) |
| `syn_mp4_broken_msix_without_sidx.mp4` | `--msix-no-sidx` | `CNT-7031` |
| `syn_mp4_broken_hvc1_no_ps.mp4` | `--hvc1-strip-ps` | `CNT-7005` |
| `syn_mp4_broken_avc1_inband_ps.mp4` | `--avc1-inband-ps` | `CNT-7004` (Deep) |
| `syn_mp4_broken_av01_td_in_sample.mp4` | `--av01-td-in-sample` | `CNT-7008` (Deep) |
| `syn_mp4_broken_av01_unsized_obu.mp4` | `--av01-unsized-obu` | `CNT-7009` (Deep) |
| `no_ftyp.mp4` | `--no-ftyp` (no `ftyp`: the file starts with `moov`) | `CNT-0002` |
| `tiny_file.mp4` | `--tiny-file` (a 4-byte file) | `CNT-0006` |
| `largesize_at_eof.mp4` | `--largesize-at-eof` (a 12-byte `free` header with size word 1 at the end of the file) | `CNT-0102` |
| `fullbox_short.mp4` | `--fullbox-short` (an 8-byte `elng` (no version/flags) in `mdia`) | `CNT-0110` |
| `unknown_box.mp4` | `--unknown-box` (a `zzzz` box in `moov`) | `CNT-1001` |
| `pasp_truncated.mp4` | `--pasp-truncated` (a `pasp` with 4 of its 8 payload bytes) | `CNT-1002` |
| `cslg_version_2.mp4` | `--cslg-version-2` (a version-2 `cslg`) | `CNT-1003` |
| `pasp_trailing.mp4` | `--pasp-trailing` (a `pasp` with 4 bytes after its last field) | `CNT-1005` |
| `qt_meta.mp4` | `--qt-meta` (a QuickTime `udta/meta` with no version/flags) | `CNT-1006` |
| `pre_defined_zero.mp4` | `--pre-defined-zero` (`avc1` `pre_defined` 0 instead of -1) | `CNT-1007` |
| `stsd_count_two.mp4` | `--stsd-count-two` (`stsd.entry_count` 2 with one entry) | `CNT-1010` |
| `avc3_ps_in_avcc.mp4` | `--avc3-ps-in-avcc` (an `avc3` entry whose `avcC` carries the SPS and PPS) | `CNT-1020` |
| `av1c_padding_obu.mp4` | `--av1c-padding-obu` (an `av01` entry whose `av1C` has a padding OBU after the sequence header) | `CNT-1021` |
| `vpcc_init_data.mp4` | `--vpcc-init-data` (a `vp09` entry whose `vpcC` has 2 bytes of initialisation data) | `CNT-1022` |
| `clap_zero_den.mp4` | `--clap-zero-den` (a `clap` with denominator 0) | `CNT-1023` |
| `tkhd_scaled_matrix.mp4` | `--tkhd-scaled-matrix` (a `tkhd.matrix` that scales x by 2) | `CNT-1024` |
| `stsh_present.mp4` | `--stsh-present` (an empty `stsh` in `stbl`) | `CNT-1030` |
| `mdhd_timescale_zero.mp4` | `--mdhd-timescale-zero` (`mdhd.timescale` 0) | `CNT-1032` |
| `colr_nclc.mp4` | `--colr-nclc` (a QuickTime `nclc` `colr` in an `isom` file) | `CNT-5002` |
| `dvcc_profile_8.mp4` | `--dvcc-profile-8` (a `dvcC` carrying Dolby Vision profile 8) | `CNT-5020` |
| `stts_zero_delta.mp4` | `--stts-zero-delta` (`stts` delta 0 for the first sample) | `CNT-2001` |
| `stsc_bad_description.mp4` | `--stsc-bad-description` (`stsc` `sample_description_index` 2 with one entry) | `CNT-2004` |
| `stco_and_co64.mp4` | `--stco-and-co64` (an empty `co64` next to the `stco`) | `CNT-2008` |
| `cslg_negative_shift.mp4` | `--cslg-negative-shift` (a `cslg` with `compositionToDTSShift` -1 and no `ctts`) | `CNT-2012` |
| `stco_two_chunks.mp4` | `--stco-two-chunks` (`stco` lists 2 of the 3 chunks, so 10 samples have no chunk) | `CNT-2015` |
| `sdtp_i_not_sync.mp4` | `--sdtp-i-not-sync` (`sdtp` marks sample 2 an I picture, `stss` lists sample 1 only) | `CNT-2018` |
| `stss_every_sample.mp4` | `--stss-every-sample` (an `stss` listing all 30 samples) | `CNT-2019` |
| `sgpd_v0_unknown.mp4` | `--sgpd-v0-unknown` (a version-0 `sgpd` of the unknown grouping type `zzzz`) | `CNT-2020` (and `CNT-1005`: with no entry length the entry is left unparsed) |
| `sbgp_without_sgpd.mp4` | `--sbgp-without-sgpd` (an `sbgp` `roll` with no `sgpd`) | `CNT-2021` |
| `sbgp_too_many_samples.mp4` | `--sbgp-too-many-samples` (an `sbgp` `roll` covering 40 of 30 samples) | `CNT-2022` |
| `elst_starts_beyond_media.mp4` | `--elst-starts-beyond-media` (an `elst` edit whose `media_time` 60000 is past the 30-sample media) | `CNT-3001` |
| `elst_exceeds_media.mp4` | `--elst-exceeds-media` (an `elst` edit from `media_time` 15000 that runs past the media) | `CNT-3002` |
| `elst_rate_2.mp4` | `--elst-rate-2` (an `elst` edit with `media_rate` 2) | `CNT-3003` |
| `elst_short.mp4` | `--elst-short` (an `elst` that covers half of the media) | `CNT-3004` |
| `frag_late_start_no_elst.mp4` | `--frag-late-start-no-elst` (a fragmented file whose first `tfdt` is 3000 with no `edts`) | `CNT-3011` |
| `frag_two_edits.mp4` | `--frag-two-edits` (a fragmented file with a two-edit `elst`) | `CNT-3012` |
| `mfhd_seq_repeats.mp4` | `--mfhd-seq-repeats` (two `moof` boxes with `mfhd.sequence_number` 1) | `CNT-4001` |
| `tfhd_base_and_moof.mp4` | `--tfhd-base-and-moof` (a `tfhd` with both `base_data_offset` and `default-base-is-moof`) | `CNT-4002` |
| `trun_both_flags.mp4` | `--trun-both-flags` (a `trun` with both `first_sample_flags` and per-sample flags) | `CNT-4003` |
| `free_between_moof_mdat.mp4` | `--free-between-moof-mdat` (a `free` box between each `moof` and its `mdat`) | `CNT-4004` |
| `trun_no_defaults.mp4` | `--trun-no-defaults` (a `trun` without sample durations and no `trex` for the track) | `CNT-4005` (and `CNT-4020`: zero-length samples leave a gap before the next `tfdt`) |
| `traf_implicit_bases.mp4` | `--traf-implicit-bases` (a `tfhd` with no base flags in a `moof` with two `traf` boxes) | `CNT-4006` |
| `trun_no_data_offset.mp4` | `--trun-no-data-offset` (a `trun` without `data_offset`) | `CNT-4007` (and `CNT-4021`, `CNT-4022`: the samples start at the `moof`, so no `trun` references the `mdat`) |
| `no_tfdt.mp4` | `--no-tfdt` (a second fragment with no `tfdt`) | `CNT-4008` |
| `tfra_wrong_moof.mp4` | `--tfra-wrong-moof` (an `mfra` whose `tfra` points 4 bytes past the `moof`) | `CNT-4010` |
| `mfro_wrong_size.mp4` | `--mfro-wrong-size` (an `mfro` size 4 bytes too large) | `CNT-4011` |
| `tfdt_gap.mp4` | `--tfdt-gap` (a second `tfdt` that leaves a gap after the first fragment) | `CNT-4020` |
| `trun_past_mdat.mp4` | `--trun-past-mdat` (a `trun.data_offset` 4096 bytes past its `mdat`) | `CNT-4021` |
| `mdat_unreferenced_tail.mp4` | `--mdat-unreferenced-tail` (an `mdat` with 100 bytes no `trun` references) | `CNT-4022` |
| `sidx_wrong_size.mp4` | `--sidx-wrong-size` (the last `sidx` reference's `referenced_size` 4 bytes too large) | `CNT-4030` |
| `sidx_other_timescale.mp4` | `--sidx-other-timescale` (a `sidx` with timescale 1000) | `CNT-4031` |
| `sidx_wrong_duration.mp4` | `--sidx-wrong-duration` (a `sidx` `subsegment_duration` 1000 ticks too long) | `CNT-4032` |
| `sidx_wrong_ept.mp4` | `--sidx-wrong-ept` (a `sidx` whose `earliest_presentation_time` is 1000) | `CNT-4033` |
| `sidx_sap_not_sync.mp4` | `--sidx-sap-not-sync` (a `sidx` that claims a SAP where `trex` marks every sample non-sync) | `CNT-4034` |
| `trun_empty.mp4` | `--trun-empty` (an extra `trun` with no samples) | `CNT-4035` |
| `styp_brands_differ.mp4` | `--styp-brands-differ` (`styp` boxes whose brands differ from the `ftyp`) | `CNT-4036` |
| `saio_not_senc.mp4` | `--saio-not-senc` (a `saio` whose offset does not point at the `senc`) | `CNT-6005` |
| `frag_elst_media_time.mp4` | `--frag-elst-media-time` (a fragmented file whose `elst` starts at `media_time` 5000, while its first fragment is presented at 0) | `CNT-3010` |

| File | `tools/make_broken.py` arguments | Expected code | Also raises (why) |
|---|---|---|---|
| `tfdt_without_iso5.mp4` | `--tfdt-without-iso5` (a fragmented file using `tfdt` and default-base-is-moof whose `ftyp` lists only `isom`) | `CNT-7001` | nothing |
| `mp42_mp4v_no_esds.mp4` | `--mp42-mp4v-no-esds` (an `mp42` file whose `mp4v` sample entry has no `esds` (and no other configuration box)) | `CNT-7002` | nothing |
| `avcc_no_sps.mp4` | `--avcc-no-sps` (an `avcC` with `numOfSequenceParameterSets` 0) | `CNT-7003` | nothing |
| `hvcc_incomplete_array.mp4` | `--hvcc-incomplete-array` (an `hvc1` entry whose `hvcC` arrays have `array_completeness` 0) | `CNT-7006` | nothing |
| `av1c_no_sequence_header.mp4` | `--av1c-no-sequence-header` (an `av01` entry whose `av1C` has no sequence header OBU) | `CNT-7007` | nothing |
| `cmfc_no_mvex.mp4` | `--cmfc-no-mvex` (a `cmfc` file without `mvex` (defaults in `tfhd`)) | `CNT-7011` | `CNT-7012`: no `mvex` is also no `mehd` |
| `cmfc_stco_entries.mp4` | `--cmfc-stco-entries` (a `cmfc` file whose `stco` has one entry) | `CNT-7013` | nothing |
| `cmfc_tfhd_no_base_is_moof.mp4` | `--cmfc-tfhd-no-base-is-moof` (a `cmfc` file whose `tfhd` lacks default-base-is-moof (one `traf`, so the base is still the `moof`)) | `CNT-7015` | nothing |
| `cmfc_no_tfdt.mp4` | `--cmfc-no-tfdt` (a `cmfc` file without `tfdt`) | `CNT-7016` | `CNT-4008`: with no `tfdt` the DTS is inferred |
| `cmfc_sdtp.mp4` | `--cmfc-sdtp` (a `cmfc` file with an `sdtp` (empty: the moov has no samples)) | `CNT-7017` | nothing |
| `cmf2_elst_media_time.mp4` | `--cmf2-elst-media-time` (a `cmf2` file whose `elst` starts at `media_time` 500) | `CNT-7020` | nothing |
| `cmf2_cslg.mp4` | `--cmf2-cslg` (a `cmf2` file with a `cslg`) | `CNT-7021` | nothing |
| `cmf2_avc3.mp4` | `--cmf2-avc3` (a `cmf2` file with an `avc3` sample entry (no parameter sets in `avcC`)) | `CNT-7022` | nothing |
| `cmfs_no_styp.mp4` | `--cmfs-no-styp` (a `cmfs` file without `styp`) | `CNT-7023` | nothing |
| `cmfl_two_moofs.mp4` | `--cmfl-two-moofs` (a `cmfl` file with two `moof` boxes and no `styp` between them) | `CNT-7024` | nothing |
| `cmff_emsg_after_moof.mp4` | `--cmff-emsg-after-moof` (a `cmff` file with an `emsg` between each `moof` and its `mdat`) | `CNT-7025` | `CNT-4004`: the `moof` is not followed by its `mdat` |
| `dash_no_mvex.mp4` | `--dash-no-mvex` (a non-fragmented `dash` file (no `mvex`, `stsz` samples)) | `CNT-7030` | nothing |
| `msix_moof_not_in_sidx.mp4` | `--msix-moof-not-in-sidx` (an `msix` file whose `sidx` references only the first fragment) | `CNT-7032` | nothing |
| `lmsg_not_last.mp4` | `--lmsg-not-last` (two `styp` boxes that both carry `lmsg`) | `CNT-7033` | nothing |
| `m4v_no_ilst.mp4` | `--m4v-no-ilst` (a file branded `M4V` (with its trailing space) without `ilst`) | `CNT-7050` | nothing |
| `mif1_no_meta.mp4` | `--mif1-no-meta` (a `mif1` file without a top-level `meta`) | `CNT-8010` | nothing |
| `cmfc_no_colr.mp4` | `--cmfc-no-colr` (a `cmfc` file whose sample entry has a `btrt` but no `colr`) | `CNT-7018` | nothing |
| `cmfc_no_btrt.mp4` | `--cmfc-no-btrt` (a `cmfc` file whose sample entry has a `colr` but no `btrt`) | `CNT-7019` | nothing |
| `fragments_without_moov.mp4` | `--fragments-without-moov` (a fragmented file without its `moov`: a media segment alone) | `CNT-0005` | nothing |
| `hls_no_tfdt.mp4` | `--hls-no-tfdt` (a fragmented file without `tfdt`, checked as an HLS segment) | `CNT-7040` | `CNT-4008`: with no `tfdt` the DTS is inferred |
| `hls_cmfc_avc3.mp4` | `--hls-cmfc-avc3` (a `cmfc` file with an `avc3` sample entry, checked as an HLS segment) | `CNT-7041` | nothing |

The files of the third table (WI-1.224c part 5) each break one rule of the HDR summary of §8.4.6, which
`diag_coverage_test.cpp` runs on the `hdr_*.mp4` files only (the other files have no `colr`, so each would raise
`CNT-5007`), or one item rule of §8.3.6 or MIAF (§8.4.5). The `heif_*.mp4` files are a `mif1`/`miaf` image built
from the `Heif` description of `tools/make_broken.py`. Each file raises its code and nothing else.

| File | `tools/make_broken.py` arguments | Expected code |
|---|---|---|
| `hdr_colr_vs_av1.mp4` | `--hdr-colr-vs-av1` (an `av01` file whose `colr` says BT.709 and whose sequence header `color_config` says BT.2020 PQ) | `CNT-5001` |
| `hdr_mdcv_vs_sei.mp4` | `--hdr-mdcv-vs-sei` (an `avc1` PQ file whose `mdcv` max luminance (1000 cd/m²) differs from the SEI 137 in each sample (4000 cd/m²)) | `CNT-5003` |
| `hdr_clli_vs_sei.mp4` | `--hdr-clli-vs-sei` (an `avc1` PQ file whose `clli` MaxCLL (1000) differs from the SEI 144 in each sample (4000)) | `CNT-5004` |
| `hdr_av1c_depth.mp4` | `--hdr-av1c-depth` (an `av01` file whose `av1C` says `high_bitdepth` 1 over an 8-bit sequence header) | `CNT-5005` |
| `hdr_avcc_profile.mp4` | `--hdr-avcc-profile` (an `avc1` file whose `avcC` says Main (77) over a High (100) SPS) | `CNT-5006` |
| `hdr_no_colr.mp4` | `--hdr-no-colr` (the base file, checked with the HDR summary: a video track without `colr`) | `CNT-5007` |
| `hdr_transfer_unspecified.mp4` | `--hdr-transfer-unspecified` (a 10-bit `av01` file whose `colr` says BT.2020 primaries with `transfer_characteristics` 2) | `CNT-5008` |
| `hdr_rpu_no_dovi.mp4` | `--hdr-rpu-no-dovi` (an `hvc1` PQ file with a Dolby Vision RPU NAL (type 62) in each sample and no `dvcC`/`dvvC`) | `CNT-5010` |
| `hdr_dovi_no_rpu.mp4` | `--hdr-dovi-no-rpu` (an `hvc1` PQ file with a `dvvC` (profile 8) and no RPU in its samples) | `CNT-5011` |
| `hdr_pq_no_static.mp4` | `--hdr-pq-no-static` (an `avc1` file whose `colr` says PQ, with no `mdcv`, `clli` or SEI 137/144) | `CNT-5012` |
| `hdr_dovi_compat_sdr.mp4` | `--hdr-dovi-compat-sdr` (an `hvc1` file with RPUs and a `dvvC` whose `bl_signal_compatibility_id` 1 (HDR10) contradicts its BT.709 `colr`) | `CNT-5021` |
| `hdr_dvh1_compat.mp4` | `--hdr-dvh1-compat` (a `dvh1` entry, not cross-compatible, whose `dvcC` says `bl_signal_compatibility_id` 1) | `CNT-5022` |
| `heif_iinf_count.mp4` | `--heif-iinf-count` (an `iinf` whose `entry_count` is 2 over one `infe`) | `CNT-8001` |
| `heif_iloc_size.mp4` | `--heif-iloc-size` (an `iloc` whose `offset_size` and `length_size` are 2) | `CNT-8002` |
| `heif_iloc_beyond_eof.mp4` | `--heif-iloc-beyond-eof` (an `iloc` extent that starts 4096 bytes past the `mdat` payload) | `CNT-8003` |
| `heif_ipma_index.mp4` | `--heif-ipma-index` (an `ipma` that associates property 9 of an `ipco` with four) | `CNT-8004` |
| `heif_pitm_unknown.mp4` | `--heif-pitm-unknown` (a `pitm` that names item 2, which no `infe` declares) | `CNT-8005` |
| `heif_no_ispe.mp4` | `--heif-no-ispe` (a MIAF image item without `ispe`) | `CNT-8011` |
| `heif_no_pixi.mp4` | `--heif-no-pixi` (a MIAF primary item without `pixi`) | `CNT-8012` |
| `heif_imir_before_irot.mp4` | `--heif-imir-before-irot` (an image item whose `imir` is associated before its `irot`) | `CNT-8013` |
| `heif_no_colr.mp4` | `--heif-no-colr` (a MIAF image item without `colr`) | `CNT-8014` |

The files of the fourth table (WI-1.224c part 6) break one rule of the CENC encryption map of §8.4.4 or of the
encryption box decoders. Each is a fragmented `encv` file (an `avc1` stream behind `sinf`: `frma`, `schm` `cenc`
and a `tenc` with 8-byte IVs) with a `senc` for the samples of each `traf`. `saio_not_senc.mp4` of the first table is
built on the same file since part 6: a `senc` without the `tenc` of its track would raise `CNT-6001` and `CNT-6015`.

| File | `tools/make_broken.py` arguments | Expected code | Also raises (why) |
|---|---|---|---|
| `cenc_iv_size_unknown.mp4` | `--cenc-iv-size-unknown` (a `senc` with 3-byte IVs in a track whose `schi` has no `tenc`) | `CNT-6001` | `CNT-6015`: with no IV size no record can be read |
| `cenc_tenc_iv_size.mp4` | `--cenc-tenc-iv-size` (a `tenc` with `default_Per_Sample_IV_Size` 4 (and 4-byte IVs in the `senc`)) | `CNT-6003` | `CNT-6001`: the rejected size leaves the IV size unknown |
| `cenc_pssh_data_size.mp4` | `--cenc-pssh-data-size` (a `pssh` whose `DataSize` is 4 more than its data) | `CNT-6004` | nothing |
| `cenc_pssh_unknown_system.mp4` | `--cenc-pssh-unknown-system` (a `pssh` with a SystemID no DRM system registers) | `CNT-6009` | nothing |
| `cenc_iv_size_inferred.mp4` | `--cenc-iv-size-inferred` (a `senc` with 8-byte IVs in a track whose `schi` has no `tenc`) | `CNT-6014` | nothing |
| `cenc_subsamples_short.mp4` | `--cenc-subsamples-short` (a `senc` whose subsamples cover 10 bytes less than the sample) | `CNT-6002` | nothing |
| `cenc_unprotected.mp4` | `--cenc-unprotected` (a `tenc` with `default_isProtected` 0 and no `seig` group) | `CNT-6006` | nothing |
| `cenc_clear_nal_header.mp4` | `--cenc-clear-nal-header` (a `senc` whose subsamples leave only 2 clear bytes, less than the NAL length and header) | `CNT-6007` | nothing |
| `cbcs_per_sample_iv.mp4` | `--cbcs-per-sample-iv` (a `cbcs` track whose `tenc` (v1, pattern 1:9) has 8-byte per-sample IVs) | `CNT-6008` | nothing |
| `cenc_senc_short.mp4` | `--cenc-senc-short` (a `senc` with one record fewer than the samples of its `traf`) | `CNT-6015` | nothing |
| `piff_tenc.mp4` | `--piff-tenc` (a `piff` track whose `schi` holds the PIFF 1.3 TrackEncryptionBox (`uuid`) instead of a `tenc`) | `CNT-6010` | nothing |

`frag_samples_overlap.mp4` (WI-1.224d, `--frag-samples-overlap`) is the fragmented base file whose first `traf` holds
two `trun`s; the second starts 100 bytes before the first ends, so one pair of samples overlaps (`CNT-2016`, from the
sample-layout check over the fragment-extended sample tables, §8.4.1 step 6).

The files of the fifth table (WI-1.224e part a) each raise a §8.5 row that had no emitter before: the `hdlr` decoder
(`CNT-1031`), the Standard-level validation driver (`CNT-1033`..`CNT-1035`), the sample-table expansion (`CNT-2033`)
and its fragment part (`CNT-2032`), and the CENC map and `tenc` decoder (`CNT-6011`..`CNT-6013`). Two older files now
raise one more code each: `trun_no_defaults.mp4` also `CNT-2032` (every fragment sample lasts 0) and
`ctts_v0_negative.mp4` also `CNT-2033` (its negative offsets put the first presented CTS before 0, with no `elst`).

| File | `tools/make_broken.py` arguments | Expected code | Also raises (why) |
|---|---|---|---|
| `hdlr_unknown_handler.mp4` | `--hdlr-unknown-handler` (a `moov/meta` whose `hdlr.handler_type` is `zzzz`) | `CNT-1031` | nothing |
| `tkhd_mdhd_duration.mp4` | `--tkhd-mdhd-duration` (`tkhd.duration` 2 s against an `mdhd` of 1 s, no `elst`) | `CNT-1033` | nothing |
| `tkhd_size_scaled.mp4` | `--tkhd-size-scaled` (`tkhd.width` twice the sample entry's, no `pasp`) | `CNT-1034` | nothing |
| `tkhd_not_in_movie.mp4` | `--tkhd-not-in-movie` (`tkhd.flags` 0x1, a video track without `track_in_movie`) | `CNT-1035` | nothing |
| `frag_zero_duration.mp4` | `--frag-zero-duration` (each `traf`'s second sample lasts 0 ticks, its third 2000) | `CNT-2032` | nothing |
| `ctts_late_start.mp4` | `--ctts-late-start` (every `ctts` offset is 1000 and the track has no `elst`) | `CNT-2033` | nothing |
| `piff_and_cenc.mp4` | `--piff-and-cenc` (a `schi` with a CENC `tenc` and the PIFF TrackEncryptionBox) | `CNT-6011` | `CNT-6010` (the PIFF box itself) |
| `encv_no_sinf.mp4` | `--encv-no-sinf` (an `encv` sample entry with no `sinf`, and no `senc`) | `CNT-6012` | nothing |
| `tenc_zero_kid.mp4` | `--tenc-zero-kid` (a protected `tenc` whose `default_KID` is all zero) | `CNT-6013` | nothing |

`tkhd_flags_reserved.mp4` (WI-1.224e part b, `--tkhd-flags-reserved`) sets `tkhd.flags` 0x13: bit 0x10 is outside the
flags its registry row defines (`CNT-1004`, validation driver at `Standard`). Since part b every encrypted file (a
sample entry with a `sinf`) also raises `CNT-0040`, the encrypted-track notice of the walk, once per track; their
manifest entries list it after their own code.

The other truncation offsets and the 0/1/7/0xFFFFFFFF size words are exercised in memory by the test, which
mutates a base file of its own, so the committed set stays small.

The three Deep-level files (WI-1.222b) have real NAL and OBU structure in their samples and raise their code at the `Deep`
level only; `core/tests/container/brands_test.cpp` checks them, and `diag_coverage_test.cpp` does not (it runs
`Standard`). They have no manifest entry until the spec folds the acceptance test of #803.

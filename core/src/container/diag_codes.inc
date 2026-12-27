// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The CNT-* diagnostic registry (chapter 08 §8.5), one X-macro row per code; a code appears exactly once.
// X(identifier, "code", Severity, "message template", "spec reference")
// SPEC-ASSUMPTION(#138): the fifth column (spec reference) is an addition to the four-column example of §8.5.
// WI-1.200 adds the structure/walk codes CNT-0001..CNT-0007; later work items append their own rows.

X(CNT_0001, "CNT-0001", Info, "unit source policy for this stream (own reader vs libavformat)", "")
X(CNT_0002, "CNT-0002", Warning, "first box is not `ftyp`/`styp` (QuickTime without `ftyp` is legal)", "14496-12 §4.3")
X(CNT_0003, "CNT-0003", Info, "`moov` after `mdat` (not progressive/fast-start)", "")
X(CNT_0004, "CNT-0004", Error, "no `moov` and no `moof`", "14496-12 §8.2.1")
X(CNT_0005, "CNT-0005", Info, "fragment-only stream without `moov` (needs init segment)", "23000-19")
X(CNT_0006, "CNT-0006", Fatal,
  "file shorter than 8 bytes or first 8 bytes not a plausible box header after sniffing as ISOBMFF", "")
X(CNT_0007, "CNT-0007", Info,
  "box at offset `o` not yet expanded (lazy; call `ovt_container_expand`)", "")
X(CNT_0040, "CNT-0040", Warning, "track `track_ID` is encrypted (`scheme_type`); slice/OBU payloads are not parsed and the stream is reported as not decodable", "23001-7 §4")
X(CNT_IVF_0001, "CNT-IVF-0001", Info, "IVF `header_size` is `N` (≠ 32); first frame taken at that offset", "libvpx ivfdec.c")
X(CNT_IVF_0002, "CNT-IVF-0002", Info, "IVF header `frame_count` `N` differs from the walked count `M`", "libvpx ivfdec.c")
X(CNT_IVF_0003, "CNT-IVF-0003", Warning,
  "last IVF frame truncated: `frame_size` `N` exceeds EOF by `M` bytes (clamped)", "")

// WI-1.226 (Annex B splitter, §8.6.3).
X(CNT_ESB_0001, "CNT-ESB-0001", Warning, "`N` bytes of garbage before the first start code / after the last NAL unit",
  "H.264 clause B.1.1")
X(CNT_ESB_0002, "CNT-ESB-0002", Info, "more than 8 `trailing_zero_8bits` after NAL unit `n`", "H.264 clause B.1.2")
X(CNT_ESB_0003, "CNT-ESB-0003", Warning, "empty NAL unit after start code at offset `o`", "H.264 clause B.1.2")
X(CNT_ESB_0004, "CNT-ESB-0004", Info,
  "3-byte start code before SPS/PPS/VPS/AUD/first NAL of an access unit (`zero_byte` required)",
  "H.264 clause B.1.2, H.265 clause B.1.2")
X(CNT_ESB_0005, "CNT-ESB-0005", Error,
  "`forbidden_zero_bit` set in NAL header at offset `o` (false start code or corruption)", "H.264 §7.4.1")

// WI-1.227 (raw AV1 OBU reader, §8.6.4).
X(CNT_OBU_0001, "CNT-OBU-0001", Error,
  "OBU at offset `o` has `obu_has_size_field == 0` outside Annex B framing (undecodable); open fails with "
  "`OVT_E_UNSUPPORTED`",
  "AV1 §5.3.1")
X(CNT_OBU_0002, "CNT-OBU-0002", Info,
  "both Section 5 and Annex B framings parse; `framing` chosen by the first-byte rule", "AV1 §5.2, Annex B")
// SPEC-ASSUMPTION(#279): §8.5 has no row for a length that overruns its enclosing unit or for a malformed OBU
// header / leb128; CNT-OBU-0003 and CNT-OBU-0004 are the proposed rows.
X(CNT_OBU_0003, "CNT-OBU-0003", Warning,
  "length at offset `o` exceeds the bytes left in the file or enclosing unit; unit clamped to `N` bytes",
  "AV1 §5.3, Annex B")
X(CNT_OBU_0004, "CNT-OBU-0004", Error,
  "OBU header, `leb128` or length at offset `o` is malformed; the OBU or the rest of its enclosing unit is skipped",
  "AV1 §4.10.5, §5.3.2")
X(CNT_TS_1001, "CNT-TS-1001", Error,
  "TS_sync_loss: `N` consecutive packets without `0x47` at offset `o`", "TR 101 290 §5.2.1 (1.1)")
X(CNT_TS_1002, "CNT-TS-1002", Error, "Sync_byte_error at packet `k`", "TR 101 290 §5.2.1 (1.2)")
// WI-4.205 (PSI/SI, §8.6.7).
X(CNT_TS_1003, "CNT-TS-1003", Error, "PAT_error_2: PID 0 absent for > 0.5 s / `table_id ≠ 0x00` / scrambled",
  "TR 101 290 §5.2.1 (1.3)")
X(CNT_TS_1005, "CNT-TS-1005", Error, "PMT_error_2: PMT PID absent for > 0.5 s / scrambled", "TR 101 290 §5.2.1 (1.5)")
X(CNT_TS_1006, "CNT-TS-1006", Warning,
  "Continuity_count_error on PID `pid` at packet `k` (`expected`/`got`)", "TR 101 290 §5.2.1 (1.4)")
X(CNT_TS_1007, "CNT-TS-1007", Warning, "PID_error: PID `pid` referenced by PMT but no packets for `T` s",
  "TR 101 290 §5.2.1 (1.6)")
X(CNT_TS_2001, "CNT-TS-2001", Warning,
  "Transport_error: `transport_error_indicator` set at packet `k`", "TR 101 290 §5.2.2 (2.1)")
X(CNT_TS_2002, "CNT-TS-2002", Error, "CRC_error in `table` section on PID `pid`", "TR 101 290 §5.2.2 (2.2)")
X(CNT_TS_2003, "CNT-TS-2003", Warning, "PCR_repetition_error: `D` ms between PCRs on PID `pid` (> 40 ms)",
  "TR 101 290 §5.2.2 (2.3a)")
X(CNT_TS_2004, "CNT-TS-2004", Warning,
  "PCR_discontinuity_indicator_error: PCR jump `D` ms without `discontinuity_indicator` on PID `pid`",
  "TR 101 290 §5.2.2 (2.3b)")
X(CNT_TS_2005, "CNT-TS-2005", Info, "PCR_accuracy_error: `D` ns deviation on PID `pid` (> ±500 ns)",
  "TR 101 290 §5.2.2 (2.4)")
X(CNT_TS_2006, "CNT-TS-2006", Warning, "PTS_error: `D` ms between PTS on PID `pid` (> 700 ms)",
  "TR 101 290 §5.2.2 (2.5)")
X(CNT_TS_2007, "CNT-TS-2007", Warning, "CAT_error: scrambled packets present but no CAT (PID 1)",
  "TR 101 290 §5.2.2 (2.6)")

// WI-1.201 (ISOBMFF box header walk, §8.2.3).
X(CNT_0101, "CNT-0101", Warning, "trailing bytes in a container that cannot hold a box header", "14496-12 §4.2")
X(CNT_0102, "CNT-0102", Error, "truncated `largesize`", "14496-12 §4.2")
X(CNT_0103, "CNT-0103", Error, "`largesize < 16`", "14496-12 §4.2")
X(CNT_0104, "CNT-0104", Warning, "`size == 0` box not at top level", "14496-12 §4.2.2")
X(CNT_0105, "CNT-0105", Error, "nesting deeper than 32", "")
X(CNT_0106, "CNT-0106", Error, "`size < 8` (negative / tiny size)", "14496-12 §4.2")
X(CNT_0107, "CNT-0107", Error, "`uuid` box too short for usertype", "14496-12 §4.2")
X(CNT_0108, "CNT-0108", Error, "box exceeds parent/file end (truncated)", "14496-12 §4.2")
X(CNT_0109, "CNT-0109", Warning, "non-printable box type", "")
X(CNT_0110, "CNT-0110", Error, "FullBox shorter than 4 bytes", "14496-12 §4.2")
X(CNT_0111, "CNT-0111", Error, "more than 1000000 boxes; remaining bytes not walked", "")
// §8.5 finding cap (#1485): the truncation marker that ends a capped ovt_container_validate list (WI-1.224g).
X(CNT_0112, "CNT-0112", Warning, "diagnostics list truncated: {kept} shown, {dropped} further findings not listed",
  "")
X(CNT_1006, "CNT-1006", Info, "QuickTime-style `meta` without version/flags", "QTFF")

// WI-1.202 (FieldBuilder, §8.2.8 / §8.2.9).
X(CNT_1002, "CNT-1002", Error, "decoder hit end of box while reading field (truncated payload)", "")
X(CNT_1007, "CNT-1007", Info, "reserved field has unexpected value", "")

// WI-1.206 (stsd and sample entries, §8.3.2).
X(CNT_1010, "CNT-1010", Error, "`stsd.entry_count` ≠ number of sample entries found", "14496-12 §8.5.2")
X(CNT_1003, "CNT-1003", Warning, "unknown FullBox version", "per box")
X(CNT_1005, "CNT-1005", Info, "unparsed trailing bytes after the last field", "per box")
X(CNT_1011, "CNT-1011", Error,
  "required box missing: `mvhd` in `moov`; `tkhd`, `mdia` in `trak`; `mdhd`, `hdlr`, `minf` in `mdia`; `stbl`, `dinf` in `minf`; `stsd`, `stts`, `stsc`, `stsz|stz2`, `stco|co64` in `stbl` (unless `cmfc`/fragment-only with empty stbl, where `stts/stsc/stsz/stco` must still exist with 0 entries); `mfhd` in `moof`; `tfhd` in `traf`; message names the box and parent", "14496-12 §8.x \"Mandatory: Yes\"")
X(CNT_1012, "CNT-1012", Error,
  "duplicate box where exactly one is allowed (`mvhd`, `tkhd`, `mdhd`, `hdlr`, `stsd`, `stts`, `stsz`, `stco`/`co64`, `tfhd`, `tfdt`, `mehd`, `ftyp`) or duplicate `track_ID`", "14496-12 §8.x \"Quantity: Exactly one\"")
X(CNT_1013, "CNT-1013", Warning,
  "box in a parent where the registry does not allow it (`allowed_parents` non-empty and mismatch); e.g. `colr` in `stbl`, `elst` outside `edts`, `stss` in `traf`", "conformance JSON")
X(CNT_1014, "CNT-1014", Error,
  "box size does not match its fields: payload ends before the fields' declared count (`entry_count` × entry size > payload)", "per box")
X(CNT_1015, "CNT-1015", Warning,
  "box size larger than fields + known children by more than 0 bytes **and** box is one of the fixed-size boxes (`tkhd`, `mdhd`, `mvhd`, `vmhd`, `smhd`, `btrt`, `pasp`, `clli`, `mdcv`, `tfdt`, `mfhd`, `mehd`, `trex`)", "per box")
X(CNT_1024, "CNT-1024", Info,
  "`tkhd.matrix` is neither identity nor a 90°/180°/270° rotation; `TrackInfo.rotation = 0`", "14496-12 §8.3.2")
X(CNT_1032, "CNT-1032", Warning, "`mdhd.timescale == 0` or `mvhd.timescale == 0`", "14496-12 §8.4.2")

// WI-4.214 (phase-4 hand decoders, §8.3): the legacy-box Info of the `stsh` decoder; the PIFF, `nclc`, `esds` and
// `hint` conditions of the same code belong to the §8.5 validation driver.
X(CNT_1030, "CNT-1030", Info, "deprecated / legacy box present: `stsh` (further cases: §8.5 validation driver)",
  "14496-12 §8.6.3")

// WI-1.203 (generated registry wired into the walk, §8.2.3 step 2.10).
X(CNT_1001, "CNT-1001", Info, "unknown fourcc (not in MP4RA/conformance/extra registry)", "")

// WI-1.208 (group C part 2: colour, HDR and Dolby Vision boxes, §8.3.3).
X(CNT_1023, "CNT-1023", Warning, "`clap` yields non-integral or out-of-range aperture", "14496-12 §12.1.4")
X(CNT_5002, "CNT-5002", Warning, "QuickTime `nclc` colr in non-`qt` file", "QTFF")
X(CNT_5020, "CNT-5020", Warning, "`dvcC` used for profile ≥ 8 or `dvvC` for ≤ 7", "DV-ISOBMFF §2.2")

// WI-1.207 (codec configuration records, §8.3.3).
X(CNT_1020, "CNT-1020", Info, "`avc3`/`avc4` sample entry carries SPS/PPS in `avcC` (allowed, but in-band is the point)",
  "14496-15 §5.4")
X(CNT_1021, "CNT-1021", Error, "`av1C.configOBUs` contains an OBU other than sequence header / metadata",
  "AV1-ISOBMFF §2.3.4")
X(CNT_1022, "CNT-1022", Warning, "`vpcC.codecIntializationDataSize` ≠ 0 for VP8/VP9", "VP-ISOBMFF §2.3")

// WI-1.209 (sample tables, §8.3.4 and §8.4.1; the box-level checks of the group D decoders).
X(CNT_2001, "CNT-2001", Warning, "`stts.sample_delta == 0` for a non-last sample", "14496-12 §8.6.1.2")
X(CNT_2002, "CNT-2002", Warning, "`ctts` v0 offset ≥ 2^31 treated as negative", "14496-12 §8.6.1.3")
X(CNT_2003, "CNT-2003", Error, "`stsc.first_chunk` not starting at 1 / not increasing / > chunk count", "14496-12 §8.7.4")
X(CNT_2004, "CNT-2004", Error, "`sample_description_index` 0 or > `stsd.entry_count`", "14496-12 §8.7.4")
X(CNT_2005, "CNT-2005", Error, "sample count mismatch `stts` vs `stsz`/`stz2`", "14496-12 §8.6.1.2")
X(CNT_2006, "CNT-2006", Error, "`stz2.field_size ∉ {4,8,16}`", "14496-12 §8.7.3.3")
X(CNT_2007, "CNT-2007", Error, "chunk/sample byte range beyond end of file", "14496-12 §8.7.5")
X(CNT_2008, "CNT-2008", Error, "both `stco` and `co64` present", "14496-12 §8.7.5")
X(CNT_2009, "CNT-2009", Error, "`stss` sample number out of range or not increasing", "14496-12 §8.6.2")
X(CNT_2010, "CNT-2010", Error, "`sdtp` length ≠ sample count", "14496-12 §8.6.4")
X(CNT_2011, "CNT-2011", Warning, "`ctts` run total ≠ sample count", "14496-12 §8.6.1.3")
X(CNT_2012, "CNT-2012", Warning,
  "`cslg` hints inconsistent with `ctts`: compositionToDTSShift `S` < derived shift `D`, or least/greatest delta ≠ min/max `cts_offset` (informative box; CTS unchanged)",
  "14496-12 §8.6.1.4")
X(CNT_2013, "CNT-2013", Info, "zero-size sample", "")
X(CNT_2014, "CNT-2014", Warning, "`stsc`/`stco` describe more samples than `stsz`", "14496-12 §8.7.4")
X(CNT_2015, "CNT-2015", Error, "samples without a chunk", "14496-12 §8.7.4")
X(CNT_2018, "CNT-2018", Info, "`sdtp` says I-picture but not in `stss` (open GOP)", "14496-12 §8.6.4")
X(CNT_2019, "CNT-2019", Warning, "`stss` present but lists every sample (should be omitted)", "14496-12 §8.6.2")
X(CNT_2020, "CNT-2020", Error, "`sgpd` v0 with unknown grouping type (entry length unknown)", "14496-12 §8.9.3")
X(CNT_2021, "CNT-2021", Error, "`sbgp` index without matching `sgpd` entry", "14496-12 §8.9.2")
X(CNT_2022, "CNT-2022", Warning, "`sbgp` sample total ≠ sample count", "14496-12 §8.9.2")
X(CNT_2030, "CNT-2030", Error, "64-bit overflow while summing durations/offsets", "")
X(CNT_2031, "CNT-2031", Error, "sample count > 50 000 000, table truncated", "")

// WI-1.228 (Y4M reader, §8.6.5).
X(CNT_Y4M_0001, "CNT-Y4M-0001", Info, "Y4M header without `F` tag; 25:1 assumed", "yuv4mpeg(5)")
X(CNT_Y4M_0002, "CNT-Y4M-0002", Error, "Y4M `C` tag `value` unknown; open fails with `OVT_E_UNSUPPORTED`",
  "yuv4mpeg(5), FFmpeg `yuv4mpegdec.c`")
X(CNT_Y4M_0003, "CNT-Y4M-0003", Error, "`FRAME` magic missing at offset `o` (frame `i`); walk stopped", "yuv4mpeg(5)")

// WI-1.229 (raw YUV opening, §8.6.6).
X(CNT_RAW_0001, "CNT-RAW-0001", Warning, "`N` trailing bytes do not form a whole frame (ignored)", "")
X(CNT_RAW_0002, "CNT-RAW-0002", Error,
  "raw format undetermined; `N` candidates (`list`); supply `--raw-format` or a sidecar", "")
X(CNT_RAW_0003, "CNT-RAW-0003", Warning,
  "`N` samples above 2^bd-1 clamped to the declared bit depth; check the pix_fmt (P010 vs yuv420p10le?)", "")
X(CNT_RAW_0004, "CNT-RAW-0004", Info, "raw YUV states no frame rate; 25:1 assumed", "")

// WI-1.220 (EditList and the elst <-> tfdt sanity check, §8.4.2).
X(CNT_3001, "CNT-3001", Error, "edit starts beyond media duration", "14496-12 §8.6.6")
X(CNT_3002, "CNT-3002", Warning, "edit exceeds media duration", "14496-12 §8.6.6")
X(CNT_3003, "CNT-3003", Info, "`media_rate` not 0 or 1 (unsupported by most players)", "14496-12 §8.6.6")
X(CNT_3004, "CNT-3004", Warning, "Σ `segment_duration` ≠ `tkhd.duration`", "14496-12 §8.6.6")
X(CNT_3010, "CNT-3010", Warning, "`elst.media_time` inconsistent with first fragment `tfdt + cts_offset`",
  "23000-19 §7.5.13")
X(CNT_3011, "CNT-3011", Info, "presentation offset implied without `elst`", "")
X(CNT_3012, "CNT-3012", Warning, "multi-segment `elst` in fragmented/CMAF file", "23000-19 §7.5.13")

// WI-1.219a/b (fragment timeline, §8.4.3; CNT-4002 / CNT-4003 are raised by the tfhd / trun decoders, §8.3.5).
X(CNT_4001, "CNT-4001", Warning, "`mfhd.sequence_number` not strictly increasing", "14496-12 §8.8.5")
X(CNT_4002, "CNT-4002", Warning,
  "`tfhd` has both `base-data-offset-present` and `default-base-is-moof`", "14496-12 §8.8.7")
X(CNT_4003, "CNT-4003", Warning,
  "`trun` has both `first-sample-flags-present` and `sample-flags-present`", "14496-12 §8.8.8")
X(CNT_4004, "CNT-4004", Warning, "`moof` not immediately followed by `mdat`", "23000-19 §7.3.2.3")
X(CNT_4005, "CNT-4005", Error,
  "no default sample duration/size/flags (neither `tfhd` nor `trex`) while `trun` omits them", "14496-12 §8.8.7")
X(CNT_4006, "CNT-4006", Info, "implicit base data offsets with several `traf`s", "14496-12 §8.8.7")
X(CNT_4007, "CNT-4007", Warning,
  "first `trun` of a `traf` without `data_offset` and no `base_data_offset`", "14496-12 §8.8.8")
X(CNT_4008, "CNT-4008", Info, "`tfdt` absent; DTS inferred by continuity", "14496-12 §8.8.12")
X(CNT_4010, "CNT-4010", Error, "`tfra` entry does not point at a `moof` / wrong time", "14496-12 §8.8.10")
X(CNT_4011, "CNT-4011", Error, "`mfro.size` ≠ `mfra` size", "14496-12 §8.8.11")
X(CNT_4020, "CNT-4020", Warning, "`tfdt` discontinuity (gap or overlap vs previous fragment)", "14496-12 §8.8.12")
X(CNT_4021, "CNT-4021", Error, "fragment sample outside its `mdat`", "14496-12 §8.8.8")
X(CNT_4022, "CNT-4022", Info, "bytes in `mdat` not referenced by any `trun`", "")
X(CNT_4030, "CNT-4030", Warning, "`sidx.referenced_size` ≠ actual bytes", "14496-12 §8.16.3")
X(CNT_4031, "CNT-4031", Info, "`sidx.timescale` ≠ track timescale", "14496-12 §8.16.3")
X(CNT_4032, "CNT-4032", Warning, "`sidx.subsegment_duration` ≠ Σ `trun` durations", "14496-12 §8.16.3")
X(CNT_4033, "CNT-4033", Info, "`sidx.earliest_presentation_time` ≠ first CTS", "14496-12 §8.16.3")
X(CNT_4034, "CNT-4034", Warning, "`starts_with_SAP` but first sample is non-sync", "14496-12 §8.16.3")
X(CNT_4035, "CNT-4035", Warning, "fragment `trun` sample count 0 and not `duration-is-empty`", "14496-12 §8.8.8")
X(CNT_4036, "CNT-4036", Info, "`styp` brands differ between segments of one file", "14496-12 §8.16.2")
X(CNT_6005, "CNT-6005", Warning, "`saio` does not point at `senc` sample data", "23001-7 §7.1")

// WI-1.213 (group H: encryption boxes, §8.3.8). SPEC-ASSUMPTION(#794): CNT-6014 is the Info the spec asks for when the
// `senc` IV size had to be inferred.
X(CNT_6001, "CNT-6001", Error, "`senc` IV size unknown and not inferable", "23001-7 §7.2")
X(CNT_6003, "CNT-6003", Error, "`tenc` IV size ∉ {0,8,16}", "23001-7 §8.2")
X(CNT_6004, "CNT-6004", Error, "`pssh.DataSize` inconsistent with box size", "23001-7 §8.1")
X(CNT_6009, "CNT-6009", Warning, "`pssh` with unknown SystemID", "")
X(CNT_6014, "CNT-6014", Info, "`senc` IV size inferred from the box size (no `tenc` known)", "23001-7 §7.2")

// WI-1.221 (CENC per-sample map, §8.4.4); CNT-6015 was added by the amendment of #808.
X(CNT_6002, "CNT-6002", Error, "subsample clear+protected ≠ sample size", "23001-7 §7.2")
X(CNT_6006, "CNT-6006", Info, "encrypted track with all samples unprotected", "23001-7")
X(CNT_6007, "CNT-6007", Warning, "subsample protects NAL length/header bytes", "23001-7 §9")
X(CNT_6008, "CNT-6008", Info, "`cbcs` with per-sample IV", "23000-19 §8.2.2")
X(CNT_6015, "CNT-6015", Warning, "per-sample encryption record missing or truncated", "23001-7 §7.2")

// WI-1.216 (group K: `uuid` boxes, §8.3.9).
X(CNT_6010, "CNT-6010", Info, "PIFF (pre-CENC) encryption boxes", "PIFF 1.3 §5.3")

// WI-4.208 (DASH MPD parser, §8.10). SPEC-ASSUMPTION(#349): §8.5 has no DASH family; CNT-DASH-0001..0009 are the
// proposed rows.
X(CNT_DASH_0001, "CNT-DASH-0001", Info,
  "dynamic MPD (`type=\"dynamic\"`) snapshotted: expanded as written, live edge not tracked", "23009-1 §5.3.1.2")
X(CNT_DASH_0002, "CNT-DASH-0002", Info, "`xlink:href` on `element` ignored (remote elements are not resolved)",
  "23009-1 §5.5")
X(CNT_DASH_0003, "CNT-DASH-0003", Info,
  "SegmentBase `indexRange` not resolved (no sidx available): the representation is one segment", "23009-1 §5.3.9.2")
X(CNT_DASH_0004, "CNT-DASH-0004", Warning,
  "open-ended or oversized segment sequence cannot be fully expanded (`reason`)", "23009-1 §5.3.9.6")
X(CNT_DASH_0005, "CNT-DASH-0005", Warning,
  "invalid template identifier or format tag in `template`; the string is used as written", "23009-1 §5.3.9.4.4")
X(CNT_DASH_0006, "CNT-DASH-0006", Warning, "Representation or SegmentTemplate has no usable segment information",
  "23009-1 §5.3.9")
X(CNT_DASH_0007, "CNT-DASH-0007", Warning, "invalid attribute value `v` ignored", "23009-1 §5.3")
X(CNT_DASH_0008, "CNT-DASH-0008", Warning, "SegmentList `SegmentURL` count differs from its SegmentTimeline",
  "23009-1 §5.3.9.3")
X(CNT_DASH_0009, "CNT-DASH-0009", Fatal, "not a well-formed MPD (XML error or no `MPD` root element)", "23009-1 §5.3.1")

// WI-4.209 (HLS M3U8 parser, §8.10). SPEC-ASSUMPTION(#416): §8.5 has no HLS family (OI-16 defers the manifest-level
// cross-checks); CNT-HLS-0001..0010 are the proposed parse-level rows.
X(CNT_HLS_0001, "CNT-HLS-0001", Fatal, "not an HLS playlist (first line is not `#EXTM3U`)", "RFC 8216 §4.3.1.1")
X(CNT_HLS_0002, "CNT-HLS-0002", Warning, "malformed attribute list in `tag`; the bad items are ignored",
  "RFC 8216 §4.2")
X(CNT_HLS_0003, "CNT-HLS-0003", Warning, "invalid attribute or tag value `v` ignored", "RFC 8216 §4.2")
X(CNT_HLS_0004, "CNT-HLS-0004", Warning,
  "`#EXT-X-BYTERANGE` without `@offset` does not follow a sub-range of the same resource; offset 0 assumed",
  "RFC 8216 §4.3.2.2")
X(CNT_HLS_0005, "CNT-HLS-0005", Warning, "oversized playlist cannot be fully expanded (segment cap)",
  "RFC 8216 §4.3.2")
X(CNT_HLS_0006, "CNT-HLS-0006", Warning,
  "URI line without its `#EXTINF` / `#EXT-X-STREAM-INF`, or a tag without its URI line",
  "RFC 8216 §4.3.2.1, §4.3.4.2")
X(CNT_HLS_0007, "CNT-HLS-0007", Info, "no `#EXT-X-ENDLIST`: live playlist snapshotted as written",
  "RFC 8216 §4.3.3.4")
X(CNT_HLS_0008, "CNT-HLS-0008", Info, "encrypted segments (`METHOD`) are listed, never decrypted",
  "RFC 8216 §4.3.2.4")
X(CNT_HLS_0009, "CNT-HLS-0009", Warning, "playlist mixes master and media tags; treated as a master playlist",
  "RFC 8216 §4.3.4")
X(CNT_HLS_0010, "CNT-HLS-0010", Warning, "`#EXTINF` duration rounds above `#EXT-X-TARGETDURATION`",
  "RFC 8216 §4.3.3.1")

// WI-1.232 (track ↔ stream matching, §8.1.4, §8.7.3).
X(CNT_0901, "CNT-0901", Warning,
  "libavformat stream and container track differ (`item`: codec type, extradata or frame count); never raised for `vpcC`",
  "")
X(CNT_0902, "CNT-0902", Info, "track matched to a libavformat stream by order within its media type", "")
X(CNT_0903, "CNT-0903", Info, "libavformat stream with no container track", "")
X(CNT_0904, "CNT-0904", Info,
  "packets of a stream could not be mapped to container samples by position or DTS (`sample_index = -1`)", "")
X(CNT_1004, "CNT-1004", Info, "reserved flag bits set", "")
X(CNT_1031, "CNT-1031", Warning, "`hdlr.handler_type` unknown (not in `kHandlers`)", "14496-12 §8.4.3")
X(CNT_1033, "CNT-1033", Warning, "`tkhd.duration` (rescaled) differs from `mdhd.duration` by more than one sample duration and no `elst` explains it", "14496-12 §8.3.2")
X(CNT_1034, "CNT-1034", Info, "`tkhd.width/height` ≠ `VisualSampleEntry.width/height` after `pasp`/`clap` (anamorphic or scaled presentation)", "14496-12 §12.1.3")
// SPEC-ASSUMPTION(#1475): Info, not the §8.5 row's Warning: MPEG conformance files write tkhd flags 0x1 and players
// present such tracks anyway.
X(CNT_1035, "CNT-1035", Info, "`tkhd` not `track_in_movie` for a video/audio track", "14496-12 §8.3.2")
X(CNT_2016, "CNT-2016", Error, "sample byte ranges overlap (within or across tracks)", "")
X(CNT_2017, "CNT-2017", Warning, "sample outside any `mdat` payload", "14496-12 §8.1.1")
X(CNT_2032, "CNT-2032", Warning, "DTS not strictly increasing between consecutive samples (`delta 0`) in a video track", "14496-12 §8.6.1.2")
X(CNT_2033, "CNT-2033", Warning, "first presented CTS (`min CTS`) ≠ 0 and no `elst` (presentation starts late; players apply an implicit offset)", "14496-12 §8.6.6")

// WI-1.231 (unit splitter, §8.7.4). CNT-9001 is raised as a Warning for a zero-length NAL (§8.7.4 rule 1).
X(CNT_9001, "CNT-9001", Error,
  "sample bytes do not split into units cleanly (NAL length exceeds sample, OBU size overrun)",
  "14496-15 §5.3.4.2 / AV1-ISOBMFF §2.4")
X(CNT_9002, "CNT-9002", Warning, "Annex B start codes found inside an `avc1`/`hvc1` sample (muxer bug)",
  "14496-15 §4.3")
X(CNT_9003, "CNT-9003", Warning, "AV1 `OBU_TEMPORAL_DELIMITER` inside a sample", "AV1-ISOBMFF §2.4")

// WI-1.223 (HdrMetadata summary, §8.4.6).
X(CNT_5001, "CNT-5001", Warning, "`colr` nclx differs from SPS VUI / AV1 `color_config`", "14496-12 §12.1.5")
X(CNT_5003, "CNT-5003", Info, "`mdcv` differs from SEI 137", "ST 2086")
X(CNT_5004, "CNT-5004", Info, "`clli` differs from SEI 144", "CTA-861.3")
X(CNT_5005, "CNT-5005", Error, "`av1C` bit depth/chroma ≠ sequence header", "AV1-ISOBMFF §2.3")
X(CNT_5006, "CNT-5006", Error, "`hvcC`/`avcC` profile/bit depth ≠ SPS", "14496-15")
X(CNT_5007, "CNT-5007", Warning, "`colr` absent on a video track (SDR assumed)", "23000-19 §7.5.3")
X(CNT_5008, "CNT-5008", Warning, "`transfer_characteristics == 2` (unspecified) with 10-bit BT.2020 content", "")
X(CNT_5010, "CNT-5010", Warning, "DV RPU in bitstream, no `dvcC`/`dvvC`", "DV-ISOBMFF")
X(CNT_5011, "CNT-5011", Warning, "`dvcC`/`dvvC` present, no RPU found in probed samples", "DV-ISOBMFF")
X(CNT_5012, "CNT-5012", Info, "PQ without static metadata", "")
X(CNT_5021, "CNT-5021", Warning, "`dv_bl_signal_compatibility_id` contradicts `colr`", "DV-ISOBMFF §2.2")
X(CNT_5022, "CNT-5022", Info, "sample entry `dvh1`/`dvhe` (non-cross-compatible) vs `hvc1`+`dvvC`", "DV-ISOBMFF §3")
X(CNT_6011, "CNT-6011", Info, "both PIFF and CENC signalling", "")
X(CNT_6012, "CNT-6012", Warning, "encrypted sample entry (`encv`/`enca`) without `sinf`/`frma`/`schm`", "14496-12 §8.12")
X(CNT_6013, "CNT-6013", Warning, "`tenc.default_KID` all zero while `default_isProtected == 1`", "23001-7 §8.2")

// WI-1.222 (brand and profile checks, §8.4.5). CNT-8011..8014 (MIAF item properties) are WI-4.213's, below CNT-8010.
X(CNT_7001, "CNT-7001", Warning,
  "`default-base-is-moof`/`tfdt` used but no `iso5`+/`cmfc`/`dash`/`msdh` brand declares them", "14496-12 Annex E")
X(CNT_7002, "CNT-7002", Warning,
  "`mp42` file: `mp4a`/`mp4v` sample entry without `esds`", "14496-14 §5")
X(CNT_7003, "CNT-7003", Error,
  "`avc1`/`avc2` sample entry with `numOfSequenceParameterSets == 0`", "14496-15 §5.3.4")
X(CNT_7005, "CNT-7005", Error,
  "`hvc1` sample entry whose `hvcC` arrays lack VPS, SPS or PPS", "14496-15 §8.4.1")
X(CNT_7006, "CNT-7006", Info,
  "`hvc1` sample entry with `array_completeness == 0`", "14496-15 §8.3.3")
X(CNT_7007, "CNT-7007", Error,
  "`av1C.configOBUs` does not contain exactly one `OBU_SEQUENCE_HEADER`", "AV1-ISOBMFF §2.3.4")
X(CNT_7010, "CNT-7010", Error,
  "`cmfc` file with `N` `trak` boxes (exactly one required)", "23000-19 §7.3.2")
X(CNT_7011, "CNT-7011", Error,
  "`cmfc` file without `mvex`/`trex`", "23000-19 §7.3.2")
X(CNT_7012, "CNT-7012", Info,
  "`cmfc` file with `mvhd.duration ≠ 0` and no `mehd`", "23000-19 §7.3.2")
X(CNT_7013, "CNT-7013", Error,
  "`cmfc` file whose `stbl` tables are not empty (`box.entry_count == N`)", "23000-19 §7.3.2")
X(CNT_7014, "CNT-7014", Error,
  "`cmfc` `moof` `k` with `N` `traf` boxes (exactly one required)", "23000-19 §7.3.2")
X(CNT_7015, "CNT-7015", Warning,
  "`cmfc` `tfhd` of fragment `k` without `default-base-is-moof`", "23000-19 §7.3.2")
X(CNT_7016, "CNT-7016", Error,
  "`cmfc` `traf` of fragment `k` without `tfdt`", "23000-19 §7.3.2")
X(CNT_7017, "CNT-7017", Info,
  "`cmfc` file with `sdtp`/`stss` (not used by CMAF)", "23000-19 §7.3.2")
X(CNT_7018, "CNT-7018", Warning,
  "`cmfc` video sample entry without `colr`", "23000-19 §7.5.3")
X(CNT_7019, "CNT-7019", Info,
  "`cmfc` video sample entry without `btrt`", "23000-19 §7.5")
X(CNT_7020, "CNT-7020", Warning,
  "`cmf2` file with `elst.media_time > 0` (negative composition offsets expected instead)", "23000-19 §7.7")
X(CNT_7021, "CNT-7021", Info,
  "`cmf2` file with `cslg`", "23000-19 §7.7")
X(CNT_7022, "CNT-7022", Info,
  "`cmf2` file with in-band parameter-set entries (`avc3`/`hev1`)", "23000-19 §7.7")
X(CNT_7023, "CNT-7023", Error,
  "`cmfs` segment without a leading `styp`", "23000-19 §7.3.3")
X(CNT_7024, "CNT-7024", Warning,
  "`sidx` not at the segment start, or `cmfl` chunk with more than one `moof`", "23000-19 §7.3.3")
X(CNT_7025, "CNT-7025", Warning,
  "`emsg`/`prft` after the `moof` of a CMAF chunk", "23000-19 §7.3.3")
X(CNT_7030, "CNT-7030", Error,
  "`dash` brand but no `mvex`, or `stsz.sample_count > 0` (self-initialising segment expected)", "23009-1 §6")
X(CNT_7031, "CNT-7031", Error,
  "`msix` brand without `sidx`", "23009-1 §6.3.4")
X(CNT_7032, "CNT-7032", Warning,
  "`msix` file: `moof` at offset `o` not referenced by any `sidx`", "23009-1 §6.3.4")
X(CNT_7033, "CNT-7033", Info,
  "`lmsg` brand on a segment that is not the last", "23009-1 §6.3.4")
X(CNT_7040, "CNT-7040", Error,
  "HLS fMP4 segment without `tfdt`", "HLS Authoring Specification for Apple Devices")
X(CNT_7041, "CNT-7041", Warning,
  "HLS context with `hev1`/`avc3` sample entry (Apple requires `hvc1`/`avc1`)", "HLS Authoring Specification for Apple Devices")
X(CNT_7050, "CNT-7050", Info,
  "iTunes brand (`M4A `/`M4V `/`M4P `/`M4B `) without `ilst`", "")
X(CNT_8010, "CNT-8010", Error,
  "`mif1` file: `meta` lacks required child `box` (`hdlr == pict`, `pitm`, `iinf`, `iloc`, `iprp`)", "23008-12 §10")
// WI-4.213 (MIAF item property rows, §8.4.5).
X(CNT_8011, "CNT-8011", Error, "MIAF image item `item_ID` without `ispe`", "23000-22 §7.3.6")
X(CNT_8012, "CNT-8012", Error, "MIAF primary item `item_ID` without `pixi`", "23000-22 §7.3.6")
X(CNT_8013, "CNT-8013", Warning,
  "transformative properties not in the order `clap`, `irot`, `imir` for item `item_ID`", "23000-22 §7.3.6")
X(CNT_8014, "CNT-8014", Info, "MIAF image item `item_ID` without `colr`", "23000-22 §7.3.6")
// WI-1.214 (group F: metadata and HEIF item boxes, §8.3.6).
X(CNT_8001, "CNT-8001", Error, "`iinf.entry_count` ≠ number of `infe`", "14496-12 §8.11.6")
X(CNT_8002, "CNT-8002", Error, "`iloc` size field ∉ {0,4,8}", "14496-12 §8.11.3")
X(CNT_8003, "CNT-8003", Error, "`iloc` extent outside file/`idat`", "14496-12 §8.11.3")
X(CNT_8004, "CNT-8004", Error, "`ipma` property index out of range", "14496-12 §8.11.14.3")
X(CNT_8005, "CNT-8005", Error, "`iref`/`pitm` references non-existent item", "14496-12 §8.11.12")

// WI-1.222b: the Deep rows that read sample bytes.
X(CNT_7004, "CNT-7004", Warning,
  "SPS/PPS NAL unit inside an `avc1` sample (parameter sets must be out of band)", "14496-15 §5.3.4")
X(CNT_7008, "CNT-7008", Warning,
  "sample `i` contains an `OBU_TEMPORAL_DELIMITER` (SHOULD be omitted)", "AV1-ISOBMFF §2.4")
X(CNT_7009, "CNT-7009", Error,
  "OBU `k` of sample `i` has `obu_has_size_field == 0` and is not the last OBU", "AV1-ISOBMFF §2.4")

// Phase-4 EBML reader (§8.6.7, WI-4.200/4.201): registered with the table; raised by the Matroska reader.
X(CNT_EBML_0001, "CNT-EBML-0001", Error, "invalid EBML variable-size integer at offset `o` (length marker > 8 bytes or reserved all-ones id)", "RFC 8794 §4")
X(CNT_EBML_0002, "CNT-EBML-0002", Warning, "unknown-size element `id` outside `Segment`/`Cluster`", "RFC 8794 §6.2, RFC 9559")
X(CNT_EBML_0003, "CNT-EBML-0003", Error, "element `id` extends past its parent / EOF (truncated)", "RFC 8794 §6")
X(CNT_EBML_0004, "CNT-EBML-0004", Warning, "`CRC-32` element mismatch in master `id`", "RFC 8794 §11.3.1")
X(CNT_EBML_0005, "CNT-EBML-0005", Info, "element id `0x…` not in the Matroska schema (shown as hex)", "RFC 9559")
// WI-4.202 (#1213): model-level EBML findings, raised by the Matroska model.
X(CNT_EBML_0006, "CNT-EBML-0006", Warning, "value of element `id` has size `n`, invalid for type `t` (the element stays opaque: `payload_span`, no `Field`)", "RFC 8794 §7")
X(CNT_EBML_0007, "CNT-EBML-0007", Warning, "EBML walk stopped at the `{depth|node}` bound (`limit`) (analogue of CNT-0105/CNT-0111; `WalkResult.bound_hit` set)", "")
X(CNT_EBML_0008, "CNT-EBML-0008", Warning, "mandatory element `name` missing in `parent` (`min_occurs ≥ 1` per `EbmlElementDef`)", "RFC 8794 §11.1")

# 8 — Container inspection and demuxing

> **Status:** normative chapter of the OVT Requirements & Architecture Specification. Conforms to `00-backbone.md` (ADR-001 C++20, ADR-006 own ISOBMFF reader + libavformat demux, ADR-010 FlatBuffers). Background facts: Appendix B.2 and F.6. Where this chapter and the backbone disagree, the backbone wins.
>
> **Audience:** implementers (coding agents) with little ISOBMFF background. Every algorithm is numbered; every interface is code; every box lists its fields in spec order. Spec citations: `14496-12` = ISO/IEC 14496-12:2022 (ISOBMFF), `14496-14` = MP4 file format, `14496-15` = NAL-unit-structured video carriage (AVC/HEVC/VVC), `23001-7` = Common Encryption (CENC), `23000-19` = CMAF, `23008-12` = HEIF, `AV1-ISOBMFF` = AOM "AV1 Codec ISO Media File Format Binding" v1.2.0, `VP-ISOBMFF` = "VP Codec ISO Media File Format Binding", `Opus-ISOBMFF` = "Encapsulation of Opus in ISO Base Media File Format" v0.8.1, `DV-ISOBMFF` = Dolby "Dolby Vision Streams Within the ISO Base Media File Format" v2.4, `QTFF` = Apple QuickTime File Format Specification (developer.apple.com), `ETSI TS 102 366` = AC-3/E-AC-3.

---

## 8.1 Scope and the two roles

### 8.1.1 What the container module does

The `container` and `demux` modules of `libovt-core` (backbone §0.3) answer two different questions and are deliberately **two separate code paths**:

| Role | Question answered | Implementation | Output |
|---|---|---|---|
| **A. Inspection** | "What exactly is in this file, byte by byte?" | OVT's own readers in `core/src/container/` (ISOBMFF, IVF, Annex B, AV1 OBU, Y4M, raw YUV; later EBML, MPEG-TS, DASH/HLS virtual file, MXF) | `ContainerTree` FlatBuffer (boxes → fields → byte/bit spans), `TrackInfo[]`, `SampleTable`, `EditList`, `FragmentTimeline`, `EncryptionInfo`, `HdrMetadata`, `Diagnostic[]` |
| **B. Demux** | "Give me the next compressed packet for the decoder." | `ovt::demux::Demuxer`, a thin C++ wrapper over **libavformat** (`core/src/demux/`) | `Packet` objects (one container sample) split into **units** (NAL units / OBUs) in the form the plugin ABI expects (backbone §0.6.2) |

Rules:

1. Role A MUST never depend on libavformat. Role B MUST never be used to build the inspection tree.
2. Everything the GUI shows in the container panel, hex view, sample table and timeline panels comes from Role A.
3. The **playback path** (ADR-009) always uses Role B.
4. The **analysis path** (ADR-009) uses Role A's `SampleTable` to locate sample bytes for the formats OVT has its own reader for (`isobmff`, `ivf`, `annexb`, `obu`), reading bytes through `RandomAccessFile` and splitting them into units with the unit splitter of §8.7.4. For formats without an own reader in the current phase (Matroska, MPEG-TS, MXF before phase 4) the analysis path uses Role B packets. The choice is made once per `ovt_Stream` by `ovt::container::unit_source_policy(format)` and, for container-backed streams (ISOBMFF and the Role B formats), is reported in `StreamIndex.diagnostics` as `CNT-0001` (Info) so a tester can see which path produced the units; the elementary formats `annexb`, `obu` and `ivf` have no choice to report and emit none (#953). **Unsupported under Role A (accepted `spec-question` #2115):** a Matroska track whose frames use `ContentCompAlgo` 0 (zlib), 1 (bzlib) or 2 (lzo) does not open: `ovt_stream_open` fails with `OVT_E_UNSUPPORTED` and the message names the content compression; there is no silent fallback to libavformat and no decompression in the own reader (no corpus file uses one). The compression applies to frames only when `ContentEncodingScope` has bit 0x1 set (the RFC 9559 default, 1, as libavformat reads it); an encoding whose scope is only CodecPrivate (2) or only the next encoding (4) leaves the frames as stored, so such frames neither get the header-stripping prefix nor are refused; only the first `ContentEncoding` is considered, as libavformat does. Header stripping (`ContentCompAlgo` 3) is re-inserted by Role A (WI-4.215b).
5. Both roles read the file **only** through `ovt::io::RandomAccessFile` (backbone §0.3). No `mmap`, `fopen`, `std::ifstream` anywhere in `core/src/container/` or `core/src/demux/`.

### 8.1.2 Requirements realised by this chapter

Requirement ids are defined only in chapter 04; this table copies chapter 04's sentences and names what realises them here. Ids in the `FR-<AREA>-1nn` range were added to chapter 04 from this chapter's review.

| ID | Requirement (chapter 04 text) | Realised by | Acceptance test |
|---|---|---|---|
| FR-GEN-004 | OVT MUST open the following inputs by content sniffing, not by file extension: ISOBMFF (`ftyp`/`moov`/`moof`/`styp` at offset 0 or after a `wide`/`free` box), IVF (`DKIF` signature), H.264/HEVC Annex B byte streams (start code `0x000001`), AV1 low-overhead OBU streams (OBU header with `obu_has_size_field = 1`, AV1 §5.3.1) and AV1 Annex B length-delimited streams, Y4M (`YUV4MPEG2` magic) and headerless raw YUV (requires a format description). | §8.6.1 (`format_sniff.cpp`), WI-1.200 | Given `tests/corpora/manifest.json` entries tagged `container-smoke` of every format, When `ovt probe f` runs, Then `ContainerTree.format` equals the manifest's `expected.format` for every file. |
| FR-GEN-011 | OVT MUST accept files of at least 64 GiB and MUST NOT read the entire file into memory to open it. | §8.1.1 rule 5, §8.2.2 (`RandomAccessFile` windows), §8.2.4 (lazy tree), §8.8 (page cache) | Given a 4 GiB MP4 with `moov` first, When the tree is built, Then the `RandomAccessFile` read counter reports < 16 MiB read (test `isobmff_lazy_mdat`). |
| FR-CNT-001 | The ISOBMFF reader MUST parse every box in a file into a `BoxNode` with `fourcc`, `file_span` (whole box including header), `header_length` (8, 16 for `largesize`, +16 for `uuid`) and `children`, including boxes whose type is unknown to the registry (emitted with empty `fields` and a non-empty `payload_span`). | §8.2.3–§8.2.5, WI-1.201 | Given any MP4 tagged `container-smoke`, When `ovt probe --boxes --expand all --format json f.mp4` runs, Then the sum of top-level `file_span.length` equals the file size, and every box reported by `MP4Box -diso` is present with the same size. |
| FR-CNT-002 | The reader MUST decode the payload fields of at least these boxes into `Field` nodes with `BitSpan` relative to the box start and `spec_ref`: `ftyp`, `mvhd`, `tkhd`, `mdhd`, `hdlr`, `elst`, `stsd` and its sample entries, `avcC` (ISO/IEC 14496-15 §5.3.3.1), `hvcC` (§8.3.3.1), `av1C` (AV1 ISOBMFF binding §2.3), `colr`, `pasp`, `clap`, `mdcv`, `clli`, `btrt`, `stts`, `ctts`, `stss`, `stsc`, `stsz`/`stz2`, `stco`/`co64`, `sdtp`, `sgpd`, `sbgp`, `mehd`, `trex`, `mfhd`, `tfhd`, `tfdt`, `trun`, `sidx`, `ssix`, `emsg`, `pssh`, `tenc`, `senc`, `saiz`, `saio`, `schm`, `frma`. | §8.3 (hand decoders), §8.2.8 (`FieldBuilder`), WI-1.205–WI-1.216 | Given `tkhd` of any corpus file, When fields are re-read from the file at `offset + span.bit_offset/8`, Then the values equal `Field.uvalue`/`ivalue` (test `isobmff_span_roundtrip`). |
| FR-CNT-003 | Field names MUST be the exact identifiers used in ISO/IEC 14496-12 syntax (for example `creation_time`, `timescale`, `sample_delta`, `default_sample_flags`), and `Field.spec_ref` MUST name the section (for example `ISO/IEC 14496-12 8.6.1.2`). | §8.2.8 (`FieldBuilder` names), §8.2.10 (registry `spec_ref`), §8.3 notation | Given `tkhd` of any corpus file, When decoded, Then the field names are exactly `creation_time, modification_time, track_ID, reserved, duration, …` and every `Field.spec_ref` begins with `ISO/IEC 14496-12 §8.3.2`. |
| FR-CNT-004 | The reader MUST never read the payload of `mdat` or `idat` boxes while building the tree, and MUST expand the children of `moov`, `trak`, `moof` and `meta` lazily through `ovt_container_expand` so that opening a file reads at most the box headers plus `moov`/`moof` payloads. | §8.2.4, WI-1.204 | Given a 4 GiB MP4 with `moov` first, When the tree is built, Then `mdat`/`idat` payload bytes are never read (`bytes_read` < 16 MiB) and `moov/trak` children are expanded only through `ovt_container_expand` (test `isobmff_lazy_mdat`). |
| FR-CNT-005 | For each video track the reader MUST produce a `TrackInfo` with `track_id`, `handler`/`handler_fourcc`, `codec` (from the sample entry: `avc1`/`avc3` → H264, `hvc1`/`hev1` → H265, `av01` → AV1), `timescale`, `duration`, `language`, `width`/`height` and `coded_width`/`coded_height` (from `tkhd` and the sample entry), `edit_list_present`, `sample_count`, `codec_private` bytes (`avcC`/`hvcC`/`av1C` payload) and the `ovt_ColorDescription` derived from `colr` (`nclx`), `mdcv` and `clli`. | §8.1.3, WI-1.217 | Given `avc1`, `hvc1`, `av01` corpus files, When `ovt probe --tracks --format json` runs, Then `codec`, `timescale`, `duration`, `width/height`, `codec_private[0].fourcc` and `sample_count` equal `MP4Box -info` after the normalisation of §8.9.2. |
| FR-CNT-006 | The reader MUST build a `SampleTable` view for each track giving, for every sample, `offset`, `size`, `dts`, `cts_offset` (CTS = `dts + cts_offset`, after `ctts`), `is_sync` (from `stss` or `trun` sample flags), `chunk_index` and `fragment_index`, for both non-fragmented (`moov`-only) and fragmented (`moof`-based, including `tfdt` and `default_base_is_moof`) files. | §8.4.1, §8.4.3, WI-1.218, WI-1.219 | Given any corpus file, When `ovt probe --samples -t N --format csv` runs, Then every row equals the row in `MP4Box -dts` (DTS, CTS, size, offset, RAP) after the normalisation of §8.9.2. |
| FR-CNT-007 | The reader MUST split each sample of an `avc1`/`hvc1`/`hev1`/`avc3` track into NAL units using the `lengthSizeMinusOne` value from `avcC`/`hvcC` (ISO/IEC 14496-15 §5.3.4.2) and each sample of an `av01` track into OBUs (AV1 ISOBMFF binding §2.4), producing `Unit` records with `file_span`, `prefix_span` and `sample_index`. | §8.7.4 (`unit_split.cpp`), WI-1.231 | Given `avc1`, `hev1`, `av01` corpus files, When `ovt_stream_unit_bytes` is called for unit 0, Then `out_raw.data[0]` is a NAL header (not `0x00`) for H.26x and bit 1 of the AV1 OBU header (`obu_has_size_field`) is set. |
| FR-CNT-008 | When a track is encrypted (`encv` sample entry with `sinf`/`schm`/`tenc`), the reader MUST report `EncryptionInfo` (`scheme_type` = `cenc`/`cbc1`/`cens`/`cbcs`, `default_kid`, `default_is_protected`, `pssh` system IDs) and MUST mark the stream as not decodable with diagnostic `CNT-0040` rather than attempting to parse encrypted slice data. | §8.3.8 (group H), §8.4.4, WI-1.213, WI-1.221 | Given `syn_mp4_cenc_cbcs` (chapter 14 §14.3.3), When `ovt probe --enc --format json` runs, Then `encryption[0].scheme_type == "cbcs"`, `default_kid` is 16 bytes and `diagnostics[]` contains `CNT-0040`. |
| FR-CNT-009 | The reader MUST validate structural constraints and emit `Diagnostic` entries for at least: box extends past parent (`CNT-0108`), `stsz` sample count ≠ `stts` total (`CNT-2005`), `stco` offset beyond EOF (`CNT-2007`), missing `stsd` (`CNT-1011`), `trun` without `tfhd` (`CNT-1011`), `sidx` referenced range mismatch (`CNT-4030`), `ftyp` not first box (`CNT-0002`, Warning) — codes per the registry in chapter 8 §8.5. | §8.5, WI-1.224 | Given every file under `tests/corpora/synthetic/isobmff-broken/` (ids `syn_mp4_broken_*`), When `ovt probe --validate` runs, Then the `expected.diagnostics` codes of the manifest entry are emitted (`ctest -R diag_coverage`). |
| FR-CNT-010 | The IVF reader MUST parse the 32-byte file header (`DKIF`, version, header size, fourcc, width, height, frame rate numerator/denominator, frame count) and the 12-byte frame headers (frame size, 64-bit pts) into a `ContainerTree` with `format = "ivf"`, and MUST hand each frame payload to the OBU splitter. | §8.6.2, WI-1.225 | Given `syn_av1_tiles_cdef_lr` (IVF), When `ovt probe --format json` runs, Then `format == "ivf"`, the root `fields` hold the 32-byte header values and `sample_tables[0].count` equals the walked frame count. |
| FR-CNT-011 | The Annex B reader MUST split H.264 and HEVC byte streams at 3- and 4-byte start codes (H.264 Annex B §B.1.1; H.265 Annex B §B.2), MUST attribute `zero_byte` and `trailing_zero_8bits` to `prefix_span`, and MUST exclude `cabac_zero_words` from the NAL payload. | §8.6.3, WI-1.226 | Given `syn_h264_multislice_cavlc` (`.264`) and `syn_h265_amp_sao_on` (`.265`), When split, Then every `Unit.prefix_span` covers exactly `zero_byte? + 00 00 01` and the unit count equals `ffprobe -show_packets` NAL count (chapter 14 §14.4). |
| FR-CNT-012 | The raw AV1 OBU reader MUST support both the low-overhead format (AV1 §5.2, `obu_has_size_field = 1`) and Annex B (`temporal_unit_size`, `frame_unit_size`, `obu_length` leb128 prefixes), MUST group OBUs into temporal units at each `OBU_TEMPORAL_DELIMITER`, and MUST reject `obu_has_size_field = 0` outside Annex B with `CNT-OBU-0001`. | §8.6.4, WI-1.227 | Given `syn_av1_annexb_obu_split` (both files), When opened, Then `format` is `obu` with `framing == "section5"` / `"annexb"` respectively and one `Unit` per OBU grouped into temporal units at each `OBU_TEMPORAL_DELIMITER`. |
| FR-CNT-013 | The Y4M reader MUST parse the stream header tags `W`, `H`, `F`, `I`, `A`, `C` (including `C420jpeg`, `C420paldv`, `C420mpeg2`, `C420p10`, `C422p10`, `C444p12`, `Cmono`) and `X` comments, MUST map `C` to `chroma_format`, `bit_depth` and `chroma_siting`, and MUST expose each `FRAME` as a raw sample. | §8.6.5, WI-1.228 | Given the Y4M sources of chapter 14 §14.3.3 (`src_720p_8bit.y4m`, `src_1080p_10bit.y4m`), When opened, Then `RawVideoFormat.chroma_format/bit_depth` equal `C420jpeg`/8 and `C420p10`/10 and `frame_count == 60`. |
| FR-CNT-014 | For headerless raw YUV input, OVT MUST require an explicit format description in the grammar `--raw-format WxH:pix_fmt[:fps]` of chapter 12 §12.1.5 (D21; `fps` as `num/den` or a decimal) (`pix_fmt` is an FFmpeg pixel-format name from the accepted set of chapter 8 §8.6.6, for example `yuv420p`, `yuv420p10le`, `nv12`, `p010le`; packed 4:2:2 formats such as `yuyv422`, `uyvy422` and `v210` need their own `frame_bytes` rules and are added by a later WI; frame rate optional; `--raw-offset <bytes>` gives the start offset) and MUST compute `frame_count = floor((file_size − start_offset) / frame_bytes)`. | §8.6.6, WI-1.229 | Given `--raw-format 1280x720:nv12:30000/1001`, When a 1382400 × 30-byte file is opened, Then `frame_bytes == 1382400` and `frame_count == 30`. |
| FR-CNT-015 | OVT MUST parse Matroska/WebM (EBML) element trees with byte spans for every element and MUST produce `TrackInfo` and `SampleTable` views for `V_MPEG4/ISO/AVC`, `V_MPEGH/ISO/HEVC` and `V_AV1` tracks including `CodecPrivate`, `BlockGroup`/`SimpleBlock` timestamps and `Cues`. | §8.6.7 (EBML), WI-4.200–WI-4.203 | Given every Matroska corpus file (§8.9.3), When built, Then `TrackInfo`/`SampleTable` equal `mkvinfo -v -v -z` after normalisation (phase 4). |
| FR-CNT-016 | OVT MUST parse MPEG-2 Transport Streams (ISO/IEC 13818-1) with 188- and 192-byte packets, PAT/PMT, PES headers (PTS/DTS), and MUST produce a `SampleTable` per video PID with access-unit boundaries, plus a bitrate graph source with 10, 100, 250 and 500 ms windows. | §8.6.7 (MPEG-TS), WI-4.204–WI-4.207 | Given tsduck-test `input/*.ts`, When built, Then PID list, PES count and PTS/DTS equal `tsanalyze --json` / ffprobe (phase 4). |
| FR-CNT-017 | OVT MUST open a DASH MPD or HLS master/media playlist as a **virtual file** that concatenates the initialisation segment and media segments of one selected representation/rendition in order, exposing the result through the same `ovt_File` interface so that the ISOBMFF reader and `StreamIndex` work unchanged. | §8.6.7 (DASH/HLS virtual file), WI-4.208–WI-4.210 | Given a local DASH-IF package, When opened through `ovt_container_open_manifest`, Then the tree equals the tree of the concatenated segments (phase 4). |
| FR-CNT-018 | The container tree build for a 1-hour, 1080p, 30 fps progressive MP4 (108 000 samples, `moov` ≈ 2 MiB) MUST complete within the `bench_container_open_moov_1h` budget of chapter 14 §14.9.3 on the M1 reference, excluding lazy children. | §8.2.3 (walk), §8.4.1 (expansion), WI-1.239 | Given `syn_h264_1h_1080p.mp4`, When `bench_container_open_moov_1h` runs (chapter 14 §14.9.3), Then its median and that of `bench_container_sample_table_1h` (track 0 expansion) meet the chapter 14 §14.9.3 budgets (see `tests/perf/budgets.json`; D19). |
| FR-CNT-101 | The ISOBMFF reader MUST survive truncated, size-0, size-1, overlapping and negative-size boxes, emitting diagnostics instead of throwing out of the module (chapter 8 §8.2.3). | §8.2.3, §8.5, WI-1.201, WI-1.224 | Given every file in `tests/corpora/synthetic/isobmff-broken/`, When opened, Then `ovt_container_open` returns `OVT_OK` or `OVT_E_CORRUPT` (never crashes; ASan clean) and `ContainerTree.diagnostics` is non-empty. |
| FR-CNT-102 | The reader MUST compute an `HdrMetadata` summary combining box-level and bitstream-level signalling and MUST flag disagreements with `CNT-5001`…`CNT-5006` (chapter 8 §8.4.6). | §8.4.6, WI-1.223 | Given `syn_h265_main10_pq_hdr` (MP4-wrapped), When probed with `--hdr`, Then `HdrMetadata.kind == HDR10`, `max_cll == 1000`, `max_fall == 400` and `color.transfer == 16`; Given `syn_h265_main10_pq_hdr_mismatch` (chapter 14; `colr` BT.709 over a BT.2020 SPS), Then `CNT-5001`. |
| FR-CNT-103 | `Demuxer` MUST map every libavformat stream to a `TrackInfo` or report `CNT-0901` (chapter 8 §8.1.4). | §8.1.4, WI-1.232, WI-1.232b | Given every corpus MP4, When `ovt probe --demux-check` runs, Then every track with `handler_type` in {`vide`,`soun`,`subt`,`text`} has `avstream_index ≥ 0`, or a `CNT-0901` diagnostic names it. |
| FR-CNT-104 | The GUI and the Python package MUST obtain file bytes only through `ovt_container_bytes` / `ovt_stream_unit_bytes` and MUST NOT map or open the file themselves (chapter 8 §8.8). | §8.8, WI-1.234 | Given the `app/` and `python/` source trees, When `grep -rn "mmap|QFile::map" app/ python/` runs, Then it returns no match except `python/ovt_sidecar/ovt_sidecar/_shm.py`, which maps only host shared-memory objects (§9.7.3, #1518) (CI lint `no_direct_file_access`). |
| FR-CNT-105 | When a raw YUV file is opened without a format description, OVT MUST propose a format when the file size is an exact multiple of a candidate frame size (filename and size heuristics of chapter 8 §8.6.6) and MUST pre-fill the GUI dialog with it. | §8.6.6 steps 3–5, WI-1.229 | Given `foo_1920x1080_yuv420p10le.yuv`, When opened without a sidecar, Then the proposed format is `1920x1080 yuv420p10le` and the dialog is pre-filled. |
| FR-CNT-106 | Every container parser MUST have a libFuzzer target that runs 10 minutes in the nightly fuzz lane without a crash, timeout or leak (chapter 8 §8.9.4). | §8.9.4, WI-1.238 | Given `cmake --preset linux-x64-fuzz`, When `ctest -L fuzz-smoke` runs, Then all `fuzz_container_*` targets exit 0. |

### 8.1.3 `TrackInfo` semantics (schema: chapter 06 §6.4)

The FlatBuffers tables `HandlerType`, `CodecPrivate`, `TrackReference` and `TrackInfo` are defined **once**, in chapter 06 §6.4 (`core/schema/ovt_container.fbs`, landed by WI-0.081); this chapter does not repeat the schema text. This section fixes how each field is derived (WI-1.217):

| Field(s) | Derivation |
|---|---|
| `index` | 0-based position among `trak` boxes in `moov` order; this is the value `ovt_stream_open` takes. |
| `track_id` | `tkhd.track_ID`. Duplicates → `CNT-1012` on the second track. |
| `handler`, `handler_fourcc` | `hdlr.handler_type` as written (`vide`, `soun`, `sbtl`, `subt`, `text`, `meta`, `hint`, `tmcd`, `auxv`) and its enum mapping (`sbtl`/`subt` → `Subtitle`, `text` → `Text`, `tmcd` → `Timecode`, `auxv` → `Auxiliary`, unknown → `Unknown`). |
| `codec`, `sample_entry_fourcc`, `original_format` | first `stsd` entry; mapping `avc1/avc2/avc3/avc4/dvav/dva1 → H264`, `hev1/hvc1/hev2/hvc2/dvhe/dvh1 → H265`, `av01/dav1 → AV1`, `vp09 → VP9`, `vvc1/vvi1 → H266`, `mp4v` with `esds` OTI `0x61`/`0x60` → `MPEG2`; `encv`/`enca`/`resv` → by `sinf/frma.data_format`, which also fills `original_format`. |
| `codec_string` | RFC 6381 `codecs=` value of the first sample entry: AVC `avc1.PPCCLL` from `avcC` (`AVCProfileIndication`, `profile_compatibility`, `AVCLevelIndication`, upper-case hex); HEVC per 14496-15 Annex E (`hvc1.<general_profile_space letter><general_profile_idc>.<profile_compatibility_flags reversed, hex>.<L|H><general_level_idc>.<constraint bytes, trailing zero bytes omitted>`); AV1 per the AV1 ISOBMFF binding §5 (`av01.P.LLT.DD[.M.CCC.cp.tc.mc.F]`, the optional part emitted only when it differs from the defaults); VP9 `vp09.PP.LL.DD`; `mp4a.40.2` style from `esds`; a Dolby Vision entry whose sample entry (or `frma` when encrypted) is a DV-only fourcc (`dvh1`/`dvhe`/`dvav`/`dva1`/`dav1`) carrying `dvcC`/`dvvC` gets `<fourcc>.<PP>.<LL>` (profile and level, two digits each, e.g. `dvh1.08.06`, ETSI TS 103 572), while a cross-compatible entry (`hvc1`/`hev1`/`avc1`/`avc3`/`av01` + `dvvC`, e.g. profile 8.1) keeps its base-codec string and the DV string is only a supplemental codec (#768); otherwise the bare fourcc. |
| `timescale`, `duration`, `duration_seconds` | `mdhd`; all-ones duration → unknown, `duration_seconds = -1`. |
| `movie_timescale`, `tkhd_duration` | `mvhd.timescale`, `tkhd.duration`. |
| `language` | `mdhd.language` unpacked to ISO 639-2/T, overridden by `elng` when present. |
| `enabled`, `in_movie`, `in_preview` | `tkhd.flags` bits 0, 1, 2. |
| `width`, `height` | `tkhd` 16.16 → double (presentation size). |
| `coded_width`, `coded_height` | `VisualSampleEntry.width/height`. |
| `matrix`, `rotation` | `tkhd.matrix` raw (9 × i32); `rotation` = **clockwise** display rotation in degrees, 0/90/180/270, derived from `(a,b,c,d)` (16.16 units, `1.0 = 0x00010000`): `(1,0,0,1)`→0, `(0,1,−1,0)`→90, `(−1,0,0,−1)`→180, `(0,−1,1,0)`→270; else 0 with `CNT-1024` (Info, "non-rotation matrix"). Sign convention (normative, so the ffprobe parity test of WI-1.230 is well defined): `rotation = (−av_display_rotation_get(matrix)) mod 360` — libavformat reports the same matrix `(0,1,−1,0)` as −90 (counter-clockwise), QuickTime and OVT as 90° clockwise. |
| `pixel_aspect`, `clean_aperture` | `pasp` / `clap` children of the first visual sample entry; empty when absent. |
| `channel_count`, `sample_rate`, `sample_size` | `AudioSampleEntry`; `sample_rate` is the 16.16 value (or `esds`/`dOps` value when the entry holds 0). |
| `sample_count` | `stsz`/`stz2 sample_count` plus Σ `trun.sample_count` over all fragments of the track (WI-1.217 counts the `moov` tables only; the fragment part is added lazily by WI-1.219, #768). Matroska: 0 until the `SampleTable` has been built, the real count after that; a consumer that needs it builds the table first (`ovt info`, `ovt probe --tracks`/CSV do; WI-4.202e, #1358). |
| `bitrate_avg_bps`, `bitrate_max_bps` | `btrt.avgBitrate/maxBitrate` when present; else `avg = Σ size × 8 / duration_seconds` and `max` = largest 1-second window, rounded to integer; 0 when unknown. Interim (#768): until the `SampleTable` exists, WI-1.217 derives `avg` without `btrt` only from a constant-size `stsz` (`sample_size × sample_count × 8 / duration_seconds`), else 0, and leaves `max` at 0; WI-1.218 (the first WI that owns the `SampleTable`) fills both fields per this row. |
| `is_fragmented`, `is_encrypted`, `edit_list_present` | `mvex/trex` for this `track_ID`; `sinf` present; `edts/elst` present. |
| `codec_private` | all configuration children of the first sample entry in `stsd` child order (`avcC`, `hvcC`, `av1C`, `vpcC`, `esds`, `dOps`, `dvcC`, `dvvC`, `dvwC`); `codec_private[0].bytes` is what `ovt_AnalysisDecoderApi.create()` receives. |
| `avstream_index` | filled by §8.1.4; −1 until then. |
| `references` | one `TrackReference` per `tref` child. |
| `trak_offset` | `BoxNode.file_span.offset` of the `trak`. |

The derived views (`SampleTable`, `EditList`, `FragmentTimeline`, `EncryptionInfo`, `HdrMetadata`) are separate tables keyed by `track_id` (chapter 06 §6.4) and are built lazily (§8.4).

### 8.1.4 Matching `TrackInfo` to libavformat streams

libavformat's mov demuxer sets `AVStream.id` to `tkhd.track_ID` (source: `libavformat/mov.c`, `mov_read_tkhd`: `st->id = avio_rb32(pb)`). It skips some tracks (e.g. hint tracks, tracks with unsupported `hdlr` types) and may create streams the ISOBMFF reader does not call tracks (none for MP4; for Matroska, attachments are streams). The matching algorithm run by `ovt::demux::match_tracks(std::vector<std::unique_ptr<ovt::fb::TrackInfoT>>& tracks, const Demuxer&)` (the vector `build_tracks` returns; `avstream_index` is written into those `TrackInfoT`s; #870):

1. For each `AVStream s` (index `i`), look up the unique `TrackInfo t` with `t.track_id == s->id`. If exactly one exists and `t.avstream_index == -1`, set `t.avstream_index = i` and continue.
2. If no `TrackInfo` has that id (libavformat renumbered, or the container is not ISOBMFF): fall back to **order matching within media type**: the k-th `AVStream` with `codecpar->codec_type == AVMEDIA_TYPE_VIDEO` is matched to the k-th `TrackInfo` with `handler == Video`, likewise for audio (`soun`) and subtitles (`subt`/`sbtl`/`text`). Emit `CNT-0902` (Info) naming the fallback.
3. If two `TrackInfo`s share a `track_id` (file bug, `CNT-1012` was already emitted by the reader), match the first unmatched in `trak` order and emit `CNT-0901` (Warning) for the other.
4. **Verification.** For each matched pair compare: (a) `codecpar->codec_type` vs `handler`; (b) `codecpar->extradata` vs `TrackInfo.codec_private[0].bytes` — they MUST be byte-identical for `avcC`/`hvcC`/`av1C` (libavformat copies the box payload verbatim; for `av1C` libavformat `mov.c` exports the full record including the 4-byte header as `extradata` (verified at the FFmpeg 7.1.1 pin of chapter 13; `libavcodec/libdav1d.c` parses that layout); for `hvcC` of an `hev1` entry libavformat may rewrite the arrays, so a difference there is reported with the lower severity Info; libavformat exports other `extradata` than the `avcC`/`hvcC` payload for some entries: none for `resv`, `264b`, `hvc2`/`hev2` extractor, HEVC tile and L-HEVC entries, and a longer record than the `hvcC` for the single-track MV-HEVC/SHVC files (the layered configuration appended), so the Warning is expected on such files and the corpus manifest pins each finding with its byte counts, #1751). `vpcC` is **excluded** from the byte comparison because `mov_read_vpcc` parses it into `codecpar->profile`, `bits_per_raw_sample` and the colour fields and leaves `extradata` empty (§8.7.6): compare those derived fields with the decoded `vpcC` fields instead. For `esds` libavformat stores only the DecoderSpecificInfo, so compare against the `DecoderSpecificInfo` field; for `Opus` libavformat synthesises an `OpusHead`, skip the comparison; (c) `s->nb_frames` (when non-zero) vs `sample_count` for non-fragmented files. Any mismatch → `CNT-0901` (Warning) with the differing item, `avstream_index` is kept but `TrackInfo.diagnostics` carries the warning and the GUI shows a yellow badge on the track.
5. Any `AVStream` left unmatched → `CNT-0903` (Info: "libavformat stream i has no container track; playback only").
6. Any `TrackInfo` with `handler ∈ {Video, Audio, Subtitle, Text}` left unmatched → `CNT-0901` (Warning: "track_ID N not exposed by libavformat"); such a track can be inspected but not played.

For non-ISOBMFF formats the mapping is trivial: IVF/Annex B/OBU/Y4M/raw have exactly one `TrackInfo` (`index 0, track_id 1`) and libavformat exposes exactly one stream (`avstream_index = 0`). Matroska: `AVStream.id == TrackNumber`. MPEG-TS: `AVStream.id == PID`. **Every reader exposes through `track_count()`/`track_info(i)` exactly the records its `ContainerTree.tracks` carries, in the same order, and `ovt_container_track_info` returns them** (accepted `spec-question` #1554, WI-1.240c): the IVF, Y4M, raw and MPEG-TS readers already build the records; the Annex B and OBU readers gain the single record (`index 0`, `track_id 1`, `handler Video`, `codec` from the sniffed codec, `timescale 0`, `duration 0`, `sample_count 0`, no `codec_string`: an elementary stream has no sample entry); nothing is decoded and no index is built. MPEG-TS lists one track per PES PID in the reader's PMT/file order, `tracks[].index` being the position in that list (what `--track <n>` means, chapter 12 §12.1.5).

---

## 8.2 ISOBMFF reader design

### 8.2.1 Files and namespaces

```
core/include/ovt/container.h                  C API (ovt_container_*; see backbone §0.6.1 and §8.8)
core/src/container/format_sniff.cpp           sniff(): isobmff | ivf | annexb | obu | y4m | raw | ebml | mpegts | unknown
core/src/container/isobmff/movie.h            ParsedMovie (the in-memory result of the walk, below)
core/src/container/isobmff/box_walk.{h,cpp}   header walk, tree build, lazy expansion (§8.2.3–8.2.5)
core/src/container/isobmff/box_context.h      BoxContext, FieldBuilder (§8.2.6–8.2.8)
core/src/container/isobmff/box_registry.h     BoxDecoder, registry lookup API (§8.2.9)
core/src/container/isobmff/box_registry.gen.cpp   GENERATED by tools/gen_box_registry.py (§8.2.10) — never edit by hand
core/src/container/isobmff/decoders/*.cpp     hand-written field decoders, one file per group of §8.3.1–§8.3.10
core/src/container/isobmff/sample_table.cpp   §8.4.1
core/src/container/isobmff/edit_list.cpp      §8.4.2
core/src/container/isobmff/fragments.cpp      §8.4.3
core/src/container/isobmff/cenc.cpp           §8.4.4
core/src/container/isobmff/brands.cpp         §8.4.5
core/src/container/isobmff/hdr_summary.cpp    §8.4.6
core/src/container/isobmff/validate.cpp       §8.5
core/src/container/{ivf,annexb,obu,y4m,rawyuv}.cpp    §8.6
core/src/demux/demuxer.{h,cpp}, avio_adapter.cpp, unit_split.cpp   §8.7
core/src/container/byte_service.cpp           §8.8
core/tests/container/*.cpp, core/tests/fuzz/fuzz_container_*.cpp
tools/gen_box_registry.py, tools/registry_inputs/   §8.2.10
```

Namespace: `ovt::container::isobmff` for the reader, `ovt::container` for shared types and other formats, `ovt::demux` for the libavformat wrapper.

**`ParsedMovie`** (`movie.h`) is the single in-memory object every algorithm of §8.4 and §8.5 takes as input; it is owned by the `ovt_Container` handle and is never exposed through the C API (the API hands out the FlatBuffers built from it):

```cpp
namespace ovt::container::isobmff {
struct ParsedMovie {
  std::shared_ptr<ovt::io::RandomAccessFile> file;   // the byte source (§8.2.2); VirtualFile for DASH/HLS
  uint64_t file_size;
  std::vector<BoxNodeT> top_level;                   // the tree in file order (chapter 06 §6.4 `BoxNode`, object API), children lazily filled (§8.2.4)
  std::vector<TrackInfoT> tracks;                    // §8.1.3, in `trak` order
  MovieHeader mvhd;                                  // timescale, duration, next_track_ID (decoded group A values)
  std::vector<std::string> brands;                   // ftyp major + compatible brands (deduplicated, in file order)
  std::vector<const BoxNodeT*> moofs;                // top-level moof nodes in file order (fragment timeline input, §8.4.3)
  std::vector<DiagnosticT> diagnostics;              // walk-time (Quick level) diagnostics, §8.5
  const BoxNodeT* find(std::string_view path) const; // "moov/trak[0]/mdia/minf/stbl/stsz"; nullptr when absent. Canonical paths write [k] only where siblings share the fourcc (chapter 11 §11.4.1, #1258); an explicit [0] on a fourcc that occurs once is accepted too: "trak" and "trak[0]" name the same box
};
}
```

Every `build_*` function of §8.4 reads `ParsedMovie` and a `ovt::jobs::Cancel&` token (chapter 07 §7.1.6; checked every ≤ 50 ms of work via `cancel.requested()`), and returns a `flatbuffers::DetachedBuffer` holding the chapter-06 table; the `ovt_Container` stores these buffers and serves them through the C API of chapter 12 §12.3.7.

### 8.2.2 The `BitReader` and `RandomAccessFile` subset this chapter consumes

Both types are defined normatively in chapter 7 (`core/src/bitreader/`, `core/src/io/`). This chapter relies only on the following members; if chapter 7 names them differently, chapter 7 wins and this chapter is edited.

```cpp
namespace ovt::io {
class RandomAccessFile {
public:
  uint64_t size() const noexcept;
  // Reads exactly len bytes at offset into out; throws ovt::IoError if [offset, offset+len) is not inside the file.
  void read_exact(uint64_t offset, std::span<uint8_t> out) const;
  // Returns a view valid until the next call that may evict (page cache, §8.8). len ≤ 1 MiB.
  std::span<const uint8_t> view(uint64_t offset, uint32_t len) const;
  // No bytes_read() member: chapter 7 §7.1.2 owns this class and has none (issue #630). The FR-CNT-004 / FR-GEN-011
  // tests count bytes with a counting RandomAccessFile subclass (the protected constructor exists for this); the
  // user-visible statistic is ovt_container_stats_json (§8.8).
};
}
namespace ovt {
class ParseError : public std::runtime_error { public: uint64_t bit_position; std::string code; };
class BitReader {                            // big-endian, MSB first; every read bounds-checked, throws ParseError("BR-0001") on overrun
public:
  explicit BitReader(std::span<const uint8_t> data, uint64_t base_bit_offset = 0);
  uint64_t u(unsigned nbits);                // 1..64 bits
  int64_t  s(unsigned nbits);                // two's complement
  uint8_t  u8();  uint16_t u16();  uint32_t u24();  uint32_t u32();  uint64_t u64();
  int16_t  i16(); int32_t  i32();  int64_t  i64();
  uint16_t u16le(); uint32_t u32le(); uint64_t u64le();   // for IVF / QuickTime 'enda' payloads only
  std::array<char,4> fourcc();               // 4 bytes
  std::string str_nul(uint64_t max_bytes);   // UTF-8 up to and consuming NUL; stops at max_bytes without NUL (flag)
  std::span<const uint8_t> bytes(uint64_t n);
  void skip_bits(uint64_t n); void skip_bytes(uint64_t n); void align_byte();
  bool byte_aligned() const noexcept;
  uint64_t bit_pos() const noexcept;         // relative to data.begin(), plus base_bit_offset
  uint64_t bits_left() const noexcept; uint64_t bytes_left() const noexcept;
  uint64_t leb128();                         // AV1 leb128(), ≤ 8 bytes, throws on more
  uint64_t mpeg4_expandable_size();          // ISO 14496-1 §8.3.3 sizeOfInstance (1..4 bytes with 0x80 continuation)
};
}
```

### 8.2.3 Box header walk — algorithm

Definitions: a *box header* is `size (u32) + type (4CC)`, optionally `largesize (u64)` when `size == 1`, optionally `usertype (16 bytes)` when `type == 'uuid'`. `header_length` ∈ {8, 16, 24, 32}. `parent_end` is the exclusive end offset of the enclosing box (the file size for the root).

`walk_children(parent_offset, parent_payload_begin, parent_end, depth, ctx) → vector<BoxNode>`:

1. Set `pos = parent_payload_begin`. If `depth > 32` → emit `CNT-0105` (Error, "box nesting deeper than 32") on the parent and return. **Node bound:** one walk (the whole file, or one lazy expansion of §8.2.4) creates at most 1 000 000 `BoxNode`s; when the bound is reached, emit `CNT-0111` (Error, "more than 1000000 boxes; remaining bytes not walked") on the current parent and turn `[pos, parent_end)` of every open parent into a "trailing bytes" node as in 2.1, so the sum of child spans still equals the parent size (#323).
2. **Loop while** `pos < parent_end`:
   1. `remaining = parent_end - pos`. If `remaining < 8`: if `remaining > 0` emit `CNT-0101` (Warning, "N trailing bytes in <parent> that cannot hold a box header") with span `[pos, parent_end)` recorded as a `BoxNode` with `fourcc = ""` and `description = "trailing bytes"`; break.
   2. Read 8 bytes at `pos`: `size32 = u32`, `type = fourcc`. `header_length = 8`.
   3. **QuickTime `wide` quirk:** if `type == 'wide'` and `size32 == 8`, record a `BoxNode{fourcc:"wide", file_span:[pos,pos+8)}` and set `pos += 8`; continue the loop. (`wide` is a placeholder preceding a `mdat` that may need to grow to 64-bit; QTFF "Atoms → wide".)
   4. If `size32 == 1`: require `remaining ≥ 16`, else `CNT-0102` (Error, truncated largesize) and break. `size = u64 at pos+8`, `header_length = 16`. If `size < 16` → `CNT-0103` (Error, "largesize smaller than header"), break.
   5. Else if `size32 == 0`: `size = parent_end - pos` ("box extends to end of file", 14496-12 §4.2.2). Allowed **only** at depth 0 (top level); at depth > 0 emit `CNT-0104` (Warning) and still use `parent_end` (this is what libavformat and GPAC do).
   6. Else `size = size32`. If `size < 8` → `CNT-0106` (Error, "box size N < 8 at offset pos"); **recovery:** if `type` is a printable fourcc that is in the registry **and is not `'uuid'`** (a `uuid` box is never 8 bytes), treat `size = 8` and continue; else break (the remaining bytes become a "trailing bytes" node as in 2.1). (#323)
   7. If `type == 'uuid'`: require `size ≥ header_length + 16`, else `CNT-0107` (Error, for `8 ≤ size < header_length + 16`) and break. Read 16 bytes `usertype`; `header_length += 16`.
   **Every `break` above** (2.1, 2.4, 2.6, 2.7) turns `[pos, parent_end)` into one node with `fourcc = ""` and `description = "trailing bytes"` that carries the finding, so the child spans always sum to the parent size (WI-1.201 acceptance test 1).
   8. **Overflow / end checks** (all in `uint64_t` with `__builtin_add_overflow`): `end = pos + size`. If the addition overflows, or `end > parent_end`: emit `CNT-0108` (Error, "box <type> at pos claims size S, exceeds parent end by D bytes"); set `end = parent_end` and mark the node `truncated = true` (recorded in `description` suffix " [truncated]" and as a diagnostic). Do not break — decode what is there.
   9. Check `type` bytes: each byte MUST be in `0x20..0x7E` or the box is a QuickTime `©xxx` (first byte `0xA9`) or a numeric iTunes key (`ilst` children named `0x00000001..`). Otherwise emit `CNT-0109` (Warning, "non-printable box type") and set `fourcc` to the four-escape form `"\xNN\xNN\xNN\xNN"` (for example `\x00\x00\x00\x01`) for display; decoding is skipped.
   10. Create `BoxNode n{fourcc = type, uuid = usertype?, file_span = {pos, end-pos}, header_length}`. Look up the registry (§8.2.9) with `(type, ctx)` → `entry`. Fill `spec_ref`, `description` from `entry`; if no entry → `CNT-1001` (Info, "unknown box type"), `description = "unknown"`; an unknown usertype under `uuid` is a described box (`description = "unknown uuid"`, §8.3.9), not `CNT-1001` (#898).
   11. If `entry.is_fullbox`: require `end - pos - header_length ≥ 4`, else `CNT-0110` (Error, "FullBox too short for version/flags") and skip decoding; read `version = u8`, `flags = u24` into `n.version`, `n.flags`; `payload_begin = pos + header_length + 4`. Else `payload_begin = pos + header_length`.
   12. **Payload handling** according to `entry.kind`:
       - `Container`: `n.children = walk_children(pos, payload_begin, end, depth+1, ctx.push(n))`.
       - `ContainerWithPrefix` (e.g. `stsd`, `dref`, `iinf`, `ipma` — a fixed prefix, then child boxes): run the hand decoder to consume the prefix (it returns the offset where children start, relative to the reader start, i.e. after the FullBox version/flags) then walk children from there; a `ContainerWithPrefix` with no hand decoder stays a leaf, because the prefix length is unknown (#574).
       - `Leaf`: if a hand decoder exists, run it (§8.2.7); otherwise `n.payload_span = {payload_begin, end - payload_begin}` and `fields` stays empty (the GUI shows the hex). Decoders receive one mutable `BoxContext` per child list, so the side effects of `mvhd`/`tkhd`/`mdhd`/`hdlr` reach later siblings and their subtrees; a decoder registered with `"*"` decorates every more specific generated row of its fourcc, so a context row cannot hide it (#574).
       - `Opaque` (`mdat`, `idat`, `free`, `skip`, `wide`): never read payload bytes; `payload_span` set.
   13. If `n.fourcc == "mdat"` and `ctx.saw_moov == false`: set `ctx.mdat_before_moov = true` (used for `CNT-0003`, Info "moov after mdat (not fast-start)").
   14. `pos = end`; push `n`.
3. Return the vector.

**Top level:** `walk_children(0, 0, file.size(), 0, root_ctx)`. After it returns: if no `ftyp`/`styp` at index 0 → `CNT-0002` (Warning; QuickTime files without `ftyp` are legal, so Warning not Error, and `ctx.quicktime = true` is set when the first box is `moov`/`mdat`/`wide`/`free` and no `ftyp` exists). If no `moov` and no `moof` → `CNT-0004` (Error, "no movie or fragment"), unless a top-level `meta` has a `pitm` child: that file's content is an item (HEIF/AVIF still image, §8.4.5), not a movie, and no `CNT-0004` is raised (#911). If `moof` exists without `moov` → `ctx.fragment_only = true` and `CNT-0005` (Info, "fragment-only stream; open with an initialisation segment to get tracks").

**Truncated files:** the root `parent_end` is the real file size; step 2.8 therefore converts a `moov` whose declared size exceeds the file into a truncated node and continues decoding, so a partially downloaded file still shows what it has. Step 2.1 produces the "trailing bytes" node. A truncated `mdat` yields `CNT-0108` on `mdat` and later `CNT-2007` for every chunk offset beyond EOF.

**Reading strategy:** headers are read with `file.read_exact(pos, 32 bytes or fewer)`. A leaf payload that is to be decoded is read with `file.view(payload_begin, min(len, 1 MiB))`; payloads > 1 MiB that have a hand decoder (`stsz`, `stco`, `co64`, `stts`, `ctts`, `trun`, `senc`, `iloc` can be large) are decoded in **windows** — the decoder walks a `PagedSpan` (§8.8) that transparently fetches 64 KiB pages and constructs one `BitReader` per 1 MiB window of it (the `BitReader` helper of chapter 7 is a public header and stays untouched, so it is never given a paged source; WI-1.209, PR #681); there is no code path that allocates a copy of a payload larger than 1 MiB. `PagedSpan` is built by WI-1.209, the first WI that decodes a leaf larger than 1 MiB; until then every decoder sees at most the 1 MiB window (`kMaxDecodedPayload`) and no decoder is registered for those boxes (issue #630).

### 8.2.4 Lazy traversal rules

1. `moov` and everything under it is parsed **eagerly** when `ovt_container_open` runs (it is small: ≤ a few MB even for hour-long files).
2. `mdat`, `idat`, `free`, `skip`, `wide` payloads are **never** read by the tree builder (FR-CNT-004). Their `BoxNode.payload_span` is set and `fields` is empty.
3. `moof` boxes: at open time only the **header walk** is done (so the tree has `moof` nodes with correct spans and `mfhd.sequence_number`); their `traf` children are decoded **on demand** by `ovt_container_expand(box_offset)` or when a `FragmentTimeline` is requested for a track (which decodes all `moof`s of that track sequentially, in a job with cancellation). An unexpanded top-level `moof` has exactly one child, its `mfhd` (when the first child box is `mfhd`; otherwise none), and carries `CNT-0007`; the sum-of-spans invariant of §8.2.3 step 1 applies to expanded boxes only; `ovt_container_expand(moof_offset)` replaces the children by the full walk and removes `CNT-0007` (issue #631).
   - Exception: when the file is fragmented and has ≤ 64 `moof` boxes, decode them eagerly (CMAF single-file VOD typically has thousands; live chunks few).
4. `sidx`, `ssix`, `mfra`/`tfra`/`mfro` are parsed eagerly (they are the seek index). If `mfro` exists, its `size` is used to locate `mfra` from the end of the file **before** walking the top level, so that a huge file with `moov` after `mdat` can still locate fragments quickly; `locate_mfra()` reads the last 16 bytes and the `mfra` header (24 bytes in all) and returns the offset as a hint, which the reader keeps only if the top-level walk then yields an `mfra` box at that offset and otherwise drops silently (the walk wins; no diagnostic); the `tfra` entries are decoded by the group-E decoders in the normal walk. A GUI that wants only the fragment index can read the located offset without expanding any `moof` (issue #631).
5. `moov` after `mdat`: no special code — the top-level walk skips `mdat` via its header size. For `size == 0` `mdat` (live recording) the `mdat` consumes the rest of the file and `moov` is missing → `CNT-0004`.
6. `ovt_container_expand(box_offset)`: finds the `BoxNode` with `file_span.offset == box_offset`, runs step 2.12 for it if its children/fields were not decoded, and republishes `ovt_container_tree`. Nodes remember `expanded:bool` internally (not in the FlatBuffer).
7. HEIF `iloc` extents and `idat` payloads: `iloc` is decoded eagerly (it is the item index), item payload bytes are read only when the user clicks an item (§8.8).

### 8.2.5 `BoxNode` population rules

| `BoxNode` field | Rule |
|---|---|
| `fourcc` | The 4 bytes as ISO-8859-1 → UTF-8 (so `©nam` displays). Non-printable: 8-hex form (step 2.9). |
| `uuid` | 16 bytes when `fourcc == "uuid"`, else empty. |
| `file_span` | `{box_start, size}` after truncation clamp. |
| `header_length` | 8 / 16 / 24 / 32 (see §8.2.3). FullBox version/flags are **not** part of `header_length`; they are fields with spans. Neither are the fixed 8 bytes of a sample entry (`reserved[6]`, `data_reference_index`; MediaInfo's reading). The 16-byte `usertype` of a `uuid` box **is** part of `header_length` (14496-12 §4.2 puts it in the `Box` header; §8.2.3 step 7; FR-CNT-001): 24, or 32 with `largesize`. mp4box.js `hdr_size` counts the FullBox bytes and the sample-entry fixed part as well, see §8.9.2 rule 2; MediaInfo's 8-byte `uuid` Header block is a documented difference in `tests/golden/isobmff/KNOWN_DIFFS.md` (#1321). |
| `version`, `flags` | Set for FullBoxes; `-1` otherwise. Also emitted as two `Field`s named `version` (`u(8)`) and `flags` (`u(24)`) as the first two fields so the hex view can highlight them. |
| `fields` | From the hand decoder (`FieldBuilder`). Empty when no decoder or when the decoder threw before producing anything. Partially decoded boxes keep the fields produced before the error plus a diagnostic. |
| `payload_span` | For `Opaque` and undecoded leaves: the whole payload. For decoded leaves: the bytes **after** the last consumed field (`{box_end_of_fields, end - that}`) — non-empty means "unparsed remainder", which the validator reports as `CNT-1005` (Info) unless the registry marks the box `has_trailing_data_ok` (e.g. `avcC` may carry extensions, `stsd` sample entries may carry unknown children already walked). |
| `children` | For containers and for sample entries (which are containers after their fixed fields). |
| `spec_ref` | From the registry, e.g. `"ISO/IEC 14496-12:2022 §8.2.2"`. Hand decoders may override for context (e.g. `colr` in `ipco` → `23008-12 §6.5.x`). |
| `description` | Registry description, e.g. `"Movie header, overall declarations"`. |
| `diagnostics` | Everything the walk/decoder emitted for this box; the `Diagnostic.span` is a `BitSpan` relative to the box offset. Tree-level findings (`ContainerTree.diagnostics`: `CNT-0002`, `CNT-0004`, `CNT-0005`, `CNT-0006` and the elementary-stream families) carry a file-relative span (`byte offset × 8`, length 0 when no extent is known). `CNT-0105` is attached to the parent node; `CNT-0003` (an `mdat` before `moov`) is attached to the `moov` node as Info. |

**`Field` population rules** (`FieldBuilder`, §8.2.8):

- `name`: exact spec syntax name (`creation_time`, `track_ID`, `sample_delta`, `lengthSizeMinusOne`, `general_profile_idc`). Arrays produce one parent `Field` named like the spec array (`entries`) with `children` whose `name` is the element struct name and `array_index` is set; element sub-fields are grandchildren. Arrays with > 1024 elements are **summarised**: the `Field` named `entries` gets `uvalue = entry_count`, `svalue = "see Sample Table view"`, and only the first 64 and last 16 elements are materialised as children; the full data is in `SampleTable`. This keeps `ContainerTree` ≤ 8 MiB for any file.
- `kind`/`uvalue`/`ivalue`/`svalue`/`bytes`: exactly one is meaningful per `kind`. Fixed-point 16.16 and 8.8 → `kind = Fixed`, `ivalue = raw`, `svalue = "1.0"` (decimal, 4 places). Fourcc fields → `kind = String`. `Field` has no `derived`, `descriptor`, `enum_name` or `array_index` member (the table is the public schema, backbone §0.5.5): for every non-`String` kind `svalue` carries the derived/enum text listed below and for `String` kinds it is the value itself, so the derived text of a `String` (fourcc) field — brand and handler descriptions — is a sibling `Field` named `<field>.derived` (`kind = String`, empty `span`) directly after the source field (`major_brand.derived`, `handler_type.derived`; for the `compatible_brands[]` array one sibling `compatible_brands.derived` listing `code: description` pairs) (#567); array elements are child fields named `<array name>[<index>]` (`entries[3]`); the `u(n)` descriptor is not stored (#415).
- `span`: `bit_offset = (field_byte_start - box_start) * 8 + bit_in_byte`, `bit_length` = bits consumed. For strings: through the terminating NUL. For byte blobs (`configOBUs`, `Data`): the blob extent.
- `spec_ref`: inherited from the box unless the decoder sets a more specific one (e.g. SPS inside `avcC` → `"ISO/IEC 14496-10 §7.3.2.1.1"`).
- `derived`: human form. Mandatory derivations: timestamps (seconds since 1904-01-01 00:00:00 UTC → ISO 8601 `YYYY-MM-DDThh:mm:ssZ`), durations (`→ 12.345 s` using the enclosing timescale from `ctx`), languages (packed 5-bit → `"eng"`), matrix (`"identity"` when `[0x10000,0,0, 0,0x10000,0, 0,0,0x40000000]`, else `"rotation 90°"` for the standard rotations, else `"custom"`), flag bitfields (list of set names), enumerations (H.273 code → name, e.g. `transfer_characteristics = 16 → "PQ (SMPTE ST 2084)"`), profile/level codes (`AVCProfileIndication 100 → "High"`, HEVC `general_profile_idc 2 → "Main 10"`, AV1 `seq_level_idx 13 → "5.1"`).

### 8.2.6 FullBox version and flags handling

1. The registry entry says `is_fullbox` and lists `known_versions` and `known_flag_bits` (from the conformance JSON).
2. If `version ∉ known_versions`: emit `CNT-1003` (Warning, "unknown version V of <box>; decoding as highest known version") and decode with `min(version, max_known)` — except where the spec says a reader MUST ignore unknown versions (`sgpd`, `stsd` entries): then skip decoding and set `payload_span`.
3. If `flags & ~known_flag_mask`: `CNT-1004` (Info, "reserved flag bits set"), emitted by the §8.5 validation driver once per FullBox node (`flags >= 0`) whose resolved registry entry has `known_flag_mask != 0xFFFFFF`, at `Standard` and `Deep`; the message names the stray bits in hex. Boxes with no listed flags stay unchecked (§8.2.10 step 4; a "flags must be 0" list would be a registry-input change with its own review, #1470). Decoders read **only** the flag bits they define and emit nothing.
4. Boxes that look like FullBoxes but are not in some dialects: QuickTime `meta` (no version/flags). Detection rule for `meta`: read the 4 bytes at `payload_begin + 4`; if they spell a registered child fourcc (`hdlr`, `keys`, `ilst`, `pitm`, `iinf`, `iloc`, `ipco`, `iprp`, `iref`, `idat`, `dinf`) and the u32 at `payload_begin` is **not** `0` → QuickTime style, `version = flags = -1`, children begin at `payload_begin`; else ISO style. (ISO `meta` always has `version == 0`, so the u32 is `0x000000XX` with flags normally 0, and the next 4 bytes at `payload_begin+4` are a child's **size**, not its type.) Emit `CNT-1006` (Info, "QuickTime-style meta without version/flags").
5. `version`/`flags` are **not** read for sample entries (they are Boxes, not FullBoxes) even though several vendor files put garbage there.

### 8.2.7 Container-context-sensitive boxes

The same fourcc has different syntax depending on where it sits. `BoxContext` records the ancestor chain; the registry key is `(fourcc, context_pattern)`.

```cpp
namespace ovt::container::isobmff {
struct BoxContext {
  std::vector<std::array<char,4>> ancestors;   // ["moov","trak","mdia","minf","stbl","stsd","hev1"] innermost last
  std::array<char,4> handler_type{};           // from hdlr of the enclosing trak ("vide","soun",...), or "" 
  std::array<char,4> sample_entry{};           // innermost sample entry fourcc, or ""
  uint32_t movie_timescale = 0, track_timescale = 0;   // for derived durations
  uint32_t track_id = 0;
  bool quicktime = false;                      // no ftyp or major_brand 'qt  '
  bool fragment_only = false, saw_moov = false, mdat_before_moov = false;
  uint8_t  stsd_version = 0;                   // for AudioSampleEntry V1 selection
  uint8_t  per_sample_iv_size = 0xFF;          // 0xFF = unknown; from tenc / seig, used by senc
  uint64_t moof_offset = 0;                    // enclosing moof start (trun data_offset base)
  std::shared_ptr<std::map<uint32_t, TrackFragmentInfo>> trex_for_track;   // per walk, shared by every context copy (lazily expanded moofs included), keyed by track_ID: the four trex defaults + the mdhd timescale; trex/mdhd write, tfhd/tfdt read (#670)
  std::shared_ptr<std::map<uint32_t, TrackEncryption>> enc_for_track;      // per walk, shared like trex_for_track, keyed by track_ID: per_sample_iv_size and is_protected of the track's first tenc (several sample entries: the first wins); tenc writes under ctx.track_id (tkhd), senc reads under ctx.track_id (tfhd/tkhd) (#794)
  const BoxNode* parent = nullptr;
  bool in(std::string_view fourcc) const;      // any ancestor equals fourcc
  bool parent_is(std::string_view fourcc) const;
};
}
```

Context-sensitive cases the implementer MUST handle (registry `context_pattern` is a glob over the ancestor chain, innermost last; `*` = any sequence):

| fourcc | Context | Syntax |
|---|---|---|
| `colr` | `*/stsd/<visual sample entry>` | 14496-12 §12.1.5 ColourInformationBox (nclx / rICC / prof; QuickTime also `nclc`) |
| `colr` | `*/ipco` (HEIF item property) | Same syntax, spec_ref `23008-12 §6.5.5`; `nclx` only meaningful |
| `hdlr` | `*/mdia` | handler for a track |
| `hdlr` | `*/meta` | handler for metadata (`mdta`, `mdir`, `pict`) |
| `meta` | `moov`, `trak`, `udta`, root | ISO FullBox vs QuickTime Box (§8.2.6 rule 4) |
| `data` | `*/ilst/*` | iTunes data atom (type indicator + locale + payload) |
| `name` | `*/ilst/----` | freeform key name (iTunes) |
| `name` | `*/tmcd` (QuickTime) | timecode source name |
| `mean` | `*/ilst/----` | freeform namespace |
| `text` | `*/gmhd` | QuickTime text media info (matrix) |
| `text` | `*/stsd` | QuickTime text sample entry |
| `frma` | `*/sinf` | original format of encrypted/restricted sample entry |
| `frma` | `*/wave` (QuickTime audio) | original audio format fourcc (same syntax, different meaning) |
| `mp4a` | `*/stsd` | AudioSampleEntry (ISO or QuickTime v0/v1/v2 layout) |
| `mp4a` | `*/wave` | QuickTime placeholder (4 zero bytes payload) |
| `esds` | `*/mp4a`, `*/mp4v`, `*/mp4s`, `*/wave` | same syntax everywhere |
| `sgpd`/`sbgp` | `*/stbl` vs `*/traf` | same syntax; in `traf`, `group_description_index ≥ 0x10001` refers to a `sgpd` **in the same traf** (14496-12 §8.9.4) |
| `saiz`/`saio` | `*/stbl` vs `*/traf` | same syntax; `saio` offsets in `traf` are relative per `tfhd` base rules (§8.4.4) |
| `senc` | `*/traf` | needs `per_sample_iv_size` from `tenc` (via `trak`→`stsd`→`sinf`) or `seig` |
| `uuid` | any | dispatch on the 16-byte usertype (§8.3 group K) |
| `hvcC`/`avcC`/`av1C` | `*/stsd/<entry>` and `*/ipco` | same syntax; in `ipco` they describe an image item |
| `url `/`urn ` | `*/dref` | data reference; `url ` with flags&1 means self-contained (no string) |
| `btrt` | any sample entry | same syntax |
| `tref` children (`cdsc`, `hint`, …) | `*/tref` | all = `track_IDs[]` |
| `iref` children (`dimg`, `thmb`, `cdsc`, `auxl`, `prem`) | `*/iref` | `SingleItemTypeReferenceBox` (u16 or u32 ids by `iref.version`) |
| `cdsc` | `tref` vs `iref` | different syntax (above) |
| `stsd` child with unknown fourcc | `*/stsd` | decoded as the generic sample entry for the track's `handler_type` (visual/audio/plain), then child boxes walked |

### 8.2.8 `FieldBuilder`

```cpp
namespace ovt::container::isobmff {
class FieldBuilder {
public:
  FieldBuilder(BoxNode& node, uint64_t box_file_offset, BitReader& br);
  // Each reader records span = bits consumed by this call, relative to the box start.
  uint64_t u(std::string_view name, unsigned nbits, std::string_view descriptor = "");   // descriptor default "u(n)"
  int64_t  s(std::string_view name, unsigned nbits);
  uint8_t  u8(std::string_view name);  uint16_t u16(std::string_view name); uint32_t u24(std::string_view);
  uint32_t u32(std::string_view name); uint64_t u64(std::string_view name);
  int16_t  i16(std::string_view name); int32_t i32(std::string_view name); int64_t i64(std::string_view name);
  uint64_t u32or64(std::string_view name, bool wide);     // version-dependent widths
  int64_t  i32or64(std::string_view name, bool wide);
  double   fixed16_16(std::string_view name); double fixed8_8(std::string_view name); double fixed2_30(std::string_view name);
  std::array<char,4> fourcc(std::string_view name);
  std::string str_nul(std::string_view name, uint64_t max_bytes);
  std::string str_fixed(std::string_view name, uint32_t nbytes);          // e.g. compressorname[32]
  std::span<const uint8_t> bytes(std::string_view name, uint64_t n);      // kind Bytes; n ≤ 1 MiB else summarised (first 4096 bytes kept)
  std::string lang_packed(std::string_view name);                         // 1 pad bit + 3x5 bits → "eng"
  void reserved(unsigned nbits, uint64_t expected = 0);                   // records "reserved" field; CNT-1007 Info if != expected
  std::string datetime1904(std::string_view name, bool wide);             // u32/u64 seconds since 1904 → sets derived ISO 8601
  uint64_t duration(std::string_view name, bool wide, uint32_t timescale);// sets derived "x.xxx s"
  void matrix(std::string_view name = "matrix");                          // 9 x i32 (16.16, 2.30 for u,v,w) → derived "identity"/rotation
  // Grouping
  FieldBuilder& group(std::string_view name);                             // push a parent field (struct)
  FieldBuilder& array_element(std::string_view name, uint32_t index);     // push element with array_index
  void end();                                                             // pop
  void derived(std::string_view text);                                    // attach to the most recent field: stored in svalue for non-String kinds (replaces an earlier enum_name text, #415); for String kinds emits the sibling `<field>.derived` (#567)
  void enum_name(std::string_view text);                                  // kind = Enum, svalue = text (#415)
  void spec_ref(std::string_view text);
  void diag(Severity, std::string_view code, std::string_view msg);       // span = last field's span
  BitReader& reader();
  uint64_t bytes_consumed() const;                                        // from payload begin
  // Large-array policy (§8.2.5): returns true when index should be materialised as a Field
  bool materialise(uint32_t index, uint32_t count) const { return count <= 1024 || index < 64 || index + 16 >= count; }
};
}
```

### 8.2.9 Decoder registry interface

```cpp
namespace ovt::container::isobmff {

enum class BoxKind : uint8_t { Container, ContainerWithPrefix, Leaf, Opaque };

struct BoxDecoder {
  const char* fourcc;                    // "tkhd"; "uuid:8974dbce-7be7-4c51-84f9-7148f9882554" for uuid boxes; "ilst/*" for all ilst children
  const char* context_pattern;           // glob over ancestor chain, e.g. "*/stsd/*" , "*/ipco", "*" (any). Innermost-last.
  // Decodes payload fields. For ContainerWithPrefix the decoder returns the byte offset (from payload begin) where children start; else 0.
  uint64_t (*decode)(BoxContext& ctx, BitReader& br, FieldBuilder& fb);
};

struct RegistryEntry {                   // generated (§8.2.10) + hand-decoder pointer resolved at static init
  const char* fourcc;
  const char* context_pattern;           // "*" when the registry has no container info
  BoxKind kind;
  bool is_fullbox;
  uint8_t known_versions_mask;           // bit v set = version v known (bits 0..7)
  uint32_t known_flag_mask;
  bool has_trailing_data_ok;
  const char* spec_ref;                  // "ISO/IEC 14496-12:2022 §8.3.2"
  const char* description;               // empty: MP4RA descriptions are not copied (owner decision 2026-12-03, #574); the UI links to the MP4RA entry instead
  const char* allowed_parents;           // comma list from conformance JSON, e.g. "trak" ; "" = unknown
  const BoxDecoder* decoder;             // nullptr = generic shell only
};

// Lookup: exact (fourcc, most specific matching context_pattern) wins; then (fourcc, "*"); then nullptr.
const RegistryEntry* lookup(std::string_view fourcc, const BoxContext& ctx);
const RegistryEntry* lookup_uuid(const std::array<uint8_t,16>& usertype);

// Hand decoders register themselves with this macro (one per translation unit, static init order independent):
#define OVT_BOX_DECODER(FOURCC, PATTERN, FN) \
  static const ::ovt::container::isobmff::BoxDecoder OVT_CONCAT(k_dec_, __LINE__){FOURCC, PATTERN, FN}; \
  static const bool OVT_CONCAT(k_reg_, __LINE__) = ::ovt::container::isobmff::register_decoder(&OVT_CONCAT(k_dec_, __LINE__));
bool register_decoder(const BoxDecoder*);        // appends to a static vector; lookup() resolves lazily on first call
}
```

Decoder contract: a decoder reads **only** through `fb`/`br`; it MUST NOT touch `ctx.parent->children`; it MAY read `ctx` and MAY set `ctx` fields for descendants (`stsd` sets `stsd_version`; `tenc` sets `per_sample_iv_size` for its later siblings and records the track in `enc_for_track` (#794); `mdhd` sets `track_timescale`; `mvhd` sets `movie_timescale`). A `ParseError` thrown inside a decoder is caught by the walker, converted to `Diagnostic{Error, "CNT-1002", "truncated <box>: <message>"}` on the node, and the walk continues with the next sibling.

### 8.2.10 Generated registry: `tools/gen_box_registry.py`

**Inputs** (the upstream snapshots are **not committed**: `INPUTS.sha256` under `tools/registry_inputs/` pins one upstream commit per repository and the SHA-256 of every input file, and the generator clones the pinned commits into the git-ignored `tools/registry_inputs/upstream/` (a new, empty directory per fetch) and verifies each file's SHA-256 before reading it, in `--check` as in a normal run; the file list is `tools/mp4ra_sources.json`. Committed are only `ovt_extra_boxes.json`, `REGISTRY_DIFF.md`, `INPUTS.sha256` and the generated code. Licences: the FileFormatConformance data is BSD-3-Clause-Clear (row in `tools/license_policy.toml`, test-input use only, never linked; owner's acceptance of 2026-11-16, #574 point 1); the MP4RA CSVs state no licence, so until the owner rules on them the generator takes no MP4RA descriptions (`USE_MP4RA_DESCRIPTIONS = False`; MP4RA-only fourccs are shells without description; `REGISTRY_DIFF.md` lists them) and uses the CSVs for fourcc sets and specification names only):

| Input | Source URL | What is taken |
|---|---|---|
| `mp4ra_boxes.csv` | https://github.com/mp4ra/mp4ra.github.io → `CSV/boxes.csv` (ISO family), plus `CSV/boxes-udta.csv` and `CSV/boxes-qt.csv` for the `udta` and QuickTime code lists; the repository root also holds `CSV/brands.csv`, `CSV/handlers.csv`, `CSV/sample-entries.csv`, `CSV/sample-groups.csv`, `CSV/schemes.csv`, `CSV/track-references.csv`, `CSV/item-types.csv`. The path list lives in `tools/mp4ra_sources.json` so a rename upstream is a one-line change | `code`, `description`, `specification`, `type`? (container hints when present) for the ISO family |
| `mp4ra_boxes_udta.csv` | same repo, `data/boxes-udta.csv` | user-data box codes |
| `mp4ra_boxes_qt.csv` | same repo, `data/boxes-qt.csv` | QuickTime codes |
| `mp4ra_brands.csv`, `mp4ra_handlers.csv`, `mp4ra_item_types.csv`, `mp4ra_schemes.csv`, `mp4ra_sample_entries.csv` (`codecs.csv`) | same repo | brand table (§8.4.5), handler names, HEIF item types, protection scheme names, sample entry descriptions |
| `ffc/*.json` | https://github.com/MPEGGroup/FileFormatConformance → `data/standard_features/<spec>/*.json` for `14496-12`, `14496-14`, `14496-15`, `14496-30`, `23008-12` | per box: `fourcc`, `type` (`Box`/`FullBox`/`SampleEntry`/…), `containers`, `versions`, `flags`, `syntax` text, `description`, spec section |
| `ovt_extra_boxes.json` | hand-maintained in `tools/registry_inputs/` | boxes absent from both sources: CENC `23001-7` (`pssh`, `tenc`, `senc`, `schm`, `schi`, `sinf`, `frma`), CMAF `23000-19`, AV1 (`av1C`), VP (`vpcC`), Opus (`dOps`), Dolby (`dvcC`, `dvvC`, `dvwC`, `dac3`, `dec3`, `dac4`), QuickTime (`wave`, `enda`, `chan`, `gmhd`, `gmin`, `tapt`, `clef`, `prof`, `enof`, `fiel`, `wide`, `©xyz`, `tmcd`, `tcmi`), PIFF uuids, Nero `chpl`, iTunes `ilst`/`keys`/`data`/`mean`/`name`, `mpvd` (Google motion photo); and **FullBox corrections** for boxes MP4RA registers but the conformance JSON does not describe, which the merge would otherwise emit as plain boxes (`is_fullbox = false`, version mask 0): `sidx` (v0/v1), `ssix` (v0), `emsg` (v0/v1; 23009-1 §5.10.3.3) — the walker then reads `version`/`flags` and `CNT-1003`/`CNT-1004` apply (#869); and **parent corrections**, full copies of a conformance entry that add the sample entries its `containers` omit: `avcC` (+ `dvav`, `dva1`) and `hvcC` (+ `dvh1`, `dvhe`); the `av1C` extra also lists `dav1`, `encv` and `resv`. The Dolby Vision entries carry their base layer's configuration box (DV-ISOBMFF), so `CNT-1013` does not fire on it (#1437) |

**Algorithm:**

1. Load the MP4RA CSVs fetched at the pinned commit (inputs paragraph above) → `names: dict[fourcc → (description, spec)]`, `description` stays empty: the MP4RA box descriptions are not copied into the registry (owner decision 2026-12-03, #574); instead the box tree's spec column links an MP4RA-registered fourcc to its entry on https://mp4ra.org/registered-types/boxes (the `spec_ref` of an MP4RA-only row stays the MP4RA short name, step 5). Normalise fourcc: exactly 4 chars; `$20` → space; `(c)` → `©`.
2. Load the conformance JSON → `syntax: dict[fourcc → list of {type, containers, versions, flags, spec_section, syntax_text}]`. Several entries per fourcc = context-sensitive. Every fourcc gets one `"*"` row from its first definition with `allowed_parents` = the union of all its containers (the `(fourcc, "*")` fallback of the §8.2.9 lookup); a second definition that differs in kind, FullBox-ness, versions, flags or spec gets `*/<container>` rows for the containers only it names (e.g. `colr`, `pasp`, `clli` under `ipco` → 23008-12). Container names that are classes (`VisualSampleEntry`, `file`, `*`) are resolved as `{Class: [fourccs]}` → the fourccs; `file` is the token for the top level in `allowed_parents`; a bare class name or `*` leaves `allowed_parents` empty (unknown, so no `CNT-1013`); `*SampleEntry` classes map to the context `*/stsd/*`. Sample entries, track references, entity/track groups and item properties are boxes too, so the registry has ~600 rows (#574).
3. Merge `ovt_extra_boxes.json` (same shape as the conformance JSON; an entry may carry its own `spec_ref` (with §) and a `kind` override, and a fourcc may have several entries — `tmcd` sample entry / `tref` / `gmhd`, `keys` under `mebx` / QuickTime `meta`, `©nam` `udta` leaf / `ilst` container; an extra replaces all conformance entries of its fourcc, and for an MP4RA-only fourcc it supplies the `is_fullbox`, `versions` and `flags` the CSV cannot, #869). `spec_ref`: the conformance data has no section numbers, so generated rows carry `ISO/IEC <part>:<year>` from `spec_info.json`, MP4RA-only rows the MP4RA short name, extras their own `spec_ref` (#574).
4. For every fourcc in the union: `kind` = `Container` if `syntax_text` contains no fields other than child boxes (heuristic: the JSON `type` is `Box` and `syntax` has no `unsigned int(` tokens) or the box is in the hand-maintained `kContainers` list in the script (`moov trak edts mdia minf dinf stbl mvex moof traf mfra udta meta ipco iprp sinf schi tref iref ilst wave gmhd tapt strk strd`), `Opaque` for `mdat idat free skip wide`, `ContainerWithPrefix` for `stsd dref iinf ipma meta(ISO) ` (list in script) and for every `*SampleEntry` type of the conformance `codecs.json`, else `Leaf`. The child-box heuristic is strict: every member of the class body is a `…Box` type and there is no `int(`, `bit(` or string field (the loose `unsigned int(` test classified `avcC` as a Container). A FullBox with no `versions` gets `known_versions_mask = 0xFF` (not checked), as `known_flag_mask` uses `0xFFFFFF`; `has_trailing_data_ok` comes from a script list (`avcC`) (#574). `is_fullbox` from `type == "FullBox"` or syntax text `extends FullBox`. `known_versions_mask` from `versions`; `known_flag_mask` from `flags` (sum of listed flag values; `0` → `0xFFFFFF` = don't check).
5. Emit `core/src/container/isobmff/box_registry.gen.cpp` containing `static const RegistryEntry kEntries[] = { ... };` sorted by `(fourcc, context_pattern)` plus `kEntryCount`, a `kBrands[]` table (`brand, description, spec`), `kHandlers[]`, `kItemTypes[]`, `kSchemes[]`, and a header comment with input SHA-256s and generation date. The `decoder` member is `nullptr` in the generated file; `lookup()` joins by `(fourcc, context_pattern)` against `register_decoder()` registrations at first use.
6. Emit `tools/registry_inputs/REGISTRY_DIFF.md` (committed; the MP4RA and conformance inputs it is computed from are the fetched snapshots of the inputs paragraph): boxes in MP4RA but not in any JSON (= shell only), boxes in `ovt_extra_boxes.json` that MP4RA now registers (= remove our copy), and hand decoders registered in `decoders/*.cpp` (found by grepping `OVT_BOX_DECODER(`) with no registry entry (= error, CI fails).
7. The generated file is **committed** (so the build needs no Python); the CI step `registry-check` runs `tools/gen_box_registry.py --check`, which fetches the pinned snapshots, verifies their hashes, regenerates, and fails if the committed `box_registry.gen.cpp`, `REGISTRY_DIFF.md` or `INPUTS.sha256` differs.

**Update procedure** (quarterly, or when a new box appears in a corpus file): `python3 -I tools/gen_box_registry.py --fetch` moves the pins in `INPUTS.sha256` to the upstream HEADs, downloads the inputs into `tools/registry_inputs/upstream/` (new, empty dir per fetch), prints the diff of fourcc sets, regenerates, runs `ctest -L registry`. Commit `INPUTS.sha256`, `REGISTRY_DIFF.md` and the generated file together; the snapshots themselves stay uncommitted.

Snippet of the generated output:

```cpp
// GENERATED by tools/gen_box_registry.py on 2026-11-03 from mp4ra@<sha> ffc@<sha> ovt_extra@<sha256>. DO NOT EDIT.
#include "box_registry.h"
namespace ovt::container::isobmff {
const RegistryEntry kEntries[] = {
  {"avcC","*/stsd/*",BoxKind::Leaf,false,0x01,0xFFFFFF,true,"ISO/IEC 14496-15:2022 §5.3.3.1","AVC configuration","avc1,avc2,avc3,avc4,encv,resv",nullptr},
  {"colr","*/ipco",BoxKind::Leaf,false,0x01,0xFFFFFF,false,"ISO/IEC 23008-12:2022 §6.5.5","Colour information (item property)","ipco",nullptr},
  {"colr","*/stsd/*",BoxKind::Leaf,false,0x01,0xFFFFFF,false,"ISO/IEC 14496-12:2022 §12.1.5","Colour information","avc1,hev1,...",nullptr},
  {"mvhd","moov",BoxKind::Leaf,true,0x03,0x000000,false,"ISO/IEC 14496-12:2022 §8.2.2","Movie header, overall declarations","moov",nullptr},
  /* ... ~600 entries ... */
};
const size_t kEntryCount = sizeof(kEntries)/sizeof(kEntries[0]);
}
```

---

## 8.3 Boxes with hand-written field decoders

Notation: `u8/u16/u24/u32/u64` big-endian unsigned; `i16/i32/i64` signed; `u(n)` n bits; `16.16`/`8.8`/`2.30` fixed point; `4cc` four-character code; `str` NUL-terminated UTF-8; `v0:/v1:` version-dependent; `[...]` repeated; `{...}` struct; `?cond` present only if cond. "Phase" is the OVT phase in which the decoder MUST exist (1 or 4). Derived values (seconds from a timescale, dB from a gain, enum names, decoded dates) are carried in the source field's `svalue` for every non-`String` kind (#415); for `String` (fourcc) fields they are an additional sibling `Field` directly after the source field, named `<field>.derived` with `kind = String`, `svalue` holding the derived text and an empty `span` (#567; the schema `Field` of chapter 06 §6.4 has no dedicated derived member). Each row is one `OVT_BOX_DECODER` registration in the file named in the group heading. Every decoder MUST read fields in exactly the listed order so spans are contiguous.

### 8.3.1 Group A — File and movie level (`core/src/container/isobmff/decoders/movie.cpp`)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
|  `ftyp`, `styp` | 14496-12 §4.3 / 14496-12 §8.16.2 | `major_brand 4cc`, `minor_version u32`, `compatible_brands [4cc]` to end | brand descriptions from `kBrands`; profile checks §8.4.5 | 1  |
| `mvhd` | 14496-12 §8.2.2 | FullBox v0/v1; `creation_time u32/u64`, `modification_time u32/u64`, `timescale u32`, `duration u32/u64`, `rate 16.16`, `volume 8.8`, `reserved u16`, `reserved u32[2]`, `matrix i32[9]`, `pre_defined u32[6]`, `next_track_ID u32` | ISO 8601 dates; duration seconds; sets `ctx.movie_timescale` | 1 |
|  `trak` | 14496-12 §8.3.1 | container | — | 1  |
|  `tkhd` | 14496-12 §8.3.2 | FullBox v0/v1; flags `0x1 track_enabled`, `0x2 track_in_movie`, `0x4 track_in_preview`, `0x8 track_size_is_aspect_ratio`; `creation_time`, `modification_time` (u32/u64), `track_ID u32`, `reserved u32`, `duration u32/u64`, `reserved u32[2]`, `layer i16`, `alternate_group i16`, `volume 8.8`, `reserved u16`, `matrix i32[9]`, `width 16.16`, `height 16.16` | flag names; dates; duration in movie timescale → s; matrix → rotation; sets `ctx.track_id` | 1  |
|  `tref` + children | 14496-12 §8.3.3 | container; each child `<reference_type>`: `track_IDs [u32]` to end | reference type description (`cdsc` "content describes", `hint`, `vdep`, `vplx`, `subt`, `tmcd` (QT), `chap` (QT), `auxl`, `sbas`, `scal`, `font`, `hind`) | 1  |
|  `trgr` + children (`msrc`, `ster`) | 14496-12 §8.3.4 | container; child FullBox `track_group_id u32` | — | 4  |
|  `edts` | 14496-12 §8.6.5 | container | — | 1  |
|  `elst` | 14496-12 §8.6.6 | FullBox v0/v1; `entry_count u32`; `[ {segment_duration u32/u64, media_time i32/i64, media_rate_integer i16, media_rate_fraction i16} ]` | `media_time == -1` → "empty edit"; `media_rate 0` → "dwell"; durations → s (movie timescale); media_time → s (track timescale) | 1  |
|  `mdia` | 14496-12 §8.4.1 | container | — | 1  |
|  `mdhd` | 14496-12 §8.4.2 | FullBox v0/v1; `creation_time`, `modification_time`, `timescale u32`, `duration u32/u64`, `pad u(1)`, `language u(5)[3]`, `pre_defined u16` | language "eng"; `0x7FFF`/`und`; duration s; sets `ctx.track_timescale` | 1  |
|  `hdlr` | 14496-12 §8.4.3 | FullBox; `pre_defined u32`, `handler_type 4cc`, `reserved u32[3]`, `name str` (QuickTime quirk: if `ctx.quicktime` and first byte == remaining length − 1, decode as a counted Pascal string emitted as two fields, `name_length u8` then `name str_fixed(name_length)`, so spans stay contiguous and `name` carries no length byte, #567) | handler description (`kHandlers`); sets `ctx.handler_type` | 1  |
|  `elng` | 14496-12 §8.4.6 | FullBox; `extended_language str` (RFC 5646) | — | 4  |
|  `minf` | 14496-12 §8.4.4 | container | — | 1  |
|  `vmhd` | 14496-12 §12.1.2 | FullBox (flags = 1); `graphicsmode u16`, `opcolor u16[3]` | graphicsmode name (0 copy, 0x24 transparent, 0x40 dither copy, 0x100 straight alpha…) | 1  |
|  `smhd` | 14496-12 §12.2.2 | FullBox; `balance 8.8`, `reserved u16` | — | 1  |
|  `hmhd` | 14496-12 §12.4.2 | FullBox; `maxPDUsize u16`, `avgPDUsize u16`, `maxbitrate u32`, `avgbitrate u32`, `reserved u32` | — | 4  |
|  `nmhd`, `sthd` | 14496-12 §8.4.5.2 / 14496-12 §12.6.2 | FullBox, no fields | — | 1  |
|  `dinf` | 14496-12 §8.7.1 | container | — | 1  |
|  `dref` | 14496-12 §8.7.2 | FullBox, ContainerWithPrefix; `entry_count u32`; then child boxes | — | 1  |
|  `url ` | 14496-12 §8.7.2 | FullBox; flags `0x1 self-contained`; `?!(flags&1) location str` | "self-contained" | 1  |
|  `urn ` | 14496-12 §8.7.2 | FullBox; `name str`, `?more location str` | — | 1  |
|  `udta` | 14496-12 §8.10.1 | container (children: group L) | — | 1  |
|  `free`, `skip`, `wide` | 14496-12 §8.1.2 / QTFF | Opaque | size only | 1  |
|  `pdin` | 14496-12 §8.1.3 | FullBox; `[ {rate u32, initial_delay u32} ]` to end | — | 4  |
|  `mdat` | 14496-12 §8.1.1 | Opaque | — | 1  |

### 8.3.2 Group B — Sample description and sample entries (`core/src/container/isobmff/decoders/sample_entries.cpp`)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
|  `stbl` | 14496-12 §8.5.1 | container | — | 1  |
|  `stsd` | 14496-12 §8.5.2 | FullBox v0/v1, ContainerWithPrefix; `entry_count u32`; children = sample entries decoded by `ctx.handler_type` | sets `ctx.stsd_version`; `entry_count != children.size()` → `CNT-1010`, raised not by the decoder (which reads only its prefix, §8.2.9) but by the free function `check_stsd_entry_count(BoxNodeT&)` of `decoders/sample_entries.h`, called by the walker or the §8.5 validation driver once `stsd.children` is filled (#592) | 1  |
| *SampleEntry* (common prefix of every entry) | §8.5.2.2 | `reserved u8[6]`, `data_reference_index u16` | — | 1 |
| *VisualSampleEntry* (`avc1 avc2 avc3 avc4 hev1 hvc1 hvc2 hvc3 hev2 dvh1 dvhe dva1 dvav av01 vp08 vp09 mp4v s263 encv resv apch apcn …` and any entry under `vide`) | §12.1.3 | after prefix: `pre_defined u16`, `reserved u16`, `pre_defined u32[3]`, `width u16`, `height u16`, `horizresolution 16.16`, `vertresolution 16.16`, `reserved u32`, `frame_count u16`, `compressorname` (`u8 length` + 31 bytes, display as string), `depth u16`, `pre_defined i16 (= -1)`; then child boxes (`avcC hvcC av1C vpcC esds btrt pasp clap colr mdcv clli cclv dvcC dvvC dvwC fiel sinf st3d sv3d ccst`) | codec from fourcc; `depth` → "24 colour", "32 colour+alpha", "40 greyscale"; sets `ctx.sample_entry` | 1 |
| *AudioSampleEntry* (`mp4a Opus fLaC ac-3 ec-3 ac-4 dtsc samr sawb alac twos sowt lpcm in24 in32 fl32 fl64 ulaw alaw enca …` under `soun`) | §12.2.3; QTFF "Sound Sample Description" | after prefix, **layout selected by rule R-AUDIO**: ISO v0: `reserved u32[2]`, `channelcount u16`, `samplesize u16`, `pre_defined u16`, `reserved u16`, `samplerate 16.16`. ISO V1 (`ctx.stsd_version == 1`): `entry_version u16 (=1)`, `reserved u16[3]`, `channelcount`, `samplesize`, `pre_defined`, `reserved`, `samplerate 16.16`, then `srat` child allowed. QT v1 (`version u16 == 1` and `ctx.quicktime`): `version u16`, `revision_level u16`, `vendor 4cc`, `channels u16`, `sample_size u16`, `compression_id i16`, `packet_size u16`, `sample_rate 16.16`, `samples_per_packet u32`, `bytes_per_packet u32`, `bytes_per_frame u32`, `bytes_per_sample u32`. QT v2 (`version == 2`): `version u16`, `revision_level u16`, `vendor 4cc`, `always3 u16`, `always16 u16`, `alwaysMinus2 i16`, `always0 u16`, `always65536 u32`, `sizeOfStructOnly u32`, `audioSampleRate f64`, `numAudioChannels u32`, `always7F000000 u32`, `constBitsPerChannel u32`, `formatSpecificFlags u32`, `constBytesPerAudioPacket u32`, `constLPCMFramesPerAudioPacket u32`. Then child boxes (`esds dOps dfLa dac3 dec3 dac4 btrt chan wave sinf srat`) | **R-AUDIO:** peek `u16` at prefix+8: if `ctx.stsd_version == 1` → ISO V1; else if value ∈ {1,2} and (`ctx.quicktime` or a `wave` child follows) → QT v1/v2; else ISO v0. Derived: sample rate Hz, channel layout | 1 |
|  `tx3g` (3GPP timed text sample entry) | 3GPP TS 26.245 §5.16 | after prefix: `displayFlags u32`, `horizontal_justification i8`, `vertical_justification i8`, `background_color_rgba u8[4]`, `BoxRecord {top i16, left i16, bottom i16, right i16}`, `StyleRecord {startChar u16, endChar u16, font_ID u16, face_style_flags u8, font_size u8, text_color_rgba u8[4]}`; children `ftab` (`entry_count u16`, `[ {font_ID u16, font_name_length u8, font str[len]} ]`) | `displayFlags` names: `scroll_in` 0x20, `scroll_out` 0x40, scroll direction (mask 0x180, reported as 0–3), `continuous_karaoke` 0x800, `write_text_vertically` 0x20000, `fill_text_region` 0x40000 (TS 26.245 §5.16; the WI-1.206 manual record cites the TS text as the check, #592) | 1  |
| `wvtt` (WVTTSampleEntry) | 14496-30 §7.5 | after prefix: children `vttC` (`config str` to end), `vlab` (`source_label str`), `btrt` | — | 1 |
| `stpp` (XMLSubtitleSampleEntry) | 14496-30 §6.3 | after prefix: `namespace str`, `schema_location str`, `auxiliary_mime_types str`; children `btrt`, `mime` | — | 1 |
| `mett` | 14496-12 §12.3.3 | after prefix: `content_encoding str`, `mime_format str`; children `btrt`, `txtC` | — | 1 |
|  `metx` | 14496-12 §12.3.3 | after prefix: `content_encoding str`, `namespace str`, `schema_location str` | — | 1  |
|  `urim` | 14496-12 §12.3.3 | after prefix: child `uri ` (FullBox, `theURI str`), child `uriI` (FullBox, `uri_initialization_data` bytes to end) | — | 1  |
| `tmcd` (QuickTime timecode) | QTFF "Timecode Sample Description" | after prefix: `reserved u32`, `flags u32` (bit0 drop frame, bit1 24 hour max, bit2 negative ok, bit3 counter), `time_scale u32`, `frame_duration u32`, `number_of_frames u8`, `reserved u8`; child `name` (`text_size u16`, `language u16`, `text str[text_size]`) | frame rate = time_scale / frame_duration; flag names | 1 |
| `text` (QuickTime text sample entry; FFmpeg writes the 3GPP `tx3g` layout under this fourcc for chapter tracks, so its reserved bytes read non-zero and `CNT-1007` Info is expected for that producer, #966) | QTFF "Text Sample Description" | after prefix: `display_flags u32`, `text_justification i32`, `background_color u16[3]`, `default_text_box i16[4]`, `reserved u64`, `font_number u16`, `font_face u16`, `reserved u8`, `reserved u16`, `foreground_color u16[3]`, `text_name` Pascal string to end | — | 4 |
|  `mp4s`, `rtp `, `enc*` generic | 14496-12 §12.x | prefix only, then children | `enc*`: derived "encrypted, original = frma" | 1  |

### 8.3.3 Group C — Codec configuration records and sample-entry children (`core/src/container/isobmff/decoders/codec_config.cpp`)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
| `avcC` | 14496-15 §5.3.3.1.2 (AVCDecoderConfigurationRecord) | `configurationVersion u8 (=1)`, `AVCProfileIndication u8`, `profile_compatibility u8`, `AVCLevelIndication u8`, `reserved u(6) (=0b111111)`, `lengthSizeMinusOne u(2)`, `reserved u(3) (=0b111)`, `numOfSequenceParameterSets u(5)`, `[ {sequenceParameterSetLength u16, sequenceParameterSetNALUnit bytes} ]`, `numOfPictureParameterSets u8`, `[ {pictureParameterSetLength u16, pictureParameterSetNALUnit bytes} ]`; `?profile_idc ∈ {100,110,122,144}` (and bytes remain): `reserved u(6)`, `chroma_format u(2)`, `reserved u(5)`, `bit_depth_luma_minus8 u(3)`, `reserved u(5)`, `bit_depth_chroma_minus8 u(3)`, `numOfSequenceParameterSetExt u8`, `[ {sequenceParameterSetExtLength u16, sequenceParameterSetExtNALUnit bytes} ]` | profile name (66 Baseline, 77 Main, 88 Extended, 100 High, 110 High 10, 122 High 4:2:2, 244 High 4:4:4 Predictive); level "4.1"; `NAL length size = lengthSizeMinusOne+1`; each SPS/PPS child gets `derived = "→ syntax tree"` and is handed to `ovt::syntax` (chapter 7) which attaches its parsed `SyntaxNode` under the field; `avc3`/`avc4` with PS inside → `CNT-1020` Info | 1 |
| `hvcC` | 14496-15 §8.3.3.1.2 (HEVCDecoderConfigurationRecord) | `configurationVersion u8 (=1)`, `general_profile_space u(2)`, `general_tier_flag u(1)`, `general_profile_idc u(5)`, `general_profile_compatibility_flags u32`, `general_constraint_indicator_flags u(48)`, `general_level_idc u8`, `reserved u(4) (=1111)`, `min_spatial_segmentation_idc u(12)`, `reserved u(6)`, `parallelismType u(2)`, `reserved u(6)`, `chromaFormat u(2)`, `reserved u(5)`, `bitDepthLumaMinus8 u(3)`, `reserved u(5)`, `bitDepthChromaMinus8 u(3)`, `avgFrameRate u16`, `constantFrameRate u(2)`, `numTemporalLayers u(3)`, `temporalIdNested u(1)`, `lengthSizeMinusOne u(2)`, `numOfArrays u8`, `[ {array_completeness u(1), reserved u(1), NAL_unit_type u(6), numNalus u16, [ {nalUnitLength u16, nalUnit bytes} ]} ]` | profile (1 Main, 2 Main 10, 3 Main Still, 4 RExt, 9 SCC), tier, level `/30`; `avgFrameRate/256 fps`; `chromaFormat` name; `general_constraint_indicator_flags` decoded bit names (progressive, interlaced, non_packed, frame_only, + RExt constraint bits); each VPS/SPS/PPS/SEI NAL → syntax module; `hev1` with no PS arrays → Info "parameter sets in-band" | 1 |
| `av1C` | AV1-ISOBMFF §2.3 (AV1CodecConfigurationRecord) | `marker u(1) (=1)`, `version u(7) (=1)`, `seq_profile u(3)`, `seq_level_idx_0 u(5)`, `seq_tier_0 u(1)`, `high_bitdepth u(1)`, `twelve_bit u(1)`, `monochrome u(1)`, `chroma_subsampling_x u(1)`, `chroma_subsampling_y u(1)`, `chroma_sample_position u(2)`, `reserved u(3)`, `initial_presentation_delay_present u(1)`, `?present initial_presentation_delay_minus_one u(4)` / `?!present reserved u(4)`, `configOBUs bytes` to end | profile name (Main/High/Professional), level "5.1" (`2 + (idx>>2)` `.` `idx&3`), bit depth (8/10/12 from high_bitdepth+twelve_bit), chroma format (mono/420/422/444); `configOBUs` split into OBUs (must be `OBU_SEQUENCE_HEADER` and metadata OBUs only; else `CNT-1021`) → syntax module | 1 |
| `vpcC` | VP-ISOBMFF §2.3 | FullBox (v1); `profile u8`, `level u8`, `bitDepth u(4)`, `chromaSubsampling u(3)`, `videoFullRangeFlag u(1)`, `colourPrimaries u8`, `transferCharacteristics u8`, `matrixCoefficients u8`, `codecIntializationDataSize u16`, `codecIntializationData bytes` | H.273 names; `codecIntializationDataSize != 0` for VP9 → `CNT-1022` | 1 |
| `esds` | 14496-14 §6.7; 14496-1 §7.2.6.5–7.2.6.7 | FullBox; `ES_Descriptor`: `tag u8 (=0x03)`, `size expandable`, `ES_ID u16`, `streamDependenceFlag u(1)`, `URL_Flag u(1)`, `OCRstreamFlag u(1)`, `streamPriority u(5)`, `?dep dependsOn_ES_ID u16`, `?url URLlength u8, URLstring str[len]`, `?ocr OCR_ES_Id u16`; `DecoderConfigDescriptor`: `tag (=0x04)`, `size`, `objectTypeIndication u8`, `streamType u(6)`, `upStream u(1)`, `reserved u(1)`, `bufferSizeDB u24`, `maxBitrate u32`, `avgBitrate u32`; `?` `DecoderSpecificInfo`: `tag (=0x05)`, `size`, `bytes`; `SLConfigDescriptor`: `tag (=0x06)`, `size`, `predefined u8`; unknown tags → `{tag, size, bytes}` | OTI names (0x40 AAC, 0x20 MPEG-4 Visual, 0x6B MP3, 0x69 MP3-13818-3, 0x21 AVC); streamType names; for OTI 0x40 decode `AudioSpecificConfig` (14496-3 §1.6.2.1): `audioObjectType u(5)` (`?==31 → 32 + u(6)`), `samplingFrequencyIndex u(4)` (`?==15 samplingFrequency u24`), `channelConfiguration u(4)`, + GASpecificConfig `frameLengthFlag u(1)`, `dependsOnCoreCoder u(1)`, `extensionFlag u(1)`; SBR/PS explicit signalling (`syncExtensionType 0x2B7`) → "HE-AAC" | 1 |
| `dOps` | Opus-ISOBMFF §4.3.2 | `Version u8 (=0)`, `OutputChannelCount u8`, `PreSkip u16`, `InputSampleRate u32`, `OutputGain i16`, `ChannelMappingFamily u8`, `?family != 0`: `StreamCount u8`, `CoupledCount u8`, `ChannelMapping u8[OutputChannelCount]` | gain dB = `OutputGain/256`; pre-skip ms at 48 kHz | 1 |
| `dfLa` | FLAC-ISOBMFF §3.3.2 | FullBox; `[ METADATA_BLOCK {last u(1), type u(7), length u24, data} ]`; STREAMINFO (type 0) decoded: `min/max_block_size u16`, `min/max_frame_size u24`, `sample_rate u(20)`, `channels_minus1 u(3)`, `bps_minus1 u(5)`, `total_samples u(36)`, `md5 u8[16]` | — | 4 |
| `dac3` / `dec3` | ETSI TS 102 366 Annex F | `dac3`: `fscod u(2)`, `bsid u(5)`, `bsmod u(3)`, `acmod u(3)`, `lfeon u(1)`, `bit_rate_code u(5)`, `reserved u(5)`. `dec3`: `data_rate u(13)`, `num_ind_sub u(3)`, `[ {fscod u(2), bsid u(5), reserved u(1), asvc u(1), bsmod u(3), acmod u(3), lfeon u(1), reserved u(3), num_dep_sub u(4), ?num_dep_sub>0 chan_loc u(9) / else reserved u(1)} ]` | sample rate, channel layout, bitrate | 4 |
| `btrt` | 14496-12 §8.5.2.2 | `bufferSizeDB u32`, `maxBitrate u32`, `avgBitrate u32` | kbit/s | 1 |
|  `pasp` | 14496-12 §12.1.4 | `hSpacing u32`, `vSpacing u32` | PAR "16:11", DAR with width/height | 1  |
|  `clap` | 14496-12 §12.1.4 | `cleanApertureWidthN u32`, `cleanApertureWidthD u32`, `cleanApertureHeightN u32`, `cleanApertureHeightD u32`, `horizOffN u32`, `horizOffD u32`, `vertOffN u32`, `vertOffD u32` | clean aperture rect in pixels (`Rect`), `CNT-1023` if non-integral; the fields stay the raw `u32` of the table, but the derived rectangle and the `CNT-1023` check read `horizOffN` / `vertOffN` as two's-complement `int32`, as HEIF and libheif do, so an aperture offset up or left is negative (#678) | 1  |
|  `colr` | 14496-12 §12.1.5; QTFF "Color Parameter Atoms" | `colour_type 4cc`; `nclx`: `colour_primaries u16`, `transfer_characteristics u16`, `matrix_coefficients u16`, `full_range_flag u(1)`, `reserved u(7)`; `nclc` (QuickTime): three `u16`, no range byte; `rICC`/`prof`: `ICC_profile bytes` to end | H.273 names (1 BT.709, 9 BT.2020, 12 P3-D65; 16 PQ, 18 HLG, 1/6/14/15 SDR; 1 BT.709, 9 BT.2020 NCL, 10 CL, 14 ICtCp); ICC: `profile size u32`, description tag text; `nclc` in non-QT file → `CNT-5002` | 1  |
|  `mdcv` | 14496-12 §12.1.6 (MasteringDisplayColourVolumeBox) / ST 2086 | `display_primaries_x u16, display_primaries_y u16` ×3 (order as written: G, B, R — the HEVC SEI order of H.265 D.2.28, which ISOBMFF `mdcv` and Matroska follow; ST 2086 itself does not fix an order), `white_point_x u16`, `white_point_y u16`, `max_display_mastering_luminance u32`, `min_display_mastering_luminance u32` | chromaticities ×0.00002; luminance ×0.0001 cd/m²; recognise "P3-D65 1000/0.0001", "BT.2020 4000/0.005" | 1  |
|  `clli` | 14496-12 §12.1.6 (ContentLightLevelBox) | `max_content_light_level u16`, `max_pic_average_light_level u16` | cd/m² | 1  |
|  `cclv` | 14496-12 §12.1.6 (ContentColourVolumeBox, 14496-12:2022); the field names and order are those of the H.265 `content_colour_volume` SEI (H.265 D.2.40, semantics D.3.40) with a leading 2-bit reserved field: primaries are `i(32)` in 0.00002 units, luminance values `u(32)` in 0.0000001 (10⁻⁷) cd/m² — not the 0.0001 cd/m² of `mdcv` | `reserved u(2)`, `ccv_cancel_flag u(1)`, `ccv_persistence_flag u(1)`, `ccv_primaries_present_flag u(1)`, `ccv_min_luminance_value_present_flag u(1)`, `ccv_max_luminance_value_present_flag u(1)`, `ccv_avg_luminance_value_present_flag u(1)`; `?primaries [ {ccv_primaries_x i32, ccv_primaries_y i32} ]×3`; `?min ccv_min_luminance_value u32`; `?max ccv_max_luminance_value u32`; `?avg ccv_avg_luminance_value u32` | luminance ×0.0000001 cd/m² | 1  |
| `dvcC`, `dvvC`, `dvwC` | DV-ISOBMFF §2.2 (DOVIDecoderConfigurationRecord) | `dv_version_major u8`, `dv_version_minor u8`, `dv_profile u(7)`, `dv_level u(6)`, `rpu_present_flag u(1)`, `el_present_flag u(1)`, `bl_present_flag u(1)`, `dv_bl_signal_compatibility_id u(4)`, `reserved u(28)`, `reserved u32[4]` | "Profile 8.1 (HDR10 compatible)" from profile + compat id (0 none, 1 HDR10, 2 SDR, 4 HLG, 6 Blu-ray HDR10); `dvcC` MUST be used for profiles ≤ 7 and `dvvC` for ≥ 8 else `CNT-5020` | 1 |
| `fiel` | QTFF "Video Sample Description Extensions" | `fields u8` (1 progressive, 2 interlaced), `detail u8` (0 unknown, 1 top first, 6 bottom first, 9 top first/bottom displayed first, 14 bottom first/top displayed first) | names | 1 |
| `st3d`, `sv3d`/`svhd`/`proj`/`prhd`/`equi`/`cbmp` | Google Spatial Media spec | `st3d`: FullBox, `stereo_mode u8`; `proj` children: `prhd` (yaw/pitch/roll `16.16`), `equi` (`projection_bounds u32[4]`), `cbmp` (`layout u32`, `padding u32`) | names | 4 |
| `ccst` | 23008-12:2022 §7.2.3 (Coding Constraints box; #959) | FullBox; `all_ref_pics_intra u(1)`, `intra_pred_used u(1)`, `max_ref_per_pic u(4)`, `reserved u(26)` | — | 4 |
| `srat` | 14496-12 §12.2.4 | FullBox; `sampling_rate u32` | — | 1 |
|  `chnl` | 14496-12 §12.2.4 | FullBox; `stream_structure u8`, `?&1 definedLayout u8, …`, `?&2 object_count u8` (full syntax per spec) | layout names | 4  |

### 8.3.4 Group D — Sample tables in `stbl` (`core/src/container/isobmff/decoders/sample_tables.cpp`)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
|  `stts` | 14496-12 §8.6.1.2 | FullBox; `entry_count u32`; `[ {sample_count u32, sample_delta u32} ]` | total duration; average frame rate = timescale / mean delta; `sample_delta == 0` → `CNT-2001` | 1  |
|  `ctts` | 14496-12 §8.6.1.3 | FullBox v0/v1; `entry_count u32`; `[ {sample_count u32, sample_offset u32 (v0) / i32 (v1)} ]` | min/max offset; negative offsets in v0 (value ≥ 2^31) → `CNT-2002` | 1  |
|  `cslg` | 14496-12 §8.6.1.4 | FullBox v0/v1; `compositionToDTSShift i32/i64`, `leastDecodeToDisplayDelta i32/i64`, `greatestDecodeToDisplayDelta i32/i64`, `compositionStartTime i32/i64`, `compositionEndTime i32/i64` | seconds | 1  |
|  `stsc` | 14496-12 §8.7.4 | FullBox; `entry_count u32`; `[ {first_chunk u32, samples_per_chunk u32, sample_description_index u32} ]` | `first_chunk` not strictly increasing → `CNT-2003`; `sample_description_index == 0` or `> stsd.entry_count` → `CNT-2004` | 1  |
|  `stsz` | 14496-12 §8.7.3.2 | FullBox; `sample_size u32`, `sample_count u32`, `?sample_size==0 [entry_size u32]` | total bytes; max/min/mean size; `sample_count` vs `stts` total → `CNT-2005` | 1  |
|  `stz2` | 14496-12 §8.7.3.3 | FullBox; `reserved u24`, `field_size u8 (4,8,16)`, `sample_count u32`, `[entry_size u(field_size)]` (4-bit entries packed two per byte, high nibble first) | as `stsz`; bad `field_size` → `CNT-2006` | 1  |
|  `stco` | 14496-12 §8.7.5 | FullBox; `entry_count u32`; `[chunk_offset u32]` | chunk count; offset beyond EOF → `CNT-2007` | 1  |
|  `co64` | 14496-12 §8.7.5 | FullBox; `entry_count u32`; `[chunk_offset u64]` | as `stco`; both `stco` and `co64` present → `CNT-2008` | 1  |
|  `stss` | 14496-12 §8.6.2 | FullBox; `entry_count u32`; `[sample_number u32]` (1-based) | sync count, mean GOP length; `sample_number` 0 or > count → `CNT-2009`; absent box → derived "all samples sync" on `stbl` | 1  |
| `stps` | QTFF "Partial Sync Sample Atom" | FullBox; `entry_count u32`; `[sample_number u32]` | partial-sync (open GOP) count | 1 |
|  `sdtp` | 14496-12 §8.6.4 | FullBox; `[ {is_leading u(2), sample_depends_on u(2), sample_is_depended_on u(2), sample_has_redundancy u(2)} ]` × `sample_count` from `stsz`/`stz2` (payload length must equal `sample_count`, else `CNT-2010`) | enum names (`sample_depends_on`: 0 unknown, 1 depends (not I), 2 does not depend (I), 3 reserved) | 1  |
|  `padb` | 14496-12 §8.7.6 | FullBox; `sample_count u32`; `[ {reserved u(1), pad1 u(3), reserved u(1), pad2 u(3)} ]` × ceil(count/2) | — | 4  |
|  `stdp` | 14496-12 §8.5.3 (DegradationPriorityBox) | FullBox; `[priority u16]` × sample_count | — | 4  |
|  `stsh` | 14496-12 §8.6.3 | FullBox; `entry_count u32`; `[ {shadowed_sample_number u32, sync_sample_number u32} ]` | `CNT-1030` Info "rarely used shadow sync table" | 4  |
|  `subs` | 14496-12 §8.7.7 | FullBox v0/v1; flags; `entry_count u32`; `[ {sample_delta u32, subsample_count u16, [ {subsample_size u16 (v0) / u32 (v1), subsample_priority u8, discardable u8, codec_specific_parameters u32} ]} ]` | `flags.derived`: `flags == 0` subsamples are NAL units for AVC/HEVC/VVC (14496-15 §4.9) and OBUs for AV1 (AV1-ISOBMFF §2.4.5); `codec_specific_parameters` is shown as a raw `u32` with no derived text, because its bit layout is defined only in ISO/IEC 14496-15, which is not public (clean-room rule; a later WI may add the decode once a public source is agreed, #876) | 1  |
|  `saiz` | 14496-12 §8.7.8 | FullBox; `?flags&1 aux_info_type 4cc, aux_info_type_parameter u32`; `default_sample_info_size u8`; `sample_count u32`; `?default==0 [sample_info_size u8]` | `aux_info_type` name (`cenc`, `cbcs`, absent = CENC per 23001-7 §7.1) | 1  |
|  `saio` | 14496-12 §8.7.9 | FullBox v0/v1; `?flags&1 aux_info_type 4cc, aux_info_type_parameter u32`; `entry_count u32`; `[offset u32/u64]` | in `traf`: derived text `absolute <n> (base: moof start)` = `moof_offset + offset`, the default-base-is-moof case CMAF requires — the decoder has no `tfhd` in its context, so for a fragment that sets `base_data_offset` or no base flag this text is approximate; the raw offsets are always shown unchanged and the exact resolution per §8.4.4 is the `FragmentTimeline` builder's `saio_resolved` (§8.4.3 step 7, #877) | 1  |
|  `sgpd` | 14496-12 §8.9.3 | FullBox v0/v1/v2; `grouping_type 4cc`; `?v==1 default_length u32`; `?v≥2 default_sample_description_index u32`; `entry_count u32`; `[ ?(v==1 && default_length==0) description_length u32; SampleGroupDescriptionEntry(grouping_type) ]` with entry syntax: `roll`/`prol`: `roll_distance i16`; `rap `: `num_leading_samples_known u(1)`, `num_leading_samples u(7)`; `tele`: `level_independently_decodable u(1)`, `reserved u(7)`; `sync`: `reserved u(2)`, `NAL_unit_type u(6)`; `seig` (23001-7 §6): `reserved u8`, `crypt_byte_block u(4)`, `skip_byte_block u(4)`, `isProtected u8`, `Per_Sample_IV_Size u8`, `KID u8[16]`, `?isProtected==1 && Per_Sample_IV_Size==0 constant_IV_size u8, constant_IV u8[constant_IV_size]`; `tscl`: `temporalLayerId u8`, `tlprofile_space u(2)`, `tltier_flag u(1)`, `tlprofile_idc u(5)`, `tlprofile_compatibility_flags u32`, `tlconstraint_indicator_flags u(48)`, `tllevel_idc u8`, `tlMaxBitRate u16`, `tlAvgBitRate u16`, `tlConstantFrameRate u8`, `tlAvgFrameRate u16`; `tsas`, `stsa`: no fields; `alst`: `roll_count u16`, `first_output_sample u16`, `[sample_offset u32]`, `[ {num_output_samples u16, num_total_samples u16} ]`; `av1M`/`av1s` (AV1 metadata/switch) : per AV1-ISOBMFF; unknown grouping types: `description_length` bytes raw (v1) or `CNT-2020` (v0: length unknown; stop) | KID hex; `roll_distance` → "pre-roll N samples" | 1  |
|  `sbgp` | 14496-12 §8.9.2 | FullBox v0/v1; `grouping_type 4cc`; `?v==1 grouping_type_parameter u32`; `entry_count u32`; `[ {sample_count u32, group_description_index u32} ]` | index 0 = "no group"; index > entries of matching `sgpd` (local 0x10000+ in `traf`) → `CNT-2021`; sum of `sample_count` > track/fragment sample count → `CNT-2022` (14496-12 §8.9.2 lets an `sbgp` cover fewer samples than the table, the rest are in no group; only an excess is an error, #878) | 1  |

### 8.3.5 Group E — Fragmentation (`core/src/container/isobmff/decoders/fragment_boxes.cpp`; the derived `FragmentTimeline` view lives in `core/src/container/isobmff/fragments.cpp`, §8.4.3)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
|  `mvex` | 14496-12 §8.8.1 | container | sets `TrackInfo.is_fragmented` for every `trex` | 1  |
|  `mehd` | 14496-12 §8.8.2 | FullBox v0/v1; `fragment_duration u32/u64` | seconds (movie timescale) | 1  |
|  `trex` | 14496-12 §8.8.3 | FullBox; `track_ID u32`, `default_sample_description_index u32`, `default_sample_duration u32`, `default_sample_size u32`, `default_sample_flags u32` | sample_flags bitfield (see `trun`); stored in `(*ctx.trex_for_track)[track_ID]` (#670; the name is kept from the original struct line, PR #692) | 1  |
|  `leva` | 14496-12 §8.8.13 | FullBox; `level_count u8`; `[ {track_id u32, padding_flag u(1), assignment_type u(7), ?type∈{0,1} grouping_type 4cc, ?type==1 grouping_type_parameter u32, ?type==4 sub_track_id u32} ]` | assignment_type names | 4  |
|  `moof` | 14496-12 §8.8.4 | container (lazy, §8.2.4); sets `ctx.moof_offset` | sequence number from `mfhd` shown in node description | 1  |
|  `mfhd` | 14496-12 §8.8.5 | FullBox; `sequence_number u32` | non-monotonic → `CNT-4001`, raised by the §8.4.3 `FragmentTimeline` builder, not by this decoder; the `moof` description gets `sequence_number` from `check_fragment_children` (#671) | 1  |
|  `traf` | 14496-12 §8.8.6 | container | — | 1  |
|  `tfhd` | 14496-12 §8.8.7 | FullBox; flags: `0x000001 base-data-offset-present`, `0x000002 sample-description-index-present`, `0x000008 default-sample-duration-present`, `0x000010 default-sample-size-present`, `0x000020 default-sample-flags-present`, `0x010000 duration-is-empty`, `0x020000 default-base-is-moof`; `track_ID u32`, `?0x1 base_data_offset u64`, `?0x2 sample_description_index u32`, `?0x8 default_sample_duration u32`, `?0x10 default_sample_size u32`, `?0x20 default_sample_flags u32` | flag names; effective defaults after `trex` fallback shown as derived on the box; both `0x1` and `0x020000` set → `CNT-4002` | 1  |
|  `tfdt` | 14496-12 §8.8.12 | FullBox v0/v1; `baseMediaDecodeTime u32/u64` | seconds (track timescale); continuity check §8.4.3 | 1  |
|  `trun` | 14496-12 §8.8.8 | FullBox v0/v1; flags: `0x000001 data-offset-present`, `0x000004 first-sample-flags-present`, `0x000100 sample-duration-present`, `0x000200 sample-size-present`, `0x000400 sample-flags-present`, `0x000800 sample-composition-time-offsets-present`; `sample_count u32`, `?0x1 data_offset i32`, `?0x4 first_sample_flags u32`, `[ {?0x100 sample_duration u32, ?0x200 sample_size u32, ?0x400 sample_flags u32, ?0x800 sample_composition_time_offset u32 (v0) / i32 (v1)} ]`. **sample_flags bitfield** (§8.8.3.1): `reserved u(4)`, `is_leading u(2)`, `sample_depends_on u(2)`, `sample_is_depended_on u(2)`, `sample_has_redundancy u(2)`, `sample_padding_value u(3)`, `sample_is_non_sync_sample u(1)`, `sample_degradation_priority u16` | sum of durations, sum of sizes, first sample absolute offset (§8.4.3), count of sync samples; `0x4` and `0x400` both set → `CNT-4003`; large arrays summarised (§8.2.5) | 1  |
| `senc` | 23001-7 §7.2 | FullBox; flags `0x2 UseSubSampleEncryption`; `sample_count u32`; `[ {InitializationVector u8[Per_Sample_IV_Size], ?flags&2 subsample_count u16, [ {BytesOfClearData u16, BytesOfProtectedData u32} ]} ]` where `Per_Sample_IV_Size` = `(*ctx.enc_for_track)[ctx.track_id].per_sample_iv_size` (recorded per track by `tenc`, which `senc` in a `traf` or `trak` never sees as a sibling, #794; overridden per sample by `seig`); a `senc` with flag `0x1` carries its own `AlgorithmID`/`IV_size`/`KID`, which win over `tenc`. **If unknown** (`0xFF`, fragment-only file): try IV size 8, 16, then 0 (the last only when the box has subsamples: constant-IV `cbcs`) and accept the one for which the parse ends exactly at the box end, noting `CNT-6014` (Info, "senc IV size inferred"); if none fits → `CNT-6001` and leave payload undecoded | IV hex; clear/protected totals; sum per sample vs sample size → `CNT-6002` | 1 |
|  `mfra` | 14496-12 §8.8.9 | container; located via `mfro` (§8.2.4 rule 4) | — | 1  |
|  `tfra` | 14496-12 §8.8.10 | FullBox v0/v1; `track_ID u32`, `reserved u(26)`, `length_size_of_traf_num u(2)`, `length_size_of_trun_num u(2)`, `length_size_of_sample_num u(2)`, `number_of_entry u32`; `[ {time u32/u64, moof_offset u32/u64, traf_number u((len+1)*8), trun_number u((len+1)*8), sample_number u((len+1)*8)} ]` | time → s; `moof_offset` not pointing at a `moof` header → `CNT-4010` | 1  |
|  `mfro` | 14496-12 §8.8.11 | FullBox; `size u32` | equals `mfra.size` else `CNT-4011` | 1  |
|  `sidx` | 14496-12 §8.16.3 | FullBox v0/v1; `reference_ID u32`, `timescale u32`, `earliest_presentation_time u32/u64`, `first_offset u32/u64`, `reserved u16`, `reference_count u16`; `[ {reference_type u(1), referenced_size u(31), subsegment_duration u32, starts_with_SAP u(1), SAP_type u(3), SAP_delta_time u(28)} ]` | each reference's absolute byte range (`sidx end + first_offset + Σ previous sizes`) and time range; `reference_type 1` = points to another `sidx` (hierarchical); SAP type names (14496-12 Annex I) | 1  |
|  `ssix` | 14496-12 §8.16.4 | FullBox; `subsegment_count u32`; `[ {range_count u32, [ {level u8, range_size u24} ]} ]` | per-level byte ranges | 1  |
|  `prft` | 14496-12 §8.16.5 | FullBox v0/v1; `reference_track_ID u32`, `ntp_timestamp u64`, `media_time u32/u64`; flags (14496-12:2022 §8.16.5): `0x1` = media_time refers to the first sample of the following `moof`, `0x2` = media_time is an arbitrary time inside the following segment, `0x4` = `ntp_timestamp` is the production time; `0x8`, `0x10` = encoder/producer reference positions (decode flag names from the 2022 text and keep unknown bits as `CNT-1004`) | NTP → ISO 8601 UTC (seconds since 1900 + 32-bit fraction); media_time → s | 1  |
| `emsg` | 23009-1 §5.10.3.3 (EventMessageBox, v0 and v1; 14496-12 only references it) | v0: `scheme_id_uri str`, `value str`, `timescale u32`, `presentation_time_delta u32`, `event_duration u32`, `id u32`, `message_data bytes` to end. v1: `timescale u32`, `presentation_time u64`, `event_duration u32`, `id u32`, `scheme_id_uri str`, `value str`, `message_data bytes` | known schemes: `urn:mpeg:dash:event:2012` (MPD validity), `urn:scte:scte35:2013:bin` (SCTE-35 → show `splice_command_type`), `https://aomedia.org/emsg/ID3` (ID3v2 tag → frames); `0xFFFFFFFF` duration = unknown | 1 |
|  `styp` | 14496-12 §8.16.2 | as `ftyp` | — | 1  |

### 8.3.6 Group F — Metadata / HEIF item structures (`core/src/container/isobmff/decoders/meta_items.cpp`)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
| `meta` | 14496-12 §8.11.1 / QTFF | FullBox (ISO) or Box (QuickTime, §8.2.6 rule 4); container | — | 1 |
|  `hdlr` (in `meta`) | 14496-12 §8.11.1 | as group A; `handler_type` ∈ `mdta` (QuickTime keys), `mdir` (iTunes), `pict` (HEIF), `null` | — | 1  |
|  `pitm` | 14496-12 §8.11.4 | FullBox v0/v1; `item_ID u16 (v0) / u32 (v1)` | — | 1  |
|  `iinf` | 14496-12 §8.11.6 | FullBox v0/v1, ContainerWithPrefix; `entry_count u16 (v0) / u32 (v1)`; children `infe` | count check `CNT-8001` | 1  |
|  `infe` | 14496-12 §8.11.6 | FullBox v0–v3; flags `0x1 hidden`; v0/v1: `item_ID u16`, `item_protection_index u16`, `item_name str`, `content_type str`, `?more content_encoding str`; v1 adds `extension_type 4cc` + `ItemInfoExtension` (`fdel`: `content_location str`, `content_MD5 str`, `content_length u64`, `transfer_length u64`, `entry_count u8`, `[group_id u32]`); v2/v3: `item_ID u16 (v2) / u32 (v3)`, `item_protection_index u16`, `item_type 4cc`, `item_name str`, `?item_type=='mime' content_type str, ?more content_encoding str`, `?item_type=='uri ' item_uri_type str` | item type description (`kItemTypes`: `hvc1`, `av01`, `grid`, `iden`, `iovl`, `Exif`, `mime`, `jpeg`, `tmap`) | 1  |
|  `iloc` | 14496-12 §8.11.3 | FullBox v0/v1/v2; `offset_size u(4)`, `length_size u(4)`, `base_offset_size u(4)`, `index_size u(4) (v1/v2) / reserved u(4) (v0)`, `item_count u16 (v<2) / u32 (v2)`; `[ {item_ID u16/u32, ?v≥1 reserved u(12), construction_method u(4), data_reference_index u16, base_offset u(base_offset_size*8), extent_count u16, [ {?v≥1&&index_size>0 extent_index u(index_size*8), extent_offset u(offset_size*8), extent_length u(length_size*8)} ]} ]` | construction_method names (0 file offset, 1 `idat` offset, 2 item offset); absolute file span per extent; sizes ∉ {0,4,8} → `CNT-8002`; extent beyond EOF/`idat` → `CNT-8003` | 1  |
| `iprp` | 14496-12 §8.11.14.1 (ItemPropertiesBox; HEIF usage 23008-12 §9.3) | container (`ipco`, `ipma`) | — | 1 |
|  `ipco` | 14496-12 §8.11.14.2 (ItemPropertyContainerBox; HEIF usage 23008-12 §9.3) | container of properties: `ispe` (FullBox; `image_width u32`, `image_height u32`), `pixi` (FullBox; `num_channels u8`, `[bits_per_channel u8]`), `irot` (`reserved u(6)`, `angle u(2)` → ×90°), `imir` (`reserved u(7)`, `axis u(1)`), `clap`, `pasp`, `colr`, `hvcC`, `av1C`, `auxC` (FullBox; `aux_type str`, `aux_subtype bytes`), `rloc` (FullBox; `horizontal_offset u32`, `vertical_offset u32`), `lsel` (`layer_id u16`), `a1op` (`op_index u8`), `a1lx` (`reserved u(7)`, `large_size u(1)`, `layer_size u16/u32 ×3`), `altr` (in `grpl`) | property index (1-based) shown in node description for `ipma` linkage | 1  |
|  `ipma` | 14496-12 §8.11.14.3 (ItemPropertyAssociationBox) | FullBox v0/v1; flags `0x1` → 15-bit indices; `entry_count u32`; `[ {item_ID u16 (v0) / u32 (v1), association_count u8, [ {essential u(1), property_index u(7) (flags&1 ? u(15))} ]} ]` | per item: resolved property fourcc list; index 0 = none; index > `ipco` children → `CNT-8004` | 1  |
| `iref` + children | 14496-12 §8.11.12 | FullBox v0/v1; children `SingleItemTypeReferenceBox` (`dimg`, `thmb`, `cdsc`, `auxl`, `prem`, `base`, `iovl`…): `from_item_ID u16 (v0) / u32 (v1)`, `reference_count u16`, `[to_item_ID u16/u32]` | reference type names; dangling ids → `CNT-8005` | 1 |
|  `idat` | 14496-12 §8.11.11 | Opaque (read on demand for `construction_method 1`) | — | 1  |
|  `dinf`/`dref` (in `meta`) | 14496-12 §8.11.1 | as group A | — | 1  |
| `grpl` + `altr`/`ster`/`eqiv` | 14496-12 §8.18.3 (EntityToGroupBox) / 23008-12 | container; child FullBox: `group_id u32`, `num_entities_in_group u32`, `[entity_id u32]` | — | 4 |
|  `xml `, `bxml` | 14496-12 §8.11.2 | FullBox; `xml str` to end / `data bytes` | first 256 chars preview | 4  |
| `ipro` + children `sinf` (item protection; unrelated to `iprp`/`ipco`) | 14496-12 §8.11.5 | FullBox; `protection_count u16`; children `sinf` | — | 4 |

### 8.3.7 Group G — User data, iTunes and QuickTime metadata (`core/src/container/isobmff/decoders/udta.cpp`)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
|  `udta` | 14496-12 §8.10.1 | container (in `moov`, `trak`, `moof`) | — | 1  |
|  `cprt` | 14496-12 §8.10.2 | FullBox; `pad u(1)`, `language u(5)[3]`, `notice str` (UTF-8 or UTF-16 with BOM) | — | 1  |
|  `titl`, `dscp`, `perf`, `auth`, `gnre`, `albm`, `kywd`, `loci`, `rtng`, `clsf`, `yrrc` | 3GPP TS 26.244 §8 | FullBox; `pad u(1)`, `language u(5)[3]`, then string(s); `albm` adds `trackNumber u8`; `yrrc`: `recordingYear u16`; `loci`: `name str`, `role u8`, `longitude 16.16`, `latitude 16.16`, `altitude 16.16`, `astronomical_body str`, `additional_notes str` | — | 4  |
| `©xyz` (QuickTime/3GPP GPS) | QTFF; Apple/Android camera convention | `size u16`, `language u16` (packed), `location str[size]` (ISO 6709, e.g. `+37.3349-122.0090/`) | parsed latitude/longitude/altitude as decimal degrees | 1 |
| `©nam`, `©ART`, `©alb`, `©day`, `©too`, `©cmt`, `©gen`, `©wrt`, `©des`, `©swr`, `©mak`, `©mod` (in `udta`, QuickTime) | QTFF "User Data Atoms" | `[ {size u16, language u16, text str[size]} ]` (international text list) | — | 1 |
| `name` (in `udta`) | QTFF | `text str` to end | — | 1 |
| `kind` | 14496-12 §8.10.4 | FullBox; `schemeURI str`, `value str` | known: `urn:mpeg:dash:role:2011` values | 1 |
| `chpl` (Nero chapters) | Nero Digital (de facto; no public spec — layout from FFmpeg `mov.c` `mov_read_chpl`) | FullBox v0/v1; `?v==1 reserved u32`; `chapter_count u8`; `[ {start_time u64 (100 ns units), title_len u8, title str[title_len]} ]` | start time → s | 1 |
| `meta` (iTunes, `hdlr == 'mdir'`) → `ilst` | QTFF "Metadata" / de facto iTunes | `ilst` container; children `©nam ©ART ©alb ©day ©too ©gen ©cmt ©wrt ©grp ©lyr aART trkn disk tmpo cpil pgap covr desc ldes tvsh tven tvsn tves stik hdvd rtng purd sonm soar soaa ----` each a container of `data` (and for `----`: `mean`, `name`, `data`) | atom name → human label | 1 |
| `data` (in `ilst/*`) | QTFF "Data Atom" | `type_indicator u32` (byte 0 `type_set_identifier`, bytes 1–3 `well_known_type`), `locale_indicator u32` (country u16 + language u16), `value bytes` to end | well-known types: 0 reserved/implicit, 1 UTF-8, 2 UTF-16BE, 3 S/JIS, 13 JPEG, 14 PNG, 21 BE signed int (1/2/3/4/8 bytes), 22 BE unsigned int, 23 BE float32, 24 BE float64, 27 BMP, 28 QuickTime metadata atom, 65 8-bit int, 66 16-bit, 67 32-bit, 74 64-bit, 75 u8, 76 u16, 77 u32, 78 u64; `trkn`/`disk` implicit = `u16 pad, u16 number, u16 total, u16 pad` | 1 |
| `mean`, `name` (in `----`) | iTunes | FullBox (version/flags = 0); `str` to end | — | 1 |
| `meta` (QuickTime `hdlr == 'mdta'`) → `keys` | QTFF "Metadata Item Keys Atom" | FullBox; `entry_count u32`; `[ {key_size u32, key_namespace 4cc (`mdta`/`udta`), key_value str[key_size-8]} ]` | `ilst` children in this `meta` are named by 1-based key index (fourcc = big-endian u32); decoder renames node description to the key string (`com.apple.quicktime.location.ISO6709`, `com.android.version`, `com.android.capture.fps`…) | 1 |
| `uuid` (see group K) | — | — | — | — |

### 8.3.8 Group H — Encryption (`core/src/container/isobmff/decoders/encryption.cpp`)

| fourcc | Spec | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
| `sinf` | 14496-12 §8.12.1 | container (`frma`, `schm`, `schi`); inside `encv`/`enca`/`encs`/`enct`/`resv` | — | 1 |
|  `frma` | 14496-12 §8.12.2 | `data_format 4cc` | sets `TrackInfo.original_format` | 1  |
|  `schm` | 14496-12 §8.12.5 | FullBox; flags `0x1` → `scheme_uri` present; `scheme_type 4cc`, `scheme_version u32`, `?flags&1 scheme_uri str` | scheme names (`cenc` AES-CTR, `cbc1`, `cens` pattern CTR, `cbcs` pattern CBC, `piff`, `odkm` OMA, `iAEC` ISMA) from `kSchemes`; version `0x00010000` = 1.0 | 1  |
|  `schi` | 14496-12 §8.12.6 | container (`tenc`, or `uuid` PIFF tenc, or `odkm`/`iKMS`/`iSFM`) | — | 1  |
| `tenc` | 23001-7 §8.2 | FullBox v0/v1; `reserved u8`; `?v==0 reserved u8` / `?v==1 default_crypt_byte_block u(4), default_skip_byte_block u(4)`; `default_isProtected u8`; `default_Per_Sample_IV_Size u8`; `default_KID u8[16]`; `?default_isProtected==1 && default_Per_Sample_IV_Size==0 default_constant_IV_size u8, default_constant_IV u8[size]` | KID as UUID hex; pattern "1:9"; sets `ctx.per_sample_iv_size` (siblings) and `(*ctx.enc_for_track)[track_ID]` (recorded per track; the first `tenc` of a track with several sample entries wins, #794); IV size ∉ {0,8,16} → `CNT-6003` | 1 |
| `pssh` | 23001-7 §8.1 | FullBox v0/v1; `SystemID u8[16]`; `?v==1 KID_count u32, [KID u8[16]]`; `DataSize u32`; `Data bytes[DataSize]` | SystemID name from table below; expected box size `= 12 (FullBox header) + 16 (SystemID) + (version == 1 ? 4 + 16·KID_count : 0) + 4 + DataSize`; actual size ≠ expected → `CNT-6004`; Widevine `Data` decoded as protobuf (`WidevinePsshData`, the Shaka Packager `widevine_pssh_data.proto` numbering, #795: field 1 `algorithm` varint, 2 `key_id` bytes (repeated), 3 `provider` string, 4 `content_id` bytes, 6 `policy` string, 7 `crypto_period_index` uint32, 8 `grouped_license` bytes, 9 `protection_scheme` uint32 shown as a fourcc; a field whose wire type does not match the expected type is shown as an unknown field, never mis-typed); PlayReady `Data` decoded as PlayReady Object: `length u32le`, `record_count u16le`, `[ {record_type u16le, record_length u16le, record_value}]` with type 1 = UTF-16LE WRMHEADER XML (KID base64 shown decoded) | 1 |
| *pssh system IDs* | DASH-IF content protection registry https://dashif.org/identifiers/content_protection/ | `edef8ba9-79d6-4ace-a3c8-27dcd51d21ed` Widevine · `9a04f079-9840-4286-ab92-e65be0885f95` PlayReady · `94ce86fb-07ff-4f43-adb8-93d2fa968ca2` FairPlay (Apple, rare in pssh) · `1077efec-c0b2-4d02-ace3-3c1e52e2fb4b` W3C Common PSSH / ClearKey · `5e629af5-38da-4063-8977-97ffbd9902d4` Marlin · `adb41c24-2dbf-4a6d-958b-4457c0d27b95` Nagra · `80a6be7e-1448-4c37-9e70-d5aebe04c8d2` Irdeto · `f239e769-efa3-4850-9c16-a903c6932efb` Adobe Primetime · `9a27dd82-fde2-4725-8cbc-4234aa06ec09` Verimatrix · `e2719d58-a985-b3c9-781a-b030af78d30e` ClearKey (DASH-IF) · `3d5e6d35-9b9a-41e8-b843-dd3c6e72c42c` ChinaDRM · `a68129d3-575b-4f1a-9cba-3223846cf7c3` Arris | table in `kPsshSystems[]` | 1 |
| `senc`, `saiz`, `saio`, `sgpd(seig)`, `sbgp(seig)` | see groups D/E | — | — | 1 |

### 8.3.9 Group K — `uuid` boxes with known user types (`core/src/container/isobmff/decoders/uuid_boxes.cpp`)

Dispatch key: 16-byte usertype. Unknown uuids: `description = "unknown uuid"`, payload as hex, plus heuristics: payload beginning with `<?xpacket` or `<x:xmpmeta` → "XMP (non-standard uuid)". An unknown usertype is a described box, so it does not raise `CNT-1001` (unknown box type); the usertype stays in `BoxNode.uuid` (#898).

| usertype (UUID) | Owner / meaning | Fields | Derived | Phase |
|---|---|---|---|---|
| `8974dbce-7be7-4c51-84f9-7148f9882554` | PIFF 1.1 `TrackEncryptionBox` (in `schi`) | FullBox; `default_AlgorithmID u24` (0 none, 1 AES-CTR, 2 AES-CBC), `default_IV_size u8`, `default_KID u8[16]` | as `tenc`; `CNT-6010` Info "PIFF (pre-CENC) encryption boxes" | 1 |
| `a2394f52-5a9b-4f14-a244-6c427c648df4` | PIFF `SampleEncryptionBox` (in `traf`) | FullBox; `?flags&1 AlgorithmID u24, IV_size u8, KID u8[16]`; `sample_count u32`; `[ {InitializationVector u8[IV_size], ?flags&2 NumberOfEntries u16, [ {BytesOfClearData u16, BytesOfEncryptedData u32} ]} ]` | as `senc` | 1 |
| `6d1d9b05-42d5-44e6-80e2-141daff757b2` | PIFF `tfxd` TfxdBox (Smooth Streaming) | FullBox v0/v1; `fragment_absolute_time u32/u64`, `fragment_duration u32/u64` | seconds: `ctx.track_timescale` when the `moov` precedes the fragment, else 10 000 000 (the Smooth Streaming manifest default; a `traf` has no `mdhd` in scope) and the derived text says when the fallback is assumed (#898) | 1 |
| `d4807ef2-ca39-4695-8e54-26cb9e46a79f` | PIFF `tfrf` TfrfBox | FullBox v0/v1; `fragment_count u8`; `[ {fragment_absolute_time u32/u64, fragment_duration u32/u64} ]` | — | 1 |
|  `be7acfcb-97a9-42e8-9c71-999491e3afac` | Adobe XMP packet (XMP Specification Part 3 §1.2.5) | `xmp str` to end (UTF-8 XML) | detects Google Motion Photo (`GCamera:MicroVideoOffset`, `GCamera:MotionPhoto`, `Container:Directory` with `Item:Semantic="MotionPhoto"`) and Samsung Motion Photo (`Camera:MotionPhoto`); derived: `MicroVideoOffset=<n>` (the XMP value verbatim: bytes from the **end of the file** back to the embedded video, per Google's Motion Photo format, not `mdat`-relative) and, when the file size is known, `video starts at file offset <file_size − n>`, as `xmp.derived` String siblings (#567, #898); also detects 360° (`GSpherical`) | 1  |
| `d08a4f18-10f3-4a82-b6c8-32d8aba183d3` | PIFF `ProtectionSystemSpecificHeaderBox` (pre-CENC `pssh`) | as `pssh` v0 | `CNT-6010` | 1 |
| `55534d54-21d2-4fce-bb88-695cfac9c740` | Sony/Canon `USMT` metadata container (contains `MTDT`) | `MTDT`: `entry_count u16`; `[ {size u16, language u16, encoding u16, type u16, value} ]` | — | 4 |
| `50524f46-21d2-4fce-bb88-695cfac9c740` | Sony `PROF` profile | opaque | — | 4 |
|  `ffcc8263-f855-4a93-8814-587a02521fdd` | Samsung `SEFT` trailer pointer (motion photo, found at file end, not in box structure) — detect via trailer scan, see the `mfro`/trailer tail read of §8.2.4 rule 4 | — | — | 4  |
| `mpvd` (regular fourcc, not uuid) | Google Motion Photo "motion photo video data" box in HEIC/JPEG-in-ISOBMFF | Opaque | links to XMP offsets | 1 |

### 8.3.10 Group M — QuickTime-specific track/media boxes (`core/src/container/isobmff/decoders/quicktime.cpp`)

| fourcc | Spec (QTFF section) | Fields in spec order | Derived | Phase |
|---|---|---|---|---|
| `tapt` | "Track Aperture Mode Dimensions" | container (`clef`, `prof`, `enof`) | — | 1 |
| `clef`, `prof`, `enof` | same | FullBox; `width 16.16`, `height 16.16` | clean/production/encoded aperture | 1 |
| `gmhd` | "Base Media Information Header" | container (`gmin`, `text`, `tmcd`, `tcmi`) | — | 1 |
| `gmin` | "Base Media Info Atom" | FullBox; `graphics_mode u16`, `opcolor u16[3]`, `balance i16`, `reserved u16` | — | 1 |
| `text` (in `gmhd`) | "Text Media Information" | `matrix i32[9]` | identity check | 1 |
| `tcmi` (in `gmhd/tmcd`) | "Timecode Media Information" | FullBox; `text_font u16`, `text_face u16`, `text_size u16`, `text_color u16[3]`, `background_color u16[3]`, `font_name` Pascal str | — | 4 |
| `wave` (in audio sample entry) | "siDecompressionParam" | container: `frma` (`data_format 4cc`), `mp4a` placeholder (4 zero bytes), `esds`, `enda` (`littleEndian i16`), terminator (box with `size 8`, `type 0x00000000` — the walker treats a zero type inside `wave` as the terminator, not `CNT-0109`) | — | 1 |
| `chan` | CoreAudio `AudioChannelLayout` | FullBox; `mChannelLayoutTag u32`, `mChannelBitmap u32`, `mNumberChannelDescriptions u32`; `[ {mChannelLabel u32, mChannelFlags u32, mCoordinates f32[3]} ]` | layout tag name (`(100<<16)|1` Mono, `(101<<16)|2` Stereo, `(121<<16)|6` 5.1 MPEG…), label names | 1 |
| `load` | "Track Load Settings" | `preload_start_time i32`, `preload_duration i32`, `preload_flags u32`, `default_hints u32` | — | 4 |
| `clip`/`crgn`, `matt`/`kmat` | "Clipping"/"Matte" | `crgn`: `region_size u16`, `region_boundary_box i16[4]`, `clip_region_data bytes` | — | 4 |
| `glbl` | FFmpeg/QuickTime global codec header (used by some muxers for MPEG-4/VC-1 extradata) | `bytes` to end | — | 4 |
| `©xyz`, `keys`, `mdta` handling | see group G | — | — | 1 |

**Count:** groups A–M register approximately 118 hand decoders in phase 1 and 24 more in phase 4 (the exact number is reported by `tools/gen_box_registry.py --check`); every other registered fourcc (≈ 200) gets the generated shell (type, FullBox header, spec link, hex payload).

---

## 8.4 Derived views

All derived views are FlatBuffers tables in `core/schema/ovt_container.fbs` (schema text: chapter 06 §6.4) and are produced by free functions in `ovt::container::isobmff`. They are computed **once per track** on first request, cached in the `ovt_Container` object, and are deterministic (backbone §0.7.5).

### 8.4.1 Sample table expansion

Schema: `SampleTable`, `GroupMembership` — chapter 06 §6.4 (normative; not repeated here).

C++:

```cpp
namespace ovt::container::isobmff {
// moov part (#784; there is no ParsedMovie — WI-1.217 reads the walked tree the same way): expands the stbl tables of one trak node.
// find_trak(top_level, ordinal) picks the trak by file-order ordinal, the build_tracks() order, so two traks sharing a track_ID stay
// apart. Throws nothing; all problems become diagnostics. IsobmffReader caches the table per trak.
fb::SampleTableT expand_sample_table(const ovt::io::RandomAccessFile&, const fb::BoxNodeT& trak, ovt::jobs::Cancel& /* chapter 07 §7.1.6 */);
const fb::BoxNodeT* find_trak(const std::vector<fb::BoxNodeT>& top_level, uint32_t ordinal);   // nullptr when out of range
// Fragment part: WI-1.219 part c appends the fragment samples of the track in file order over the same SampleTableT (uses
// FragmentTimeline, §8.4.3). slice_sample_table / serialise serve ovt_container_sample_table (chapter 12 §12.3.7).
}
```

**Algorithm (moov part):** all arithmetic in `uint64_t`/`int64_t`; every addition uses `ovt::checked_add` (wrapping `__builtin_add_overflow`), and an overflow emits `CNT-2030` (Error, "64-bit overflow in sample table at sample i") and stops the expansion at that sample (`count` is truncated).

1. Read `sample_count_z` from `stsz.sample_count` (or `stz2`). If > `kMaxSamples = 50'000'000` → `CNT-2031` (Error) and clamp to `kMaxSamples` (memory: ≈ 40 bytes per sample → 2 GB cap; a 24-hour 120 fps track is 10.4 M samples). **Evidence bound (#788):** with a constant `stsz.sample_size` S ≠ 0 the table keeps at most `file_size / S` samples (a per-sample `stsz`/`stz2` is bounded by its own payload, and the `stts` side by the count that survives this step, `CNT-2005`); the fragment part keeps at most `file_size` fragment samples, one byte per sample, before `kMaxSamples` applies. A larger claim raises `CNT-2031` with the bound in the message ("… samples in a file of N bytes; table truncated"), so the worst-case allocation is proportional to the file size and `fuzz_isobmff_tree` may call `ovt_container_sample_table` for every track.
2. **Durations / DTS.** `dts[0] = 0`. For each `stts` entry `(n, delta)`: for `n` samples `duration[i] = delta`, `dts[i+1] = dts[i] + delta`. Let `sample_count_t = Σ n`. If `sample_count_t ≠ sample_count_z` → `CNT-2005` (Error, "stts covers N samples, stsz M"); `count = min(...)`. A `delta == 0` is allowed only for the last sample (→ `CNT-2001` Warning otherwise).
3. **Composition offsets.** If `ctts` present: expand runs `(n, offset)`; for v0 treat `offset` as `uint32_t` → if `≥ 2^31`, `CNT-2002` (Warning, "v0 ctts with value ≥ 2^31 interpreted as negative", matching libavformat/GPAC behaviour) and store `int32_t(offset)`; v1: signed. Run total ≠ `count` → `CNT-2011` (Warning); missing entries are 0. `cts[i] = dts[i] + cts_offset[i]`. **`cslg` is informative** (14496-12 §8.6.1.4: hints that let a player compute a DTS→CTS shift without scanning `ctts`); it never changes `cts[i]` and is never added to presentation times. Store `composition_to_dts_shift = cslg.compositionToDTSShift` when `cslg` is present, else the derived `max(0, −min(cts_offset))` (what libavformat computes); when `cslg` is present and `cslg.compositionToDTSShift < max_i(dts[i] − cts[i])` (i.e. `cts[i] + shift < dts[i]` for some i) → `CNT-2012` (Warning, "cslg compositionToDTSShift S smaller than the ctts-derived shift D"); `cslg.leastDecodeToDisplayDelta ≠ min(cts_offset)` or `greatestDecodeToDisplayDelta ≠ max(cts_offset)` → `CNT-2012` as well (same message family).
4. **Sizes.** `stsz.sample_size ≠ 0` → every `size[i] = sample_size`; else `size[i] = entry_size[i]`. `stz2`: unpack `field_size` bits. `size[i] == 0` → `CNT-2013` (Info, "zero-size sample").
5. **Chunk map.** `chunk_count = stco.entry_count` (or `co64`). For `stsc` entries `e_k = (first_chunk_k, spc_k, sdi_k)`: entry `k` applies to chunks `first_chunk_k .. first_chunk_{k+1} − 1` (last entry: to `chunk_count`). Require `first_chunk_1 == 1`, strictly increasing, `≤ chunk_count` → else `CNT-2003` (Error) and stop at the offending entry (the last valid entry covers its chunks up to the offender, or to `chunk_count` when none follows, #784). For chunk `c` (1-based) with `spc` samples: `sample s` (0-based running counter) gets `chunk_index[s] = c`, `sample_description_index[s] = sdi`, and `offset[s] = chunk_offset[c] + Σ_{j in chunk before s} size[j]` (checked adds). If the running counter reaches `count` before chunks are exhausted → `CNT-2014` (Warning, "stsc/stco describe more samples than stsz"); if chunks are exhausted first → `CNT-2015` (Error, "N samples have no chunk"); their `offset = 0` and they are marked in `diagnostics`.
6. **Offsets vs file.** For every sample: `offset + size > file_size` → `CNT-2007` (Error, first 16 occurrences listed, then a count). Overlap check: sort sample spans across **all tracks** by offset (done once in `validate.cpp`, §8.5) over the fragment-extended table — the `moov` samples of this section plus the fragment samples of §8.4.3 (#1317, WI-1.224d): two samples overlapping → `CNT-2016` (Error). Samples outside any `mdat` payload → `CNT-2017` (Warning; QuickTime reference movies and `dref` externals excepted when `url` flag ≠ 1). `CNT-4021` stays the per-`traf` check that a fragment sample's bytes lie in a top-level `mdat` (§8.4.3 step 2.6, #1335); a fragment sample outside every `mdat` raises `CNT-4021` and `CNT-2017` is not repeated for it.
7. **Sync.** `stss` present: `is_sync[i] = (i+1) ∈ stss`; entries out of range → `CNT-2009`. `stss` absent: all `true` (14496-12 §8.6.2: "If the sync sample box is not present, every sample is a sync sample"). `stps`: same into `is_partial_sync`. `sdtp` present: copy byte per sample (length check `CNT-2010`); if `sdtp.sample_depends_on == 2` (I-picture) but `!is_sync[i]` → Info `CNT-2018` (likely open-GOP / CRA).
8. **Sample groups.** For each `sbgp` in `stbl`: expand `(sample_count, group_description_index)` runs into `description_index[]`; look up the `sgpd` with the same `grouping_type` (and, when `sbgp.version == 1`, the same `grouping_type_parameter`); missing `sgpd` → `CNT-2021`. Store `GroupMembership`.
9. **Descriptor index check.** `sample_description_index[i] > stsd.entry_count` → `CNT-2004`.

**Fragment part:** after `moov` samples, for each fragment `f` of this track in `FragmentTimeline` (file order): append its samples with `dts` from the fragment timeline (`tfdt` or continuity), `offset` from the trun base rules, `is_sync = !sample_is_non_sync_sample`, `sdtp` packed from `sample_flags` bits `is_leading..sample_has_redundancy`, `fragment_index = f`, `chunk_index = 0`. Sample groups from the `traf`'s `sbgp`/`sgpd` (local indices `≥ 0x10001`). For a `vide` track, fragment samples with duration 0 that are followed by another sample of the track raise `CNT-2032` once per track (the fragment counterpart of step 2's `CNT-2001`; a zero-duration last sample is allowed; #1473).

**Formulas summary (normative):**

```
DTS[i]      = Σ_{j<i} duration[j]                    (moov)      | tfdt.baseMediaDecodeTime + Σ_{j<i within traf} duration[j]   (fragment)
CTS[i]      = DTS[i] + cts_offset[i]                 (track timescale; cslg is NOT added — it is an informative hint, 14496-12 §8.6.1.4)
PT[i]       = presentation_start(seg) + (CTS[i] − media_time(seg)) × movie_timescale / track_timescale    (14496-12 §8.6.6; seg = the elst
              segment containing CTS[i], §8.4.2; samples in no segment are not presented)
            = CTS[i]                                 when the track has no elst (implicit single segment with media_time = 0, §8.4.2 step 1)
offset[i]   = chunk_offset[chunk(i)] + Σ_{j in same chunk, j<i} size[j]          (moov)
            = base(traf) + trun.data_offset + Σ_{j<i within trun} size[j]       (fragment, §8.4.3)
seconds(t)  = t / timescale   (double; never integer division)
```

### 8.4.2 Edit list presentation timeline

Schema: `EditList`, `EditSegment` — chapter 06 §6.4. The C entry point is `ovt_container_edit_list` (chapter 12 §12.3.7, WI-4.216b, #1304).

```cpp
// #793 (same cause as #784, no ParsedMovie): returns the EditListT plus has_elst, movie_timescale and the diagnostic anchor offset.
EditListBuild build_edit_list(const ovt::io::RandomAccessFile&, const std::vector<fb::BoxNodeT>& top_level, uint32_t trak_ordinal,
                              const fb::SampleTableT&, ovt::jobs::Cancel&);
// The elst ↔ tfdt sanity check below, over the §8.4.3 fragment build; WI-1.224 part b wires both from the reader.
void check_elst_tfdt(const EditListBuild&, const FragmentBuild&);
// Maps a sample's CTS (track timescale) to presentation time in movie timescale; returns false if the sample is not presented.
bool sample_presentation_time(const EditList&, const SampleTable&, uint64_t sample_index, uint32_t movie_timescale, int64_t* out_pts_movie);
```

**Algorithm:**

1. No `elst` → one implicit `normal` segment: `media_time = 0`, `segment_duration = tkhd.duration` (if 0 or all-ones, use `mdhd.duration` rescaled), `media_rate = 1`.
2. For each entry `k` in order (at most 2^20 entries are kept; `elst.entry_count` is attacker-controlled and later entries are ignored without a diagnostic, #793): `presentation_start_k = Σ previous segment_duration`. Classify: `media_time == −1` → `empty` (nothing shown; adds delay); `media_rate_integer == 0` → `dwell` (freeze the frame at `media_time`; maps only that single sample, at `presentation_start`); `media_rate ≠ 1` and `≠ 0` → `rate` (unsupported by most players; `CNT-3003` Info; `first_sample = last_sample = −1`, maps no samples, #793); else `normal`.
3. For `normal`/`dwell`: `first_sample` = index of the sample with the largest `CTS ≤ media_time` (plain CTS, no `cslg` shift; binary search over CTS sorted — note CTS is not sorted in decode order, so build `display_order` by sorting `(CTS, index)` once); `last_sample` = sample whose `CTS` is the largest `< media_time + segment_duration × track_timescale / movie_timescale`. The media end for `CNT-3001`/`CNT-3002` is the composition end `max(CTS[i] + duration[i])`; `mdhd.duration` is used only when the track has no samples (#793 point 7, coordinator ruling: ffmpeg's `elst` with `media_time` = the composition delay and `segment_duration` = the full duration then ends exactly at the media end and is clean). If `media_time ≥` media end → `CNT-3001` (Error, "edit starts beyond media duration"). If the segment extends beyond the media end by at least one movie-timescale tick (rescaled to the track timescale; `segment_duration` is rounded to the movie timescale, #793) → `CNT-3002` (Warning, "edit exceeds media by D"). Sum of all `segment_duration` ≠ `tkhd.duration` → `CNT-3004` (Warning, exact).
4. `implied_start_offset` = `media_time` of the first `normal` segment. `negative_cts_compensation = (implied_start_offset ≠ 0 && implied_start_offset == CTS[0] − DTS[0] == cts_offset[0])` (false when there is nothing to compensate, `implied_start_offset == 0`, #793), i.e. the common pattern (MP4Box, ffmpeg) where `elst` removes the B-frame delay so that the first presented frame has `PT == 0`.
5. `sample_presentation_time`: find the segment containing the sample (`first_sample ≤ i ≤ last_sample`), `pts_movie = presentation_start + (CTS[i] − media_time) × movie_timescale / track_timescale` (use 128-bit intermediate via `__int128` or `ovt::muldiv64`); samples in no segment return `false`.

**`elst ↔ tfdt` sanity check** (fragmented tracks only, run in `validate.cpp`):

1. Let `M` = `implied_start_offset` (track timescale). Let `T0` = `tfdt.baseMediaDecodeTime` of the first fragment of the track, `C0` = `cts_offset` of its first sample.
2. CMAF (23000-19 §7.5.13) allows an `elst` **only** to express the presentation-time offset; the expected `M` is `T0 + C0` (first presented composition time) **or** `C0` alone when `T0 == 0`.
3. If the track has an explicit `elst` with a `normal` segment and `M ∉ {T0 + C0, C0}` and `|M − (T0 + C0)| > duration[0]` → `CNT-3010` (Warning, "elst media_time M does not match first fragment presentation time T0+C0"). If `T0 > 0` and no `elst` and `C0 > 0` → `CNT-3011` (Info, "presentation starts at T0+C0 ≠ 0; players will apply an offset"; only without an `elst`, #793).
4. If `elst` has more than one `normal` segment in any file with `moof` → `CNT-3012` (Warning, "multi-segment edit list in fragmented file; CMAF forbids").

### 8.4.3 Fragment timeline

Schema: `FragmentTimeline`, `FragmentInfo`, `TrafInfo`, `TrunInfo`, `SidxInfo`, `SidxRef` — chapter 06 §6.4.

```cpp
flatbuffers::DetachedBuffer build_fragment_timeline(const ParsedMovie&, uint32_t track_id, ovt::jobs::Cancel&);
```

**Algorithm:**

1. Collect top-level `moof` nodes in file order; expand each lazily (§8.2.4). For each `moof` find its `mdat`: the next top-level `mdat` after it (CMAF guarantees exactly one; if the next top-level box is not `mdat` → `CNT-4004` Warning). Pairing decides `CNT-4004` and `CNT-4022` only. Whether a CMAF-branded file keeps each fragment's data in its paired `mdat` is a brand check (ISO/IEC 23000-19), owned by the CMAF brand work item (the `CNT-80xx` codes), not a bounds finding (#1335).
2. For each `traf` with `tfhd.track_ID == track_id`:
   1. **Defaults:** `default_sample_duration/size/flags` = `tfhd` value if its flag is set, else the `trex` value for this track (missing `trex` and missing `tfhd` value → `CNT-4005` Error, use 0). `sample_description_index` likewise (default 1 when neither).
   2. **Base offset rule (14496-12 §8.8.7):** `base = tfhd.base_data_offset` if flag `0x1`; else if flag `0x020000` (default-base-is-moof) `base = moof_offset`; else (neither): for the **first** `traf` in the `moof`, `base = moof_offset`; for later `traf`s, `base = end of the previous traf's last sample data` (i.e. `prev_trun.first_sample_offset + prev_trun.size_sum` of the previous traf's last trun). Record `TrafInfo.base_data_offset = base`. `CNT-4006` (Info) when neither flag is set and more than one `traf` exists ("implicit base offsets; fragile").
   3. **Each `trun` in order:** `first_sample_offset = base + (data_offset present ? data_offset : (previous trun in this traf ? prev.first_sample_offset + prev.size_sum : 0))`. The spec requires `data_offset` for every trun except where the implicit "follows the previous" rule applies; if absent on the first trun of a traf without `base_data_offset` → `CNT-4007` (Warning). Per sample `s`: `duration = trun.sample_duration or default`, `size = trun.sample_size or default`, `flags = (s == 0 && first_sample_flags present) ? first_sample_flags : (trun.sample_flags or default)`, `cts_offset = trun value or 0`. `offset[s] = first_sample_offset + Σ sizes before s`.
   4. **DTS:** if `tfdt` present → `dts_start = baseMediaDecodeTime`; else `dts_start = expected_dts` (computed continuity; `CNT-4008` Info "no tfdt; DTS inferred"). Then `expected_dts_next = dts_start + Σ durations` across all truns of this traf.
   5. **Continuity check:** `dts_gap = tfdt − expected_dts` (expected from the previous fragment of this track; for the first fragment, expected = `moov` duration of the track if the file also has `stbl` samples, else no check). `dts_gap ≠ 0` → `CNT-4020` (Warning, "tfdt discontinuity: gap of G ticks (±G/ts s) before fragment k"); negative gap → "overlap".
   6. **Data bounds:** every sample's bytes `[offset, offset + size)` must lie inside one top-level `mdat` payload, normally the paired one; 14496-12 §8.8.7 allows any `mdat` of the file → `CNT-4021` (Error) otherwise. A sample whose bytes span two boxes, start in an `mdat` header, lie in a non-`mdat` box or run past the end of the file is outside (#1335); the last sample must end exactly at the paired `mdat` end → else `CNT-4022` (Info, "N bytes of mdat not referenced by trun").
   7. **`senc`/`saio`:** resolve `saio` offsets: in `traf`, an offset is relative to the **same base** as trun data (`base_data_offset` / `moof_offset` rule) — 14496-12 §8.7.9 says relative to the `BaseDataOffset` of the traf, and when `default-base-is-moof` is set, to the `moof` start. Record `saio_resolved`. If `senc` exists, `saio_resolved[0]` should equal the `senc` payload start after the FullBox header + 4 (the `sample_count`), i.e. the first IV: `senc.offset + header_length + 8` (8 or 16 for the box header, 4 version/flags, 4 `sample_count`), which is where Bento4, GPAC and ffmpeg point `saio` (#774) → else `CNT-6005` (Warning).
3. **`sidx` cross-check:** for each `sidx` whose `reference_ID == track_id`: compute `abs_offset` of each reference = `sidx.file_span.end + first_offset + Σ previous referenced_size`; find the `moof` starting at `abs_offset` (→ `sidx_reference_index` on the fragment). `referenced_size ≠ (moof.size + mdat.size)` (+ any `styp`/`prft`/`emsg` between them that the reference covers — i.e. the span to the next reference) → `CNT-4030` (Warning). `subsegment_duration ≠ Σ trun durations of the referenced moof(s)` (same timescale required; `sidx.timescale ≠ mdhd.timescale` → `CNT-4031` Info) → `CNT-4032` (Warning, with the delta). `earliest_presentation_time ≠ min CTS of the first referenced fragment` → `CNT-4033` (Info). `starts_with_SAP == 1` but first sample `sample_is_non_sync_sample == 1` → `CNT-4034` (Warning).
4. **`mfra` cross-check:** every `tfra` entry's `moof_offset` must equal a `moof` start, and `time` must equal the DTS (or CTS per spec: "presentation time") of sample `(traf_number, trun_number, sample_number)` → `CNT-4010`.
5. **`mfhd.sequence_number`** strictly increasing across fragments → else `CNT-4001`.

### 8.4.4 CENC per-sample IV / subsample map

Schema: `EncryptionInfo`, `SampleEncryption`, `SubsampleRange`, `PsshInfo` — chapter 06 §6.4 (`PsshInfo.kids` is `kid_count` × 16 bytes concatenated).

```cpp
// Builds per-sample encryption records for samples [first, first+count). Reads senc payloads (or saio/saiz-addressed aux data) on demand.
flatbuffers::DetachedBuffer build_encryption_map(const ovt::io::RandomAccessFile&, const std::vector<fb::BoxNodeT>& top_level /* no ParsedMovie, #784/#808 */,
                                                 const fb::SampleTableT&, const FragmentTimeline*, uint32_t track_id,
                                                 uint64_t first_sample, uint64_t count);
// For the hex view: returns [clear, protected, clear, ...] absolute byte ranges of a sample.
std::vector<ByteRange> sample_clear_protected_ranges(const SampleEncryption&, uint64_t sample_offset, uint32_t sample_size);
```

**Algorithm (per sample `i`):**

1. Determine the `seig` group: if a `GroupMembership{grouping_type:"seig"}` exists and `description_index[i] != 0`, take that `sgpd` entry (fragment-local indices resolve into the traf's `sgpd`); else take `tenc` defaults. From it: `is_protected`, `kid`, `per_sample_iv_size`, `constant_iv`, `crypt/skip_byte_block`.
2. If `!is_protected` → record with empty `iv`, no subsamples (`CNT-6006` Info when the whole track is unprotected but scheme boxes exist).
3. Locate the sample's auxiliary data: `moov` samples: `saio`/`saiz` in `stbl` (`saio` offsets absolute; `saiz` size per sample); fragment samples: `senc` in the traf (preferred, when present) or `saio_resolved`/`saiz` in the traf. The aux data for sample `i` starts at `saio[chunk or traf] + Σ saiz sizes of earlier samples in that run`. If the aux data (or `senc.sample_count`) ends before sample `i`'s record → `CNT-6015` (Warning, "per-sample encryption record missing or truncated") and the sample is reported as not protected, with no IV (#808).
4. Parse: `iv = per_sample_iv_size bytes` (if `per_sample_iv_size == 0` → `iv = constant_iv`); if subsample encryption (senc flag `0x2`, or `saiz` size > IV size): `subsample_count u16`, then pairs. Check `Σ(clear + protected) == size[i]` → else `CNT-6002` (Error). A sample whose `seig` entry says `isProtected == 0` still occupies its `senc` entry: `Per_Sample_IV_Size` bytes of IV (0 for such samples) plus, with flag `0x2`, the subsample count and pairs; `seig` entries reached only through an `sgpd` v2 `default_sample_description_index` are not applied to unmapped samples (#808).
5. For `cbcs`/`cens` pattern schemes: `crypt_byte_block:skip_byte_block` (e.g. `1:9`) applied inside each protected range in 16-byte blocks; `sample_clear_protected_ranges` expands the pattern so the hex view shades exactly the encrypted bytes. For NAL-structured video, 23001-7 §9 requires the NAL length field and NAL header (and the slice header bytes) to be in the clear — but only in the **first subsample of each NAL unit**; a NAL unit may span several subsamples and the continuation subsamples may have `BytesOfClearData == 0` (Shaka Packager / Widevine content does this). Check: walk the sample's length prefixes (`length_size` from `avcC`/`hvcC`) and, for every subsample whose start coincides with a NAL unit start, require `clear_bytes ≥ length_size + nal_header_size`, where `nal_header_size` is 1 for an `avcC` entry and 2 for an `hvcC` entry (`nal_unit_type` and `nuh_temporal_id_plus1` live in the second byte, which 23001-7 §9 also keeps in the clear; entries without a NAL length size — `lhvC`, `vvcC`, `av1C` — skip the check, #812) → else `CNT-6007` (Warning, "subsample protects NAL length/header bytes of NAL n"); a subsample that starts inside a NAL unit is exempt. For `cbcs`/`cens` the pattern (`crypt_byte_block:skip_byte_block`) applies inside the protected range only, so clear 0 with a pattern is legal and not reported. A partial trailing block (< 16 bytes) of a protected range is clear for `cbcs` and `cbc1` (CBC leaves the residual block unencrypted); for `cenc` and `cens` (CTR) the bytes follow the key stream / pattern, so a partial block inside a crypt run is protected (#808).
6. IV sizes (23001-7 §8.2, §9/§10): `cenc`/`cens` (CTR) use per-sample IVs of 8 or 16 bytes (`Per_Sample_IV_Size ∈ {8, 16}`); `cbc1` uses 16-byte per-sample IVs; `cbcs` uses a **16-byte constant IV** (`Per_Sample_IV_Size == 0`, `default_constant_IV_size == 16`, the IV copied into every record's `iv`). `cbcs` with `per_sample_iv_size ≠ 0` → `CNT-6008` (Info, "cbcs with per-sample IVs; constant IV expected by CMAF"); any other size → `CNT-6003`.
7. Key rotation is not a table field: consumers derive the KID runs (maximal runs of consecutive samples sharing a KID, unprotected samples as runs with an empty KID; a track rotates when it has more than one run or a run whose KID differs from `default_kid`: so a track that declares a `default_kid` but whose only run is unprotected, or one with a KID and no `default_kid`, counts as rotating and the CLI prints a run line, not the `none` line, #1453) from `samples[]` through the Qt-free helper `ovt/cxx/model/key_rotation.hpp` (`std::vector<KeyRun> key_rotation(const fb::EncryptionInfo&)`, `KeyRun{kid, first_sample, last_sample}`; WI-4.212b, #1309). No `core/include` C header and no export-map entry.

### 8.4.5 Brand and profile checks

Brand table `kBrands[]` is generated (MP4RA brands CSV) with a hand-maintained `kBrandChecks[]` in `brands.cpp` mapping a brand to a list of check functions. `ftyp.major_brand` and `compatible_brands` of the file (and of every `styp` for segments) are evaluated; each failing check emits a `CNT-7xxx` diagnostic: a row about one box (`CNT-7002`/`7003`/`7005`/`7006`/`7007`/`7018`/`7019`/`7022`/`7041` on the sample entry, `CNT-7024`/`7025`/`7032` on the `sidx`/`moof`/`emsg` box, `CNT-8010` on `meta`) puts it on that box, and a file-level row (`CNT-7001`, `7010`–`7017`, `7020`, `7021`, `7023`, `7030`, `7031`, `7050`) on the first `ftyp`, else the first `styp` (#797). "`iso5`+" means `iso5`…`iso9`, `isoa`, `isob` and every brand defined on top of iso5 (`cmfc`, `cmf2`, `cmfs`, `cmff`, `cmfl`, `dash`, `msdh`, `msix`, `dums`, `lmsg`). A top-level `moof` still waiting for `ovt_container_expand` (`CNT-0007`) is skipped by the fragment rows (`CNT-7014`–`7016`, `7032`, `7040`). The `msdh` "≥ 1 `moof`" row has no code and emits nothing; `CNT-7040`/`7041` run only when the caller sets `BrandOptions::hls_context`. Rows that read sample bytes (`CNT-7004`, `7008`, `7009`) run at `Deep` and belong to WI-1.222b; the MIAF item rows `CNT-8011`–`8014` are WI-4.213.

| Brand(s) | Spec | Checks performed (each → diagnostic code) |
|---|---|---|
| `isom`, `iso2`…`iso9`, `isob` | 14496-12 Annex E | `iso2`+: `moov` before any `moof`; `iso5`+ (14496-12:2008 Amd. 1): `tfdt` and `default-base-is-moof` allowed, so `CNT-7001` Warning if `default-base-is-moof` or `tfdt` is used without `iso5`/`iso6`+ or `cmfc`/`dash`/`msdh` in the compatible brands; `iso6`+: `sidx`/`ssix`/`styp`/`prft` allowed |
| `mp41`, `mp42` | 14496-14 | `mp42`: `esds` for `mp4a`/`mp4v` present → `CNT-7002` when missing |
| `qt  ` | QTFF | `nclc` colr allowed; `wave` allowed; else emit `CNT-5002` for `nclc` in non-`qt` files |
| `avc1` | 14496-15 §4.3 | at least one `avc1`/`avc2`/`avc3`/`avc4` sample entry; `avc1`/`avc2` MUST have `numOfSequenceParameterSets ≥ 1` (`CNT-7003`); `avc3`/`avc4` MAY carry in-band PS; samples of `avc1` MUST NOT contain SPS/PPS NALs (checked on first 8 sync samples by the unit splitter → `CNT-7004` Warning) |
| `hvc1`/`hev1` entries (no brand) | 14496-15 §8.4 | `hvc1`: arrays MUST contain VPS/SPS/PPS (`CNT-7005`); `hev1`: PS MAY be in-band; `array_completeness == 1` required for `hvc1` (`CNT-7006` Info) |
| `av01` entries | AV1-ISOBMFF §2.2 | `av1C.configOBUs` MUST contain exactly one `OBU_SEQUENCE_HEADER` (`CNT-7007`); a sample SHOULD NOT contain an `OBU_TEMPORAL_DELIMITER` (AV1-ISOBMFF §2.4 "SHOULD be omitted") → `CNT-7008` Warning; `obu_has_size_field == 1` for every OBU that precedes the sample's frame data: an unsized OBU runs to the end of the sample, so `CNT-7009` (Error) is raised for an unsized OBU that is not frame data (`OBU_FRAME_HEADER` 3, `OBU_TILE_GROUP` 4, `OBU_FRAME` 6, `OBU_REDUNDANT_FRAME_HEADER` 7) and has no frame-data OBU before it in the sample — it has swallowed the frame; an unsized padding or metadata OBU after a sized frame, or an unsized frame-data OBU last in the sample, is legal (#804); sync samples MUST start with a key frame (checked via syntax module) |
| `cmfc` | 23000-19 §7 (CMAF track) | exactly one `trak` (`CNT-7010`); `mvex` with `trex` present (`CNT-7011`); `mvhd.duration == 0` or `mehd` (Info `CNT-7012`); `stbl` tables empty (`stts/stsc/stsz/stco entry_count == 0`, `CNT-7013`); every `moof` has exactly one `traf` (`CNT-7014`); `tfhd` has `default-base-is-moof` (`CNT-7015`); `tfdt` present in every traf (`CNT-7016`); `trun` sample durations/flags present or defaulted; `elst` only of the single-normal-segment form (§8.4.2 step 4, `CNT-3012`); `sdtp`/`stss` absent (`CNT-7017` Info); video sample entry has `colr` (`CNT-7018` Warning — CMAF §7.5.3 requires colour signalling) ; `pasp` present when PAR ≠ 1:1; `btrt` recommended (`CNT-7019` Info) |
| `cmf2` | 23000-19 §7.7 (CMAF 2nd structural brand) | all `cmfc` checks plus: negative composition offsets (`trun` version 1) used instead of `elst` (`elst` with `media_time > 0` → `CNT-7020`); `cslg` absent (CMAF tracks signal composition offsets per fragment; `CNT-7021` Info when present); `sample_description_index` constant; AVC/HEVC sample entries `avc1`/`hvc1` with PS in sample entry (`CNT-7022` Info when `avc3`/`hev1`) |
| `cmfs`, `cmff`, `cmfl` | 23000-19 §7.3.x (segment, fragment, chunk) | `styp` MUST be present at the start of a CMAF segment with `cmfs` (`CNT-7023`: a file that declares `cmfs`, holds a `moof` and has no `styp` box at all, #797); `cmfl` chunks: ≤ 1 `moof` per run of boxes that starts at a `styp`; `sidx` only at segment start (`CNT-7024`); `emsg`/`prft` only before `moof` (`CNT-7025`) |
| `dash` | 23009-1 §6 ("self-initialising") | `moov` contains `mvex` (`CNT-7030` when missing) and the `stbl` tables are empty (`CNT-7030` also when `stsz.sample_count > 0`, because `dash` means a self-initialising segment whose samples all live in `moof`s) |
| `msdh`, `msix` | 23009-1 §6.3.4 | `msdh`: each media segment has ≥ 1 `moof`; `msix`: `sidx` MUST be present and index every subsegment (`CNT-7031` when no `sidx`, `CNT-7032` when a `moof` is unreferenced by `sidx`: a `moof` is referenced when its offset lies inside a `sidx` reference range — end of `sidx` + `first_offset` + Σ `referenced_size`; a file with a hierarchical `sidx` (`reference_type == 1`) is not checked; at most 32 findings per file, #797) |
| `sims`, `lmsg`, `risx`, `ssss`, `dsms`, `dims` | 23009-1 | informational description only; `lmsg` on a non-last segment → `CNT-7033` Info |
| `iso6`/`iso5` with HLS use | Apple HLS Authoring Specification §... (fMP4) | `tfdt` MUST be present (`CNT-7040`); `mdat` single per `moof`; init segment without samples; `sidx` not required; `emsg` ID3 scheme recognised; `hvc1`/`avc1` (PS in `stsd`) required by Apple (`CNT-7041` Warning when `hev1`/`avc3` with `cmfc` and HLS context detected via playlist open) |
| `mif1`, `miaf`, `heic`, `heix`, `hevc`, `avif`, `avis`, `MA1B`, `MA1A` | 23008-12 §10 / MIAF 23000-22 §7 / AVIF | `mif1`: `meta` at root with `hdlr == 'pict'`, `pitm`, `iinf`, `iloc`, `iprp` (`CNT-8010` each); `miaf`: every image item has `ispe` (`CNT-8011`), the primary item is a coded image or derived image with `pixi` (`CNT-8012`), `clap`/`irot`/`imir` order (`clap` before `irot` before `imir`, `CNT-8013`), `colr` present (`CNT-8014` Info; tiles referenced by `dimg` and auxiliary images (`auxl` reference or `auxC` property) are exempt, the displayed image carries it) — the MIAF rows run when `ftyp` (major or compatible) carries `miaf`, `MA1A`, `MA1B` or `avif`; an image item is a coded image (`hvc1`, `hev1`, `avc1`, `av01`, `vvc1`, `jpeg`, `j2k1`) or a derived image (`grid`, `iovl`, `iden`, `tmap`); findings sit on the `meta` box with the item id in the message, at most 32 per code per file (#930); `heic`: primary item `hvc1`; `avif`: primary item `av01` with `av1C`; `avis`: `trak` with `av01` and `pict` handler |
| `M4A `, `M4V `, `M4P `, `M4B ` | Apple iTunes | iTunes `ilst` expected (`CNT-7050` Info when missing) |
| `3gp4`…`3gp9`, `3g2a` | 3GPP TS 26.244 | `udta` 3GPP asset boxes allowed; `amr`/`sawb` sample entries |
| `piff` | PIFF 1.1 | uuid encryption boxes expected; CENC `senc`/`tenc` also present → `CNT-6011` Info "both PIFF and CENC signalling" |
| `mp71` | MPEG-7 | none |

Implementation: `struct BrandCheck { const char* brand; void (*check)(const ParsedMovie&, DiagnosticSink&); }`, iterated for the major brand and every compatible brand (deduplicated). Checks that need sample bytes (first N samples) run in a job and are skipped on files > 1 GiB unless the user requests deep validation (`ovt probe --validate --validate-level deep`, chapter 12 §12.2.2).

### 8.4.6 `HdrMetadata` summary

Schema: `HdrMetadata`, `HdrSignal`, `HdrKind` — chapter 06 §6.4. `HdrMetadata.color` is the 44-byte (§0.5.6 layout with the leading `uint32_t struct_size`, D4) little-endian image of `ovt_ColorDescription` (§0.5.6).

```cpp
namespace ovt::container::isobmff {
struct HdrProbeOptions { uint32_t max_sync_samples = 8; uint32_t max_bytes = 16u << 20; bool allow_slow_scan = false; };   // allow_slow_scan lifts the max_bytes bound only (#790)
// Box-level pass is synchronous; the bitstream pass reads up to max_sync_samples sync samples through the unit splitter and the syntax module.
flatbuffers::DetachedBuffer build_hdr_metadata(const ParsedMovie&, uint32_t track_id, const SampleTable&, ovt::io::RandomAccessFile&,
                                               const HdrProbeOptions&, ovt::jobs::Cancel&);
// Box-level entry point of part a (#770): takes the `trak` node directly, before ParsedMovie (WI-1.217) and SampleTable (WI-1.218)
// exist; part b's overload above looks the node up through ParsedMovie::find and adds the probe, its options and cancellation.
flatbuffers::DetachedBuffer build_hdr_metadata(const fb::BoxNodeT& trak, uint32_t track_id, const ovt::io::RandomAccessFile&);
}
```

**Algorithm:**

1. **Box level.** From the first visual sample entry of the track: `colr` (nclx → `primaries/transfer/matrix/full_range`; `nclc` → same without range; ICC → `kind` stays Unknown unless nclx also exists), `mdcv` → `mdcv_*` fields, `clli` → `max_cll/max_fall`, `dvcC`/`dvvC`/`dvwC` → `dv_*`, sample entry fourcc `dvh1`/`dvhe`/`dva1`/`dvav`/`dav1` → `has_dolby_vision`, `av1C` (`high_bitdepth`, `twelve_bit`, `monochrome`) → `bit_depth`, `chroma_format`, `vpcC` → full colour triple + `bitDepth`. `hvcC`/`avcC` SPS VUI (parsed by the syntax module) → `sps_vui` signal with `colour_primaries/transfer_characteristics/matrix_coeffs/video_full_range_flag/chroma_loc`.
2. **Bitstream level** (bounded by `max_bytes`: before each sync sample, if the bytes read so far plus that sample's size would exceed `max_bytes`, the probe stops there; probed samples keep their findings and `probed_samples` is the number actually read — 0 when the first sync sample alone is larger, so the box level stands alone; for Matroska, `probed_samples` = max(blocks examined for BlockAdditions, sync frames probed in-band) (accepted `spec-question` #2113); in the internal MPEG-TS front end of WI-4.217 (`core/src/container/mpegts/hdr_probe_ts.cpp`; MPEG-TS has no container `HdrMetadata` table and stays on `ovt_stream_color` until WI-4.217c exposes the front end through `Reader::hdr_metadata`, accepted `spec-question` #2127), a PID without any `random_access_indicator` uses its first PES packets as the sync samples under the same bounds, and once any PES on the PID carries the flag only flagged PES are probed (#2113); `allow_slow_scan = true` lifts the byte bound and `max_sync_samples` still applies, #790): iterate sync samples in decode order up to `max_sync_samples`; split into units (§8.7.4); for each unit ask `ovt::syntax` (chapter 7) for: HEVC/AVC SEI payload types `137` (mastering_display_colour_volume, H.265 D.2.28), `144` (content_light_level_info, D.2.35), `4` (user_data_registered_itu_t_t35) with `itu_t_t35_country_code == 0xB5`, `terminal_provider_code == 0x003C`, `terminal_provider_oriented_code == 0x0001`, `application_identifier == 4` → HDR10+ (ST 2094-40; `application_version`, `num_windows` extracted), or provider `0x003B` (Dolby) / Dolby ST 2094-10 T.35; HEVC NAL `nal_unit_type == 62` (UNSPEC62 = Dolby Vision RPU) or `63` (EL); for AVC-based Dolby Vision (profiles 9/`dvav`) the RPU is carried in NAL `nal_unit_type == 28` (per the Dolby AVC carriage spec; treat NAL 28 in a `dvav`/`dva1` track as `nal_28_rpu`); AV1 `OBU_METADATA` with `metadata_type` `1` (HDR_CLL), `2` (HDR_MDCV), `4` (ITUT_T35 → HDR10+ check as above), `5` (timecode) ; AV1 sequence header `color_config` → primaries/transfer/matrix/range. Record an `HdrSignal` per finding with the first `sample_index`/`unit_index`.
3. **Classification** (first rule that matches; `transfer` and `primaries` are the step 5 triple, so a box `colr` wins over the bitstream: a PQ SPS under a BT.709 `colr` classifies as `SDR` and raises `CNT-5001`, as libavformat and Apple players treat it, #770):
   1. `dv_*` from box present **or** `nal_62_rpu` found → `DolbyVision`; `dv_profile` from box; if RPU found but no `dvcC/dvvC` → `CNT-5010` (Warning, "Dolby Vision RPU in bitstream but no DV configuration box"); if box present but no RPU in probed samples → `CNT-5011` (Warning, "dvcC/dvvC present but no RPU NAL found in N sync samples") — note profile 8.x RPUs are in every frame, so this check is reliable. On MPEG-TS the configuration is the PMT `DOVI_video_stream_descriptor` (tag `0xB0`, WI-4.217b), compared with the bitstream as the box is for ISOBMFF: `CNT-5010` for an RPU in the probed samples with no descriptor on the PID, and `CNT-5011` for a descriptor with no RPU in the probed samples (only when `probed_samples > 0`). A descriptor shorter than 4 bytes is no configuration (accepted `spec-question` #2113, #2162).
   2. `transfer == 16 (PQ)` and HDR10+ T.35 found → `HDR10Plus`.
   3. `transfer == 16` and (`mdcv` or `sei_137`) present → `HDR10`.
   4. `transfer == 16` → `PQ_NoStatic` (+ `CNT-5012` Info "PQ without static metadata").
   5. `transfer == 18 (HLG)` → `HLG`.
   6. `transfer ∈ {1, 6, 13, 14, 15}` or primaries `1/5/6` → `SDR`.
   7. else `Unknown`.
   This classification order is a container-view rule: `ovt_stream_color` (WI-1.240a) applies the §7.6.3 merge, where a specified bitstream code wins (FR-HDR-001, #1356).

   One implementation serves every reader (WI-1.240d, #1577): the ISOBMFF summary and the Matroska model (§8.6.7) classify through `core/src/color/hdr_kind.cpp`, and `ovt_color_hdr_kind` (chapter 12 §12.3.12) applies the same rules to an `ovt_ColorDescription`, where rule 1 is `has_dolby_vision`, rule 2 `has_hdr10plus` and rule 3 any non-zero `mdcv_*` field (`max_cll`/`max_fall` alone are not `mdcv`). Raw elementary streams and MPEG-TS, which have no `HdrMetadata`, get their class this way from `ovt_stream_color`.
4. **Mismatch rules** (`box_vs_bitstream_mismatch = true` and one diagnostic each): box `colr` triple ≠ `sps_vui`/`color_config` triple (`CNT-5001` Warning, lists both; the **bitstream** value is what decoders use — libavformat prefers `colr` though, so the GUI shows both); `mdcv` values ≠ `sei_137` values (`CNT-5003` Info); `clli` ≠ `sei_144` (`CNT-5004` Info); `av1C.high_bitdepth` ≠ sequence header `high_bitdepth` (`CNT-5005` Error); `hvcC.general_profile_idc`/`bitDepthLumaMinus8` ≠ SPS (`CNT-5006` Error); `dvcC.dv_bl_signal_compatibility_id == 1` (HDR10) but `transfer ≠ 16` (`CNT-5021` Warning). Track-level checks raised here as well (#770): first visual sample entry without `colr` → `CNT-5007` Warning on every video track, SDR files included; final `transfer == 2` with primaries `9` and an SPS / sequence-header bit depth of 10 → `CNT-5008` Warning; first sample entry `dvh1`/`dvhe`/`dvav`/`dva1`/`dav1` whose DV configuration has `dv_bl_signal_compatibility_id ≠ 0` → `CNT-5022` Info (a cross-compatible base layer signalled as DV-only).
5. `color` is the `ovt_ColorDescription` consumed by render and metrics (backbone §0.5.6): box values win for `primaries/transfer/matrix/full_range` when `colr` exists (matches libavformat/Apple behaviour), bitstream values otherwise; `has_hdr10plus`/`has_dolby_vision`/`dv_profile`/`dv_level` from the classification.
6. **Diagnostic spans** (#770). `HdrMetadata.diagnostics[].span` is not node-relative (unlike §8.2.5, where a `BoxNode` owns the diagnostic): it is the absolute file bit offset of the box or sample the finding is about, with length 0, and `0` for findings about the track as a whole (`CNT-5007`, `CNT-5008`). The part b C API and the GUI read it with that meaning.

---

## 8.5 Validation rules (diagnostic codes `CNT-xxxx`)

All codes are stable identifiers (backbone §0.7.6). Format of the ISOBMFF family: `CNT-` + 4 digits; the first digit groups: `0` structure/walk, `1` box-level, `2` sample tables, `3` edit lists, `4` fragments/index, `5` colour/HDR, `6` encryption, `7` brands/profiles, `8` HEIF/items, `9` demux matching. Severity per backbone `Severity {Info, Warning, Error, Fatal}`; `Fatal` is used only when no tree can be produced at all (`ovt_container_open` returns `OVT_E_CORRUPT`). Codes referenced in §8.2–§8.4, §8.6 and §8.7 are listed here with severity, message template, the algorithm that raises them and the spec reference (registry row format of chapter 05 §5.7; code format `CNT(-<QUALIFIER>)?-<nnnn>` — bare `CNT-nnnn` is ISOBMFF/QuickTime, qualified families `CNT-IVF-`, `CNT-ESB-` (Annex B elementary stream), `CNT-OBU-`, `CNT-Y4M-`, `CNT-RAW-`, `CNT-EBML-`, `CNT-TS-`, `CNT-DASH-`). This table is the **only** registry of `CNT-*` codes in the specification; a code appears exactly once in `core/src/container/diag_codes.inc` (five columns: `X(CNT_0101, "CNT-0101", Warning, "trailing bytes ...", "§8.2.3")`, the last being the spec reference of this table, `""` when none), `docs/spec/diagnostic-codes.md` is generated from it, and `ovt probe --list-diagnostics` (chapter 12 §12.2.2) prints the table.

**Finding cap (#1485).** `ovt_container_validate` and `ovt_container_validate_ex` (chapter 12 §12.3.7) return at most **10 000** findings per list for every format and at every `ovt_ValidationLevel` (#1719) (the MPEG-TS reader's `kMaxDiagnostics` becomes this chapter's constant). When more exist the list's **last** entry is `CNT-0112` with exact counts, so a capped list always ends in the marker and can never look complete; readers (probe JSON/text, Studio) print the marker as a finding. The ISOBMFF node diagnostics stay uncapped on the tree (bounded by `kMaxBoxNodes`, `CNT-0111`); the cap applies to the flattened list. Counts inside messages stay exact.

| Code | Severity | Message template (parameters in backticks are substituted; the text is the `Diagnostic.message`) | When raised | Spec reference |
|---|---|---|---|---|
| CNT-0001 | Info | unit source policy for this stream (own reader vs libavformat) | §8.2.3 box walk / §8.2.4 lazy expansion | — |
| CNT-0002 | Warning | first box is not `ftyp`/`styp` (QuickTime without `ftyp` is legal) | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.3 |
| CNT-0003 | Info | `moov` after `mdat` (not progressive/fast-start) | §8.2.3 box walk / §8.2.4 lazy expansion | — |
| CNT-0004 | Error | no `moov` and no `moof` (not raised when a top-level `meta` has a `pitm`, #911) | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §8.2.1 |
| CNT-0005 | Info | fragment-only stream without `moov` (needs init segment) | §8.2.3 box walk / §8.2.4 lazy expansion | 23000-19 |
| CNT-0006 | Fatal | file shorter than 8 bytes or first 8 bytes not a plausible box header after sniffing as ISOBMFF | §8.2.3 box walk / §8.2.4 lazy expansion | — |
| CNT-0007 | Info | box at offset `o` not yet expanded (lazy; call `ovt_container_expand`) — carried on the unexpanded `BoxNode.diagnostics` only, never counted as a validation finding | §8.2.4 lazy traversal, `ovt_container_tree` | — |
| CNT-0040 | Warning | track `track_ID` is encrypted (`scheme_type`); slice/OBU payloads are not parsed and the stream is reported as not decodable | the box walk's finalisation (`box_walk.cpp`, where `CNT-0003` is attached to `moov`), at every level, once per `trak` whose first sample entry carries `sinf` (= §8.1.3 `TrackInfo.is_encrypted`), attached to the `trak` node; `scheme_type` from `schm`, or `unknown` when `schm` is missing (that case also raises `CNT-6012`; an `encv` without `sinf` raises `CNT-6012` only); never duplicated by lazy `moof` expansion or a re-walk. FR-CNT-008's "`diagnostics[]` contains" means the probe output contains it, on the node or at the root. Valid encrypted files carry it and still exit 0 (§12.1.3); the `ovt index` refusal is WI-1.224f (#1471, WI-1.224e) | 23001-7 §4 |
| CNT-0101 | Warning | trailing bytes in a container that cannot hold a box header | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2 |
| CNT-0102 | Error | truncated `largesize` | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2 |
| CNT-0103 | Error | `largesize < 16` | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2 |
| CNT-0104 | Warning | `size == 0` box not at top level | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2.2 |
| CNT-0105 | Error | nesting deeper than 32 | §8.2.3 box walk / §8.2.4 lazy expansion | — |
| CNT-0106 | Error | `size < 8` (negative / tiny size) | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2 |
| CNT-0107 | Error | `uuid` box too short for usertype | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2 |
| CNT-0108 | Error | box exceeds parent/file end (truncated) | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2 |
| CNT-0109 | Warning | non-printable box type | §8.2.3 box walk / §8.2.4 lazy expansion | — |
| CNT-0110 | Error | FullBox shorter than 4 bytes | §8.2.3 box walk / §8.2.4 lazy expansion | 14496-12 §4.2 |
| CNT-0111 | Error | more than 1 000 000 boxes in one walk (node bound; rest not walked) | §8.2.3 box walk / §8.2.4 lazy expansion | — |
| CNT-0112 | Warning | diagnostics list truncated: `{kept}` shown, `{dropped}` further findings not listed | `ovt_container_validate` (chapter 12 §12.3.7), last entry of a list capped at 10 000 findings, every format (#1485, WI-1.224g) | — |
| CNT-1001 | Info | unknown fourcc (not in MP4RA/conformance/extra registry) | §8.3 hand decoders, §8.5 validation driver (Standard level) | — |
| CNT-1002 | Error | decoder hit end of box while reading field (truncated payload) | §8.3 hand decoders, §8.5 validation driver (Standard level) | per box |
| CNT-1003 | Warning | unknown FullBox version | §8.3 hand decoders, §8.5 validation driver (Standard level) | per box |
| CNT-1004 | Info | reserved flag bits set | §8.5 validation driver only, at `Standard` and `Deep`, once per FullBox whose registry `known_flag_mask != 0xFFFFFF` (§8.2.6 step 3; hand decoders do not emit it, #1470, WI-1.224e) | per box |
| CNT-1005 | Info | unparsed trailing bytes after the last field | §8.3 hand decoders, §8.5 validation driver (Standard level) | per box |
| CNT-1006 | Info | QuickTime-style `meta` without version/flags | §8.3 hand decoders, §8.5 validation driver (Standard level) | QTFF |
| CNT-1007 | Info | reserved field has unexpected value | §8.3 hand decoders, §8.5 validation driver (Standard level) | per box |
| CNT-1010 | Error | `stsd.entry_count` ≠ number of sample entries found | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §8.5.2 |
| CNT-1011 | Error | required box missing: `mvhd` in `moov`; `tkhd`, `mdia` in `trak`; `mdhd`, `hdlr`, `minf` in `mdia`; `stbl`, `dinf` in `minf`; `stsd`, `stts`, `stsc`, `stsz|stz2`, `stco|co64` in `stbl` (also in `cmfc` and fragmented movies, where `stts`/`stsc`/`stsz`/`stco` exist with 0 entries; an empty table is not a finding, #766); `mfhd` in `moof`; `tfhd` in `traf`; message names the box and parent | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §8.x "Mandatory: Yes" |
| CNT-1012 | Error | duplicate box where exactly one is allowed (`mvhd`, `tkhd`, `mdhd`, `hdlr`, `stsd`, `stts`, `stsz`, `stco`/`co64`, `tfhd`, `tfdt`, `mehd`, `ftyp`) or duplicate `track_ID` | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §8.x "Quantity: Exactly one" |
| CNT-1013 | Warning | box in a parent where the registry does not allow it (`allowed_parents` non-empty and mismatch); e.g. `colr` in `stbl`, `elst` outside `edts`, `stss` in `traf` | §8.3 hand decoders, §8.5 validation driver (Standard level) | conformance JSON |
| CNT-1014 | Error | box size does not match its fields: payload ends before the fields' declared count (`entry_count` × entry size > payload) | §8.3 hand decoders, §8.5 validation driver (Standard level) | per box |
| CNT-1015 | Warning | box size larger than fields + known children by more than 0 bytes **and** box is one of the fixed-size boxes (`tkhd`, `mdhd`, `mvhd`, `vmhd`, `smhd`, `btrt`, `pasp`, `clli`, `mdcv`, `tfdt`, `mfhd`, `mehd`, `trex`) | §8.3 hand decoders, §8.5 validation driver (Standard level) | per box |
| CNT-1020 | Info | `avc3`/`avc4` sample entry carries SPS/PPS in `avcC` (allowed, but in-band is the point) | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-15 §5.4 |
| CNT-1021 | Error | `av1C.configOBUs` contains an OBU other than sequence header / metadata | §8.3 hand decoders, §8.5 validation driver (Standard level) | AV1-ISOBMFF §2.3.4 |
| CNT-1022 | Warning | `vpcC.codecIntializationDataSize ≠ 0` for VP8/VP9 | §8.3 hand decoders, §8.5 validation driver (Standard level) | VP-ISOBMFF §2.3 |
| CNT-1023 | Warning | `clap` yields non-integral or out-of-range aperture | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §12.1.4 |
| CNT-1024 | Info | `tkhd.matrix` is neither identity nor a 90°/180°/270° rotation; `TrackInfo.rotation = 0` | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §8.3.2 |
| CNT-1030 | Info | deprecated / legacy box present: `stsh`; PIFF uuid boxes (also `CNT-6010`); QuickTime `nclc` in ISO-branded file (`CNT-5002`); `mp4v`+`esds` with AVC OTI (`0x21`) instead of `avc1`; `url ` data references to external files in a self-contained file; `hint` tracks; `tref/hint` | §8.3 hand decoders, §8.5 validation driver (Standard level) | various |
| CNT-1031 | Warning | `hdlr.handler_type` unknown (not in `kHandlers`) | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §8.4.3 |
| CNT-1032 | Warning | `mdhd.timescale == 0` or `mvhd.timescale == 0` | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §8.4.2 |
| CNT-1033 | Warning | `tkhd.duration` (rescaled) differs from `mdhd.duration` by more than one sample duration and no `elst` explains it | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §8.3.2 |
| CNT-1034 | Info | `tkhd.width/height` ≠ `VisualSampleEntry.width/height` after `pasp`/`clap` (anamorphic or scaled presentation) | §8.3 hand decoders, §8.5 validation driver (Standard level) | 14496-12 §12.1.3 |
| CNT-1035 | Info | video/audio track not marked `track_in_movie`; readers present it anyway (`tkhd` flag `0x2` clear on a `vide`/`soun` track; the `track_enabled` bit `0x1` is not covered, a disabled-track notice would be its own row) | §8.5 validation driver at `Standard` and `Deep`, once per track (#1475: five MPEG conformance files write flags `0x1`, and 14496-12 §8.3.2 makes the flag an indication, not a requirement, so a Warning was noise) | 14496-12 §8.3.2 |
| CNT-2001 | Warning | `stts.sample_delta == 0` for a non-last sample | §8.4.1 sample table expansion (`moov` samples of every track; the fragment-part counterpart is `CNT-2032`, #1473) | 14496-12 §8.6.1.2 |
| CNT-2002 | Warning | `ctts` v0 offset ≥ 2^31 treated as negative | §8.4.1 sample table expansion | 14496-12 §8.6.1.3 |
| CNT-2003 | Error | `stsc.first_chunk` not starting at 1 / not increasing / > chunk count | §8.4.1 sample table expansion | 14496-12 §8.7.4 |
| CNT-2004 | Error | `sample_description_index` 0 or > `stsd.entry_count` | §8.4.1 sample table expansion | 14496-12 §8.7.4 |
| CNT-2005 | Error | sample count mismatch `stts` vs `stsz`/`stz2` | §8.4.1 sample table expansion | 14496-12 §8.6.1.2 |
| CNT-2006 | Error | `stz2.field_size ∉ {4,8,16}` | §8.4.1 sample table expansion | 14496-12 §8.7.3.3 |
| CNT-2007 | Error | chunk/sample byte range beyond end of file | §8.4.1 sample table expansion | 14496-12 §8.7.5 |
| CNT-2008 | Error | both `stco` and `co64` present | §8.4.1 sample table expansion | 14496-12 §8.7.5 |
| CNT-2009 | Error | `stss` sample number out of range or not increasing | §8.4.1 sample table expansion | 14496-12 §8.6.2 |
| CNT-2010 | Error | `sdtp` length ≠ sample count | §8.4.1 sample table expansion | 14496-12 §8.6.4 |
| CNT-2011 | Warning | `ctts` run total ≠ sample count | §8.4.1 sample table expansion | 14496-12 §8.6.1.3 |
| CNT-2012 | Warning | `cslg` hints inconsistent with `ctts`: compositionToDTSShift `S` < derived shift `D`, or least/greatest delta ≠ min/max `cts_offset` (informative box; CTS unchanged) | §8.4.1 sample table expansion | 14496-12 §8.6.1.4 |
| CNT-2013 | Info | zero-size sample | §8.4.1 sample table expansion | — |
| CNT-2014 | Warning | `stsc`/`stco` describe more samples than `stsz` | §8.4.1 sample table expansion | 14496-12 §8.7.4 |
| CNT-2015 | Error | samples without a chunk | §8.4.1 sample table expansion | 14496-12 §8.7.4 |
| CNT-2016 | Error | sample byte ranges overlap (within or across tracks) | §8.4.1 / §8.4.3 sample table (moov and fragment parts; #1317) | — |
| CNT-2017 | Warning | sample outside any `mdat` payload | §8.4.1 / §8.4.3 sample table (moov and fragment parts; not repeated where `CNT-4021` fires; #1317) | 14496-12 §8.1.1 |
| CNT-2018 | Info | `sdtp` says I-picture but not in `stss` (open GOP) | §8.4.1 sample table expansion | 14496-12 §8.6.4 |
| CNT-2019 | Warning | `stss` present but lists every sample (should be omitted) | §8.4.1 sample table expansion | 14496-12 §8.6.2 |
| CNT-2020 | Error | `sgpd` v0 with unknown grouping type (entry length unknown) | §8.4.1 sample table expansion | 14496-12 §8.9.3 |
| CNT-2021 | Error | `sbgp` index without matching `sgpd` entry | §8.4.1 sample table expansion | 14496-12 §8.9.2 |
| CNT-2022 | Warning | `sbgp` sample total > sample count (fewer is allowed, 14496-12 §8.9.2; #878) | §8.4.1 sample table expansion | 14496-12 §8.9.2 |
| CNT-2030 | Error | 64-bit overflow while summing durations/offsets | §8.4.1 sample table expansion | — |
| CNT-2031 | Error | sample count > 50 000 000, or more samples than the file can hold (constant `stsz.sample_size`: `file_size / size`; fragment samples: `file_size`, #788); table truncated | §8.4.1 sample table expansion | — |
| CNT-2032 | Warning | `{n}` fragment sample(s) of video track `track_ID` have duration 0 and are followed by another sample (first: fragment `f`, sample `i`) | §8.4.1 fragment-part expansion (`append_fragment_samples`) for a `vide` track, once per track: fragment samples whose duration (`trun`, or the `tfhd`/`trex` default) is 0 while a later sample of the track follows; a zero-duration last sample raises nothing (the `CNT-2001` exception); `moov` samples are `CNT-2001` only, a `tfdt` that moves backwards is `CNT-4020` only (#1473) | 14496-12 §8.6.1.2 |
| CNT-2033 | Warning | first presented CTS (`min CTS`) ≠ 0 and no `elst` (presentation starts late; players apply an implicit offset) | §8.4.1 sample table expansion | 14496-12 §8.6.6 |
| CNT-3001 | Error | edit starts beyond media duration | §8.4.2 edit list | 14496-12 §8.6.6 |
| CNT-3002 | Warning | edit exceeds media duration | §8.4.2 edit list | 14496-12 §8.6.6 |
| CNT-3003 | Info | `media_rate ∉ {0,1}` (unsupported by most players) | §8.4.2 edit list | 14496-12 §8.6.6 |
| CNT-3004 | Warning | Σ `segment_duration` ≠ `tkhd.duration` | §8.4.2 edit list | 14496-12 §8.6.6 |
| CNT-3010 | Warning | `elst.media_time` inconsistent with first fragment `tfdt + cts_offset` | §8.4.2 edit list | 23000-19 §7.5.13 |
| CNT-3011 | Info | presentation offset implied without `elst` | §8.4.2 edit list | — |
| CNT-3012 | Warning | multi-segment `elst` in fragmented/CMAF file | §8.4.2 edit list | 23000-19 §7.5.13 |
| CNT-4001 | Warning | `mfhd.sequence_number` not strictly increasing | §8.4.3 fragment timeline | 14496-12 §8.8.5 |
| CNT-4002 | Warning | `tfhd` has both `base-data-offset-present` and `default-base-is-moof` | §8.4.3 fragment timeline | 14496-12 §8.8.7 |
| CNT-4003 | Warning | `trun` has both `first-sample-flags-present` and `sample-flags-present` | §8.4.3 fragment timeline | 14496-12 §8.8.8 |
| CNT-4004 | Warning | `moof` not immediately followed by `mdat` | §8.4.3 fragment timeline | 23000-19 §7.3.2.3 |
| CNT-4005 | Error | no default sample duration/size/flags (neither `tfhd` nor `trex`) while `trun` omits them | §8.4.3 fragment timeline | 14496-12 §8.8.7 |
| CNT-4006 | Info | implicit base data offsets with several `traf`s | §8.4.3 fragment timeline | 14496-12 §8.8.7 |
| CNT-4007 | Warning | first `trun` of a `traf` without `data_offset` and no `base_data_offset` | §8.4.3 fragment timeline | 14496-12 §8.8.8 |
| CNT-4008 | Info | `tfdt` absent; DTS inferred by continuity | §8.4.3 fragment timeline | 14496-12 §8.8.12 |
| CNT-4010 | Error | `tfra` entry does not point at a `moof` / wrong time | §8.4.3 fragment timeline | 14496-12 §8.8.10 |
| CNT-4011 | Error | `mfro.size` ≠ `mfra` size | §8.4.3 fragment timeline | 14496-12 §8.8.11 |
| CNT-4020 | Warning | `tfdt` discontinuity (gap or overlap vs previous fragment) | §8.4.3 fragment timeline step 2.5 ("fragment k" is the 0-based `FragmentInfo.index`; the message also gives `mfhd.sequence_number`, #774) | 14496-12 §8.8.12 |
| CNT-4021 | Error | sample {n} of track {id} at {offset} (+{size}) is in no mdat | §8.4.3 fragment timeline | 14496-12 §8.8.8 |
| CNT-4022 | Info | bytes in `mdat` not referenced by any `trun` | §8.4.3 fragment timeline | — |
| CNT-4030 | Warning | `sidx.referenced_size` ≠ actual bytes | §8.4.3 fragment timeline | 14496-12 §8.16.3 |
| CNT-4031 | Info | `sidx.timescale` ≠ track timescale | §8.4.3 fragment timeline | 14496-12 §8.16.3 |
| CNT-4032 | Warning | `sidx.subsegment_duration` ≠ Σ `trun` durations | §8.4.3 fragment timeline | 14496-12 §8.16.3 |
| CNT-4033 | Info | `sidx.earliest_presentation_time` ≠ first CTS | §8.4.3 fragment timeline | 14496-12 §8.16.3 |
| CNT-4034 | Warning | `starts_with_SAP` but first sample is non-sync | §8.4.3 fragment timeline | 14496-12 §8.16.3 |
| CNT-4035 | Warning | fragment `trun` sample count 0 and not `duration-is-empty` | §8.4.3 fragment timeline | 14496-12 §8.8.8 |
| CNT-4036 | Info | `styp` brands differ between segments of one file | §8.4.3 fragment timeline | 14496-12 §8.16.2 |
| CNT-5001 | Warning | `colr` nclx differs from SPS VUI / AV1 `color_config` | §8.4.6 HdrMetadata | 14496-12 §12.1.5 |
| CNT-5002 | Warning | QuickTime `nclc` colr in non-`qt` file | §8.4.6 HdrMetadata | QTFF |
| CNT-5003 | Info | `mdcv` differs from SEI 137 | §8.4.6 HdrMetadata | ST 2086 |
| CNT-5004 | Info | `clli` differs from SEI 144 | §8.4.6 HdrMetadata | CTA-861.3 |
| CNT-5005 | Error | `av1C` bit depth/chroma ≠ sequence header | §8.4.6 HdrMetadata | AV1-ISOBMFF §2.3 |
| CNT-5006 | Error | `hvcC`/`avcC` profile/bit depth ≠ SPS | §8.4.6 HdrMetadata | 14496-15 |
| CNT-5007 | Warning | `colr` absent on a video track (SDR assumed) | §8.4.6 HdrMetadata | 23000-19 §7.5.3 |
| CNT-5008 | Warning | `transfer_characteristics == 2` (unspecified) with 10-bit BT.2020 content | §8.4.6 HdrMetadata | — |
| CNT-5010 | Warning | DV RPU in bitstream, no `dvcC`/`dvvC` | §8.4.6 HdrMetadata | DV-ISOBMFF |
| CNT-5011 | Warning | `dvcC`/`dvvC` present, no RPU found in probed samples | §8.4.6 HdrMetadata | DV-ISOBMFF |
| CNT-5012 | Info | PQ without static metadata | §8.4.6 HdrMetadata | — |
| CNT-5020 | Warning | `dvcC` used for profile ≥ 8 or `dvvC` for ≤ 7 | §8.4.6 HdrMetadata | DV-ISOBMFF §2.2 |
| CNT-5021 | Warning | `dv_bl_signal_compatibility_id` contradicts `colr` | §8.4.6 HdrMetadata | DV-ISOBMFF §2.2 |
| CNT-5022 | Info | sample entry `dvh1`/`dvhe` (non-cross-compatible) vs `hvc1`+`dvvC` | §8.4.6 step 4: first sample entry `dvh1`/`dvhe`/`dvav`/`dva1`/`dav1` with `dv_bl_signal_compatibility_id ≠ 0` (#770) | DV-ISOBMFF §3 |
| CNT-6001 | Error | `senc` IV size unknown and not inferable | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 §7.2 |
| CNT-6002 | Error | subsample clear+protected ≠ sample size | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 §7.2 |
| CNT-6003 | Error | `tenc` IV size ∉ {0,8,16} | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 §8.2 |
| CNT-6004 | Error | `pssh.DataSize` inconsistent with box size | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 §8.1 |
| CNT-6005 | Warning | `saio` does not point at `senc` sample data | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 §7.1 |
| CNT-6006 | Info | encrypted track with all samples unprotected | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 |
| CNT-6007 | Warning | subsample protects NAL length/header bytes | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 §9 |
| CNT-6008 | Info | `cbcs` with per-sample IV | §8.4.4 CENC map, §8.3.8 decoders | 23000-19 §8.2.2 |
| CNT-6009 | Warning | `pssh` with unknown SystemID | §8.4.4 CENC map, §8.3.8 decoders | — |
| CNT-6010 | Info | PIFF (pre-CENC) encryption boxes | §8.4.4 CENC map, §8.3.8 decoders | PIFF 1.1 |
| CNT-6011 | Info | both PIFF and CENC signalling | §8.4.4 CENC map, §8.3.8 decoders | — |
| CNT-6012 | Warning | encrypted sample entry (`encv`/`enca`) without `sinf`/`frma`/`schm` | §8.4.4 CENC map, §8.3.8 decoders | 14496-12 §8.12 |
| CNT-6013 | Warning | `tenc.default_KID` all zero while `default_isProtected == 1` | §8.4.4 CENC map, §8.3.8 decoders | 23001-7 §8.2 |
| CNT-6014 | Info | `senc` IV size inferred (no `tenc` reachable: fragment-only file; sizes 8, 16, then 0 tried, #794) | §8.3.8 decoders | 23001-7 §7.2 |
| CNT-6015 | Warning | per-sample encryption record missing or truncated (the aux data ends before sample `i`; the sample is reported unprotected, no IV, #808) | §8.4.4 CENC map | 23001-7 §7.2 |
| CNT-8001 | Error | `iinf.entry_count` ≠ number of `infe` | §8.3.6 item decoders, §8.4.5 MIAF checks, WI-4.213 | 14496-12 §8.11.6 |
| CNT-8002 | Error | `iloc` size field ∉ {0,4,8} | §8.3.6 item decoders, §8.4.5 MIAF checks, WI-4.213 | 14496-12 §8.11.3 |
| CNT-8003 | Error | `iloc` extent outside file/`idat` | §8.3.6 item decoders, §8.4.5 MIAF checks, WI-4.213 | 14496-12 §8.11.3 |
| CNT-8004 | Error | `ipma` property index out of range | §8.3.6 item decoders, §8.4.5 MIAF checks, WI-4.213 | 14496-12 §8.11.14.3 |
| CNT-8005 | Error | `iref`/`pitm` references non-existent item | §8.3.6 item decoders, §8.4.5 MIAF checks, WI-4.213 | 14496-12 §8.11.12 |
| CNT-9001 | Error | sample bytes do not split into units cleanly (NAL length exceeds sample, OBU size overrun) | §8.7.4 unit splitting | 14496-15 §5.3.4.2 / AV1-ISOBMFF §2.4 |
| CNT-9002 | Warning | Annex B start codes found inside an `avc1`/`hvc1` sample (muxer bug) | §8.7.4 unit splitting | 14496-15 §4.3 |
| CNT-9003 | Warning | AV1 `OBU_TEMPORAL_DELIMITER` inside a sample | §8.7.4 unit splitting | AV1-ISOBMFF §2.4 |
| CNT-0901 | Warning | libavformat stream ↔ track mismatch (§8.1.4): `item` differs (codec type / extradata / frame count); never raised for `vpcC` | §8.1.4 track ↔ stream matching, §8.7.3 | — |
| CNT-0902 | Info | track matched by order fallback | §8.1.4 track ↔ stream matching, §8.7.3 | — |
| CNT-0903 | Info | libavformat stream with no container track | §8.1.4 track ↔ stream matching, §8.7.3 | — |
| CNT-0904 | Info | packets of a stream could not be mapped to container samples by position or DTS (`sample_index = -1`) | §8.1.4 track ↔ stream matching, §8.7.3 | — |
| CNT-7001 | Warning | `default-base-is-moof`/`tfdt` used but no `iso5`+/`cmfc`/`dash`/`msdh` brand declares them | §8.4.5 brand checks | 14496-12 Annex E |
| CNT-7002 | Warning | `mp42` file: `mp4a`/`mp4v` sample entry without `esds` | §8.4.5 brand checks | 14496-14 §5 |
| CNT-7003 | Error | `avc1`/`avc2` sample entry with `numOfSequenceParameterSets == 0` | §8.4.5 brand checks | 14496-15 §5.3.4 |
| CNT-7004 | Warning | SPS/PPS NAL unit inside an `avc1` sample (parameter sets must be out of band) | §8.4.5 brand checks (Deep) | 14496-15 §5.3.4 |
| CNT-7005 | Error | `hvc1` sample entry whose `hvcC` arrays lack VPS, SPS or PPS | §8.4.5 brand checks | 14496-15 §8.4.1 |
| CNT-7006 | Info | `hvc1` sample entry with `array_completeness == 0` | §8.4.5 brand checks | 14496-15 §8.3.3 |
| CNT-7007 | Error | `av1C.configOBUs` does not contain exactly one `OBU_SEQUENCE_HEADER` | §8.4.5 brand checks | AV1-ISOBMFF §2.3.4 |
| CNT-7008 | Warning | sample `i` contains an `OBU_TEMPORAL_DELIMITER` (SHOULD be omitted) | §8.4.5 brand checks (Deep) | AV1-ISOBMFF §2.4 |
| CNT-7009 | Error | OBU `k` (type `t`) of sample `i` has `obu_has_size_field == 0` before any frame-data OBU (types 3, 4, 6, 7), so it swallows the frame (#804) | §8.4.5 brand checks (Deep) | AV1-ISOBMFF §2.4 |
| CNT-7010 | Error | `cmfc` file with `N` `trak` boxes (exactly one required) | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7011 | Error | `cmfc` file without `mvex`/`trex` | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7012 | Info | `cmfc` file with `mvhd.duration ≠ 0` and no `mehd` | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7013 | Error | `cmfc` file whose `stbl` tables are not empty (`box.entry_count == N`) | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7014 | Error | `cmfc` `moof` `k` with `N` `traf` boxes (exactly one required) | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7015 | Warning | `cmfc` `tfhd` of fragment `k` without `default-base-is-moof` | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7016 | Error | `cmfc` `traf` of fragment `k` without `tfdt` | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7017 | Info | `cmfc` file with `sdtp`/`stss` (not used by CMAF) | §8.4.5 brand checks | 23000-19 §7.3.2 |
| CNT-7018 | Warning | `cmfc` video sample entry without `colr` | §8.4.5 brand checks | 23000-19 §7.5.3 |
| CNT-7019 | Info | `cmfc` video sample entry without `btrt` | §8.4.5 brand checks | 23000-19 §7.5 |
| CNT-7020 | Warning | `cmf2` file with `elst.media_time > 0` (negative composition offsets expected instead) | §8.4.5 brand checks | 23000-19 §7.7 |
| CNT-7021 | Info | `cmf2` file with `cslg` | §8.4.5 brand checks | 23000-19 §7.7 |
| CNT-7022 | Info | `cmf2` file with in-band parameter-set entries (`avc3`/`hev1`) | §8.4.5 brand checks | 23000-19 §7.7 |
| CNT-7023 | Error | `cmfs` segment without a leading `styp` | §8.4.5 brand checks | 23000-19 §7.3.3 |
| CNT-7024 | Warning | `sidx` not at the segment start, or `cmfl` chunk with more than one `moof` | §8.4.5 brand checks | 23000-19 §7.3.3 |
| CNT-7025 | Warning | `emsg`/`prft` after the `moof` of a CMAF chunk | §8.4.5 brand checks | 23000-19 §7.3.3 |
| CNT-7030 | Error | `dash` brand but no `mvex`, or `stsz.sample_count > 0` (self-initialising segment expected) | §8.4.5 brand checks | 23009-1 §6 |
| CNT-7031 | Error | `msix` brand without `sidx` | §8.4.5 brand checks | 23009-1 §6.3.4 |
| CNT-7032 | Warning | `msix` file: `moof` at offset `o` not referenced by any `sidx` | §8.4.5 brand checks | 23009-1 §6.3.4 |
| CNT-7033 | Info | `lmsg` brand on a segment that is not the last | §8.4.5 brand checks | 23009-1 §6.3.4 |
| CNT-7040 | Error | HLS fMP4 segment without `tfdt` | §8.4.5 brand checks | HLS Authoring Specification for Apple Devices |
| CNT-7041 | Warning | HLS context with `hev1`/`avc3` sample entry (Apple requires `hvc1`/`avc1`) | §8.4.5 brand checks | HLS Authoring Specification for Apple Devices |
| CNT-7050 | Info | iTunes brand (`M4A `/`M4V `/`M4P `/`M4B `) without `ilst` | §8.4.5 brand checks | — |
| CNT-8010 | Error | `mif1` file: `meta` lacks required child `box` (`hdlr == pict`, `pitm`, `iinf`, `iloc`, `iprp`) | §8.4.5 MIAF/HEIF checks | 23008-12 §10 |
| CNT-8011 | Error | MIAF image item `item_ID` without `ispe` | §8.4.5 MIAF/HEIF checks, WI-4.213 | 23000-22 §7.3.6 |
| CNT-8012 | Error | MIAF primary item `item_ID` without `pixi` | §8.4.5 MIAF/HEIF checks, WI-4.213 | 23000-22 §7.3.6 |
| CNT-8013 | Warning | transformative properties not in the order `clap`, `irot`, `imir` for item `item_ID` | §8.4.5 MIAF/HEIF checks | 23000-22 §7.3.6 |
| CNT-8014 | Info | MIAF image item `item_ID` without `colr` | §8.4.5 MIAF/HEIF checks | 23000-22 §7.3.6 |
| CNT-IVF-0001 | Info | IVF `header_size` is `N` (≠ 32); first frame taken at offset `max(N, 32)` | §8.6.2 IVF reader | libvpx `ivfdec.c` |
| CNT-IVF-0002 | Info | IVF header `frame_count` `N` differs from the walked count `M` | §8.6.2 IVF reader | libvpx `ivfdec.c` |
| CNT-IVF-0003 | Warning | last IVF frame truncated: `frame_size` `N` exceeds EOF by `M` bytes (clamped); or only `K` of the 12 frame-header bytes remain (no frame kept, walk ends) | §8.6.2 IVF reader | — |
| CNT-ESB-0001 | Warning | `N` bytes of garbage before the first start code / after the last NAL unit | §8.6.3 Annex B splitter | H.264 clause B.1.1 |
| CNT-ESB-0002 | Info | more than 8 `trailing_zero_8bits` after NAL unit `n` | §8.6.3 Annex B splitter | H.264 clause B.1.2 |
| CNT-ESB-0003 | Warning | empty NAL unit after start code at offset `o` | §8.6.3 Annex B splitter | H.264 clause B.1.2 |
| CNT-ESB-0004 | Info | 3-byte start code before SPS/PPS/VPS/AUD/first NAL of an access unit (`zero_byte` required) | §8.6.3 Annex B splitter | H.264 clause B.1.2, H.265 clause B.1.2 |
| CNT-ESB-0005 | Error | `forbidden_zero_bit` set in NAL header at offset `o` (false start code or corruption) | §8.6.3 Annex B splitter | H.264 §7.4.1 |
| CNT-OBU-0001 | Error | OBU at offset `o` has `obu_has_size_field == 0` outside Annex B framing (undecodable); open fails with `OVT_E_UNSUPPORTED` | §8.6.4 OBU detection | AV1 §5.3.1 |
| CNT-OBU-0002 | Info | both Section 5 and Annex B framings parse; `framing` chosen by the first-byte rule | §8.6.4 OBU detection | AV1 §5.2, Annex B |
| CNT-OBU-0003 | Warning | length at offset `o` exceeds the bytes left in the file or enclosing unit; unit clamped to `N` bytes | §8.6.4 OBU walk, WI-1.227 | AV1 §5.3, Annex B |
| CNT-OBU-0004 | Error | OBU header, `leb128` or length at offset `o` is malformed (incl. `obu_length` 0); the OBU or the rest of its enclosing unit is skipped | §8.6.4 OBU walk, WI-1.227 | AV1 §4.10.5, §5.3.2 |
| CNT-Y4M-0001 | Info | Y4M header with an absent or zero `F` tag (either term 0); 25:1 assumed and `rate_assumed` set | §8.6.5 Y4M reader; WI-3.322 `raw_frames` | yuv4mpeg(5) |
| CNT-Y4M-0002 | Error | Y4M `C` tag `value` unknown; open fails with `OVT_E_UNSUPPORTED` | §8.6.5 Y4M reader | yuv4mpeg(5), FFmpeg `yuv4mpegdec.c` |
| CNT-Y4M-0003 | Error | `FRAME` magic missing at offset `o` (frame `i`); walk stopped | §8.6.5 Y4M reader | yuv4mpeg(5) |
| CNT-RAW-0001 | Warning | `N` trailing bytes do not form a whole frame (ignored) | §8.6.6 raw YUV | — |
| CNT-RAW-0002 | Error | raw format undetermined; `N` candidates (`list`) — supply `--raw-format` or a sidecar (CLI exit 2) | §8.6.6 raw YUV step 5 | — |
| CNT-RAW-0003 | Warning | `N` samples above 2^bd−1 clamped to the declared bit depth; check the pix_fmt (P010 vs `yuv420p10le`?) — one per input per run | WI-3.322 `raw_frames` (planar and gray input at 9–15 bits is clamped after the endian swap and the count carried as `clamped_samples`); emitted by the metrics host, WI-3.321b (PR #1393 review) | — |
| CNT-RAW-0004 | Info | headerless raw input states no frame rate; 25:1 assumed (§12.1.5) and `rate_assumed` set | WI-3.322 `raw_frames` (a `--raw-format` or sidecar without `fps`); emitted by the metrics host, WI-3.321b, which picks `CNT-Y4M-0001` or `CNT-RAW-0004` by the input kind it adds to `FrameSourceInfo` (Reviewer D, PR #1393 comment 7996661784) | — |
| CNT-DASH-0001 | Info | dynamic MPD snapshotted at parse time | WI-4.208 MPD parser | 23009-1 §5.3.1.2 |
| CNT-DASH-0002 | Info | `xlink` reference on `element` ignored | WI-4.208 MPD parser | 23009-1 §5.5 |
| CNT-DASH-0003 | Info | `SegmentBase` of representation `id` not resolved (no `sidx` resolver); one whole-resource segment assumed | WI-4.208 MPD parser | 23009-1 §5.3.9.2 |
| CNT-DASH-0004 | Warning | open-ended `SegmentTimeline` (`r = −1`) without a period duration; timeline truncated | WI-4.208 MPD parser | 23009-1 §5.3.9.6 |
| CNT-DASH-0005 | Error | unknown template identifier `$name$` in `SegmentTemplate` of representation `id` | WI-4.208 MPD parser | 23009-1 §5.3.9.4.4 |
| CNT-DASH-0006 | Error | representation `id` has no segment information; skipped | WI-4.208 MPD parser | 23009-1 §5.3.9 |
| CNT-DASH-0007 | Warning | invalid value `v` for attribute `name` on `element`; default used | WI-4.208 MPD parser | 23009-1 §5.3 |
| CNT-DASH-0008 | Warning | `SegmentURL` count `N` differs from the `SegmentTimeline` count `M` for representation `id` | WI-4.208 MPD parser | 23009-1 §5.3.9.3 |
| CNT-DASH-0009 | Fatal | not a well-formed MPD (`detail`); open fails with `OVT_E_CORRUPT` | WI-4.208 MPD parser | 23009-1 §5.3.1 |
| CNT-HLS-0001 | Fatal | not an HLS playlist (no `#EXTM3U`); open fails with `OVT_E_CORRUPT` | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.3.1.1 |
| CNT-HLS-0002 | Error | malformed tag or attribute list at line `n` | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.2 |
| CNT-HLS-0003 | Warning | invalid value `v` for attribute `name` on `tag`; default used | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.2 |
| CNT-HLS-0004 | Error | `#EXT-X-BYTERANGE` without `@offset` after a different resource | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.3.2.2 |
| CNT-HLS-0005 | Warning | segment cap `N` reached; segment list truncated | WI-4.209 M3U8 parser (#416) | — |
| CNT-HLS-0006 | Error | URI without a preceding `#EXTINF` (or a tag without its URI) | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.3.2.1 |
| CNT-HLS-0007 | Info | live playlist (no `#EXT-X-ENDLIST`) snapshotted at parse time | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.3.3.4 |
| CNT-HLS-0008 | Info | encrypted segments listed (`#EXT-X-KEY`); never decrypted | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.3.2.4 |
| CNT-HLS-0009 | Error | master and media playlist tags mixed | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.1 |
| CNT-HLS-0010 | Warning | `#EXTINF` duration above `#EXT-X-TARGETDURATION` | WI-4.209 M3U8 parser (#416) | RFC 8216 §4.3.3.1 |
| CNT-EBML-0001 | Error | invalid EBML variable-size integer at offset `o` (length marker > 8 bytes or reserved all-ones id) | §8.6.7 EBML reader, WI-4.201 | RFC 8794 §4 |
| CNT-EBML-0002 | Warning | unknown-size element `id` outside `Segment`/`Cluster` | §8.6.7 EBML reader, WI-4.201 | RFC 8794 §6.2, RFC 9559 |
| CNT-EBML-0003 | Error | element `id` extends past its parent / EOF, or lace sizes exceed the Block (truncated) | §8.6.7 EBML reader, WI-4.201; lacing, WI-4.202b | RFC 8794 §6 |
| CNT-EBML-0004 | Warning | `CRC-32` element mismatch in master `id` | §8.6.7 EBML reader, WI-4.201 | RFC 8794 §11.3.1 |
| CNT-EBML-0005 | Info | element id `0x…` not in the Matroska schema (shown as hex) | §8.6.7 EBML reader, WI-4.200 | RFC 9559 |
| CNT-EBML-0006 | Warning | value of element `id` has size `n`, invalid for type `t` (the element stays opaque: `payload_span`, no `Field`) | §8.6.7 EBML reader, WI-4.202 (#1213) | RFC 8794 §7 |
| CNT-EBML-0007 | Warning | EBML walk stopped at the `{depth\|node}` bound (`limit`) (analogue of CNT-0105/CNT-0111; `WalkResult.bound_hit` set) | §8.6.7 EBML reader, WI-4.202 (#1213) | — |
| CNT-EBML-0008 | Warning | mandatory element `name` missing in `parent` (`min_occurs ≥ 1` per `EbmlElementDef`) | §8.6.7 Matroska model, WI-4.202 (#1213) | RFC 8794 §11.1 |
| CNT-TS-1001 | Error | TS_sync_loss: `N` consecutive packets without `0x47` at offset `o` | §8.6.7 TS packet sync, WI-4.204 | TR 101 290 §5.2.1 (1.1) |
| CNT-TS-1002 | Error | Sync_byte_error at packet `k` | §8.6.7 TS packet sync, WI-4.204 | TR 101 290 §5.2.1 (1.2) |
| CNT-TS-1003 | Error | PAT_error_2: PID 0 absent for > 0.5 s / `table_id ≠ 0x00` / scrambled | §8.6.7 PSI parsing, WI-4.205 | TR 101 290 §5.2.1 (1.3) |
| CNT-TS-1005 | Error | PMT_error_2: PMT PID absent for > 0.5 s / scrambled | §8.6.7 PSI parsing, WI-4.205 | TR 101 290 §5.2.1 (1.5) |
| CNT-TS-1006 | Warning | Continuity_count_error on PID `pid` at packet `k` (`expected`/`got`) | §8.6.7 TS packets, WI-4.204 | TR 101 290 §5.2.1 (1.4) |
| CNT-TS-1007 | Warning | PID_error: PID `pid` referenced by PMT but no packets for `T` s (WI-4.205: no packet in the whole file; the timer form arrives with WI-4.207, #434) | §8.6.7 PSI parsing, WI-4.205 | TR 101 290 §5.2.1 (1.6) |
| CNT-TS-2001 | Warning | Transport_error: `transport_error_indicator` set at packet `k` | §8.6.7 TS packets, WI-4.204 | TR 101 290 §5.2.2 (2.1) |
| CNT-TS-2002 | Error | CRC_error in `table` section on PID `pid` | §8.6.7 PSI parsing, WI-4.205 | TR 101 290 §5.2.2 (2.2) |
| CNT-TS-2003 | Warning | PCR_repetition_error: `D` ms between PCRs on PID `pid` (> 40 ms) | §8.6.7 timing table, WI-4.206 | TR 101 290 §5.2.2 (2.3a) |
| CNT-TS-2004 | Warning | PCR_discontinuity_indicator_error: PCR jump `D` ms without `discontinuity_indicator` on PID `pid` | §8.6.7 timing table, WI-4.206 | TR 101 290 §5.2.2 (2.3b) |
| CNT-TS-2005 | Info | PCR_accuracy_error: `D` ns deviation on PID `pid` (> ±500 ns) | §8.6.7 timing table, WI-4.206 | TR 101 290 §5.2.2 (2.4) |
| CNT-TS-2006 | Warning | PTS_error: `D` ms between PTS on PID `pid` (> 700 ms) | §8.6.7 PES reassembly, WI-4.206 | TR 101 290 §5.2.2 (2.5) |
| CNT-TS-2007 | Warning | CAT_error: scrambled packets present but no CAT (PID 1) (WI-4.205: no valid CAT section in the whole file, or PID 1 with a `table_id` other than `0x01`; the 0.5 s form arrives with WI-4.207, #434) | §8.6.7 PSI parsing, WI-4.205 | TR 101 290 §5.2.2 (2.6) |
**Out of scope for phase 1:** ETSI TR 101 290 (MPEG-TS priority 1–2 checks, `CNT-TS-*`) and EBML (`CNT-EBML-*`) are phase-4 codes (§8.6.7, WI-4.200–WI-4.207); priority 3 checks are not implemented.

**Validation driver:** `ovt::container::isobmff::validate(ParsedMovie&, ValidationLevel {Quick, Standard, Deep}, ovt::jobs::Cancel&)` (`ovt probe --validate --validate-level <quick|standard|deep>`, chapter 12 §12.2.2): `Quick` = walk-time diagnostics only (always on); `Standard` = + sample table, edit list, fragment, brand checks without reading sample bytes (default for `ovt_container_open`); `Deep` = + sample-byte checks (unit split of first 8 sync samples per track, HDR probe, CMAF sample constraints) — run as a job.

---

## 8.6 Other formats

### 8.6.1 Format sniffing (`format_sniff.cpp`)

`ovt::container::Format sniff(RandomAccessFile&)` reads the first 64 KiB and decides in this order (first match wins):

1. bytes 0..3 == `"DKIF"` → `ivf`.
2. bytes 0..9 == `"YUV4MPEG2 "` → `y4m`.
3. bytes 4..7 ∈ {`ftyp`, `styp`, `moov`, `moof`, `mdat`, `free`, `skip`, `wide`, `uuid`, `sidx`, `pdin`, `emsg`, `prft`} and (u32 at 0 ≥ 8 or == 0 or == 1) → `isobmff`.
4. bytes 0..3 == `1A 45 DF A3` (EBML header) → `ebml`.
5. byte 0 == `0x47` and byte 188 == `0x47` and byte 376 == `0x47` (or stride 192/204) → `mpegts`.
6. bytes 0..3 == `06 0E 2B 34` (MXF KLV key start; run-in up to 64 KiB allowed) → `mxf`.
7. starts with `#EXTM3U` → `hls`; starts with `<?xml` or `<MPD` containing `<MPD` within 4 KiB → `dash`.
8. Annex B test: `00 00 01` or `00 00 00 01` at offset 0 (after ≤ 64 leading zero bytes) → `annexb`; codec guessed from the first NAL header: H.264 if `(b0 & 0x80) == 0` and `nal_unit_type (b0 & 0x1F) ∈ {7, 9, 6, 5, 1}` and the HEVC interpretation fails; HEVC if `(b0 & 0x80) == 0`, `((b0 >> 1) & 0x3F) ∈ {32, 33, 34, 35, 39, 19, 20, 21}` and the second header byte satisfies `(b1 & 0x07) != 0` (`nuh_temporal_id_plus1 ≥ 1`; `nuh_layer_id` = `((b0 & 1) << 5) | (b1 >> 3)` is normally 0); when both interpretations are plausible the sniffer reports the codec guess `Ambiguous` next to `annexb` (the result carries a heuristic guess `H264` / `H265` / `Ambiguous`); the stream reader resolves `Ambiguous` by parsing the first parameter set with both syntax parsers (chapter 7) and picking the one without `ParseError`, once those parsers are available.
9. AV1 OBU test (§8.6.4 heuristic) → `obu`.
10. File extension hint (`.yuv`, `.raw`, `.rgb`) → `raw`.
11. else `unknown` → `ovt_container_open` returns `OVT_E_UNSUPPORTED`.

Extension hints never override content sniffing except for `raw`.

### 8.6.2 IVF

Source of truth: libvpx `ivfdec.c`/`ivfenc.c` (https://chromium.googlesource.com/webm/libvpx/+/refs/heads/main/ivfenc.c) and libaom `common/ivfdec.c`. All integers little-endian.

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 4 | `signature` | `"DKIF"` |
| 4 | 2 | `version` | 0 |
| 6 | 2 | `header_size` | 32; if > 32 use it as the first frame offset; if < 32 the field is ignored and the first frame is taken at offset 32 as libvpx does (both cases `CNT-IVF-0001` Info) |
| 8 | 4 | `fourcc` | `VP80`, `VP90`, `AV01`, (`H264` seen in the wild) |
| 12 | 2 | `width` | |
| 14 | 2 | `height` | |
| 16 | 4 | `timebase_denominator` | frame rate numerator in libvpx naming ("rate") |
| 20 | 4 | `timebase_numerator` | ("scale") |
| 24 | 4 | `frame_count` | often 0 or wrong; **never trusted** — frames are counted by walking (`CNT-IVF-0002` Info when it differs) |
| 28 | 4 | `unused` | |

Frame header (12 bytes) at each frame: `frame_size u32le`, `timestamp u64le` (in `timebase_numerator/timebase_denominator` units), then `frame_size` bytes of payload = one AV1 **temporal unit** (OBUs in Section 5 low-overhead format, each with `obu_has_size_field` normally 1) or one VP9 superframe.

Tree: root `BoxNode{fourcc:"IVF "}` with fields above; one child per frame `BoxNode{fourcc:"FRM ", file_span, fields: frame_size, timestamp}` (lazy: the children list is materialised in windows of 4096 frames via `ovt_container_expand`). `TrackInfo`: `track_id 1`, `timescale = timebase_denominator / g` and frame timestamps are multiplied by `timebase_numerator / g` with `g = gcd(numerator, denominator)` (a frame timestamp `t` is `t × scale / rate` seconds; libvpx writes `scale ≠ 1` for e.g. 30000/1001), `duration = (last timestamp + 1) × scale/g`, `codec` from fourcc. `SampleTable`: `dts = timestamp × scale/g` (IVF timestamps are PTS of the temporal unit; for AV1 with hidden frames the temporal unit's shown frame), `offset = frame_payload_offset`, `size = frame_size`, `is_sync` = temporal unit begins with a key frame (determined by the syntax module on the first frame header; lazily for the rest). Truncated last frame (`frame_size` exceeds EOF) → `CNT-IVF-0003` Warning, frame kept with clamped size.

### 8.6.3 Annex B byte streams (H.264 Annex B, H.265 Annex B)

Spec: ITU-T H.264 Annex B (clauses B.1–B.2), H.265 Annex B (clauses B.1–B.2). Terminology: `leading_zero_8bits`, `zero_byte`, `start_code_prefix_one_3bytes` (`00 00 01`), `trailing_zero_8bits`. The reader carries the single §8.5 `TrackInfo` (`index 0`, `track_id 1`, `handler Video`, `codec` = `annexb_codec`, `timescale 0`, `duration 0`, `sample_count 0`, no `codec_string`) in `ContainerTree.tracks` and through `track_info()` (#1554, WI-1.240c).

**Scan algorithm** `annexb_split(RandomAccessFile&, callback(UnitSpan))`, streaming over 1 MiB windows with a 4-byte carry:

1. `pos = 0`. Skip `leading_zero_8bits`: advance while byte == `0x00` — but remember `zero_run_start`.
2. Find the first `00 00 01` at or after `pos` (SIMD-friendly: search for `0x01` whose two predecessors are `0x00`). If none → if any non-zero bytes remain after `pos` emit `CNT-ESB-0001` (Warning, "N bytes of garbage before first start code / at end") and stop.
3. The start code occupies `[sc, sc+3)`. If `sc ≥ 1` and byte `sc−1 == 0x00`, the `zero_byte` is at `sc−1` and the 4-byte form `00 00 00 01` is recorded (`prefix_span = [sc−1, sc+3)`); further preceding zeros are `leading_zero_8bits` of this NAL / `trailing_zero_8bits` of the previous one (both legal; recorded as `prefix_span` extension only when they immediately precede a 4-byte code? No: **rule**: `prefix_span` covers exactly `zero_byte? + 3-byte start code`; extra zero bytes are attributed to the previous NAL's `trailing_zero_8bits` and recorded as Info `CNT-ESB-0002` in `ContainerTree.diagnostics` (with the unit index in the message; `Unit` has no diagnostics member in chapter 06) only when more than 8 of them occur — common in padded streams).
4. `nal_start = sc + 3`. Find the next occurrence of `00 00 00` or `00 00 01` at or after `nal_start` (H.264 clause B.1.2: the NAL ends before the next `00 00 00`, `00 00 01`, or EOF; `00 00 02` cannot occur in a NAL (EPB guarantees), `00 00 03` is an EPB and MUST NOT be treated as a boundary). `nal_end` = that position (or EOF).
5. Strip `trailing_zero_8bits`: while `nal_end > nal_start` and byte `nal_end−1 == 0x00`, decrement `nal_end`. (The last byte of a NAL is the RBSP stop bit byte or a `cabac_zero_word` `0x0000` which is EPB-escaped to `00 00 03`; so a NAL never legitimately ends in `0x00` — H.264 §7.4.1.) If the NAL becomes empty → `CNT-ESB-0003` (Warning, "empty NAL unit after start code at offset"); the empty NAL is **not** emitted as a unit (it has no header byte), and unit indices count emitted units only.
6. Emit `UnitSpan{prefix_span, file_span = [nal_start, nal_end), start_code_bytes = 3 or 4}`. Check the `zero_byte` rule: H.264 clause B.1.2 / H.265 clause B.1.2 — a `zero_byte` (4-byte code) MUST precede SPS, PPS (and VPS), AUD, and the first NAL of an access unit; the splitter raises `CNT-ESB-0004` (Info; decoders accept it) for a 3-byte code before SPS/PPS/VPS/AUD only — the first-NAL-of-an-access-unit case needs slice-header parsing and is left to the index module (chapter 7). `CNT-ESB-0002` counts the zero bytes between a NAL's last non-zero byte and the following `zero_byte`/start code (or EOF) and is raised once per NAL when they exceed 8, including after the last NAL; non-zero bytes between a `00 00 00` boundary and the next start code are `CNT-ESB-0001`.
7. `pos = nal_end`; go to 2.

The forbidden_zero_bit of each NAL header MUST be 0, else `CNT-ESB-0005` (Error, "forbidden_zero_bit set — likely false start code or corruption"). Access-unit grouping (which NALs form one frame) is done by the `index` module (chapter 7), not here; the container layer gives `Unit.file_span`/`prefix_span` and `sample_index = unit index` (one "sample" = one NAL in Annex B). `TrackInfo`: one track, `timescale 90000`, `duration` unknown (−1) until the index is built; `codec` from sniffing.

### 8.6.4 Raw AV1 OBU streams: Section 5 low-overhead vs Annex B

Spec: AV1 Bitstream & Decoding Process v1.0.0 Errata 1, §5.2 (OBU syntax), §5.3.1 (`leb128`), Annex B (length-delimited bitstream format: `temporal_unit_size`, `frame_unit_size`, `obu_length`). The reader carries the single §8.5 `TrackInfo` (`index 0`, `track_id 1`, `handler Video`, `codec AV1`, `timescale 0`, no `codec_string`) in `ContainerTree.tracks` and through `track_info()` (#1554, WI-1.240c). The walk's findings (`CNT-OBU-0001` on a later OBU, `CNT-OBU-0003`, `CNT-OBU-0004`) reach users through `ovt_container_validate` (chapter 12 §12.3.7, WI-1.224g, #1485), not at open: the walk is linear in file size (about 0.3 s/GB warm) and open stays on the 64 KiB detection window.

**Detection heuristic** `obu_detect(span first_64k) → {Section5, AnnexB, NotAv1}`:

1. **Section 5 attempt.** `pos = 0`; for up to 3 OBUs: read `obu_header` byte `b`: require `forbidden_bit = (b >> 7) == 0`, `obu_type = (b >> 3) & 0xF ∈ {1 SEQUENCE_HEADER, 2 TEMPORAL_DELIMITER, 3 FRAME_HEADER, 4 TILE_GROUP, 5 METADATA, 6 FRAME, 7 REDUNDANT_FRAME_HEADER, 8 TILE_LIST, 15 PADDING}`, `obu_has_size_field = (b >> 1) & 1 == 1` (a raw Section 5 stream without size fields is undecodable without framing, so has_size_field MUST be 1; when the header is otherwise valid but has_size_field is 0 and the Annex B attempt below also fails, the file is rejected with `CNT-OBU-0001` (Error) and `OVT_E_UNSUPPORTED`, FR-CNT-012), `reserved_1bit == 0`; if `obu_extension_flag = (b >> 2) & 1` read the extension byte; read `obu_size = leb128()` (≤ 8 bytes, value < 2^32); require `pos + header + obu_size ≤ 64 KiB window or ≤ file size`. The **first** OBU MUST be `TEMPORAL_DELIMITER` (size 0) or `SEQUENCE_HEADER`. If all 3 OBUs (or fewer when the file ends) pass → `Section5`.
2. **Annex B attempt.** `pos = 0`; `temporal_unit_size = leb128()` with `1 ≤ tus ≤ file_size − pos`; inside: `frame_unit_size = leb128()` with `1 ≤ fus ≤ tus`; inside: `obu_length = leb128()` with `1 ≤ ol ≤ fus` (an `obu_length` of 0 is `CNT-OBU-0004`); the OBU header at that point MUST pass the header checks of step 1 **except** that `obu_has_size_field` MAY be 0 (typical) or 1 (then `obu_size` must equal `obu_length − header_bytes − leb128 bytes`); first OBU MUST be `TEMPORAL_DELIMITER` or `SEQUENCE_HEADER`. Repeat for the second temporal unit if present. Pass → `AnnexB`.
3. Neither → `NotAv1`. If **both** pass (possible for tiny crafted files), prefer `Section5` when byte 0 == `0x12` and byte 1 == `0x00` (`OBU_TEMPORAL_DELIMITER` with `has_size_field`), else `AnnexB`; emit `CNT-OBU-0002` Info.

**Tree:** `obu` root with `format` field = `"section5"` / `"annexb"`; children per temporal unit: `BoxNode{fourcc:"TU  ", fields: temporal_unit_size (Annex B) or derived size}`, under it `FU  ` (Annex B only) and `OBU ` nodes with fields `obu_forbidden_bit`, `obu_type` (+ enum name), `obu_extension_flag`, `obu_has_size_field`, `obu_reserved_1bit`, `[temporal_id, spatial_id, extension_header_reserved_3bits]`, `obu_size` / `obu_length`. Payload parsing belongs to the syntax module. Units handed to plugins: for Annex B files the splitter **re-frames** each OBU into Section 5 form (sets `obu_has_size_field = 1` and inserts the `leb128` size) into a scratch buffer — `Unit.file_span` still points at the original bytes and `Unit.prefix_span` covers the `obu_length` leb128; `ovt_stream_unit_bytes.out_raw` returns the re-framed bytes (documented in §8.8).

### 8.6.5 Y4M (YUV4MPEG2)

Spec: the `yuv4mpeg` man page (mjpegtools) and FFmpeg `libavformat/yuv4mpegdec.c` for the extended `C` tags. Header: `"YUV4MPEG2"` followed by space-separated tags, terminated by `0x0A`. Each frame: `"FRAME"` + optional space-separated frame tags + `0x0A` + planes (Y then U then V, no padding, rows top-down).

| Tag | Meaning | Values |
|---|---|---|
| `W<n>` | width | required |
| `H<n>` | height | required |
| `F<num>:<den>` | frame rate | e.g. `F30000:1001`; absent, or either term 0 → 25:1 with `CNT-Y4M-0001` Info and `rate_assumed` set (a zero term says no more than a missing `F`; an unknown rate would leave §9.3.4 pairing with nothing to work from) |
| `I<c>` | interlacing | `p` progressive, `t` top-field-first, `b` bottom-field-first, `m` mixed, `?` unknown |
| `A<num>:<den>` | pixel aspect ratio | `0:0` unknown |
| `C<cs>` | colour space (table below) | absent → `420jpeg` |
| `X<key>=<value>` | comment/extension | `XYSCSS=`, `XCOLORRANGE=FULL|LIMITED` (FFmpeg) |

`C` tag → chroma format / bit depth / siting:

| `C` value | chroma_format | bit depth | chroma siting (`ovt_ColorDescription.chroma_siting`) |
|---|---|---|---|
| `420jpeg`, `420` | 4:2:0 | 8 | 2 (center) |
| `420mpeg2` | 4:2:0 | 8 | 1 (left) |
| `420paldv` | 4:2:0 | 8 | 3 (top-left, co-sited) |
| `422` | 4:2:2 | 8 | 1 |
| `444` | 4:4:4 | 8 | 0 |
| `444alpha` | 4:4:4 + alpha plane | 8 | 0 |
| `mono` | 4:0:0 | 8 | 0 |
| `420p10`, `422p10`, `444p10` | as named | 10 (little-endian 16-bit samples) | 0 |
| `420p12`, `422p12`, `444p12` | as named | 12 | 0 |
| `420p14`, `422p14`, `444p14` | as named | 14 | 0 |
| `420p16`, `422p16`, `444p16` | as named | 16 | 0 |
| `mono10`, `mono12`, `mono16` (`mono14` OVT-native: accepted by the reader, not written by FFmpeg 7.x `yuv4mpegenc`) | 4:0:0 | as named | 0 |
| `411` | 4:1:1 | 8 | — (rare; supported) |
| anything else | — | — | `CNT-Y4M-0002` Error, open fails with `OVT_E_UNSUPPORTED` |

Frame size in bytes = `Σ planes (plane_w × plane_h × bytes_per_sample)`; the reader walks `FRAME` markers (verifying the 5-byte magic each time → `CNT-Y4M-0003` Error on mismatch, stop) and builds a `SampleTable` with `dts = i`, `timescale = F.num`, `duration = F.den`, `offset` at the first plane byte, `size` = frame size, all sync. `TrackInfo.codec = Unknown` and a `RawVideoFormat` table (below) is attached. Tree: root `Y4M ` with one field per tag, lazy `FRAME` children (fields: frame tags).

### 8.6.6 Raw YUV with sidecar or explicit format

Schema: `RawVideoFormat` — chapter 06 §6.4 (`color` is the `ovt_ColorDescription` struct image).

**Pixel-format string grammar** (FFmpeg `pix_fmt` names; EBNF):

```
pix_fmt     := planar_yuv | semi_planar | gray | rgb ;
planar_yuv  := "yuv" ("400"|"420"|"422"|"444"|"411"|"440") "p" [bits] [endian] ;
bits        := "9" | "10" | "12" | "14" | "16" ;        (* absent = 8 *)
endian      := "le" | "be" ;                            (* required when bits present *)
semi_planar := "nv12" | "nv21" | "nv16" | "nv24" | "p010" [endian] | "p012" [endian] | "p016" [endian] | "p210" [endian] | "p410" [endian] ;
gray        := "gray" [bits] [endian] ;                 (* gray, gray10le, gray12le, gray16le *)
rgb         := "rgb24" | "bgr24" | "rgb48" endian | "gbrp" [bits] [endian] ;
```

Examples: `yuv420p`, `yuv420p10le`, `yuv422p10le`, `yuv444p12le`, `gray10le`, `nv12`, `p010le`. `frame_bytes` for `yuvXYZp` with `bits`: `bps = bits ≤ 8 ? 1 : 2`; `cw = ceil(w / sx)`, `ch = ceil(h / sy)` with `(sx,sy)` = 420 → (2,2), 422 → (2,1), 444 → (1,1), 411 → (4,1), 440 → (1,2), 400 → no chroma; `frame_bytes = bps × (w·h + 2·cw·ch)`; `p010`: `2 × (w·h + 2·cw·ch)` with interleaved UV.

**Sources of the format, in priority order:**

1. **Sidecar** `<file>.ovt-raw.json` next to the file (JSON Schema `core/schema/raw_sidecar.schema.json`: `{ "width": int, "height": int, "pix_fmt": string, "fps": "num/den" | number, "header_bytes": int = 0, "color": { "primaries": int, "transfer": int, "matrix": int, "full_range": bool } }`). Written by the GUI dialog on confirmation so the next open is silent.
2. **Explicit** CLI flag `--raw-format WxH:pix_fmt[:fps_num/fps_den]` (chapter 12 §12.1.5, D21 — `--raw` alone is `ovt dump`'s raw-plane output flag; e.g. `--raw-format 1920x1080:yuv420p10le:30000/1001`; the same string is the `raw_format` argument of the C API `ovt_container_open_format(ovt_File*, "raw", raw_format, NULL, ovt_Container**)` of chapter 12 §12.3.7, and `--raw-fps <num/den>` may replace the third component). The C entry point parses the explicit string only (`header_bytes = 0`); the sidecar, the filename/size heuristics and the `--raw-offset`/`--raw-fps` overrides are applied by the C++ `ovt::container::raw::resolve()` that the CLI and GUI call. `raw_format == NULL` makes the C entry point run the same `resolve()` (sidecar, then heuristics; `OVT_E_INVALID_ARG` with `CNT-RAW-0002` when other than exactly one candidate remains), so a sidecar's `header_bytes` reaches the C API that way; the string grammar gets no `@<header_bytes>` suffix (ruling of 2026-11-13 on issue #366 item 3).
3. **Filename heuristics:** regex `(\d{2,5})[xX](\d{2,5})` for `WxH`; token match against the grammar (`yuv420p10le`, `420p10`, `p010`, `nv12`, `gray`); `(\d{1,3}(?:\.\d+)?)fps` or `_(\d{2,3})(?:p|fps)\b`; tokens `8bit|10bit|12bit`, `420|422|444`. Compose candidates.
4. **Size heuristic:** for each candidate `(w,h,pix_fmt)` from step 3, and when no `WxH` is present for the common sizes `{3840×2160, 2560×1440, 1920×1080, 1920×1088, 1280×720, 1024×768, 960×540, 832×480, 720×576, 720×480, 640×480, 640×360, 416×240, 352×288, 320×240, 176×144}` × `{yuv420p, yuv420p10le, yuv422p, yuv422p10le, yuv444p, yuv444p10le, nv12, p010le, gray}`: accept when `file_size % frame_bytes == 0` and `frame_count ≥ 1`. Rank: candidates with a `WxH` filename match first; then, among candidates with `frame_count ≥ 2`, the larger picture (width × height) first (a single-frame candidate ranks after those with two or more frames); then, at equal geometry, 4:2:0 before 4:2:2 before 4:4:4, 8-bit before 10-bit (#366); candidates with `frame_count > 100 000` come last. Defaults when nothing says otherwise: `chroma_format` is 2 for 4:4:0, 3 for RGB and 4 for 4:1:1 (as the Y4M reader); a bare `p010`/`p012`/`p016`/`p210`/`p410` is little-endian; without a `color` object primaries, transfer and matrix are H.273 value 2 (unspecified) and the range is limited; `SampleTable.dts = i × fps_den` with `timescale = fps_num` (as the Y4M reader); sidecar keys the schema does not name are ignored.
5. **Dialog** (GUI, chapter 11) pre-filled with the top candidate; CLI without `--raw-format` and with other than exactly one candidate emits `CNT-RAW-0002`, returns `OVT_E_INVALID_ARG` (exit 2) and prints the ranked candidates (the GUI dialog pre-fills `candidates[0]`) (`ovt probe --raw-candidates`, chapter 12 §12.2.2, lists them without opening).

Frames: `dts = i`, `timescale = fps_num`, `duration = fps_den`, `offset = header_bytes + i × frame_bytes`. A trailing partial frame → `CNT-RAW-0001` Warning (ignored bytes).

### 8.6.7 Later-phase formats (phase 4; designs fixed now so the model does not change)

**EBML / Matroska / WebM** (`core/src/container/ebml/`): schema-generated from `ebml_matroska.xml` (IETF CELLAR, https://github.com/ietf-wg-cellar/matroska-specification, RFC 9559) by `tools/gen_ebml_schema.py` → `ebml_schema.gen.cpp` with `{id, name, type (master/uint/int/float/string/utf8/date/binary), path, min/max occurrences, default, range}`. The reader: variable-size integer parsing (RFC 8794 §4: length marker bit; `0xFF`-all-ones = unknown size, only legal on `Segment`/`Cluster` → scan to the next sibling-level ID), element tree with `BoxNode.fourcc` = hex id string (`"0x1A45DFA3"`), `description` = schema name (`EBML`), `fields` = single value field with span. Value representation (#1213, no `SyntaxValueKind` added): `uint` → `UInt`; `int` → `Int`; `float` → `Bytes` (the raw 0/4/8 bytes) with `svalue` = the shortest decimal text that round-trips; `date` → `Int` (nanoseconds since 2001-01-01T00:00:00 UTC; `svalue` = the ISO 8601 UTC text recommended, not required); `string`/`utf8` → `String` (trailing NUL padding dropped, at most 4 096 bytes kept, control bytes and ill-formed UTF-8 replaced by `?` / U+FFFD); `binary` → `Bytes` when at most 64 bytes, otherwise `payload_span` only; `Void` and `CRC-32` → `payload_span` only; a zero-length `uint`/`int` takes the schema default (RFC 8794 §7). An element whose size is invalid for its type stays opaque (`payload_span`, no `Field`; `CNT-EBML-0006`). Bounds: 1 000 000 nodes per walk and depth 32; hitting one stops the walk, sets `WalkResult.bound_hit` and raises `CNT-EBML-0007`. Resync after an undecodable header (`CNT-EBML-0001`): inside a `Segment` the walker scans forward for the next id that the schema defines as a level-1 child of `Segment`, followed by a size that decodes and fits the parent's end (or EOF for unknown size); any arbitrary four-byte id is not enough; the scan is bounded by the parent's end or EOF; the walk continues there and the `CNT-EBML-0001` message names both offsets. Elsewhere the level ends at the bad header and the remaining bytes stay outside every node. Lazy: `Cluster` children parsed on demand; `Cues` eagerly; `SimpleBlock`/`BlockGroup` headers decoded (track number vint, timestamp i16, flags: keyframe `0x80`, invisible `0x08`, lacing `0x06`, discardable `0x01`), lacing (Xiph / fixed / EBML) expanded to frame spans. Elements of interest beyond the schema: `Video/Colour` master (`MatrixCoefficients`, `BitsPerChannel`, `ChromaSubsamplingHorz/Vert`, `CbSubsamplingHorz/Vert`, `ChromaSitingHorz/Vert`, `Range`, `TransferCharacteristics`, `Primaries`, `MaxCLL`, `MaxFALL`, `MasteringMetadata{PrimaryRChromaticityX…, WhitePointChromaticityX/Y, LuminanceMax/Min}`) → `HdrMetadata`; `BlockAdditionMapping` (`BlockAddIDValue`; `BlockAddIDType` is a `uinteger` in RFC 9559, read as a big-endian fourcc: `dvcC`/`dvvC`/`dvwC` are DV configurations, `hvcE`/`avcE`/`mvcC` enhancement-layer configurations are recognised and ignored; `BlockAddIDExtraData` = the DV configuration record, stored as its own `codec_private` entry with that fourcc, never appended to the `CodecPrivate` bytes — entry 0 when the track has no `CodecPrivate`, so consumers select a `codec_private` entry by fourcc, never by index (#1265, PR #1267 review)) and `BlockAdditions/BlockMore` → DV detection: each `BlockAddID` is resolved to its type through the mapping (`BlockAddIDValue` → `BlockAddIDType`); with no mapping, ID 4 is ITU-T T.35 metadata per the Matroska block-additions registry, not a DV RPU — only a T.35 header with the Dolby codes (`country_code 0xB5`, `provider_code 0x003B`, `provider_oriented_code 0x00000800`) yields the DV-RPU signal, the HDR10+ header (`0xB5`/`0x003C`/`0x0001`, `application_identifier 4`, how WebM VP9 carries HDR10+) sets `has_hdr10plus` and never counts as DV, only header bytes are read and no RPU payload is decoded; profile 5/8 in-band RPUs (NAL 62 inside the frames) go to the §8.4.6 sync-sample probe once a `SampleTable` exists; `CodecPrivate` (= `avcC`/`hvcC`/`av1C`/`vpcC`... re-used by the ISOBMFF decoders of §8.3 group C through a `BoxContext` with `ancestors = ["mkv ","CPrv"]`: a `BoxContext` ancestor is a fourcc, so these four-character codes stand for the Matroska file and its `CodecPrivate` element, collide with no registered ISOBMFF fourcc, and a decoder that needs to know it runs under Matroska tests `ancestors.front() == "mkv "` (#1347); the decoded nodes are attached under their element by WI-4.202d); `ContentEncryption` (`ContentEncAlgo`, `ContentEncKeyID`, `ContentEncAESSettings`) → `EncryptionInfo`; `Tags`, `Chapters`, `Attachments` (offset/size only). `TrackInfo.track_id = TrackNumber`, `timescale = round(1e9 / TimestampScale)` clamped to 1..2^32−1 with every time kept in `TimestampScale` ticks (exact in ticks, approximate in seconds when `1e9 % TimestampScale != 0`; #1265). `SampleTable` from Clusters (`dts = ClusterTimestamp + BlockTimestamp`, CTS = same (Matroska block timestamps are presentation times and Matroska stores no decode time → `cts_offset = 0`; `dts` is therefore not monotonic for B-frame video and consumers order by storage order), `is_sync` = keyframe flag (SimpleBlock flag, or a BlockGroup without `ReferenceBlock`) or presence in `Cues` (`CueClusterPosition` from the Segment payload, `CueRelativePosition` from the first byte of the Cluster payload, RFC 9559 §5.1.5.1); laced frames get `ts = block + i × DefaultDuration` and `duration = BlockDuration / frames` else `DefaultDuration`, and with neither, later frames take the block time with duration 0; a Block whose lace sizes exceed it yields no frames and raises `CNT-EBML-0003` at the Block; `CNT-2031` is reused when the table is truncated at 50 000 000 samples), lazily per Cluster. Oracle: `mkvinfo -v -v -z` and `mediainfo --Details=1`.

**MPEG-TS** (`core/src/container/mpegts/`; one `TrackInfo` per PES PID that a PMT names, `track_id` = PID, timescale 90000, exposed through `ovt_container_track_info` in the same order as `ContainerTree.tracks`, #1554; a file without PAT/PMT has no tracks and `ovt_stream_open` reports `OVT_E_UNSUPPORTED`, since guessing a codec from PES content would be a new feature, accepted `spec-question` #2116): packet sync (188/192/204-byte packets, tried in that order with every phase within the first 64 KiB; for a stride of 192 a phase of 4 means the 4-byte M2TS `TP_extra_header` precedes the sync byte and the packet node carries a `timestamp` field, a phase of 0 means 4 trailing bytes; the sniffer of §8.6.1 requires `0x47` at byte 0, so accepting a sync byte at offset 4 is a follow-up; resync rule: a sync-byte mismatch at the expected position with `0x47` again at the next expected position is one isolated `CNT-TS-1002` and the walk stays on the grid, otherwise the walk searches forward from the last good sync byte + 1 for a position with up to 5 aligned sync bytes (at least 2 near EOF) and emits `CNT-TS-1001` once per loss episode with `N` = packet slots skipped (≥ 1); bytes before the first sync byte are one episode starting at offset 0; a partial packet at EOF is ignored silently; tree: root `MPTS`, one `TSPK` child per packet in windows of 65 536 packets expanded through `ovt_container_expand`, an adaptation field as child node `ADPT`, field names in ISO/IEC 13818-1 §2.4.3 snake_case; when at least one PSI/SI section was found a second root `PSIT` follows `MPTS` with one child per distinct section (`PAT`, `PMT`, `CAT`, `SDT`, `EIT`, `TDT`, `TOT`, raw `NIT`/`BAT`/`SEC`), fields named per 13818-1 / EN 300 468 with `PROG`, `ES`, `SVC`, `EVNT` and `DESC` children; a repeated identical section is counted in `repeated_sections`, not recorded again, and a new `version_number` or new content is a new node that replaces the table in the program map (#434); `TrackInfo` stays empty until WI-4.206; continuity rule: the counter advances only on packets with payload, an adaptation-only packet repeats the last value, one duplicate is accepted, packets with `discontinuity_indicator`, null packets (PID `0x1FFF`) and `transport_error_indicator` packets are not checked and the counter resynchronises after each `CNT-TS-1006`; per-PID statistics live in the internal `mpegts::File` struct until the `TsReport` of WI-4.207; the container diagnostics list is capped at 10 000 entries per file while counts stay exact), per-packet header fields (`transport_error_indicator`, `payload_unit_start_indicator`, `transport_priority`, `PID`, `transport_scrambling_control`, `adaptation_field_control`, `continuity_counter`), adaptation field (`discontinuity_indicator`, `random_access_indicator`, `PCR`/`OPCR` 33+6+9 bits, `splice_countdown`, private data), PSI section parsing (PAT `0x00`, CAT `0x01`, PMT with ES descriptors incl. registration `0x05`, AVC `0x28`, HEVC `0x38`, AC-3 `0x6A`, HDR/`HEVC_video_descriptor` fields, DVB SDT/EIT/TDT/TOT as read-only tables), PES header (`stream_id`, `PES_packet_length`, `PTS_DTS_flags`, 33-bit PTS/DTS with marker bits, `ESCR`, `data_alignment_indicator`), reassembly of PES payloads per PID → `SampleTable` (one sample per PES packet; `offset` = first payload byte; `units` from Annex B splitting; every non-PSI, non-null PID is reassembled from its first `payload_unit_start_indicator` whose payload begins `00 00 01`, so PES before the PMT count as ffprobe counts them, and at the end only PIDs some PMT named as elementary streams are kept; a PES cut by a continuity error, a transport error, an early next PES or EOF keeps its bytes with `complete = false`, and one duplicate packet with the same `continuity_counter` is dropped; #569), PCR/PTS/DTS timing table (as Elecard shows), bitrate per PID. `TrackInfo.track_id = PID`. TR 101 290 subset (phase 4, codes `CNT-TS-1xxx` priority 1: `TS_sync_loss`, `Sync_byte_error`, `PAT_error(_2)`, `Continuity_count_error`, `PMT_error(_2)`, `PID_error`; `CNT-TS-2xxx` priority 2: `Transport_error`, `CRC_error`, `PCR_error`/`PCR_repetition_error` (> 40 ms), `PCR_discontinuity_indicator_error`, `PCR_accuracy_error` (> ±500 ns), `PTS_error` (> 700 ms), `CAT_error`; priority 3 deferred). Oracle: TSDuck `tsanalyze`, `tstables`, `tsp -P continuity`; DVB Inspector for PSI trees.

**MXF** (deferred; `core/src/container/mxf/` not before phase 4 and only if an owner decision reopens it): KLV triplet walk (16-byte UL key, BER length, value), partition packs, header metadata sets (preface, content storage, material/source packages, descriptors) with local tags via primer pack, index tables, essence containers → `SampleTable`. Oracle: bmx `mxf2raw --info --all` (BSD-3-Clause, © BBC; #429) and FFmpeg `mxf` demuxer. Until then MXF files are opened through libavformat only (Role B) with `ContainerTree.format = "mxf"` and a root node `description = "MXF structure view not implemented (phase 4+)"`.

**DASH MPD / HLS M3U8 virtual file** (`core/src/container/virtual_file/`, phase 4): the playlist is parsed (`MPD`: `Period/AdaptationSet/Representation/SegmentTemplate|SegmentList|SegmentBase` with `$Number$`/`$Time$` expansion and `SegmentTimeline`; `M3U8`: `#EXT-X-MAP` init, `#EXTINF` media segments, `#EXT-X-BYTERANGE`, `#EXT-X-KEY`, `#EXT-X-DISCONTINUITY`, `#EXT-X-STREAM-INF` variants). One **Representation / variant** is selected (GUI list; CLI `--variant`; C API `variant_selector`: NULL or empty = the first video Representation, for an HLS master the highest-bandwidth non-I-frame variant; otherwise a DASH Representation `id`, or a zero-based decimal index into the Representations across all periods in document order (HLS: into the non-I-frame variants); anything else → `OVT_E_INVALID_ARG`; issue #629). A `VirtualFile : RandomAccessFile` concatenates `init segment ‖ media segment 1 ‖ … ‖ media segment N` into one logical byte space (segments fetched on demand over HTTP or from local paths, cached under `cache/segments/<sha256(url)>` for a whole-resource segment and `cache/segments/<sha256(url + "\n" + offset + "-" + length)>` for a byte-range segment (HLS `#EXT-X-BYTERANGE`, DASH `SegmentList` ranges), issue #629), and keeps a `SegmentMap { logical_offset, length, url, segment_index, byte_range, period_id, discontinuity_sequence }`; `segment_index` is 0 for the init segment and 1, 2, … for the media segments in order (with or without an init segment, media segment 3 is index 3). The ISOBMFF reader runs unchanged on the `VirtualFile`; every `BoxNode.file_span` is a logical span and `ovt_container_segment_for_offset(offset)` returns the provenance as `{"kind":"segment","segment_index":n,"is_init":b,"url":s,"logical_offset":n,"length":n,"offset_in_segment":n,"byte_range":{"offset":n,"length":n},"period_id":s,"discontinuity_sequence":n}` (an offset at or past the end → `OVT_E_INVALID_ARG`; any container that is not a virtual file → `OVT_E_UNSUPPORTED`; issue #629), shown in the tree as a segment column and in the hex view status bar. `styp` at each media segment start is kept as a top-level node; the ` [seg N]` description suffix is applied to top-level nodes only. HLS with TS segments → the MPEG-TS reader over the same `VirtualFile`. Encrypted HLS (`#EXT-X-KEY METHOD=AES-128`) segments are shown as encrypted spans; no decryption in OVT. Live playlists are snapshotted once (no refresh in phase 4).

---

## 8.7 libavformat demux wrapper (`ovt::demux`)

### 8.7.1 Interface

```cpp
// core/src/demux/demuxer.h  (C++20; the C API in core/include/ovt/decode.h wraps it)
namespace ovt::demux {

struct StreamInfo {
  int avstream_index;            // AVStream::index
  int container_track_id;        // AVStream::id (track_ID / TrackNumber / PID), -1 if none
  ovt::fb::Codec codec;          // mapped from AVCodecID (AV_CODEC_ID_H264 → H264, HEVC → H265, AV1 → AV1, VP9 → VP9, H266 → H266, MPEG2VIDEO → MPEG2, else Unknown)
  AVMediaType media_type;
  AVRational time_base;
  int64_t nb_frames;             // 0 if unknown
  int64_t duration;              // in time_base; AV_NOPTS_VALUE if unknown
  std::string codec_private_fourcc;   // "avcC","hvcC","av1C","vpcC","annexb","none"
  std::vector<uint8_t> codec_private; // see §8.7.5
  uint8_t nal_length_size;       // 1,2,4 for length-prefixed streams; 0 for Annex B; 0 for AV1
  bool length_prefixed;          // true for ISOBMFF/Matroska AVC/HEVC; false for Annex B (TS, .264)
};

struct UnitSpan { uint64_t offset_in_packet; uint32_t length; uint32_t prefix_length; };   // defined in demux/unit_split.h (WI-1.231) and included here; length prefix / start code bytes precede offset_in_packet

struct Packet {
  int avstream_index;
  int64_t sample_index;          // container sample index in the owning TrackInfo's SampleTable; -1 if unknown (§8.7.3)
  int64_t pts, dts, duration;    // AVPacket values, stream time_base
  int64_t file_pos;              // AVPacket::pos, -1 unknown
  bool keyframe;                 // AV_PKT_FLAG_KEY
  std::span<const uint8_t> data; // valid until the next read_packet()/seek()/destructor
  std::vector<UnitSpan> units;   // §8.7.4 split; empty for non-video
  // Returns the i-th unit in plugin-ABI form (no start code, no length prefix; AV1 OBU with obu_has_size_field=1). May point into a scratch buffer.
  std::span<const uint8_t> unit_bytes(size_t i) const;
};

class Demuxer {
public:
  // Opens through a custom AVIOContext over the RandomAccessFile (§8.7.2). hint_format: ContainerTree.format or "" (lets libavformat probe, but only among the §8.7.2 rule 5 demuxers; any other pick is OVT_E_UNSUPPORTED, #759).
  static ovt::Result<std::unique_ptr<Demuxer>> open(std::shared_ptr<ovt::io::RandomAccessFile> file, std::string_view hint_format,
                                                     const ovt::fb::ContainerTree* tree /* nullable; format hint and matching context only — a ContainerTree carries no SampleTable, the sample_index mapping comes from set_sample_map() (#870) */);
  ~Demuxer();
  const std::vector<StreamInfo>& streams() const noexcept;
  // Selects the streams whose packets read_packet() returns (others are discarded with AVDISCARD_ALL).
  void select_streams(std::span<const int> avstream_indices);
  // sample_index mapping (§8.7.3, #870): the caller installs one SampleMap per stream, built from the track's SampleTable (chapter 06 §6.4) or, for an Annex B / OBU elementary stream, from the StreamIndex unit offsets (dts empty).
  struct SampleMap { std::vector<uint64_t> offset; std::vector<int64_t> dts; uint32_t timescale; };
  static SampleMap sample_map_from(const ovt::fb::SampleTableT&);
  void set_sample_map(int avstream_index, SampleMap map);
  // Returns the next packet of a selected stream; an ok Result holding std::nullopt means end of stream. Never throws; libavformat errors → OVT_E_IO / OVT_E_CORRUPT / OVT_E_NOMEM.
  ovt::Result<std::optional<Packet>> read_packet();
  // Seeks so that the next packet of avstream_index is the sync sample at or before the given container index (requires a SampleMap; §8.7.5, #870) — the caller reads forward to the index ...
  ovt::Status seek_to_sample(int avstream_index, int64_t sample_index);
  // ... or the last sync sample at or before time (stream time_base), backwards flag like AVSEEK_FLAG_BACKWARD.
  ovt::Status seek_to_time(int avstream_index, int64_t ts, bool backward = true);
  AVFormatContext* raw() noexcept;   // for the playback decoder (chapter 7); never exposed through the C API
};

// Matching per §8.1.4; writes TrackInfo.avstream_index into the TrackInfoT vector build_tracks returned and returns diagnostics (#870).
std::vector<ovt::fb::DiagnosticT> match_tracks(std::vector<std::unique_ptr<ovt::fb::TrackInfoT>>& tracks, const Demuxer&);
}
```

Thread-safety: one `Demuxer` per thread (backbone §0.7.2). `ovt::Result<T>` is the shared type of chapter 07 §7.1.6; `ovt::Status` is `namespace ovt::demux { using Status = ovt::Result<void>; }` (no end-of-stream `ovt_status` value exists; end of stream is the `std::nullopt` result of `read_packet()`).

Oracle parity: `ffprobe -show_packets` packet counts are an exact target for ISOBMFF and IVF (one packet per sample / temporal unit); for MPEG-TS and Annex B elementary streams ffprobe's count depends on parser access-unit splitting (`-fflags +nofillin`, AUD presence), so the parity tests of WI-1.230 accept ±1 packet there, and exact equality only when AUDs are present. A corpus entry's manifest pins one of two exceptions, never both: `expected.demux = {packets, error}` for a file the pinned libavformat cannot read to the end, and `expected.demux_unprobed` for a file ffprobe rejects outside libavformat while libavformat reads it to the end, where the sample tables are the oracle (#1750). The playback path owns one; the analysis path (when it uses Role B) owns another over the same `RandomAccessFile` (which is itself read-only and thread-safe for `read_exact`).

### 8.7.2 Custom `AVIOContext` adapter (`avio_adapter.cpp`)

1. `avio_alloc_context(buffer = av_malloc(256 KiB), 256 KiB, write_flag = 0, opaque = this, read_packet = &Adapter::read, write_packet = nullptr, seek = &Adapter::seek)`.
2. `read(opaque, buf, size)`: `n = min(size, file.size() − pos)`; `n == 0` → return `AVERROR_EOF`; `file.read_exact(pos, {buf, n})`; `pos += n`; return `n`. Exceptions → `AVERROR(EIO)`.
3. `seek(opaque, offset, whence)`: `whence & AVSEEK_SIZE` → return `file.size()`; `SEEK_SET/CUR/END` → compute, clamp `0 ≤ pos ≤ size`, return `pos`. Set `ctx->seekable = AVIO_SEEKABLE_NORMAL`.
4. `fmt = avformat_alloc_context(); fmt->pb = avio; fmt->flags |= AVFMT_FLAG_CUSTOM_IO;` then, when the hint names one demuxer, `avformat_open_input(&fmt, nullptr, av_find_input_format(hint), &opts)`; when the hint is `""` or `annexb`, `open` first runs `av_probe_input_buffer2` on the adapter's `AVIOContext` itself (the same probe `avformat_open_input` would run; the probed bytes stay buffered in the custom context), checks the picked demuxer against the rule 5 allow-list and passes the pick to `avformat_open_input` (the custom `AVIOContext` must be attached to a pre-allocated context before the call) with `opts`: `"fflags" = "+genpts"` only for `mpegts`; for `mov,mp4,m4a,3gp,3g2,mj2` set `"advanced_editlist" = "0"` and `"ignore_editlist" = "0"` so libavformat applies the edit list the simple way (one offset), matching OVT's own `EditList` semantics; set `"export_all" = "1"` so that all metadata keys (`udta`/`meta` items that libavformat would otherwise drop) are exported for matching (`export_all` affects metadata, not stream creation; timecode `tmcd` streams are always exposed). Then `avformat_find_stream_info` with `"probesize" = 5 MiB` (the knob that bounds the probe for ISOBMFF, whose headers are enough) and defaults for TS.
5. `hint_format` mapping: `isobmff → "mov,mp4,m4a,3gp,3g2,mj2"`, `ivf → "ivf"`, `annexb → "h264"` or `"hevc"` by sniffed codec, `obu → "obu"` for low-overhead (Section 5) OBU streams and `annexb(av1) → "av1"` for AV1 Annex B streams — `libavformat/av1dec.c` registers two demuxers: `ff_obu_demuxer` (`.p.name = "obu"`, long name "AV1 low overhead OBU") and `ff_av1_demuxer` (`.p.name = "av1"`, long name "AV1 Annex B"); both exist unchanged in FFmpeg 7.1, `y4m → "yuv4mpegpipe"`, `raw → "rawvideo"` with `-video_size`, `-pixel_format`, `-framerate` options from `RawVideoFormat`, `ebml → "matroska,webm"`, `mpegts → "mpegts"`, `mxf → "mxf"`. **Probe allow-list (#759):** for `annexb` the probe may pick only `h264` or `hevc`; for the empty hint (`""`, §8.7.1) it may pick only a demuxer this rule names (`mov,mp4,m4a,3gp,3g2,mj2`, `ivf`, `obu`, `av1`, `yuv4mpegpipe`, `matroska,webm`, `mpegts`, `mxf`, `h264`, `hevc`; `rawvideo` needs the explicit `raw` hint with its options and is never probed). Any other pick (AVI, FLV, game-console audio such as `msf` or `vpk`, playlists, image sequences) fails `open()` with `OVT_E_UNSUPPORTED`: none of them is an OVT input format, and the unrestricted probe over every demuxer of the `core` FFmpeg flavour let the nightly `fuzz_demuxer_open` reach demuxers that hang or divide by zero (PR #761, regressions under `core/tests/fuzz/regressions/demuxer_open/`).
6. Android: the `RandomAccessFile` wraps a `pread` on a `ParcelFileDescriptor` (chapter 7/13); nothing else changes.

### 8.7.3 Stream enumeration and `sample_index` mapping

After open, `streams()` is filled from `fmt->streams[i]` (`id`, `codecpar`, `time_base`, `nb_frames`, `duration`). `select_streams` sets `st->discard = AVDISCARD_ALL` for others. OVT **never** inserts bitstream filters itself (`h264_mp4toannexb`, `hevc_mp4toannexb`, `av1_frame_split`, `extract_extradata` are forbidden — they would change bytes and offsets). Exception that cannot be avoided: FFmpeg's `obu` and `av1` (Annex B) demuxers internally run the `av1_frame_merge` BSF to form temporal units, so for raw AV1 streams `pkt->pos` is BSF-derived (usually −1) and packet boundaries are temporal units; byte offsets for those formats always come from OVT's own OBU walker (§8.6.4), never from `pkt->pos`.

`Packet.sample_index` (needed so `Unit.sample_index` and the hex view agree with the container tree):

1. If a `SampleMap` is installed for the stream (`set_sample_map`, built with `sample_map_from(SampleTable)` or from `StreamIndex` offsets for an elementary stream, #870): find the sample with `offset == pkt->pos` (binary search over `SampleMap.offset`, which is monotonic within a track for all real muxers; keep a per-stream cursor and try `cursor+1` first). Exact match required; libavformat's `mov` demuxer sets `pkt->pos` to the sample's file offset (`mov_read_packet`: `pkt->pos = sample->pos`).
2. If no match (edit-list-trimmed packets, `pos == -1` for TS/Matroska lacing): match by `dts` (`SampleMap.dts` rescaled from `SampleMap.timescale` to the stream time_base, tolerance ±1 tick; skipped when the map has no `dts`); still none → `-1` and `CNT-0904` Info once per stream.
3. Matroska (phase 4; accepted `spec-question` #1559): libavformat's `pkt->pos` is the file offset of the **payload** of the `SimpleBlock`/`Block` that holds the frame (the first byte after the element's size, the track-number vint; for a `BlockGroup` the payload of the inner `Block`, not of the group), so it never equals `SampleTable.offset`, which stays the frame's first byte as WI-4.202b defines it (extraction and the hex view depend on that; measured: `lacing_xiph.webm` pos 198 against frames at 207…, `hdr10.mkv` pos 8126 against 8130). The Matroska reader therefore builds an internal, optional `block_pos` column in `demux::SampleMap`, one value per sample (every frame of a laced block shares it), and the demuxer prefers it where it exists: a packet with `pkt->pos == P` maps to the first sample of the track with `block_pos == P`, each further packet with the same `P` to the next sample of that block in order, the counter restarting at each new `P` (matched per track; a block never holds two tracks). When more packets carry `P` than the block has frames, when `P` matches no sample, or when `pkt->pos == -1`, the demuxer falls back to the existing DTS match; a packet that the DTS match finds has a container sample and is not reported, exactly as an ISOBMFF offset miss followed by a DTS hit is silent, and `CNT-0904` is raised, once per stream as now, only when the DTS match misses as well (#1559, clarified in comment 8064392498); nothing fails. ISOBMFF is unchanged (its `offset` is the sample start, which libavformat reports). `SampleTable`, the schema and the public headers are unchanged: the column is internal to `demux::SampleMap` and `container::Reader`.

### 8.7.4 Unit splitting (`unit_split.cpp`)

Shared by the demuxer (Role B) and by the own-reader analysis path (Role A, operating on sample bytes from `SampleTable`). Produces `UnitSpan`s and plugin-ABI unit bytes.

```cpp
namespace ovt::demux {
enum class Framing : uint8_t { LengthPrefixed, AnnexB, Av1Obu, Raw };
struct SplitResult { std::vector<UnitSpan> units; std::vector<ovt::fb::DiagnosticT> diagnostics; bool rewritten; /* AV1 size field inserted */ };
SplitResult split_units(std::span<const uint8_t> sample, Framing framing, uint8_t nal_length_size /* 1,2,4 */,
                        std::vector<uint8_t>& scratch /* receives only the rewritten last AV1 OBU when `rewritten` is set */,
                        bool temporal_delimiters_expected = false /* true for IVF / OBU-ES callers: a leading TD is still emitted but raises no CNT-9003 */);
// Returns unit i in plugin-ABI form; the last unit comes from `scratch` when `rewritten` is set. Packet::unit_bytes wraps it.
std::span<const uint8_t> unit_bytes(std::span<const uint8_t> sample, const SplitResult&, const std::vector<uint8_t>& scratch, size_t i);
// LengthPrefixed edge cases: nal_length_size ∉ {1,2,4} → CNT-9001 Error, the whole sample is one unit; a tail shorter than the length prefix → CNT-9001 Error, no unit; an unparsable AV1 header/leb128 → CNT-9001 Error, the rest of the sample is one unit.
}
```

Rules:

1. **LengthPrefixed (AVC/HEVC/VVC in ISOBMFF, Matroska):** `pos = 0`; while `pos + L ≤ size` (L = `nal_length_size` = `lengthSizeMinusOne + 1` from `avcC`/`hvcC`): `n = big-endian L-byte integer`; if `n == 0` → `CNT-9001` Warning ("zero-length NAL"), `pos += L`, continue; if `pos + L + n > size` → `CNT-9001` Error ("NAL length n exceeds sample"), the remainder becomes one unit with `length = size − pos − L` and splitting stops; else emit `UnitSpan{pos + L, n, L}`; `pos += L + n`. The plugin receives `sample[pos+L .. pos+L+n)` — **the length prefix is stripped and no start code is added** (the plugins' decoders are configured with `avcC`/`hvcC` and expect raw NAL units; the ABI contract in backbone §0.6.2 says "Annex B NAL without start code"). If the first 4 bytes of a sample are `00 00 00 01` and `L == 4` (a muxer bug: Annex B inside `avc1`) → `CNT-9002` Warning and fall back to `AnnexB` splitting for that sample.
2. **AnnexB (TS, `.264`/`.265`, Matroska with Annex B — rare):** the §8.6.3 algorithm over the sample bytes; units are NALs without start code.
3. **Av1Obu (ISOBMFF `av01`, Matroska `V_AV1`, IVF):** `pos = 0`; while `pos < size`: parse `obu_header` (1–2 bytes); if `obu_has_size_field`: `obu_size = leb128`, `unit_len = header + leb + obu_size`; else: the OBU extends to the end of the sample (AV1-ISOBMFF §2.4 allows this only for the **last** OBU; if it is not the last → cannot happen by construction), `unit_len = size − pos`, and the OBU MUST be **rewritten** into the `scratch` buffer with `obu_has_size_field = 1` and an inserted `leb128(obu_size)` so the plugin (`push()` takes "one OBU with size field") gets a self-delimiting OBU; `rewritten = true`; `Unit.file_span` still references the original bytes, `prefix_span.length = 0`. `OBU_TEMPORAL_DELIMITER` inside an ISOBMFF sample → `CNT-9003` Warning, unit still emitted (plugins ignore TDs). IVF/Annex B-OBU inputs: the TU already starts with a TD; keep it. For libaom's inspection decoder the whole temporal unit is pushed OBU by OBU in order (chapter 7 decides whether to batch).
4. **Raw (Y4M/raw YUV):** one unit = the whole frame; `prefix_length = 0`.
5. `OBU`/NAL `obu_size`/length overrun past the sample end → `CNT-9001` Error, unit clamped.

### 8.7.5 Seeking

- `seek_to_sample(stream, i)`: requires a `SampleMap` for the stream (#870); `ts = SampleMap.dts[i]` rescaled from `SampleMap.timescale` to `AVStream.time_base` (`av_rescale_q`); `avformat_seek_file(fmt, stream, INT64_MIN, ts, ts, AVSEEK_FLAG_BACKWARD)`; `avcodec_flush_buffers` is the decoder's job (chapter 7). libavformat seeks to a keyframe at or before `ts`, so the **next packet is the sync sample at or before `i`** (`sample_index ≤ i`, `keyframe == true`); the demuxer discards nothing, because a decoder has to start at that random access point, and the caller reads forward until `Packet.sample_index == i` (or `dts ≥ ts` when `sample_index == -1`) (WI-1.232 AT3, #870). Returns `OVT_E_INVALID_ARG` if `i ≥ count`.
- Role A (accepted `spec-question` #2114): the own readers' internal `Reader::seek_sample(track_index, sample_index)` returns the last sample at or before `sample_index` whose `SampleTable` `is_sync` flag is set (the Matroska keyframe flag; the MPEG-TS `random_access_indicator`), every sample when the table has no sync flags; `std::nullopt` when the track does not exist, `sample_index` is not below the track's sample count, or no sample at or before it is a sync sample. No public symbol. A Cues-driven override (coarser keyframes) is not needed now and would keep the same signature.
- `seek_to_time(stream, ts, backward)`: `avformat_seek_file` with `AVSEEK_FLAG_BACKWARD` when `backward`; else flags 0.
- For fragmented MP4 libavformat uses `sidx`/`mfra` or scans `moof`s; OVT does not help it. For Annex B/OBU elementary streams libavformat cannot seek by time without an index; `seek_to_sample` therefore uses a `SampleMap` built by the caller from the OVT `StreamIndex` offsets (chapter 7; no `dts`) to find the file offset of the unit and performs `avio_seek(fmt->pb, offset, SEEK_SET)` followed by `avformat_flush` — allowed because OVT owns the `AVIOContext`.

### 8.7.6 `codec_private` extraction for plugin `create()`

| `codecpar->codec_id` | Source | `codec_private` passed to `create(codec_private, len)` | `codec_private_fourcc` |
|---|---|---|---|
| H264, ISOBMFF/Matroska | `codecpar->extradata` begins with `0x01` (configurationVersion) | the bytes verbatim (= `avcC` payload) | `avcC` |
| H264, Annex B (TS, `.264`) | `extradata` begins with `00 00 00 01` or is empty | `nullptr, 0`; the SPS/PPS NALs are pushed as units before the first slice (they are in the stream anyway); if `extradata` holds Annex B PS, split them with §8.6.3 and push them first | `annexb` |
| HEVC, ISOBMFF/Matroska | `extradata[0] == 0x01` and length ≥ 23 | verbatim (`hvcC` payload) | `hvcC` |
| HEVC, Annex B | as H264 | `nullptr` | `annexb` |
| AV1, ISOBMFF/Matroska | `extradata` begins with `0x81` (`marker=1, version=1`) and length ≥ 4 | verbatim (`av1C` payload incl. the 4-byte record header and `configOBUs`, as libavformat `mov.c` exports it at the FFmpeg 7.1.1 pin — chapter 13 §13.1; the host passes it unchanged) | `av1C` |
| AV1, IVF/OBU | empty | `nullptr`; the sequence header OBU arrives in the first TU | `none` |
| VP9 | libavformat's `mov_read_vpcc` (`libavformat/mov.c`) parses `vpcC` into `codecpar->profile`, `bits_per_raw_sample` and the colour fields and leaves `extradata` empty (VP9 has no codec-private in FFmpeg); use `TrackInfo.codec_private` from Role A for the raw `vpcC` payload | verbatim | `vpcC` |
| others | — | `nullptr` | `none` |

Rule: when a `ContainerTree` is available, **prefer** `TrackInfo.codec_private[0].bytes` from Role A (it has the box offset for hex linkage) and use the libavformat copy only for verification (§8.1.4 step 4). The plugin host (chapter 7) calls `create(bytes, len, threads, &dec)` with these bytes.

---

## 8.8 Hex view data service

The GUI's hex panel, the "click a field → highlight bytes" feature and the Python API all read file bytes **through the core**, never by mapping the file themselves (FR-CNT-104, §8.1.2). Reasons: Android content URIs cannot be mmapped reliably; `VirtualFile` (DASH/HLS) has no backing file; one page cache per `ovt_Container` keeps memory bounded. The one exemption is `python/ovt_sidecar/ovt_sidecar/_shm.py` (#1518): the `ovt-sidecar` package must map the host's POSIX shared-memory frame and map objects of chapter 9 §9.7.3 (a macOS shared-memory object supports only `mmap`), which hold decoded, normalised frames and never a media file; the mapping lives in that single module (`_open(url, writable)`: `shm_open`, `fstat`, `mmap`, `close`), no other file of the package may contain the word `mmap`, and the lint keeps checking the rest of `python/` and `app/`.

```c
/* core/include/ovt/container.h */
/* Copies up to len bytes starting at file offset into *out. Ownership (chapter 12 §12.3.1 rule 3a, D4): the caller owns *out and releases it with
   ovt_buffer_free(); the copy is independent of the page cache. len ≤ 1 MiB (OVT_E_INVALID_ARG otherwise). Reads past EOF are clipped:
   out->size < len and no error. offset ≥ file size → out->size == 0. Thread-safe (see below). */
ovt_status ovt_container_bytes(ovt_Container*, uint64_t offset, uint32_t len, ovt_Buffer* out);
/* Unit bytes (backbone §0.6.1): out_raw = bytes as stored (length prefix / start code excluded; AV1 OBU re-framed with size field when the container stored it without one);
   out_rbsp = emulation-prevention-free payload for H.26x (empty for AV1 / raw). Either pointer may be NULL. Both buffers are caller-owned (rule 3a, ovt_buffer_free). */
ovt_status ovt_stream_unit_bytes(ovt_Stream*, uint32_t unit_index, ovt_Buffer* out_raw, ovt_Buffer* out_rbsp);
/* Maps a file offset to the innermost BoxNode containing it (for hex → tree navigation). Returns the box's file offset and depth; OVT_E_INVALID_ARG if outside any box. */
ovt_status ovt_container_box_at(ovt_Container*, uint64_t offset, uint64_t* out_box_offset, int* out_depth);
/* For VirtualFile containers: which segment a logical offset belongs to (url, segment index, byte range). JSON string in *out_json (caller-owned, rule 3a). */
ovt_status ovt_container_segment_for_offset(ovt_Container*, uint64_t offset, ovt_Buffer* out_json);
/* Total logical size (file size or VirtualFile size). Never fails. */
uint64_t   ovt_container_size(const ovt_Container*);
/* Page-cache statistics {"hits":..,"misses":..,"bytes_read":..} as a JSON string (caller-owned, rule 3a). */
ovt_status ovt_container_stats_json(ovt_Container*, ovt_Buffer* out_json);
```

**Page cache (`byte_service.cpp`):** `PageCache { page_size = 64 KiB; capacity = 64 pages (4 MiB); LRU list; std::unordered_map<page_no, Page> }` per `ovt_Container`, guarded by a mutex. **Threading contract (the documented exception to chapter 12 §12.3.1 rule 4):** `ovt_container_bytes`, `ovt_container_box_at`, `ovt_container_segment_for_offset`, `ovt_container_size` and `ovt_container_stats_json` are thread-safe and may be called concurrently with any other call on the same `ovt_Container` (including a running `ovt_container_fragments` job), because they only take the page-cache mutex and read the immutable parts of the tree; all other `ovt_container_*` functions keep rule 4. The GUI therefore calls `ovt_container_bytes` from the UI thread for visible rows — a "cheap getter" in the sense of backbone §0.7.2 as long as the page is cached; a miss costs one `pread`; the GUI pre-fetches the pages of the visible range plus one page each side on a job thread. `RandomAccessFile::view()` (§8.2.2) is implemented on top of the same cache for the reader's windowed decoding (`PagedSpan`: a `BitReader` source that fetches pages on demand and asserts a ≤ 1 MiB window). Statistics (`hits`, `misses`, `bytes_read`) are exposed via `ovt_container_stats_json` for the FR-CNT-004 / FR-GEN-011 tests.

**GUI rules (normative for chapter 11):** the hex view requests `[row_start, row_start + rows × 16)` through `ovt_container_bytes`; selection of a `Field` highlights `box.file_span.offset + span.bit_offset / 8` for `ceil((bit_offset % 8 + bit_length) / 8)` bytes, with the bit range drawn as a sub-highlight in the binary column; `ovt_container_box_at` resolves a click in the hex view to the tree node; for units (syntax view) `ovt_stream_unit_bytes(out_raw)` is the byte source and `Unit.epb_positions` (backbone §0.5.3) maps RBSP bit spans to raw bytes.

---

## 8.9 Test oracles, golden tests and corpora

### 8.9.1 Oracles and their commands

| Oracle | Install (CI) | Command | What is compared |
|---|---|---|---|
| GPAC MP4Box ≥ 2.4 (LGPL; test-time only) | `apt install gpac` / `brew install gpac` | `MP4Box -diso -out tree.xml f.mp4` (full box XML, no offsets); `MP4Box -dts -out dts.txt f.mp4` (per-sample DTS/CTS/size/offset/RAP); `MP4Box -info f.mp4`; `MP4Box -boxes` (registry cross-check) | box set and sizes per path (depth-first), FullBox version/flags, decoded field values by name map (`tools/oracle_maps/mp4box_fields.json`); sample table rows. **Scope:** only boxes MP4Box decodes are compared field-by-field — the oracle subset is the key set of `mp4box_fields.json`; boxes MP4Box prints as `UnknownBox`/hex (`cclv`, `dvvC` details, `tapt` children, vendor `uuid`s) are compared by `(path, size)` only and their fields by mp4box.js/MediaInfo/mp4ff where those print them, else by the span round-trip test |
| mp4ff `mp4ff-info` ≥ 0.50 (MIT) | `go install github.com/Eyevinn/mp4ff/cmd/mp4ff-info@<pinned>` | `mp4ff-info -l all f.mp4` | box tree with field dumps, `StartPos` where printed; CENC/`senc`/`sidx`/`emsg` fields |
| MediaInfo CLI ≥ 24 (BSD-2) | `apt install mediainfo` | `mediainfo --Details=1 f.mp4` (trace with offsets), `mediainfo --Output=JSON f.mp4` (interpreted HDR/colour) | element offsets and sizes; HDR format strings (`HDR10`, `HDR10+`, `Dolby Vision, Version 1.0, dvhe.08.06, BL+RPU, HDR10 compatible`) vs `HdrMetadata.kind`/`dv_profile`/`dv_bl_compat_id` |
| mp4box.js (BSD-3) | `npm ci` in `tools/oracles/mp4boxjs/` (pinned `package-lock.json`) | `node tools/oracles/mp4boxjs/dump.js f.mp4` → JSON of `box.start`, `size`, `hdr_size`, `type`, decoded fields | offsets and header lengths of every box; field values for `colr/mdcv/clli/cclv`, `avcC/hvcC/av1C`, `sidx`, `emsg`, `tfhd/trun` |
| ffprobe (LGPL) | FFmpeg from `third_party/` | `ffprobe -v trace -i f.mp4 2>&1 | grep "type:'"` (box offsets/sizes), `ffprobe -show_packets -show_entries packet=pos,dts,pts,size,flags`, `ffprobe -show_streams -show_entries stream_side_data` | top-level and `moov` box offsets; packet pos/dts/pts vs `SampleTable`; Mastering Display / Content Light / DOVI configuration record side data |
| Bento4 `mp4dump` (GPLv2; test-time only, optional) | `apt install bento4` or prebuilt | `mp4dump --format json f.mp4` | fields for CENC boxes (`tenc`, `senc`, `pssh`), `tx3g` |
| dovi_tool / hdr10plus_tool (MIT) | prebuilt binaries | `dovi_tool info -i es.hevc -f 0`, `hdr10plus_tool extract -i es.hevc -o out.json` | RPU presence/profile, HDR10+ presence/`num_windows` per frame vs `HdrMetadata.signals` |
| mkvinfo (GPLv2, phase 4) | `apt install mkvtoolnix` | `mkvinfo -v -v -z f.mkv` | EBML element offsets, sizes, values |
| TSDuck (BSD-2, phase 4) | `apt install tsduck` | `tsanalyze --json f.ts`, `tstables --all-sections --xml` | PID list, PCR/PTS stats, PSI tables |

### 8.9.2 Golden-test procedure (chapter 14 tooling; container-specific comparison rules)

Oracle programs, normalisers, golden files and the CTest glue are owned by chapter 14 (backbone §0.10): oracle recipes §14.4.6 (MP4Box `-diso`/`-dts`/`-dnal`), §14.4.7 (`mp4ff-info -l all`), §14.4.8 (`mediainfo --Details=1`), §14.4.9 (mp4box.js), ffprobe (§14.4.1 family); normalisers `tests/oracles/normalize/{mp4box_diso,mp4ff_info,mediainfo_trace}.py` and `tests/oracles/mp4boxjs_dump.mjs` with the field maps `tests/oracles/normalize/{gpac,mp4ff}_field_map.json` (chapter 14) plus the container maps `tools/oracle_maps/*.json` contributed by WI-1.236; canonical JSON families `box-tree` and `sample-table` (§14.4 intro); goldens under `tests/golden/isobmff/` produced in the oracle image (WI-0.554/WI-0.555/WI-0.564) and compared by `ovt_add_golden_test(...)` of WI-0.556 (`OVT_UPDATE_GOLDEN=1` regenerates; mismatch prints a unified diff); the ISOBMFF suite is WI-1.571 (`golden_isobmff_<oracle>_<id>`). Known oracle disagreements live in `tests/golden/KNOWN_DIFFS.md` (WI-0.564) and are suppressed per `(oracle, path, field)`. There is no `tools/golden.py generate|compare` and no `tools/golden/normalize_*.py` (chapter 16 §16.3.9, §16.3.13); `tools/golden.py coverage` (WI-1.236) is the only chapter-8 tool and reports hand-decoder coverage against FileFormatConformance `file_features`.

What the container goldens compare (these rules are the chapter-8 contribution; the suite of WI-1.571 implements them with the chapter-14 comparer):

1. **Tree set equality:** the set of `(path, size)` from `ovt probe --boxes --expand all -f json` (`box-tree` family) equals every oracle's set (after suppressions). Missing or extra box → test fails.
2. **Offsets:** every box offset equals mp4box.js `start` and the MediaInfo trace offset; `header_length` equals mp4box.js `hdr_size` minus 4 for FullBoxes and minus 8 for sample entries (nothing is subtracted for `uuid` boxes: both count `usertype`; normalised by `tests/oracles/normalize/mp4boxjs.py`; the documented differences, including MediaInfo's 8-byte `uuid` header, live in `tests/golden/isobmff/KNOWN_DIFFS.md`) (#1321).
3. **Fields:** for every field name present in an oracle's normalised output and in OVT's `fields`, values are equal (field names mapped to ISO syntax names through the field maps, e.g. MP4Box `TrackID` → `track_ID`, `SampleCount` → `sample_count`; values: integers as decimal, fixed point as the raw integer, fourccs as strings, byte blobs as lowercase hex, booleans `0/1`). Fields OVT decodes that no oracle prints are checked by the span round-trip test (FR-CNT-002) instead.
4. **Sample table:** every row of `MP4Box -dts` (sample number, DTS, CTS, size, offset, RAP flag) equals OVT's `SampleTable` row (`sample-table` family; media times, not presentation). Additionally ffprobe `-show_packets` `pos`/`dts` match for the first 1000 packets of each track.
5. **HDR:** `HdrMetadata.kind`, `dv_profile`, `dv_bl_compat_id` and the `colr` triple equal MediaInfo JSON (`HDR_Format`, `HDR_Format_Profile`, `HDR_Format_Compatibility`, `colour_primaries`, `transfer_characteristics`, `matrix_coefficients`) via `tools/oracle_maps/mediainfo_hdr.json`.
6. **Diagnostics:** entries tagged `isobmff-broken` carry `expected.diagnostics: ["CNT-0108", ...]` in the manifest; the test asserts each expected code appears at least once and that no `Error`-severity code outside the expected list appears.
7. **Performance** (`ctest -L perf`, nightly): FR-CNT-018 timings run through the WI-0.560 harness as `bench_container_open_moov_1h` and siblings (§14.9.3), budgets in `tests/perf/budgets.json`.

### 8.9.3 Corpora (entries in the single `tests/corpora/manifest.json` of chapter 14 §14.2.4, fetched by `tools/fetch_corpora.py`, never committed)

The manifest shape is chapter 14 §14.2.4 (`entries[]` with `id`, `source`, `url`, `sha256`, `size_bytes`, `licence`, `licence_spdx`, `redistributable`, `codecs`, `containers`, `extract`, `features`, `tests`, `tags`); there are no per-directory manifests and no `--lane` flag. Container entries (WI-1.237) use `tags: ["container-smoke"]` (≤ 300 MiB, one file per feature, part of `fast`) or `["container-full"]`, `tests: ["box-tree", "sample-table", "hdr"]`, and an additional per-entry object `expected: { "format": "isobmff", "codec": "H265", "hdr_kind": "DolbyVision", "diagnostics": ["CNT-…"] }` that the container tests read (the schema of §14.2.4 allows this extra object). Fetching: `tools/fetch_corpora.py --tags container-smoke` (chapter 14 grammar; exit codes 0/2/3/4).

| Corpus | URL | Use |
|---|---|---|
| MPEG FileFormatConformance (Git LFS, BSD-3-Clear metadata; media under ISO conformance terms) | https://github.com/MPEGGroup/FileFormatConformance (`data/file_features/**` + LFS media) | per-spec feature coverage: every box/version/flag combination; the JSON `file_features` lists which boxes each file exercises — `tools/golden.py coverage` (WI-1.236) reports hand-decoder coverage against it |
| GPAC test media | https://github.com/gpac/testsuite (`media/` tree, fetched selectively: `auxiliary_files`, `isomedia`, `dash`, `cmaf`, `hevc`, `av1`, `encryption`, `hdr`) | broad quirks: QuickTime, 3GPP, HEIF, CENC, DASH |
| Bento4 test files | https://github.com/axiomatic-systems/Bento4/tree/master/Test (and https://www.bento4.com/downloads/ sample content) | CENC/PIFF/PlayReady/Widevine `pssh`, `senc`, `saio`, Smooth Streaming uuids |
| DASH-IF test vectors | https://testassets.dashif.org/ , https://dash.akamaized.net/ (e.g. `/akamai/bbb_30fps/`, `/dash264/TestCases/`) | `sidx`, `styp`, `emsg`, multi-period MPD, CMAF |
| CTA WAVE / CMAF test content | https://github.com/cta-wave/Test-Content , https://dash.akamaized.net/WAVE/ | `cmfc`/`cmf2` structural brand conformance; `tfdt`/`sidx` consistency |
| Apple HLS examples (fMP4) | https://developer.apple.com/streaming/examples/ (`bipbop_adv_example_hevc`, `bipbop_16x9`) | HLS fMP4 (`hvc1`, `tfdt`, `emsg` ID3), `#EXT-X-MAP` |
| Dolby Vision samples | Dolby developer test clips (https://professionalsupport.dolby.com/ — login; mirror pins in manifest) and Dolby Vision "Profile 5/8.1" clips from https://github.com/quietvoid/dovi_tool/tree/main/assets (tests) | `dvcC`/`dvvC`, `dvh1`/`hvc1+dvvC`, RPU NAL 62 |
| HDR10+ samples | https://github.com/quietvoid/hdr10plus_tool/tree/main/assets ; Samsung HDR10+ demo clips (https://hdr10plus.org/) | T.35 SEI detection, `mdcv`/`clli` vs SEI mismatch |
| AOM AV1 conformance / `av1-isobmff` samples | https://aomedia.org/ ; https://github.com/AOMediaCodec/av1-isobmff (test content list), https://storage.googleapis.com/aom-test-data/ (IVF, OBU Annex B / Section 5) | `av01`, `av1C.configOBUs`, IVF, raw OBU detection |
| WebM/Matroska (phase 4) | https://github.com/webmproject/libwebm/tree/main/testing/testdata ; https://github.com/Matroska-Org/matroska-test-files | EBML reader |
| MPEG-TS (phase 4) | https://github.com/tsduck/tsduck-test (`input/*.ts`) ; https://streams.videolan.org/ | PSI/PES/PCR, TR 101 290 |
| HEIF/AVIF | https://github.com/nokiatech/heif_conformance ; https://github.com/AOMediaCodec/av1-avif/tree/master/testFiles | `meta`/`iinf`/`iloc`/`ipco`/`ipma`/`iref` |
| Broken/fuzzed files (own, committed, tiny) | `tests/corpora/synthetic/isobmff-broken/` generated by `tools/make_broken.py` (invoked from `tests/corpora/synthetic/generate.py`, WI-0.553) from a 20 KiB base file: truncated at 37 offsets, size 0/1/7/0xFFFFFFFF injected, `moov` after `mdat`, overlapping boxes, `stsc` descending, `stco` beyond EOF, `ctts` v0 negative, duplicate `tkhd`, 33-deep nesting, `uuid` short, `uuid` with `size < 8` (`CNT-0106`, no recovery), non-printable types, and the three `Deep` files of chapter 14 §14.3.3 recipe 78 (`avc1` in-band SPS, `av01` temporal delimiter, `av01` unsized OBU before frame data; WI-1.222b, #803); the `CNT-0111` node-bound case (a generated file of 1 000 001 `free` boxes) runs in memory and is not committed | FR-CNT-101 (§8.1.2) and `CNT-*` code coverage; every code in §8.5 MUST be triggered by at least one file (`ctest -R diag_coverage`) |

### 8.9.4 Fuzzing targets (`core/tests/fuzz/`, libFuzzer, `OVT_ENABLE_FUZZ`)

| Target | Input | Seed corpus |
|---|---|---|
| `fuzz_isobmff_tree` | bytes → `RandomAccessFile` (memory) → `ovt_container_open` + `ovt_container_tree` + `ovt_container_expand` on every box | `tests/corpora/synthetic/isobmff-broken/` (ids `syn_mp4_broken_*`) + first 64 KiB of every corpus file |
| `fuzz_isobmff_sample_table` | same + `expand_sample_table` (#784) for every track | same |
| `fuzz_isobmff_fragments` | same + `build_fragment_timeline` | CMAF seeds |
| `fuzz_isobmff_box_decoders` (always built; selector byte → one hand decoder) and `fuzz_box_<name>` (one per hand decoder, generated into `core/tests/fuzz/gen/` by `tools/gen_fuzz_targets.py --check`; `<name>` = the fourcc lower-cased with non-alphanumerics dropped, `_<parent>` appended for a fourcc registered under two parents, e.g. `fuzz_box_hdlr_mdia`; built only with `OVT_FUZZ_PER_BOX=ON`, default OFF, because 79 decoders × 2 sanitizer executables ≈ 27 GB, #880) | payload bytes → that decoder with a synthetic `BoxContext` | payloads extracted from corpora by `tools/extract_box_payloads.py` into `corpus/isobmff_box_decoders/` and `corpus/box_<name>/` |
| `fuzz_annexb_split`, `fuzz_obu_split`, `fuzz_ivf`, `fuzz_y4m`, `fuzz_raw_format_string` | bytes | ES corpora, format strings |
| `fuzz_unit_split` | `(framing byte, nal_length_size byte, sample bytes)` | AVC/HEVC/AV1 samples |
| `fuzz_demuxer_open` | bytes → libavformat through the adapter (sanitizer build of FFmpeg) | small MP4/TS/MKV |
| `fuzz_ebml_tree`, `fuzz_mpegts` (phase 4) | bytes | MKV/TS seeds |

Every built target MUST reach 10 minutes without crash/timeout/leak under ASan+UBSan in the nightly `fuzz-smoke` lane; `-max_len=1048576`, `-timeout=10`, `-rss_limit_mb=2048`. FR-CNT-106 is met for the hand decoders by `fuzz_isobmff_box_decoders`, which runs every decoder row from the same seeds; a lane that turns `OVT_FUZZ_PER_BOX=ON` on gives each decoder its own 10 minutes (a workflow decision for the owner, #880). Seed corpora live under `core/tests/fuzz/corpus/<target>/` (chapter 14 §14.7.1), never under `seeds/`.

---

## 8.10 Work items

Common conventions for every WI below: all code is C++20 under `core/src/container/` or `core/src/demux/`, licensed LGPL-2.1-or-later; unit tests are Catch2 under `core/tests/container/` (or `core/tests/demux/`); every parser reads through `ovt::BitReader`; every WI adds its diagnostic codes to `diag_codes.inc`; acceptance tests name the Catch2 tag (`[container][isobmff]`) or the exact CLI command. "Corpus file X" means the entry with `id` X in the single `tests/corpora/manifest.json` (chapter 14 §14.2.4). Ids of the form `syn_*` are chapter 14 §14.3.3 recipes; every other id named in an acceptance test below (public-corpus files such as `cta_cmaf_video_cmfv`, `dashif_sidx_m4s`, `bento4_cenc_subsample`, `heif_heic_grid`) is added to the manifest by WI-1.237 from the sources of §8.9.3 — an acceptance test MUST NOT name a file that is in neither place.

### Phase 1 (WI-1.200 … WI-1.239)

### WI-1.200 — Create the container module skeleton and format sniffer
**Goal:** Put the `container` module, its C API surface and the format sniffer in place so later WIs only add decoders.
**Depends on:** WI-1.100 (`io::RandomAccessFile`), WI-1.102 (`BitReader`), WI-0.083 (FlatBuffers build), WI-1.512 (logging).
**Produces:** `core/include/ovt/container.h` (declarations only, copied from chapter 12 §12.3.7/§8.8 — the header text is owned and finalised by chapter 12 WI-1.511); `core/src/container/{format_sniff.cpp, container.cpp, diag_codes.inc, diagnostics.h}`; generated headers from `core/schema/ovt_container.fbs` (schema text is chapter 06 §6.4, landed by WI-0.081 — this WI does not edit it); `core/tests/container/sniff_test.cpp`.
**Interface:** backbone §0.6.1 `ovt_container_*`; §8.6.1 `sniff()`; §8.8 C functions (stubs returning `OVT_E_UNSUPPORTED` until WI-1.234). `ovt_File` is forward-declared in `container.h` and defined internally by this WI (wrapping `io::RandomAccessFile`); WI-1.511 adds `ovt/file.h` and the `ovt_file_open*` functions on that struct. `ovt_container_list_diagnostics` returns the `DiagnosticRegistry` table of `ovt_container.fbs` (chapter 06 §6.4, added by WI-1.235 (part b), #763); its data source is the C++ `ovt::container::all_diagnostics()`.
**Steps:** 1. Wire `ovt_container.fbs` (WI-0.081) into the module build and generate headers. 2. Implement `sniff()` exactly as §8.6.1 steps 1–11. 3. Implement `ovt_container_open/close/tree/expand` dispatching on `Format` to per-format readers (stubs). 4. Add `diag_codes.inc` with the X-macro and `ovt::container::diag(code)` helper; add `ovt probe --list-diagnostics` data source. 5. Tests for sniffing every manifest entry tagged `container-smoke` (chapter 14 §14.2.4; elementary streams and ISOBMFF alike) and the ISOBMFF first-box variants (`ftyp`, `moov`-first QuickTime, `styp` segment, size-0 `mdat`).
**Acceptance tests:** 1. Given every `tests/corpora/manifest.json` entry tagged `container-smoke` (chapter 14 §14.2.4; there are no per-format corpus directories), When `sniff()` runs, Then the result equals the entry's `expected.format` (`[container][sniff][needs-corpus]`). 2. Given a 7-byte file, When `ovt_container_open` runs, Then it returns `OVT_E_UNSUPPORTED` without crashing.
**Size:** M.
**Notes / pitfalls:** QuickTime files may start with `wide` or `free`; HEVC Annex B first NAL is often `VPS (32)`; do not read beyond 64 KiB in the sniffer.

### WI-1.201 — Implement the ISOBMFF box header walk with spans and truncation handling
**Goal:** Produce a complete `BoxNode` tree (no field decoding yet) for any ISOBMFF file, with exact `file_span`/`header_length` and all `CNT-01xx` diagnostics.
**Depends on:** WI-1.200, WI-0.553 (`tools/make_broken.py`).
**Produces:** `core/src/container/isobmff/box_walk.{h,cpp}`, `box_context.h` (`BoxContext`), `core/tests/container/box_walk_test.cpp`, `tests/corpora/synthetic/isobmff-broken/*` (the 13 named files of §8.9.3, about 240 KiB, committed under CC0 via `REUSE.toml` and marked `binary` in `.gitattributes`, generated with `tools/make_broken.py` of chapter 14 WI-0.553; the 37-offset truncation sweep runs in memory and is not committed).
**Interface:** §8.2.3 algorithm; §8.2.5 `BoxNode` rules; `walk_children` signature.
**Steps:** 1. Implement steps 1–3 of §8.2.3 with a hard-coded container list (`moov trak mdia minf stbl edts dinf udta mvex moof traf mfra meta ipco iprp sinf schi tref wave gmhd tapt`) until the registry (WI-1.203) replaces it. 2. Implement truncation clamp, size 0/1, `uuid`, `wide`, non-printable types, depth limit. 3. Implement `mdat`/`idat`/`free`/`skip` as Opaque. 4. Write `tools/make_broken.py` producing the §8.9.3 broken corpus from a 20 KiB base MP4. 5. Tests: sum-of-spans equals file size; every broken file yields its expected code; ASan clean.
**Acceptance tests:** 1. Given every corpus MP4, When `walk` runs, Then Σ top-level `file_span.length == file_size` and the `(path,size)` set equals `MP4Box -diso` (golden, WI-1.236) (`[container][isobmff][walk]`). 2. Given `tests/corpora/synthetic/isobmff-broken/size7_in_moov.mp4`, When walked, Then `CNT-0106` is emitted and the siblings after it are still listed. 3. Given a `moov` whose size exceeds EOF by 1000, When walked, Then `CNT-0108` is emitted and `trak` children are present.
**Size:** M.
**Notes / pitfalls:** `size == 0` only at top level; `wide` is exactly 8 bytes; never trust `largesize` without checking `≥ 16`; `__builtin_add_overflow` on every offset addition. Until WI-1.203 the walker uses a hard-coded kind table (the container list of step 1, the Opaque boxes and a short list of well-known leaves for the step 2.6 recovery); `CNT-1001` and FullBox version/flags for non-`meta` boxes wait for the registry, `meta` follows §8.2.6 rule 4 in the walker.

### WI-1.202 — Implement `FieldBuilder`, `BoxContext` propagation and the decoder registration macro
**Goal:** Give hand decoders their toolkit: span-recording field readers, grouping, derived text, context flags, and `OVT_BOX_DECODER` registration with pattern lookup.
**Depends on:** WI-1.201.
**Produces:** `core/src/container/isobmff/{field_builder.h, field_builder.cpp, box_registry.h, box_registry.cpp}`; tests `core/tests/container/field_builder_test.cpp`, `core/tests/container/registry_lookup_test.cpp`.
**Interface:** §8.2.8 `FieldBuilder`; §8.2.9 `BoxDecoder`, `RegistryEntry`, `lookup()`, `register_decoder()`, `OVT_BOX_DECODER`.
**Steps:** 1. Implement every `FieldBuilder` method; spans = `(bit_pos_before − box_start_bits, bits consumed)`. 2. Implement `materialise()` large-array policy. 3. Implement `datetime1904`, `lang_packed`, `matrix`, `fixed16_16` derivations. 4. Implement context-pattern glob matching (`*`, `*/x`, `*/x/*`, exact) with specificity ordering (more literal segments win). 5. Implement `register_decoder` and lazy join with the (hand-coded for now) entry table. 6. Unit tests with synthetic payloads, including a decoder that throws mid-way (fields before the throw kept, `CNT-1002` added).
**Acceptance tests:** 1. Given payload `00 00 00 01 00 00 00 02`, When `fb.u32("a"); fb.u32("b")`, Then spans are `{0,32}` and `{32,32}` relative to the box start plus header bits (`[container][fieldbuilder]`). 2. Given patterns `*/stsd/*` and `*/ipco` registered for `colr`, When looked up with ancestors `[meta,iprp,ipco]`, Then the `ipco` decoder is returned. 3. Given a 2000-element array, When built, Then exactly 80 element children exist and the parent `uvalue == 2000`.
**Size:** M.
**Notes / pitfalls:** `FullBox` version/flags fields must be emitted by the walker (not decoders) so every FullBox has them even with no decoder; bit spans for `u(n)` fields that cross byte boundaries are legal.

### WI-1.203 — Write `tools/gen_box_registry.py` and generate `box_registry.gen.cpp`
**Goal:** Replace the hard-coded container list with the generated registry from MP4RA CSV + FileFormatConformance JSON + `ovt_extra_boxes.json`.
**Depends on:** WI-1.202.
**Produces:** `tools/gen_box_registry.py`, `tools/mp4ra_sources.json`, `tools/registry_inputs/{ovt_extra_boxes.json, REGISTRY_DIFF.md, INPUTS.sha256}` (the `mp4ra_*.csv` and `ffc/*.json` snapshots are fetched at the pinned commits into the git-ignored `upstream/`, not committed; §8.2.10 inputs), `core/src/container/isobmff/box_registry.gen.cpp`, CI step `registry-check`, `core/tests/container/registry_gen_test.cpp`.
**Interface:** §8.2.10 inputs/outputs/algorithm; `RegistryEntry` layout.
**Steps:** 1. Write the fetch step (`--fetch`, each download into a fresh empty directory; run with `python3 -I`). 2. Parse CSVs (handle `$20`, `(c)`), parse JSON, merge extras. 3. Classify `kind`/`is_fullbox`/versions/flags per §8.2.10 step 4. 4. Emit the C++ table + brands/handlers/item types/schemes tables + header comment with input hashes. 5. Emit `REGISTRY_DIFF.md`; `--check` mode diffing the committed output. 6. Test: every fourcc used by hand decoders (grep) exists; `lookup("mvhd")` is FullBox with versions {0,1}.
**Acceptance tests:** 1. Given the committed inputs, When `python3 -I tools/gen_box_registry.py --check` runs, Then exit code 0 and no diff. 2. Given `lookup("stsd", ctx{stbl})`, When it is called, Then `kind == ContainerWithPrefix && is_fullbox`. 3. Given an unknown fourcc `zzzz`, When it is parsed, Then `lookup` returns `nullptr` and walking a box of that type yields `CNT-1001`.
**Size:** M.
**Notes / pitfalls:** The conformance JSON lists several entries per fourcc with different containers — emit one row each; a fourcc present only in MP4RA has `allowed_parents == ""` (do not emit `CNT-1013` for those); keep the generator dependency-free (stdlib only).

### WI-1.204 — Implement lazy traversal, `ovt_container_expand` and `mfro`/`mfra` location
**Goal:** Make opening a multi-GB or fragmented file fast: eager `moov`, header-only `moof`, on-demand expansion, index boxes first.
**Depends on:** WI-1.203.
**Produces:** changes in `box_walk.cpp`; `core/src/container/isobmff/lazy.{h,cpp}` (the `IsobmffReader` returned by `make_reader(Isobmff)`, mutable `ContainerTreeT` serialised on demand); tests `core/tests/container/lazy_test.cpp`; `tests/perf/core/bench_container_open_moov_1h.cpp` (per-area layout of chapter 14 §14.2.1, D14; recipe 27 when `$OVT_CORPORA_DIR` has it, else a sparse 6 GiB stand-in); fuzz target `core/tests/fuzz/fuzz_isobmff_tree.cpp` with its seeds under `core/tests/fuzz/corpus/isobmff_tree/` (PR #639). (Reduced per chapter 16 §16.3.5: the 1-hour perf file is the synthetic recipe `syn_h264_1h_1080p` of chapter 14 §14.3.3, generated by `tests/corpora/synthetic/generate.py` of WI-0.553 — no `tools/make_perf_files.py`.)
**Interface:** §8.2.4 rules 1–7; `ovt_container_expand(ovt_Container*, uint64_t box_offset)`.
**Steps:** 1. Add `expanded` flag per node and `expand(node)` that performs step 2.12 of §8.2.3. 2. Implement the `mfro` tail read (last 16 bytes) and `mfra` pre-parse. 3. `moof` policy: header walk only unless ≤ 64 `moof`s. 4. (Moved to WI-1.209 step 6, issue #630: windowed payload reads via `PagedSpan` for large leaves.) 5. Tests with byte-count assertions through a counting `RandomAccessFile` subclass (issue #630).
**Acceptance tests:** 1. Given `syn_h264_1h_1080p.mp4` (chapter 14 §14.3.3 recipe 27; `moov` first, multi-GiB `mdat`), When opened, Then fewer than 16 MiB are read (counted by the test's `RandomAccessFile` subclass, issue #630), and `bench_container_open_moov_1h` (`ctest -L perf -R container_open`) meets its budget of chapter 14 §14.9.3 (see `tests/perf/budgets.json`; D19). 2. Given a CMAF file with 3600 `moof`s, When opened, Then no `traf` child exists until `ovt_container_expand(moof_offset)` is called, after which `tfhd/tfdt/trun` appear. 3. Given a file with `moov` after a 2 GiB `mdat`, When opened, Then `CNT-0003` is emitted and tracks are present.
**Size:** M.
**Notes / pitfalls:** `ovt_container_tree` must return a **new** FlatBuffer after each expand (buffers are immutable); keep the internal tree as mutable C++ objects (`BoxNodeT`) and serialise on demand. **Status:** landed in PR #639 (lazy `moof` policy with `CNT-0007` on unexpanded nodes, `locate_mfra()` through the `mfro` tail, `fuzz_isobmff_tree`, `bench_container_open_moov_1h`). The windowed payload reads via `PagedSpan` (§8.8) are not part of this WI: WI-1.209 step 6 owns them (issue #630).

### WI-1.205 — Hand decoders, group A (file and movie level)
**Goal:** Decode every group A box of §8.3 with spans and derived values.
**Depends on:** WI-1.202.
**Produces:** `core/src/container/isobmff/decoders/movie.cpp`; tests `core/tests/container/decoders_movie_test.cpp`.
**Interface:** §8.3 group A rows; `OVT_BOX_DECODER`.
**Steps:** 1. `ftyp/styp`, `mvhd`, `tkhd` (flags, matrix derivation). 2. `tref` children, `elst`, `mdhd` (language), `hdlr` (Pascal-string quirk). 3. `vmhd/smhd/hmhd/nmhd/sthd`, `dref/url /urn `. 4. Context side-effects (`movie_timescale`, `track_timescale`, `track_id`, `handler_type`). 5. Golden field comparison for these boxes.
**Acceptance tests:** 1. Given corpus `isom_basic.mp4` (`mpegff_a1_foreman_qcif`, no `edts`), When probed, Then `mvhd.timescale`, `tkhd.track_ID`, `mdhd.language` equal the MP4Box golden, and Given `mpegff_hvc1_only`, When probed, Then `elst.entries[0].media_time` equals the MP4Box golden (17000) (`[container][decoders][movie]`; #567). 2. Given a QuickTime file with Pascal-string `hdlr.name`, When it is parsed, Then the decoded name has no leading length byte. 3. Given `tkhd.matrix` of a 90°-rotated phone video, When it is parsed, Then `derived == "rotation 90°"`.
**Size:** M.
**Notes / pitfalls:** `tkhd.duration` all-ones (0xFFFFFFFF or 2^64−1) means unknown; `elst.media_time` is in the **track** timescale while `segment_duration` is in the **movie** timescale.

### WI-1.206 — Hand decoders, group B (`stsd` and sample entries)
**Goal:** Decode `stsd` and all visual/audio/text/metadata sample entries, including the audio layout selection rule R-AUDIO, then walk their child boxes.
**Depends on:** WI-1.205.
**Produces:** `core/src/container/isobmff/decoders/sample_entries.cpp`; tests `core/tests/container/decoders_sample_entries_test.cpp`.
**Interface:** §8.3 group B rows; `ContainerWithPrefix` return offset contract (§8.2.9).
**Steps:** 1. `stsd` prefix + per-handler dispatch for unknown entry fourccs. 2. VisualSampleEntry (incl. `compressorname` counted string). 3. AudioSampleEntry ISO v0/V1, QT v1/v2 with R-AUDIO. 4. `tx3g`+`ftab`, `wvtt`+`vttC/vlab`, `stpp`, `mett`, `metx`, `urim`, `tmcd`+`name`. 5. Set `ctx.sample_entry`; set `TrackInfo.sample_entry_fourcc` later (WI-1.217). 6. Tests across ISO, QuickTime (`.mov` from iPhone), and 3GPP corpus files.
**Acceptance tests:** 1. Given an iPhone `.mov` with `mp4a` QT v1, When decoded, Then `samples_per_packet` etc. are present and `esds` is found under `wave` (`[container][decoders][stsd]`). 2. Given CMAF `hvc1` entry, When it is parsed, Then `width/height/depth` equal golden and children include `hvcC`, `colr`, `pasp`, `btrt`. 3. Given `tx3g`, When it is parsed, Then `ftab.entries[0].font` equals the mp4ff golden.
**Size:** M.
**Notes / pitfalls:** Sample entries are Boxes, not FullBoxes; some encoders write garbage in `pre_defined` — record with `CNT-1007` Info, never fail; `compressorname` is 32 bytes always.

### WI-1.207 — Hand decoders, group C part 1 (codec configuration records)
**Goal:** Decode `avcC`, `hvcC`, `av1C`, `vpcC`, `esds` (+AudioSpecificConfig), `dOps` and hand embedded parameter sets to the syntax module.
**Depends on:** WI-1.206, WI-1.108 (H.264 SPS/PPS), WI-1.112 (H.265 VPS/SPS/PPS), WI-1.116 (AV1 sequence header) — together they provide `ovt::syntax::parse_parameter_set(codec, bytes) → SyntaxNode`.
**Produces:** `core/src/container/isobmff/decoders/codec_config.cpp`; tests `core/tests/container/decoders_codec_config_test.cpp`.
**Interface:** §8.3 group C rows 1–6; `CodecPrivate` population.
**Steps:** 1. `avcC` with the profile-dependent extension (guard on remaining bytes). 2. `hvcC` general_* fields and arrays. 3. `av1C` + `configOBUs` split (OBU header walk; `CNT-1021`). 4. `vpcC`, `dOps`, `esds` descriptor loop with `mpeg4_expandable_size`, OTI/stream-type names, AudioSpecificConfig. 5. Call the syntax module for each SPS/PPS/VPS/sequence header and attach the returned tree under the field (`Field.children`). 6. Record `CodecPrivate{fourcc, bytes, box_offset}`.
**Acceptance tests:** 1. Given `syn_h264_multislice_cavlc_mp4` (chapter 14 §14.3.3 recipe 29; `avc1`, a Baseline x264 encode), When decoded, Then `AVCProfileIndication` equals the SPS child's `profile_idc` (66), `lengthSizeMinusOne == 3`, `numOfSequenceParameterSets == 1` and no `chroma_format` field exists (no High-profile extension for `profile_idc ∉ {100, 110, 122, 144}`); a second test on a High-profile `avcC` record (`profile_idc == 100`, synthetic record bytes) checks `chroma_format == 1`, the bit depths and `numOfSequenceParameterSetExt` (#675) (`[container][decoders][codec_config]`). 2. Given `hev1_main10.mp4`, When it is parsed, Then `general_profile_idc == 2`, `bitDepthLumaMinus8 == 2`, arrays contain NAL types 32,33,34. 3. Given `syn_av1_pq_hdr_obu.mp4` (chapter 14 §14.3.3 recipe 15a: the 10-bit recipe 15 stream with HDR metadata OBUs, re-muxed by MP4Box, sample entry `av01`; #675), When it is parsed, Then `high_bitdepth == 1`, `seq_level_idx_0 == 8` derived `"4.0"` (what MP4Box 2.4 reports, `av01.0.08M.10…`; a 1080p30 aomenc encode cannot reach 5.1, #689), and `configOBUs` holds exactly one sequence header OBU, every other OBU in it being a metadata OBU (the recipe's MDCV and CLLI); the `"5.1"` derivation for `seq_level_idx_0 = 13` is covered by a unit test on synthetic bytes. 4. Given `aac_lc.m4a`, When it is parsed, Then `audioObjectType == 2`, `samplingFrequencyIndex == 3 (48000)`, `channelConfiguration == 2`.
**Size:** L.
**Notes / pitfalls:** `avcC` extension bytes are absent in many files even for High profile — check `bytes_left() ≥ 4`; `hvcC.general_constraint_indicator_flags` is 48 bits — use `u(48)`; `esds` expandable sizes can be 4 bytes with `0x80` continuation; `av1C` `reserved` bits are not zero in some early encoders (Info only).

### WI-1.208 — Hand decoders, group C part 2 (colour, HDR, Dolby Vision, misc. sample-entry children)
**Goal:** Decode `btrt`, `pasp`, `clap`, `colr` (nclx/nclc/rICC/prof), `mdcv`, `clli`, `cclv`, `dvcC/dvvC/dvwC`, `fiel`, `srat`.
**Depends on:** WI-1.206.
**Produces:** `core/src/container/isobmff/decoders/colour_hdr.cpp`; tests `core/tests/container/decoders_colour_test.cpp`; `core/src/color/h273_names.cpp` (shared table of H.273 names, if not already in chapter 7's `color` module).
**Interface:** §8.3 group C rows 9–17; `colr` context patterns (`*/stsd/*` and `*/ipco`).
**Steps:** 1. `colr` with all four types and ICC header preview. 2. `mdcv`/`clli`/`cclv` with unit conversions. 3. DV record with profile/compat derivation and `CNT-5020`. 4. `pasp`/`clap`/`btrt`/`fiel`/`srat`. 5. Golden comparison vs mp4box.js for HDR boxes.
**Acceptance tests:** 1. Given `syn_h265_main10_pq_hdr.mp4` (chapter 14 §14.3.3 recipe 10, muxed with `colr`/`mdcv`/`clli` boxes written explicitly from the SEI values since #676; the `[needs-corpus]` test skips with "recipe 10 predates #676" while the manifest still carries the pre-#676 sha256, and a fast-lane synthetic-byte test built from recipe 10's values covers the decoder), When decoded, Then `colr.transfer_characteristics == 16` derived `"PQ (SMPTE ST 2084)"`, `mdcv.max_display_mastering_luminance == 10000000` derived `"1000.0 cd/m²"`, `clli.max_content_light_level == 1000` (`[container][decoders][colour]`). 2. Given a synthetic `dvvC` payload with `dv_profile == 8` and `dv_bl_signal_compatibility_id == 1` (`core/tests/container/decoders_colour_test.cpp`; no ISOBMFF profile 8 corpus entry exists, #677), When it is decoded, Then `derived` contains `"HDR10 compatible"`; and a `[needs-corpus]` check decodes the real profile 5 `dvcC` of `gpac_dolby_vision_cenc`. A later corpus recipe (an MP4Box remux of `hdr_hdr10plus_dv81` with `:dv-profile=8.1`) may replace the synthetic record. 3. Given a `.mov` with `nclc`, When it is parsed, Then three fields are decoded and no `full_range_flag` field exists.
**Size:** M.
**Notes / pitfalls:** `mdcv` primaries order in the box is as written (ST 2086 says G,B,R; some muxers write R,G,B) — record raw and let the derived text name the colour by matching known chromaticities, not by position.

### WI-1.209 — Hand decoders, group D part 1 (time-to-sample, chunk and size tables)
**Goal:** Decode `stts`, `ctts`, `cslg`, `stsc`, `stsz`, `stz2`, `stco`, `co64`, `stss`, `stps`, `sdtp` with the large-array summarisation and the `CNT-20xx` box-level checks.
**Depends on:** WI-1.204 (windowed reads).
**Produces:** `core/src/container/isobmff/decoders/sample_tables.cpp`; tests `core/tests/container/decoders_sample_tables_test.cpp`.
**Interface:** §8.3 group D rows 1–11.
**Steps:** 1. `stts/ctts` with run statistics in `derived`. 2. `stsc` monotonicity, `stsz/stz2` (nibble packing). 3. `stco/co64`, `stss/stps`, `sdtp` with `sample_count` from `ctx` (set by `stsz` decoder — order: `stsz` is read before `sdtp` because decoders run in box order; if `sdtp` precedes `stsz`, defer via a second pass flag). 4. `cslg` v0/v1. 5. Tests with a 1-hour file: arrays summarised, tree ≤ 8 MiB. 6. `PagedSpan` (§8.8) and the windowed payload reads of §8.2.3 for leaves larger than 1 MiB (`stsz`, `stco`, `co64`, `stts`, `ctts`; later `trun`, `senc`, `iloc` in their own WIs), moved here from WI-1.204 step 4 (issue #630); the table decoders read each 1 MiB window through its own `BitReader` rather than one reader over the whole `PagedSpan`, because `BitReader` is a public helper header left untouched (PR #681). The walker hands a windowed decoder the whole box payload as `BoxContext::payload_pages` (a `PagedSpan*`, valid only during the decoder call). The decoder reads it in windows of at most 1 MiB, in 64 KiB pages, builds one `BitReader` per window, and calls `FieldBuilder::rebind()` so field spans stay payload-relative. A decoder run outside the walker (tests, fuzz) has `payload_pages == nullptr` and reads through its own `BitReader`. The walker still reads the first 1 MiB for that initial `BitReader`, so a large table's first window is read twice; the open-cost bound of `lazy_test` is therefore `bytes_read < 2 MiB`.
**Acceptance tests:** 1. Given `syn_h264_1h_1080p.mp4` (chapter 14 §14.3.3 recipe 27), When the tree is serialised, Then its size ≤ 8 MiB and the `stsz` entry count equals the recipe-27 frame count (108 000) with 80 materialised children (`[container][decoders][stbl]`). 2. Given `tests/corpora/synthetic/isobmff-broken/stsc_descending.mp4` (`tools/make_broken.py`, §8.9.3), When it is parsed, Then `CNT-2003` Error. 3. Given `tests/corpora/synthetic/isobmff-broken/ctts_v0_negative.mp4`, When it is parsed, Then `CNT-2002` Warning and the offset field `ivalue < 0`.
**Size:** M.
**Notes / pitfalls:** `stz2` 4-bit entries: high nibble first; `stss` is absent when all samples are sync — do not invent one.

### WI-1.210 — Hand decoders, group D part 2 (sample groups, subsamples, auxiliary info)
**Goal:** Decode `sgpd` (all listed grouping types incl. `seig`), `sbgp`, `subs`, `saiz`, `saio` with context awareness (`stbl` vs `traf`). `padb`, `stdp` and `stsh` are phase-4 rows and belong to WI-4.214 part a (PR #947; #945 ruling).
**Depends on:** WI-1.209.
**Produces:** `core/src/container/isobmff/decoders/sample_groups.cpp`; tests `core/tests/container/decoders_sample_groups_test.cpp`.
**Interface:** §8.3 group D rows 12–20.
**Steps:** 1. `sgpd` versions 0/1/2 with per-type entry decoders and `default_length` logic. 2. `sbgp` v0/v1. 3. `subs` v0/v1 (`codec_specific_parameters` raw `u32`, #876). 4. `saiz/saio` with `aux_info_type` names.
**Acceptance tests:** 1. Given `syn_mp4_cbcs_keyrot` (`cenc_cbcs_keyrotation.mp4`, chapter 14 §14.3.3 recipe 68), When decoded, Then every `sgpd(seig)` entry shows `crypt_byte_block == 1`, `skip_byte_block == 9`, `constant_IV == 0a610676cb88f3020a610676cb88f302` and a KID equal to the two values of the recipe's crypt XML (`0123456789abcdef0123456789abcdef`, `fedcba9876543210fedcba9876543210`, rotating every 60 samples) — the generator inputs are the oracle; an mp4ff golden is optional once `tests/oracles/normalize/mp4ff_field_map.json` maps `sgpd` entries (`[container][decoders][sgpd]`, #878). 2. Two checks (#878, owner decision 2026-12-03): (a) Given the real HEVC corpus files `mpegff_alst_hvc1` and `mpegff_subs_slice_hvc1` (`sgpd(rap )` and its `sbgp`), When they are parsed, Then `num_leading_samples` and the group mapping equal the MP4Box `-diso` values (`[needs-corpus][slow]`; Mac Mini record in `docs/acceptance/wi/WI-1.210.md`); (b) Given a synthetic `sgpd` v1 with `default_length` carrying `roll`, `rap ` and the pre-roll text, When it is parsed, Then `roll_distance` and `num_leading_samples` equal the values the test wrote (no public HEVC file carries `sgpd(roll)` and MP4Box prints no `sgpd` entry fields for it; a real-file `roll` check follows as its own WI once a corpus file with `sgpd(roll)` exists). 3. Given `sgpd` v0 with grouping type `zzzz`, When it is parsed, Then `CNT-2020`.
**Size:** M.
**Notes / pitfalls:** In `traf`, `sbgp.group_description_index ≥ 0x10001` indexes the traf-local `sgpd` (index − 0x10000); `saiz.default_sample_info_size == 0` means per-sample sizes follow. `saio` in `traf`: derived text uses the moof start as base (#877). `subs.codec_specific_parameters` stays a raw `u32` (#876). The existing MP4Box and mp4ff goldens carry no `sgpd` entry fields (the mp4ff normaliser has no `sgpd` mapping yet) and no corpus file carries `roll`/`rap ` groups (`mpegff_video_cenc_roll_frag1s` has only `seig`); AT1 therefore compares against the recipe 68 inputs; AT2's oracle question is open on #878 (held for the owner).

### WI-1.211 — Hand decoders, group E part 1 (movie extends and movie fragments)
**Goal:** Decode `mvex`, `mehd`, `trex`, `leva`, `moof`, `mfhd`, `traf`, `tfhd`, `tfdt`, `trun` with flag-driven fields and the `sample_flags` bitfield.
**Depends on:** WI-1.204.
**Produces:** `core/src/container/isobmff/decoders/fragment_boxes.cpp` (box decoders of group E; distinct from the `FragmentTimeline` builder `core/src/container/isobmff/fragments.cpp` of WI-1.219); tests `core/tests/container/decoders_fragment_boxes_test.cpp`.
**Interface:** §8.3 group E rows 1–10.
**Steps:** 1. `trex` and `mdhd` fill `ctx.trex_for_track` (#670). 2. `tfhd` flags and effective defaults in derived text. 3. `trun` v0/v1 with the flag combinations; each flags value (`trex.default_sample_flags`, `tfhd.default_sample_flags`, `trun.first_sample_flags`, per-sample `sample_flags`) is a UInt leaf under its 14496-12 name (`svalue` a short summary, so the MP4Box golden's number compares) followed by a sibling group `<name>.bits` whose children `reserved`, `is_leading`, `sample_depends_on`, `sample_is_depended_on`, `sample_has_redundancy`, `sample_padding_value`, `sample_is_non_sync_sample`, `sample_degradation_priority` carry the bit spans; only materialised array entries get the group (§8.2.5, #672). 4. `tfdt`, `mfhd`, `mehd`, `leva`; the free function `check_fragment_children(BoxNodeT&)` in `decoders/fragment_boxes.h`, called by the walker after a `moof` or `traf` is walked (header walk and after `ovt_container_expand` too, never duplicating), raises `CNT-1011` (Error) when the first child of a `moof` is not `mfhd` (14496-12 §8.8.4 requires it first) or a `traf` has no `tfhd`, and sets the `moof` description to `sequence_number` (#671, PR #692). 5. Tests over CMAF and Smooth Streaming corpora.
**Acceptance tests:** 1. Given `cta_cmaf_video_cmfv` (CTA WAVE, §8.9.3), When the first `moof` is expanded, Then `tfhd.flags & 0x020000` is set, the first sample's `sample_flags.bits/sample_is_non_sync_sample == 0` (#672) and, until WI-4.214d records the `cta_cmaf_video_cmfv` mp4box.js golden (§14.4.9, #1114), `trun.sample_count` and `trun.data_offset` pass the self-consistency check (with `default-base-is-moof` the first sample starts where the following `mdat` payload does); once the golden exists the comparison against it replaces that check (owner decision 2026-12-03, #925) (`[container][decoders][moof]`). 2. Given `trun` v1 with negative offsets, When it is parsed, Then `sample_composition_time_offset.ivalue < 0`. 3. Given a `traf` without `tfhd`, When it is parsed, Then `CNT-1011` Error names `tfhd` (raised by `check_fragment_children`, #671).
**Size:** M.
**Notes / pitfalls:** `first_sample_flags` applies only to sample 0 and only when flag `0x4`; the per-sample loop reads fields in the fixed order duration, size, flags, cts — regardless of which flags are set.

### WI-1.212 — Hand decoders, group E part 2 (random access and segment index boxes)
**Goal:** Decode `mfra`, `tfra`, `mfro`, `sidx`, `ssix`, `prft`, `emsg` (v0/v1 with known schemes), `styp`.
**Depends on:** WI-1.211.
**Produces:** `core/src/container/isobmff/decoders/index_boxes.cpp`; tests `core/tests/container/decoders_index_test.cpp`.
**Interface:** §8.3 group E rows 11–17.
**Steps:** 1. `tfra` with variable-width `traf/trun/sample_number`. 2. `sidx` with absolute byte/time ranges derived. 3. `ssix`, `prft` (NTP → ISO 8601), `mfro`. 4. `emsg` v0/v1 and scheme-specific payload previews (ID3 frame ids; SCTE-35 `splice_command_type`). 5. Tests over DASH-IF segments and Apple HLS fMP4.
**Acceptance tests:** 1. Given `dashif_sidx_m4s` (DASH-IF, §8.9.3), When decoded, Then `sidx.references[k].referenced_size` and derived absolute offsets equal the `moof` offsets found by the walker for all k (`[container][decoders][sidx]`). 2. Given an HLS segment with `emsg` v1 ID3, When it is parsed, Then `scheme_id_uri == "https://aomedia.org/emsg/ID3"` and the derived preview lists `TXXX`/`PRIV` frames. 3. Given `mfra` at file end, When it is parsed, Then `mfro.size == mfra.file_span.length`.
**Size:** M.
**Notes / pitfalls:** `tfra` numbers are 1-based; `prft.ntp_timestamp` upper 32 bits are seconds since 1900 (subtract 2208988800 for Unix). `sidx`, `ssix` and `emsg` are MP4RA-only in the registry inputs and were generated as plain boxes; this WI adds them to `tools/registry_inputs/ovt_extra_boxes.json` as FullBoxes (§8.2.10, #869) and regenerates `box_registry.gen.cpp` so the walker, not the decoder, reads their `version`/`flags`.

### WI-1.213 — Hand decoders, group H (encryption) and `senc`
**Goal:** Decode `sinf/frma/schm/schi/tenc/pssh` (with the system-ID table and Widevine/PlayReady payload decoders) and `senc` with IV-size context and inference.
**Depends on:** WI-1.210, WI-1.211.
**Produces:** `core/src/container/isobmff/decoders/encryption.cpp`, `core/src/container/isobmff/decoders/pssh_systems.cpp` (`kPsshSystems[]`), minimal protobuf varint reader `core/src/container/isobmff/decoders/pb_lite.h`; tests `core/tests/container/decoders_encryption_test.cpp`.
**Interface:** §8.3 group H rows; `BoxContext.per_sample_iv_size`, `BoxContext.enc_for_track` (#794).
**Steps:** 1. `schm/frma/tenc` (+ context side effect). 2. `pssh` v0/v1, system table, Widevine protobuf fields 1–4, 6 `policy`, 7 `crypto_period_index`, 8 `grouped_license`, 9 `protection_scheme` (#795); PlayReady Object + WRMHEADER UTF-16LE (show `KID` and `LA_URL`). 3. `senc` using `enc_for_track`, with inference fallback (`CNT-6014` Info when a size fits, `CNT-6001` when none does, #794). 4. Tests over Bento4 and GPAC encrypted samples (`cenc`, `cbcs`, PlayReady, Widevine).
**Acceptance tests:** 1. Given `bento4_widevine.mp4`, When decoded, Then `pssh.SystemID` derived `"Widevine"` and the protobuf `key_id` equals `tenc.default_KID` (`[container][decoders][cenc]`). 2. Given `gpac_cbcs.mp4` first `moof` (constant IV, `Per_Sample_IV_Size == 0`), When decoded, Then `senc` entries contain only subsample pairs and Σ(clear+protected) == sample size for all samples. 3. Given `senc` in a fragment-only file without init segment, When it is parsed, Then `CNT-6001` or successful inference with `CNT-6014` noted (#794).
**Size:** M.
**Notes / pitfalls:** Protobuf wire types: field 2 `key_id` is `bytes` (wire type 2) and repeated; do not assume only one KID. PlayReady XML is UTF-16LE with BOM.

### WI-1.214 — Hand decoders, group F (metadata and HEIF item boxes)
**Goal:** Decode `meta` (ISO/QuickTime), `pitm`, `iinf/infe` (v0–v3), `iloc` (v0–v2), `iprp/ipco` properties, `ipma`, `iref`, `idat`.
**Depends on:** WI-1.208 (shared `colr`, `hvcC`, `av1C` decoders via `*/ipco` patterns).
**Produces:** `core/src/container/isobmff/decoders/meta_items.cpp`; tests `core/tests/container/decoders_heif_test.cpp`.
**Interface:** §8.3 group F rows; `meta` detection rule §8.2.6(4).
**Steps:** 1. `meta` dialect detection. 2. `iinf/infe` all versions and `fdel` extension. 3. `iloc` with variable field sizes and absolute extent spans. 4. `ipco` property set (`ispe pixi irot imir auxC rloc lsel a1op a1lx clap pasp colr hvcC av1C`), `ipma` with 7/15-bit indices, `iref` typed references, `pitm`. 5. Tests over Nokia HEIF conformance and AVIF test files.
**Acceptance tests:** 1. Given `heif_heic_grid.heic` (Nokia conformance `C007.heic`: `grid` item `1009` over four `hvc1` tiles, #904), When decoded, Then `pitm.item_ID`, `iloc` extents and `ipma` associations match `MP4Box -diso` golden and every `dimg` reference resolves (`[container][decoders][heif]`). 2. Given `avif_10bit.avif`, When it is parsed, Then `ipco/av1C.high_bitdepth == 1` and `ispe` dimensions match `ffprobe`. 3. Given a QuickTime `meta` (synthetic, no version/flags; plus an iPhone `.mov` when a corpus entry exists), When it is parsed, Then `CNT-1006` Info and `hdlr(mdta)`, `keys` and `ilst` are walked as children starting at the payload begin (§8.2.6 rule 4); the renaming of `ilst` children by key string is WI-1.215's (step 5, its AT1; #905).
**Size:** M.
**Notes / pitfalls:** `iloc` v0 has no `construction_method` (file offsets only); `ipma` indices are 1-based with 0 = none. `heif_heic_grid` maps to Nokia `C007.heic` (the manifest's earlier `C001.heic` has one `hvc1` item and no `grid`/`dimg`, #904); a HEIF/AVIF still image raises no `CNT-0004` (§8.2.3, #911).

### WI-1.215 — Hand decoders, group G (user data, iTunes `ilst`, QuickTime `keys`, `©xyz`, `chpl`, `kind`)
**Goal:** Decode `udta` children incl. iTunes and QuickTime metadata and location.
**Depends on:** WI-1.214.
**Produces:** `core/src/container/isobmff/decoders/udta.cpp`; tests `core/tests/container/decoders_udta_test.cpp`.
**Interface:** §8.3 group G rows.
**Steps:** 1. `cprt`, `kind`, `chpl`, `name`. 2. `©xyz` ISO 6709 parsing to decimal degrees. 3. QuickTime international text list atoms. 4. `ilst/*` + `data` type table + `----/mean/name`. 5. `keys` + numeric-fourcc renaming. 6. Tests on iTunes `.m4a`, Android camera `.mp4` (`com.android.version`), iPhone `.mov`.
**Acceptance tests:** 1. Given `itunes_tagged.m4a`, When decoded, Then `ilst/©nam/data.value == "Title"` with `well_known_type == 1` and `trkn` derived `"3/12"` (recipe 70 sets `track=3/12`, #936, PR #943; until the corpus file is regenerated the `trkn` half holds on a hand-built `ilst` in the fast lane and on the corpus file whenever it carries a `trkn`) (`[container][decoders][udta]`). 2. Given `pixel_camera.mp4`, When it is parsed, Then `©xyz` derived latitude/longitude equal `ffprobe` `location` tag to 4 decimals. 3. Given `nero_chapters.mp4`, When it is parsed, Then `chpl` start times derived seconds match `MP4Box -info` chapters.
**Size:** M.
**Notes / pitfalls:** `data.type_indicator` first byte is a version byte (0); the type is the low 24 bits; `©xyz` strings end with `/`.

### WI-1.216 — Hand decoders, groups K and M (`uuid` boxes and QuickTime media boxes)
**Goal:** Dispatch `uuid` by usertype (PIFF, XMP motion photo, Sony/Canon) and decode QuickTime `tapt/clef/prof/enof`, `gmhd/gmin/text`, `wave/frma/enda/chan`.
**Depends on:** WI-1.213 (PIFF reuses CENC semantics), WI-1.206 (`wave` under audio entries).
**Produces:** `core/src/container/isobmff/decoders/uuid_boxes.cpp`, `core/src/container/isobmff/decoders/quicktime.cpp`; tests `core/tests/container/decoders_uuid_qt_test.cpp`.
**Interface:** §8.3 groups K and M; `lookup_uuid()`.
**Steps:** 1. `uuid` table + decoders for PIFF `tenc/senc/tfxd/tfrf/pssh`. 2. XMP decoder with Motion Photo / GSpherical detection and derived video offset. 3. Unknown-uuid heuristics. 4. QuickTime boxes incl. `wave` terminator handling and `chan` layout tag names. 5. Tests on Smooth Streaming ISMV, Pixel Motion Photo (`MVIMG_*.jpg`-embedded MP4 and `.mp4` with XMP), iPhone `.mov`.
**Acceptance tests:** 1. Given `smooth_piff.ismv`, When decoded, Then the `uuid` nodes have descriptions `PIFF TrackEncryptionBox`/`SampleEncryptionBox` and `CNT-6010` Info (`[container][decoders][uuid]`). 2. Given `motion_photo.mp4`, When it is parsed, Then the XMP uuid derived text contains `MicroVideoOffset=<n>` with `n` equal to the value written in the XMP, and `file_size − n` is the start of the embedded video verified by the test against the fixture's layout (#898). 3. Given an iPhone `.mov`, When it is parsed, Then `tapt/clef.width` equals the display width and `wave` children include `frma`, `enda`.
**Size:** M.
**Notes / pitfalls:** The `wave` terminator is a box with type `0x00000000` — only legal inside `wave`; `chan.mChannelLayoutTag` high 16 bits are the tag, low 16 bits the channel count.

### WI-1.217 — Build `TrackInfo` from the parsed `moov`
**Goal:** Populate `TrackInfo[]` (schema chapter 06 §6.4, derivation table §8.1.3) for every `trak`, including codec mapping, `codec_string`, `codec_private` list, matrix/rotation, bitrates, encryption/fragmentation flags, references and durations.
**Depends on:** WI-1.205–1.216.
**Produces:** `core/src/container/isobmff/tracks.cpp`; tests `tracks_test.cpp`.
**Interface:** `std::vector<TrackInfoT> build_tracks(const ParsedMovie&)`; `TrackInfo` schema.
**Steps:** 1. Walk `trak`s in order; read `tkhd/mdhd/hdlr/stsd/edts/tref`. 2. Map sample entry fourcc → `Codec` (`avc1/avc2/avc3/avc4/dvav/dva1 → H264`; `hev1/hvc1/hev2/hvc2/dvhe/dvh1 → H265`; `av01/dav1 → AV1`; `vp09 → VP9`; `vvc1/vvi1 → H266`; `mp4v` with `esds` OTI 0x61/0x60 → MPEG2`; `encv/resv → by frma`). 3. `codec_private` list from children in order. 4. `is_fragmented` from `trex`, `sample_count` from `stsz` + fragments (lazy: fragments part filled by WI-1.219). 5. Tests across all corpora: every `trak` yields a `TrackInfo`.
**Acceptance tests:** 1. Given `dv_p81.mp4`, When tracks are built, Then `tracks[0].codec == H265`, `sample_entry_fourcc == "hvc1"`, `codec_private` fourccs are `["hvcC","dvvC"]` in that order (`[container][tracks]`). 2. Given `encv_cenc.mp4`, When it is parsed, Then `is_encrypted && original_format == "avc1"`. 3. Given a file with two tracks sharing `track_ID`, When it is parsed, Then `CNT-1012` on the second.
**Size:** S.
**Notes / pitfalls:** `handler_fourcc` `sbtl` (Apple) and `subt`/`text` all map to `Subtitle`/`Text`; `tmcd` → `Timecode`.

### WI-1.218 — Implement `SampleTable` expansion for `moov` tables
**Goal:** Produce per-sample DTS/CTS/offset/size/sync/groups from `stbl` with the exact formulas and overflow rules of §8.4.1.
**Depends on:** WI-1.217.
**Produces:** `core/src/container/isobmff/sample_table.cpp` (fills `SampleTable`/`GroupMembership` of chapter 06 §6.4); tests `core/tests/container/sample_table_test.cpp`; implementation of the C API `ovt_container_sample_table(ovt_Container*, int track_index, uint32_t first, uint32_t count, ovt_Buffer* out)` (declared in chapter 12 §12.3.7; `count == 0` means "to the end").
**Interface:** §8.4.1 `expand_sample_table`, `find_trak`, `slice_sample_table` (#784); formulas block.
**Steps:** 1. Steps 1–4 (durations, DTS, CTS, sizes) with checked arithmetic. 2. Step 5 chunk map. 3. Steps 6–9 (file bounds, sync, groups, descriptor index). 4. Cross-track overlap check hook for `validate.cpp`. 5. Golden comparison with `MP4Box -dts` on every non-fragmented corpus file.
**Acceptance tests:** 1. Given every non-fragmented corpus MP4, When `ovt probe --samples -t 0 --format json` runs, Then every row equals the `MP4Box -dts` golden row (`[container][sample_table][golden]`). 2. Given `syn_h264_1h_1080p`, When the sample table is expanded, Then `bench_container_sample_table_1h` meets its chapter 14 §14.9.3 budget (see `tests/perf/budgets.json`). 3. Given `syn_mp4_broken_stco_beyond_eof`, When the sample table is expanded, Then `CNT-2007` with the first offending sample index. 4. Given a `co64` chunk offset of 2^64 − 150 and 100-byte samples, When the sample table is expanded, Then `CNT-2030` names the first sample whose offset overflows and `count` is truncated to it, no UB (UBSan clean) (the `stts` sum cannot overflow under `kMaxSamples` × 2^32, so its check only guards a future raise of the bound, #785; test `sample table: 64-bit overflow stops the expansion (AT4, CNT-2030)`).
**Size:** M.
**Notes / pitfalls:** `ctts` applies in decode order; CTS is not monotonic; keep SoA vectors (`std::vector<int64_t>` etc.) and serialise once. Split per §16.2.6: part a (PR #787) the `moov` expansion with the #788 evidence bound, part b the `fuzz_isobmff_tree` call of `ovt_container_sample_table`; `CNT-2022` and `CNT-2016`/`CNT-2017` stay with the box decoders and WI-1.224 part b (#784).

### WI-1.219 — Implement `FragmentTimeline` and fragment sample appending
**Goal:** Decode all fragments of a track into `FragmentInfo/TrafInfo/TrunInfo`, apply base-offset and continuity rules, cross-check `sidx`/`mfra`, and append fragment samples to the `SampleTable`.
**Depends on:** WI-1.218, WI-1.211, WI-1.212.
**Produces:** `core/src/container/isobmff/fragments.cpp` (fills the §8.4.3 tables of chapter 06 §6.4); tests `core/tests/container/fragments_test.cpp`; implementation of the C API `ovt_container_fragments(ovt_Container*, int track_index, ovt_Job* job, ovt_Buffer* out)` (chapter 12 §12.3.7).
**Interface:** §8.4.3 algorithm steps 1–5.
**Steps:** 1. `moof`/`mdat` pairing and lazy expansion in a job with cancellation every 50 ms. 2. Defaults and base-offset rules. 3. `trun` sample loop, DTS/continuity, bounds. 4. `saio` resolution. 5. `sidx`/`mfra`/`mfhd` cross-checks. 6. Append to `SampleTable`; golden vs `MP4Box -dts` (which prints fragment samples too) and ffprobe `-show_packets pos`.
**Acceptance tests:** 1. Given `syn_mp4_frag` (init + segments of chapter 14 §14.3.3 recipe 20b) and `cta_cmaf_video_cmfv` (CTA WAVE), When the timeline is built, Then every sample `offset`/`size` equals ffprobe `pos`/`size` for the first 1000 packets; `dts` equals ffprobe `dts` (relative to the first packet, since ffprobe applies the edit-list shift) for `moov` samples and for samples of fragments whose `traf` has a `tfdt`, and samples of a `tfdt`-less fragment satisfy `dts[i] == dts[i-1] + duration[i-1]` (the §8.4.3 step 2.4 continuity that `MP4Box -dts` also follows; libavformat estimates such fragments from its own bookkeeping and differs, #791); `dts_gap == 0` for all fragments (`[container][fragments]`). The `cta_cmaf_video_cmfv` half runs once WI-1.237 makes the entry fetchable (`cmaf_concat` post step, #517, #798); until then that case skips. 2. Given `dashif_sidx_m4s`, When its fragments are parsed, Then `CNT-4030`/`CNT-4032` are **not** emitted and every `SidxRef.actual_size == referenced_size`. 3. Given a Smooth Streaming fragment with two `traf`s and no base flags, When its fragments are parsed, Then `CNT-4006` Info and offsets equal `MP4Box -dts`. 4. Given a file where the fragment with `FragmentInfo.index == 3` has a `tfdt` that jumps by 9000, When its fragments are parsed, Then `CNT-4020` names fragment index 3 (0-based `FragmentInfo.index`; the message also gives its `mfhd.sequence_number`, #774) with gap 9000.
**Size:** L.
**Notes / pitfalls:** Split per §16.2.6 into parts a (the `FragmentTimeline` builder: steps 1–5), b and c (sample appending, cross-checks, the C API; see the part PRs). `data_offset` is signed; `moof_offset` is the offset of the `moof` **header** (not payload); an empty `trun` (`sample_count 0`) is legal with `duration-is-empty`.

### WI-1.220 — Implement `EditList` and the `elst ↔ tfdt` sanity check
**Goal:** Build the presentation timeline from `elst`, map samples to presentation times, and run the CMAF edit-list sanity checks.
**Depends on:** WI-1.219.
**Produces:** `core/src/container/isobmff/edit_list.cpp` (fills `EditList`/`EditSegment`); tests `edit_list_test.cpp`.
**Interface:** §8.4.2 `build_edit_list`, `check_elst_tfdt`, `sample_presentation_time` (#793); checks `CNT-30xx`.
**Steps:** 1. Segment classification and sample range resolution via a CTS-sorted index. 2. `sample_presentation_time` with 128-bit intermediate. 3. `negative_cts_compensation` detection. 4. `elst ↔ tfdt` rules 1–4. 5. Tests: x264 default (`elst` removing 2-frame delay), QuickTime empty edit, CMAF with `elst` and without.
**Acceptance tests:** 1. Given `syn_h264_weightedpred_ltr` wrapped in MP4 by `generate.py` (x264 B-frames → `elst` removing the delay), When built, Then one `normal` segment with `media_time == CTS[0] − DTS[0]` (the B-frame delay) and `negative_cts_compensation == true` (`[container][editlist]`). 2. Given `syn_mp4_elst` (recipe 20a, 500 ms empty edit), When it is parsed, Then segments `[empty, normal]` and `sample_presentation_time(0)` equals the empty edit duration rescaled. 3. Given `syn_cmaf_bad_elst_cmfv` (hand-broken variant of `cta_cmaf_video_cmfv`, media_time ≠ tfdt+cts), When it is parsed, Then `CNT-3010`.
**Size:** S.
**Notes / pitfalls:** `elst.media_time` uses the track timescale and `segment_duration` the movie timescale — rescale with `muldiv64`; rate ≠ 1 segments are informational only and map no samples (#793).

### WI-1.221 — Implement the CENC per-sample encryption map and hex shading ranges
**Goal:** Resolve per-sample KID/IV/subsamples from `tenc`/`seig`/`senc`/`saio`/`saiz` and expose clear/protected byte ranges.
**Depends on:** WI-1.213, WI-1.219.
**Produces:** `core/src/container/isobmff/cenc.cpp` (fills `EncryptionInfo`); tests `core/tests/container/cenc_test.cpp`; implementation of the C API `ovt_container_encryption(ovt_Container*, int track_index, uint64_t first, uint64_t count, ovt_Buffer* out)` (chapter 12 §12.3.7).
**Interface:** §8.4.4 `build_encryption_map`, `sample_clear_protected_ranges`.
**Steps:** 1. Defaults + `seig` override. 2. Aux-data location for `moov` and fragment samples. 3. IV/subsample parse and the sum check. 4. Pattern expansion for `cbcs`/`cens`. 5. Golden vs `mp4ff-info -l senc:1` IVs and Bento4 `mp4dump`.
**Acceptance tests:** 1. Given `mpegff_video_cenc_128iv` (chapter 14 §14.3.5; `bento4_cenc_subsample` never existed upstream, #517), When built for samples 0..99, Then every IV equals the mp4ff golden and Σ(clear+protected) == size (`[container][cenc]`). 2. Given `syn_mp4_cenc_cbcs` (recipe 20c), When it is parsed, Then `iv == tenc.default_constant_IV` for every sample and the expanded ranges alternate 16 encrypted / 144 clear bytes within protected spans. 3. Given a sample whose first subsample of a NAL unit protects byte 0 of that NAL, When it is parsed, Then `CNT-6007`; Given a continuation subsample with `BytesOfClearData == 0`, Then no diagnostic.
**Size:** M.
**Notes / pitfalls:** For `cbcs`, the pattern restarts at each subsample's protected range; partial trailing blocks (< 16 bytes) are clear for `cbcs` and `cbc1`, protected inside a crypt run for `cenc`/`cens` (#808). `build_encryption_map` takes the walked tree and the `SampleTableT` instead of `ParsedMovie` (#784, #808); `EncryptionInfo.pssh` lists the `moov` `pssh` boxes only (the summary is WI-4.212). The WI is split per §16.2.6: part a (PR #809, merged) the `moov` samples: per-entry defaults from `sinf`/`tenc`, `seig` from the `stbl` `sgpd`/`sbgp`, aux data from `saiz`/`saio`, the constant IV for `cbcs`, `sample_clear_protected_ranges`, `Reader::encryption`, `ovt_container_encryption`, the `moov` `pssh` list, one fuzz seed and the diagnostics `CNT-6002`, `CNT-6006`, `CNT-6007` (AVC, 1-byte NAL header), `CNT-6008`, `CNT-6015`; `build_encryption_map` without a timeline. Part a meets acceptance test 1 on the 50 samples `mpegff_video_cenc_128iv` holds (the "0..99" range is clamped to the file's sample count), acceptance test 2 by the Mini record `docs/acceptance/wi/WI-1.221.md` (2026-11-22) plus an in-memory `cbcs` test, and acceptance test 3 on AVC. Part b (WI-1.221b, below; PR #1003) the fragment samples.

### WI-1.221b — CENC encryption map: fragment samples (follow-up to WI-1.221, §16.2.6)
**Goal:** Extend the encryption map of part a to fragmented movies: `traf`-level `senc`, `saio`/`saiz` and fragment-local `seig`, so that every sample of a `moof` run resolves its KID/IV/subsamples like a `moov` sample.
**Depends on:** WI-1.221 (part a), WI-1.219.
**Produces:** `core/src/container/isobmff/cenc.cpp` fragment paths (`build_encryption_map` takes a `FragmentTimeline*`); fragment cases in `core/tests/container/cenc_test.cpp`; two fragment fuzz seeds.
**Interface:** §8.4.4 `build_encryption_map`; the §8.5 codes `CNT-6001`, `CNT-6007`, `CNT-6014`.
**Steps:** 1. `traf` `senc`/`saio`/`saiz` location (WI-1.221 step 2, fragment half). 2. Fragment-local `seig` (`traf` `sgpd`/`sbgp`) overriding the `stbl` defaults. 3. IV size inference with `CNT-6014` when `tenc` and `senc` disagree, `CNT-6001` when it cannot be inferred. 4. `CNT-6007` on HEVC (2-byte NAL header, #812). 5. Two fragment fuzz seeds.
**Acceptance tests:** 1. Given a fragmented file with `traf` `senc`, When built for the samples of a run, Then every IV and subsample list equals the `senc` entry and Σ(clear+protected) == size (fragment `senc` test, `[container][cenc]`). 2. Given `mpegff_video_cenc_roll_frag1s` (chapter 14 §14.3.5), When built across fragments, Then the map agrees with the `mp4ff-info -l senc:1` golden (corpus test). 3. Given a `senc` whose IV size does not match `tenc`, When parsed, Then `CNT-6014` and the inferred size is used; Given no inferable size, Then `CNT-6001`. 4. Given an HEVC sample whose first subsample protects byte 0 or 1 of a NAL unit, When parsed, Then `CNT-6007`.
**Size:** S.
**Notes / pitfalls:** part b of a split, not a narrowing: WI-1.221 is Done only when both parts are (coordinator ruling 2026-12-06, PRs #809 and #1003); the fragment `seig` group is local to its `traf` and never leaks into the next fragment.

### WI-1.222 — Implement brand and profile checks
**Goal:** Evaluate `ftyp`/`styp` brands against the §8.4.5 check table and emit `CNT-7xxx`/`CNT-8010+` diagnostics.
**Depends on:** WI-1.220, WI-1.221.
**Produces:** `core/src/container/isobmff/brands.cpp` (`kBrandChecks[]`); tests `brands_test.cpp`.
**Interface:** `struct BrandCheck`; `ValidationLevel` gating for sample-byte checks.
**Steps:** 1. ISO/MP4/QT brand rows. 2. CMAF `cmfc/cmf2/cmfs/cmff/cmfl`. 3. DASH `dash/msdh/msix` + HLS heuristics. 4. AVC/HEVC/AV1 sample-entry rows (deep checks via unit splitter from WI-1.231). 5. MIAF/HEIF rows. 6. Tests on CTA WAVE content (must be clean) and on hand-broken variants.
**Acceptance tests:** 1. Given every CTA WAVE `cmfc` file, When validated at `Standard`, Then no `CNT-70xx` Error/Warning is emitted (`[container][brands]`; the real-asset run belongs to WI-1.237 AT4 until `cta_cmaf_video_cmfv` is fetchable, #802 — part a keeps the `[needs-corpus]` test, which skips naming WI-1.237, an in-memory clean CMAF track test and `diag_coverage`'s clean-corpus pass with the brand checks on). 2. Given `syn_mp4_broken_cmfc_two_tracks`, When it is parsed, Then `CNT-7010`. 3. Given `syn_mp4_broken_msix_without_sidx`, When it is parsed, Then `CNT-7031`. 4. Given `syn_mp4_broken_hvc1_no_ps`, When it is parsed, Then `CNT-7005`. 5. Given `syn_mp4_broken_avc1_inband_sps`, `syn_mp4_broken_av01_temporal_delimiter` and `syn_mp4_broken_av01_unsized_obu` (chapter 14 §14.3.3 recipe 78: an SPS NAL inside an `avc1` sample, an `OBU_TEMPORAL_DELIMITER` inside an `av01` sample, an unsized `OBU_METADATA` before the frame OBU), When validated at `Deep`, Then `CNT-7004`, `CNT-7008` and `CNT-7009` respectively; at `Standard` none of them (WI-1.222b, #803, #804).
**Size:** M.
**Notes / pitfalls:** Brand checks are advisory; never fail `ovt_container_open` because of them; `compatible_brands` is often padded with duplicates — deduplicate. Split per §16.2.6 (#803): part a (PR #800) every row that needs no sample bytes, with AT1–AT4; WI-1.222b the `Deep` rows `CNT-7004`/`7008`/`7009` through the WI-1.231 unit splitter, the three `make_broken.py` modes of recipe 78 and AT5.

### WI-1.222b — Deep brand checks on sample bytes (split from WI-1.222, §16.2.6)
**Goal:** Implement the §8.4.5 rows that read sample bytes (`CNT-7004`, `CNT-7008`, `CNT-7009`, #803, #804) at `ValidationLevel::Deep`.
**Depends on:** WI-1.222, WI-1.231.
**Produces:** the `Deep` checks in `core/src/container/isobmff/brands.cpp`; `tools/make_broken.py --avc1-inband-sps`, `--av01-temporal-delimiter`, `--av01-unsized-obu` (recipe 78) and their `isobmff-broken` manifest entries; tests in `brands_test.cpp`.
**Interface:** §8.4.5 `avc1` and `av01` rows; `ValidationLevel` gating.
**Steps:** 1. Walk the first 8 sync samples of each `avc1` track through the unit splitter and flag SPS/PPS NAL units (`CNT-7004`). 2. Walk `av01` samples: `OBU_TEMPORAL_DELIMITER` (`CNT-7008`), unsized non-frame OBU before any frame data (`CNT-7009`). 3. The three `make_broken.py` modes and manifest entries. 4. Tests.
**Acceptance tests:** WI-1.222 AT5.
**Size:** S.
**Notes / pitfalls:** `Standard` never reads sample bytes; an unsized frame-data OBU last in the sample is legal (#804).

### WI-1.223 — Implement `HdrMetadata` (box-level + bitstream probe)
**Goal:** Produce the HDR summary and the box-vs-bitstream mismatch diagnostics.
**Depends on:** WI-1.208, WI-1.218, WI-1.231 (unit splitter), WI-1.110 (H.264 SEI), WI-1.114 (H.265 SEI), WI-1.116 (AV1 metadata OBU).
**Produces:** `core/src/container/isobmff/hdr_summary.cpp` (fills `HdrMetadata`/`HdrSignal`); tests `core/tests/container/hdr_summary_test.cpp`; implementation of the C API `ovt_container_hdr_metadata(ovt_Container*, int track_index, ovt_Job* job, ovt_Buffer* out, ovt_ColorDescription* out_color)` (chapter 12 §12.3.7).
**Interface:** §8.4.6 algorithm; `HdrProbeOptions`.
**Steps:** 1. Box-level collection into `HdrSignal`s and the `color` struct image (`ovt_ColorDescription`). 2. Sync-sample probe through unit splitter + syntax module (SEI 137/144/T.35 HDR10+, NAL 62, AV1 metadata OBUs, VUI/color_config). 3. Classification rules 3.1–3.7. 4. Mismatch rules. 5. Golden vs MediaInfo JSON on the HDR corpus and dovi_tool/hdr10plus_tool on extracted ES.
**Acceptance tests:** 1. Given the ISOBMFF remux of `hdr_hdr10plus_dv81` that the corpus fetcher's `post` step produces (`MP4Box -add regular.mkv:dv-profile=8.1 -new hdr_hdr10plus_dv81.mp4`, the entry's primary file; the Matroska original is a WI-4.202 input, and if `hdr10plus_tool extract` finds no HDR10+ T.35 in it the fetcher first injects HDR10+ metadata into the extracted HEVC stream with `hdr10plus_tool inject` and records that recipe in the manifest entry, so no assertion is dropped, #769), When built by part b of this WI (the sync-sample probe, after WI-1.218; part a, PR #771, is the box level), Then `kind == DolbyVision`, `dv_profile == 8`, `has_hdr10plus == true`, signals include `nal_62_rpu` and `sei_t35_hdr10plus` with `sample_index == 0` (`[container][hdr]`). 2. Given `hdr_hlg_bt2020` (public HLG clip, §8.9.3), When it is probed, Then `kind == HLG`. 3. Given `syn_h265_main10_pq_hdr_mismatch` (chapter 14; `colr` BT.709 over a BT.2020 SPS), When it is probed, Then `CNT-5001` and `box_vs_bitstream_mismatch == true`. 4. Given a 2 GB file, When it is probed, Then the probe reads ≤ 16 MiB (`bytes_read` delta).
**Size:** M.
**Notes / pitfalls:** Split per §16.2.6 (PR #771): part a = steps 1, 3, 4 and 5 at box level with acceptance tests 2 and 3; part b = step 2 (the probe), the §8.4.6 `ParsedMovie` overload, `ovt_container_hdr_metadata` and acceptance tests 1 and 4, after WI-1.218. HDR10+ T.35: country `0xB5`, provider `0x003C`, provider-oriented code `0x0001`, application identifier `4`; DV RPU in HEVC is `nal_unit_type 62` with `nuh_layer_id 0`; AV1 HDR10+ uses `OBU_METADATA` type 4 with the same T.35 bytes.

### WI-1.240a — Implement `ovt_stream_color`: bitstream + container colour per stream (part a, core, §16.2.6, #1356)
**Goal:** `ovt_stream_color` (chapter 12 §12.3.8, a stub returning `OVT_E_UNSUPPORTED` until this item) returns one `ovt_ColorDescription` per stream for every input the index can read (raw Annex B H.264/HEVC, AV1 IVF/OBU, and the three codecs inside MP4, Matroska and MPEG-TS), per FR-HDR-001 and FR-HDR-002. **Split** (§16.2.6, #1356: core plus app plus tests are about 1 700 lines): part a = the core; WI-1.240b = the Studio fallback. Found while fixing #1262 (PR #1355).
**Depends on:** WI-1.223, WI-2.172, WI-1.125.
**Produces:** `core/src/color/bitstream_probe.{hpp,cpp}` (the bitstream half of `core/src/container/isobmff/hdr_summary.cpp` moved with no behaviour change: `sps_colour_h264/h265`, `colour_of(SequenceHeader)`, `sei_h264/h265` MDCV/CLL/T.35 HDR10+/Dolby readers, the AV1 metadata OBU readers; `hdr_summary.cpp` keeps calling it and its goldens stay byte-identical, golden lane in the PR), the `ovt_stream_color` implementation in `core/src/api/stream_api.cpp`, tests in `core/tests/api/`.
**Interface:** §12.3.8 `ovt_stream_color`; `ovt_ColorDescription` (unchanged); `merge_color` (`core/src/color/merge.hpp`, §7.6.3); `Container::hdr_metadata(track)`; FR-HDR-001, FR-HDR-002.
**Steps:** 1. Extract the probe core (the same refactor WI-4.217 step 1 describes; WI-4.217 consumes it). 2. Inputs: the bitstream side from the stream's own `StreamIndex` units (parameter sets before the first RAP, SEI or metadata OBUs of the first sync samples; WI-1.223 part-b bounds, 8 sync samples and 16 MiB); the container side from `Container::hdr_metadata(track)` (ISOBMFF; Matroska `Colour`/`MasteringMetadata` with the WI-4.202 model; MPEG-TS has none). 3. Merge by **reusing `merge_color`** with the probe's VUI/SEI description as `decoded` and `MergeSources{container, nullptr}`: a specified bitstream code wins, the container fills unspecified codes (primaries/transfer/matrix and `full_range` from the bitstream unless unspecified; `chroma_format`/`bit_depth` from the SPS or sequence header; MDCV and CLL as groups, SEI/OBU first; `has_hdr10plus` from any source; the Dolby Vision record over an RPU-only profile 0; no user override yet). 4. Conflicts logged, no new diagnostic code: `merge_color`'s conflict text at spdlog Warning, module `index`, once per stream, prefixed `ovt_stream_color:` (`DEC-HDR-0001` stays the decoder's, `CNT-5001` the container's). 5. Output rules: an unspecified primaries/transfer/matrix is returned as H.273 code 2, never 0; `chroma_siting` 0 = unknown; MDCV present when any of its ten values is non-zero; CLL per field (0 = absent); `struct_size` 44; no per-field source. 6. Results: `OVT_OK` after `ovt_stream_build_index`; before it `OVT_E_INVALID_ARG` with `last_error` "build the index first"; `OVT_E_UNSUPPORTED` only for a codec without a unit map (VP9, audio). Deterministic bytes (§0.7.5). 7. `ovt info` fills `tracks[].color` (WI-1.502 AT1 is run and recorded here).
**Acceptance tests:** 1. Given `core/tests/data/hdr/hdr_pq.265`, When `ovt_stream_color` runs, Then primaries 9, transfer 16, matrix 9, limited range, `mdcv_primaries` {{13250,34500},{7500,3000},{34000,16000}}, white point {15635,16450}, max 10000000, min 1, MaxCLL 1000, MaxFALL 400. 2. Given `core/tests/data/hdr/hdr_hlg.mp4` and `core/tests/data/hdr/sdr_bt709.mp4`, Then 9/18/9 and 1/1/1 with every MDCV/CLL field 0. 3. Given `syn_av1_pq_hdr_obu.ivf`, Then the MDCV and CLL values of recipe 15a, read from the metadata OBUs. 4. Given `syn_h265_main10_pq_hdr_mismatch.mp4` (`colr` 1/1/1, VUI 9/16/9), Then 9/16/9 (bitstream wins) and one `index` log line naming both triples, while `ovt probe --hdr` classifies the same file `SDR` with `CNT-5001` (the two views differ by design). 5. Given `core/tests/data/container_stream/h264.264` and `hevc.mpegts`, Then the VUI triple of the stream with every MDCV/CLL field 0. 6. Given `syn_mkv_hdr10.mkv`, Then 9/16/9 with MDCV and CLL present. 7. Given a stream before `ovt_stream_build_index`, Then `OVT_E_INVALID_ARG`; and two calls on the file of test 1 give identical 44 bytes. 8. WI-1.502 AT1: `ovt info -f json syn_h265_main10_pq_hdr.mp4` gives `tracks[0].color.transfer == 16` and no `CLI-0012`.
**Size:** M.
**Notes / pitfalls:** no public header, ABI or schema change; the `ovt_ColorDescription` struct is frozen (embedded by value in `ovt_Picture`/`ovt_MetricPlanes`). Escalate to the Fable reviewer only if the PR proposes to touch `ovt/color.h`, `ovt/index.h` or `merge.hpp` semantics.

### WI-1.240b — Studio HDR Metadata tab fallback to `ovt_stream_color` (part b, Studio, §16.2.6, #1356)
**Goal:** When a stream has no container `HdrMetadata` table (elementary stream, `OVT_E_UNSUPPORTED`, MPEG-TS), `read_hdr_metadata()` in `app/src/stream_session.cpp` calls `ovt_stream_color` through `StreamCoreApi` once the index is built, and `HdrMetadataModel` shows the FR-HDR-002 rows (primaries, transfer, matrix, range, chroma siting, MDCV, MaxCLL/MaxFALL, HDR10+ and Dolby Vision presence) with source "Bitstream". ISOBMFF and Matroska keep the table path; the #1355 sentence stays for the case where `ovt_stream_color` also returns nothing.
**Depends on:** WI-1.240a.
**Produces:** the fallback in `app/src/stream_session.cpp`, the rows in `HdrMetadataModel`, tests in `app/tests/models/` through the real sessions (the #1262 pattern).
**Interface:** §11.3 HDR Metadata tab; `StreamCoreApi`; FR-HDR-002, FR-GUI-016.
**Steps:** 1. Fallback call. 2. Rows. 3. Tests.
**Acceptance tests:** 1. Given Studio opens `core/tests/data/hdr/hdr_pq.265`, Then the Metadata tab shows transfer PQ (16), MaxCLL 1000 and MaxFALL 400, and no "No HDR metadata" text. 2. Given `core/tests/data/hdr/hdr_pq.mp4` opened after `core/tests/data/hdr/hdr_pq.265`, Then the ISOBMFF table rows (with CNT codes) replace the fallback rows.
**Size:** S.
**Notes / pitfalls:** QML and `stream_session.cpp` only; rows labelled "Bitstream" appear only when no container table exists. The `ovt info` half of the #1356 follow-up is WI-1.240c (#1554), not a second PR under this id.

### WI-1.240c — `ovt info` on raw streams and MPEG-TS: reader `track_info()` and `--full` colour (part c, §16.2.6, #1554)
**Goal:** `ovt info` lists the real tracks of elementary streams and MPEG-TS instead of `tracks: []`: every reader exposes its `ContainerTree.tracks` through `track_info()` (§8.5; Annex B and OBU gain the single record), MPEG-TS one track per PES PID; the CLI omits the fields an elementary-stream `TrackInfo` cannot fill (`timescale == 0`), with `--full` fills `tracks[n].color` from `ovt_stream_color` where no container HDR view exists, and without `--full` omits it with one `CLI-0012` (chapter 12 §12.2.1). No synthesis in `info.cpp`.
**Depends on:** WI-1.240a, WI-1.502, WI-1.125c (PR #1364, `--full` index summary: this PR branches from main after it merges, sharing `cli/src/cmd/info.cpp`, `cli/tests/cases.toml` and `cli/tests/test_info.cpp`).
**Produces:** `track_info()` overrides in the Annex B, OBU, IVF, Y4M, raw and MPEG-TS readers; the `info.cpp` rendering rules; goldens `info_hdr_pq_265_json` (plain: one track, `index 0`, `handler vide`, `codec H265`, no colour, one `CLI-0012`) and `info_hdr_pq_265_full_json` (colour from the VUI, `index_summary`); a small synthetic MPEG-TS fixture with a video and an audio PID (committed under `cli/tests/data/`, named by the PR); `ovt_container_track_info` core tests for each reader.
**Interface:** `ovt_container_track_info` keeps its signature and returns data for six more readers (the #1485 pattern); §12.2.1 and the `CLI-0012` row; no header, schema or grammar change. CLI output of raw and TS inputs changes shape (Karl FYI, 2026-12-25 standing OK).
**Steps:** 1. Reader overrides. 2. `info.cpp`: omit fields when `timescale == 0`; `--full` colour via `ovt_stream_color` for every reported video track without a container view; `CLI-0012` otherwise. 3. Goldens and core tests.
**Acceptance tests:** 1. Given `core/tests/data/hdr/hdr_pq.265`, When `ovt info --format json` runs, Then `tracks` has one entry (`index 0`, `handler vide`, `codec H265`), no `color`, one `CLI-0012`, exit 0 within the §12.2.1 budget; and with `--full`, `tracks[0].color` equals the VUI (transfer 16) and `index_summary` is present. 2. Given the synthetic TS fixture with a video and an audio PID, When `ovt info` runs, Then one track (the video PID) is listed, with `--all-tracks` two, and `tracks[].track_id` equals the PIDs. 3. Given the container goldens (`info_h264_mp4_json`, `info_three_tracks_text`, Matroska, IVF), When regenerated, Then they are unchanged byte for byte. 4. Given each of the six readers, When `ovt_container_track_info` is called, Then it returns the records of `ContainerTree.tracks` in order.
**Size:** M.
**Notes / pitfalls:** reading the colour from the first SPS without an index would fit the 200 ms budget better but needs a public-API accessor: a later owner item. One synthetic track for TS would misreport a multi-programme or video+audio file and disagree with `--track`. The HDR class of the reported colour comes from WI-1.240d's `ovt_color_hdr_kind`, so `ovt info`/`ovt hdr` and Studio print the same value (FR-GUI-101).

### WI-1.240d — `ovt_color_hdr_kind`: one HDR classifier for every container and raw streams (part d, §16.2.6, PR #1557 finding F1, #1577)
**Goal:** Studio must not derive codec facts (FR-GUI-101), and "HDR10" is one (PQ + BT.2020 + static metadata, with HDR10+ and Dolby Vision taking precedence), so a raw HEVC or AV1 HDR file today reads "Not classified (bitstream description only)" in the HDR tab and the Stream Info Format row. `ovt_ColorDescription` is frozen (embedded by value, #156), so the class cannot be appended to it: add the C function `ovt_HdrKind ovt_color_hdr_kind(const ovt_ColorDescription*)` (NULL gives `OVT_HDR_KIND_UNKNOWN`), whose `ovt_HdrKind` values are the chapter 6 §6.4 `HdrKind` values, backed by one classifier in `core/src/color/` that the ISOBMFF summary (`hdr_summary.cpp`), the Matroska model (`matroska_model.cpp`) and the raw-stream path all use, so the three agree.
**Depends on:** WI-1.240a.
**Produces:** `ovt_color_hdr_kind` in `core/include/ovt/color.h` (public header: the Fable reviewer takes the PR); `core/src/color/hdr_kind.{hpp,cpp}`; the ISOBMFF and Matroska classifiers replaced by calls to it (or a test that the three agree on the corpus HDR fixtures: HDR10, HDR10+, HLG, DV 8.1, PQ without statics, SDR); the Studio rows (HDR tab, Stream Info Colour Format) showing the core's class. Printing the class in `ovt hdr`/`ovt info` moves to a later CLI item (Fable ruling on PR #1658): their JSON has no kind field today, and adding one changes the CLI schema and goldens.
**Interface:** `core/include/ovt/color.h` gains the enum `ovt_HdrKind` and the function `ovt_HdrKind ovt_color_hdr_kind(const ovt_ColorDescription*)` (additive; `ovt_ColorDescription` unchanged; chapter 12 §12.3.12); `HdrKind` (chapter 6 §6.4) and the §8.4.6 classification rules; FR-HDR-002, FR-GUI-101.
**Steps:** 1. Shared classifier with the §8.4.6 rules. 2. C function. 3. ISOBMFF and Matroska front ends call it. 4. Studio shows it (the CLI part moves to a later item). 5. Tests.
**Acceptance tests:** 1. Given the corpus HDR fixtures (HDR10, HDR10+, HLG, DV 8.1, PQ without statics, SDR), When `ovt_color_hdr_kind` runs on each merged description, Then the kinds equal the ISOBMFF summary's `kind` for the same files and the Matroska model's class for their remuxes. 2. Given `core/tests/data/hdr/hdr_pq.265` in Studio, Then the HDR tab and the Stream Info Format row read the core's class (`HDR10`); the comparison with `ovt hdr --format json` moves with the CLI part to a later item. 3. Given the chapter 14 `hdr` goldens, When regenerated, Then they are unchanged.
**Size:** S.
**Notes / pitfalls:** this covers the classification part of what WI-4.217 would otherwise have brought to Matroska and MPEG-TS; WI-4.217's front ends feed the merged description to the same classifier and add no classification of their own.

### WI-1.224 — Implement the validation driver, diagnostics table and broken-corpus coverage test
**Goal:** Wire all `CNT-xxxx` checks into `validate(ParsedMovie&, ValidationLevel)` and prove every code is reachable.
**Depends on:** WI-1.218, WI-1.219, WI-1.220, WI-1.221, WI-1.222, WI-1.223.
**Produces:** `core/src/container/isobmff/validate.cpp`; complete `diag_codes.inc`; `core/tests/container/diag_coverage_test.cpp`; `isobmff-broken` entries in `tests/corpora/manifest.json` with `expected.diagnostics` (§8.9.3).
**Interface:** §8.5 table; `ValidationLevel {Quick, Standard, Deep}`.
**Steps:** 1. Required/duplicate box checks (`CNT-1011/1012`), allowed-parent check (`CNT-1013`), size checks (`CNT-1014/1015`). 2. Cross-track overlap (`CNT-2016`), `mdat` containment (`CNT-2017`). 3. Level gating and job integration for `Deep`. 4. Extend `make_broken.py` until every code in §8.5 has a triggering file. 5. `ovt probe --list-diagnostics` output test (chapter 12 §12.2.2).
**Acceptance tests:** 1. Given the broken corpus, When `ctest -R diag_coverage` runs, Then every code listed in `diag_codes.inc` that the ISOBMFF reader emits (except the phase-4 `CNT-TS-*`/`CNT-EBML-*` families) is emitted by at least one `isobmff-broken` file; the `CNT-IVF-*`, `CNT-ESB-*`, `CNT-OBU-*`, `CNT-Y4M-*`, `CNT-RAW-*` and DASH/HLS manifest families cannot come from such a file and are covered by the emitting test of their own parser WI, which the ledger `core/tests/container/diag_coverage_pending.txt` names per family, and so are the demux-layer (`CNT-09xx`, `CNT-900x`) and unit-source (`CNT-0001`) codes (ledger sections `# container_stream_test.cpp (WI-1.131)`, `# match_tracks_test.cpp (WI-1.232)`, `# unit_split_test.cpp (WI-1.231)`, #1318). Each ledger section that is named after a test file is checked: the file exists under `core/tests/` and names each of its codes; the `# no emitter yet (WI-1.224e)` section is checked the other way — none of its codes may appear in `core/src` outside `diag_codes.inc` (as `DiagCode::CNT_xxxx` or `"CNT-xxxx"`), so the first emitter forces the line to move. A code is either emitted by a committed file, or by a fixture that the coverage test generates through the same `emitted_codes()` path where a committed file would exceed 2 MB uncompressed (`CNT-0111`: `ftyp` plus 1 000 000 `free` boxes, as `box_walk_test.cpp` builds), or listed on the ledger with its owner WI and test file, and a listed code that a file now covers fails the test (#1007). 2. Given every clean corpus file, When validated at `Standard`, Then no `Error` is emitted (allow-list in `KNOWN_DIFFS.md`). 3. Given `ovt probe --list-diagnostics`, When it runs, Then output has one line per code with severity and spec reference.
**Size:** M.
**Notes / pitfalls:** `CNT-1011` must accept empty sample tables in CMAF and fragmented movies (the boxes must exist, their entry count may be 0, #766); `Deep` must be cancellable. The WI is split per §16.2.6: part a (PR #766) the driver and the `CNT-10xx`/`CNT-20xx` checks; part b (PR #1008) `CNT-2016`/`CNT-2017`, the 18 registry rows the §8.5 table listed but `diag_codes.inc` lacked (rows only, each on the ledger under its owner WI until its emitter lands), the registry-wide ledger test and the first extra broken files; part c (WI-1.224c, below) the remaining ISOBMFF numeric codes (#1007). WI-1.224 is Done only when the ledger's "ISOBMFF reader: broken file still to add" section is empty, except for a code whose emitter belongs to another open WI (for example the fragment and CENC codes of WI-1.221b, PR #1003) or WI-1.224e (§8.5 rows with no check yet, #1318), which stays on the ledger under that WI's name until that WI's PR removes the line.

### WI-1.224c — Broken-corpus coverage: remaining ISOBMFF numeric codes (follow-up to WI-1.224, §16.2.6)
**Goal:** One hand-built `isobmff-broken` file for every ISOBMFF numeric `CNT-xxxx` code still listed in the "ISOBMFF reader: broken file still to add" section of the coverage ledger after part b (about 120 codes: fragments, CENC, HEIF, brands, colour, …), so that WI-1.224 AT1 holds and the section is empty (#1007).
**Depends on:** WI-1.224 (parts a and b).
**Produces:** new recipes in `tools/make_broken.py` and `tests/corpora/synthetic/recipes.json`; `isobmff-broken` entries in `tests/corpora/manifest.json` with `expected.diagnostics`; the ledger lines removed from `core/tests/container/diag_coverage_pending.txt`.
**Interface:** §8.5 table; §8.9.3; the ledger format of part b (PR #1008).
**Steps:** 1. Group the remaining codes by box family and add one `make_broken.py` recipe per code (several PRs under the 1 500-line cap, letter suffixes continue). 2. Manifest entries with `expected.diagnostics`. 3. Remove each covered code from the ledger (the ledger test fails on a stale line). 4. Leave codes owned by another open WI (WI-1.221b, PR #1003) under that WI's name; a code this Standard-level harness cannot reach because it is reported only by a `Deep` validation or by a lazy walk is owned by the test that asserts it (for example `brands_test.cpp (WI-1.222b)` for the Deep-only brand codes, `lazy_test.cpp` for `CNT-0007`) and is listed under that test's name (Reviewer C on PR #1455).
**Acceptance tests:** 1. Given the broken corpus after this WI, When `ctest -R diag_coverage` runs, Then the ledger's ISOBMFF section lists only codes owned by another open WI, each with that WI's name, or codes reported only by a `Deep` validation or a lazy walk, each under the test file that asserts them. 2. Given every new `isobmff-broken` file, When validated at `Standard`, Then it emits its `expected.diagnostics` code and no other `Error`.
**Size:** M.
**Notes / pitfalls:** part c of a split, not a narrowing: WI-1.224 AT1 is met in parts and the shrinking ledger is the visible measure (Reviewer C ruling on #1007, 2026-12-06); keep each broken file minimal so the manifest and `expected.diagnostics` stay reviewable.

### WI-1.224d — Sample layout check over fragment samples (follow-up to WI-1.224, §16.2.6, #1317)
**Goal:** `check_sample_layout` (`core/src/container/isobmff/validate_samples.cpp`) reads the fragment-extended `SampleTable` (`build_fragments` + `append_fragment_samples`, §8.4.3) under the same `kMaxLayoutSamples` bound and cancel ticks, so that `CNT-2016` and `CNT-2017` cover fragment samples across all tracks as §8.4.1 step 6 says; today the check sees the `moov` part only, so overlapping `trun`s and fragment samples outside every `mdat` raise nothing today.
**Depends on:** WI-1.224, WI-1.219.
**Produces:** the extended `check_sample_layout`, a `tools/make_broken.py --frag-samples-overlap` recipe (two `trun`s whose data ranges overlap) with its `tests/corpora/manifest.json` entry (`expected.diagnostics` `CNT-2016`), a fast test.
**Interface:** §8.4.1 step 6, §8.5 rows `CNT-2016`/`CNT-2017`/`CNT-4021`; `Deep`/`Standard` gating unchanged; internal only.
**Steps:** 1. Build the spans from the fragment-extended table (the reader's cached fragment timeline when called through it, `lazy.cpp`). 2. `CNT-4021` precedence over `CNT-2017` for fragment samples outside every `mdat`. 3. Broken fixture, manifest entry, test.
**Acceptance tests:** 1. Given the `--frag-samples-overlap` fixture, When validated at `Standard`, Then `CNT-2016` is emitted once for the overlapping pair and no other `Error`. 2. Given a fragmented file whose `trun` sample lies outside every top-level `mdat` payload, When validated, Then `CNT-4021` is emitted and `CNT-2017` is not.
**Size:** S.
**Notes / pitfalls:** fragment samples have `chunk_index` 0 (§8.4.1), so the `moov`-only guard of PR #1103 (`chunk_index == 0 && fragment_index < 0`) must stay as the skip condition for chunkless `moov` samples only.

### WI-1.224e — Emit the §8.5 rows that have no check yet (follow-up to WI-1.224, §16.2.6, #1318)
**Goal:** Twelve §8.5 rows have a `diag_codes.inc` entry but no emitter anywhere in `core/src` (#1318, checked at `bf54b37`; #1326): `CNT-0040` (§8.1.3/§8.4.4), `CNT-1004`, `CNT-1031`, `CNT-1033`, `CNT-1034`, `CNT-1035` (§8.3 / §8.5 validation driver), `CNT-2032`, `CNT-2033` (§8.4.1), `CNT-6011`, `CNT-6012`, `CNT-6013` (§8.4.4 / §8.3.8), and `CNT-OBU-0002` (§8.6.4: the OBU reader records that both framings parse in a flag but emits no Info; reviewer D on PR #1326). Add each check to the box decoder, OBU reader or driver its §8.5 row names, with one `tools/make_broken.py` file per code, and remove the lines from the ledger's `# no emitter yet (WI-1.224e)` section.
**Depends on:** WI-1.224, WI-1.221.
**Produces:** the twelve checks in their §8.5 owners (`core/src/container/isobmff/` and the OBU reader), twelve `make_broken.py` recipes with `tests/corpora/manifest.json` entries (`isobmff-broken`; a tiny crafted file for `CNT-OBU-0002` that passes both framing probes), the ledger lines removed.
**Interface:** §8.5 table rows of the twelve codes; the ledger format and section checks of WI-1.224 AT1.
**Steps:** 1. Group the codes by owner (§8.1.3 walk, §8.3 box decoders, §8.4.1 sample tables, §8.4.4 CENC, §8.6.4 OBU detection). 2. One emitter and one broken file per code. 3. Ledger lines removed; the `# no emitter yet` section check passes with the section empty.
**Acceptance tests:** 1. Given the broken corpus after this WI, When `ctest -R diag_coverage` runs, Then the `# no emitter yet (WI-1.224e)` ledger section is empty and each of the twelve codes is emitted by its broken file. 2. Given every new `isobmff-broken` file, When validated at `Standard`, Then it emits its `expected.diagnostics` code and no other `Error`.
**Size:** M.
**Notes / pitfalls:** several PRs under the 1 500-line cap are fine (letter suffixes continue); a code whose §8.5 row turns out unreachable by construction is a `spec-question`, not a silent ledger line. `CNT-1004` per #1470 (driver-owned; test a bit inside the mask raises nothing and a bit outside it, `0x10` in `tkhd`, raises it once). `CNT-0040` per #1471 (box-walk finalisation; test that expanding every `moof` still counts one per encrypted track; existing tests that assert "no diagnostics" on a valid encrypted file expect exactly one `CNT-0040` per encrypted track instead; the encrypted `isobmff-broken` files gain it in `ALSO_EXPECTED` with the reason "every encrypted track carries the notice (FR-CNT-008)"). The `ovt index` exit-4 half of FR-CNT-008 is WI-1.224f. `CNT-1035` is Info per #1475 (keep the broken file, a `vide` track with flags `0x1`, and assert the Info exactly once). `CNT-2032` per #1473 (the broken file is a fragmented video track with one mid-`trun` sample of duration 0 absorbed by the next sample, so no `CNT-4020`, raising `CNT-2032` alone; a control asserts that a `moov`-only file with a zero `stts` delta raises `CNT-2001` and not `CNT-2032`).

### WI-1.224f — `ovt index` refuses an encrypted selected track (follow-up to WI-1.224, §16.2.6, #1471)
**Goal:** The second half of FR-CNT-008: `ovt index` on an encrypted selected track exits 4 (`OVT_E_UNSUPPORTED`) with an Error diagnostic and without a crash or a hang. No work item owned it (FR-CNT-008 maps to WI-1.213, WI-1.221 and WI-1.221b, none of which has the step; Reviewer C on #1471).
**Depends on:** WI-1.224e, WI-1.131.
**Produces:** the refusal in the core index entry point (`ovt_stream_open` / the index build of chapter 12 §12.3 for an ISOBMFF track whose `TrackInfo.is_encrypted` is set), its CLI mapping to exit 4 in `cli/src/cmd/index.cpp`, the Studio index job showing the refusal as the `CNT-0040` notice, and tests.
**Interface:** chapter 12 §12.2.4 (`ovt index` sentence added by pass 93), §12.3 `ovt_stream_open`; chapter 04 FR-CNT-008. The refusal lives in the core so every caller (CLI, Studio, Python binding) gets the same answer: a behaviour change of a public C API, so the PR goes to the Fable reviewer.
**Steps:** 1. Core refusal for the selected track only. 2. CLI exit 4 and Error diagnostic. 3. Studio index job surfaces the notice. 4. Tests.
**Acceptance tests:** 1. Given `syn_mp4_cenc_cbcs`, When `ovt index` runs on its encrypted track, Then it exits 4 with an Error diagnostic and no crash (FR-CNT-008). 2. Given a file whose clear track is selected while another track is encrypted, When `ovt index --track` selects the clear track, Then the index is built and exit is 0. 3. Given the same encrypted file opened in Studio, When the index job runs, Then the job ends with the refusal shown as the notice, with no crash or hang.
**Size:** S.
**Notes / pitfalls:** only the selected track counts; the refusal is reachable through the public API, so the Python binding's behaviour changes too and the PR body says so. Consequence (#1940): the index scanner on length-prefixed NALs of encrypted tracks loses its MP4Box `-dnal` cross-check (the four `nal-list` goldens of encrypted tracks are dropped, §14.4.0); the same code path is exercised by every clear track's golden, and a test-only bypass executable is not wanted.

### WI-1.224g — `ovt_container_validate` over the existing rules; drop the probe and Studio fallbacks (follow-up to WI-1.224, §16.2.6, #1485)
**Goal:** `ovt_container_validate` (chapter 12 §12.3.7) finally delivers its documented behaviour instead of `OVT_E_UNSUPPORTED`: the chapter 08 rules at `Standard` as a `DiagnosticList`, for ISOBMFF (incl. HEIF), raw OBU streams (the §8.6.4 walk, whose `CNT-OBU-0001/0003/0004` no user can see today) and MPEG-TS together, so CLI, Studio and API share one contract; `probe --validate` and the Studio Validate action consume the list and drop their tree-scan fallbacks (Fable reviewer ruling on #1485; the ruling text says "WI-1.224f", which #1471 had already taken, hence part g).
**Depends on:** WI-1.224, WI-1.227, WI-1.503, WI-1.460f.
**Produces:** the format switch in `core/src/container/validate_list.cpp` (as built by PR #1722, Fable reviewer comment 8100667474; ISOBMFF/HEIF: `validate(top_level, Standard)` over the fully expanded tree plus the node diagnostics flattened; OBU: a `FindingSink` adapter over the §8.6.4 walk; MPEG-TS: pass-through of the reader's open-time list, no new rules), the 10 000-finding cap with `CNT-0112` in `diag_codes.inc`, the comment-only hunk in `core/include/ovt/container.h` stating the status list, `cli/src/cmd/probe.cpp` reading the list (the `find()` tree scan removed) and the `--validate-level deep` `CLI-0012` Info, `app/src/models/container_tree_model.cpp` reading the list (the `SPEC-ASSUMPTION(#1433)` block removed), tests, and one `spec-question` proposing `ovt_container_validate_ex` (level and job): raised as #1719 and ruled by the Fable reviewer; the function is WI-1.224h.
**Interface:** chapter 12 §12.3.7 `ovt_container_validate` contract; §12.2.2 `--validate`/`--validate-level`; §8.5 finding cap and `CNT-0112`; §8.6.4. Signature and ABI unchanged; the header hunk is comment-only (the #1203 `decode.h` and #1397 `metric_v1.h` precedents): Level-3 allowance, the Fable reviewer reviews the hunk, the owner is told in the weekly check-in, no pre-merge hold.
**Steps:** 1. Switch and the three format cases. 2. Cap and `CNT-0112`. 3. Probe consumer and goldens. 4. Studio consumer (on the Validate worker, never the GUI thread). 5. Tests and the `_ex` spec question.
**Acceptance tests:** 1. Given `syn_mp4_frag` (chapter 14 §14.3.3), When `ovt_container_validate` runs, Then its list equals today's `probe --validate` tree-scan fallback finding for finding, and the ISOBMFF `probe --validate` goldens are byte-identical (a regenerated golden needs a stated reason in the PR body). 2. Given the generated 107 MB OBU file of #1484 with one bad length, When `ovt probe --validate` runs, Then `CNT-OBU-0003` is listed and the exit is 0; with one malformed later header, Then `CNT-OBU-0004` is listed and the exit is 5. 3. Given a hostile OBU file of 1-byte units, When validated, Then the list has exactly 10 000 entries and the last is `CNT-0112` with exact `kept`/`dropped` counts. 4. Given an `ivf` input, When `ovt probe --validate` runs, Then `ovt_container_validate` returns `OVT_E_UNSUPPORTED` and probe emits the `CLI-0012` Info as today.
**Size:** M.
**Notes / pitfalls:** exit codes are unchanged for valid files; an Error finding gives exit 5 (§12.1.3, §12.2.2) and `CNT-OBU-0001` on the first OBU still fails open with `OVT_E_UNSUPPORTED` as today; the uncancellable call is tolerable because the walk is bounded and runs off the GUI thread until WI-1.224h adds the cancellable, levelled `ovt_container_validate_ex` (#1719); `SPEC-ASSUMPTION(#1485)` in the code until this pass merges.

### WI-1.224h — `ovt_container_validate_ex`: validation level and cancellable job (follow-up to WI-1.224, §16.2.6, #1719)
**Goal:** The C API gains the levelled, cancellable variant that two spec rows already promise: `ovt_container_validate_ex(container, level, job, out)` with `ovt_ValidationLevel` `QUICK = 0`, `STANDARD = 1`, `DEEP = 2` (chapter 12 §12.3.7 contract, accepted `spec-question` #1719, Fable reviewer), so that `ovt probe --validate-level deep` runs the §8.5 Deep rows (fifteen exist for ISOBMFF; `IsobmffReader::validate(level)` already runs them internally), `quick` is a cheaper run instead of a filter, and Studio's Validate action can be cancelled. `ovt_container_validate(c, out)` stays as `_ex(c, OVT_VALIDATION_STANDARD, NULL, out)`. Not a gate item.
**Depends on:** WI-1.224g.
**Produces:** the enum and declaration in `core/include/ovt/container.h` (one new symbol in `core/ovt_core.map`/`.exports`); `core/src/container/validate_list.cpp` taking the level and the job (`Reader::run_rules(level)`; cancellation checked between boxes and between OBUs; progress as §12.3.7 says); `cli/src/cmd/probe.cpp` mapping `--validate-level` onto `level` and dropping the `deep` `CLI-0012` Info and the `quick` filter; `app/src/models/container_tree_model.cpp` passing the Validate job; the Python `Container.validate(level="standard")` binding in `python/ovt` if the binding layer exists, else a note for the Python owner; tests in `core/tests/container/` and `cli/tests/`.
**Interface:** chapter 12 §12.3.7 `ovt_container_validate_ex` contract and `ovt_ValidationLevel`; §12.2.2 `--validate-level`; §8.5 finding cap (every level) and the Deep column; §12.4 `Container.validate`. Public header and ABI addition (minor, additive): Fable implementer, Fable review, check-in item.
**Steps:** 1. Enum, declaration, exports; `ovt_container_validate` routed through `_ex`. 2. `run_rules(level)` and the job (cancellation, progress) in `validate_list.cpp`. 3. Probe mapping, Studio job, Python binding or note. 4. Tests.
**Acceptance tests:** 1. Given an `isobmff-broken` fixture with at least one Deep-only finding, When `_ex` runs at `QUICK`, `STANDARD` and `DEEP`, Then the quick list is a subset of the standard list, which is a subset of the deep list, and the Deep-only finding appears only at `DEEP`. 2. Given a job cancelled during the run, When `_ex` returns, Then the status is `OVT_E_CANCELLED` and `*out` is `{NULL, 0}`. 3. Given any fixture with §8.5 rows, When `_ex(STANDARD, NULL)` and `ovt_container_validate` run, Then the two buffers are byte-identical. 4. Given the fixture of test 1 whose Deep-only finding is an Error, When `ovt probe --validate --validate-level deep` runs, Then the exit is 5 and no `CLI-0012` Info is printed.
**Size:** M.
**Notes / pitfalls:** for OBU and MPEG-TS every level returns the Standard list (documented in the header comment, not an error); a `level` outside 0..2 is `OVT_E_INVALID_ARG`; the cap and `CNT-0112` apply at every level; the Standard list must stay byte-identical to `ovt_container_validate`'s so the ISOBMFF `probe --validate` goldens do not move; `SPEC-ASSUMPTION(#1719)` is not needed, this block is the ruling.

### WI-1.225 — Implement the IVF reader
**Goal:** Open IVF files into a `ContainerTree` + `TrackInfo` + `SampleTable`.
**Depends on:** WI-1.200.
**Produces:** `core/src/container/ivf.cpp`; tests `ivf_test.cpp`; fuzz target `fuzz_ivf`.
**Interface:** §8.6.2 header/frame layout; lazy frame children.
**Steps:** 1. Header parse with LE readers, `header_size` handling. 2. Frame walk with truncation handling. 3. `SampleTable` with timestamps and lazily-computed `is_sync`. 4. Tree nodes with fields and spans. 5. Tests on libaom test vectors.
**Acceptance tests:** 1. Given `syn_av1_gop60_1080p.ivf` (chapter 14 §14.3.3 recipe 26), When probed, Then `frame_count_actual` equals `ffprobe -count_packets` and every `offset == pos + 12` and `size` equals ffprobe `size` (ffprobe's `pos` is the 12-byte frame header, `SampleTable.offset` the payload) (`[container][ivf]`). 2. Given an IVF truncated mid-frame, When it is parsed, Then `CNT-IVF-0003` and the last sample size is clamped.
**Size:** S.
**Notes / pitfalls:** All IVF integers are little-endian; `frame_count` in the header is unreliable. Zero `timebase_numerator` or `timebase_denominator` → `TrackInfo.timescale = 0`, `duration_seconds = −1`, timestamps raw (scale 1). The last sample repeats the previous sample's duration (one tick for a one-frame stream). `is_sync` without the syntax module: a minimal OBU walk (first `OBU_FRAME`/`OBU_FRAME_HEADER`: `frame_type == KEY_FRAME` and `show_existing_frame == 0`, or `reduced_still_picture_header`) for `AV01`, the VP9 and VP8 frame-tag checks for `VP90`/`VP80`, non-sync for any other fourcc. The C entry points `ovt_container_track_info`/`ovt_container_sample_table` stay `OVT_E_UNSUPPORTED` until WI-1.217 wires them with the `ovt_Buffer` allocator; the reader exposes `TrackInfo` and `SampleTable` through the C++ `Reader`.

### WI-1.226 — Implement the Annex B start-code splitter
**Goal:** Split H.264/H.265 Annex B streams into NAL units with exact `prefix_span`/`file_span`, trailing-zero handling and `zero_byte` checks.
**Depends on:** WI-1.200.
**Produces:** `core/src/container/annexb.cpp` (also used by `unit_split.cpp`); tests `annexb_test.cpp`; fuzz `fuzz_annexb_split`; `tools/ref_annexb.py` (reference Annex B splitter in pure Python: prints one `offset,length,nal_type` line per NAL using the §8.6.3 boundary rule; the oracle of acceptance test 1 and of chapter 14 WI-1.570; D27).
**Interface:** §8.6.3 algorithm; `annexb_split(RandomAccessFile&, callback)` and an in-memory span overload.
**Steps:** 1. Windowed scanner with 4-byte carry. 2. Boundary rule (`00 00 00` / `00 00 01`) and trailing-zero strip. 3. `zero_byte` rule and `forbidden_zero_bit` check. 4. Codec sniff helper. 5. Golden vs GPAC (`MP4Box -add x.264 -new tmp.mp4` then `MP4Box -dnal 1 tmp.mp4`, which lists NAL sizes per sample) and vs a reference splitter in Python (`tools/ref_annexb.py`) on the ES corpus (ffprobe is unsuitable here: its packets are access units, not NAL units).
**Acceptance tests:** 1. Given every `.264/.265` corpus file, When split, Then NAL count and `(offset,length)` list equal `tools/ref_annexb.py` output (`[container][annexb]`). 2. Given a stream with 1000 trailing zero bytes after a NAL, When it is split into NAL units, Then the NAL length excludes them and `CNT-ESB-0002` Info appears once. 3. Given bytes `00 00 01 00 00 01 65 ...`, When it is split into NAL units, Then `CNT-ESB-0003` for the empty NAL.
**Size:** S.
**Notes / pitfalls:** `00 00 03` is an EPB, never a boundary; `00 00 02` cannot occur inside a NAL; `cabac_zero_word`s (`0x0000`) are escaped to `00 00 03`, so a NAL that ends with them ends in `0x03` (non-zero) and the trailing-zero strip rule holds.

### WI-1.227 — Implement raw AV1 OBU stream detection and reader (Section 5 and Annex B)
**Goal:** Detect and walk `.obu` files in both framings, producing TU/FU/OBU nodes and a `SampleTable` with one sample per temporal unit; re-frame Annex B OBUs for the plugin ABI.
**Depends on:** WI-1.200.
**Produces:** `core/src/container/obu.cpp`; tests `obu_test.cpp`; fuzz `fuzz_obu_split`.
**Interface:** §8.6.4 heuristic and tree; re-framing contract used by `ovt_stream_unit_bytes`.
**Steps:** 1. `leb128` and OBU header parsing (shared with `unit_split.cpp`). 2. Detection steps 1–3. 3. Section 5 walk grouping OBUs into TUs at each `OBU_TEMPORAL_DELIMITER`. 4. Annex B walk with `temporal_unit_size/frame_unit_size/obu_length`. 5. Re-framing into scratch with `obu_has_size_field = 1`. 6. Tests on aom test data in both framings (`av1-1-b8-01-size-16x16.obu` etc. and their Annex B conversions produced by `aomdec --annexb`).
**Acceptance tests:** 1. Given every `.obu` corpus file, When sniffed, Then `format` field equals the manifest (`section5`/`annexb`) (`[container][obu]`). 2. Given an Annex B file, When unit 0 bytes are requested, Then byte 0 has bit 1 set (`obu_has_size_field`) and a `leb128` size follows whose value equals `obu_length − header bytes`. 3. Given a Section 5 file, When it is parsed, Then the TU count equals the number of `OBU_TEMPORAL_DELIMITER` OBUs in the file.
**Size:** S.
**Notes / pitfalls:** `obu_extension_flag` adds a second header byte; `leb128` max 8 bytes; Annex B `obu_length` includes the OBU header.

### WI-1.228 — Implement the Y4M reader
**Goal:** Parse the YUV4MPEG2 header and `FRAME` markers into a `SampleTable` and `RawVideoFormat`.
**Depends on:** WI-1.200.
**Produces:** `core/src/container/y4m.cpp` (fills `RawVideoFormat`, chapter 06 §6.4); tests `y4m_test.cpp`; fuzz `fuzz_y4m`.
**Interface:** §8.6.5 tags and `C` table.
**Steps:** 1. Header tag parser (unknown tags kept as fields). 2. `C` → format mapping incl. `XCOLORRANGE`. 3. Frame walk with magic verification. 4. Tree and `TrackInfo`. 5. Tests on `ffmpeg -f lavfi -i testsrc` generated files for every `C` value.
**Acceptance tests:** 1. Given the first 30 frames of `src_1080p_10bit.y4m` (chapter 14 §14.3.3 source recipe; `C420p10`), When probed, Then `frame_count == 30`, `bit_depth == 10`, `chroma_format == 1`, `frame_bytes == 1920·1080·2·1.5` (`[container][y4m]`). 2. Given a corrupted 5th `FRAME` magic, When it is parsed, Then `CNT-Y4M-0003` and `frame_count == 4`.
**Size:** S.
**Notes / pitfalls:** Frame-level tags (`FRAME Ixx`) exist; the header line may exceed 1 KiB with `X` comments — cap at 64 KiB.

### WI-1.229 — Implement raw YUV opening: format grammar, heuristics, sidecar and C API
**Goal:** Open `.yuv` files with a parsed `pix_fmt` string from sidecar/CLI/filename/size heuristics.
**Depends on:** WI-1.228 (shares `RawVideoFormat`).
**Produces:** `core/src/container/rawyuv.cpp`, `pix_fmt_grammar.cpp`; `core/schema/raw_sidecar.schema.json`; implementation of `ovt_container_open_format(…, "raw", raw_format, …)` (chapter 12 §12.3.7); tests `core/tests/container/rawyuv_test.cpp`; fuzz `core/tests/fuzz/fuzz_raw_format_string.cpp`.
**Interface:** §8.6.6 grammar, priority list, `frame_bytes` formula.
**Steps:** 1. Grammar parser → `RawVideoFormat` (exhaustive tests). 2. Sidecar read/write (write path for the GUI). 3. Filename regexes + size heuristic + ranking. 4. `ovt_container_open_format("raw")` and candidate list output (`ovt probe --raw-candidates`, chapter 12 §12.2.2). 5. Tests with files named per the heuristics.
**Acceptance tests:** 1. Given `foo_1920x1080_yuv420p10le.yuv` of exactly 30 frames, When opened without sidecar, Then candidates[0] is `1920x1080 yuv420p10le` with `frame_count 30` (`[container][raw]`). 2. Given `--raw-format 1280x720:nv12:30000/1001` (chapter 12 §12.1.5), When the raw input is opened with it, Then `frame_bytes == 1382400`. 3. Given a sidecar with `header_bytes: 64`, When the raw input is opened with it, Then sample 0 `offset == 64`.
**Size:** S.
**Notes / pitfalls:** 10-bit planar formats store 16-bit little-endian samples (2 bytes per sample); `p010` is semi-planar with 16-bit samples; odd widths round chroma up.

### WI-1.230 — Implement the libavformat `Demuxer` with the custom `AVIOContext`
**Goal:** Open any supported file through `RandomAccessFile`, enumerate streams, read packets, and seek.
**Depends on:** WI-1.200, WI-0.012 (FFmpeg `core` flavour from `third_party/`).
**Produces:** `core/src/demux/{demuxer.h, demuxer.cpp, avio_adapter.cpp}`; tests `core/tests/demux/demuxer_test.cpp`; fuzz `fuzz_demuxer_open`.
**Interface:** §8.7.1 `Demuxer`, `StreamInfo`, `Packet` (without `units` until WI-1.231); §8.7.2 adapter; §8.7.5 `seek_to_time`.
**Steps:** 1. Adapter read/seek callbacks and option dictionary per format. 2. `open`, `streams()`, `select_streams`, `read_packet` with `AVPacket` lifetime management (`av_packet_unref` on next call). 3. `seek_to_time`. 4. Codec id mapping. 5. Tests: packet count equals `ffprobe -count_packets` for every corpus file; Android-style `pread` file wrapper exercised.
**Acceptance tests:** 1. Given every corpus MP4/IVF/ES/Y4M, When all packets are read, Then the count equals `ffprobe -count_packets` and every `Packet.file_pos` equals ffprobe `pos` (`[demux]`); for an entry whose manifest carries `expected.demux = {packets, error}` (a file the pinned libavformat cannot read to the end, e.g. `mpegff_FX_VY_9436R_3_qhd`: CENC with key rotation, 216 of 483 samples before `hit EOF while reading sub-sample encryption info`), the sweep asserts exactly that packet count, `file_pos` parity for those packets and then a read error of that `ovt_status` class, so an FFmpeg bump that reads more or fewer packets turns the test red (#558); for an entry whose manifest carries `expected.demux_unprobed` (ffprobe fails outside libavformat, e.g. a decoder it cannot open, while the pinned libavformat reads the file to the end; never together with `expected.demux`), the sweep asserts ffprobe's recorded failure (non-zero exit, the recorded `reason` in its stderr) and compares the packets with the entry's sample tables instead: the Demuxer reads to the end with the recorded stream and per-stream packet counts and the per-stream packet count equals the `stsz`/`stz2` sample count, every packet's `file_pos` equals the `stco`/`co64` + `stsc` offset and its `dts` equals the `stts` decode time of Role A's `SampleTable` less the first-edit shift libavformat applies with `advanced_editlist` off (the first non-empty `elst` entry's `media_time` minus a leading empty edit's duration rescaled to the track timescale, taken from the file's own `elst` through `ovt_container_edit_list`) (accepted `spec-question` #1750, Fable reviewer; an ffprobe on another libavformat keeps the "not compared" warning; a later FFmpeg that opens the file turns the test red and the entry returns to plain parity with the pin bump). 2. Given `seek_to_time(ts=30 s, backward)`, When it is called, Then the next packet is a keyframe with `pts ≤ 30 s`. 3. Given a 0-byte file, When it is opened, Then `open` returns `OVT_E_CORRUPT` or `OVT_E_UNSUPPORTED` without leaking (`valgrind`/LSan clean).
**Size:** M.
**Notes / pitfalls:** The probe allow-list of §8.7.2 rule 5 applies to `""` and `annexb` hints (#759); never insert bitstream filters; set `AVFMT_FLAG_GENPTS` only for TS; `avformat_close_input` before freeing the AVIO buffer (`av_freep(&ctx->buffer)` then `avio_context_free`).

### WI-1.231 — Implement the unit splitter (length-prefixed, Annex B, AV1 OBU)
**Goal:** Convert a container sample into plugin-ABI units per §8.7.4, shared by Role A and Role B.
**Depends on:** WI-1.226, WI-1.227.
**Produces:** `core/src/demux/unit_split.{h,cpp}`; tests `unit_split_test.cpp`; fuzz `fuzz_unit_split`; `tools/extract_samples.py` (`--track n --samples <sel> f.mp4 -o dir/`: writes each container sample's raw bytes as `sample_<n>.bin` plus `samples.json` with `{index, offset, size, nal_length_size, nal_count}` computed by the script itself from `stsz`/`stz2`, `stsc`, `stco`/`co64` and `avcC`/`hvcC` in plain Python with its own length walk (no MP4Box on the CI runners; fragmented files are rejected for now), used to build the unit-splitter test inputs; D27).
**Interface:** §8.7.4 `split_units`, `Framing`, `SplitResult`; `Packet::unit_bytes`.
**Steps:** 1. LengthPrefixed with `nal_length_size` 1/2/4 and the Annex B-inside-avc1 fallback. 2. AnnexB via WI-1.226 span overload. 3. Av1Obu with last-OBU re-framing. 4. Raw. 5. Diagnostics `CNT-9001..9003`. 6. Tests with real samples extracted from corpora (`tools/extract_samples.py`).
**Acceptance tests:** 1. Given an `avc1` sample from `syn_h264_multislice_cavlc_mp4` (chapter 14 §14.3.3 recipe 29) extracted with `tools/extract_samples.py`, When split, Then units == the `nal_count` of `samples.json` (the script's independent length walk) for that sample and `unit_bytes(0)[0] & 0x1F` is a valid NAL type (no `0x00` first byte) (`[demux][unit_split]`). 2. Given an `av01` sample whose last OBU lacks a size field, When it is split, Then `rewritten == true` and re-parsing `unit_bytes(last)` yields `obu_has_size_field == 1` with the correct size. 3. Given a NAL length exceeding the sample, When it is split, Then `CNT-9001` Error and the unit is clamped.
**Size:** S.
**Notes / pitfalls:** Do **not** add start codes; AV1 TDs inside samples are a muxer bug but harmless.

### WI-1.232 — Implement track ↔ stream matching, `sample_index` mapping and `seek_to_sample`
**Goal:** Tie Role B packets to Role A samples and tracks.
**Depends on:** WI-1.230, WI-1.231, WI-1.218, WI-1.219.
**Produces:** `core/src/demux/match_tracks.cpp`, additions to `demuxer.cpp`; tests `core/tests/demux/match_tracks_test.cpp`; core function behind `ovt probe --demux-check` (chapter 12 §12.2.2; the C entry point and the `probe` wiring are WI-1.232b).
**Interface:** §8.1.4 algorithm (`match_tracks(std::vector<std::unique_ptr<TrackInfoT>>&, const Demuxer&)`); §8.7.1 `SampleMap`, `sample_map_from`, `set_sample_map`; §8.7.3 mapping; §8.7.5 `seek_to_sample` (#870).
**Steps:** 1. `match_tracks` steps 1–6 with diagnostics. 2. `sample_index` by `pos` then `dts`. 3. `seek_to_sample` incl. ES path through `StreamIndex` offsets. 4. `--demux-check` printing matches and mismatches. 5. Tests over all corpora.
**Acceptance tests:** 1. Given every corpus MP4, When `ovt probe --demux-check` runs, Then all `vide/soun/subt` tracks have `avstream_index ≥ 0` or a `CNT-0901` names them, and the §8.1.4 step 4 `codec_private` byte comparison passes for `avcC/hvcC/av1C`, or the entry's manifest `expected.cnt_0901` lists the mismatch (track, item, byte counts), which the test then requires exactly: the set of `CNT-0901` "extradata differs" findings equals the listed set, order-free, an unlisted, missing or changed finding fails, only `item: "extradata"` is pinnable, and every other entry stays at zero (accepted `spec-question` #1751, Fable reviewer) (`[demux][match]`). 2. Given `cmaf_video.cmfv`, When reading all packets, Then `sample_index` is `0,1,2,…` without gaps. 3. Given `seek_to_sample(stream, 500)`, When it is called, Then the first returned packet has `sample_index ≤ 500`, `keyframe == true`, and subsequent packets reach 500 without skipping.
**Size:** S.
**Notes / pitfalls:** libavformat may drop the first packets of a track trimmed by `elst` — keep `advanced_editlist` off; `AVStream.id` for MP4 is `track_ID`, for TS the PID. `seek_to_sample` leaves the sync sample at or before `i` as the next packet; reading forward to `i` is the caller's job (§8.7.5). The `esds` DecoderSpecificInfo comparison and the `vpcC` derived-field comparison of §8.1.4 step 4(b) are deferred (`esds` to the first audio-decoding WI, `vpcC` to the first VP9 WI that consumes it); neither raises `CNT-0901` until then, and `Opus` is skipped as §8.1.4 says (#870). `CNT-0901..0904` are added to `diag_codes.inc` with the §8.5 severities and messages.

### WI-1.232b — Expose track ↔ stream matching through `ovt_container_demux_check` and wire `ovt probe --demux-check` (follow-up to WI-1.232, §16.2.6)
**Goal:** Give the WI-1.232 core function a C entry point so `ovt probe --demux-check` stops answering `CLI-0012` ("the track to stream matching is not in this build") and reports the §8.1.4 findings instead.
**Depends on:** WI-1.232, WI-1.503.
**Produces:** `ovt_container_demux_check` in `core/include/ovt/container.h` (backbone §0.6.1, chapter 12 §12.3.7) and its implementation in `core/src/container/c_api.cpp`; the `--demux-check` branch of `cli/src/cmd/probe.cpp` (replacing the `CLI-0012` stub); tests `core/tests/container/demux_check_test.cpp`, `cli/tests/probe_demux_check_test.sh`.
**Interface:** §8.1.4 algorithm and `match_tracks` (WI-1.232, #870); chapter 08 §8.7.1 `Demuxer::open` with the container's `RandomAccessFile` and `ContainerTree.format` as hint; chapter 12 §12.2.2 `--demux-check` row and output rules (findings in the root `diagnostics`); `DiagnosticList` of chapter 06.
**Steps:** 1. `ovt_container_demux_check(ovt_Container*, ovt_Buffer* out)`: build the tracks (`build_tracks`), open the `Demuxer` over the handle's file (rule 4 of §12.3.7: not concurrent with other calls on the handle), run `match_tracks`, hand every matched track its `SampleMap` (`sample_map_from` on the reader's `SampleTable`, §8.7.3) and read every packet of the matched streams once so that `CNT-0904` is raised (#893), return the diagnostics (`match_tracks` rows, then `Demuxer::diagnostics()`) as a `DiagnosticList` (chapter 06 §6.1.1, identifier `"OVTD"`, not size-prefixed); `OVT_E_UNSUPPORTED` when the format has no libavformat demuxer in the §8.7.2 rule 5 list. 2. `ovt probe --demux-check`: call it, merge the list into `diagnostics`, drop the `CLI-0012` stub; exit code per §12.1.3 (0 unless `--validate` is also given). 3. Tests over all corpora.
**Acceptance tests:** 1. Given every corpus MP4, When `ovt_container_demux_check` runs, Then its `DiagnosticList` equals the diagnostics `match_tracks` returns for the same file followed by the sample-map pass of step 1 (the `CNT-0904` rows; #893) (`[container][demux_check]`). 2. Given `cmaf_video.cmfv` (`cta_cmaf_video_cmfv`; while that entry is unverified, #517, the fragmented `mpegff_10_fragments` stands in as in WI-1.232 acceptance test 2), When `ovt probe --demux-check --format json` runs, Then `diagnostics` holds no `CLI-0012` row and the exit code is 0 (`cli/tests/probe_demux_check_test.sh`). 3. Given `ovt probe --demux-check` on a raw `.yuv` opened with `--raw-format` (§12.1.5), When it runs, Then `OVT_E_UNSUPPORTED` is reported as one `CLI-0012` row naming the format and the other views are unaffected (#894: the core half, `ovt_container_demux_check` → `OVT_E_UNSUPPORTED` on a `raw` handle, is `[container][demux_check]`; the CLI half runs once `--raw-format` is wired into `ovt probe`).
**Size:** S.
**Notes / pitfalls:** public C header: the signature follows `ovt_container_validate` (by-value `ovt_Buffer`, rule 3b) and needs the Fable reviewer's approval (Karl's 2026-11-09 ruling); do not add a second `Demuxer` lifetime to the handle, open and close it inside the call.

### WI-1.233 — Extract `codec_private` for plugin `create()` and integrate with the plugin host
**Goal:** Extract the `avcC/hvcC/av1C` bytes (or `nullptr` for Annex B) for `ovt_AnalysisDecoderApi::create` for both unit-source policies (`resolve_codec_private()`, `annexb_parameter_sets()`); the hand-over itself into the container-backed `AnalysisSession` is WI-4.215 step 4 (#1060).
**Depends on:** WI-1.232, WI-2.150 (plugin registry).
**Produces:** `core/src/demux/codec_private.cpp`; reuses `unit_source_policy()` from `core/src/container/unit_source.cpp` (added by WI-1.131, #953); tests `codec_private_test.cpp`.
**Interface:** §8.7.6 table; backbone §0.6.2 `create(codec_private, len, threads, out)`; `CNT-0001`.
**Steps:** 1. Table rows for H264/HEVC/AV1/VP9 and Annex B detection. 2. Prefer `TrackInfo.codec_private[0]` when a tree exists. 3. Reuse `unit_source_policy(format)` and `CNT-0001` from WI-1.131 (#953). 4. Annex B parameter-set pre-push ordering helper for chapter 7. 5. Tests comparing Role A and Role B bytes.
**Acceptance tests:** 1. Given `hev1_main10.mp4`, When extracted, Then `codec_private_fourcc == "hvcC"` and bytes equal the `hvcC` payload from the tree (`[demux][codec_private]`). 2. Given `syn_h265_gop60_1080p.265` (chapter 14 §14.3.3 recipe 26, Annex B), When the demuxer opens it, Then `codec_private` is empty and the first three units pushed are VPS/SPS/PPS. 3. Given `syn_av1_gop60_1080p.ivf` (chapter 14 §14.3.3 recipe 26), When the demuxer opens it, Then `fourcc == "none"`.
**Size:** S.
**Notes / pitfalls:** libavformat `extradata` for `mov` AVC is the `avcC` payload exactly; for Matroska it is `CodecPrivate` (same bytes). Done at the extraction scope (PR #1038); passing the bytes to `create()` for container-backed streams moved to WI-4.215 step 4 (#1060, phase 4 M4.2) — low impact because the FFmpeg plugin ignores `extradata` and the Session's §7.5.3 A3 step pushes the parameter sets from the index; the `annexb` pre-push there must not duplicate A3's sets.

### WI-1.234 — Implement the byte service: page cache, `ovt_container_bytes`, `ovt_container_box_at` and the unit-bytes path
**Goal:** Provide the only byte-access path for the GUI/CLI/Python with a bounded LRU cache.
**Depends on:** WI-1.204, WI-1.231.
**Produces:** `core/src/container/byte_service.{h,cpp}`, `page_cache.{h,cpp}`; tests `byte_service_test.cpp`; CI lint `tools/lint_no_direct_file_access.py`. (`PagedSpan` is WI-1.209's, #630/#683.)
**Interface:** §8.8 C functions; `PageCache` parameters (64 × 64 KiB).
**Steps:** 1. `PageCache` with mutex, LRU, stats. 2. `ovt_container_bytes` with clipping and the 1 MiB limit. 3. `ovt_container_box_at` via interval search over the tree (binary search on sorted top-level, then descend). 4. The internal unit-bytes path `ovt::container::read_unit_bytes(PageCache&, UnitCodec, UnitLocation, ovt_Buffer* raw, ovt_Buffer* rbsp)`: raw as stored, AV1 OBU re-framed with `obu_has_size_field = 1`, RBSP via `rbsp_from_nal` for H.26x, empty for AV1/raw; WI-1.130 declares the public `ovt_stream_unit_bytes` in `ovt/index.h` (#642) and calls it with the unit's offset and length from the index (#683). 5. Lint script for `app/` and `python/`. 6. `ovt_container_stats_json` (`{"hits":..,"misses":..,"bytes_read":..}` from the page cache); `ovt_container_segment_for_offset` stays `OVT_E_UNSUPPORTED` until WI-4.210.
**Acceptance tests:** 1. Given a 4 GiB file, When 10 000 random `ovt_container_bytes(offset, 16)` calls run, Then RSS growth ≤ 8 MiB and hit rate ≥ 90 % for sequential rows (`[container][bytes]`). 2. Given `ovt_container_bytes(size − 5, 16)`, When it is called, Then `out.size == 5` and `OVT_OK`. 3. Given an offset inside `moov/trak[0]/tkhd`, When `ovt_container_box_at` runs, Then it returns the `tkhd` offset with depth 2. 4. Given `grep -rn "mmap\|QFile::map" app/ python/`, When it runs, Then no match (CI lint).
**Size:** S.
**Notes / pitfalls:** every `ovt_Buffer` filled by the byte service is caller-owned (`ovt_buffer_free`, chapter 12 §12.3.1 rule 3a) — the page cache is never exposed by pointer; the thread-safety exception of §8.8 is documented in §8.8 and `container/byte_service.h`, and the doc comment in the public `core/include/ovt/container.h` is folded into the next PR that touches that header (#683).

### WI-1.235 — Add `ovt probe` container subcommand hooks
**Goal:** Expose every container view on the CLI as JSON and text.
**Depends on:** WI-1.224, WI-1.232, WI-1.234, WI-1.500.
**Produces:** `cli/src/cmd/probe.cpp`; `docs/spec/12-cli-and-api.md` cross-reference; tests `cli/tests/probe_test.sh`.
**Interface:** the `ovt probe` grammar is chapter 12 §12.2.2 (`--boxes`, `--tracks`, `--samples`, `--fragments`, `--edits`, `--enc`, `--hdr`, `--brands`, `--validate`, `--validate-level`, `--list-diagnostics`, `--demux-check`, `--raw-candidates`, `--bytes`, `--expand`, `-t`, `--format`); exit codes are chapter 12 §12.1.3 (an `Error`-severity diagnostic → exit 5 `CORRUPT` only with `--validate`; otherwise 0 with the diagnostics in the output). This WI delivers the core functions behind those flags: `ovt_container_expand_all`, the diagnostics-registry dump (`ovt_container_list_diagnostics`, chapter 12 §12.3.7) and the `--bytes` hex helper over `ovt_container_bytes`.
**Steps:** 1. `ovt_container_expand_all` (DFS over the lazy tree in a job, cancellation every 50 ms). 2. `ovt_container_list_diagnostics` from `diag_codes.inc` (one row per code: code, severity, message template, spec reference). 3. Hex helper (`--bytes OFFSET:LEN` → 16-bytes-per-row dump with offsets and ASCII column) over `ovt_container_bytes`. 4. Text-tree line format of chapter 12 §12.2.2 documented in `docs/spec`. 5. Unit tests for the three functions.
**Acceptance tests:** 1. Given any corpus MP4, When `ovt_container_expand_all` runs, Then no `BoxNode` outside `mdat` carries `CNT-0007` (`[container][probe]`). 2. Given `ovt_container_list_diagnostics`, When it is called, Then the buffer is a `DiagnosticRegistry` (chapter 06 §6.4) listing every code of `diag_codes.inc` exactly once, in file order, with severity, message template and spec reference, and its entry count equals the registry size (#763: the registry grows with the container work items; that every §8.5 code is present is WI-1.234 AT1, checked once the last container work item has merged). (Tests of the subcommand itself are WI-1.503, chapter 16 §16.3.8.)
**Size:** S.
**Notes / pitfalls:** Text mode (chapter 12 §12.2.2) prints `fourcc @offset +size [vN f=…]` per node with indentation = depth × 2 so goldens are diffable. **Overlap:** this WI delivers only the C++/C functions the CLI calls (`ovt_container_expand_all`, the diagnostics-registry dump, the `--bytes` hex helper of the byte service) and the `docs/spec` cross-reference; WI-1.503 owns `cli/src/cmd/probe.cpp`; acceptance tests 1–2 move to WI-1.503. See chapter 16 §16.3.

### WI-1.236 — Build the golden-test harness and oracle normalisers
**Goal:** Deliver the chapter-8 contributions to the ISOBMFF golden tests of chapter 14: the container field maps and the `coverage` report (reduced; see Overlap).
**Depends on:** WI-1.235.
**Produces:** `tools/golden.py` (subcommand `coverage` only), `tools/oracle_maps/*.json` (`mp4box_fields.json`, `mp4ff_fields.json`, `mediainfo_hdr.json`; consumed by WI-0.555's normalisers in `tests/oracles/normalize/`).
**Interface:** `tools/golden.py coverage --features <FileFormatConformance data/file_features dir> --registry build/box_registry.json`; field-map JSON shape `{ "<oracle name>": "<ISO syntax name>" }`.
**Steps:** 1. Field maps (start with the 60 most common fields; grow per WI) and a unit test that every map value is a field name emitted by some hand decoder. 2. `coverage` report against FileFormatConformance `file_features`. 3. Hand the maps to WI-0.555 (chapter 14); making its normalisers read them is WI-1.236b (#1119).
**Acceptance tests:** 1. Given `tools/golden.py coverage`, When it runs, Then it prints hand-decoder coverage ≥ 95 % of the (box type, file) pairs exercised by the conformance corpus, prints the distinct-box-type figure beside it (informational; `--metric types` keeps it for a future stricter gate) and lists the uncovered types as the decoder backlog (`[container][coverage]`; #1109: at FileFormatConformance 767a5bc the pairs figure is 95.5 %, the types figure 74.4 %). 2. Given the field maps, When every mapped name is checked against the box registry, Then no unknown field name remains. (The former tests 1–2 — CI pass without oracles; `tkhd.track_ID` regression naming `moov/trak[0]/tkhd.track_ID` — moved to WI-1.571, chapter 16 §16.3.9.)
**Size:** M.
**Notes / pitfalls:** MP4Box XML attribute names change between versions — the oracle image of WI-0.554 pins them; run Python with `-I`. **Overlap:** this WI delivers only the `coverage` report (`tools/golden.py coverage` against FileFormatConformance `file_features`) and the container field maps `tools/oracle_maps/*.json` consumed by WI-0.555; oracle runners, normalisers and goldens are WI-0.554/WI-0.555/WI-0.564, the suite is WI-1.571. See chapter 16 §16.3.

### WI-1.236b — Oracle normalisers read `tools/oracle_maps` (follow-up to WI-1.236, §16.2.6)
**Goal:** One source of truth for oracle field names: the two WI-0.555 box-tree normalisers `tests/oracles/normalize/mp4box_diso.py` and `mp4ff_info.py` take the flat name mapping from `tools/oracle_maps/{mp4box_fields,mp4ff_fields}.json` (WI-1.236, PR #1111) instead of their own `gpac_field_map.json` and `mp4ff_field_map.json`; box-specific and value-converting entries stay in the normaliser maps (#1119). `mediainfo_trace.py` is excluded (#1208): its `mediainfo_hdr_map.json` holds only value tables (MediaInfo value → H.273 code, `mdcv_named`) while `tools/oracle_maps/mediainfo_hdr.json` maps MediaInfo display names to ISO field names, which the normaliser never reads (it works on the MediaInfo JSON keys), so the two files share no flat entry.
**Depends on:** WI-1.236, WI-0.555.
**Produces:** the two box-tree normalisers reading `tools/oracle_maps/{mp4box_fields,mp4ff_fields}.json`; the duplicated flat entries removed from `gpac_field_map.json` and `mp4ff_field_map.json`; `tools/tests/test_oracle_maps_shared.py` checking that no flat entry is left in those two normaliser maps and that `mediainfo_hdr_map.json` stays value-tables-only and shares no key with `mediainfo_hdr.json` (#1208).
**Interface:** WI-1.236 Interface line (field-map JSON shape); chapter 14 §14.4.0 (normaliser contract).
**Steps:** 1. Load the flat maps in each normaliser. 2. Drop the duplicated entries. 3. Goldens must not change.
**Acceptance tests:** 1. Given the `box-tree` goldens of WI-1.571, When the normalisers run with the shared maps, Then `ctest -L golden -R isobmff` is green and no golden file changes. 2. Given a flat entry edited in `tools/oracle_maps`, When the normaliser runs, Then its output uses the new name (`tools/tests/test_oracle_maps_shared.py`; the two box-tree normalisers, #1208).
**Size:** S.
**Notes / pitfalls:** WI-1.236 step 3 named this work with no owner that could do it (#1119); same pattern as #1060 for WI-1.233/WI-4.215. Alternative rejected: folding it into WI-1.571, an L-sized suite WI. `mediainfo_trace.py` and `mediainfo_hdr_map.json` are unchanged by this WI (Reviewer C, #1208, PR #1209).

### WI-1.237 — Write corpus manifests, fetcher integration and licence tags
**Goal:** Make every corpus of §8.9.3 fetchable and tagged for CI lanes.
**Depends on:** WI-0.551 (`tools/fetch_corpora.py` and manifest schema), WI-0.552 (manifest population).
**Produces:** container entries (tags `container-smoke`, `container-full`, `isobmff-broken`; `expected` blocks) in the single `tests/corpora/manifest.json` (WI-0.551/WI-0.552); the container section of `tests/corpora/README.md` (WI-0.040) listing licences, sizes and tags.
**Interface:** manifest JSON shape of chapter 14 §14.2.4 plus the `expected` object of §8.9.3.
**Steps:** 1. Select the ≤ 300 MB `container-smoke` tag set (one file per feature) and the `container-full` set. 2. SHA-256 and licence per file; LFS fetch for FileFormatConformance. 3. `expected` blocks (format, codec, hdr kind, diagnostics). 4. Document redistribution constraints (no committing media).
**Acceptance tests:** 1. Given a clean machine on a 100 Mbit/s link, When `tools/fetch_corpora.py --tags container-smoke` runs, Then all files download and hash-verify in ≤ 5 min. 2. Given a manifest entry with a wrong hash, When the fetcher runs, Then it exits non-zero naming the file. 3. Given the verified `cta_cmaf_video_cmfv` entry (`cmaf_concat` post step, #517), When `ctest -R 'equal ffprobe on cta_cmaf_video_cmfv'` runs under `OVT_REQUIRE_CORPORA=1`, Then it passes (WI-1.219 AT1 hand-off, #798). 4. Given the same entry, When the WI-1.222 `[needs-corpus]` brand test runs under `OVT_REQUIRE_CORPORA=1`, Then every CTA WAVE `cmfc` file validates at `Standard` with no `CNT-70xx` Error/Warning (WI-1.222 AT1 hand-off, #802).
**Size:** S.
**Notes / pitfalls:** Dolby test clips may require login — store mirrors or mark `optional: true`; CTA WAVE content is large — select ≤ 10 files. **Overlap:** this WI delivers only the container-specific entries (tags `container-smoke`, `container-full`, `expected` blocks) inside the single `tests/corpora/manifest.json` of WI-0.551/WI-0.552; no per-directory manifests and no `--lane` flag. See chapter 16 §16.3.

### WI-1.238 — Add fuzz targets for every container parser and generated per-decoder fuzzers
**Goal:** Satisfy FR-CNT-106 (§8.1.2, §8.9.4).
**Depends on:** WI-1.224, WI-1.229, WI-1.231, WI-1.230.
**Produces:** `core/tests/fuzz/fuzz_{isobmff_tree,isobmff_sample_table,isobmff_fragments,annexb_split,obu_split,ivf,y4m,raw_format_string,unit_split,demuxer_open}.cpp`; `core/tests/fuzz/fuzz_isobmff_box_decoders.cpp`; `tools/gen_fuzz_targets.py` → `core/tests/fuzz/gen/fuzz_box_<name>.cpp` (built with `OVT_FUZZ_PER_BOX=ON`, §8.9.4, #880); `tools/extract_box_payloads.py`; CMake `OVT_ENABLE_FUZZ` lane; seed corpora under `core/tests/fuzz/corpus/<target>/`.
**Interface:** libFuzzer `LLVMFuzzerTestOneInput`; memory `RandomAccessFile` adapter.
**Steps:** 1. In-memory `RandomAccessFile`. 2. Hand targets. 3. Generator scanning `OVT_BOX_DECODER(` registrations. 4. Seed extraction. 5. CI nightly lane with 10 min per target and crash artefact upload.
**Acceptance tests:** 1. Given the `linux-x64-fuzz` preset, When `cmake --preset linux-x64-fuzz && cmake --build --preset linux-x64-fuzz && ctest --preset linux-x64-fuzz -L fuzz-smoke` runs, Then every target runs 60 s in the smoke lane without findings. 2. Given a known crasher from the broken corpus era (regression dir), When the target runs over its seed set, Then the crasher is present in the seeds and passes.
**Size:** M.
**Notes / pitfalls:** Set `-rss_limit_mb=2048` because sample tables can legitimately allocate; cap `kMaxSamples` lower (1 M) when the preprocessor symbol `OVT_ENABLE_FUZZ` is defined (the `OVT_ENABLE_FUZZ=ON` build adds `OVT_ENABLE_FUZZ=1` to the compile definitions of `ovt_core_objects`, chapter 13 §13.2.2; #880). **Overlap:** this WI also delivers the splitter targets formerly listed in WI-0.557 and registers every target with `ovt_add_fuzz_target` (WI-0.557); it does not create a second fuzz CMake lane. See chapter 16 §16.3.

### WI-1.239 — Add performance tests and the perf corpus generator
**Goal:** Enforce FR-CNT-018 and the demux throughput budget.
**Depends on:** WI-1.218, WI-1.230.
**Produces:** `tests/perf/core/bench_container.cpp` (per-area layout of chapter 14 §14.2.1, D14; benchmarks `bench_container_open_moov_1h`, `bench_container_sample_table_1h`, `bench_container_fragments_3600`, `bench_demux_packets_1h`, registered in the WI-0.560 harness, names per chapter 14 §14.9.3); container rows in `tests/perf/budgets.json`; the recipes `syn_mp4_frag_3600` (3 600 fragments) and `syn_heif_1000items` added to `tests/corpora/synthetic/recipes.json` (WI-0.553 generator).
**Interface:** Google Benchmark `BENCHMARK(...)` registrations; `ctest -L perf`; budgets/baselines per chapter 14 §14.9.
**Steps:** 1. Generator (deterministic seeds). 2. Timers around open/tree/sample table/fragments/demux-all-packets. 3. Baseline + 20 % regression gate. 4. Document reference machine.
**Acceptance tests:** 1. Given `syn_h264_1h_1080p.mp4`, When `bench_container_open_moov_1h` and `bench_container_sample_table_1h` run on the `m1-air-8gb` reference (chapter 14 §14.9.2), Then their medians, and that of `bench_demux_packets_1h` (no decode), meet the budgets of chapter 14 §14.9.3 (see `tests/perf/budgets.json`; D19 — this chapter repeats no numbers). 2. Given `syn_mp4_frag_3600`, When the benchmark runs, Then the `bench_container_fragments_3600` median meets its chapter 14 §14.9.3 budget (see `tests/perf/budgets.json`).
**Size:** S.
**Notes / pitfalls:** Warm the page cache once before timing; run perf tests single-threaded. **Overlap:** this WI delivers only the `bench_container_*` benchmarks in the harness of WI-0.560; the perf files are generated by `tests/corpora/synthetic/generate.py` of WI-0.553 (no `tools/make_perf_files.py`). See chapter 16 §16.3.

### Phase 4 (WI-4.200 … WI-4.216)

### WI-4.200 — Generate the EBML/Matroska schema tables
**Goal:** Produce `ebml_schema.gen.cpp` from `ebml_matroska.xml` and the EBML header schema.
**Depends on:** WI-1.203 (generator conventions).
**Produces:** `tools/gen_ebml_schema.py`, `tools/registry_inputs/ebml/{ebml_matroska.xml, ebml_header.xml}`, `core/src/container/ebml/ebml_schema.gen.cpp`, tests `ebml_schema_test.cpp`.
**Interface:** `struct EbmlElementDef { uint32_t id; const char* name; EbmlType type; const char* path; int min_occurs, max_occurs; const char* default_value; bool unknown_size_allowed; }`.
**Steps:** 1. Fetch pinned schema (RFC 9559 / CELLAR repo). 2. Parse `<element>` entries (`id`, `name`, `type`, `path`, `minOccurs`, `maxOccurs`, `default`, `unknownsizeallowed`, `recurring`). 3. Emit sorted table + `lookup(id)`. 4. `--check` CI mode.
**Acceptance tests:** 1. Given the committed inputs, When `tools/gen_ebml_schema.py --check` runs, Then it passes. 2. Given the generated table, When `lookup(0x18538067)` is called, Then `name == "Segment"` and `unknown_size_allowed`.
**Size:** S.
**Notes / pitfalls:** IDs in the XML are hex with the length marker included (`0x1A45DFA3`); paths use `\` separators and `(1*)` recursion markers. Licence: both schema snapshots are CC-BY-4.0; the generated table in `core/` is allowed by the chapter 15 §15.3 CC-BY-4.0 row (owner OK 2026-12-20, #1126) and credits both upstreams in its SPDX header, `REUSE.toml` and `tools/derived_files.toml`; `tools/license_policy.toml` needs no new id (CC-BY-4.0 is in `[allow.any]`), only a comment naming the approval.

### WI-4.201 — Implement the EBML reader core (part a, §16.2.6, #1213)
**Goal:** Walk EBML elements into `BoxNode`s with spans, handling vints, unknown sizes, lazy `Cluster`s.
**Split (§16.2.6):** part a (this block) is the reader and walker with acceptance tests 1 and 2; part b (WI-4.201b, below) is the `fuzz_ebml_tree` target with its seeds and acceptance test 3, split off to stay under the §16.2 size cap. WI-4.201 is Done only when both parts are.
**Depends on:** WI-4.200.
**Produces:** `core/src/container/ebml/ebml_walk.cpp`; tests `ebml_walk_test.cpp`.
**Interface:** §8.6.7 EBML paragraph; reuse of `BoxNode` (`fourcc` = hex id string, `description` = name).
**Steps:** 1. vint id/size readers (RFC 8794 §4–5), reserved-id and all-ones detection (`CNT-EBML-0001`…`CNT-EBML-0005`, §8.5). 2. Element walk with schema-typed value decoding (uint/int/float/string/utf8/date/binary) into one `Field` with span. 3. Unknown-size handling (scan to a sibling-or-higher-level ID). 4. Lazy `Cluster` and eager `Cues`/`Tracks`/`Info`. 5. Diagnostics `CNT-EBML-0001`…`CNT-EBML-0005` (invalid vint, element exceeding parent, unknown id); "mandatory missing", the invalid-size and bound warnings (`CNT-EBML-0006`…`0008`) are emitted by WI-4.202 (#1213). 6. Value representation, invalid-size opacity, walk bounds and `Segment` resync per §8.6.7 (#1213).
**Acceptance tests:** 1. Given matroska-test-files `test1..test8.mkv`, When walked, Then element `(offset,size,id)` set equals `mkvinfo -v -v -z` golden (`[container][ebml]`); for all eight files `Void`/`CRC-32` nodes and the size of unknown-size elements are excluded from the comparison (an accommodation of mkvinfo's output format; those elements still match on `(offset,id)` wherever mkvinfo prints them). For `test7.mkv` only (deliberately damaged), the set is compared against the golden **restricted to the elements mkvinfo reports as valid**, leaving out (i) mkvinfo's "Unknown element" / `DummyElement` and "invalid at this position" entries and everything nested in them, (ii) the walker's elements that fall inside those entries and (iii) the one walker element at offset 451451 that runs past its parent (`CNT-EBML-0003`; the test asserts it is the only one); the golden keeps the excluded entries marked so the restriction is visible, and in addition every `Cluster` MUST be found and the planted unknown ids MUST raise `CNT-EBML-0005` (#1213 point 5, Reviewer D comment 7959501809; owner's decision 2026-12-22). 2. Given a live-recorded WebM with unknown-size `Segment`/`Cluster`s, When it is parsed, Then all clusters are found. 3. Moved to WI-4.201b (the fuzz target).
**Size:** M.
**Notes / pitfalls:** `0xFF` single-byte size = unknown; CRC-32 elements precede siblings; `Void` elements are Opaque. #1213 (Reviewer D, 2026-12-22) settled the value representation, invalid-size opacity, walk bounds and resync (§8.6.7); the `test7.mkv` form of AT1 (golden restricted to the elements mkvinfo reports as valid, plus every Cluster found and `CNT-EBML-0005` for the planted ids; `Void`/`CRC-32` nodes and unknown sizes excluded for all eight files) was confirmed by the owner on 2026-12-22 (#1213 point 5) and is now written into AT1, scoped to `test7.mkv`; the other seven files stay strict.

### WI-4.201b — `fuzz_ebml_tree` target and seeds (part b of WI-4.201, §16.2.6)
**Goal:** The fuzz target for the EBML walker (Definition of Done rule 3, chapter 14 §14.1.2) with its seed corpus.
**Depends on:** WI-4.201.
**Produces:** `core/tests/fuzz/fuzz_ebml_tree.cpp`, its row in `core/tests/fuzz/CMakeLists.txt`, MKV seeds (§8.8.3 table row).
**Interface:** `ebml_walk` entry point of WI-4.201; chapter 13 §13.7.1 fuzz lanes.
**Steps:** 1. Target over the walker with the node and depth bounds in force; 2. synthetic seeds and the WI-4.201 unit-test inputs (the Matroska test files `mkv_test1..8` are treated as not redistributable in `tests/corpora/LICENSES.md`, so nothing trimmed from them is committed; Reviewer C on PR #1396); 3. 60 s CI run (DoD rule 3) and the 10 min nightly run.
**Acceptance tests:** 1. Given the seed corpus of `fuzz_ebml_tree`, When the target runs for 10 min under ASan/UBSan (`fuzz-nightly` lane, chapter 13 §13.7.1), Then no crash, leak or sanitizer report occurs.
**Size:** S.
**Notes / pitfalls:** The walker's bounds (1 000 000 nodes, depth 32, `CNT-EBML-0007`) are what keep the target within the libFuzzer time limit on deeply nested inputs.

### WI-4.202 — Build the Matroska model: tracks, colour/HDR, DV block additions, sample table (part a, §16.2.6, #1266)
**Goal:** Produce `TrackInfo`, `SampleTable`, `HdrMetadata`, `EncryptionInfo` for Matroska/WebM. **Split** (§16.2.6, #1266, Reviewer C): part a (this block) = `build_matroska_model()` with `Tracks/TrackEntry` → `TrackInfo`, `Video/Colour` + `MasteringMetadata` + the `BlockAdditionMapping` DV configuration → `HdrMetadata` (`mkv_colour`, the `mkv_blockadd_dv` mapping signal), `ContentEncryption` → `EncryptionInfo`, `CNT-EBML-0006/0007/0008` with their `diag_codes.inc` rows, acceptance tests 1 and 2; WI-4.202b = the `BlockAdditions` RPU probe and the Cluster/Block/lacing `SampleTable` with Cues, acceptance test 3; WI-4.202c = `CodecPrivate` through the group C decoders, its own acceptance test. WI-4.202 is Done only when a, b and c are all Done.
**Depends on:** WI-4.201, WI-1.208, WI-1.223.
**Produces:** `core/src/container/ebml/matroska_model.cpp`; tests `matroska_model_test.cpp`.
**Interface:** §8.6.7 elements of interest (the `CodecPrivate` decode with `ancestors = ["mkv ","CPrv"]` is WI-4.202c; attaching the nodes under their element is WI-4.202d).
**Steps:** 1. `Tracks/TrackEntry` → `TrackInfo` (`CodecID` → `Codec`; `codec_private[0]` = the `CodecPrivate` bytes verbatim, fourcc `avcC`/`hvcC`/`av1C` by `CodecID`; the DV configuration from `BlockAddIDExtraData` as a separate `codec_private` entry (entry 0 when the track has no `CodecPrivate`; consumers select by fourcc, not by index, PR #1267 review); `handler` from `TrackType` (1 Video, 2 Audio, 0x11 Subtitle, 0x20 Metadata, 0x10 Auxiliary, else Unknown) with `handler_fourcc` `vide`/`soun`/`subt`/`meta`/empty; `sample_entry_fourcc`, `original_format`, `codec_string` empty; `sample_count` 0 until the sample table is built). 2. `Video/Colour` + `MasteringMetadata` → `HdrMetadata` box-level signals (`source = "mkv_colour"`). 3. `BlockAdditionMapping` DV config → the `mkv_blockadd_dv` mapping signal (`box_offset` = the mapping element, `present` = mapping found); the per-frame RPU probe is WI-4.202b. 4. (WI-4.202b) Cluster/Block/lacing expansion into `SampleTable`. 5. `ContentEncryption` → `EncryptionInfo`. 6. Model-level EBML diagnostics (#1213): `CNT-EBML-0008` for a mandatory element (`min_occurs ≥ 1` per `EbmlElementDef`) missing in its parent; emit `CNT-EBML-0006` (invalid value size) and `CNT-EBML-0007` (walk bound hit, from `WalkResult.bound_hit`) for the findings the WI-4.201 walk records.
**Acceptance tests:** 1. Given `dv_p5.mkv`, When built, Then `kind == DolbyVision`, `dv_profile == 5` and signals include the `mkv_blockadd_dv` mapping signal with `present` true (the test asserts the mapping signal itself, not only that the source name occurs) (`[container][matroska]`). 2. Given `hdr10.mkv`, When it is parsed, Then `MaxCLL/MaxFALL` match `mediainfo --Output=JSON`. (Former AT3, `lacing_xiph.webm`, is WI-4.202b AT1.) Robustness (not an oracle test): given matroska-test-files `test7.mkv`, the model builds without throwing and the walk's `CNT-EBML-0003`/`0005` survive.
**Size:** M (umbrella; parts a, b and c each under the §2 cap).
**Notes / pitfalls:** Block timestamps are signed 16-bit relative to the cluster; `TimestampScale` default 1 000 000 ns. #1265 (Reviewer C): `CNT-EBML-0007` fills `{depth|node}` and `limit` literally from a `BoundKind {None, Depth, Nodes}` beside `WalkResult.bound_hit` (keep `bound_hit`; the WI-4.201b fuzz target compares it); `CNT-EBML-0008` is raised only for `min_occurs ≥ 1` elements without a schema default, skipped for masters carrying `CNT-EBML-0001`/`0003`, for every master when the walk hit a bound, and for unexpanded Clusters (the Cluster checks run while a `SampleTable` is built); model-level diagnostics carry the absolute file bit offset of the element with length 0 (§8.4.6 point 6). `CNT-EBML-0006`…`0008` keep exactly the §8.5 severities and meanings; add no new EBML numbers; `diag_codes.inc` PRs merge one at a time. The owner's extra mkvinfo comparison of tests 1, 2, 3, 5, 6 and 8 is a bonus, not required; tests 4 and 7 are not oracle-compared (the WI-4.201 AT1 `test7` accommodation does not carry over).

### WI-4.202b — Matroska sample table, lacing, Cues and the block-additions RPU probe (part b of WI-4.202, §16.2.6, #1266)
**Goal:** WI-4.202 steps 3 (second half) and 4: the per-frame `BlockAdditions` probe resolved through the mapping and the T.35 header, and the Cluster/Block/lacing `SampleTable` with Cues sync marking.
**Depends on:** WI-4.202.
**Produces:** the probe and the sample table in `core/src/container/ebml/matroska_model.cpp`; tests in `matroska_model_test.cpp`; the `fuzz_ebml_tree` extension for tables in `core/tests/fuzz/`.
**Interface:** §8.6.7 `SampleTable` and block-additions rules; §8.4.6 sync-sample probe; `CNT-EBML-0003` (lacing), `CNT-2031`.
**Steps:** 1. `BlockAddID` → type through `BlockAdditionMapping`; T.35 header read (Dolby → DV-RPU signal with `sample_index` of the first such frame and `box_offset` −1, looking at the first 64 blocks of the track; HDR10+ header → `has_hdr10plus`; header bytes only, no RPU payload decoded); `CNT-5010` for an RPU without a mapping. 2. Cluster/Block/lacing expansion (Xiph, fixed, EBML) with the §8.6.7 timestamp and duration rules, `CNT-EBML-0003` for lace sizes that exceed the Block. 3. Cues: `CueClusterPosition`/`CueRelativePosition` per RFC 9559 §5.1.5.1, `is_sync` from keyframe flags or a Cue. 4. Feed in-band profile 5/8 RPUs (NAL 62) to the §8.4.6 sync-sample probe so `CNT-5011` is meaningful for Matroska; if that probe accepts ISOBMFF only, record the gap under Deviations. 5. Fuzz-target extension.
**Acceptance tests:** 1. Given `lacing_xiph.webm`, When it is parsed, Then per-frame `offset/size` equal the `mkvinfo -v -v -z` frame listing (ffprobe is unsuitable: its `pos` is the block position, not the frame) (`[container][matroska]`). Unit tests (not oracle tests): matroska-test-files `test4.mkv` (live recording: unknown-size Clusters, no Cues) — every Cluster becomes samples and `is_sync` comes only from keyframe flags; `test7.mkv` — the model builds without throwing and the walk's `CNT-EBML-0003`/`0005` survive; a non-divisor `TimestampScale` keeps times exact in ticks.
**Size:** M.
**Notes / pitfalls:** `BlockAddID == 4` is never assumed to be a DV RPU (it is how WebM VP9 carries HDR10+); `dts` is not monotonic for B-frame video. Parked as a patch under `/mnt/project-files/patches/wi-4.202/` until part a merges.

### WI-4.202c — `CodecPrivate` through the group C decoders (part c of WI-4.202, §16.2.6, #1265 point 2, #1266)
**Goal:** Decode a Matroska track's `CodecPrivate` (`avcC`/`hvcC`/`av1C`/`vpcC`…) through the ISOBMFF group C decoders of §8.3 with `ancestors = ["mkv ","CPrv"]` (§8.6.7, #1347), so `MatroskaModel::codec_private` carries the decoded record (one `BoxNode` per `CodecPrivate` or DV `BlockAddIDExtraData`, by track and fourcc); attaching them under their element in the `ContainerTree`, for `ovt probe --expand` and the Container panel, is the follow-up WI-4.202d (the second half of WI-4.202 step 1).
**Depends on:** WI-4.202.
**Produces:** the `CodecPrivate` hook in `core/src/container/ebml/` (walker or model, the owner's choice); tests in `matroska_model_test.cpp`.
**Interface:** §8.6.7 `CodecPrivate` reuse; §8.3 group C `BoxContext.ancestors`.
**Steps:** 1. Build the `BoxContext` with `ancestors = ["mkv ","CPrv"]`. 2. Run the group C decoder selected by `CodecID`. 3. Tests.
**Acceptance tests:** 1. Given an MKV with an `avcC`/`hvcC` `CodecPrivate`, When walked, Then the node's fields equal the ISOBMFF decode of the same bytes (`[container][matroska]`).
**Size:** S.
**Notes / pitfalls:** can land before or after WI-4.202b; not part of WI-4.203, which stays an S-size goldens/demux item. The hook lives in the model, not the walker (PR #1345, accepted #1347): the walked tree stays byte-for-byte unchanged for the WI-4.201 goldens.

### WI-4.202d — Attach the decoded `CodecPrivate` nodes under their element (part d of WI-4.202, §16.2.6, #1347)
**Goal:** The `BoxNode`s that WI-4.202c decodes into `MatroskaModel::codec_private` appear in the `ContainerTree` the container API returns (`Reader::tree()` of WI-4.202e, #1358), as the child of their `CodecPrivate` or `BlockAddIDExtraData` element, so `ovt probe --expand` and the Container panel show the fields; a truncated record is reported, not shown as complete.
**Depends on:** WI-4.202c, WI-4.202e.
**Produces:** the attach where the model result is merged into the `ContainerTree` (or in the walker, the owner's choice, with the WI-4.201 goldens updated in the same PR), the truncated-record finding and the `walk_children` parent-diagnostics comment in `core/src/container/ebml/`, tests in `matroska_model_test.cpp`.
**Interface:** §8.6.7 `CodecPrivate` reuse; `ovt_container_tree` (additive: nodes under an existing element, no schema change).
**Steps:** 1. Attach each `CodecPrivateTree::node` under its element. 2. A `CodecPrivate` shorter than its record needs (file shorter than the declared size, or over `kMaxExtraBytes`) is not decoded as complete: skip the decode or raise `CNT-EBML-0006` on the element, and never present partial fields as a full record. 3. Surface or explain the parent-level diagnostics `walk_children` returns for the synthetic box. 4. Tests.
**Acceptance tests:** 1. Given an MKV with an `avcC` `CodecPrivate`, When `ovt probe --expand all -f json` runs, Then the `CodecPrivate` element has one child whose fields equal the ISOBMFF decode of the same bytes. 2. Given a `CodecPrivate` truncated inside its record, When walked, Then a diagnostic names the element and no decoded child is presented as complete.
**Size:** S.
**Notes / pitfalls:** WI-4.203 (goldens compare with `mkvinfo`, which prints `CodecPrivate` as a blob) and WI-4.215 (raw bytes via `resolve_codec_private()`) do not depend on this part.

### WI-4.202e — Matroska `Reader` (part e of WI-4.202, §16.2.6, #1358)
**Goal:** `make_reader(Format::Ebml)` returns `ebml::make_reader` instead of the base `Reader` stub, so the public container entry points (`ovt_container_tree/track_info/sample_table/hdr_metadata/encryption/expand`, chapter 12 §12.3.7) work for Matroska and WebM: `tree()` from the EBML walk with `expand()` and `tree_revision()` for the lazy `Cluster`s; `track_count()`, `track_info()`, `hdr_metadata()` and `encryption()` from `build_matroska_model()`; `sample_table()` from WI-4.202b's table. Found by #1358 on main `3642e7c`: WI-4.201 and WI-4.202 parts a to c were reachable only from their own tests and `fuzz_ebml_tree`, and through the C API Matroska gave an empty `ContainerTree` and no tracks.
**Depends on:** WI-4.201, WI-4.202, WI-4.202b, WI-4.202c.
**Produces:** `ebml::make_reader` in `core/src/container/ebml/`, the `make_reader(Format::Ebml)` case in `core/src/container/container.cpp` (its "stub until WI-4.202" comment points here), tests in `core/tests/container/` (`ovt_container_*` on `syn_mkv_h264`, `syn_mkv_hdr10` and `mkv_test1` equal the model's output; `ovt_container_expand` on a `Cluster` works), the refreshed `cli/tests/cases.toml` golden for `ovt probe h264.mkv -f json` and any `container_stream` golden that covers it (same PR).
**Interface:** `Reader` (internal); chapter 12 §12.3.7 entry points, unchanged; §8.1.1 rule 4.
**Steps:** 1. `tree()`/`expand()`/`tree_revision()`. 2. Model-backed virtuals. 3. `sample_table()`. 4. Goldens refreshed. 5. Tests.
**Acceptance tests:** 1. Given `syn_mkv_h264`, `syn_mkv_hdr10` and `mkv_test1`, When `ovt_container_tree`, `ovt_container_track_info`, `ovt_container_sample_table`, `ovt_container_hdr_metadata` and `ovt_container_encryption` run, Then their results equal `build_matroska_model()`'s and the WI-4.202b table. 2. Given a `Cluster` node, When `ovt_container_expand` runs, Then its children appear and `tree_revision()` changes.
**Size:** M.
**Notes / pitfalls:** `unit_source_policy` stays at libavformat for `ebml` (#953, §8.1.1 rule 4); the policy switch is WI-4.215b's, so analysis is unchanged. `TrackInfo.sample_count` of a Matroska track is 0 until the `SampleTable` has been built and the real count after that (`ovt_container_track_info` does not scan the Clusters); a consumer that needs the count builds the table first, as `ovt info` and `ovt probe --tracks`/CSV do, so they always print the real count (Reviewer C on PR #1359, comment 7993200661). Order in the WI-4.202 series: this part first, then WI-4.202d (its attachment point is `Reader::tree()`), then WI-4.203 (its goldens compare what `ovt probe` prints).

### WI-4.203 — Matroska goldens and demux integration
**Goal:** Add mkvinfo/MediaInfo goldens and `sample_index` mapping for Matroska packets.
**Depends on:** WI-4.202, WI-4.202e, WI-1.232.
**Produces:** `tests/oracles/normalize/mkvinfo.py` (chapter 14 normaliser location), goldens under `tests/golden/ebml/`, the internal `block_pos` column of `demux::SampleMap` built by the Matroska reader and the `pkt->pos` → `block_pos` mapping with the DTS fallback (§8.7.3 step 3, #1559); tests.
**Interface:** §8.7.3 step 3.
**Steps:** 1. Normaliser. 2. Goldens for the WebM/MKV corpus. 3. `block_pos` mapping per §8.7.3 step 3 (the first packet with a given `pkt->pos` maps to the first sample of that block, the following packets to its next samples in order; DTS fallback; `CNT-0904` only when the DTS match misses too, #1559 clarification), confirmed against libavformat on a `BlockGroup` file before the PR merges. 4. `--demux-check` for MKV.
**Acceptance tests:** 1. Given every MKV corpus file, When compared, Then goldens pass. 2. Given `lacing_xiph.webm`, When demuxed, Then all four packets map to their four frames and `sample_index` increases by 1 per packet. 3. Given a `SimpleBlock` file and a `BlockGroup` file, When demuxed, Then every `pkt->pos` maps exactly through `block_pos`; and Given packets without positions (`pos = -1`), Then they still map by DTS (#1559).
**Size:** S.
**Notes / pitfalls:** libavformat `AVStream.id` for Matroska is `TrackNumber`. `SampleTable.offset` must not move to the block payload: it is the frame's first byte (WI-4.202b), what `mkvinfo -v -v -z` prints as `Frame at <offset>`. The code carries `SPEC-ASSUMPTION(#1559)` until this text lands.

### WI-4.204 — Implement MPEG-TS packet sync and packet/adaptation-field decoding
**Goal:** Walk a TS file into packets with header and adaptation-field fields (incl. PCR) as `BoxNode`s, lazily.
**Depends on:** WI-1.200.
**Produces:** `core/src/container/mpegts/ts_packets.cpp`; tests `ts_packets_test.cpp`; fuzz `fuzz_mpegts`.
**Interface:** §8.6.7 MPEG-TS paragraph; node per packet (lazy windows of 65 536 packets), fields per ISO/IEC 13818-1 §2.4.3.
**Steps:** 1. Packet size detection (188/192/204) and resync. 2. Header + adaptation field decode with bit spans; PCR as `base·300 + ext`. 3. Per-PID statistics (count, CC errors, scrambled). 4. Diagnostics `CNT-TS-1001 TS_sync_loss`, `CNT-TS-1002 Sync_byte_error`, `CNT-TS-1006 Continuity_count_error`, `CNT-TS-2001 Transport_error`.
**Acceptance tests:** 1. Given tsduck-test `input/*.ts`, When walked, Then PID list and packet counts equal `tsanalyze --json` (`[container][mpegts]`). 2. Given a file with a 1-byte cut, When it is parsed, Then resync succeeds and `CNT-TS-1001` is emitted once.
**Size:** M.
**Notes / pitfalls:** CC does not increment for packets without payload or duplicates; 192-byte (M2TS) packets have a 4-byte timestamp prefix.

### WI-4.205 — Implement PSI/SI table parsing (PAT, PMT, CAT, descriptors; DVB SDT/EIT/TDT read-only)
**Goal:** Reassemble sections and decode PAT/PMT/CAT with ES descriptors into tree nodes and a program map.
**Depends on:** WI-4.204.
**Produces:** `core/src/container/mpegts/psi.cpp`, `descriptors.cpp`; tests `psi_test.cpp`.
**Interface:** 13818-1 §2.4.4 syntax; descriptor tags `0x02–0x0E`, `0x05 registration`, `0x0A ISO639`, `0x28 AVC video`, `0x2B AAC`, `0x38 HEVC video`, `0x6A AC-3 (DVB)`, `0x7A E-AC-3`, `0x56 teletext`, `0x59 subtitling`, `0x3F extension_descriptor` with `extension_descriptor_tag 0x03` (HEVC timing and HRD, decoded in full); `0x3F` with other extension tags and the DVB `0x7F extension_descriptor` (EN 300 468 §6.2.16) as `extension_descriptor_tag` plus hex payload (HDR signalling comes from `HEVC_video_descriptor.HDR_WCG_idc`, #434); CRC-32 check.
**Steps:** 1. Section reassembly per PID with `pointer_field`. 2. PAT/PMT/CAT decode + CRC. 3. Descriptor registry (hand table) with unknown-descriptor hex fallback. 4. DVB SDT/EIT/TDT/TOT basic decode. 5. Diagnostics `CNT-TS-1003 PAT_error`, `CNT-TS-1005 PMT_error` (wrong `table_id` on the PAT / a PMT PID, a scrambled packet on them, or a malformed section), `CNT-TS-1007 PID_error` (once per ES PID of the final program map that has no packet in the whole file), `CNT-TS-2002 CRC_error`, `CNT-TS-2007 CAT_error` (once when scrambled packets exist on PIDs other than 0 and 1 but no valid CAT was seen, or PID 1 carries a `table_id` other than `0x01`); the 0.5 s absence timers of these rows need PCR time and stay with WI-4.207 (#434).
**Acceptance tests:** 1. Given tsduck-test streams, When parsed, Then programs/PIDs/stream types equal `tstables --all-sections --xml` (`[container][mpegts][psi][needs-oracle:tstables]`; TSDuck is part of the oracle image of chapter 14 §14.2.6). 2. Given a PMT with a corrupted CRC, When it is parsed, Then `CNT-TS-2002`.
**Size:** M.
**Notes / pitfalls:** Sections can span packets and multiple sections can share a packet; `version_number` changes must replace tables.

### WI-4.206 — Implement PES reassembly, the TS `SampleTable` and the PCR/PTS/DTS timing table
**Goal:** Produce per-PID elementary streams as samples with timestamps and a timing table for the GUI graph.
**Depends on:** WI-4.205, WI-1.226.
**Produces:** `core/src/container/mpegts/pes.cpp`, `timing.cpp`; fills the `TsTiming` table of chapter 06 §6.4 (`pcr:[TsPcrPoint{packet_index, pcr}]`, `pts_dts:[TsPtsPoint{pid, packet_index, pts, dts}]`, `bitrate_per_pid:[TsPidBitrate{pid, window_ms, bps:[uint]}]`; schema text lives in chapter 06 only); tests `core/tests/container/mpegts_pes_test.cpp`.
**Interface:** 13818-1 §2.4.3.6–7 PES header; `SampleTable` per PID (`timescale 90000`, `offset` = first payload byte of the PES, `size` = reassembled size, `units` via Annex B).
**Steps:** 1. PES header decode (33-bit timestamps). 2. Reassembly on `payload_unit_start_indicator`/`PES_packet_length`. 3. `SampleTable` building (lazy) and unit splitting. 4. Timing table and derived bitrate. 5. Diagnostics `CNT-TS-2003 PCR_repetition_error (> 40 ms)`, `CNT-TS-2004 PCR_discontinuity_indicator_error`, `CNT-TS-2005 PCR_accuracy_error`, `CNT-TS-2006 PTS_error (> 700 ms)`.
**Acceptance tests:** 1. Given `ts_h264_dvb` (tsduck-test), When built, Then PES count and PTS/DTS per PES equal ffprobe `-show_packets` (`[container][mpegts][pes]`). 2. Given a stream with a 1 s PCR gap, When it is parsed, Then `CNT-TS-2003`.
**Size:** M.
**Notes / pitfalls:** `PES_packet_length == 0` is legal for video, and a PES whose `PES_packet_length + 6` is smaller than its own header is unbounded too, ending at the next `payload_unit_start_indicator` as libavformat reads it (a `PES_packet_length + 6` equal to the header length is a bounded PES with an empty payload); this is the shared PES assembler, so it sets the sample sizes in the TS report, the timing and the `SampleTable` for such malformed PES without changing the PES count (accepted `spec-question` #2116). PTS wraps at 2^33. File-based TR 101 290 checks use the carried values, not an arrival clock (#569): consecutive PCRs of a PID more than 40 ms apart → `CNT-TS-2003`; a PCR going back, or more than 100 ms forward, without `discontinuity_indicator` → `CNT-TS-2004` (a 1 s gap is both); `CNT-TS-2005` compares each PCR with the straight line through its two neighbours over byte position (> ±500 ns; at most 100 listed per PID, count exact); `CNT-TS-2006` compares each PTS with the latest earlier PTS of the PID (> 700 ms; a PTS that goes back is not compared); `discontinuity_indicator` restarts both checks for the PID; PTS checks run only once the PID is known to be an ES. ffmpeg's default mpegts muxer writes a PCR every 100 ms, so recipe 33's `syn_ts_clean.ts` legitimately reports `CNT-TS-2003` (WI-4.207's clean-capture AT checks priority 1 only). `TsTiming.bitrate_per_pid` time axis = PCR of `pcr_pid` (the first program's PCR PID that carries one) interpolated linearly over packet index; windows 10/100/250/500 ms (FR-CNT-016); a window needing more than 2^24 values over all PIDs is left out. `TsTiming` is exposed by `ovt_container_ts_timing` (chapter 12 §12.3.7, WI-4.216b, #1304).

### WI-4.207 — Implement the TR 101 290 priority 1 and 2 check set and report
**Goal:** Consolidate `CNT-TS-1xxx/2xxx` into the TR 101 290 report with counts and first-occurrence offsets.
**Depends on:** WI-4.206.
**Produces:** `core/src/container/mpegts/tr101290.cpp`; fills the `TsReport` table of chapter 06 §6.4 (`checks:[TsCheck{id:string /*"1.1"*/, name, count, first_packet_index, first_offset}]`); core function behind `ovt probe --tr101290` (chapter 12 §12.2.2; the flag itself is WI-1.503's command file); tests `core/tests/container/tr101290_test.cpp`.
**Interface:** ETSI TR 101 290 v1.4.1 §5.2.1 (P1: 1.1 TS_sync_loss, 1.2 Sync_byte_error, 1.3 PAT_error_2, 1.4 Continuity_count_error, 1.5 PMT_error_2, 1.6 PID_error) and §5.2.2 (P2: 2.1 Transport_error, 2.2 CRC_error, 2.3 PCR_error/2.3a PCR_repetition_error/2.3b PCR_discontinuity_indicator_error, 2.4 PCR_accuracy_error, 2.5 PTS_error, 2.6 CAT_error).
**Steps:** 1. Timer semantics on the file's PCR time axis (the `TsTiming.bitrate_per_pid` axis, #569; with fewer than two usable PCRs the timer checks are not evaluated and the report says so): 1.3 no PAT section on PID 0 for more than 0.5 s, from packet 0 to end of file; 1.5 the same per PMT PID, from the PAT section that first named it; 1.6 an ES PID of the program map with no packet for more than `pid_timeout_ms` (default 5000, user-configurable), from the first PMT section of its program to end of file (a PID with no packet at all stays the whole-file `CNT-TS-1007`); 2.6 scrambled packets (PIDs other than 0/1) with no CAT section for more than 0.5 s inside the span of the scrambled packets (no CAT at all stays the whole-file `CNT-TS-2007`); each exceeded interval is one error, located at the packet that starts it; timer errors appear in the `TsReport` diagnostics only (#593). 2. Report builder (2.3 PCR_error counts the PCR intervals that have 2.3a, 2.3b or both, so a 1 s gap is one 2.3 plus one 2.3a and one 2.3b, #593). 3. Golden vs TSDuck (`tsp -P continuity` for CC errors, `tsanalyze` for PCR/PTS statistics) and DVB Inspector counts; exact equality for P1 counts, ±1 tolerance for timing-window checks. 4. CLI text/JSON.
**Acceptance tests:** 1. Given a clean broadcast capture, When the TR 101 290 report runs, Then it shows 0 for all P1 checks. 2. Given `syn_ts_cc_errors` (synthetic; recipe added by WI-4.207 to `recipes.json`), When the report runs, Then `Continuity_count_error == N` matching TSDuck `tsp -P continuity` count.
**Size:** S.
**Notes / pitfalls:** P3 checks are out of scope; PCR accuracy needs a stable bitrate model — use the TR's ±500 ns against the regression of PCR vs byte position.

### WI-4.208 — Implement the DASH MPD parser and segment URL expansion
**Goal:** Parse an MPD into periods/adaptation sets/representations with a fully expanded segment list.
**Depends on:** WI-1.200; an XML parser from vcpkg (`pugixml`, MIT).
**Produces:** `core/src/container/virtual_file/mpd.cpp`; `Manifest` FlatBuffer (`periods → adaptation_sets → representations → segments{url, byte_range, start_time, duration, number}`); tests on DASH-IF MPDs.
**Interface:** ISO/IEC 23009-1 §5.3 (`SegmentTemplate` `$RepresentationID$`, `$Number%05d$`, `$Time$`, `$Bandwidth$`; `SegmentTimeline S@t/@d/@r` incl. `r = −1`; `SegmentList`; `SegmentBase@indexRange` + `sidx`-driven subsegments; `BaseURL` resolution; `xlink` ignored with Info).
**Steps:** 1. XML load, namespace-tolerant. 2. Template expansion and timeline arithmetic (`presentationTimeOffset`, `timescale`, `availabilityStartTime` for static only; for a `SegmentTemplate` without a timeline `ManifestSegment.start_time = presentationTimeOffset + k × duration`, the value `$Time$` expands to). 3. `SegmentBase` → an injected `SidxResolver` callback `(url, index byte range) → parsed sidx references` derives the subsegments (no dependency on the sidx decoder or on HTTP; without a resolver a `SegmentBase` representation yields init plus one whole-resource segment and `CNT-DASH-0003`; WI-4.210 supplies the real resolver). Diagnostics `CNT-DASH-0001`…`0009` (§8.5); `ManifestPeriod.start/duration` are milliseconds, `−1` unknown (chapter 06 §6.4). 4. Tests over DASH-IF test vectors (static MPDs).
**Acceptance tests:** 1. Given `dashif/bbb_30fps.mpd`, When expanded, Then the segment URL list equals `tools/ref_mpd.py` (reference expansion using `python-mpegdash`) (`[container][dash]`). 2. Given `r = −1` timeline, When it is parsed, Then segments fill the period duration exactly.
**Size:** M.
**Notes / pitfalls:** `$Number$` starts at `startNumber` (default 1); `%0Nd` formatting; dynamic MPDs are snapshotted. `mpd::Options::max_segments` bounds the expanded segment list (production default 1 000 000, the same order as the §8.2.3 node bound); the `fuzz_mpd` target lowers it to 100 000 in builds with `FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION` so that timeline expansion of a hostile MPD fits the fuzz-smoke time limit (coordinator ruling 2026-12-21, the same precedent as the `ovt-plugin-ffmpeg` fuzz-build picture cap of #1000); the production default is unchanged.

### WI-4.209 — Implement the HLS M3U8 parser (master and media playlists)
**Goal:** Parse `#EXT-X-STREAM-INF` variants and media playlists with `#EXT-X-MAP`, `#EXTINF`, `#EXT-X-BYTERANGE`, `#EXT-X-KEY`, `#EXT-X-DISCONTINUITY(-SEQUENCE)`, `#EXT-X-MEDIA-SEQUENCE`, `#EXT-X-PROGRAM-DATE-TIME`.
**Depends on:** WI-4.208 (shared `Manifest`).
**Produces:** `core/src/container/virtual_file/m3u8.cpp`; tests on Apple examples.
**Interface:** RFC 8216 + Apple HLS extensions (`CODECS`, `VIDEO-RANGE=PQ|HLG|SDR`, `SUPPLEMENTAL-CODECS` for DV). `Manifest` mapping (#416): HLS is one period; one adaptation set per media type (`video` for `#EXT-X-STREAM-INF` and I-frame streams, `audio`/`subtitles`/… for `#EXT-X-MEDIA`); `ManifestRepresentation.timescale = 1000000` (microseconds — `#EXTINF` is decimal seconds), `ManifestSegment.start_time` = running sum of the preceding `#EXTINF` durations from 0, `number = #EXT-X-MEDIA-SEQUENCE + index`; `#EXT-X-MAP` becomes an `is_init` segment inserted before the first segment it applies to and again only when the map changes; `#EXT-X-KEY` entries are the distinct keys in `ManifestRepresentation.encryption` and `Manifest.encryption` (`iv` empty when implicit). Parse-level diagnostics `CNT-HLS-0001`..`0010` (§8.5); segment/duration/codec cross-checks stay deferred under chapter 17 OI-16.
**Steps:** 1. Line parser with attribute lists (quoted strings). 2. Variant selection data (`BANDWIDTH`, `RESOLUTION`, `CODECS`, `VIDEO-RANGE`). 3. Media playlist to segment list with byte ranges and init segments (`#EXT-X-MAP` may change per discontinuity). 4. Key info into `Manifest.encryption` (method, URI, IV) — no decryption.
**Acceptance tests:** 1. Given Apple `bipbop_adv_example_hevc/master.m3u8`, When parsed, Then variants count/attributes equal the reference parse (`tools/ref_m3u8.py` using `m3u8` PyPI) (`[container][hls]`). 2. Given a byterange playlist, When parsed, Then segments carry `byte_range{offset,length}` with offsets computed from previous entries when `@offset` is omitted.
**Size:** S.
**Notes / pitfalls:** `#EXT-X-BYTERANGE` without `@` continues from the previous segment's end; `#EXT-X-MAP` applies to following segments only.

### WI-4.210 — Implement `VirtualFile` and segment provenance
**Goal:** Present init+media segments as one `RandomAccessFile` with a `SegmentMap` and `ovt_container_segment_for_offset`.
**Depends on:** WI-4.208, WI-4.209; HTTP fetch via libcurl (vcpkg, curl licence) or platform HTTP (Android `HttpURLConnection` through JNI is **not** used — libcurl everywhere for determinism).
**Produces:** `core/src/container/virtual_file/{virtual_file.cpp, segment_cache.cpp}`; implementation of the C API `ovt_container_open_manifest(const char* url_or_path, const char* variant_selector, ovt_Container** out)` (chapter 12 §12.3.7); tests with a local HTTP server fixture (`python3 -I -m http.server` in test).
**Interface:** §8.6.7 DASH/HLS paragraph (segment numbering, `variant_selector` grammar, provenance JSON; issue #629); `SegmentMap` entry fields; cache dir `cache/segments/<sha256(url)>` (ranged segments: `sha256(url + "\n" + offset + "-" + length)`).
**Steps:** 1. Logical layout computation (sizes known from byte ranges or `HEAD`/`Content-Length`; unknown sizes fetched eagerly in order). 2. `read_exact` across segment boundaries. 3. Disk cache with size cap 2 GiB LRU. 4. Provenance JSON. 5. Tree: `styp` per segment stays top-level; `BoxNode.description` suffixed with ` [seg N]`.
**Acceptance tests:** 1. Given a local DASH-IF package served over HTTP, When opened, Then the tree equals the tree of the concatenated file (`cat init seg1..N`) and `ovt_container_segment_for_offset` returns `segment_index 3` for an offset inside the third media segment (init segment = 0; §8.6.7, issue #629) (`[container][virtual_file]`). 2. Given an HLS fMP4 variant, When its fragments are parsed, Then `TrackInfo`, `FragmentTimeline` and `tfdt` continuity checks work unchanged.
**Size:** M.
**Notes / pitfalls:** Segments may be served with `Content-Encoding: gzip` — disable via `Accept-Encoding: identity`; respect `OVT_OFFLINE=1` env to forbid network in tests.

### WI-4.211 — MXF: libavformat-only placeholder and deferred KLV reader decision record
**Goal:** Make `.mxf` open for playback/demux via Role B with a clear placeholder tree, and record the deferral.
**Depends on:** WI-1.230.
**Produces:** `core/src/container/mxf_placeholder.cpp`; `docs/adr/ADR-CNT-MXF.md` (Open question for the owner: build own KLV reader vs bmx-informed, effort 3–4 weeks); tests.
**Interface:** `ContainerTree.format == "mxf"`, root node `description = "MXF structure view not implemented (phase 4+)"`, `TrackInfo` from libavformat streams.
**Steps:** 1. Sniff (`06 0E 2B 34` with run-in search). 2. Tracks from `Demuxer::streams()`. 3. ADR text with bmx URL and licence (BSD-3-Clause, #429).
**Acceptance tests:** 1. Given corpus id `syn_mxf_op1a_xdcam` (chapter 14 §14.3.3 recipe 77, alias `op1a_xdcam.mxf`; #429), When probed, Then `format == "mxf"`, one video `TrackInfo` with `codec == MPEG2`, and playback packets are readable.
**Size:** S.
**Notes / pitfalls:** Do not start the KLV reader without an owner decision (backbone §0.2 "Open question" rule).

### WI-4.212 — CENC detail: `cbcs` pattern view, PlayReady/Widevine payload decoders in CLI, PIFF parity (part a, §16.2.6, #1309)
**Goal:** Complete the encryption report: full `EncryptionInfo` CLI output, pattern-expanded hex ranges in the GUI model, PIFF ↔ CENC equivalence. **Split** (§16.2.6, #1309, Fable reviewer): part a (this block, PR #1308) = steps 1, 2 and 4 (`pssh` summaries, PIFF parity, the internal `key_rotation()` of `cenc_report.h` with its test), acceptance tests 1 (C API form) and 2; WI-4.212b = step 3's output (the `ovt/cxx` helper, the CLI-only `key_rotation` key and text lines, `tools/fbs_to_jsonschema.py`, the re-homed test) with the original AT1 CLI line as its AT2. No schema change. WI-4.212 is Done only when a and b are.
**Depends on:** WI-1.221, WI-1.216.
**Produces:** `core/src/container/isobmff/cenc_report.cpp` (the `cbcs` pattern view and the PlayReady/Widevine `pssh` payload decoders behind `ovt probe --enc --format json`, chapter 12 §12.2.2); tests `core/tests/container/cenc_report_test.cpp`.
**Interface:** `EncryptionInfo` complete; `PsshInfo.summary` text rules (`Widevine: provider=…, key_ids=[…], policy=…`; `PlayReady: KID=…, LA_URL=…, ALGID=…`).
**Steps:** 1. Report builder across all tracks. 2. PIFF uuid boxes mapped into the same `EncryptionInfo` fields. 3. (WI-4.212b) key-rotation output over the `ovt/cxx` helper (part a keeps the internal `key_rotation()` over `EncryptionInfoT` in `cenc_report.h`, tested in `cenc_report_test.cpp`; b re-homes it over the FlatBuffer and moves the test to `core/tests/model/key_rotation_test.cpp`, assertions unchanged). 4. Tests on Bento4 PlayReady/Widevine and Smooth Streaming corpora.
**Acceptance tests:** 1. Given `syn_mp4_cenc_cbcs` (chapter 14 §14.3.3 recipe 20c) with a PlayReady `pssh` (system id `9a04f079-9840-4286-ab92-e65be0885f95`, a WRMHEADER 4.0.0.0 whose KID is the recipe's `tenc.default_KID`, little-endian GUID as the note below says) appended by the test in memory (Bento4 ships no PlayReady sample, #517), When `ovt_container_encryption` returns the track's `EncryptionInfo`, Then `pssh[0].summary` contains the KID from WRMHEADER and `samples[0].kid` equals it (the end-to-end CLI form is WI-4.212b AT2; a relocation, #1309). 2. Given `smooth_piff.ismv`, When it is parsed, Then `EncryptionInfo.scheme_type == "piff"` and per-sample IVs are listed.
**Size:** S.
**Notes / pitfalls:** PlayReady KID in WRMHEADER is base64 of a little-endian GUID — byte-swap the first three fields to compare with `tenc.default_KID`.

### WI-4.212b — Key-rotation output of `ovt probe --enc` (part b of WI-4.212, §16.2.6, #1309)
**Goal:** Step 3 of WI-4.212 as output: the Qt-free helper `core/include/ovt/cxx/model/key_rotation.hpp` + `core/src/model/key_rotation.cpp` (`std::vector<KeyRun> key_rotation(const fb::EncryptionInfo&)` over the FlatBuffer, §8.4.4 rule 7), the CLI-only `key_rotation` JSON key and `text` lines of `ovt probe --enc` (chapter 12 §12.2.2; `csv` unchanged, the per-sample rows carry `kid`), the `probe` shape in `tools/fbs_to_jsonschema.py` as `bitrate` is (#829), the re-homed test. The Container panel's encryption view shows the same runs through the same helper when that model is built (not an acceptance test here). No schema change, no C header, no export-map entry.
**Depends on:** WI-4.212, WI-1.503.
**Produces:** `core/include/ovt/cxx/model/key_rotation.hpp`, `core/src/model/key_rotation.cpp`, `core/tests/model/key_rotation_test.cpp` (moved from `cenc_report_test.cpp`), the `--enc` output wiring in `cli/src/cmd/probe.cpp`, `tools/fbs_to_jsonschema.py` update, tests.
**Interface:** §12.2.2 `--enc` row and Output paragraph; §8.4.4 rule 7.
**Steps:** 1. Helper and moved test. 2. JSON key and text lines. 3. `fbs_to_jsonschema.py`. 4. Tests; reword the `SPEC-ASSUMPTION(#1309)` comment in `cenc_report.h`.
**Acceptance tests:** 1. Given a `cenc` fragmented MP4 built in memory by the test (`tenc` KID A; a traf-level `sgpd`/`sbgp` pair of type `seig` maps every sample from 48 on to KID B; no corpus dependency, `[fast]`; #1453), When `ovt probe f.mp4 --enc -f json` runs, Then `key_rotation` has two entries with `first_sample` 0 and 48 and the second's `kid` equals the `seig` KID. 2. Given `syn_mp4_cenc_cbcs` with the PlayReady `pssh` of WI-4.212 AT1 appended and written to a temporary file, When `ovt probe --enc --format json` runs, Then the appended PlayReady `pssh` entry's `summary` (the last one, since recipe 20c already writes a Common-system `pssh`; `[needs-corpus]`, #1453) contains the KID from WRMHEADER and `samples[0].kid` equals it.
**Size:** S.
**Notes / pitfalls:** `--enc` asks for all samples (`count = 0`), so `samples[]` is complete and the runs are computable by any consumer.

### WI-4.213 — HEIF derived items, MIAF checks and item payload view
**Goal:** Resolve `grid`/`iovl`/`iden` derived images, run MIAF structural checks, and expose item payload bytes for the hex view.
**Depends on:** WI-1.214, WI-1.222.
**Produces:** `core/src/container/isobmff/heif_items.cpp`; fills the `ItemInfo` table of chapter 06 §6.4 (`item_id, type, name, properties:[string], extents:[ByteSpan], references:[ItemReference{type, to_item_id}], is_primary, is_hidden, derived_of:[uint], width, height`; root vector `ContainerRoot.items`); implementation of the C API `ovt_container_items(ovt_Container*, ovt_Buffer* out)` and `ovt_container_item_bytes(ovt_Container*, uint32_t item_id, ovt_Buffer* out)` (chapter 12 §12.3.7); tests `core/tests/container/heif_items_test.cpp`.
**Interface:** 23008-12 §6.6 (`grid` payload: `version u8`, `flags u8`, `rows_minus_one u8`, `columns_minus_one u8`, `output_width u16/u32`, `output_height u16/u32`; `iovl`: `version`, `flags`, `canvas_fill_value u16[4]`, `output_width/height`, `[horizontal_offset, vertical_offset]`); MIAF checks `CNT-8010..8014` (scope and exemptions in §8.4.5, #930). `ItemInfo.width/height` come from `ispe` when present, else from the `grid`/`iovl` payload's `output_width/height`; `iden` and coded items without `ispe` stay 0 (#930; the `ovt_container.fbs` comment still says "0 otherwise" until the next schema PR). `ovt_container_item_bytes` statuses: §12.3.7 (#930).
**Steps:** 1. Item index with resolved extents (`idat` construction method). 2. Derived item payload decoders. 3. MIAF checks. 4. Item bytes service via page cache. 5. Tests on Nokia conformance and iPhone HEICs.
**Acceptance tests:** 1. Given `heif_heic_grid` (Nokia conformance, §8.9.3), When items are listed, Then the primary item is `grid` with `rows × columns` tiles referencing `hvc1` items and `output_width/height` equal `ispe` of the primary (`[container][heif][items]`). 2. Given an AVIF missing `pixi`, When it is parsed, Then `CNT-8012`.
**Size:** M.
**Notes / pitfalls:** `grid` `flags & 1` selects 32-bit output dimensions; tiles are in row-major order via `dimg` references.

### WI-4.214 — Phase-4 hand decoders (rows marked phase 4 in §8.3.1–§8.3.10)
**Goal:** Add the remaining decoders: `trgr`, `elng`, `hmhd`, `pdin`, `text` (QT), `dfLa`, `dac3/dec3`, `st3d/sv3d`, `ccst`, `chnl`, `padb`, `stdp`, `stsh`, `leva`, `grpl`, `xml /bxml`, `ipro`, 3GPP asset boxes, `tcmi`, `load`, `clip/crgn`, `matt/kmat`, `glbl`, Sony/Canon uuids.
**Split (§16.2.6, PR #947):** part a (this block) delivers `dfLa`, `dac3/dec3`, `chnl`, `ccst`, `st3d/sv3d/proj`, `padb`, `stdp`, `stsh`, the `grpl` entity groups, `ipro`, `xml /bxml` and the walker's descent into `trgr` (`elng`, `hmhd`, `pdin` and `leva` were decoded by earlier WIs); part b (WI-4.214b, below) delivers the 3GPP asset boxes, the QuickTime `text`, `tcmi`, `load`, `clip/crgn`, `matt/kmat` and `glbl` boxes and the Sony/Canon uuids (`MTDT`). AT3 is owned by both parts and the WI is Done only when it holds over the whole corpus. `padb`, `stdp` and `stsh` are this WI's (their §8.3 rows are phase 4); WI-1.210 no longer lists them (#945 ruling 2026-12-01).
**Depends on:** WI-1.216.
**Produces:** `core/src/container/isobmff/decoders/phase4_misc.cpp`; tests `core/tests/container/phase4_decoders_test.cpp`; goldens under `tests/golden/isobmff/`.
**Interface:** §8.3 rows with Phase 4.
**Steps:** 1. Audio codec configs (`dfLa`, `dac3/dec3`, `chnl`). 2. Spatial media and 3GPP. 3. Rare ISO boxes. 4. QuickTime leftovers. 5. Goldens vs MP4Box/mp4ff.
**Acceptance tests:** 1. Given a `dec3` box built by the test from the ETSI TS 102 366 Annex F layout (`data_rate`, `num_ind_sub` = 1, one dependent substream, `flag_ec3_extension_type_a` = 1; the GPAC test suite has no E-AC-3 JOC file, #517), When probed, Then `dec3.data_rate`, `num_ind_sub` and the Atmos flag equal the values the box was built from. 2. Given an `st3d`/`sv3d` box tree (part a: hand-built per the Google Spatial Media spec v2 — `svhd`, `proj`/`prhd`/`equi`; part b: the corpus file `syn_mp4_sv3d_equi` of chapter 14 §14.3.3 recipe 79, its AT4; #959), When probed, Then `proj/equi` bounds decode. 3. Given the conformance corpus on the Mac Mini, When the box-coverage count is taken (numerator: walked boxes whose registry row has a hand decoder; denominator: walked boxes whose registry kind is `Leaf` or `ContainerWithPrefix` (`BoxKind`, §8.2.3) — boxes of kind `Container` and `Opaque` have no fields to decode and the 8-byte zero-type `wave` terminator of §8.3.10 is a structural marker, so they are left out of both counts; the `ilst` item wrappers (`©nam`, `©too`, `trkn`, … — each "a container of `data`" per the §8.3 iTunes row, named by the `ilst/*` wildcard decoder) and the 4-zero-byte `mp4a` placeholder inside `wave` are containers or placeholders in that sense and leave both counts too, while an unknown fourcc (`CNT-1001`, no registry row) and a sample entry without `fields` (a `ContainerWithPrefix` whose prefix was not decoded) count as undecoded (#954, #964); from `ovt probe --format json` over every corpus file, recorded as a manual record in `docs/acceptance/wi/WI-4.214.md` with the command, output, date and machine until a WI delivers a reusable report; #945), Then ≥ 99 % of the counted boxes are decoded by a hand decoder (held by parts a and b together; part a records its interim figure).
**Size:** M.
**Notes / pitfalls:** `dec3.chan_loc` exists only when `num_dep_sub > 0`. `dec3`'s substream loop runs `num_ind_sub + 1` times (ETSI TS 102 366 F.6.2.1 defines the field as count minus one).

### WI-4.214b — Phase-4 hand decoders: 3GPP asset, QuickTime and vendor boxes (follow-up to WI-4.214, §16.2.6)
**Goal:** The decoders part a left out: the 3GPP asset boxes of the §8.3.7 row (`titl`, `dscp`, `perf`, `auth`, `gnre`, `albm`, `kywd`, `loci`, `rtng`, `clsf`, `yrrc`), the QuickTime `text` sample entry and `tcmi`, `load`, `clip/crgn`, `matt/kmat`, `glbl`, and the Sony/Canon uuids (`MTDT`), with their registry rows and fuzz targets (#945).
**Depends on:** WI-4.214 (part a), WI-1.216.
**Produces:** the remaining decoders in `core/src/container/isobmff/decoders/phase4_misc.cpp` (or a sibling file), registry rows in `tools/registry_inputs/ovt_extra_boxes.json`, generated fuzz targets, tests in `core/tests/container/phase4_decoders_test.cpp`, `tools/inject_sv3d.py` and the `syn_mp4_sv3d_equi` corpus entry (chapter 14 §14.3.3 recipe 79, #959), the `syn_3gp_asset` and `syn_mov_text_chapters` corpus entries with the chapter input `tests/corpora/synthetic/chapters.ffmeta` (`;FFMETADATA1` header and `[CHAPTER]` sections; recipe 80, #966), and the final AT3 figure and the AT4 record in `docs/acceptance/wi/WI-4.214.md`; the MP4Box/mp4ff goldens under `tests/golden/isobmff/` are WI-4.214c's (#966).
**Interface:** §8.3 rows with Phase 4 (3GPP TS 26.244 §8, QTFF, vendor uuids).
**Steps:** 1. 3GPP asset boxes. 2. QuickTime leftovers. 3. Vendor uuids. 4. Recipe 80 (`syn_3gp_asset`, `syn_mov_text_chapters`; the goldens vs MP4Box/mp4ff moved to WI-4.214c, #966). 5. AT3 record over the whole corpus. 6. `tools/inject_sv3d.py`, recipe 79 and the AT4 record (#959). 7. The AT3 count script excludes the `ilst` item wrappers and the `wave`/`mp4a` placeholder and the record lists every remaining undecoded node by fourcc and parent or handler context (#964).
**Acceptance tests:** 1. Given `syn_3gp_asset` (chapter 14 §14.3.3 recipe 80: `perf`, `titl`, `gnre`, `albm`, `yrrc`, `loci`), When probed, Then the strings and the location decode with the language tag (#966). 2. Given `syn_mov_text_chapters` (recipe 80, a `text` chapter track) and a hand-built native QuickTime `text` sample entry, When probed, Then the `text` sample entry fields decode in both; the FFmpeg file may report `CNT-1007` because FFmpeg writes the 3GPP `tx3g` layout under the `text` fourcc (#966). 3. The WI-4.214 AT3 rule over the whole corpus (≥ 99 % of the `Leaf`/`ContainerWithPrefix` boxes, #954), recorded in `docs/acceptance/wi/WI-4.214.md`. 4. Given `syn_mp4_sv3d_equi` (recipe 79) on the Mac Mini, When probed, Then `st3d.stereo_mode`, `prhd` and the `proj/equi` bounds equal the values the injector wrote (the WI-4.214 AT2 fields from a corpus file; manual record in `docs/acceptance/wi/WI-4.214.md`, #959).
**Size:** S.
**Notes / pitfalls:** part b of a split, not a narrowing: WI-4.214 is Done only when both parts are (#945, coordinator ruling 2026-12-01); the MP4Box/mp4ff goldens are WI-4.214c's and do not hold up Done for parts a and b (#966).

### WI-4.214c — Phase-4 hand decoders: MP4Box/mp4ff goldens (follow-up to WI-4.214, §16.2.6)
**Goal:** The golden comparison that WI-4.214b step 4 carried before #966: `tests/golden/isobmff/` goldens for the phase-4 decoders of parts a and b (`dfLa`, `dac3/dec3`, `chnl`, `ccst`, `st3d/sv3d`, `padb`/`stdp`/`stsh`, `grpl`, `ipro`, `xml /bxml`, the 3GPP asset boxes, the QuickTime `text`/`tcmi`/`load`/`clip`/`matt`/`glbl` boxes) against MP4Box and mp4ff, scheduled once MP4Box is installed on the Mac Mini (owner item).
**Depends on:** WI-4.214 (part a), WI-4.214b.
**Produces:** the goldens under `tests/golden/isobmff/` and their `ctest -L golden` registrations in `tests/golden/CMakeLists.txt`, tagged `[needs-oracle:MP4Box]` / `[needs-oracle:mp4ff-info]` (chapter 14 §14.2.5); the `tests/golden/isobmff/cta_cmaf_video_cmfv.mp4boxjs.json` golden (§14.4.9) moved to WI-4.214d: `cta_cmaf_video_cmfv` is `unverified`/`slow` because the CTA download holds init + segments (#517), so the golden waits for the `cmaf_concat` post step and WI-1.211 AT1 keeps its self-consistency check until then (#1114).
**Interface:** §8.3 rows with Phase 4; chapter 14 §14.4.0 (common oracle mechanics), §14.4.6 (MP4Box), §14.4.7 (mp4ff), §14.4.9 (mp4box.js, for the WI-1.211 AT1 golden).
**Steps:** 1. Generate the goldens in the oracle image. 2. Register them. 3. Run on the Mini and record.
**Acceptance tests:** 1. Given the oracle image with MP4Box and mp4ff, When `ctest -L golden -R isobmff_phase4` runs, Then the box tree (path, size, order) of every phase-4 decoder exercised by the `syn_*` fixtures (three files, recipe 80 among them) matches its golden under the chapter 14 §14.4 tolerance (#1114: MP4Box 2.4 `-diso` prints only `version`/`flags` for `st3d`, `svhd`, `prhd`, `equi` and nothing for the 3GPP asset boxes or the QuickTime `text` entry, and mp4ff v0.48.0 prints no fields for them, so field values cannot be checked against these oracles). 2. Given the goldens, When they are regenerated twice, Then the bytes are identical (§0.7.5).
**Size:** S.
**Notes / pitfalls:** part c of the WI-4.214 split (#966); the DoD golden rule (chapter 14 §14.1.2 item 2) applies to these decoders through this WI, not through parts a and b. #1114: none of `dfLa dac3 dec3 chnl ccst padb stdp stsh grpl ipro xml bxml` occurs in the cached ISOBMFF corpus, so their goldens and the CTA mp4box.js golden are WI-4.214d; WI-4.214 stays not Done for the golden rule on those fourccs until WI-4.214d.

### WI-4.214d — Phase-4 hand decoders: fixtures and goldens for the fourccs absent from the corpus (follow-up to WI-4.214, §16.2.6)
**Goal:** Corpus files or hand-built fixtures carrying `dfLa`, `dac3`/`dec3`, `chnl`, `ccst`, `padb`, `stdp`, `stsh`, `grpl`, `ipro` and `xml `/`bxml`, their MP4Box/mp4ff box-tree goldens, and the `tests/golden/isobmff/cta_cmaf_video_cmfv.mp4boxjs.json` golden (§14.4.9) once the `cmaf_concat` post step of #517 makes the CTA file whole (#1114).
**Depends on:** WI-4.214c.
**Produces:** manifest entries or chapter 14 §14.3.3 recipes for the fixtures; the goldens under `tests/golden/isobmff/` and their `ctest -L golden` registrations in `tests/golden/CMakeLists.txt`; the `cta_cmaf_video_cmfv.mp4boxjs.json` golden and the WI-1.211 AT1 switch from the self-consistency check to it.
**Interface:** WI-4.214c Interface line; chapter 14 §14.4.9 (mp4box.js).
**Steps:** 1. One fixture per fourcc, synthetic recipe preferred. 2. Goldens and registrations. 3. CTA golden after #517. 4. Run on the Mini and record.
**Acceptance tests:** 1. Given the fixtures, When `ctest -L golden -R isobmff_phase4` runs, Then every fourcc listed in the Goal has a box-tree golden that matches. 2. Given the whole `cta_cmaf_video_cmfv`, When WI-1.211 AT1 runs against the mp4box.js golden, Then it passes.
**Size:** S.
**Notes / pitfalls:** split out of WI-4.214c by #1114; WI-4.214 is Done only when parts a–d are.

### WI-4.215 — Container-backed analysis path: `codec_private` hand-over (part a, §16.2.6, #1358)
**Goal:** For every container-backed analysis path (ISOBMFF today, Role B once WI-4.215b lands), hand WI-1.233's `resolve_codec_private()` result to the plugin's `create()` and push Annex B parameter sets once before the first slice (#1060). **Split** (§16.2.6, #1358): this part = step 4 and acceptance test 3, which apply on the ISOBMFF path today and do not need the Matroska `Reader`; WI-4.215b = the Role B integration (steps 1–3, acceptance tests 1 and 2) plus the TS `track_info()`.
**Depends on:** WI-1.233.
**Produces:** updates to `core/src/demux/codec_private.cpp` and the container-backed session construction in `core/src/api/analysis_api.cpp` (`codec_private` option, `annexb` parameter-set pre-push); `core/tests/analysis/test_codec_private_create.cpp`.
**Interface:** WI-1.233 `resolve_codec_private()` / `annexb_parameter_sets()`; chapter 7 §7.5.3 A3 `create(codec_private, …)`.
**Steps:** 1. Pass `resolve_codec_private(stream, track)` to the `AnalysisSession` options (`codec_private`) for every container-backed stream. 2. Push `parameter_sets` before the first slice for `annexb` tracks (WI-1.233 delivers the extraction only). 3. Test.
**Acceptance tests:** 1. Given `syn_h265_main10_hev1.mp4` analysed with a plugin, When `create()` is called, Then it receives the `hvcC` payload (`test_codec_private_create`; a fake plugin records the bytes).
**Size:** S.
**Notes / pitfalls:** step 4 and this acceptance test were assigned here by #1060 (Reviewer C, 2026-12-13): no WI owned handing the `codec_private` bytes to `create()` for container-backed streams; `analysis_api.cpp` built sessions for elementary streams only. Until pass 90 lands the owner implements this part only, marked `SPEC-ASSUMPTION(#1358)`. No public interface change.

### WI-4.215b — Container-backed analysis path: Role B (TS, Matroska) integration and TS `track_info()` (part b of WI-4.215, §16.2.6, #1358)
**Goal:** Make `unit_source_policy` return `OwnReader` for `ebml`/`mpegts` and wire their `SampleTable`s into the analysis path, with Role A and Role B producing identical unit bytes; and give the MPEG-TS `Reader` a `track_info()` built from the PMT (WI-4.205 parses it; no other item owned it).
**Depends on:** WI-4.215, WI-4.202e, WI-4.206.
**Produces:** updates to `core/src/container/unit_source.cpp`, the per-reader sample-read hook (internal) used by the Role A unit source, `track_info()` in `core/src/container/mpegts/`; tests `core/tests/demux/role_equivalence_test.cpp` comparing Role A vs Role B unit streams on MKV/TS corpora.
**Interface:** §8.1.1 rule 4; `CNT-0001`; `Reader` (internal). No public interface change; a new exported function (for example a public "read sample bytes") would go to the Fable reviewer first.
**Steps:** 1. Policy switch. 2. Role A reads TS samples through PES reassembly (`read_pes_payload`, not one `view(offset, size)`; the `SampleTable` `offset`/`size` keep their §8.4 meaning and unit `file_span`s follow the #953 rule) and re-inserts Matroska header-stripping bytes (`ContentCompAlgo` 3: `ContentCompSettings` prepended to each frame, as libavformat does; `locate_stripped` of WI-1.126c finds the units), so unit bytes equal libavformat's packets. 3. Unit stream equivalence test (sequence of unit hashes from Role A equals Role B for the same track, after stripping libavformat-inserted parameter sets if any). 4. Seek-to-sample through the internal `Reader::seek_sample` (§8.7.5; last `is_sync` sample at or before the target, #2114). 5. TS `track_info()` from the PMT.
**Acceptance tests:** 1. Given every MKV/TS corpus file, When units are produced by both roles, Then the SHA-256 of concatenated unit bytes match (`[demux][equivalence]`). 2. Given `Reader::seek_sample(…, 1000)` on an MKV, When it is called, Then it lands on a keyframe ≤ 1000 whose DTS is a `CueTime` of the file's Cues and no sample between it and the target is a keyframe (a file with 1000 or fewer samples is sought at its last sample; #2114).
**Size:** M.
**Notes / pitfalls:** libavformat's Matroska demuxer may merge or split frames with lacing — compare at the unit level, not packet level. No per-track fallback to Role B for header-stripped Matroska or TS PES: that would narrow acceptance test 1; a genuine remaining exception is a `spec-question`, not a silent fallback (#1358). Ruled exceptions: Matroska frames compressed with `ContentCompAlgo` 0, 1 or 2 are `OVT_E_UNSUPPORTED` (§8.1.1 rule 4, #2115); the stripped-prefix location rule of WI-1.126c stays (a frame whose stripped bytes lie inside the first unit's length field is located at its `SampleTable` offset minus the prefix length, otherwise the unit `file_span`s start at the frame position and `CNT-0001` reports it as for MPEG-TS, #2115); `ts_test_125` (no PAT/PMT, 11 packets on one PID) is the one named exemption of acceptance test 1, and the test checks that Role A refuses it with `OVT_E_UNSUPPORTED` while any other file without a track fails (#2116); a PES shorter than its header is unbounded (WI-4.206 Notes, #2116).

### WI-4.216 — Container panel exports and Python bindings for container views (part a, §16.2.6, #1304)
**Goal:** Expose `ContainerTree`, `SampleTable`, `FragmentTimeline`, `EditList`, `EncryptionInfo`, `HdrMetadata`, `TsTiming` in the Python module and as CSV exports. **Split** (§16.2.6, #1304, Fable reviewer): part a (this block) = Python wrappers over the existing C API, `--enc -f csv`, acceptance tests 1–3; WI-4.216b = the two new `ovt/container.h` entry points `ovt_container_edit_list` and `ovt_container_ts_timing`, `ovt probe --edits` (JSON/text/csv), Python `edit_list`/`ts_timing`. WI-4.216 is Done only when a and b are.
**Depends on:** WI-1.235, WI-1.503, WI-4.540 (Python module skeleton).
**Produces:** the derived-view wrappers in `python/ovt/_container.py` (pybind11 wrappers returning FlatBuffer objects + `to_json()`/`to_pandas()`; file owned by WI-4.540); the `--enc -f csv` column set of `ovt probe` (chapter 12 §12.2.2; `--samples`/`--fragments` csv already print the chapter 12 sets); tests `python/tests/test_container.py`.
**Interface:** chapter 12 §12.4 names (they win over earlier wording here): `ovt.open(path).container.tree()`, `.tracks`, `.samples(track, first, count)`, `.fragments(track)`, `.encryption(track, first=0, count=None)`, `.hdr_metadata(track)`, `.bytes(offset, length)`; `to_json()`/`to_pandas()` on the returned records (`to_pandas()` imports pandas lazily and raises `ImportError("to_pandas() needs pandas")` when absent; pandas is not a wheel dependency). CSV columns are the chapter 12 §12.2.2 sets, not schema order (#1304).
**Steps:** 1. Bindings. 2. `--enc` CSV writer. 3. Tests round-tripping JSON ↔ FlatBuffers.
**Acceptance tests:** 1. Given an MP4 `f.mp4`, When `python -c "import ovt; print(len(ovt.open('f.mp4').container.samples(0).dts))"` runs, Then it prints the sample count. 2. Given `f.mp4`, When `ovt probe f.mp4 --samples --format csv` runs, Then the header line is `index,offset,size,dts,pts,duration,sync,chunk,sample_group_flags`. 3. Given an encrypted `cenc` MP4, When `ovt probe f.mp4 --enc -f csv` runs, Then the header is `sample_index,is_protected,kid,iv,scheme,crypt_byte_block,skip_byte_block,subsample_count,clear_bytes,protected_bytes,senc_entry_offset` and the row count equals the `EncryptionInfo.samples` length.
**Size:** S.
**Notes / pitfalls:** Never `eval` in Python wrappers (backbone §0.7.8); large tables go through `memoryview` not Python lists. **Overlap:** this WI extends `python/ovt/_container.py` of WI-4.540 with the derived views and the `csv` column sets of `ovt probe` (WI-1.503); no `python/ovt/container.py`, no `--csv` flag (`--format csv`). See chapter 16 §16.3.

### WI-4.216b — `ovt_container_edit_list`, `ovt_container_ts_timing`, `ovt probe --edits` (part b of WI-4.216, §16.2.6, #1304)
**Goal:** Reach the resolved `EditList` and the MPEG-TS `TsTiming` through the public C API (chapter 12 §12.3.7): `ovt_container_edit_list(container, track_index, job, out)` and `ovt_container_ts_timing(container, job, out)` in `ovt/container.h` with exports in `core/ovt_core.map`/`.exports`, the internal `Reader::edit_list()` virtual, `ovt probe --edits` per `--track` (JSON/text and csv, replacing the `CLI-0012` "no C entry point" branch; `--edits` leaves the `check_csv` exclusion list), Python `edit_list(track)` and `ts_timing()`. No `--ts-timing` probe flag: `ContainerRoot.ts_timing` is reached through Python and the GUI graph (WI-4.206's consumer); a CLI view would be its own `spec-question`.
**Depends on:** WI-4.216, WI-1.220, WI-4.206.
**Produces:** the declarations in `core/include/ovt/container.h`, implementations in `core/src/container/container.cpp` (first statement `clear_last_error()`/`jobs::run` per `tools/check_c_api.py --sources`; both out buffers caller-owned, `ovt_buffer_free`), `Reader::edit_list(int track_index, jobs::Cancel&)` (empty = format without edit lists or unknown track, mirroring `fragments()`), the `--edits` wiring in `cli/src/cmd/probe.cpp`, the Python methods, tests.
**Interface:** §12.3.7 declarations and comments; §12.2.2 `--edits` row; §12.4 `edit_list`, `ts_timing` (`ts_timing()` raises `ovt.Unsupported` on a non-TS container). Public header: Fable reviewer.
**Steps:** 1. Header, implementations, exports, `check_c_api.py`. 2. `Reader::edit_list()` for ISOBMFF (`build_edit_list` with the track's `SampleTable` for `first_sample`/`last_sample`). 3. `ovt probe --edits`. 4. Python methods. 5. Tests.
**Acceptance tests:** 1. Given an MP4 whose `elst` has one empty edit followed by a normal edit, When `ovt probe f.mp4 --edits -f json` runs, Then `edit_lists[0].segments` has two entries with kinds `empty`, `normal` and `implied_start_offset` equals the `elst` media time. 2. Given a track without `elst`, When `ovt_container_edit_list` runs, Then `OVT_OK` and `segments` is the one implicit `normal` segment of §8.4.2 step 1 (`media_time` 0). 3. Given `ts_h264_dvb` (which carries no PCR and 916 teletext PES, #1304 comment 7983571661: the WI-4.216b implementer's finding, accepted by the Fable reviewer in the pass-88 review), When `python -c "import ovt; print(len(ovt.open('f.ts').container.ts_timing().pts_dts))"` runs, Then it prints the number of PES packets `ffprobe -show_packets` lists (916); and Given an MPEG-TS file with PCRs (the in-tree `core/tests/data/container_stream/h264.mpegts`, muxed by ffmpeg), When `ts_timing().pcr` is read, Then its count, packet indices and 27 MHz values equal an independent reading of the adaptation-field PCRs. 4. Given an MP4, When `ovt_container_ts_timing` runs, Then `OVT_E_UNSUPPORTED`.
**Size:** M.
**Notes / pitfalls:** `ovt_container_edit_list` takes a job because the sample-table walk is lazy on a long file and `jobs::run` maps `Cancelled`/`bad_alloc` at the boundary (§12.3.1 rule 8); `--hdr -f csv` stays `CLI-0006`.

### WI-4.217 — Run the §8.4.6 sync-sample probe over non-ISOBMFF SampleTables (Matroska, MPEG-TS)
**Goal:** Close the gap of #1312: the §8.4.6 bitstream-level probe (`core/src/container/isobmff/hdr_summary.cpp`, `Summary::probe`) takes an ISOBMFF `trak` node and `SampleTable` and reads the sample entry's `hvcC`/`avcC`/`av1C`/`dvcC`, so on Matroska and MPEG-TS the in-band Dolby Vision RPUs (NAL type 62, profiles 5 and 8), HDR10+ SEI T.35, SEI mastering/light-level and SPS colour are never read, `CNT-5011` is never raised and `has_hdr10plus` only reflects the BlockAdditions T.35 header. Split `Summary` into a container-independent core (codec configuration bytes, a sample reader, a sample list) plus per-container front ends; ISOBMFF output stays byte-identical (goldens unchanged).
**Depends on:** WI-4.202b, WI-4.206, WI-1.240a, WI-1.240d.
**Produces:** the container-independent probe core and the ISOBMFF front end in `core/src/container/isobmff/hdr_summary.cpp` (or a sibling under `core/src/container/`), a Matroska front end (codec from `CodecID`, configuration from the `TrackInfo.codec_private` entries selected by fourcc, §8.6.7, the DV configuration from its own entry, samples from `build_sample_table`, sync samples from `is_sync`), an MPEG-TS front end on the same interface (in-band parameter sets, no configuration record), tests.
**Interface:** §8.4.6 `HdrProbeOptions` and the two-level summary (boxes win for colour, §8.4.6 rule 1); `HdrMetadata` (chapter 06 §6.4); internal, no public C API change.
**Steps:** 1. Consume the WI-1.240a probe core (`core/src/color/bitstream_probe.{hpp,cpp}`) as the ISOBMFF front end's core; goldens unchanged (#1356). 2. Matroska front end. 3. MPEG-TS front end (internal until WI-4.217c exposes it through `Reader::hdr_metadata`, accepted `spec-question` #2127). 4. Merge the probe result into `HdrMetadata` with the box-level and BlockAdditions signals. 5. Tests.
**Acceptance tests:** 1. Given `dv_p5.mkv` (`syn_mkv_dv_p5`), When `ovt_container_hdr_metadata` runs on its video track, Then the result reports a `nal_62_rpu` signal with the sample index of the first sync sample that carries one. 2. Given a Matroska file with the in-band HDR10+ T.35 SEI, mastering SEI and NAL 62 of `syn_h265_hdr10plus`, built by the test (the `mkvmerge` remux of the real clip is a nightly check once the oracle image has `mkvmerge`; accepted `spec-question` #2113), When probed, Then `sei_t35_hdr10plus` is reported and `has_hdr10plus` is true. 3. Given a Matroska track with a `dvcC` mapping whose probed sync samples carry no RPU (built by the test), When probed, Then `CNT-5011` is raised. 4. Given the ISOBMFF `hdr` goldens of chapter 14, When the split probe runs, Then they are unchanged.
**Size:** M.
**Notes / pitfalls:** the probe bounds (`max_sync_samples`, `max_bytes`) apply per container alike; Matroska lacing means one Block may hold several samples — probe by sample, not by Block. The HDR class of the merged result comes from WI-1.240d's shared classifier (`ovt_color_hdr_kind`), which lands first; this WI adds no classification of its own. Gaps ruled on `spec-question` #2113: a Matroska track with `ContentEncodings` (header stripping, compression, encryption; `ContentCompAlgo` 3 is common in older mkvmerge output) is not probed in-band, its `probed_samples` stays the BlockAdditions count and it gets no `CNT-5011`, since nothing was looked at; WI-4.215b's `Reader::read_sample` is the place that lifts this. On MPEG-TS only stream types 0x1B (AVC) and 0x24 (HEVC) are probed other streams are not probed. The TS front end is internal and is not reached through `ovt_container_hdr_metadata` (§8.4.6 and WI-1.240b keep TS on `ovt_stream_color`) until WI-4.217c wires it in (accepted `spec-question` #2127); the PMT Dolby Vision descriptor and AV1-in-TS (registration descriptor `AV01`) are WI-4.217b.

### WI-4.217b — MPEG-TS Dolby Vision descriptor and AV1 for the HDR probe (#2120)
**Goal:** decode the PMT `DOVI_video_stream_descriptor` (tag `0xB0`, in the ES_info loop of the video PID; body `dv_version_major` u(8), `dv_version_minor` u(8), `dv_profile` u(7), `dv_level` u(6), `rpu_present_flag` u(1), `el_present_flag` u(1), `bl_present_flag` u(1), then when `bl_present_flag == 0` and at least 2 bytes remain `dependency_pid` u(13) and 3 reserved bits, then when one more byte remains `dv_bl_signal_compatibility_id` u(4), `dv_md_compression` u(2) and 2 reserved bits; the layout as FFmpeg's `libavformat/mpegts.c` reads it, citing Dolby's "Dolby Vision Streams Within the MPEG-2 Transport Stream Format" v1.2, not read from Dolby's document) into the track's configuration (profile, level, the three flags, the compatibility id, 0 with no trailing byte, and `dependency_pid` when present; a body under 4 bytes is no configuration: the PID is kept and nothing is recorded or reported; `dv_md_compression` is ignored; pairing a dual-PID profile 7 EL with its BL through `dependency_pid` is out of scope, an EL-only PID is probed like any other) and AV1-in-TS detected by `stream_type` `0x06` with a registration descriptor (tag `0x05`, length 4, `format_identifier` `AV01`, accepted anywhere in the ES_info loop; any other `0x06` PID is not probed); AV1 payloads follow the AOM "Carriage of AV1 in MPEG-2 TS" Working Group Draft of 25 March 2026 §3.2: each OBU sits in a `ts_open_bitstream_unit`, a `0x000001` start code and then the low-overhead OBU with emulation prevention bytes (`0x03`), so the front end splits the PES payload on start codes, removes the emulation prevention bytes and then parses each OBU (`obu_has_size_field` may be 0 or 1); one PES is one access unit and temporal delimiters may be absent; the AV1 video descriptor (tag `0x80`) is not read; add the AV1 front end of the probe (metadata OBUs, sequence header `color_config`); compare the configuration with the bitstream as ISOBMFF and Matroska do (`CNT-5010`/`CNT-5011`). Internal, no user-visible change; it comes before WI-4.217c because without the descriptor `CNT-5010`/`CNT-5011` have no configuration to compare against (Reviewer C on `spec-question` #2127).
**Depends on:** WI-4.217.
**Produces:** the PMT descriptor decoding in `core/src/container/mpegts/`, the AV1 front end of `hdr_probe_ts.cpp`, tests built with the `mpegts_pes_test` builders, `fuzz_mpegts` coverage.
**Interface:** §8.4.6 rules and bounds; `HdrMetadata` (chapter 06 §6.4); internal, no public C API change.
**Steps:** 1. `DOVI_video_stream_descriptor` into the track configuration. 2. `AV01` registration descriptor and the AV1 probe front end. 3. Configuration-versus-bitstream comparison (`CNT-5010`/`CNT-5011`). 4. Tests and fuzzing.
**Acceptance tests:** 1. Given a synthetic TS with a PMT `DOVI_video_stream_descriptor` and HEVC PES payloads carrying NAL 62 RPUs, When probed, Then the configuration reports the descriptor's profile and `rpu_present` and the bitstream reports `nal_62_rpu` with no `CNT-5011`. 2. Given the same descriptor over payloads without an RPU, When probed, Then `CNT-5011` is raised. 3. Given a synthetic TS with an `AV01` registration descriptor and AV1 payloads built with start codes and emulation prevention bytes, at least one OBU payload containing a `00 00 0x` run, whose sequence header carries a PQ `color_config`, When probed, Then the AV1 front end reports it. 4. Given a redistributable DOVI-in-TS corpus file, When the nightly runs, Then the probe matches the file's declared profile (synthetic only when no such file is redistributable).
**Size:** S–M.
**Notes / pitfalls:** stream types other than 0x1B, 0x24 and the `AV01`-registered PID are not probed. The AT1/AT2 fixture set also holds a `bl_present_flag = 0` descriptor with `dependency_pid` and a compatibility byte (the id comes from the byte after the PID field), a 4-byte descriptor (compatibility id 0) and a 3-byte one (ignored, no code). FFmpeg's mpegts muxer writes no `0xB0` descriptor, so it cannot produce a fixture; when the core FFmpeg flavour has the mpegts demuxer, a fast test may check that its `AV_PKT_DATA_DOVI_CONF` and this decoder agree on each synthetic descriptor. AT4 runs synthetic when no redistributable DOVI-in-TS file is found; the PR body records the search (accepted `spec-question` #2162).

### WI-4.217c — Expose the MPEG-TS HDR probe through `ovt_container_hdr_metadata` (#2127)
**Goal:** `MpegtsReader::hdr_metadata(track)` returns the `HdrMetadata` of `mpegts::build_hdr_metadata` for an AVC, HEVC or AV1 PES track (§8.4.6 content and bounds: `kind`, one `HdrSignal` per finding with its `sample_index` and `unit_index`, `probed_samples`, 8 sync samples, 16 MiB) and an empty result for any other track; `ovt_container_hdr_metadata` serves it, so TS gets Matroska's precedence: `ovt info` and `ovt probe --hdr` use the container table and `ovt_stream_color` only for the fields it lacks or under `--full` (the TS `CLI-0012` note goes), Studio's HDR tab shows container rows for TS and keeps the bitstream rows as the fallback for elementary streams only; `ovt_stream_color` is unchanged (accepted `spec-question` #2127).
**Depends on:** WI-4.217b.
**Produces:** the `MpegtsReader::hdr_metadata` wiring, the updated tests `info: an MPEG-TS lists one track per PES PID (#1554)` and `HdrMetadataModel: an MPEG-TS stream has no container table and takes the bitstream rows (WI-1.240b)` (each gains an assertion of the new rows, not only the removal of the old ones), the changed CLI goldens for `ovt probe --hdr` and `ovt info` on TS (stated in the PR), and the spec amendment of WI-1.240a step 2, the WI-1.240b Goal, WI-1.240c (#1554) and the §8.4 MPEG-TS line in the same PR.
**Interface:** `ovt_container_hdr_metadata` and `HdrMetadata` already exist; TS only starts returning them. No public header, schema or ABI change.
**Steps:** 1. Wire `MpegtsReader::hdr_metadata`. 2. Update the two tests with new assertions. 3. CLI goldens and the spec amendment. 4. Studio HDR tab check.
**Acceptance tests:** 1. Given a TS with a DOVI descriptor and RPUs (the WI-4.217b fixture), When `ovt_container_hdr_metadata` runs on its video track, Then the result carries the container `kind` and the `nal_62_rpu` signal with its `sample_index`. 2. Given the same file, When `ovt probe --hdr` runs, Then the container rows are printed and `ovt_stream_color` fills only the fields the table lacks. 3. Given a TS with an audio-only PID, When `ovt_container_hdr_metadata` runs on it, Then the result is empty.
**Size:** S.
**Notes / pitfalls:** the two test changes follow a spec amendment and add assertions, so they are not a weakened test; the reviewer checks that each changed test still asserts something at least as strong.

---

### Glossary additions (chapter 8)

Every term this chapter uses is defined in chapter 2 (Glossary). The entries below add chapter-specific detail that chapter 2 does not carry; entries that merely repeated chapter 2 were removed.

- **Composition time (CTS) / decode time (DTS)** — presentation vs decoding timestamps in the track timescale; `ctts`/`trun` store `CTS − DTS`. `G:CTS` `G:DTS`
- **Composition-to-DTS shift** — the informative `cslg.compositionToDTSShift` hint (14496-12 §8.6.1.4): a constant such that CTS + shift ≥ DTS for every sample; stored in `SampleTable.composition_to_dts_shift`, never added to presentation times. `G:CompositionToDTSShift`
- **Movie fragment (`moof`)** — a self-contained set of sample tables (`traf`/`tfhd`/`tfdt`/`trun`) for samples stored in the following `mdat`. `G:MovieFragment`
- **CMAF structural brands (`cmfc`, `cmf2`, `cmfs`, `cmff`, `cmfl`)** — brands asserting CMAF track, 2nd-edition track, segment, fragment and chunk constraints (23000-19). `G:CMAFBrands`
- **CENC** — ISO/IEC 23001-7 Common Encryption: `schm`/`tenc`/`senc`/`saiz`/`saio`/`pssh`, schemes `cenc`, `cbc1`, `cens`, `cbcs`. `G:CENC`
- **KID / IV / subsample encryption** — key identifier (16 bytes), initialization vector (per-sample 8 or 16 bytes for `cenc`/`cens`/`cbc1`, constant 16 bytes for `cbcs`), and the clear/protected byte-range pairs within a sample. `G:KID` `G:IV` `G:Subsample`
- **HEIF item (`iinf`/`iloc`/`ipco`/`ipma`/`iref`)** — an image or metadata object addressed by item ID, with byte extents, properties and references instead of samples. `G:HEIFItem`
- **FileFormatConformance (MPEG)** — the MPEG GitHub repository holding machine-readable box definitions and the conformance corpus (ISO/IEC 14496-32). `G:FileFormatConformance`
- **Start code / zero_byte / trailing_zero_8bits** — Annex B framing: `00 00 01` start code prefix, optional preceding `zero_byte`, and zero padding after a NAL. `G:StartCode`
- **OBU low-overhead format (Section 5) vs Annex B (length-delimited)** — AV1 framing with per-OBU `obu_size` fields vs nested `temporal_unit_size`/`frame_unit_size`/`obu_length` lengths. `G:OBUFraming`
- **Temporal unit (TU) / frame unit** — AV1 grouping of OBUs for one presentation time; Annex B further groups OBUs per frame. `G:TemporalUnit`
- **Page cache (byte service)** — the 64 × 64 KiB LRU through which all file bytes reach front-ends. `G:PageCache`

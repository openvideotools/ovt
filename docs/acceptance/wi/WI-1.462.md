# WI-1.462 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0, Qt 6.4.2 (distro; no PictureHost, so no libovt-render in
the app), offscreen platform. Date: 2026-11-16. Spec version: 1.0-rc39.

The panels only display what the core produces (WI notes; FR-GUI-101). Two of the producers are not merged yet, so
the acceptance tests run against the HdrMetadata table and DisplayCaps the core would return, and the end-to-end parts
are deferred (spec question #682).

## AT1: container colour-mismatch ⚠ row (`CNT-5001`, #1269)

Automated, model and panel halves:

- `ovt_tests_app_models` "HDR metadata rows carry value, provenance and the core's CNT-5001": an HdrMetadata
  FlatBuffer shaped like `syn_h265_main10_pq_hdr_mismatch` (container `colr` nclc 1/1/1 wins, SPS VUI BT.2020/PQ,
  `box_vs_bitstream_mismatch`, the core's `CNT-5001`) gives a ⚠ row with the diagnostic verbatim, ⚠ on the colour
  rows (provenance `container colr`) and a "Bitstream colour" row from `SPS VUI #1`.
- `ovt_tests_app_qml` `HdrMetadataModel::test_mismatchShowsWarningRow`: the HDR panel opens on the Metadata tab, the
  tab reads "Metadata ⚠" and the list shows the `CNT-5001` row with its ⚠ icon.

```console
$ build/linux-x64-debug/app/tests/ovt_tests_app_models "[hdr]"
All tests passed (61 assertions in 5 test cases)
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml -input app/tests/qml/tst_HdrMetadataModel.qml
Totals: 7 passed, 0 failed, 0 skipped, 0 blacklisted, 67ms
```

Real-file run (was deferred by #682; done with #1262 on 2026-12-23, spec 1.0-rc112): the app's session setup
(`Project`, `JobsModel`, `StreamSessions` over the core, bound as `Main.qml` binds them) opens the in-tree fixtures of
`core/tests/data/hdr/make_hdr_fixtures.sh` and the Metadata tab follows the active file:

- `ovt_tests_app_models` "HdrMetadataModel: a colr/VUI mismatch file shows the core's CNT-5001 warning row (#1262,
  #682 AT1)": `hdr_pq.mp4` with its `colr` rewritten to 1/1/1 against the BT.2020/PQ VUI (the
  `syn_h265_main10_pq_hdr_mismatch` disagreement) gives the core's ⚠ row. The container table names it `CNT-5001`,
  not `DEC-HDR-0001`, which is the playback host's log line (spec question #1269, ruled in comment 7974123682). The
  hand-fed cases above use `CNT-5001` too since #1271.
- "… an HDR10 file …", "… HLG and SDR files …", "… switching files never leaves the previous file's values …" and
  "… a file the core has no table for says why …" (an elementary stream: `ovt_container_hdr_metadata` has no table
  for it yet).

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0, Qt 6.4.2, offscreen platform.

```console
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_models "[hdr]"
All tests passed (206 assertions in 17 test cases)
```

## AT2: HDR output toggle on an SDR display

Automated: `ovt_tests_app_qml` `HdrMetadataModel::test_sdrDisplayDisablesHdrOutput` (DisplayCaps with
`hdr_capable = false`, reason "display has no EDR headroom": the Display tab's HDR output switch is disabled and its
tooltip is the reason; an HDR-capable display enables it) and the Catch2 case "an SDR display: not capable, the
reason, SDR status and unknown rows".

## AT3: declared-vs-measured verdict `VQ-HDR-0002`

Deferred (#682). The verdict is computed by the core as `ovt hdr --measure --compare-declared` (WI-3.532) over a
range scan of `measure()`, whose GUI binding is a later work item (FR-GUI-016 note). This WI shows the declared
MaxCLL/MaxFALL on the Measurements tab (`test_sdrContentAndDeclaredValues`); the Scan range button is disabled.

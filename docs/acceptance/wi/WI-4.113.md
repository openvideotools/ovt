# WI-4.113 acceptance record

Status: code complete in PR #2037; **not Done**. Acceptance tests 1 and 2 against HM and JM are owed (follow-up #2042).

| AT | Reference named by the WI | State |
|---|---|---|
| 1 | HM trace's RPS subsets and DPB fullness (RPS_A_docomo_5) | owed (#2042). Interim: the subsets equal what `dpb_after` keeps, and the Curr subsets reproduce HM's recorded RefPicList0/1 for RPS_A_docomo_5 and RPS_B_qualcomm_5 (`ref_state: HevcRps Curr subsets give HM's RefPicList0/1`). StFoll, LtFoll, `dpb_fullness_after` and `sps_max_*` have no independent oracle yet. |
| 2 | JM's FrameNumWrap/PicNum/LongTermPicNum and the parsed marking (MR9_BT_B) | owed (#2042). Interim: `mmco[]` equals the operations in the first slice's recorded syntax tree (`ref_state: MR9_BT_B mmco[] ...`). Store picture numbers have no independent oracle yet. |
| 3 | index goldens differ only in the new fields | done: `cli_golden.frames_hevc_mp4_json`, `cli_golden.cache_list_after_index` |

H.264 `AvcRefPic.is_output_needed` is not computed (always false; #2036 point 2).

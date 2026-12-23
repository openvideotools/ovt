# Trademark clearance checklist

> **DRAFT for the owner's legal review (WI-0.606).** A working list, not a clearance opinion. It records what
> to check and where; it states no conclusion about any name. Use only free public registers. Do not use paid
> search services without the owner's approval (budget line below).

Placeholder under review: "Open Video Tools" / "OVT" / "OVT Studio" (chapter 0 §0.0). Repeat this list for
each candidate final name.

## 1. Owner decisions

Open decisions and the questions for counsel are tracked in #1078, #1075, #1076 and #1077.

- [ ] Final name chosen (or placeholder kept for 1.0). Decision: ________ Date: ________
- [ ] Mark holder: maintainer entity (LLC) / fiscal sponsor (Software Freedom Conservancy, Open Collective host)
      / other: ________
- [ ] Jurisdictions to register in (EUIPO and/or USPTO at minimum): ________
- [ ] Budget for filing and counsel: ________ (the owner approves any spend)
- [ ] Logo: who owns the copyright and under which licence: ________

## 2. Register searches (free public registers)

| Register | What to search | Done | Result / link |
| --- | --- | --- | --- |
| EUIPO eSearch plus | name, short name, phonetic variants, classes 9 and 42 | [ ] | |
| USPTO trademark search | same | [ ] | |
| WIPO Global Brand Database | same | [ ] | |
| National registers the owner names | same | [ ] | |

Nice classes: 9 (downloadable software) and 42 (online and SaaS services). Record the search date, the exact
terms and any similar marks found. Read-only; draw no conclusion in this repository, counsel decides.

## 3. Confusability review

Compare the candidate name with names of existing video-analysis tools (the list in chapter 15 §15.7.4) by
sound, spelling and meaning. Keep notes factual and out of public documents. Do not use another party's name,
logo or wording in OVT's product, packaging or marketing.

- [ ] Review done by: ________ Date: ________

## 4. Names and identifiers to reserve or verify

| Item | Today | Check | Done |
| --- | --- | --- | --- |
| Domain | `OVT_ORG_DOMAIN` (`openvideotools.org`) | availability, owner of record | [ ] |
| GitHub organisation | `openvideotools` | matches the final name | [ ] |
| Apple bundle id | `org.openvideotools.studio` | derived from branding source | [ ] |
| Android applicationId | `org.openvideotools.studio` | cannot change after first public release | [ ] |
| Google Play, F-Droid, Flathub, Homebrew, PyPI names | none yet | free on each channel | [ ] |
| Social handles | none | optional | [ ] |

## 5. Rename readiness

- [ ] `cmake/OvtBranding.cmake` is the only place that sets the names (not yet true; follow-up work).
- [ ] `tools/rename_dry_run.sh` reports no hard-coded names (follow-up work item).
- [ ] The rename happens before the first public release.

## 6. Hand-off

When the boxes above are filled, give this file and `TRADEMARKS.md` to counsel through the legal review package
(WI-0.609).

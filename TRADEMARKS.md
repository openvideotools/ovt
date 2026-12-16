# Trademark policy

> **DRAFT, pending legal review.** This text follows the outline in chapter 15 §15.7.4 of the specification.
> It is not in force until the owner and counsel have reviewed it. It is not legal advice, and it makes no
> statement about anyone else's marks.

"Open Video Tools", "OVT", "OVT Studio" and the project logo are **placeholder names** (chapter 0 §0.0). The
final name is not chosen, no mark is registered, and this policy will be re-issued under the final name. The
goal is that every user-visible string comes from `cmake/OvtBranding.cmake`, so a rename is a single change.
That is not yet true: the module exists and sets the macOS bundle id, and the remaining strings are being moved
over in follow-up work.

## 1. Marks covered

The project name and the logo, once chosen. The owner intends to register the name as a word mark in at least
one jurisdiction (EUIPO or USPTO), Nice classes 9 (software) and 42 (online services). The holder (maintainer
entity or fiscal sponsor) is an open owner decision; see `docs/governance/trademark-checklist.md`.

## 2. Allowed without asking

- Redistributing unmodified releases: distribution packages built from released tags with packaging-only
  changes, F-Droid builds, Homebrew, Flathub.
- Referring to the project by name to say what you did or what works with it ("a plugin for OVT",
  "compatible with OVT").
- Community sites and groups that say clearly that they are unofficial.

## 3. Needs written permission

- Using the name or logo on a **modified build** that changes functionality or defaults. A fork that bundles
  H.264/HEVC decoders by default must use another name; this also protects the project's patent position
  (chapter 15 §15.5).
- Paid products or services that suggest the project endorses them.
- Domain names that contain the mark.
- Merchandise.

## 4. Codec packs

Third-party codec packs may call themselves a "codec pack for OVT", not an "OVT codec pack".

## 5. Enforcement

We ask politely first. The GPL already requires source release for forks, and this policy is the tool for
forks that present themselves as the official project.

## 6. Name change

Product name, bundle ids (`org.openvideotools.*` today), package names and cask/formula names are to derive from
`cmake/OvtBranding.cmake` (`OVT_PRODUCT_NAME`, `OVT_SHORT_NAME`, `OVT_BUNDLE_ID_PREFIX`, `OVT_CLI_NAME`,
`OVT_ORG_DOMAIN`). Do not hard-code them in other files. Rename before the first public release:
Android `applicationId` changes break upgrades for installed users.

## Questions for counsel

Tracked as open issues, to be addressed later:

1. Which entity holds the mark (maintainer LLC or fiscal sponsor)? (#1075)
2. Is the "modified builds must rename" rule enforceable alongside GPL-3.0-or-later and LGPL-2.1-or-later? (#1076)
3. Does the codec-pack wording in section 4 hold up as nominative use? (#1077)

Owner decisions still open (name, jurisdictions, budget, logo licence, rename before the first Android release): #1078.

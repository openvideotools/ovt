# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""The "Code embedded in Qt" section of THIRD_PARTY_NOTICES.md (chapter 15 §15.6, WI-0.060).

Qt is one component of the licence gate, but its libraries embed third-party code (FreeType, HarfBuzz, libpng, PCRE2,
glslang, Embree ...) whose licences ask for their copyright notices and texts to travel with a binary distribution. The
data is third_party/qt-embedded/ (written by tools/qt_attributions.py from Qt's qt_attribution.json files); this module
turns the records that apply to one platform into markdown. tools/gen_notices.py calls it when the artefact links Qt.
"""

from __future__ import annotations

import json
import re
from pathlib import Path

PLATFORMS = ("macos", "linux", "android")

# Acknowledgements that a licence asks to appear in the documentation of a binary distribution: SPDX id -> sentence.
ACKNOWLEDGEMENTS = {
    "FTL": "Portions of this software are copyright © 2024 The FreeType Project (www.freetype.org). All rights reserved.",
    "IJG": "This software is based in part on the work of the Independent JPEG Group.",
}

SPDX_SPLIT = re.compile(r"\s+(?:AND|OR)\s+|[()]")


def fence_for(text: str) -> str:
    longest = max((len(m) for m in re.findall(r"`+", text)), default=0)
    return "`" * max(3, longest + 1)


def cell(s: str) -> str:
    return " ".join(s.replace("|", "\\|").split()) or "–"


def read_text(path: Path) -> str:
    text = path.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n")
    return text if text.endswith("\n") else text + "\n"


def load(data_dir: Path, platform: str) -> list[dict]:
    """The records built for `platform`, sorted by name (the file is sorted already)."""
    if platform not in PLATFORMS:
        raise ValueError(f"unknown platform {platform!r} (one of {', '.join(PLATFORMS)})")
    records = json.loads((data_dir / "attributions.json").read_text(encoding="utf-8"))
    return [r for r in records if platform in r["platforms"]]


def render(data_dir: Path, platform: str, qt_version: str, repo_licenses: Path) -> list[str]:
    """Markdown lines of the section; every file the records name must exist, else FileNotFoundError."""
    records = load(data_dir, platform)
    out = ["## Code embedded in Qt\n"]
    out.append(
        f"The Qt libraries in this artefact ({platform}) embed the third-party code below. The list is Qt {qt_version}'s own "
        "attribution data (the qt_attribution.json files of its source trees), restricted to what this platform builds.\n"
    )
    out.append("| Component | Version | Licence | Embedded in |")
    out.append("|---|---|---|---|")
    for r in records:
        out.append(
            f"| {cell(r['name'])} | {cell(r['version'])} | {cell(r['spdx'])} | {cell(', '.join(r['qt_libraries']))} |"
        )
    out.append("")
    used = {i.strip() for r in records for i in SPDX_SPLIT.split(r["spdx"]) if i.strip()}
    acks = [sentence for i, sentence in ACKNOWLEDGEMENTS.items() if i in used]
    if acks:
        out.append("\n\n".join(acks) + "\n")
    for r in records:
        out.append(f"### Qt: {r['name']}\n")
        out.append(f"{r['spdx']}; source: {r['homepage'] or r['source']}\n")
        if r["copyright"]:
            out.append("\n".join(f"- {line}" for line in r["copyright"]) + "\n")
        for rel in r["files"]:
            body = read_text(data_dir / "licenses" / rel)
            fence = fence_for(body)
            out.append(f"**{rel.split('/', 1)[1]}**\n")
            out.append(f"{fence}text\n{body}{fence}\n")
    ids = sorted({i.strip() for r in records for i in SPDX_SPLIT.split(r["spdx"]) if i.strip()})
    texts = []
    for i in ids:
        for base in (data_dir / "spdx", repo_licenses):
            if (base / f"{i}.txt").is_file():
                texts.append((i, read_text(base / f"{i}.txt")))
                break
    if texts:
        out.append("### Qt: licence texts\n")
        out.append("The standard texts of the licences named above, once each.\n")
        for i, body in texts:
            fence = fence_for(body)
            out.append(f"**{i}**\n")
            out.append(f"{fence}text\n{body}{fence}\n")
    return out

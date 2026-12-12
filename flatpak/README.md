<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->
# Flatpak packaging (WI-0.071)

| File | Purpose |
|---|---|
| `org.openvideotools.Studio.yml` | Manifest of OVT Studio (spec chapter 13 §13.6.1): KDE 6.8 runtime, `OVT_USE_VCPKG=OFF`, one module per dependency |
| `org.openvideotools.Studio.Codecs.yml` | The `Codecs` extension: patched libde265 and `ovt_plugin_de265` only |
| `org.openvideotools.Studio.Codecs.metainfo.xml` | AppStream addon metainfo of the extension |
| `modules/*.json` | **Generated** by `tools/gen_flatpak_sources.py`; do not edit |
| `modules/vcpkg-ports.lock.json` | The vcpkg ports resolved at the baseline pinned in `third_party/VERSIONS.md` |
| `vcpkg-patches/` | Two nlohmann-json fixes that the vcpkg port applies, copied unchanged from the pinned baseline |

The desktop file and metainfo of the application are `app/resources/org.openvideotools.Studio.{desktop,metainfo.xml}`;
`app/CMakeLists.txt` installs them with the executable and the icon.

## Updating the pins

`tools/gen_flatpak_sources.py` regenerates `modules/*.json` offline from `third_party/VERSIONS.md` (libaom, libvmaf,
libplacebo, libde265), the vcpkg overlays and the lock file. When the vcpkg baseline moves, run
`tools/gen_flatpak_sources.py --update-lock` (network), then the plain command. `--check` (pre-commit) fails when a
module file is stale. The lock holds SHA-512 from the vcpkg portfiles. Before a Flathub submission run
`tools/gen_flatpak_sources.py --update-sha256` once: it downloads each archive, verifies the SHA-512 and records the
SHA-256 that Flathub wants.

## Building (offline test, WI-0.071 acceptance test 1)

```sh
flatpak install --user flathub org.kde.Platform//6.8 org.kde.Sdk//6.8
cd flatpak
flatpak-builder --user --download-only --state-dir=.flatpak-builder build-dir org.openvideotools.Studio.yml
flatpak-builder --user --disable-download --install --force-clean build-dir org.openvideotools.Studio.yml
flatpak run org.openvideotools.Studio --self-test
appstreamcli validate --no-net ../app/resources/org.openvideotools.Studio.metainfo.xml
```

The record of this run belongs in `docs/acceptance/wi/WI-0.071.md`.

## Not done here (needs the owner)

* Nothing is submitted to Flathub or published anywhere.
* Distribution of H.264/H.265 code needs the owner's patent check first (`docs/dev/packaging.md`, POL-PAT-2). That
  covers three places: the KDE runtime's FFmpeg, the `Codecs` extension (libde265), and the base app itself, which
  is built with `OVT_PATENT_CODECS_IN_CORE=ON` and so carries the core H.264/H.265 parsers and decoders.
* The Flathub copy of the manifest uses `type: git` with `tag` and `commit` instead of `type: dir path: ..`
  (release-time step of WI-0.036). Flathub also requires screenshots in the metainfo.

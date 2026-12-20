# WI-0.071 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64, flatpak-builder 1.4.2, appstream 1.0.2, desktop-file-utils 0.27.
Date: 2026-12-12. Spec version: 1.0-rc82.

**Acceptance tests 1 and 2 could not be run here.** The container's network policy refuses `dl.flathub.org`
(HTTP 403 on CONNECT), so the KDE 6.8 runtime and SDK cannot be installed, and `github.com/<repo>/archive/*.tar.gz`
downloads are refused too (same cause as the WI-0.002 record). They are open until someone with a Flatpak setup runs
the commands of `flatpak/README.md` ("Building") and appends the output here (owner: the Mac Mini thread has no
Linux, so a Linux machine or a CI job with network is needed).

## What was checked

```console
$ flatpak-builder --show-manifest flatpak/org.openvideotools.Studio.yml    # parses; all 16 module files and 17 modules resolved
$ flatpak-builder --show-manifest flatpak/org.openvideotools.Studio.Codecs.yml
$ appstreamcli validate --no-net app/resources/org.openvideotools.Studio.metainfo.xml
? Validation was successful: pedantic: 1
$ appstreamcli validate --no-net flatpak/org.openvideotools.Studio.Codecs.metainfo.xml
? Validation was successful: pedantic: 1
$ desktop-file-validate app/resources/org.openvideotools.Studio.desktop
(hint only: more than one main category, AudioVideo and Development)
$ python3 -I tools/gen_flatpak_sources.py --check; echo $?
0
$ python3 -m pytest tools/tests/test_gen_flatpak_sources.py
6 passed
```

The hashes: libaom, libvmaf, libplacebo and libde265 use the SHA-256 of `third_party/VERSIONS.md`; the vcpkg ports use
the SHA-512 of the portfile at the pinned baseline (the archives could not be downloaded to compute SHA-256).

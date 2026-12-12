#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Generate the Flatpak per-dependency module files (chapter 13 §13.6.1, WI-0.071).

    gen_flatpak_sources.py [--root DIR]                  write flatpak/modules/*.json
    gen_flatpak_sources.py --check                       fail when a module file differs from what would be written
    gen_flatpak_sources.py --update-lock                 re-resolve the vcpkg ports of the pinned baseline (network)
    gen_flatpak_sources.py --update-sha256 [--downloads DIR]
                                                         download the archives and record their SHA-256 (network)

Flathub builds have no network and need every source declared with a hash, so vcpkg is not used there
(OVT_USE_VCPKG=OFF). The pins are the ones every other build uses:

  * libaom, libplacebo, libvmaf and libde265 come from the rows of third_party/VERSIONS.md (URL, SHA-256, and the
    patch series of plugins/ovt-plugin-*/patches and third_party/patches);
  * the vcpkg ports (fmt, spdlog, flatbuffers, ...) come from the vcpkg baseline named in VERSIONS.md: their
    version, upstream repository, tag and archive hash are resolved from the port's portfile.cmake at that commit
    (or from third_party/vcpkg-overlays/<port>/ when OVT overlays the port) and kept in
    flatpak/modules/vcpkg-ports.lock.json, so a normal run, and --check in CI, work offline.

vcpkg records SHA-512 of each archive. A module source carries `sha256` once --update-sha256 has recorded it in the
lock file, and the portfile's `sha512` until then (flatpak-builder verifies either; the Flathub submission wants
sha256, so run --update-sha256 before submitting). Output is deterministic: sorted keys, two-space indent, trailing
newline. Run with `python -I`; the standard library only.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import urllib.request
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
MODULES_REL = "flatpak/modules"
LOCK_NAME = "vcpkg-ports.lock.json"
VCPKG_RAW = "https://raw.githubusercontent.com/microsoft/vcpkg/{baseline}/{path}"

# Flags shared by the CMake modules: static libraries, linked into the OVT binaries.
CMAKE_COMMON = [
    "-DCMAKE_BUILD_TYPE=Release",
    "-DBUILD_SHARED_LIBS=OFF",
    "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
]
CLEANUP = [
    "/include",
    "/lib/cmake",
    "/lib/pkgconfig",
    "/lib/*.a",
    "/share/pkgconfig",
    "/share/man",
]

# vcpkg ports built from source, in dependency order. `opts` mirror the vcpkg portfile options; patches of the
# vcpkg port are used only where they matter on Linux (the overlays' patches are vendored in the repository, the
# nlohmann-json fixes in flatpak/vcpkg-patches/).
# SPEC-ASSUMPTION(#1033): pugixml, json-schema-validator, fast-float and vulkan-headers are added to the spec list.
VCPKG_MODULES: list[dict] = [
    {"port": "fmt", "opts": ["-DFMT_TEST=OFF", "-DFMT_DOC=OFF"]},
    {
        "port": "spdlog",
        "opts": [
            "-DSPDLOG_BUILD_EXAMPLE=OFF",
            "-DSPDLOG_BUILD_TESTS=OFF",
            "-DSPDLOG_BUILD_BENCH=OFF",
            "-DSPDLOG_FMT_EXTERNAL=ON",
        ],
    },
    {
        "port": "flatbuffers",
        "opts": ["-DFLATBUFFERS_BUILD_TESTS=OFF", "-DFLATBUFFERS_BUILD_GRPCTEST=OFF"],
        "keep": ["/bin/flatc"],
    },
    {
        "port": "highway",
        "opts": [
            "-DHWY_ENABLE_INSTALL=ON",
            "-DHWY_ENABLE_EXAMPLES=OFF",
            "-DHWY_ENABLE_TESTS=OFF",
            "-DBUILD_TESTING=OFF",
        ],
    },
    {
        "port": "cli11",
        "opts": [
            "-DCLI11_BUILD_EXAMPLES=OFF",
            "-DCLI11_BUILD_DOCS=OFF",
            "-DCLI11_BUILD_TESTS=OFF",
        ],
    },
    {"port": "xxhash", "subdir": "build/cmake", "opts": ["-DXXHASH_BUILD_XXHSUM=OFF"]},
    {
        "port": "nlohmann-json",
        "opts": [
            "-DJSON_Install=ON",
            "-DJSON_MultipleHeaders=ON",
            "-DJSON_BuildTests=OFF",
        ],
        "patches": [
            "flatpak/vcpkg-patches/nlohmann-json/fix-4736_char8_t.patch",
            "flatpak/vcpkg-patches/nlohmann-json/fix-4742_std_optional.patch",
        ],
    },
    {
        "port": "json-schema-validator",
        "opts": [
            "-DJSON_VALIDATOR_BUILD_TESTS=OFF",
            "-DJSON_VALIDATOR_BUILD_EXAMPLES=OFF",
        ],
    },
    {"port": "pugixml", "opts": ["-DPUGIXML_BUILD_TESTS=OFF"]},
    {"port": "fast-float", "opts": ["-DFASTFLOAT_TEST=OFF"]},
    {"port": "vulkan-headers", "opts": []},
    {
        "port": "glslang",
        "opts": [
            "-DENABLE_GLSLANG_BINARIES=OFF",
            "-DENABLE_CTEST=OFF",
            "-DENABLE_OPT=OFF",
            "-DALLOW_EXTERNAL_SPIRV_TOOLS=OFF",
            "-DENABLE_RTTI=ON",
        ],
    },
    {
        "port": "zimg",
        "buildsystem": "autotools",
        "opts": ["--disable-shared", "--enable-static", "--with-pic"],
    },
]

# Modules built from VERSIONS.md rows.
AOM_OPTS = [
    "-DCONFIG_INSPECTION=1",
    "-DCONFIG_ACCOUNTING=1",
    "-DCONFIG_AV1_DECODER=1",
    "-DCONFIG_AV1_ENCODER=0",
    "-DCONFIG_MULTITHREAD=1",
    "-DCONFIG_PIC=1",
    "-DCONFIG_WEBM_IO=0",
    "-DCONFIG_SVT_AV1=0",
    "-DENABLE_EXAMPLES=0",
    "-DENABLE_TESTS=0",
    "-DENABLE_DOCS=0",
    "-DENABLE_TOOLS=0",
]
VMAF_OPTS = [
    "-Db_ndebug=true",
    "-Denable_tests=false",
    "-Denable_float=true",
    "-Denable_avx512=true",
    "-Dbuilt_in_models=true",
    "-Denable_cuda=false",
    "-Denable_nvtx=false",
    "-Denable_docs=false",
]
PLACEBO_OPTS = [
    "-Db_ndebug=true",
    "-Dvulkan=enabled",
    "-Dvk-proc-addr=enabled",
    "-Dopengl=disabled",
    "-Dgl-proc-addr=disabled",
    "-Dd3d11=disabled",
    "-Dglslang=enabled",
    "-Dshaderc=disabled",
    "-Dlcms=enabled",
    "-Dlibdovi=disabled",
    "-Dxxhash=disabled",
    "-Dunwind=disabled",
    "-Ddemos=false",
    "-Dtests=false",
    "-Dprefer_static=true",
    "-Ddefault_library=static",
]
DE265_OPTS = [
    "-DENABLE_SDL=OFF",
    "-DENABLE_DECODER=OFF",
    "-DENABLE_ENCODER=OFF",
    "-DDE265_INTERNALS=ON",
    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
]


class GenError(Exception):
    pass


# ---- VERSIONS.md -----------------------------------------------------------------------------------------------


def read_versions(root: Path) -> dict[str, dict]:
    """Rows of third_party/VERSIONS.md keyed by lower-cased name."""
    rows: dict[str, dict] = {}
    for line in (
        (root / "third_party/VERSIONS.md").read_text(encoding="utf-8").splitlines()
    ):
        if not line.startswith("|") or line.startswith(("|---", "| Name")):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) < 6:
            continue
        rows[cells[0].lower()] = {
            "version": cells[1].strip("`"),
            "url": cells[3].strip("<>"),
            "patches": [
                p.strip().strip("`")
                for p in cells[4].split(",")
                if p.strip() not in ("", "–")
            ],
            "sha256": cells[5].strip("`"),
        }
    return rows


def vcpkg_baseline(rows: dict[str, dict]) -> str:
    base = rows.get("vcpkg baseline", {}).get("version", "")
    if not re.fullmatch(r"[0-9a-f]{40}", base):
        raise GenError("VERSIONS.md has no 40-hex vcpkg baseline row")
    return base


def row_source(rows: dict[str, dict], name: str) -> dict:
    row = rows.get(name)
    if row is None:
        raise GenError(f"third_party/VERSIONS.md has no '{name}' row")
    if not re.fullmatch(r"[0-9a-f]{64}", row["sha256"]):
        raise GenError(
            f"the '{name}' row of VERSIONS.md has no SHA-256 (got '{row['sha256']}')"
        )
    return {"type": "archive", "url": row["url"], "sha256": row["sha256"]}


# ---- vcpkg port resolution ---------------------------------------------------------------------------------------


def parse_from_github(text: str) -> dict[str, str]:
    """REPO, REF and SHA512 of the first vcpkg_from_github(...) call of a portfile."""
    start = text.find("vcpkg_from_github(")
    if start < 0:
        raise GenError("portfile has no vcpkg_from_github call")
    depth, i = 0, start + len("vcpkg_from_github")
    end = i
    while end < len(text):
        if text[end] == "(":
            depth += 1
        elif text[end] == ")":
            depth -= 1
            if depth == 0:
                break
        end += 1
    tokens = text[i + 1 : end].split()
    out: dict[str, str] = {}
    for key in ("REPO", "REF", "SHA512"):
        if key not in tokens or tokens.index(key) + 1 >= len(tokens):
            raise GenError(f"vcpkg_from_github has no {key}")
        out[key] = tokens[tokens.index(key) + 1].strip('"')
    return out


def overlay_version(manifest: dict) -> str:
    for key in ("version", "version-semver", "version-string", "version-date"):
        if key in manifest:
            return manifest[key]
    raise GenError("overlay vcpkg.json has no version")


def fetch(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "gen_flatpak_sources"})
    with urllib.request.urlopen(request, timeout=60) as response:
        return response.read()


def resolve_port(root: Path, baseline: str, port: str, baseline_versions: dict) -> dict:
    overlay = root / "third_party/vcpkg-overlays" / port
    if (overlay / "portfile.cmake").is_file():
        text = (overlay / "portfile.cmake").read_text(encoding="utf-8")
        version = overlay_version(
            json.loads((overlay / "vcpkg.json").read_text(encoding="utf-8"))
        )
        origin = "overlay"
    else:
        entry = baseline_versions.get(port)
        if entry is None:
            raise GenError(f"vcpkg baseline {baseline[:12]} has no port '{port}'")
        version = entry["baseline"]
        text = fetch(
            VCPKG_RAW.format(baseline=baseline, path=f"ports/{port}/portfile.cmake")
        ).decode("utf-8")
        origin = "vcpkg"
    fields = parse_from_github(text)
    ref = fields["REF"].replace("${VERSION}", version)
    if "$" in ref or "$" in fields["REPO"]:
        raise GenError(
            f"port {port}: cannot resolve REF/REPO '{fields['REF']}' (extend gen_flatpak_sources.py)"
        )
    return {
        "version": version,
        "repo": fields["REPO"],
        "ref": ref,
        "sha512": fields["SHA512"],
        "origin": origin,
    }


def update_lock(root: Path) -> None:
    rows = read_versions(root)
    baseline = vcpkg_baseline(rows)
    versions = json.loads(
        fetch(VCPKG_RAW.format(baseline=baseline, path="versions/baseline.json"))
    )["default"]
    old = load_lock(root, required=False)
    ports = {}
    for spec in VCPKG_MODULES:
        port = spec["port"]
        ports[port] = resolve_port(root, baseline, port, versions)
        previous = old.get("ports", {}).get(port, {})
        if previous.get("sha512") == ports[port]["sha512"] and "sha256" in previous:
            ports[port]["sha256"] = previous[
                "sha256"
            ]  # same archive: keep the recorded hash
    write_json(root / MODULES_REL / LOCK_NAME, {"baseline": baseline, "ports": ports})


def update_sha256(root: Path, downloads: Path | None) -> None:
    lock = load_lock(root)
    for port, entry in sorted(lock["ports"].items()):
        url = archive_url(entry)
        data = fetch(url)
        if hashlib.sha512(data).hexdigest() != entry["sha512"]:
            raise GenError(f"{port}: {url} does not match the portfile's SHA-512")
        entry["sha256"] = hashlib.sha256(data).hexdigest()
        if downloads is not None:
            downloads.mkdir(parents=True, exist_ok=True)
            (downloads / f"{port}-{entry['version']}.tar.gz").write_bytes(data)
    write_json(root / MODULES_REL / LOCK_NAME, lock)


def load_lock(root: Path, required: bool = True) -> dict:
    path = root / MODULES_REL / LOCK_NAME
    if not path.is_file():
        if required:
            raise GenError(
                f"{MODULES_REL}/{LOCK_NAME} is missing: run gen_flatpak_sources.py --update-lock"
            )
        return {}
    return json.loads(path.read_text(encoding="utf-8"))


def archive_url(entry: dict) -> str:
    return f"https://github.com/{entry['repo']}/archive/{entry['ref']}.tar.gz"


# ---- module construction -----------------------------------------------------------------------------------------


def patch_sources(paths: list[str], module_dir_rel: str = MODULES_REL) -> list[dict]:
    """`type: patch` entries; paths in a module file are relative to that file."""
    depth = len(Path(module_dir_rel).parts)
    return [{"type": "patch", "path": "../" * depth + p} for p in paths]


def overlay_patches(root: Path, port: str) -> list[str]:
    folder = root / "third_party/vcpkg-overlays" / port / "patches"
    if not folder.is_dir():
        return []
    return [
        f"third_party/vcpkg-overlays/{port}/patches/{p.name}"
        for p in sorted(folder.glob("*.patch"))
    ]


def vcpkg_module(root: Path, spec: dict, entry: dict) -> dict:
    source = {"type": "archive", "url": archive_url(entry)}
    source["sha256" if "sha256" in entry else "sha512"] = entry.get(
        "sha256", entry["sha512"]
    )
    patches = overlay_patches(root, spec["port"]) + spec.get("patches", [])
    module: dict = {
        "name": spec["port"],
        "cleanup": [c for c in CLEANUP if c not in spec.get("keep", [])],
    }
    if spec.get("buildsystem") == "autotools":
        module["buildsystem"] = "autotools"
        module["config-opts"] = list(spec["opts"])
    else:
        module["buildsystem"] = "cmake-ninja"
        module["builddir"] = True
        module["config-opts"] = CMAKE_COMMON + spec["opts"]
        if "subdir" in spec:
            module["subdir"] = spec["subdir"]
    module["sources"] = [source] + patch_sources(patches)
    return module


def build_modules(root: Path) -> dict[str, dict]:
    """File name -> module document, for every file under flatpak/modules/ except the lock."""
    rows = read_versions(root)
    lock = load_lock(root)
    baseline = vcpkg_baseline(rows)
    if lock.get("baseline") != baseline:
        raise GenError(
            f"{LOCK_NAME} is for vcpkg baseline {str(lock.get('baseline'))[:12]}, VERSIONS.md pins "
            f"{baseline[:12]}: run gen_flatpak_sources.py --update-lock"
        )
    out: dict[str, dict] = {}
    for spec in VCPKG_MODULES:
        entry = lock["ports"].get(spec["port"])
        if entry is None:
            raise GenError(
                f"{LOCK_NAME} has no port '{spec['port']}': run gen_flatpak_sources.py --update-lock"
            )
        if entry.get("origin") == "overlay":
            overlay = root / "third_party/vcpkg-overlays" / spec["port"]
            current = overlay_version(
                json.loads((overlay / "vcpkg.json").read_text(encoding="utf-8"))
            )
            if current != entry["version"]:
                raise GenError(
                    f"overlay {spec['port']} is {current}, the lock has {entry['version']}: "
                    "run gen_flatpak_sources.py --update-lock"
                )
        out[f"{spec['port']}.json"] = vcpkg_module(root, spec, entry)

    aom_patches = sorted((root / "plugins/ovt-plugin-aom/patches").glob("*.patch"))
    out["libaom.json"] = {
        "name": "libaom",
        "buildsystem": "cmake-ninja",
        "builddir": True,
        "config-opts": CMAKE_COMMON + AOM_OPTS,
        "cleanup": CLEANUP,
        "sources": [row_source(rows, "libaom")]
        + patch_sources(
            [f"plugins/ovt-plugin-aom/patches/{p.name}" for p in aom_patches]
        ),
    }
    out["libvmaf.json"] = {
        "name": "libvmaf",
        "buildsystem": "meson",
        "subdir": "libvmaf",
        "config-opts": ["-Ddefault_library=static"] + VMAF_OPTS,
        "cleanup": CLEANUP,
        "sources": [row_source(rows, "libvmaf")],
    }
    out["libplacebo.json"] = {
        "name": "libplacebo",
        "buildsystem": "meson",
        "config-opts": PLACEBO_OPTS,
        "cleanup": CLEANUP,
        "sources": [row_source(rows, "libplacebo")]
        + patch_sources(rows["libplacebo"]["patches"]),
    }
    out["libde265.json"] = {
        "name": "libde265",
        "buildsystem": "cmake-ninja",
        "builddir": True,
        "config-opts": CMAKE_COMMON + DE265_OPTS,
        "cleanup": CLEANUP,
        "sources": [row_source(rows, "libde265")]
        + patch_sources(rows["libde265"]["patches"]),
    }
    for name, module in out.items():
        for source in module["sources"]:
            if (
                source["type"] == "patch"
                and not (root / MODULES_REL / source["path"]).resolve().is_file()
            ):
                raise GenError(f"{name}: patch {source['path']} does not exist")
    return out


def render(doc: dict) -> str:
    return json.dumps(doc, indent=2, sort_keys=True) + "\n"


def write_json(path: Path, doc: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(render(doc), encoding="utf-8")


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", type=Path, default=REPO_ROOT)
    ap.add_argument(
        "--check", action="store_true", help="fail when the module files are stale"
    )
    ap.add_argument(
        "--update-lock",
        action="store_true",
        help="re-resolve the vcpkg ports (network)",
    )
    ap.add_argument(
        "--update-sha256",
        action="store_true",
        help="record SHA-256 of the vcpkg archives (network)",
    )
    ap.add_argument(
        "--downloads", type=Path, help="with --update-sha256: keep the archives here"
    )
    args = ap.parse_args(argv)
    root = args.root.resolve()
    try:
        if args.update_lock:
            update_lock(root)
            return 0
        if args.update_sha256:
            update_sha256(root, args.downloads)
            return 0
        modules = build_modules(root)
        folder = root / MODULES_REL
        if args.check:
            stale = [
                n
                for n, doc in sorted(modules.items())
                if not (folder / n).is_file()
                or (folder / n).read_text(encoding="utf-8") != render(doc)
            ]
            extra = [
                p.name
                for p in sorted(folder.glob("*.json"))
                if p.name not in modules and p.name != LOCK_NAME
            ]
            for name in stale:
                print(
                    f"gen_flatpak_sources: {MODULES_REL}/{name} is out of date",
                    file=sys.stderr,
                )
            for name in extra:
                print(
                    f"gen_flatpak_sources: {MODULES_REL}/{name} is not generated",
                    file=sys.stderr,
                )
            if stale or extra:
                print(
                    "gen_flatpak_sources: run tools/gen_flatpak_sources.py",
                    file=sys.stderr,
                )
                return 1
            return 0
        for name, doc in sorted(modules.items()):
            write_json(folder / name, doc)
        return 0
    except GenError as exc:
        print(f"gen_flatpak_sources: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"gen_flatpak_sources: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

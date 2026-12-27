# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/mac/fix_rpaths.py and the shell scripts in tools/mac/ (WI-0.060).

`otool` and `install_name_tool` exist only on macOS, so the tests run the script against fakes that read and update
a JSON database of {file: {"deps": [...], "rpaths": [...]}}. The fakes print what `otool -L` and `otool -l` print.
The real tools are exercised by the manual record docs/acceptance/wi/WI-0.060.md on the Mac Mini.
"""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

import pytest

MAC = Path(__file__).resolve().parents[1] / "mac"
SCRIPT = MAC / "fix_rpaths.py"

FAKE_OTOOL = """#!/usr/bin/env python3
import json, os, sys
db = json.load(open(os.environ["FAKE_DB"]))
flag, path = sys.argv[1], sys.argv[2]
e = db[path]
# A universal file ("archs") prints one block per architecture, each with its own header, as the real otool does.
archs = e.get("archs")
for arch in archs or [None]:
    print(path + (f" (architecture {arch}):" if arch else ":"))
    # "slice_deps" / "slice_rpaths" {arch: [...]}: a slice that differs (a lipo-merged file); the fake
    # install_name_tool does not edit them, like a name the fix never saw.
    if flag == "-D":
        # the install name of a library; an executable and an MH_BUNDLE (a Qt plugin) have none: nothing under the header
        if not e.get("bundle") and "/MacOS/" not in path:
            print(e["deps"][0])
    elif flag == "-L":
        for d in e.get("slice_deps", {}).get(arch, e["deps"]):
            print("\\t" + d + " (compatibility version 1.0.0, current version 1.0.0)")
    else:
        for r in e.get("slice_rpaths", {}).get(arch, e["rpaths"]):
            print("Load command 9\\n          cmd LC_RPATH\\n      cmdsize 32\\n         path " + r + " (offset 12)")
"""

FAKE_INT = """#!/usr/bin/env python3
import json, os, sys
dbp = os.environ["FAKE_DB"]
db = json.load(open(dbp))
a = sys.argv[1:]
e = db[a[-1]]
# Like the real tool: the same -delete_rpath twice in one call is an error, and one -delete_rpath removes one
# LC_RPATH (the first), or every copy with FAKE_DELETE_ALL=1.
deleted = [a[i + 1] for i in range(len(a) - 1) if a[i] == "-delete_rpath"]
if len(set(deleted)) != len(deleted):
    sys.exit("install_name_tool: more than one -delete_rpath option specified")
i = 0
while i < len(a) - 1:
    if a[i] == "-id":
        e["deps"][0] = a[i + 1]; i += 2
    elif a[i] == "-change":
        e["deps"] = [a[i + 2] if d == a[i + 1] else d for d in e["deps"]]; i += 3
    elif a[i] == "-add_rpath":
        e["rpaths"].append(a[i + 1]); i += 2
    elif a[i] == "-delete_rpath":
        if a[i + 1] not in e["rpaths"]:
            sys.exit("install_name_tool: no LC_RPATH load command with path: " + a[i + 1])
        if os.environ.get("FAKE_DELETE_ALL") == "1":
            e["rpaths"] = [r for r in e["rpaths"] if r != a[i + 1]]
        else:
            e["rpaths"].remove(a[i + 1])
        i += 2
    else:
        sys.exit("bad arg " + a[i])
json.dump(db, open(dbp, "w"))
"""

MACHO = b"\xcf\xfa\xed\xfe" + b"\0" * 12


def make_bundle(tmp: Path, entries: dict[str, dict]) -> tuple[Path, Path]:
    app = tmp / "OVT Studio.app"
    db = {}
    for rel, e in entries.items():
        p = app / "Contents" / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(MACHO)
        db[str(p)] = e
    dbp = tmp / "db.json"
    dbp.write_text(json.dumps(db))
    for name, body in (("otool", FAKE_OTOOL), ("install_name_tool", FAKE_INT)):
        t = tmp / name
        t.write_text(body.replace("#!/usr/bin/env python3", f"#!{sys.executable}"))
        t.chmod(0o755)
    return app, dbp


def run(tmp: Path, dbp: Path, app: Path, *extra: str, env: dict | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(
        [
            sys.executable,
            "-I",
            str(SCRIPT),
            str(app),
            "--otool",
            str(tmp / "otool"),
            "--install-name-tool",
            str(tmp / "install_name_tool"),
            *extra,
        ],
        capture_output=True,
        text=True,
        env={"FAKE_DB": str(dbp), **(env or {})},
        check=False,
    )


def clean_entries() -> dict[str, dict]:
    return {
        "MacOS/OVT Studio": {
            "deps": ["@rpath/libovt_core.1.dylib", "/usr/lib/libc++.1.dylib"],
            "rpaths": ["@executable_path/../Frameworks"],
        },
        "Frameworks/libovt_core.1.dylib": {
            "deps": ["@rpath/libovt_core.1.dylib", "/usr/lib/libSystem.B.dylib"],
            "rpaths": ["@loader_path"],
        },
        "PlugIns/ovt/libovt_plugin_aom.dylib": {
            "deps": ["@rpath/libovt_plugin_aom.dylib", "@rpath/libovt_core.1.dylib"],
            "rpaths": ["@loader_path/../../Frameworks"],
        },
    }


def test_clean_bundle_passes(tmp_path):
    app, dbp = make_bundle(tmp_path, clean_entries())
    r = run(tmp_path, dbp, app)
    assert r.returncode == 0, r.stderr
    assert "3 Mach-O files checked, 0 problem(s)" in r.stdout


def test_absolute_build_tree_reference_fails_and_names_the_file(tmp_path):
    e = clean_entries()
    e["PlugIns/ovt/libovt_plugin_aom.dylib"]["deps"].append("/Users/x/build/lib/libaom.3.dylib")
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1
    assert "PlugIns/ovt/libovt_plugin_aom.dylib: forbidden reference /Users/x/build/lib/libaom.3.dylib" in r.stderr


def test_homebrew_reference_fails(tmp_path):
    e = clean_entries()
    e["MacOS/OVT Studio"]["deps"].append("/opt/homebrew/opt/dav1d/lib/libdav1d.7.dylib")
    app, dbp = make_bundle(tmp_path, e)
    assert run(tmp_path, dbp, app).returncode == 1


def test_unresolvable_rpath_reference_fails(tmp_path):
    e = clean_entries()
    e["MacOS/OVT Studio"]["deps"].append("@rpath/libMoltenVK.dylib")  # nothing in Frameworks
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1
    assert "@rpath/libMoltenVK.dylib does not resolve" in r.stderr


def test_rpath_outside_the_bundle_fails(tmp_path):
    e = clean_entries()
    e["MacOS/OVT Studio"]["rpaths"].append("/Users/x/build/lib")
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1
    assert "LC_RPATH outside the bundle: /Users/x/build/lib" in r.stderr


def test_fix_repairs_plugin_references_and_rpaths(tmp_path):
    e = clean_entries()
    e["Frameworks/libaom.3.dylib"] = {"deps": ["@rpath/libaom.3.dylib"], "rpaths": []}
    e["Frameworks/QtCore.framework/Versions/A/QtCore"] = {
        "deps": ["@rpath/QtCore.framework/Versions/A/QtCore"],
        "rpaths": [],
    }
    plug = e["PlugIns/ovt/libovt_plugin_aom.dylib"]
    plug["deps"] = [
        "/Users/x/build/lib/libovt_plugin_aom.dylib",
        "/Users/x/build/aom/lib/libaom.3.dylib",
        "/Users/qt/lib/QtCore.framework/Versions/A/QtCore",
        "/usr/lib/libc++.1.dylib",
    ]
    plug["rpaths"] = ["/Users/x/build/lib"]
    app, dbp = make_bundle(tmp_path, e)
    assert run(tmp_path, dbp, app).returncode == 1
    r = run(tmp_path, dbp, app, "--fix")
    assert r.returncode == 0, r.stderr
    db = json.loads(dbp.read_text())
    fixed = db[str(app / "Contents/PlugIns/ovt/libovt_plugin_aom.dylib")]
    assert fixed["deps"] == [
        "@rpath/libovt_plugin_aom.dylib",
        "@rpath/libaom.3.dylib",
        "@rpath/QtCore.framework/Versions/A/QtCore",
        "/usr/lib/libc++.1.dylib",
    ]
    assert fixed["rpaths"] == ["@loader_path/../../Frameworks"]
    qt = db[str(app / "Contents/Frameworks/QtCore.framework/Versions/A/QtCore")]
    assert qt["rpaths"] == ["@loader_path/../../.."]


@pytest.mark.parametrize("delete_all", ["0", "1"])
def test_fix_removes_duplicate_rpaths(tmp_path, delete_all):
    """QtCore carries one LC_RPATH twice (found on the Mac Mini for WI-0.063): each path is named once per call."""
    e = clean_entries()
    e["Frameworks/QtCore.framework/Versions/A/QtCore"] = {
        "deps": ["@rpath/QtCore.framework/Versions/A/QtCore"],
        "rpaths": ["@loader_path/../../../", "@loader_path/../../../", "/Users/qt/lib", "@loader_path/../../.."],
    }
    e["MacOS/OVT Studio"]["rpaths"] = ["@executable_path/../Frameworks"] * 3
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1
    assert "duplicate LC_RPATH @executable_path/../Frameworks" in r.stderr
    r = run(tmp_path, dbp, app, "--fix", env={"FAKE_DELETE_ALL": delete_all})
    assert r.returncode == 0, r.stderr
    db = json.loads(dbp.read_text())
    assert db[str(app / "Contents/Frameworks/QtCore.framework/Versions/A/QtCore")]["rpaths"] == [
        "@loader_path/../../.."
    ]
    assert db[str(app / "Contents/MacOS/OVT Studio")]["rpaths"] == ["@loader_path/../Frameworks"]


def test_universal_files_are_read_one_slice_at_a_time(tmp_path):
    """Qt's frameworks are arm64 + x86_64: the second block header is no reference, and each slice's LC_RPATH counts
    once (Mac Mini run of #428: 105 "forbidden reference" and 99 "duplicate LC_RPATH" findings before this)."""
    e = clean_entries()
    e["Frameworks/QtCore.framework/Versions/A/QtCore"] = {
        "archs": ["x86_64", "arm64"],
        "deps": ["@rpath/QtCore.framework/Versions/A/QtCore", "/usr/lib/libc++.1.dylib"],
        "rpaths": ["@loader_path/../../.."],
    }
    e["PlugIns/platforms/libqcocoa.dylib"] = {
        "archs": ["x86_64", "arm64"],
        "deps": [
            "/Users/qt/6.8.3/macos/plugins/platforms/libqcocoa.dylib",
            "@rpath/QtCore.framework/Versions/A/QtCore",
        ],
        "rpaths": ["@loader_path/../../../../lib", "@loader_path/../../../../lib", "@loader_path/../../Frameworks"],
    }
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1
    assert "architecture" not in r.stderr
    assert "QtCore" not in r.stderr  # clean apart from the plugin
    r = run(tmp_path, dbp, app, "--fix")
    assert r.returncode == 0, r.stderr
    db = json.loads(dbp.read_text())
    plugin = db[str(app / "Contents/PlugIns/platforms/libqcocoa.dylib")]
    assert plugin["deps"][0] == "@rpath/libqcocoa.dylib"
    assert plugin["rpaths"] == ["@loader_path/../../Frameworks"]


def test_a_slice_that_differs_fails_the_check(tmp_path):
    """Review of #464: the check covers every slice, so a build-tree path only in the x86_64 slice is not missed."""
    e = clean_entries()
    plug = e["PlugIns/ovt/libovt_plugin_aom.dylib"]
    plug["archs"] = ["arm64", "x86_64"]
    plug["slice_deps"] = {"x86_64": [plug["deps"][0], "/Users/x/build-x86_64/lib/libovt_core.1.dylib"]}
    plug["slice_rpaths"] = {"x86_64": ["@loader_path/../../Frameworks", "@loader_path/../../Frameworks"]}
    app, dbp = make_bundle(tmp_path, e)
    for extra in ((), ("--fix",)):
        r = run(tmp_path, dbp, app, *extra)
        assert r.returncode == 1
        assert "forbidden reference /Users/x/build-x86_64/lib/libovt_core.1.dylib (only in x86_64)" in r.stderr
        assert "duplicate LC_RPATH @loader_path/../../Frameworks (only in x86_64)" in r.stderr
        assert "arm64" not in r.stderr


def test_fix_cannot_invent_a_missing_library(tmp_path):
    e = clean_entries()
    e["MacOS/ovt"] = {"deps": ["/opt/homebrew/lib/libnothere.dylib"], "rpaths": []}
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app, "--fix")
    assert r.returncode == 1
    assert "forbidden reference /opt/homebrew/lib/libnothere.dylib" in r.stderr


def test_not_a_bundle_is_a_usage_error(tmp_path):
    r = subprocess.run([sys.executable, "-I", str(SCRIPT), str(tmp_path)], capture_output=True, text=True, check=False)
    assert r.returncode == 2


def test_tool_failure_is_exit_2(tmp_path):
    app, _ = make_bundle(tmp_path, clean_entries())
    r = subprocess.run(
        [sys.executable, "-I", str(SCRIPT), str(app), "--otool", str(tmp_path / "missing")],
        capture_output=True,
        text=True,
        check=False,
    )
    assert r.returncode == 2


@pytest.mark.parametrize("script", ["bundle.sh", "strip.sh"])
def test_shell_scripts_parse_under_bash(script):
    assert subprocess.run(["bash", "-n", str(MAC / script)], check=False).returncode == 0


def test_fix_is_idempotent(tmp_path):
    e = clean_entries()
    e["PlugIns/ovt/libovt_plugin_aom.dylib"]["rpaths"] = ["/Users/x/build/lib"]
    app, dbp = make_bundle(tmp_path, e)
    assert run(tmp_path, dbp, app, "--fix").returncode == 0
    first = dbp.read_text()
    assert run(tmp_path, dbp, app, "--fix").returncode == 0
    assert dbp.read_text() == first


def test_bundle_sh_rejects_bad_arguments():
    assert subprocess.run([str(MAC / "bundle.sh")], capture_output=True, check=False).returncode == 2
    r = subprocess.run([str(MAC / "bundle.sh"), "linux-x64-release"], capture_output=True, text=True, check=False)
    assert r.returncode == 1
    assert "not a macos-arm64-* or macos-x86_64-* preset" in r.stderr


def test_info_plist_lists_the_spec_document_types():
    import plistlib
    import re

    text = (Path(__file__).resolve().parents[2] / "app/resources/mac/Info.plist.in").read_text()
    plist = plistlib.loads(re.sub(r"\$\{[A-Z_]+\}", "x", text).encode())
    exts = {e for t in plist["CFBundleDocumentTypes"] for e in t["CFBundleTypeExtensions"]}
    assert exts == {"mp4", "m4v", "mov", "264", "h264", "265", "hevc", "ivf", "obu", "webm", "mkv", "y4m", "yuv"}
    assert plist["LSMinimumSystemVersion"] == "13.0"
    assert plist["NSHighResolutionCapable"] is True


def test_loader_path_reference_is_not_allowed_but_loader_path_rpath_is(tmp_path):
    e = clean_entries()
    e["MacOS/ovt"] = {"deps": ["@loader_path/libx.dylib"], "rpaths": ["@loader_path/../Frameworks"]}
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1
    assert "forbidden reference @loader_path/libx.dylib" in r.stderr
    assert "LC_RPATH" not in r.stderr


def test_fix_rewrites_a_qt_plugin_loader_path_reference_to_rpath(tmp_path):
    """macdeployqt writes a Qt plugin's reference as @loader_path/../../Frameworks/...; --fix makes it @rpath."""
    e = clean_entries()
    e["Frameworks/QtGui.framework/Versions/A/QtGui"] = {
        "deps": ["@rpath/QtGui.framework/Versions/A/QtGui", "/usr/lib/libSystem.B.dylib"],
        "rpaths": ["@loader_path/../../.."],
    }
    ref = "@loader_path/../../Frameworks/QtGui.framework/Versions/A/QtGui"
    e["PlugIns/imageformats/libqgif.dylib"] = {
        "deps": ["@rpath/libqgif.dylib", ref, "/usr/lib/libSystem.B.dylib"],
        "rpaths": ["@loader_path/../../Frameworks"],
    }
    app, dbp = make_bundle(tmp_path, e)
    # The real framework layout: Versions/Current and the top-level QtGui are symlinks.
    fw = app / "Contents/Frameworks/QtGui.framework"
    (fw / "Versions/Current").symlink_to("A")
    (fw / "QtGui").symlink_to("Versions/Current/QtGui")
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1 and f"forbidden reference {ref}" in r.stderr
    r = run(tmp_path, dbp, app, "--fix")
    assert r.returncode == 0, r.stderr
    plugin = str(app / "Contents/PlugIns/imageformats/libqgif.dylib")
    assert json.loads(dbp.read_text())[plugin]["deps"][1] == "@rpath/QtGui.framework/Versions/A/QtGui"


def test_a_bundle_without_an_install_name_keeps_its_first_dependency(tmp_path):
    """Qt's plugins are MH_BUNDLE files without LC_ID_DYLIB: the first `otool -L` line is a dependency (Mini run 3)."""
    e = clean_entries()
    e["Frameworks/QtGui.framework/Versions/A/QtGui"] = {
        "deps": ["@rpath/QtGui.framework/Versions/A/QtGui", "/usr/lib/libSystem.B.dylib"],
        "rpaths": ["@loader_path/../../.."],
    }
    ref = "@loader_path/../../Frameworks/QtGui.framework/Versions/A/QtGui"
    e["PlugIns/imageformats/libqgif.dylib"] = {
        "bundle": True,
        "deps": [ref, "/usr/lib/libSystem.B.dylib"],
        "rpaths": ["@loader_path/../../Frameworks"],
    }
    # a bundle's first dependency is checked like any other
    e["PlugIns/imageformats/libqx.dylib"] = {"bundle": True, "deps": ["/Users/x/lib/libx.dylib"], "rpaths": []}
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app)
    assert r.returncode == 1
    assert f"libqgif.dylib: forbidden reference {ref}" in r.stderr
    assert "libqx.dylib: forbidden reference /Users/x/lib/libx.dylib" in r.stderr
    r = run(tmp_path, dbp, app, "--fix")
    db = json.loads(dbp.read_text())
    gif = db[str(app / "Contents/PlugIns/imageformats/libqgif.dylib")]
    assert gif["deps"] == ["@rpath/QtGui.framework/Versions/A/QtGui", "/usr/lib/libSystem.B.dylib"]  # no -id added
    assert "libqx.dylib: cannot rewrite /Users/x/lib/libx.dylib" in r.stderr


def test_fix_names_a_reference_it_cannot_rewrite(tmp_path):
    e = clean_entries()
    ref = "@loader_path/../../Frameworks/QtNope.framework/Versions/A/QtNope"
    e["PlugIns/imageformats/libqgif.dylib"] = {
        "deps": ["@rpath/libqgif.dylib", ref],
        "rpaths": ["@loader_path/../../Frameworks"],
    }
    app, dbp = make_bundle(tmp_path, e)
    r = run(tmp_path, dbp, app, "--fix")
    assert r.returncode == 1
    assert f"libqgif.dylib: cannot rewrite {ref}" in r.stderr and f"forbidden reference {ref}" in r.stderr


def test_qt_lib_copies_the_frameworks_the_bundle_lacks_and_their_dependencies(tmp_path):
    e = clean_entries()
    e["Frameworks/QtGraphs.framework/Versions/A/QtGraphs"] = {
        "deps": [
            "@rpath/QtGraphs.framework/Versions/A/QtGraphs",
            "@rpath/QtQuick3D.framework/Versions/A/QtQuick3D",
            "@rpath/QtNowhere.framework/Versions/A/QtNowhere",
        ],
        "rpaths": ["/Users/qt/lib"],
    }
    app, dbp = make_bundle(tmp_path, e)
    qt_lib = tmp_path / "qtlib"
    for name, deps in (
        (
            "QtQuick3D",
            [
                "@rpath/QtQuick3D.framework/Versions/A/QtQuick3D",
                "@rpath/QtQuick3DUtils.framework/Versions/A/QtQuick3DUtils",
            ],
        ),
        (
            "QtQuick3DUtils",
            ["@rpath/QtQuick3DUtils.framework/Versions/A/QtQuick3DUtils"],
        ),
    ):
        ver = qt_lib / f"{name}.framework/Versions/A"
        ver.mkdir(parents=True)
        (ver / name).write_bytes(MACHO)
        (ver / f"{name}_debug").write_bytes(MACHO)
        (qt_lib / f"{name}.framework/Versions/A/Headers").mkdir()
        (qt_lib / f"{name}.framework/Versions/A/Headers/h.h").write_text("x")
        (qt_lib / f"{name}.framework/{name}").symlink_to(f"Versions/A/{name}")
        db = json.loads(dbp.read_text())
        db[str(app / f"Contents/Frameworks/{name}.framework/Versions/A/{name}")] = {
            "deps": deps,
            "rpaths": ["/Users/qt/lib"],
        }
        dbp.write_text(json.dumps(db))
    r = run(tmp_path, dbp, app, "--fix", "--qt-lib", str(qt_lib))
    fw = app / "Contents/Frameworks"
    assert "copied QtQuick3D.framework " in r.stdout and "copied QtQuick3DUtils.framework " in r.stdout
    assert (fw / "QtQuick3DUtils.framework/Versions/A/QtQuick3DUtils").is_file()
    assert (fw / "QtQuick3D.framework/QtQuick3D").is_symlink()
    assert not (fw / "QtQuick3D.framework/Versions/A/Headers").exists()
    assert not (fw / "QtQuick3D.framework/Versions/A/QtQuick3D_debug").exists()
    # QtNowhere is not in Qt's lib directory either: the verification still names it.
    assert r.returncode == 1
    assert "QtNowhere" in r.stderr and "1 problem(s)" in r.stdout
    assert f"QtNowhere.framework is needed by the bundle and is not in {qt_lib}" in r.stderr


def test_fix_rewrites_an_absolute_reference_to_a_symlinked_library(tmp_path):
    e = clean_entries()
    e["MacOS/ovt"] = {"deps": ["/Users/x/build/lib/libovt_core.1.dylib"], "rpaths": []}
    app, dbp = make_bundle(tmp_path, e)
    fw = app / "Contents/Frameworks"
    (fw / "libovt_core.1.2.3.dylib").write_bytes(MACHO)
    db = json.loads(dbp.read_text())
    db[str(fw / "libovt_core.1.2.3.dylib")] = {"deps": ["@rpath/libovt_core.1.2.3.dylib"], "rpaths": []}
    dbp.write_text(json.dumps(db))
    (fw / "libovt_core.1.dylib").unlink()
    (fw / "libovt_core.1.dylib").symlink_to("libovt_core.1.2.3.dylib")
    r = run(tmp_path, dbp, app, "--fix")
    assert r.returncode == 0, r.stderr
    assert json.loads(dbp.read_text())[str(app / "Contents/MacOS/ovt")]["deps"] == ["@rpath/libovt_core.1.dylib"]

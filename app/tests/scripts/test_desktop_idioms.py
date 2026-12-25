# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""WI-A.453: the desktop idioms of chapter 11 section 11.5.3 (keyboard, right-click menu, hover), run on the desktop
through the test IPC and on Android / ChromeOS (ARC) through ``adb``.

Desktop: needs the IPC runner of WI-1.465 (``ovt-studio --test-ipc``); skipped when the application is not found.
Device: set ``OVT_IDIOMS_TARGET=adb`` (``adb`` on the PATH, ``OVT_ANDROID_SERIAL`` for a particular device, the debug
build installed as in test_android_breakpoints.py). The keyboard route (Shift+F10) and a hardware-mouse right-click
both end in the Picture panel's context menu, which logs ``OVT: idiom pictureContextMenu opened`` (tag ``qml``).

What is automated where:
  * the right button, hover, the wheel and the touch gestures: app/tests/qml/tst_touch.qml (synthetic input events on
    every platform's fast lane, chapter 14 section 14.10);
  * the keyboard parity checked here (zoom/plane/fit keys and Shift+F10 reach the same controller calls as the
    mouse), on the desktop and on a device with a keyboard;
  * a physical mouse right-click on a Chromebook: manual record docs/acceptance/wi/WI-A.453.md, because neither the
    test IPC nor ``adb shell input`` can press the secondary button.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import time
from collections.abc import Iterator
from typing import Protocol

import pytest
from conftest import REPO, IpcError, Studio

SAMPLE = REPO / "tests" / "corpora" / "patterns" / "hlg_patches.mp4"
PACKAGE = os.environ.get("OVT_ANDROID_PACKAGE", "org.openvideotools.studio.debug")
SERIAL = os.environ.get("OVT_ANDROID_SERIAL")
OPENED = "OVT: idiom pictureContextMenu opened"
FOCUSED = "OVT: idiom picture focused"
RECT = "OVT: idiom picture rect px="
RECT_RE = re.compile(re.escape(RECT) + r"(\d+),(\d+),(\d+),(\d+)")
# The newest picture rect seen in this session. The app writes the line on layout and when it comes to the front,
# and every `logcat -c` (each test's fixture, pick_file.py, an earlier run) removes it, so the newest one read is kept
# for the later tests (Pixel Fold, WI-A.453b).
_last_rect: tuple[int, ...] | None = None


class Backend(Protocol):
    def key(self, sequence: str) -> None: ...
    def context_menu_opened(self) -> bool: ...
    def plane_mode(self) -> int | None: ...
    def focus_picture(self) -> bool: ...


class IpcBackend:
    def __init__(self, studio: Studio) -> None:
        self.studio = studio

    def key(self, sequence: str) -> None:
        self.studio.key(sequence)
        self.studio.wait_idle()

    def context_menu_opened(self) -> bool:
        return bool(self.studio.get("pictureContextMenu.visible"))

    def plane_mode(self) -> int | None:
        return int(self.studio.get("pictureController.planeMode"))

    def focus_picture(self) -> bool:
        """Click the picture so the keys reach it; False when no picture was decoded (the menu needs one)."""
        if not self.studio.get("pictureController.hasPicture"):
            return False
        self.studio.click("pictureInput")
        return True


# Android key codes of the sequences used here (KeyEvent.KEYCODE_*); `input keycombination` needs API 34+.
ADB_KEYS = {
    "Shift+F10": ("KEYCODE_SHIFT_LEFT", "KEYCODE_F10"),
    "2": ("KEYCODE_2",),
    "1": ("KEYCODE_1",),
}


class AdbBackend:
    def adb(self, *args: str) -> str:
        base = ["adb"] + (["-s", SERIAL] if SERIAL else [])
        done = subprocess.run(base + list(args), capture_output=True, text=True, timeout=60, check=False)
        if done.returncode != 0:
            raise RuntimeError(f"adb {' '.join(args)}: {done.stderr.strip() or done.stdout.strip()}")
        return done.stdout

    def key(self, sequence: str) -> None:
        codes = ADB_KEYS[sequence]
        if len(codes) > 1:
            self.adb("shell", "input", "keycombination", *codes)
        else:
            self.adb("shell", "input", "keyevent", *codes)
        time.sleep(0.5)

    def context_menu_opened(self) -> bool:
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if OPENED in self.adb("logcat", "-d", "-s", "qml:D"):
                return True
            time.sleep(0.5)
        return False

    def plane_mode(self) -> int | None:
        return None  # not readable without the test IPC

    def __init__(self) -> None:
        # The app's last "picture rect" line from before the fixture clears the log (a running app does not lay out
        # again on `am start`).
        self.earlier_log = ""

    def focus_picture(self) -> bool:
        """Tap the picture so the keys reach it, and wait for the app to say the picture has the focus.

        Without the test IPC the script cannot ask where the Picture panel is, so the app logs the picture's rect in
        screen pixels (`OVT: idiom picture rect px=x,y,w,h`) and the script taps its centre;
        OVT_IDIOMS_PICTURE_TAP ("x,y") overrides it. Before, nothing was tapped, and on the Pixel Fold Shift+F10
        reached Qt with QQuickRootItem as the focus object (WI-A.453b); a fixed point at 30 %/40 % of the screen then
        hit the Picture header in the Analyze layout.
        """
        point = self.picture_point()
        self.adb("logcat", "-c")
        self.adb("shell", "input", "tap", *point)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if FOCUSED in self.adb("logcat", "-d", "-s", "qml:D"):
                return True
            time.sleep(0.25)
        raise AssertionError(f"the tap at {','.join(point)} did not focus the picture; set OVT_IDIOMS_PICTURE_TAP")

    def picture_point(self) -> tuple[str, str]:
        override = os.environ.get("OVT_IDIOMS_PICTURE_TAP")
        if override:
            x, y = (part.strip() for part in override.split(","))
            return x, y
        global _last_rect  # one picture rect per pytest session, see _last_rect
        deadline = time.monotonic() + 10
        while True:
            rects = RECT_RE.findall(self.earlier_log + self.adb("logcat", "-d", "-s", "qml:D"))
            if rects:
                _last_rect = tuple(int(v) for v in rects[-1])
            if _last_rect is not None:
                x, y, w, h = _last_rect
                return str(x + w // 2), str(y + h // 2)
            if time.monotonic() > deadline:
                raise AssertionError(f"no '{RECT}' line in logcat; set OVT_IDIOMS_PICTURE_TAP")
            time.sleep(0.5)


@pytest.fixture
def backend(request: pytest.FixtureRequest) -> Iterator[Backend]:
    if os.environ.get("OVT_IDIOMS_TARGET") == "adb":
        if shutil.which("adb") is None:
            pytest.skip("adb not found")
        device = AdbBackend()
        try:
            state = device.adb("get-state").strip()
        except (RuntimeError, subprocess.TimeoutExpired, OSError):
            pytest.skip("no emulator or device attached")
        if state != "device":
            pytest.skip(f"device state is {state!r}")
        if PACKAGE not in device.adb("shell", "pm", "list", "packages", PACKAGE):
            pytest.skip(f"{PACKAGE} is not installed")
        device.earlier_log = device.adb("logcat", "-d", "-s", "qml:D")
        device.adb("logcat", "-c")
        device.adb(
            "shell",
            "am",
            "start",
            "-n",
            f"{PACKAGE}/org.openvideotools.studio.MainActivity",
        )
        time.sleep(5)
        yield device
        return
    if not SAMPLE.exists():
        pytest.skip(f"{SAMPLE} not found")
    try:
        studio = request.getfixturevalue("studio")
        studio.open(SAMPLE)
        studio.wait_idle()
    except IpcError as err:
        pytest.skip(f"ovt-studio does not serve the test IPC yet (WI-1.465): {err}")
    yield IpcBackend(studio)


def test_plane_keys_reach_the_controller(backend: Backend) -> None:
    """Keyboard parity: the plane keys 1..5 change the plane mode without any pointer."""
    if backend.plane_mode() is None:
        pytest.skip("the plane mode is only readable through the test IPC")
    backend.key("2")
    assert backend.plane_mode() == 1  # Y
    backend.key("1")
    assert backend.plane_mode() == 0  # YUV


def test_shift_f10_opens_the_context_menu(backend: Backend) -> None:
    """AT2, keyboard route: Shift+F10 opens the Picture panel's context menu (the mouse route is tst_touch.qml)."""
    if not backend.focus_picture():
        pytest.skip("no picture was decoded (the decoder path of WI-2.171 is not in this build)")
    backend.key("Shift+F10")
    assert backend.context_menu_opened()


def test_logcat_marker_format() -> None:
    """The markers the device run greps for are the ones the QML writes (no device needed)."""
    qml = (REPO / "app" / "qml" / "panels" / "PicturePanel.qml").read_text(encoding="utf-8")
    for marker in (OPENED, FOCUSED):
        assert re.search(r'console\.log\("' + re.escape(marker) + r'"\)', qml), marker
    assert 'console.log("' + RECT + '"' in qml, RECT


def test_adb_tap_point_is_the_centre_of_the_last_picture_rect(monkeypatch: pytest.MonkeyPatch) -> None:
    """The device backend taps the centre of the newest rect the app logged, also one from before the log was cleared."""
    monkeypatch.delenv("OVT_IDIOMS_PICTURE_TAP", raising=False)
    monkeypatch.setattr(sys.modules[__name__], "_last_rect", None)
    device = AdbBackend()
    device.earlier_log = f"D qml: {RECT}0,0,10,10\n"
    monkeypatch.setattr(device, "adb", lambda *args: "")
    assert device.picture_point() == ("5", "5")
    newer = f"D qml: {RECT}100,640,1200,900\nD qml: something else\n"
    monkeypatch.setattr(device, "adb", lambda *args: newer)
    assert device.picture_point() == ("700", "1090")
    # A later test whose fixture cleared the log still taps the rect read before.
    monkeypatch.setattr(device, "adb", lambda *args: "")
    device.earlier_log = ""
    assert device.picture_point() == ("700", "1090")
    monkeypatch.setenv("OVT_IDIOMS_PICTURE_TAP", "1, 2")
    assert device.picture_point() == ("1", "2")

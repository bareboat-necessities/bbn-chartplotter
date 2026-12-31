"""Exercise the standalone wizard under Xvfb at 800 x 480 with no chart cache."""

from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time


def check_translations():
    src = Path(__file__).resolve().parents[1] / "src"
    catalogue = (src / "facade/messages.inc").read_text(encoding="utf-8")
    languages = re.findall(r'"([a-z]{2})"sv', catalogue.splitlines()[1])
    rows = {}
    for block in catalogue.split("    {\n")[1:]:
        values = re.findall(r'"(.*)"sv, // ([a-z]{2})', block)
        key = values[0][0]
        assert [code for _, code in values] == languages, key
        for text, code in values:
            assert text and text.count("{}") == key.count("{}"), (key, code)
        rows[key] = values
    wizard = (src / "ui/setup/wizard.cpp").read_text(encoding="utf-8")
    # Missing keys silently fall back to English at runtime.
    missing = set(re.findall(r'\btr\("([^"]+)"', wizard)) - rows.keys()
    assert not missing, missing


def xdo(*args):
    return subprocess.check_output(["xdotool", *map(str, args)], text=True, timeout=15).strip()


@contextmanager
def launch(binary, work, title):
    env = dict(os.environ, HOME=str(work), XDG_CONFIG_HOME=str(work), XDG_CACHE_HOME=str(work / "cache"),
               XDG_DATA_HOME=str(work / "data"), LC_ALL="C", SDL_VIDEODRIVER="x11", CHART_API_STATUS_TRACE="1")
    log = work / "wizard.log"
    with log.open("w") as output, subprocess.Popen(
            [binary, "--offline", "--cache-dir", work / "cache"], env=env, cwd=work,
            stdout=output, stderr=subprocess.STDOUT) as process:
        try:
            window = xdo("search", "--sync", "--onlyvisible", "--limit", 1, "--pid", process.pid,
                         "--all", "--name", "^BBN Chartplotter .*Setup$")
            xdo("windowfocus", "--sync", window)
            if "800x480" not in xdo("getwindowgeometry", window):
                raise AssertionError("Run this test on an 800x480 display")

            def tap(x, y):
                xdo("mousemove", "--window", window, x, y, "click", 1)

            # SDL maps the window before the first Vulkan frame is ready.
            deadline = time.monotonic() + 20
            steps = ['Welcome', 'Charts', 'Ready']
            expected = f"Setup status | {title} | {steps.index(title) + 1} / {len(steps)}"
            while expected not in log.read_text():
                if process.poll() is not None or time.monotonic() > deadline:
                    raise AssertionError(f"Expected {expected} on launch, got {log.read_text()}")
                time.sleep(.05)
            # A window manager may resize the window as soon as it opens.
            for width, height in [(360, 640), (480, 800), (640, 360), (1024, 600),
                                  (1280, 720), (1920, 1080), (800, 480)]:
                xdo("windowsize", "--sync", window, width, height)
                time.sleep(.15)
                if f"{width}x{height}" not in xdo("getwindowgeometry", window):
                    raise AssertionError(f"Setup refused {width}x{height}")
            time.sleep(.5)
            if process.poll() is not None:
                raise AssertionError(f"Setup closed after a resize: {log.read_text()}")
            yield tap
            if process.poll() is not None:
                raise AssertionError("Setup closed unexpectedly")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()


def checkpoint(file, step, **fields):
    deadline = time.monotonic() + 12
    saved = None
    while time.monotonic() < deadline:
        if file.exists():
            saved = json.loads(file.read_text())
            vessel = saved["vessel"]
            if (saved["setup"]["step"] == step and not saved["setup"]["completed"] and
                    all((k not in vessel if v is None else k in vessel and math.isclose(vessel[k], v))
                        for k, v in fields.items())):
                return saved
        time.sleep(.05)
    raise AssertionError(f"Expected step {step} with {fields}, got {saved}")


def exercise(binary, work):
    file = work / "bbn-chartplotter/config.json"
    with launch(binary, work, "Welcome") as tap:
        tap(610, 450)  # Next goes directly to Charts.
        saved = checkpoint(file, 3)
        assert saved["setup"]["selected"] == ["world-shapes"]

    # The helm may have left setup on either of its two additional steps.
    # The standalone viewer resumes on Charts without changing vessel data.
    for host_page in (1, 2):
        saved["setup"].update(step=host_page, selected=["future-region", "world-shapes"], autoRelief=True)
        saved["vessel"] = {"lengthMeters": 12, "antennaElevationMeters": -0.25}
        file.write_text(json.dumps(saved))
        with launch(binary, work, "Charts") as tap:
            xdo("key", "Escape")
            restored = checkpoint(file, 0, **saved["vessel"])
            assert restored["setup"]["selected"] == ["future-region", "world-shapes"]
            assert restored["setup"]["autoRelief"] is True
            tap(685, 32)
            checkpoint(file, 3, **saved["vessel"])


if __name__ == "__main__":
    check_translations()
    with tempfile.TemporaryDirectory() as directory:
        exercise(Path(sys.argv[1]).resolve(), Path(directory))

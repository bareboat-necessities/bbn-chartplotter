"""Exercise local weather files with no window, network or GDAL data directory."""
from pathlib import Path
import bz2
import gzip
import os
import subprocess
import sys
import tempfile


def check(*args, expect=0):
    result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=20,
                            env={**os.environ, "SDL_VIDEODRIVER": "unavailable", "DISPLAY": ""})
    assert result.returncode == expect, (args, result.stdout, result.stderr)
    return result.stdout


root = Path(__file__).resolve().parent / "weather"
with tempfile.TemporaryDirectory() as temp:
    path = Path(temp) / "Ægean forecast 東京.dat"
    for file, edition in (("steps.grib1", "GRIB1"), ("gfs.grib2", "GRIB2"), ("waves.grib2", "GRIB2")):
        raw = (root / file).read_bytes()
        for data in (raw, gzip.compress(raw), bz2.compress(raw)):
            path.write_bytes(data)
            assert edition in check("--grib", path, "--grib-info")
        for bad in (raw[:-1], raw[:12], raw + b"GRIB", gzip.compress(raw[:-10]), b"GRIB" + bytes(16)):
            path.write_bytes(bad)
            check("--grib", path, "--grib-info", expect=1)
    path.write_bytes((root / "steps.grib1").read_bytes() + (root / "waves.grib2").read_bytes())
    assert "2 supported runs" in check("--grib", path, "--grib-info")
    check("--grib", "https://invalid.example/grib", "--grib-info", expect=1)
    check("--grib-info", expect=1)
    check("--grib", path, "--grib-info", "--grib-loop", expect=1)
    check("--grib", path, "--grib-info", "--grib-opacity", "0.4", expect=1)
    check("--grib", path, "--list-chart-providers", expect=1)
    check("--grib", path, "--grib-info", "--offline", "--online", expect=1)
    check("--grib", path, "--snapshot", str(path), expect=1)
    assert "lead=420min" in check("--grib", path, "--grib-info", "--grib-field", "temperature")
    check("--grib", path, "--grib-time", "2026-02-30T00:00:00Z", "--grib-info", expect=1)
    check("--grib", path, "--grib-speed", "3", "--grib-info", expect=1)

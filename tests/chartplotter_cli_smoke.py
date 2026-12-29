"""Exercise chartplotter's CLI with temporary files, no live data services, and bounded frames."""

import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import re
import sqlite3
import struct
import subprocess
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile


RUNTIME_ERROR = re.compile(
    r"Can(?:not|'t) select UTF-8 encoding|Cannot find proj\.db|"
    r"unable to open database file|Validation Error|VUID-[^ ]+|SYNC-HAZARD",
    re.IGNORECASE,
)


def run_suite(args, work):
    assets = args.fixtures
    env = dict(os.environ, LC_ALL="C", LANG="C", SDL_VIDEODRIVER="x11", PROJ_NETWORK="OFF")
    for name in ("HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR"):
        directory = work / name.lower()
        directory.mkdir(mode=0o700)
        env[name] = str(directory)
    for name in ("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"):
        env[name] = env[name.lower()] = "http://127.0.0.1:1"
    env["NO_PROXY"] = env["no_proxy"] = ""
    if "VK_DRIVER_FILES" not in env and "VK_ICD_FILENAMES" not in env:
        drivers = sorted(Path("/usr/share/vulkan/icd.d").glob("lvp_icd*.json"))
        if drivers:
            env["VK_DRIVER_FILES"] = str(drivers[0])

    exercised = set()

    def run(label, executable, *arguments, expect="", status=0, headless=True, extra_env=None):
        argv = [str(executable), *(str(arg) for arg in arguments)]
        command_env = env.copy()
        if headless:
            command_env.pop("DISPLAY", None)
            command_env.pop("WAYLAND_DISPLAY", None)
            command_env["SDL_VIDEODRIVER"] = "unavailable"
        if extra_env:
            command_env.update(extra_env)
        try:
            result = subprocess.run(
                argv, cwd=work, env=command_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                encoding="utf-8", errors="replace", timeout=30, check=False,
            )
        except subprocess.TimeoutExpired as error:
            raise AssertionError(f"{label} timed out: {argv}\n{error.output}") from error
        if result.returncode != status or expect not in result.stdout or RUNTIME_ERROR.search(result.stdout):
            raise AssertionError(
                f"{label}: expected status {status} and {expect!r}, got {result.returncode}\n"
                f"{argv}\n{result.stdout}"
            )
        print(f"ok {label}", flush=True)
        return result.stdout

    def cli(label, *arguments, **checks):
        for argument in map(str, arguments):
            if argument.startswith("-"):
                option = argument.split("=", 1)[0]
                if re.fullmatch(r"--[a-z][a-z0-9-]+|-h|--", option):
                    exercised.add(option)
                if option == "--":
                    break
        return run(label, args.plotter, *arguments, **checks)

    def png(path, width=320, height=200):
        with path.open("rb") as file:
            header = file.read(24)
        if header[:16] != b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR" or header[16:] != struct.pack(">II", width, height):
            raise AssertionError(f"Unexpected PNG header or dimensions in {path}")

    help_text = cli("long help", "--help", expect="\nUsage\n")
    cli("regional viewer language", "--language=pt-BR", "--help", expect="--language CODE")
    cli("unsupported viewer language", "--language", "xx", status=1, expect="Unsupported --language")
    if cli("short help", "-h", expect="\nUsage\n") != help_text:
        raise AssertionError("The help aliases returned different text")

    cli("setup flags conflict", "--setup", "--skip-setup", status=1, expect="Choose --setup")
    cli("online conflict", "--online", "--offline", status=1, expect="Conflicting network")
    cli("missing profile", "--config", status=1, expect="--config requires")
    cli("headless ignores wizard", "--setup", "--config", work / "profile.json", "--list-chart-providers")
    assert not (work / "profile.json").exists()
    cache = ["--cache-dir", work / "cache"]
    weather = Path(__file__).resolve().parent / "weather"
    forecast = weather / "steps.grib1"
    cli("forecast inventory", "--grib", forecast, "--grib-info", expect="GRIB1")
    for flag, value in (("--grib-opacity", "1.1"), ("--grib-speed", "nan"), ("--grib-field", "cloud"),
                        ("--grib-time", "2025-02-29T00:00:00Z"), ("--grib-arrows", "maybe")):
        cli("reject invalid " + flag, "--grib", forecast, "--grib-info", flag, value, status=1)
    cli("unavailable parameter", "--grib", forecast, "--grib-info", "--grib-field", "wind", status=1)
    cli("weather playback", "--offline", *cache, "--size", "320x200", "--frames", "2", "--grib", forecast,
        "--grib-field", "temperature", "--grib-time", "first", "--grib-fit", "--grib-loop", "--grib-play",
        "--grib-speed", "2", headless=False)
    outputs = []
    for opacity in ("0", "0.4", "1"):
        image = work / ("wind-" + opacity + ".png")
        cli("weather snapshot " + opacity, "--offline", *cache, "--size", "320x200", "--grib",
            weather / "gfs.grib2", "--view=-145,25,-112,48", "--grib-arrows", "on", "--grib-isobars", "on",
            "--grib-opacity", opacity, "--snapshot", image, headless=False)
        png(image)
        outputs.append(image.read_bytes())
    assert len(set(outputs)) == 3, "Weather opacity did not affect snapshots"
    empty = ["--cache-dir", work / "empty-cache"]
    packs = ["--packs-dir", work / "packs", "--offline"]
    cli("empty pack registry", *packs, "--pack-status", "--json", expect='"packs":[]')
    cli("verify empty registry", *packs, "--verify-packs")
    cli("preview pack pruning", *packs, "--prune-packs", "--dry-run")
    for flag in ("--install-pack", "--install-pack-dir", "--verify-pack", "--remove-pack", "--update-pack",
                 "--download-pack", "--pack-info", "--download-pack-region", "--download-packs-radius",
                 "--download-packs-bbox"):
        cli(f"reject missing {flag} argument", *packs, flag, status=1, expect="Missing argument for " + flag)
    for flag in ("--list-pack-regions", "--check-pack-updates", "--update-packs", "--download-packs-noaa-usa",
                 "--download-packs-osea-europe", "--download-packs-osea-japan", "--download-packs-osea-australia"):
        cli(f"offline {flag}", *packs, flag, status=1, expect="Remote catalogue unavailable")
    cli("offline pack extras", *packs, "--download-pack", "world-3d", "--with-3d", "--with-shapes",
        "--with-tides-currents", "--accept-noaa-enc", "--dry-run", status=1, expect="Remote catalogue unavailable")
    world_cache = ["--cache-dir", work / "world-cache"]
    noaa = ["--chart-provider", "noaa"]
    offline = ["--offline"]
    providers = cli("chart provider selection", "--list-chart-providers", *noaa,
                    "--chart-provider", "usace", "--chart-provider", "openseamap", "--refresh", *cache, expect="noaa")
    if not all(re.search(rf"(?m)^{provider}\s+.*\benabled\b", providers) for provider in ("noaa", "usace", "openseamap")):
        raise AssertionError(f"Explicit providers did not all report enabled\n{providers}")

    run("generate ENC fixture", assets / "relief-datum-tests", "--write-enc-fixture", work / "US5TESTA.000")
    cell = work / "US5TESTA.000"
    archive = work / "-chart.zip"
    with ZipFile(archive, "w", compression=ZIP_DEFLATED) as package:
        package.write(cell, "Küstenkanal/ENC_ROOT/US5TESTA/US5TESTA.000")
    features = work / "missing" / "nested" / "features.sqlite"
    ready = "Ready with 1 ENC cell(s)"
    prepare_archive = [*cache, *offline, "--prepare-only", "--prepare-jobs", "2"]
    archive_input = ["--", archive.name]
    if args.without_feature_database:
        cli("UTF-8 ENC exchange set", *prepare_archive, *archive_input, expect=ready)
        cli("feature index rejected in a database-free build", *prepare_archive,
            "--feature-db", features, *archive_input, status=1,
            expect="This build has no SQLite chart feature database support")
    else:
        cli("UTF-8 ENC exchange set and nested feature index", *prepare_archive,
            "--feature-db", features, *archive_input, expect=ready)
        if features.read_bytes()[:16] != b"SQLite format 3\x00":
            raise AssertionError(f"No SQLite chart feature database at {features}")

        fixture = work / "routing"
        run("create routing fixture", assets / "navigation-query-tests", "--routing-fixture", fixture)
        db = ["--cache-dir", fixture, "--offline"]
        cli("prepare routing bbox", "--prepare-routing", "-.01,-.01,.01,.01", *db)
        cli("prepare routing radius", "--prepare-routing-radius", "0,0,1", *db)
        cli("prepare all routes", "--prepare-routing-cached", *db, "--disk-cache-mib", "8192")
        cli("invalid routing budget", "--prepare-routing-cached", *db, "--disk-cache-mib", "8193",
            status=1, expect="Expected a disk budget")
        for flag in ("--routing-status", "--verify-routing"):
            cli(flag, flag, *db, expect='"outlines":1')
        route = work / "passage.gpx"
        report = work / "passage.json"
        cli("route between two points", "--route-from", "-.01,0", "--route-to", ".01,0",
            "--vessel-length", "10", "--vessel-beam", "3", "--vessel-draft", "2", "--vessel-air-draft", "14",
            "--minimum-ukc", ".5", "--minimum-overhead-clearance", "1", "--minimum-lateral-clearance", "1",
            "--cross-track-limit", "2", "--minimum-turning-radius", "0", "--cruising-speed", "6", "--save-vessel-profile", "test",
            "--route-alternatives", "2", "--route-export", route, "--route-report", report, *db)
        cli("activate the saved vessel and recheck GPX", "--validate-route", route, "--vessel-profile", "test",
            "--activate-vessel-profile", *db, expect='"validated": true')
        allowances = work / "allowances.json"
        # The new allowances widen the corridor. Plan it afresh around the island.
        cli("route with explicit position and clearance allowances", "--route-from", "-.01,0", "--route-to", ".01,0",
            "--vessel-length", "8.5344", "--vessel-beam", "2.7432", "--vessel-draft", "1.3716",
            "--vessel-air-draft", "12.192", "--position-uncertainty", "4", "--chart-position-uncertainty", "5",
            "--depth-uncertainty", ".2", "--height-uncertainty", ".3", "--squat-allowance", ".1",
            "--motion-allowance", ".4", "--route-report", allowances, *db)
        profile = json.loads(allowances.read_text())["profile"]
        if [profile[key] for key in ("positionErrorMeters", "chartErrorMeters", "depthErrorMeters",
                                     "heightErrorMeters", "squatMeters", "motionMeters")] != [4, 5, .2, .3, .1, .4]:
            raise AssertionError("Lost explicit vessel allowances")
        cli("reject ambiguous allowances", "--validate-route", route, "--vessel-profile", "test",
            "--motion-allowance", "0", *db, status=1, expect="Use either profile or explicit vessel settings")
        for limit in ("0", "2"):
            cli(f"reject a saved vessel with cross-track limit {limit}", "--validate-route", route, "--vessel-profile", "test",
                "--cross-track-limit", limit, *db, status=1, expect="Use either profile or explicit vessel settings")
        preview = work / "route.png"
        cli("require offline GPX preview", "--snapshot-route", route, "--snapshot", preview,
            status=1, expect="Use --snapshot-route with --offline")
        cli("preserve the GPX input", *db, "--snapshot-route", route, "--snapshot", route,
            status=1, expect="separate --snapshot")
        # A snapshot must validate the GPX with the active routing profile,
        # even on a fresh installation with no interactive setup profile.
        preview_args = [*db, "--setup", "--config", work / "profile.json", "--snapshot", preview,
                        "--basemap-only", "--no-basemap", "--no-relief", "--view=-.02,-.01,.02,.01",
                        "--size", "320x200", "--frames", "2"]
        cli("reject a missing preview GPX", *preview_args, "--snapshot-route", work / "missing.gpx",
            status=1, expect="Cannot open preview GPX", headless=False)
        cli("preview GPX without starting setup", *preview_args, "--snapshot-route", route,
            expect="Presented 2 frame(s)", headless=False)
        png(preview)
        assert not (work / "profile.json").exists()
        cli("timed route via waypoint", "--route-from", "-.01,0", "--route-to", ".01,0", "--route-via", "0,.005",
            "--vessel-profile", "test", "--routing-mode", "fastestPassage", "--routing-data", "localCacheOnly",
            "--routing-algorithm", "astar", "--routing-visibility-vertices", "2048",
            "--routing-edge-budget", "500000", "--routing-portal-budget", "12",
            "--departure-utc", "1750000000", "--conditions-until-utc", "1750003600",
            "--current-east", ".1", "--current-north", "0", "--minimum-water-level", ".2",
            "--sounding-datum", "MLLW", "--maximum-crossing-level", ".4", "--clearance-datum", "MHW",
            *db, expect='"arrivalUtc"')

        # Even an empty cache must reject an incompatible bound index unchanged.
        retired = work / "retired"
        retired.mkdir()
        inventory = retired / "chart-inventory.sqlite"
        default_index = retired / "features.sqlite"
        with closing(sqlite3.connect(work / "cache" / inventory.name)) as src, closing(sqlite3.connect(inventory)) as db:
            src.backup(db)
            db.execute("DELETE FROM head")
            db.commit()
        with closing(sqlite3.connect(features)) as src, closing(sqlite3.connect(default_index)) as db:
            src.backup(db)
            records = db.execute("SELECT count(*) FROM dataset_record").fetchone()
            db.execute("UPDATE generation_inventory_path SET path=?", (str(inventory.resolve()),))
            db.execute("PRAGMA user_version=1")
            db.commit()
        cli("reject obsolete index after last retirement", "--cache-dir", retired, *offline, "--prepare-cached",
            status=1, expect="Incompatible chart feature index")
        with closing(sqlite3.connect(default_index)) as db:
            if (db.execute("PRAGMA user_version").fetchone() != (1,) or
                    db.execute("SELECT path FROM generation_inventory_path").fetchall() != [(str(inventory.resolve()),)] or
                    db.execute("SELECT count(*) FROM dataset_record").fetchone() != records):
                raise AssertionError("Empty preparation changed an incompatible index")

    remote_cache = work / "remote-cache"
    noaa_cache = remote_cache / "noaa"
    noaa_cache.mkdir(parents=True)
    (noaa_cache / "US5TESTA.zip").write_bytes(archive.read_bytes())
    cli("reject unsupported station provider", *empty, *offline, "--hydro-tcd", "fixture.tcd",
        "--hydro-provider", "invalid", status=1, expect="Unknown --hydro-provider")
    cli("offline hydrographic cache", *empty, *offline, "--prepare-tides", "--prepare-currents",
        "--hydro-region=-74.1,40.5,-73.9,40.8", "--hydro-days", "3", "--hydro-provider", "noaa",
        status=1, expect="Tides catalogue 0")
    cli("reject contradictory hydrographic flags", *empty, *offline, "--download-tides", "--download-currents",
        "--no-tides", "--no-currents", "--hydro-region=-74.1,40.5,-73.9,40.8",
        status=1, expect="Conflicting hydrographic options")
    coverage = "NOAA-ENC-COVERAGE-1 1\nUS5TESTA -71.10 42.30 -70.90 42.45\n"
    (noaa_cache / "catalog-v1.txt").write_text(coverage)
    remote = ["--cache-dir", remote_cache, *noaa, *offline]
    cli("cached radius download", *remote, "--download-radius=-71.04,42.35,1",
        "--download-jobs", "2", "--no-relief", expect="Cached sources checked")
    cli("check the NOAA catalogue", "--cache-dir", remote_cache, *offline, "--download-noaa-usa",
        expect="NOAA USA [1/1] US5TESTA: cached")
    cli("fail on absent European catalogue", *empty, *offline, "--download-osea-europe",
        status=1, expect="No active chart packages")
    for region in ("australia", "japan"):
        cli(f"check only the {region} catalogue", *empty, *offline, f"--download-osea-{region}",
            status=1, expect=f"{region}-catalog-v7.json.zst")
    cli("reject a mixed download and prepare command", *offline, "--download-noaa-usa", "--prepare-cached",
        status=1, expect="headless")
    cli("reject overlapping area selection", *offline, "--download-osea-europe", "--download-radius=0,0,5",
        status=1, expect="without a radius")
    cli("explicit NOAA cell", *remote, "--cell", "US5TESTA", "--prepare-only",
        "--cell-max-age", "24", expect=ready)
    cli("NOAA area selection", *remote, "--area=-71.08,42.33,-71.01,42.37", "--prepare-only",
        "--catalogue-max-age", "24", expect=ready)
    cli("explicit NOAA portrayal looks for a raster", *cache, *offline, "--portrayal", "noaa",
        "--prepare-only", "--view=-71.08,42.33,-71.01,42.37", cell,
        status=1, expect="Official NOAA portrayal is unavailable for the initial view")
    cli("missing offline portrayal catalogue", *empty, *offline, "--prepare-catalogue",
        status=1, expect="catalogue")
    cli("packs-only mode leaves portrayal offline", *empty, "--packs-only", "--prepare-catalogue",
        status=1, expect="catalogue is absent from the offline cache")
    cli("packs-only mode leaves charts offline", "--cache-dir", work / "packs-only-cache", *noaa, "--packs-only",
        "--cell", "US5TESTA", "--prepare-only", status=1, expect="No cached NOAA cell to prepare for US5TESTA")
    cli("packs-only mode lets pack commands use the network", *empty, "--packs-only", "--list-packs",
        status=1, expect="Pack operation failed: ")
    cli("packs-only mode with installed packs", *empty, "--list-installed-packs", "--packs-only")
    missing_catalogue = work / "missing-iho.zip"
    cli("explicit local portrayal catalogue", *empty, *offline, "--prepare-catalogue",
        "--catalogue", missing_catalogue, status=1, expect=missing_catalogue.name)

    charts = work / "brazil"
    run("generate Brazil KAP fixture", assets / "bsb-chart-tests", "--write-brazil-fixture", charts)
    cli("import Brazil KAP files", *cache, *offline, "--import-brazil-raster", charts, expect="installed 1")
    tiles = cache[1] / "raster-tiles"
    kap_view = ["--view=179.25,-0.04,179.39,0.04", "--size", "320x200"]
    prepare_kap = [*cache, *offline, "--chart-provider", "brasil", "--chart-cell", "brasil:1501",
                   "--prepare-only", *kap_view]
    # A file in place of the directory fails consistently even as root.
    tiles.write_text("blocked")
    cli("report an unwritable KAP cache", *prepare_kap, status=1, expect="Raster preparation incomplete")
    tiles.unlink()
    cli("install and precompute a Brazil view", *cache, *offline, "--import-brazil-raster", charts,
        *kap_view, expect="Ready with 1 raster chart(s)")
    upright = set(tiles.rglob("*.tile"))
    if not upright:
        raise AssertionError("The imported KAP view was not persisted")
    for mode in ("standard", "shaded"):
        cli(f"reuse the planar KAP view in {mode} mode", *prepare_kap, "--relief-mode", mode, "--tilt", "60",
            expect="Ready with 1 raster chart(s)")
        if set(tiles.rglob("*.tile")) != upright:
            raise AssertionError(f"Planar {mode} preparation used a tilted tile grid")
    for mode in ("original", "smooth", "detail"):
        cli(f"select imported Brazil chart with {mode} scaling", *cache, *offline, "--chart-provider", "brasil",
            "--chart-cell", "brasil:1501", "--raster-scaling", mode, "--prepare-only", expect="Ready with 1 raster chart(s)")

    existing = set(tiles.rglob("*.tile"))
    cli("prepare a KAP view before starting the viewer", *cache, *offline, "--chart-provider", "brasil",
        "--chart-cell", "brasil:1501", "--view=178.987,-0.04,179.12,0.04", "--no-relief",
        "--size", "320x200", "--prepare-only", expect="Ready with 1 raster chart(s)")
    prepared = set(tiles.rglob("*.tile"))
    if len(prepared - existing) < 2:
        raise AssertionError("Headless KAP preparation did not persist projected tiles")

    # The fixture's western cutline crosses a fractional pixel in this view.
    # Compare captures from the same driver instead of storing golden images.
    def kap_snapshot(mode=None):
        path = work / f"kap-{mode or 'default'}.png"
        scaling = ["--raster-scaling", mode] if mode else []
        cli(f"render Brazil with {mode or 'default'} scaling", *cache, *offline, "--chart-provider", "brasil",
            "--chart-cell", "brasil:1501", "--view=178.987,-0.04,179.12,0.04", "--no-relief", "--prefetch-nm", "0",
            "--size", "320x200", "--msaa", "1", "--frames", "2", "--snapshot", path, *scaling,
            expect="Presented 2 frame(s)", headless=False)
        png(path)
        return path.read_bytes()

    default_kap = kap_snapshot()
    if set(tiles.rglob("*.tile")) != prepared:
        raise AssertionError("The initial KAP display needed additional tiles after preparation")
    if default_kap != kap_snapshot("detail") or default_kap == kap_snapshot("original"):
        raise AssertionError("KAP rendering must default to detail and support an unfiltered override")

    cm93 = work / "cm93"
    run("generate CM93 cells", assets / "cm93-tests", "--write", cm93)
    cli("report a folder without CM93 cells", *cache, "--import-cm93", work / "brazil", status=1, expect="No CM93 cells")
    cli("import one kind of chart at a time", *cache, "--import-cm93", cm93, "--import-brazil-raster", charts,
        status=1, expect="one kind of chart")
    cli("no CM93 provider without an import", *cache, "--list-chart-providers", expect="cm93-v2  disabled")
    cli("CM93 is never downloaded", *cache, "--chart-provider", "cm93", "--download-radius=-73.9,40.1,5",
        status=1, expect="--import-cm93")
    cli("wrapping needs a basemap import", *cache, "--wrap-basemap-antimeridian",
        status=1, expect="requires --import-basemap")
    cli("world resolution needs a relief command", *cache, "--relief-resolution", "medium",
        status=1, expect="requires a world relief install or import")
    cli("CM93 offsets need an import", *cache, "--apply-cm93-offsets", status=1, expect="requires --import-cm93")
    cli("import CM93 cells", *cache, *offline, "--import-cm93", cm93,
        expect="imported 4 | retained 0 | rejected 0\nPrepare all imported cells with: "
               "chartplotter --chart-provider cm93 --prepare-cached --cache-dir ")
    cli("import shifted CM93 cells", *cache, *offline, "--import-cm93", cm93, "--apply-cm93-offsets",
        expect="imported 4 | retained 0 | rejected 0")
    cm93_view = ["--view=-73.95,40.05,-73.75,40.25", "--size", "320x200"]
    cli("prepare a CM93 view", *cache, *offline, "--import-cm93", cm93, *cm93_view, "--no-relief",
        expect="Ready with")
    failed_download = cli("prepare a CM93 view although the S-101 download fails", "--cache-dir", work / "cm93 failed download",
                          "--import-cm93", cm93, *cm93_view, "--no-relief", expect="Ready with")
    for message in ("cannot get the S-101 symbols: ", "--prepare-catalogue --cache-dir '"):
        if message not in failed_download:
            raise AssertionError(f"Missing {message!r} after a failed S-101 download: {failed_download}")
    local_view = cli("packs-only CM93 import uses local symbols", "--packs-only", "--cache-dir", work / "cm93 packs only",
                     "--import-cm93", cm93, *cm93_view, "--no-relief", expect="Ready with")
    if "cannot get the S-101 symbols" in local_view or "Trying the pinned official IHO" in local_view:
        raise AssertionError("Packs-only CM93 import attempted a symbol download")
    cli("preparing all CM93 cells needs the S-101 symbols", *cache, *offline, "--import-cm93", cm93, "--prepare-cached",
        status=1, expect="Run chartplotter --prepare-catalogue --cache-dir ")
    cm93_picture = work / "cm93.png"
    cli("render CM93 cells", *cache, *offline, "--chart-provider", "cm93", *cm93_view, "--no-relief", "--prefetch-nm", "0",
        "--msaa", "1", "--frames", "2", "--snapshot", cm93_picture, expect="Presented 2 frame(s)", headless=False)
    png(cm93_picture)

    cli("Brazil snapshot requires network", *offline, "--download-brazil-raster-snapshot",
        status=1, expect="requires online access")
    brazil_download = cli("Brazil snapshot reports download failure", *cache, "--download-brazil-raster-snapshot",
                         status=1, expect="Cannot download https://")
    if not re.search(r"OpenCPN Brazil raster snapshot \d{4}-\d\d-\d\d", brazil_download):
        raise AssertionError(f"No published snapshot date: {brazil_download}")

    world = work / "world.tif"
    run("generate WGS84 relief fixture", assets / "world-relief-tests", "--write-fixture", world)
    cli("missing cached world relief", *world_cache, *offline, "--download-relief-world",
        status=1, expect="offline")
    cli("import world relief", *world_cache, "--import-relief-world", world,
        "--relief-resolution", "coarse", expect="Imported coarse world relief",
        extra_env={"PROJ_DATA": str(work / "nonexistent-proj-data")})
    cli("refresh cached world relief attempts an update", *world_cache, "--refresh", "--download-relief-world",
        status=1, expect="Cannot download https://")
    cli("reopen cached world relief", *world_cache, *offline, "--download-relief-world",
        expect="World relief available through coarse resolution")
    cli("list relief providers", "--list-relief-providers", "--relief-providers", "none",
        expect="disabled")
    cli("describe GEBCO", "--relief-provider-info", "gebco", expect="Vertical reference")
    cli("describe 3DEP", "--relief-provider-info", "3dep", expect="USGS 3DEP")
    cli("reject obsolete 3DEP provider identifier", "--relief-provider-info", "usgs",
        status=1, expect="Unknown relief provider usgs")
    cli("cached relief radius", *world_cache, *offline, "--download-relief-radius=-71.04,42.35,1",
        "--relief-providers", "none")
    cli("cached relief bounds", *world_cache, *offline, "--download-relief-bbox=-71.08,42.33,-71.01,42.37",
        "--relief-providers", "none")
    status = cli("relief cache status", *world_cache, "--relief-cache-status", expect="360x180")
    if "Normalized terrain |" not in status or "mesh cache" in status:
        raise AssertionError(f"Relief cache status must describe normalized terrain products\n{status}")
    cli("verify relief cache", *world_cache, "--relief-cache-verify", expect="0 invalid relief entries")
    cli("prune relief cache", *world_cache, "--relief-cache-prune", "--disk-cache-mib", "64",
        expect="normalized terrain tiles")
    cli("prepare cached relief", *world_cache, *offline, "--prepare-cached-relief",
        expect="Cached regional terrain ready: 0/0")
    cli("prepare relief headlessly", *world_cache, *offline, "--prepare-relief",
        expect="Cached regional terrain ready: 0/0")
    cli("prepare radius from world relief", *world_cache, *offline, *noaa,
        "--relief-radius=-71.04,42.35,3", expect="World draft relief available")

    shapes = work / "shapefiles"
    run("generate OSM shapefile fixture", assets / "basemap-mesh-tests", "--write-fixture", shapes)
    cli("import OSM shapefiles", *empty, "--import-basemap", shapes, "--wrap-basemap-antimeridian",
        "--prepare-jobs", "2", expect="resolution low | built",
        extra_env={"PROJ_DATA": str(work / "nonexistent-proj-data")})
    cli("installed basemap status", *empty, "--basemap-status", expect="low | source local-")
    cli("reinstall cached OSM basemap", *empty, *offline, "--install-basemap", "low",
        "--download-jobs", "2", expect="resolution low | reused")
    cli("prepare cached basemap", *empty, *offline, "--prepare-basemap", expect="resolution low | reused")
    cli("missing cell list", *empty, *offline, "--prepare-cached", "--prepare-cell-list", work / "missing-list",
        status=1, expect="Cannot open --prepare-cell-list")
    prepared = cli("prepare cached charts headlessly", *empty, *offline, "--prepare-cached", "--feature-writers", "1",
                   "--prepare-jobs", "2", "--profile",
                   expect="Cached ENC meshes ready: 0/0")
    if "Preparation workers: 2" not in prepared:
        raise AssertionError(f"Headless preparation did not use two workers: {prepared}")
    cli("prune unused chart cache", *empty, "--prune-cache", expect="unused cache entries")

    picture = work / "chart.png"
    view = [*empty, *offline, "--basemap-only", "--view=-10,-8,10,8",
            "--size", "320x200", "--frames", "2", "--profile"]
    render = cli(
        "native options and Vulkan frame", *view, "--no-basemap-auto-download", "--snapshot", picture,
        "--portrayal", "native", "--palette", "dusk",
        "--safety-depth", "12", "--safety-contour", "12", "--shallow-contour", "4", "--deep-contour", "40",
        "--depth-shades", "4", "--shallow-pattern", "on", "--contour-labels", "off",
        "--symbols", "simplified", "--boundaries", "plain", "--data-quality", "on",
        "--shallow-water-dangers", "on", "--date-range", "2025-01-01,2027-01-01",
        "--label-scale", "75", "--declutter", "overview", "--symbol-density", "75",
        "--sounding-density", "75", "--soundings", "off", "--sounding-units", "feet", "--layer", "basemap-land",
        "--msaa", "1", "--present", "mailbox", "--gpu-cache-mib", "16", "--chart-cache-mib", "32",
        "--prepare-memory-mib", "24", "--managed-cpu-mib", "128", "--gpu-memory-mib", "96",
        "--prefetch-nm", "10", "--touch-crosshair", "--pick-tolerance", "9",
        "--touch-controls", "on", "--ui-scale", "1.25",
        "--magnify", "1.5", "--symbol-scale", "2", "--button-scale", "1.25",
        "--rotation", "15", "--tilt", "15", "--no-relief-auto-download",
        expect="Presented 2 frame(s)", headless=False,
    )
    if "Profile: frames=" not in render or "msaa_peak_mib=0 " not in render:
        raise AssertionError(f"Vulkan profile did not report one sample: {render}")
    png(picture)
    world_view = [*empty, *offline, "--basemap-only", "--no-basemap", "--no-relief", "--view=-180,-60,180,60",
                  "--size", "320x200", "--frames", "2"]
    natural = work / "coastline.png"
    cli("Natural Earth fallback", *view, "--no-basemap", "--no-relief", "--snapshot", natural,
        expect="Basemap runtime | resolution natural-earth", headless=False)
    png(natural)
    plain = work / "without-grid.png"
    cli("opt out of the coordinate grid", *view, "--no-basemap", "--no-relief", "--grid", "off", "--snapshot", plain,
        expect="Presented 2 frame(s)", headless=False)
    if natural.read_bytes() == plain.read_bytes():
        raise AssertionError("The coordinate grid is missing from the default view")
    frameless = work / "without-frame.png"
    cli("opt out of the coordinate frame", *view, "--no-basemap", "--no-relief", "--grid-frame", "off", "--snapshot", frameless,
        expect="Presented 2 frame(s)", headless=False)
    if frameless.read_bytes() in (natural.read_bytes(), plain.read_bytes()):
        raise AssertionError("The coordinate frame does not have its own switch")
    world = {}
    for shadow in ("default", "off", "on"):
        world[shadow] = work / f"world-{shadow}.png"
        cli(f"world view with night shadow {shadow}", *world_view, *([] if shadow == "default" else ["--night-shadow", shadow]),
            "--snapshot", world[shadow], expect="Presented 2 frame(s)", headless=False)
    if world["default"].read_bytes() != world["off"].read_bytes():
        raise AssertionError("A default snapshot depends on the time of day")
    if world["on"].read_bytes() == world["off"].read_bytes():
        raise AssertionError("The night shadow is missing from the world view")

    relief_view = [*world_cache, *offline, "--basemap-only", "--view=-10,-8,10,8",
                   "--size", "320x200", "--frames", "2", "--profile"]
    relief = work / "relief.png"
    terrain_trace, terrain_frames = work / "terrain-trace.json", work / "terrain-frames"
    cli("tilted world relief frame", *relief_view, "--relief-auto-download", "--tilt", "50",
        "--relief-tilt-threshold", "40", "--relief-land-exaggeration", "3", "--relief-depth-exaggeration", "8",
        "--snapshot", relief, expect="Presented 2 frame(s)", headless=False,
        extra_env={"CHART_API_TERRAIN_TRACE": str(terrain_trace), "CHART_API_TERRAIN_FRAME_CAPTURE": str(terrain_frames)})
    png(relief)
    cli("isolated terrain", *relief_view, "--layer", "relief",
        expect="Relief draft first frame after", headless=False)
    nautical = cli("isolated nautical chart", *cache, *offline, cell, "--layer", "nautical",
                   "--size", "320x200", "--frames", "2", "--profile", "--tilt", "72",
                   expect="Presented 2 frame(s)", headless=False)
    if "Relief draft first frame" in nautical:
        raise AssertionError("Nautical isolation left terrain enabled")
    trace = json.loads(terrain_trace.read_text(encoding="utf-8"))
    stage_names = {event["name"] for event in trace["traceEvents"]}
    expected_stages = {"terrain_presentation_started", "first_coarse_terrain_frame", "first_settled_terrain_frame",
                       "required_tile_selection", "gpu_upload_submission", "gpu_upload_completion_observed"}
    if trace["droppedEvents"] or expected_stages - stage_names:
        raise AssertionError(f"Incomplete terrain trace: {expected_stages - stage_names}")
    frames = sorted(terrain_frames.glob("*.rgba"))
    captured = [event["args"]["value"] for event in trace["traceEvents"] if event["name"] == "terrain_frame_capture"]
    if len(frames) < 2 or captured != list(range(1, len(frames) + 1)):
        raise AssertionError("Missing consecutive terrain frame captures")
    for index, frame in enumerate(frames, 1):
        if frame.name != f"{index:08d}.320x200.rgba" or frame.stat().st_size != 320 * 200 * 4:
            raise AssertionError(f"Incomplete Vulkan readback in {frame}")
    shaded = work / "shaded.png"
    standard = work / "standard.png"
    cli("standard portrayal", *view, "--relief-mode", "standard", "--snapshot", standard,
        expect="Presented 2 frame(s)", headless=False)
    cli("packaged terrain with a top-down shaded chart", *view, "--relief-mode", "shaded",
        "--relief-shading", "1.25", "--relief-light-azimuth", "290", "--relief-light-elevation", "30",
        "--relief-opacity", "0.75", "--relief-lod-error", "8", "--relief-land", "on", "--relief-water", "on",
        "--relief-labels", "off", "--relief-aids", "off", "--snapshot", shaded, expect="Relief draft first frame after",
        headless=False)
    png(shaded)
    if shaded.read_bytes() == standard.read_bytes():
        raise AssertionError("Packaged 2D shaded terrain did not change the chart frame")
    cli("shaded NOAA snapshot requires cached official portrayal", *cache, *offline, cell,
        "--view=-71.08,42.33,-71.01,42.37", "--size", "320x200", "--portrayal", "noaa",
        "--relief-mode", "shaded", "--snapshot", work / "missing-noaa.png",
        status=1, expect="Official NOAA portrayal is unavailable for the requested snapshot", headless=False)
    cli("terrain exploration", *view, "--relief-mode", "exploration", "--relief-nautical", "off",
        "--relief-land", "off", "--relief-water", "on", expect="Relief draft first frame after", headless=False)
    cli("3D nautical portrayal", *view, "--relief-mode", "3d",
        expect="Relief draft first frame after", headless=False)
    demo = work / "demo.png"
    for _ in range(2):  # The still scene does not depend on the time.
        previous = demo.read_bytes() if demo.exists() else None
        cli("simulated passage frame", *empty, "--overlay-demo", "--size", "320x200", "--frames", "1",
            "--snapshot", demo, expect="Presented 1 frame(s)", headless=False)
        png(demo)
    if demo.read_bytes() != previous:
        raise AssertionError("The simulated passage changed between two pictures")
    cli("simulated passage with chart inputs", *cache, *offline, cell, "--overlay-demo", status=1,
        expect="--overlay-demo cannot be combined with chart inputs")
    cli("bounded overlay benchmark", *empty, "--overlay-benchmark", "--size", "320x200", "--frames", "1",
        expect="Overlay phase=pan", headless=False)

    cli("unknown option", "--not-a-chartplotter-option", status=1, expect="Unknown option")
    run("reject obsolete relief coverage option", args.plotter, "--relief-coverage",
        status=1, expect="Unknown option --relief-coverage")
    cli("missing option value", "--cache-dir", status=1, expect="Missing value for --cache-dir")
    cli("empty inline value", "--view=", status=1, expect="Missing value for --view")
    cli("value on a flag", "--offline=true", status=1, expect="--offline does not take a value")
    cli("conflicting network modes", "--refresh", "--offline", status=1, expect="Choose one of --refresh and --offline")
    for option in ("--refresh", "--offline"):
        cli(f"{option} in packs-only mode", "--packs-only", option, status=1,
            expect="Choose one of --packs-only, --offline and --refresh")
    cli("value on the packs-only flag", "--packs-only=true", status=1, expect="--packs-only does not take a value")
    cli("conflicting cache preparation commands", "--prepare-cached", "--prepare-only",
        status=1, expect="--prepare-cached")
    cli("conflicting provider and cache commands", "--list-chart-providers", "--prune-cache",
        status=1, expect="--list-chart-providers")
    cli("incompatible native settings", "--portrayal", "noaa", "--soundings", "off",
        status=1, expect="Native portrayal settings")
    for option, bad_value in (
        ("--tilt", "81"), ("--msaa", "3"), ("--prefetch-nm", "501"), ("--frames", "0"),
        ("--date-range", "2025-02-30,2025-12-31"), ("--soundings", "false"), ("--grid", "yes"), ("--grid-frame", "yes"), ("--download-radius", "0,0,0"),
        ("--download-relief-bbox", "bad"),
        ("--relief-mode", "terrain"),
        ("--relief-shading", "3"), ("--relief-light-azimuth", "nan"), ("--relief-light-elevation", "-1"),
        ("--relief-opacity", "1.1"), ("--relief-lod-error", "0"),
        ("--relief-land", "true"), ("--relief-water", "false"),
        ("--relief-labels", "yes"), ("--relief-aids", "true"), ("--relief-nautical", "no"),
        ("--touch-controls", "yes"), ("--ui-scale", "9"),
        ("--magnify", "0.5"), ("--symbol-scale", "5"), ("--button-scale", "big"),
    ):
        cli(f"reject invalid {option}", option, bad_value, status=1, expect=option)

    parser_options = set(re.findall(r'\bargument == "(-{1,2}[^"]+)"', args.main.read_text()))
    help_options = set(re.findall(r"(?m)^\s+(--[a-z][a-z0-9-]+|-h)\b", help_text))
    if re.search(r"(?m)^\s+-h,\s+--help\b", help_text):
        help_options.add("--help")
    if re.search(r"(?m)^\s+--help,?\s+-h\b", help_text):
        help_options.add("-h")
    # main handles --packs-dir and routes the separate pack argument vocabulary to the manager.
    src = args.main.parents[2]
    weather_parser = (src / "app" / "cli" / "weather.cpp").read_text()
    parser_options.update(re.findall(r'"(--grib(?:-[a-z]+)?)"', weather_parser))
    manager = (src / "packs" / "manager.cpp").read_text()
    parser_options.update(re.findall(r'\barg\s*==\s*"(--[a-z0-9-]+)"', manager))
    parser_options.update({"--packs-dir", "--setup", "--skip-setup", "--config", "--online"})
    pack_help = help_text.split("Prepared packs", 1)[1].split("Examples", 1)[0]
    help_options.update(re.findall(r"--[a-z0-9-]+", pack_help))
    if not args.without_feature_database:
        parser_options.add("--snapshot-route")
        routing = (src / "app" / "cli" / "routing.cpp").read_text()
        parser_options.update(re.findall(r'\b(?:arg|action)\s*==\s*"(--[a-z0-9-]+)"', routing))
        routing_help = help_text.split("Passage planning", 1)[1].split("Prepared packs", 1)[0]
        help_options.update(re.findall(r"--[a-z0-9-]+", routing_help))
    missing_cases = parser_options - exercised
    missing_help = (parser_options - {"--"}) - help_options
    stale_help = help_options - parser_options
    if missing_cases or missing_help or stale_help:
        raise AssertionError(
            f"Untested options: {sorted(missing_cases)}\n"
            f"Options missing from help: {sorted(missing_help)}\n"
            f"Help options absent from parser: {sorted(stale_help)}"
        )
    print(f"Exercised {len(parser_options - {'--'})} CLI options and the positional separator.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plotter", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("fixtures", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("main", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--without-feature-database", action="store_true",
                        help="test an executable built without the SQLite chart feature index")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="chart_api-cli-") as directory:
        run_suite(args, Path(directory))


if __name__ == "__main__":
    main()

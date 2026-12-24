#!/usr/bin/env python3
"""Render the corrected IHO S-57 ECDIS Chart 1 plots for visual review."""

import argparse
import csv
import hashlib
import html
import os
import re
import shlex
import shutil
import subprocess
import tempfile
import zipfile
from collections import Counter
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFont


SOURCE_URL = (
    "https://iho.int/uploads/user/Services%20and%20Standards/ENCWG/ENCWG7/"
    "ENCWG7-5.2_2022_EN_ECDIS_CHART1_Corrected_SevenCs.zip"
)
SOURCE_SHA256 = "727a6e896c929ba14cb4caf26acedd765684d7649ac475f40697910a6f2b8c8f"
SOURCE_README = "ENC_ROOT/README.TXT"
S64_URL = "https://iho.int/uploads/user/pubs/standards/s-64/S-64%20Ed%203.0.3_EN_Clean_Final.pdf#page=220"
RASTER_DPI = 120
FURNITURE_PDFS = ("furniture-reference", "chart1-paper-example")
PAPER_ADDITIONS = "chart-no-1-paper-additions.pdf"
ENC_ADDITIONS = "chart-no-1-enc-additions.pdf"
FIXTURE_SCRIPTS = Path(__file__).resolve().parent.parent / "tests" / "pdf"


@dataclass(frozen=True)
class Plot:
    name: str
    cell: str
    title: str
    scale: int | None = 14000
    symbols: str = "traditional"
    palette: str = "day"
    settings: tuple[str, ...] = ()

    def options(self):
        args = ["--symbols", self.symbols, "--palette", self.palette, *self.settings]
        if self.cell:
            args.extend(["--panel", self.cell])
        if self.scale:
            args.extend(["--pdf-scale", str(self.scale)])
        return args

    @property
    def scale_label(self):
        return f"1:{self.scale:,}" if self.scale else "Fit to page"


# Use the numbering in the corrected 2022 exchange set. It differs from the
# older S-64 description of which numbered plots use simplified symbols.
PLOTS = (
    Plot("plot-01", "AA4C1XMS", "ECDIS symbols overview", 60000),
    Plot("plot-02", "AA5C1AB1", "Chart display and date-dependent objects",
         settings=("--date-range", "2014-08-27,2014-08-27")),
    Plot("plot-03", "AA5C1AB2", "Chart display and updates"),
    Plot("plot-04", "AA5C1CDE", "Natural and man-made features"),
    Plot("plot-05", "AA5C1FOO", "Port features"),
    Plot("plot-06", "AA5C1HIO", "Depths, currents and data quality",
         settings=("--data-quality", "on", "--shallow-pattern", "on")),
    Plot("plot-07", "AA5C1JKL", "Seabed, obstructions and pipelines"),
    Plot("plot-08", "AA5C1MOO", "Traffic routes"),
    Plot("plot-09", "AA5C1NOO", "Special areas"),
    Plot("plot-10", "AA5C1PRS", "Aids and services", symbols="simplified"),
    Plot("plot-11", "AA5C1QO1", "Buoys and beacons"),
    Plot("plot-12", "AA5C1QO1", "Buoys and beacons", symbols="simplified"),
    Plot("plot-13", "AA5C1QO2", "Topmarks and shallow isolated danger",
         settings=("--shallow-water-dangers", "on")),
    Plot("plot-14", "AA5C1MNS", "Approved new object symbols"),
    Plot("buoyage-directions", "AA5C1QO1", "Buoyage directions at detail scale", 5000, symbols="simplified"),
    *(Plot(f"colour-{palette}", "AA5C1WOO", "Colour test diagram", palette=palette)
      for palette in ("day", "dusk", "night")),
    Plot("full-chart", "", "Full Chart 1 composite", None),
)
CELLS = {plot.cell for plot in PLOTS if plot.cell}
BASE_SETTINGS = (
    "--safety-contour", "10", "--shallow-contour", "5", "--deep-contour", "30",
    "--safety-depth", "8", "--boundaries", "symbolized", "--contour-labels", "on",
    "--depth-shades", "4", "--shallow-pattern", "off",
)


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def execute(args, log=None):
    args = [str(arg) for arg in args]
    if log is None:
        return subprocess.check_output(args, text=True)
    with log.open("w", encoding="utf-8") as stream:
        print(shlex.join(args), file=stream, flush=True)
        result = subprocess.run(args, stdout=stream, stderr=subprocess.STDOUT, check=False)
    if result.returncode:
        raise RuntimeError(f"Command returned {result.returncode}\n{log.read_text()}")


def download_archive(cache, offline):
    archive = cache / Path(SOURCE_URL).name
    if archive.is_file() and sha256(archive) == SOURCE_SHA256:
        return archive
    if offline:
        raise RuntimeError("Corrected archive is unavailable offline. Pass --archive with a local copy.")
    with tempfile.TemporaryDirectory(dir=cache) as scratch:
        temporary = Path(scratch) / archive.name
        subprocess.run([
            "curl", "--fail", "--location", "--silent", "--show-error", "--retry", "3",
            "--connect-timeout", "15", "--max-time", "120", "--output", temporary, SOURCE_URL,
        ], check=True)
        if sha256(temporary) != SOURCE_SHA256:
            raise RuntimeError("Downloaded Chart 1 archive failed its SHA-256 check")
        temporary.replace(archive)
    return archive


def check_source(archive, output):
    if sha256(archive) != SOURCE_SHA256:
        raise RuntimeError("The supplied archive is not the pinned IHO ENCWG7 corrected exchange set")
    with zipfile.ZipFile(archive) as source:
        cell_names = [Path(name).stem for name in source.namelist() if name.endswith(".000")]
        if len(cell_names) != 14 or set(cell_names) != CELLS:
            raise RuntimeError(f"Unexpected corrected Chart 1 inventory: {cell_names}")
        readme = source.read(SOURCE_README).decode("cp1252")
        (output / "source-readme.txt").write_text(readme.replace("\r\n", "\n"), encoding="utf-8")


def check_vector_pdf(pdf, pages=1):
    info = execute(["pdfinfo", pdf])
    if not re.search(rf"^Pages:\s+{pages}\s*$", info, flags=re.MULTILINE):
        raise RuntimeError(f"{pdf.name} does not have {pages} pages")
    if len(execute(["pdfimages", "-list", pdf]).splitlines()) != 2:
        raise RuntimeError(f"{pdf.name} contains raster images")


def render_plot(plot, viewer, output):
    stem = plot.name
    pdf = output / "pdf" / f"{stem}.pdf"
    png = output / "png" / f"{stem}.png"
    log = output / "logs" / f"{stem}.log"
    print(f"Rendering {stem}: {plot.title}", flush=True)
    execute([*viewer, *BASE_SETTINGS, *plot.options(), "--pdf-grid", "off", "--pdf", pdf], log)
    diagnostics = log.read_text(encoding="utf-8")
    expected_count = 1 if plot.cell else 14
    if not re.search(rf"\({expected_count} cells?, \d+ triangles, \d+ line segments, \d+ symbol instances\)", diagnostics):
        raise RuntimeError(f"{stem} did not report {expected_count} rendered cells; see {log}")
    # Preprocessing counters are absent when a scene is reused from the cache.
    if re.search(r"\b[1-9]\d* (?:unsupported points|rule errors|missing symbols|fallback geometries)\b", diagnostics):
        raise RuntimeError(f"{stem} reported incomplete portrayal in the corrected fixture; see {log}")
    check_vector_pdf(pdf)
    execute(["pdftoppm", "-r", RASTER_DPI, "-singlefile", "-png", pdf, png.with_suffix("")])
    with Image.open(png) as image:
        if all(low == high for low, high in image.convert("RGB").getextrema()):
            raise RuntimeError(f"{png.name} is blank")
        return image.width, image.height


def render_furniture(viewer, output):
    reference, paper = FURNITURE_PDFS
    examples = (
        (reference, [viewer[0], "--pdf-layout", "furniture-reference"],
         ("VAR 4°15′ W (2018)", "8′ E", "MLLW (chart datum)", "Charted depth", "Drying height")),
        (paper, [*viewer, *BASE_SETTINGS, "--panel", "AA5C1AB1", "--pdf-scale", "14000",
                 "--pdf-layout", "paper"],
         ("VAR 2° E (2007)", "7′ E", "15.117110° N, 5.126897° W", "WGS 84", "Lowest low water",
          "Higher high water large tide", "Print scale 1:14000")),
    )
    for name, command, labels in examples:
        pdf = output / "pdf" / f"{name}.pdf"
        png = output / "png" / name
        execute([*command, "--pdf", pdf], output / "logs" / f"{name}.log")
        check_vector_pdf(pdf)
        text = " ".join(execute(["pdftotext", "-enc", "UTF-8", "-layout", pdf, "-"]).split())
        for label in labels:
            if label not in text:
                raise RuntimeError(f"{pdf.name} is missing vector text {label!r}")
        execute(["pdftoppm", "-r", RASTER_DPI, "-singlefile", "-png", pdf, png])


def write_fixture(script, *arguments):
    execute(["python3", FIXTURE_SCRIPTS / script, *arguments])


def render_supplement(viewer, output, name, cell, options=(), labels=(), pages=1):
    pdf = output / "pdf" / f"{name}.pdf"
    log = output / "logs" / f"{name}.log"
    execute([*viewer, "--enc", cell, "--pdf-scale", "14000", *options, "--pdf", pdf], log)
    check_vector_pdf(pdf, pages)
    text = re.sub(r"\s+", "", execute(["pdftotext", "-enc", "UTF-8", "-raw", pdf, "-"]))
    for label in labels:
        if re.sub(r"\s+", "", label) not in text:
            raise RuntimeError(f"{pdf.name} is missing vector text {label!r}")
    execute(["pdftoppm", "-r", RASTER_DPI, "-png", pdf, output / "png" / name])
    return pdf


def render_additions(viewer, output):
    print("Rendering NOAA paper and ENC additions", flush=True)
    fixtures = output / "fixtures"
    fixtures.mkdir()

    magnetic = fixtures / "TESTISOG.000"
    write_fixture("isogonic.py", "--write-example", magnetic)
    isogonics = render_supplement(
        viewer, output, "paper-isogonics", magnetic, ("--pdf-layout", "paper"),
        ("4°15′W (8′E) [2018]", "1°30′E (3.25′W) [2023]", "8°15′E", "Depth conversion"))

    tides = fixtures / "DEMOH30.000"
    stations = fixtures / "illustrative-stations.csv"
    write_fixture("tide_tables.py", "--write-example", tides, stations)
    tables = render_supplement(
        viewer, output, "paper-tides-and-services", tides,
        ("--pdf-layout", "paper", "--pdf-tables", "--pdf-tide-stations", stations),
        ("Tidal station levels", "Tidal stream panels", "0.0 (slack)", "Example Marina", "Bottled gas",
         "Caution notes", "Illustrative caution area", "CAUTION.TXT"),
        pages=5)

    light_cell = fixtures / "SECTORS.000"
    write_fixture("sector_lights.py", "--write-example", light_cell)
    lights = render_supplement(
        viewer, output, "enc-linked-sectors", light_cell,
        labels=("Fl(2) RG 6s12/10M", "Fl(2) W 12s7M"))

    aid_cell = fixtures / "FOGAIS.000"
    write_fixture("paper_services.py", "services", aid_cell)
    aids = render_supplement(
        viewer, output, "enc-fog-and-virtual-ais", aid_cell, ("--pdf-layout", "paper"),
        ("SIREN Mo(N) 60s", "2.5M", "BELL", "HORN(1) 15s", "WHIS", "RACON (D)"))

    buoy_cell = fixtures / "IALAAB.000"
    write_fixture("paper_services.py", "lateral", buoy_cell)
    buoys = render_supplement(viewer, output, "enc-iala-a-and-b", buoy_cell,
                              ("--symbols", "traditional"), ("A Port hand", "B Starboard hand",
                                                             "A Preferred to port", "B Preferred to starboard"))

    quality_cell = fixtures / "QUALITY.000"
    write_fixture("quality_enc.py", "--write-example", quality_cell)
    quality = render_supplement(viewer, output, "enc-quality-and-seabed", quality_cell,
                                labels=("fS M/R", "fS M bkSh"))

    return (
        (PAPER_ADDITIONS, (output / "pdf" / "chart1-paper-example.pdf", isogonics, tables), 7),
        (ENC_ADDITIONS, (output / "pdf" / "plot-06.pdf", output / "pdf" / "plot-07.pdf",
                         quality, lights, aids, buoys), 6),
    )


def check_variants(output):
    for first, second in (("plot-11", "plot-12"), ("colour-day", "colour-dusk"),
                          ("colour-day", "colour-night"), ("colour-dusk", "colour-night")):
        with Image.open(output / "png" / f"{first}.png") as a, Image.open(output / "png" / f"{second}.png") as b:
            if a.size == b.size and ImageChops.difference(a.convert("RGB"), b.convert("RGB")).getbbox() is None:
                raise RuntimeError(f"{first} and {second} render identically")


def magenta_columns(image, region):
    left, top, right, bottom = (round(value * size) for value, size in zip(region, (*image.size, *image.size)))
    columns = Counter()
    for row in range(top, bottom):
        for column in range(left, right):
            red, green, blue = image.getpixel((column, row))
            if red - green >= 45 and blue - green >= 35:
                columns[column] += 1
    return columns


def check_newobj_defaults(output):
    # The bottom row in the pinned plot 3 demonstrates the absent-SYMINS
    # defaults. Restrict each check to its labelled example and the day palette.
    with Image.open(output / "png" / "plot-03.png") as image:
        rgb = image.convert("RGB")
        point = magenta_columns(rgb, (0.08, 0.82, 0.14, 0.89))
        line = magenta_columns(rgb, (0.29, 0.83, 0.53, 0.89))
        area_center = magenta_columns(rgb, (0.72, 0.83, 0.80, 0.89))
        area_top = magenta_columns(rgb, (0.66, 0.79, 0.84, 0.82))
        area_bottom = magenta_columns(rgb, (0.69, 0.90, 0.84, 0.93))
    if point.total() < 20 or area_center.total() < 20 or min(area_top.total(), area_bottom.total()) < 20:
        raise RuntimeError("plot-03 is missing a default NEWOBJ point, area symbol or area boundary")
    dense_columns = sorted(column for column, count in line.items() if count >= 6)
    if sum(right - left > 2 for left, right in zip(dense_columns, dense_columns[1:])) < 1:
        raise RuntimeError("plot-03 is missing repeated default NEWOBJ line symbols")


def check_buoyage_directions(output):
    # The three oriented M_NSYS rectangles in the pinned QO1 cell have no
    # other magenta marks around their centers. Sample the same regions in both views.
    regions = [(x - 0.035, 0.79, x + 0.035, 0.85) for x in (0.202, 0.500, 0.797)]
    with Image.open(output / "png" / "buoyage-directions.png") as image:
        detail = image.convert("RGB")
        if any(magenta_columns(detail, region).total() < 20 for region in regions):
            raise RuntimeError("QO1 is missing a buoyage direction arrow at 1:5000")
    with Image.open(output / "png" / "plot-12.png") as image:
        standard = image.convert("RGB")
        if any(magenta_columns(standard, region).total() > 0 for region in regions):
            raise RuntimeError("A QO1 buoyage direction arrow appeared at 1:14000")


@dataclass(frozen=True)
class Reference:
    path: str = ""
    source: str = ""
    notes: str = ""
    digest: str = ""


def read_reference_metadata(directory):
    if directory is None or not (directory / "references.tsv").is_file():
        return {}
    metadata = {}
    with (directory / "references.tsv").open(newline="", encoding="utf-8") as stream:
        reader = csv.DictReader(stream, delimiter="\t")
        if not {"name", "source", "notes"} <= set(reader.fieldnames or ()):
            raise RuntimeError("references.tsv needs name, source and notes columns")
        for row in reader:
            name = row["name"]
            if name in metadata:
                raise RuntimeError(f"Duplicate reference metadata for {name}")
            metadata[name] = row["source"] or "", row["notes"] or ""
    return metadata


def load_reference(plot, directory, metadata, output):
    if directory is None:
        return Reference()
    source, notes = metadata.get(plot.name, ("", ""))
    reference = directory / f"{plot.name}.png"
    if not reference.is_file():
        return Reference(source=source, notes=notes)
    if reference.resolve().is_relative_to(output):
        raise RuntimeError("Comparison references must come from outside the output directory")
    destination = output / "references" / reference.name
    with Image.open(reference) as image:
        image.verify()
    shutil.copyfile(reference, destination)
    return Reference(str(destination.relative_to(output)), source, notes, sha256(destination))


def make_contact_sheet(output):
    tile_width, tile_height, columns = 310, 250, 4
    rows = (len(PLOTS) + columns - 1) // columns
    sheet = Image.new("RGB", (tile_width * columns, tile_height * rows), "#f2f4f6")
    draw = ImageDraw.Draw(sheet)
    font = ImageFont.truetype("DejaVuSans.ttf", 12)
    for index, plot in enumerate(PLOTS):
        left = index % columns * tile_width
        top = index // columns * tile_height
        with Image.open(output / "png" / f"{plot.name}.png") as image:
            image.thumbnail((tile_width - 22, tile_height - 32), Image.Resampling.LANCZOS)
            sheet.paste(image, (left + (tile_width - image.width) // 2, top + 5 + (tile_height - 32 - image.height) // 2))
        draw.text((left + 11, top + tile_height - 22), f"{plot.name}  {plot.cell or 'All cells'}", fill="#132430", font=font)
    sheet.save(output / "contact-sheet.png")


def write_report(output, rows, revision, binary_sha):
    with (output / "manifest.tsv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream, delimiter="\t", lineterminator="\n")
        writer.writerow(("plot", "cell", "title", "scale", "symbols", "palette", "extra_flags",
                         "png_width", "png_height", "reference_png", "reference_sha256", "reference_source",
                         "reference_notes", "visual_review"))
        for plot, width, height, reference in rows:
            writer.writerow((plot.name, plot.cell or "all", plot.title, plot.scale or "fit", plot.symbols,
                             plot.palette, shlex.join(plot.settings), width, height, reference.path,
                             reference.digest, reference.source, reference.notes,
                             "pending" if reference.path else "no reference supplied"))

    reference_count = sum(bool(reference.path) for _, _, _, reference in rows)
    summary = (
        "Verified the pinned 2022 corrected exchange set and exported 14 numbered plots, "
        "one supplementary buoyage-directions plot, three palette variants of the colour test, "
        "and the full composite. Each candidate consists "
        "of a vector PDF and a 120 DPI PNG rasterized from that PDF. The checks confirm the cell counts, "
        "distinct buoy styles and palettes, the scale-dependent buoyage directions, "
        "and the default NEWOBJ examples in plot 3. Two supplementary vector pages exercise the "
        "NOAA-style compass rose and datum diagram, and the same paper layout with encoded Chart 1 data. "
        "The paper and ENC additions booklets exercise geographic borders, isogonics, tide and marina "
        "tables, caution notes, bathymetric quality, linked light sectors, fog, virtual AIS and IALA marks."
    )
    review = (
        f"{reference_count} external reference PNGs were supplied for review. "
        "Visual agreement is pending human review."
        if reference_count else
        "Independent S-52 reference images were not supplied. Visual comparison is pending."
    )
    (output / "summary.md").write_text(
        f"## ECDIS Chart 1 render checks\n\n{summary}\n\n{review}\n\n"
        "The artifact includes the PDF downloads, an HTML review sheet, contact sheet, source README, "
        "render logs, and plot manifest.\n",
        encoding="utf-8",
    )
    panels = []
    for plot, width, height, reference in rows:
        name = plot.name
        title = html.escape(plot.title)
        if reference.path:
            comparison = (
                f'<figure><a href="{reference.path}"><img src="{reference.path}" loading="lazy" '
                f'alt="{title} reference"></a><figcaption>Supplied reference</figcaption></figure>'
            )
        else:
            comparison = ""
        if reference.source.startswith("https://"):
            source = f'<p><a href="{html.escape(reference.source)}">Reference source</a></p>'
        else:
            source = f"<p>{html.escape(reference.source)}</p>" if reference.source else ""
        notes = f"<p>{html.escape(reference.notes)}</p>" if reference.notes else ""
        panels.append(f'''
<section id="{name}">
<h2>{name} · {title}</h2>
<p>{plot.cell or 'All 14 cells'} · {plot.scale_label} · {plot.symbols} symbols · {plot.palette} palette</p>
<div class="images">
<figure><a href="png/{name}.png"><img src="png/{name}.png" width="{width}" height="{height}"
 loading="lazy" alt="{title} rendered by BBN Chartplotter"></a><figcaption>BBN Chartplotter</figcaption></figure>
{comparison}
</div>
{source}{notes}
<p><a href="pdf/{name}.pdf">Vector PDF</a> · <a href="logs/{name}.log">Render log</a></p>
</section>''')
    (output / "index.html").write_text(f'''<!DOCTYPE html>
<html lang="en">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>BBN Chartplotter · ECDIS Chart 1</title>
<style>
body {{ font: 16px system-ui, sans-serif; margin: 2rem auto; max-width: 1200px; padding: 0 1rem; color: #142430; }}
section {{ border-top: 1px solid #bac7cd; margin-top: 2rem; }}
.images {{ display: flex; flex-wrap: wrap; gap: 1rem; align-items: start; }}
figure {{ flex: 1 1 420px; margin: 0; min-width: 0; }}
img {{ display: block; max-width: 100%; max-height: 56rem; width: auto; height: auto; }}
code {{ overflow-wrap: anywhere; }}
</style>
<h1>BBN Chartplotter · ECDIS Chart 1</h1>
<p>{summary}</p>
<p>{review} The candidate uses S-101 portrayal. Evaluate symbols and their placement with any
intentional differences from S-52 artwork in mind.</p>
<p>Plot names use the corrected 2022 exchange set numbering. Earlier reference plots use different
symbol modes for some numbered panels and include three additional 1:5,000 buoy insets for IALA A,
IALA B, and no or other system. The night colour diagram and full composite are additional candidates.</p>
<p>Safety contour 10 m, shallow contour 5 m, deep contour 30 m and safety depth 8 m.
Four depth shades, symbolized boundaries and contour labels enabled. Plot 2 selects 27 August 2014,
plot 6 enables data quality and shallow-water hatching, and plot 13 enables isolated dangers in shallow water.
chart-pdf has no independent switches for S-52 display category, text groups, unknown objects and
information or document highlights. The renders use its built-in Chart 1 behavior for those items.</p>
<p><a href="contact-sheet.png">Contact sheet</a> · <a href="manifest.tsv">Manifest</a> ·
<a href="downloads/chart-no-1-furniture.pdf">Compass rose and chart datum examples</a> ·
<a href="downloads/{PAPER_ADDITIONS}">Paper chart additions</a> ·
<a href="downloads/{ENC_ADDITIONS}">ENC portrayal additions</a> ·
<a href="source-readme.txt">Corrected exchange set README</a> ·
<a href="{SOURCE_URL}">IHO source ZIP</a> · <a href="{S64_URL}">IHO comparison procedure</a></p>
<p>Revision <code>{html.escape(revision)}</code><br>
Executable SHA-256 <code>{binary_sha}</code><br>Chart ZIP SHA-256 <code>{SOURCE_SHA256}</code></p>
{''.join(panels)}
</html>
''', encoding="utf-8")


def make_pdf_downloads(output, revision, additions):
    downloads = output / "downloads"
    downloads.mkdir()
    plots = [output / "pdf" / f"{plot.name}.pdf" for plot in PLOTS]
    composite = output / "pdf" / "full-chart.pdf"
    shutil.copyfile(composite, downloads / "s57-chart-1.pdf")

    pages = [plot for plot in plots if plot != composite]
    booklet = downloads / "ecdis-chart-1.pdf"
    execute(["pdfunite", *pages, booklet])
    check_vector_pdf(booklet, len(pages))

    furniture = [output / "pdf" / f"{name}.pdf" for name in FURNITURE_PDFS]
    execute(["pdfunite", *furniture, downloads / "chart-no-1-furniture.pdf"])
    for name, components, count in additions:
        pdf = downloads / name
        execute(["pdfunite", *components, pdf])
        check_vector_pdf(pdf, count)
    with zipfile.ZipFile(downloads / "chart-1-pdfs.zip", "w", compression=zipfile.ZIP_DEFLATED) as bundle:
        for path in (*plots, *furniture, output / "manifest.tsv", output / "source-readme.txt"):
            bundle.write(path, path.relative_to(output))
        for name, _, _ in additions:
            bundle.write(downloads / name, f"pdf/{name}")
        bundle.writestr("provenance.txt", f"Renderer revision: {revision}\n"
                        f"IHO exchange set: {SOURCE_URL}\nExchange set SHA-256: {SOURCE_SHA256}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path, help="Built chart-pdf executable")
    parser.add_argument("output", type=Path, help="Empty directory for the PDFs, PNGs and review report")
    parser.add_argument("--cache-dir", type=Path, default=Path.home() / ".cache" / "chartplotter")
    parser.add_argument("--archive", type=Path, help="Local copy of the pinned IHO ENCWG7 corrected ZIP")
    parser.add_argument("--catalogue", type=Path, help="Local copy of chart-pdf's pinned S-101 catalogue ZIP")
    parser.add_argument("--offline", action="store_true", help="Use only local fixture and portrayal files")
    parser.add_argument("--reference-dir", type=Path,
                        help="External plot-01.png etc. with optional references.tsv (name, source, notes)")
    parser.add_argument("--revision", default=os.environ.get("GITHUB_SHA", "Unspecified"))
    args = parser.parse_args()

    os.environ["LC_ALL"] = "C"
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        parser.error("use an empty output directory to avoid mixing renders from different runs")
    for kind in ("pdf", "png", "logs", "references"):
        (output / kind).mkdir()
    cache = args.cache_dir.resolve()
    cache.mkdir(parents=True, exist_ok=True)
    archive = args.archive.resolve() if args.archive else download_archive(cache, args.offline)
    check_source(archive, output)
    if args.reference_dir is not None and not args.reference_dir.is_dir():
        parser.error("--reference-dir must be an existing directory")
    reference_metadata = read_reference_metadata(args.reference_dir)

    binary = args.viewer.resolve(strict=True)
    base_viewer = [binary, "--cache-dir", cache]
    if args.catalogue:
        base_viewer.extend(["--catalogue", args.catalogue.resolve()])
    if args.offline:
        base_viewer.append("--offline")
    viewer = [*base_viewer, "--chart1-archive", archive]
    listed = execute([*viewer, "--list-panels"])
    (output / "logs" / "panels.log").write_text(listed, encoding="utf-8")
    cells = re.findall(r"^(AA[45]C1[A-Z0-9]{3})(?: |$)", listed, flags=re.MULTILINE)
    if len(cells) != 14 or set(cells) != CELLS:
        raise RuntimeError(f"chart-pdf did not expose all 14 expected corrected Chart 1 cells: {cells}")

    rows = []
    for plot in PLOTS:
        width, height = render_plot(plot, viewer, output)
        rows.append((plot, width, height, load_reference(plot, args.reference_dir, reference_metadata, output)))
    check_variants(output)
    check_newobj_defaults(output)
    check_buoyage_directions(output)
    render_furniture(viewer, output)
    additions = render_additions(base_viewer, output)
    port_text = execute(["pdftotext", "-layout", output / "pdf" / "plot-05.pdf", "-"])
    port_labels = {line.strip() for line in port_text.splitlines()}
    if not {"Distance mark", "Distance point with no mark"} <= port_labels:
        raise RuntimeError("The port distance-mark labels overlap or are missing")
    make_contact_sheet(output)
    write_report(output, rows, args.revision, sha256(binary))
    make_pdf_downloads(output, args.revision, additions)


if __name__ == "__main__":
    main()

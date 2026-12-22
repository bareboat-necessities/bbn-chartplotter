"""Capture the same offline chart views before and after attaching OH6."""
import argparse
import json
from pathlib import Path
import subprocess

from osgeo import gdal

# Geographic bounds in west, south, east, north order.
VIEWS = {
    "australia": {
        "sydney": (151.13,-33.88,151.31,-33.79),
        "sydney-heads": (151.23,-33.88,151.38,-33.78),
        "pittwater": (151.24,-33.68,151.39,-33.52),
        "port-phillip": (144.35,-38.41,145.23,-37.79),
        "moreton": (152.95,-27.68,153.62,-26.93),
        "whitsundays": (148.48,-20.52,149.31,-19.93),
        "reef": (145.2,-18.8,148.9,-16.4),
        "cairns": (145.54,-17.12,146.28,-16.57),
        "fremantle": (115.55,-32.19,115.85,-31.96),
        "rottnest": (115.38,-32.12,115.66,-31.92),
        "hobart": (147.2,-43.18,147.69,-42.77),
        "darwin": (130.55,-12.65,131.06,-12.23),
    },
    "japan": {
        "tokyo": (139.4,35.03,140.35,35.8),
        "yokohama": (139.59,35.34,139.82,35.53),
        "osaka": (134.85,34.22,135.54,34.76),
        "kobe": (135.07,34.55,135.37,34.76),
        "hiroshima": (132.16,34.03,132.65,34.44),
        "seto": (131.9,33.6,134.85,34.95),
        "nagasaki": (129.54,32.55,130.03,32.95),
        "fukuoka": (130.1,33.48,130.59,33.87),
        "okinawa": (127.18,25.92,128.44,26.87),
        "hokkaido": (139.43,41.22,142.83,43.08),
        "slope": (139.3,34.28,142.49,36.55),
        "trench": (140.3,35.7,147.65,40.6),
    },
    "europe": {
        # Overview and detail share independent chart ownership. These
        # paired extents exercise the two logical views of physical b4.
        "nl-ij-harbor": (4.886,52.37,4.936,52.393),
        "nl-ijmuiden-approach": (4.45,52.437,4.56,52.48),
        "nl-vlissingen-harbor": (3.554,51.423,3.606,51.444),
        "nl-marsdiep": (4.724,52.963,4.778,52.986),
        "nl-rotterdam-approach": (4.01,51.981,4.043,51.994),
        "fehmarn-approach": (10.76,54.50,11.21,54.67),
        "fehmarn-harbor": (10.950,54.565,11.035,54.602),
        "stockholm-approach": (18.28,59.24,18.81,59.40),
        "stockholm-harbor": (18.46,59.295,18.56,59.333),
        "muro-approach": (2.95,39.68,3.29,39.94),
        "muro-harbor": (3.09,39.787,3.16,39.835),
        "cala-millor-approach": (3.23,39.48,3.55,39.72),
        "cala-millor-harbor": (3.36,39.580,3.43,39.625),
        "barcelona-approach": (2.01,41.22,2.35,41.47),
        "barcelona-harbor": (2.13,41.29,2.20,41.34),
        # General scale exercises the public GEBCO layer.
        "gotland-basin": (15,55.2,22.5,58.1),
        "balearic-sea": (1.5,39.2,8.7,42.7),
        "adriatic": (13.4,41.6,19.4,44.35),
        "stockholm": (18.47,59.24,18.93,59.46),
        "gothenburg": (11.59,57.53,12.05,57.75),
        "helsinki": (24.71,60.01,25.17,60.23),
        "turku": (21.86,60.25,22.32,60.47),
        "aland": (19.77,59.99,20.23,60.21),
        "tallinn": (24.53,59.38,24.99,59.60),
        "copenhagen": (12.42,55.57,12.88,55.79),
        "oresund": (12.46,55.84,12.92,56.06),
        "bornholm": (14.57,55.01,15.03,55.23),
        "bsh-elbe": (8.42,53.80,8.80,53.97),
        "bsh-jade": (8.04,53.58,8.25,53.68),
        "bsh-kiel": (10.10,54.36,10.28,54.45),
        "bsh-warnemuende": (12.01,54.155,12.22,54.25),
        "bsh-ruegen": (13.54,54.44,13.78,54.55),
        "kiel": (9.96,54.32,10.42,54.54),
        "rugen": (13.24,54.36,13.70,54.58),
        "gdansk": (18.53,54.32,18.99,54.54),
        "oslofjord": (10.38,59.42,10.84,59.64),
        "bergen": (4.99,60.27,5.45,60.49),
        "stavanger": (5.46,58.90,5.92,59.12),
        "geirangerfjord": (6.83,62.01,7.29,62.23),
        "lofoten": (13.32,67.96,13.78,68.18),
        # Detailed Saimaa coverage is around Savonlinna. Check its geography
        # separately from the small SYKE contour footprint east of the town.
        "saimaa": (28.80,61.83,28.95,61.895),
        "saimaa-syke": (28.9957,61.9366,28.9997,61.9378),
        "barcelona": (1.97,41.24,2.43,41.46),
        "costa-brava": (2.93,41.79,3.39,42.01),
        "marseille": (5.05,43.14,5.51,43.36),
        "saint-tropez": (6.45,43.17,6.91,43.39),
        "nice": (7.07,43.54,7.53,43.76),
        "corsica": (8.47,41.76,8.93,41.98),
        "mallorca": (2.40,39.37,2.86,39.59),
        "sardinia": (9.28,41.06,9.74,41.28),
        "venice": (12.10,45.30,12.56,45.52),
        "trieste": (13.46,45.53,13.92,45.75),
        "split": (16.17,43.35,16.63,43.57),
        "dubrovnik": (17.83,42.52,18.29,42.74),
        "kotor": (18.42,42.34,18.88,42.56),
        "corfu": (19.69,39.51,20.15,39.73),
        "cyclades": (25.06,36.94,25.52,37.16),
        "athens": (23.37,37.75,23.83,37.97),
        "naples": (14.03,40.61,14.49,40.83),
        "malta": (14.29,35.79,14.75,36.01),
        "rotterdam": (3.93,51.85,4.39,52.07),
        "wadden-sea": (5.11,53.14,5.57,53.36),
        "helsinki-tallinn": (24.0,59.32,25.82,60.22),
        "helgoland": (7.8,54.13,7.99,54.22),
        "sylt": (7.94,55.02,8.09,55.15),
        "zeeland": (3.43,51.33,4.1,51.71),
        "amsterdam": (4.8,52.32,5.07,52.49),
        "german-bight": (6.2,53.2,9.35,55.4),
        "baltic": (12,54,19,58),
    },
}
EXTRA = {
    "fremantle": ["--palette","night"],
    "rottnest": ["--rotation","29","--palette","dusk"],
    "reef": ["--tilt","36","--relief-mode","shaded"],
    "slope": ["--rotation","23","--tilt","40","--relief-mode","shaded"],
    "seto": ["--palette","night"],
    "oslofjord": ["--palette","night"],
    "bergen": ["--rotation","28","--palette","dusk"],
    "lofoten": ["--tilt","36","--relief-mode","shaded"],
    "sylt": ["--rotation","17"],
}


def chart_pixels(path):
    # The 1280x800 snapshots show source-dependent credits along the bottom.
    # Compare decoded RGB above the footer, ignoring PNG metadata and alpha.
    gdal.UseExceptions()
    frame = gdal.Open(str(path))
    if (frame.RasterXSize, frame.RasterYSize) != (1280, 800) or frame.RasterCount < 3:
        raise ValueError(f"Unexpected screenshot format for {path}")
    return frame.ReadRaster(0, 0, 1280, 752, band_list=[1, 2, 3])


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("region",choices=VIEWS)
    parser.add_argument("phase",choices=("before","after"))
    parser.add_argument("cache",type=Path)
    parser.add_argument("output",type=Path)
    args=parser.parse_args()
    args.output.mkdir(parents=True,exist_ok=True)
    index=args.cache/"providers/openseamap"/(args.region+"-catalog-v6-shared.json")
    rows=json.loads(index.read_text())["tiles"]
    if any("depth" in row for row in rows) != (args.phase=="after"):
        raise ValueError("Wrong depth state for comparison")
    for name,box in VIEWS[args.region].items():
        options=EXTRA.get(name,[])
        for mode in (["day","extra"] if options else ["day"]):
            flags=options if mode=="extra" else []
            image=args.output/f"{name}-{mode}-{args.phase}.png"
            cmd=["chartplotter","--offline","--cache-dir",str(args.cache),
                 "--chart-provider","openseamap","--view="+",".join(map(str,box)),
                 "--size","1280x800","--snapshot",str(image),*flags]
            if "--tilt" not in flags:
                cmd.append("--no-relief")
            print(image,flush=True)
            run=subprocess.run(cmd,timeout=150,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
            if run.returncode or "could not be prepared" in run.stdout or "Ready with " not in run.stdout:
                raise RuntimeError(f"{image} failed chart readiness (exit {run.returncode})\n{run.stdout[-4000:]}")
            extent=next(line for line in run.stdout.splitlines() if line.startswith("Snapshot EPSG:3857 extent "))
            reference=args.output/f"{name}-{mode}.extent"
            if args.phase=="before":
                reference.write_text(extent)
            elif reference.read_text()!=extent:
                raise ValueError(f"Mismatched extent for {image}")
            if image.stat().st_size<4096:
                raise ValueError("Empty image")
            if args.phase=="after" and (name.startswith(("nl-","bsh-")) or name in {"saimaa-syke","gotland-basin","balearic-sea","adriatic","fehmarn-approach","fehmarn-harbor","stockholm-approach","stockholm-harbor","muro-approach","muro-harbor","cala-millor-approach","cala-millor-harbor","barcelona-approach","barcelona-harbor"}):
                baseline=args.output/f"{name}-{mode}-before.png"
                if chart_pixels(baseline) == chart_pixels(image):
                    raise ValueError(f"No visible regional bathymetry change in {image}")


if __name__=="__main__":
    main()

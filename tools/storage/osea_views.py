"""Capture the same offline chart views before and after attaching OH6."""
import argparse
import json
from pathlib import Path
import subprocess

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
    "sylt": ["--rotation","17"],
}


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
                raise RuntimeError(run.stdout[-4000:])
            extent=next(line for line in run.stdout.splitlines() if line.startswith("Snapshot EPSG:3857 extent "))
            reference=args.output/f"{name}-{mode}.extent"
            if args.phase=="before":
                reference.write_text(extent)
            elif reference.read_text()!=extent:
                raise ValueError(f"Mismatched extent for {image}")
            if image.stat().st_size<4096:
                raise ValueError("Empty image")


if __name__=="__main__":
    main()

"""Stage SDK components separately from the existing viewer packages."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

COMPONENTS = {
    "ChartAssets": "bbn-chart-engine-data",
    "Development": "libbbn-chart-engine-dev",
    "Examples": "bbn-chart-engine-examples",
}
DEV_DEPENDENCIES = """cmake (>= 3.25), pkg-config, libeccodes-dev, libarchive-dev, liblzma-dev,
libcairo2-dev, libcurl4-openssl-dev, libgdal-dev (>= 3.10), libgeos-dev,
libhdf5-dev, liblua5.4-dev, libproj-dev, libpng-dev, libpango1.0-dev,
libfribidi-dev, librsvg2-dev, libsdl2-dev, libsqlite3-dev, libssl-dev,
libvulkan-dev, libxml2-dev, libzstd-dev, nlohmann-json3-dev""".replace("\n", " ")


def stage(build, root, component):
    subprocess.run(["cmake", "--install", build, "--prefix", root, "--component", component], check=True)


def debian(build, output, temp, version):
    # Package files must remain readable by users other than the builder.
    os.umask(0o022)
    arch = subprocess.check_output(["dpkg", "--print-architecture"], text=True).strip()
    dependencies = {
        "ChartAssets": "ca-certificates, fonts-dejavu-core, fonts-noto-cjk, proj-data",
        "Development": f"bbn-chart-engine-data (= {version}), {DEV_DEPENDENCIES}",
        "Examples": f"libbbn-chart-engine-dev (= {version})",
    }
    for component, package in COMPONENTS.items():
        root = temp / package
        stage(build, root / "usr", component)
        (root / "DEBIAN").mkdir()
        (root / "DEBIAN/control").write_text(
            f"Package: {package}\nVersion: {version}\nArchitecture: {arch}\n"
            "Section: libdevel\nPriority: optional\n"
            "Maintainer: Bareboat Necessities <mgrouch@users.noreply.github.com>\n"
            f"Depends: {dependencies[component]}\n"
            f"Description: BBN Chart Engine C++20 SDK ({component})\n", encoding="utf-8")
        subprocess.run(["dpkg-deb", "--build", "--root-owner-group", "-Zzstd", "-z6", root, output], check=True)


def windows(build, output, temp, version, runtime):
    root = temp / "chart_api-sdk"
    for component in COMPONENTS:
        stage(build, root, component)
    # Reuse the exact tested DLLs and third-party notices, without the viewer programs.
    if not list((runtime / "bin").glob("*.dll")):
        raise ValueError("Stage the portable Windows runtime first")
    shutil.copytree(runtime, root, dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("*.exe", "*.pdb", "bbn-chartplotter"))
    shutil.make_archive(str(output / f"bbn-chart-engine-sdk-{version}-windows-amd64"),
                        "zip", root_dir=temp, base_dir=root.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--windows-runtime", type=Path)
    parser.add_argument("--revision", type=int, default=1)
    args = parser.parse_args()
    config = (args.build / "CMakeCache.txt").read_text(encoding="utf-8")
    if "CHART_API_INSTALL_SDK:BOOL=ON" not in config or "CHART_API_CAMERA_ONLY:BOOL=ON" in config:
        parser.error("Configure the full engine with -DCHART_API_INSTALL_SDK=ON")
    version = re.search(r"^CMAKE_PROJECT_VERSION:STATIC=([0-9.]+)$", config, re.M)[1]
    version += f"-{args.revision}"
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as directory:
        if args.windows_runtime:
            windows(args.build, args.output, Path(directory), version, args.windows_runtime)
        else:
            debian(args.build, args.output, Path(directory), version)


if __name__ == "__main__":
    main()

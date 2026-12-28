#!/usr/bin/env bash
# Build the GDAL that the Debian and Windows packages ship. It has the S-101
# driver, new in GDAL 3.14, and only the other drivers that the chartplotter
# uses. Debian 13 has GDAL 3.10 and conda-forge has 3.13.
#
# Usage: tools/build_gdal.sh PREFIX [JOBS]
# Then:  cmake -S . -B build -DCHART_API_GDAL_ROOT=PREFIX
#
# On Windows, run it with Git Bash from the shell of tools/windows_shell.ps1.
# CI caches the result by the checksum of this file.
set -euo pipefail

# 3.14.0beta2. Move to the final release when there is one.
commit=ee3aa7068692a371028529a92113c61ffa433a2e

prefix=${1:?"Usage: tools/build_gdal.sh PREFIX [JOBS]"}
jobs=${2:-$(nproc)}
mkdir -p "$prefix"
prefix=$(cd "$prefix" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

# Git verifies the content against the commit name.
git init -q "$work/gdal"
git -C "$work/gdal" config core.autocrlf false
git -C "$work/gdal" fetch -q --depth 1 https://github.com/OSGeo/gdal.git "$commit"
git -C "$work/gdal" sparse-checkout set --no-cone '*' '!autotest/**' # Its paths are too long for Windows.
git -C "$work/gdal" checkout -q FETCH_HEAD

libraries=(ZLIB DEFLATE ZSTD LIBLZMA TIFF GEOTIFF CURL EXPAT SQLITE3 GEOS OPENJPEG NETCDF JSONC)
drivers=(GDAL_ENABLE_DRIVER_{NETCDF,JP2OPENJPEG,BSB,SRTMHGT} OGR_ENABLE_DRIVER_{S57,S101,SQLITE,GPKG})
unused=(JPEG12 LERC OPENCAD QHULL GIF)
options=()
for library in "${libraries[@]}"; do options+=("-DGDAL_USE_$library=ON"); done
for driver in "${drivers[@]}"; do options+=("-D$driver=ON"); done
for library in "${unused[@]}"; do options+=("-DGDAL_USE_${library}_INTERNAL=OFF"); done

cmake -S "$work/gdal" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=ON \
    -DBUILD_APPS=OFF -DBUILD_TESTING=OFF -DBUILD_PYTHON_BINDINGS=OFF -DBUILD_JAVA_BINDINGS=OFF -DBUILD_CSHARP_BINDINGS=OFF \
    -DGDAL_BUILD_OPTIONAL_DRIVERS=OFF -DOGR_BUILD_OPTIONAL_DRIVERS=OFF -DGDAL_AUTOLOAD_PLUGINS=OFF \
    -DGDAL_USE_EXTERNAL_LIBS=OFF -DGDAL_USE_INTERNAL_LIBS=WHEN_NO_EXTERNAL "${options[@]}"
cmake --build "$work/build" --parallel "$jobs"
cmake --install "$work/build" --strip

#!/bin/bash
# Two Release build directories with chartplotter and its static libraries.
set -euo pipefail
BASETREE=$(realpath "${1:?baseline source}")
BASE=$(realpath "${2:?baseline build}")
BUILD=$(realpath "${3:?candidate build}")
cd "$(dirname "$0")"
for target in read retire; do
    sh build-read.sh "$BASETREE" "$BASE" "$target"
    sh build-read.sh ../.. "$BUILD" "$target"
done
for target in audit pages; do
    sh build-read.sh ../.. "$BUILD" "$target"
done
c++ -O3 -DNDEBUG -std=c++20 compression.cpp -o "$BUILD/storage-compression" -lsqlite3 -lzstd
c++ -O3 -DNDEBUG -std=c++20 payload_dictionary.cpp -o "$BUILD/storage-payload-dictionary" -lsqlite3 -lzstd
c++ -O3 -DNDEBUG -std=c++20 -I../../src certificates.cpp -o "$BUILD/storage-certificates" \
    -L"$BUILD" -lchart-data -lchart-cache -lchart-feature-store -lchart-geodesics \
    -lchart-feature-attributes -lchart-spatial-partition -lchart-scheduler \
    $(pkg-config --libs sqlite3 gdal geos proj libzstd libcrypto libcurl libarchive) -pthread

#!/bin/sh
# Usage: build-read.sh SOURCE_DIR BUILD_DIR
set -eu
c++ -O3 -DNDEBUG -std=c++20 -I"$1/src" "$(dirname "$0")/read.cpp" -o "$2/storage-read" \
    -L"$2" -lchart-feature-store -lchart-geodesics -lchart-feature-attributes -lchart-spatial-partition \
    -lchart-scheduler $(pkg-config --libs sqlite3 gdal geos proj libzstd) -pthread

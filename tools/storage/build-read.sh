#!/bin/sh
# Usage: build-read.sh SOURCE_DIR BUILD_DIR [read|audit|retire|pages|navigation]
set -eu
wrap=
if [ "${3:-read}" = navigation ]; then wrap=-Wl,--wrap=sqlite3_prepare_v2; fi
c++ $wrap -O3 -DNDEBUG -std=c++20 -I"$1/src" "$(dirname "$0")/${3:-read}.cpp" -o "$2/storage-${3:-read}" \
    -L"$2" -lchart-feature-store -lchart-geodesics -lchart-feature-attributes -lchart-spatial-partition \
    -lchart-scheduler $(pkg-config --libs sqlite3 gdal geos proj libzstd) -pthread

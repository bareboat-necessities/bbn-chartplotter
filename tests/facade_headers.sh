#!/usr/bin/env bash
# Compile each public header as the first include of a separate translation unit.
set -euo pipefail
include=${1:-src/facade/include}
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
for header in "$include"/chart_api/chart/*.hpp "$include"/chart_api/chart/{adapters,tools,widgets}/*.hpp; do
    name=${header#"$include/"}
    printf '#include <%s>\n' "$name" | "${CXX:-c++}" -std=c++20 -I"$include" -x c++ -fsyntax-only -MD -MF "$tmp/deps" -
    if [[ $name != */adapters/* ]] && grep -E '(/SDL[0-9]?/|/SDL[^/ ]*\.h|/vulkan/|/sqlite3\.h)' "$tmp/deps"; then
        echo "Unexpected platform or database dependency in $name" >&2
        exit 1
    fi
    echo "Checked $name"
done

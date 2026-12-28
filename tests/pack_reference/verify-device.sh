#!/usr/bin/env bash
# Use a freshly unpacked CI artifact. This test never invokes a chart compiler.
set -euo pipefail
artifact=$(realpath "${1:?pass an extracted universal-reference directory}")
digest=${2:?pass the Linux producer SHA-256 of manifests.sha256}
target=$(realpath "${3:?pass an existing directory on the device to measure}")
source_dir=$(cd "$(dirname "$0")" && pwd)
[[ $digest =~ ^[a-f0-9]{64}$ ]]
printf '%s  %s\n' "$digest" "$artifact/manifests.sha256" | sha256sum --check -
(cd "$artifact" && sha256sum --check manifests.sha256)
work=$(mktemp -d "$target/.chart_api-verification-XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cmake -S "$source_dir" -B "$work/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/build" --target pack-reader --parallel 2
cd "$work"
ln -s "$artifact" reference
uname -smr
if [[ -r /proc/device-tree/model ]]; then
    tr -d '\0' < /proc/device-tree/model
    echo
fi
findmnt -n -o SOURCE,FSTYPE --target "$work"
"$(type -P time)" -f 'reference_total_s=%e peak_kib=%M reads=%I writes=%O' build/pack-reader

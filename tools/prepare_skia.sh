#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
target=${1:?Expected android-arm64-v8a or macos-arm64}
config="$root/config/skia.json"
branch=$(jq -er '.branch' "$config")
revision=$(jq -er '.revision' "$config")
release=$(jq -er '.release' "$config")
binary=$(jq -er --arg target "$target" '.[$target].binary' "$config")
sha256=$(jq -er --arg target "$target" '.[$target].sha256' "$config")

deps="$root/build-deps/${target%%-*}"
headers="$deps/skia"
tarball="$deps/skia.tgz"
mkdir -p "$deps"
if [[ ! -d $headers ]]; then
    git clone --branch "$branch" --depth=1 --filter=blob:none --sparse https://github.com/rust-skia/skia.git "$headers"
fi
if [[ $(git -C "$headers" rev-parse HEAD) != "$revision" ]]; then
    echo 'Unexpected Skia revision.' >&2
    exit 1
fi
if [[ ! -f $headers/modules/skshaper/include/SkShaper.h || ! -f $headers/modules/skcms/src/skcms_public.h ]]; then
    git -C "$headers" sparse-checkout set include modules/skshaper/include modules/skunicode/include modules/skcms
fi
if [[ ! -f $tarball ]]; then
    curl --fail --location --retry 3 "https://github.com/rust-skia/skia-binaries/releases/download/$release/$binary" -o "$tarball.partial"
    mv "$tarball.partial" "$tarball"
fi
printf '%s  %s\n' "$sha256" "$tarball" | shasum -a 256 -c -
tar -xf "$tarball" -C "$deps"

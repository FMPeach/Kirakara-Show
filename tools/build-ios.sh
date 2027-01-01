#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
sdk=${1:-iphoneos}
case "$sdk" in
  iphoneos)
    target=aarch64-apple-ios
    sha=27580b5a3f9a7593f56eb60391f756eb8ec0fe5d8807da66fcb96f98d620dfe9 ;;
  iphonesimulator)
    target=aarch64-apple-ios-sim
    sha=cfb7312bb728e32c98a467d640c7ccb82c75d57b20faeaf107fc47f13d828da6 ;;
  *) echo "Usage: bash tools/build-ios.sh [iphoneos|iphonesimulator]" >&2; exit 1 ;;
esac
headers="$PWD/build-deps/ios/skia"
deps="$PWD/build-deps/ios/$sdk"
build="$PWD/build/$sdk"
mkdir -p "$deps"
if [[ ! -d "$headers" ]]; then
  git clone --branch m159.1 --depth=1 --filter=blob:none --sparse https://github.com/rust-skia/skia.git "$headers"
fi
[[ $(git -C "$headers" rev-parse HEAD) == be6e1e7c0e0aa59be3cc8fd280ea479ce2c3f000 ]] || exit 1
if [[ ! -f "$headers/modules/skcms/src/skcms_public.h" ]]; then
  git -C "$headers" sparse-checkout set include modules/skshaper/include modules/skunicode/include modules/skcms
fi
archive="skia-binaries-3efd44b091e3bab76a56-$target-ganesh-jpegd-jpege-metal-pdf.tar.gz"
if [[ ! -f "$deps/$archive" ]]; then
  curl -fsSL --retry 3 "https://github.com/rust-skia/skia-binaries/releases/download/0.159.0/$archive" -o "$deps/$archive.partial"
  mv "$deps/$archive.partial" "$deps/$archive"
fi
printf '%s  %s\n' "$sha" "$deps/$archive" | shasum -a 256 -c -
tar -xf "$deps/$archive" -C "$deps"
cmake -S . -B "$build" -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$sdk" \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 -DCMAKE_BUILD_TYPE=Release \
  -DKIRAKARA_BUILD_TESTS=OFF -DKIRAKARA_BUILD_SKIA=ON -DKIRAKARA_BUILD_IOS_HOST=ON \
  -DKIRAKARA_SKIA_INCLUDE_DIR="$headers" -DKIRAKARA_SKIA_LIBRARY="$deps/skia-binaries/libskia.a" \
  '-DKIRAKARA_SKIA_DEFINITIONS=SK_GANESH;SK_METAL;SK_RELEASE'
cmake --build "$build" --target kirakara_host --parallel 4

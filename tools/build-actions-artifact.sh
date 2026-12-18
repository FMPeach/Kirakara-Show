#!/usr/bin/env bash
set -euo pipefail

fail() {
    echo "$*" >&2
    exit 1
}

root=$(cd "$(dirname "$0")/.." && pwd)
[[ $# == 1 ]] || fail "Usage: $0 android-arm64-v8a|macos-arm64"
target=$1
deps="$root/build-deps/${target%%-*}"
libs="$deps/skia-binaries"
build="$root/build/actions-test/$target/compile"
output="$root/build/prebuilt/$target"

case "$target" in
    android-arm64-v8a)
        entry=libshow_host.so
        source_dir="$root/apps/show_host_android"
        sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
        [[ -n $sdk ]] || fail 'Set ANDROID_HOME to the Android SDK directory.'
        ndk="$sdk/ndk/28.2.13676358"
        cmake_bin="$sdk/cmake/3.22.1/bin/cmake"
        options=(
            -G Ninja "-DCMAKE_MAKE_PROGRAM=$sdk/cmake/3.22.1/bin/ninja"
            "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake"
            -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static
            -DKIRAKARA_ANDROID_CHECKS=OFF -DKIRAKARA_SILENT_TEST=OFF
            "-DKIRAKARA_SKIA_ANDROID_LIB_DIR=$libs"
        )
        ;;
    macos-arm64)
        [[ $(uname -s) == Darwin && $(uname -m) == arm64 ]] || fail 'Build the macOS host on Apple Silicon.'
        entry=libshow_host.dylib
        source_dir=$root
        cmake_bin=cmake
        options=(
            -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0
            -DKIRAKARA_BUILD_TESTS=OFF -DKIRAKARA_BUILD_SKIA=ON
            -DKIRAKARA_BUILD_MACOS_DEMO=OFF -DKIRAKARA_BUILD_MACOS_HOST=ON
            "-DKIRAKARA_SKIA_LIBRARY=$libs/libskia.a" '-DKIRAKARA_SKIA_DEFINITIONS=SK_GANESH;SK_METAL;SK_RELEASE'
        )
        ;;
    *) fail "Unsupported target: $target" ;;
esac

[[ ! -L $output ]] || fail "Refusing to write through symlink: $output"
shopt -s nullglob dotglob
for item in "$output"/*; do
    if [[ -n ${GITHUB_ACTIONS:-} || ! -f $item || -L $item ||
          ( $item != "$output/$entry" && $item != "$output/component-manifest.json" ) ]]; then
        fail "Unexpected output directory contents: $item"
    fi
done
shopt -u nullglob dotglob

commit=$(git -C "$root" rev-parse HEAD)
"$root/tools/prepare_skia.sh" "$target"
"$cmake_bin" -S "$source_dir" -B "$build" -DCMAKE_BUILD_TYPE=Release "-DKIRAKARA_SKIA_INCLUDE_DIR=$deps/skia" "${options[@]}"
"$cmake_bin" --build "$build" --config Release --target kirakara_host --parallel 4

binary="$root/build/bin/$entry"
if [[ $target == android-arm64-v8a ]]; then
    tools=("$ndk"/toolchains/llvm/prebuilt/*/bin)
    symbols=$("${tools[0]}/llvm-nm" --dynamic --defined-only "$binary")
    for name in JNI_OnLoad kirakara_android_abi kirakara_android_instance show_host_create; do
        grep -q " T $name$" <<< "$symbols" || fail "Android host is missing $name."
    done
    "${tools[0]}/llvm-readelf" -lW "$binary" | awk '
        $1 == "LOAD" { found = 1; if ($NF != "0x4000") invalid = 1 }
        END { exit (!found || invalid) }
    ' || fail 'Expected 16 KiB alignment on every Android LOAD segment.'
else
    [[ $(lipo -archs "$binary") == arm64 ]] || fail 'Expected an arm64 Show dylib.'
fi

mkdir -p "$output"
cp "$binary" "$output/$entry"
size=$(wc -c < "$output/$entry")
sha256=$(shasum -a 256 < "$output/$entry")
jq -n --arg target "$target" --arg commit "$commit" --arg entry "$entry" \
    --arg runId "${GITHUB_RUN_ID:-local}" --arg runAttempt "${GITHUB_RUN_ATTEMPT:-1}" \
    --argjson size "$size" --arg sha256 "${sha256%% *}" '{
        schemaVersion: 1, component: "show", target: $target,
        source: {repository: "FMPeach/Kirakara-Show", commit: $commit},
        build: {runId: $runId, runAttempt: $runAttempt},
        entryPoint: $entry,
        files: [{path: $entry, size: $size, sha256: ($sha256 | ascii_upcase)}]
    }' > "$output/component-manifest.json"
echo "Show artifact: $output"

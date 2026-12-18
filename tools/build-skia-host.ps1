#Requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('android-arm64-v8a','macos-arm64')][string]$Target,
    [Parameter(Mandatory)][string]$BuildDirectory
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$android = $Target -eq 'android-arm64-v8a'
$deps = Join-Path $root "build-deps/$($Target.Split('-')[0])"
$headers = Join-Path $deps 'skia'
$libs = Join-Path $deps 'skia-binaries'
if ($android) {
    $sdk = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { $env:ANDROID_SDK_ROOT }
    if (-not $sdk) { throw 'Set ANDROID_HOME to the Android SDK directory.' }
    $ndk = Join-Path $sdk 'ndk/28.2.13676358'
    $cmake = Join-Path $sdk 'cmake/3.22.1/bin/cmake'
    $ninja = Join-Path $sdk 'cmake/3.22.1/bin/ninja'
    if ($env:OS -eq 'Windows_NT') { $cmake += '.exe'; $ninja += '.exe' }
    $source = Join-Path $root 'apps/show_host_android'
    $options = @(
        '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$ninja", "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake",
        '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-29', '-DANDROID_STL=c++_static',
        '-DKIRAKARA_ANDROID_CHECKS=OFF', '-DKIRAKARA_SILENT_TEST=OFF', "-DKIRAKARA_SKIA_ANDROID_LIB_DIR=$libs"
    )
} else {
    if (-not $IsMacOS -or (uname -m) -ne 'arm64') { throw 'Build the macOS host on Apple Silicon.' }
    $source = $root
    $cmake = 'cmake'
    $options = @(
        '-DCMAKE_OSX_ARCHITECTURES=arm64', '-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0',
        '-DKIRAKARA_BUILD_TESTS=OFF', '-DKIRAKARA_BUILD_SKIA=ON',
        '-DKIRAKARA_BUILD_MACOS_DEMO=OFF', '-DKIRAKARA_BUILD_MACOS_HOST=ON',
        "-DKIRAKARA_SKIA_LIBRARY=$libs/libskia.a", '-DKIRAKARA_SKIA_DEFINITIONS=SK_GANESH;SK_METAL;SK_RELEASE'
    )
}
& (Join-Path $PSScriptRoot 'prepare_skia.ps1') -Target $Target
& $cmake -S $source -B $BuildDirectory -DCMAKE_BUILD_TYPE=Release "-DKIRAKARA_SKIA_INCLUDE_DIR=$headers" @options
if ($LASTEXITCODE) { throw 'Show CMake configure failed.' }
& $cmake --build $BuildDirectory --config Release --target kirakara_host --parallel 4
if ($LASTEXITCODE) { throw 'Show host build failed.' }

if ($android) {
    $binary = Join-Path $root 'build/bin/libshow_host.so'
    $tools = (Get-Item -Path "$ndk/toolchains/llvm/prebuilt/*/bin").FullName
    $symbols = & "$tools/llvm-nm" --dynamic --defined-only $binary
    if ($LASTEXITCODE) { throw 'Could not read Android host exports.' }
    foreach ($name in 'JNI_OnLoad','kirakara_android_abi','kirakara_android_instance','show_host_create') {
        if (-not ($symbols -cmatch " T $name$")) { throw "Android host is missing $name." }
    }
    $segments = & "$tools/llvm-readelf" -lW $binary
    $loads = @($segments -match '^\s*LOAD\s')
    if ($LASTEXITCODE -or -not $loads.Count -or ($loads -notmatch '\s0x4000\s*$')) {
        throw 'Expected 16 KiB alignment on every Android LOAD segment.'
    }
} else {
    $arch = & lipo -archs (Join-Path $root 'build/bin/libshow_host.dylib')
    if ($LASTEXITCODE -or $arch -ne 'arm64') { throw 'Expected an arm64 Show dylib.' }
}

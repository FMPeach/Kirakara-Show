# Download the matching upstream headers and static arm64 libraries into a local build directory.
[CmdletBinding()]
param([string]$Destination = (Join-Path $PSScriptRoot '../../build-deps/android'))
$ErrorActionPreference = 'Stop'
$revision = 'be6e1e7c0e0aa59be3cc8fd280ea479ce2c3f000'
$binary = 'skia-binaries-3efd44b091e3bab76a56-aarch64-linux-android-ganesh-gl-jpegd-jpege-pdf-textlayout.tar.gz'
$sha256 = '392178b1ed1a846004e2b7bca16af6e7b013eb359db444a3d923b4846a3187de'
$root = (New-Item -Path $Destination -ItemType Directory -Force).FullName
$headers = Join-Path $root 'skia'
$tarball = Join-Path $root 'skia.tgz'
if (-not (Test-Path -LiteralPath $headers)) {
    git clone --branch m159.1 --depth=1 --filter=blob:none --sparse https://github.com/rust-skia/skia.git $headers
    if ($LASTEXITCODE) { throw 'Skia checkout failed.' }
}
if ((git -C $headers rev-parse HEAD) -ne $revision) { throw 'Unexpected Skia revision.' }
if (-not (Test-Path -LiteralPath (Join-Path $headers 'modules/skshaper/include/SkShaper.h')) -or
    -not (Test-Path -LiteralPath (Join-Path $headers 'modules/skcms/src/skcms_public.h'))) {
    git -C $headers sparse-checkout set include modules/skshaper/include modules/skunicode/include modules/skcms
    if ($LASTEXITCODE) { throw 'Skia headers unavailable.' }
}
if (-not (Test-Path -LiteralPath $tarball)) {
    curl.exe --fail --location --retry 3 "https://github.com/rust-skia/skia-binaries/releases/download/0.159.0/$binary" -o "$tarball.partial"
    if ($LASTEXITCODE) { throw 'Skia download failed.' }
    Move-Item -LiteralPath "$tarball.partial" -Destination $tarball
}
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $tarball).Hash -ne $sha256) {
    throw "Skia archive hash mismatch: $tarball"
}
tar -xf $tarball -C $root
if ($LASTEXITCODE) { throw 'Skia extraction failed.' }
Write-Output "KIRAKARA_SKIA_INCLUDE_DIR=$headers"
Write-Output "KIRAKARA_SKIA_ANDROID_LIB_DIR=$(Join-Path $root 'skia-binaries')"

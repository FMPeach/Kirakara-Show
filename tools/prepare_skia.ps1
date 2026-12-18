# Download matching Skia headers and the platform's pinned static libraries.
[CmdletBinding()]
param(
    [ValidateSet('android-arm64-v8a', 'macos-arm64')][string]$Target = 'android-arm64-v8a',
    [string]$Destination
)
$ErrorActionPreference = 'Stop'
$skia = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot '../config/skia.json') | ConvertFrom-Json
$binary = $skia.$Target.binary
$sha256 = $skia.$Target.sha256
if (-not $Destination) { $Destination = Join-Path $PSScriptRoot "../build-deps/$($Target.Split('-')[0])" }
$root = (New-Item -Path $Destination -ItemType Directory -Force).FullName
$headers = Join-Path $root 'skia'
$tarball = Join-Path $root 'skia.tgz'
if (-not (Test-Path -LiteralPath $headers)) {
    git clone --branch $skia.branch --depth=1 --filter=blob:none --sparse https://github.com/rust-skia/skia.git $headers
    if ($LASTEXITCODE) { throw 'Skia checkout failed.' }
}
if ((git -C $headers rev-parse HEAD) -ne $skia.revision) { throw 'Unexpected Skia revision.' }
if (-not (Test-Path -LiteralPath (Join-Path $headers 'modules/skshaper/include/SkShaper.h')) -or
    -not (Test-Path -LiteralPath (Join-Path $headers 'modules/skcms/src/skcms_public.h'))) {
    git -C $headers sparse-checkout set include modules/skshaper/include modules/skunicode/include modules/skcms
    if ($LASTEXITCODE) { throw 'Skia headers unavailable.' }
}
if (-not (Test-Path -LiteralPath $tarball)) {
    $curl = (Get-Command curl -CommandType Application | Select-Object -First 1).Source
    & $curl --fail --location --retry 3 "https://github.com/rust-skia/skia-binaries/releases/download/$($skia.release)/$binary" -o "$tarball.partial"
    if ($LASTEXITCODE) { throw 'Skia download failed.' }
    Move-Item -LiteralPath "$tarball.partial" -Destination $tarball
}
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $tarball).Hash -ne $sha256) {
    throw "Skia archive hash mismatch: $tarball"
}
tar -xf $tarball -C $root
if ($LASTEXITCODE) { throw 'Skia extraction failed.' }
Write-Host "Skia ($Target): $root"

#Requires -Version 5.1
[CmdletBinding()]
param(
  [string]$BuildDirectory, [string]$OutputDirectory,
  [ValidateSet('windows-x64','android-arm64-v8a','macos-arm64')][string]$Target = 'windows-x64'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$entry = switch ($Target) {
  'windows-x64' { 'libshow_host.dll' }
  'android-arm64-v8a' { 'libshow_host.so' }
  'macos-arm64' { 'libshow_host.dylib' }
}
if ($Target -eq 'windows-x64') {
  if (-not $BuildDirectory) { $BuildDirectory = Join-Path $root 'build/actions-test/compile' }
  if (-not $OutputDirectory) { $OutputDirectory = Join-Path $root 'build/actions-test/artifact' }
} else {
  if (-not $BuildDirectory) { $BuildDirectory = Join-Path $root "build/actions-test/$Target/compile" }
  if (-not $OutputDirectory) { $OutputDirectory = Join-Path $root "build/prebuilt/$Target" }
}
$BuildDirectory = [IO.Path]::GetFullPath($BuildDirectory)
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $OutputDirectory) {
  # Local mobile builds refresh the same component directory configured in App.
  $refresh = $Target -ne 'windows-x64' -and -not $env:GITHUB_ACTIONS -and
    -not $PSBoundParameters.ContainsKey('OutputDirectory')
  foreach ($item in Get-ChildItem -LiteralPath $OutputDirectory -Force) {
    if (-not $refresh -or $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
        $item.Name -cnotin @($entry, 'component-manifest.json')) {
      throw 'OutputDirectory must be empty; use a new directory for each build.'
    }
  }
}
$commit = (& git -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Cannot identify Show source commit.' }
if ($Target -eq 'windows-x64') {
  $tests = @('kirakara_show_tests', 'kirakara_show_song_title_tests',
    'kirakara_show_stage_frame_tests', 'kirakara_show_stage_overlay_tests',
    'kirakara_show_cast_program_clock_tests', 'kirakara_show_native_stage_program_clock_tests',
    'kirakara_show_cast_encoder_thread_tests',
    'kirakara_show_font_request_tests', 'kirakara_show_font_resolver_tests',
    'kirakara_show_font_draw_tests', 'kirakara_show_small_text_bitmap_tests',
    'kirakara_show_lyric_renderer_tests',
    'kirakara_show_song_title_renderer_tests')
  & cmake -S $root -B $BuildDirectory -G Ninja -DCMAKE_BUILD_TYPE=Release -DKIRAKARA_BUILD_TESTS=ON
  if ($LASTEXITCODE -ne 0) { throw 'Show CMake configure failed.' }
  & cmake --build $BuildDirectory --parallel 2 --target show_host @tests
  if ($LASTEXITCODE -ne 0) { throw 'Show build failed.' }
  & ctest --test-dir $BuildDirectory --output-on-failure --no-tests=error -R ('^(' + ($tests -join '|') + ')$')
  if ($LASTEXITCODE -ne 0) { throw 'Show unit tests failed.' }
  $dll = Join-Path $BuildDirectory 'bin/libshow_host.dll'
  if (-not (Test-Path -LiteralPath $dll -PathType Leaf)) { throw 'Missing libshow_host.dll.' }
  # Compare the exported C ABI against the checked-in baseline.
  & (Join-Path $root 'tools/show_host_abi.ps1') -Dll $dll `
    -Baseline (Join-Path $root 'tests/abi/show_host_exports.txt')
  if ($LASTEXITCODE -ne 0) { throw 'Show ABI verification failed.' }
  $binary = $dll
} else {
  & (Join-Path $PSScriptRoot 'build-skia-host.ps1') -Target $Target -BuildDirectory $BuildDirectory
  $binary = Join-Path $root "build/bin/$entry"
}
$null = New-Item -ItemType Directory -Path $OutputDirectory -Force
$output = Join-Path $OutputDirectory $entry
Copy-Item -LiteralPath $binary -Destination $output
$manifest = [ordered]@{
  schemaVersion = 1; component = 'show'; target = $Target
  source = [ordered]@{ repository = 'FMPeach/Kirakara-Show'; commit = $commit }
  build = [ordered]@{
    runId = if ($env:GITHUB_RUN_ID) { $env:GITHUB_RUN_ID } else { 'local' }
    runAttempt = if ($env:GITHUB_RUN_ATTEMPT) { $env:GITHUB_RUN_ATTEMPT } else { '1' }
  }
  entryPoint = $entry
  files = @([ordered]@{ path = $entry; size = (Get-Item -LiteralPath $output).Length
      sha256 = (Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash })
}
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'component-manifest.json'),
  ($manifest | ConvertTo-Json -Depth 8) + "`n", [Text.UTF8Encoding]::new($false))
Write-Host "Show artifact: $OutputDirectory"

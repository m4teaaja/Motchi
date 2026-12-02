param(
  [Parameter(Mandatory = $true)][string]$RepositoryRoot,
  [Parameter(Mandatory = $true)][string]$GoExecutable,
  [Parameter(Mandatory = $true)][string]$OutputExecutable,
  [Parameter(Mandatory = $true)][string]$IdentityHeader,
  [string]$EnrollmentManifestSHA256 = ''
)

$ErrorActionPreference = 'Stop'

function Get-Sha256Hex([string]$Path) {
  $stream = [IO.File]::OpenRead($Path)
  $sha = [Security.Cryptography.SHA256]::Create()
  try { return ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '').ToLowerInvariant() }
  finally { $sha.Dispose(); $stream.Dispose() }
}
$repo = (Resolve-Path -LiteralPath $RepositoryRoot).Path
$go = (Resolve-Path -LiteralPath $GoExecutable).Path
$output = [IO.Path]::GetFullPath($OutputExecutable)
$header = [IO.Path]::GetFullPath($IdentityHeader)
$lockPath = Join-Path $repo 'build/toolchains/toolchain-lock.json'
$lock = Get-Content -Raw -LiteralPath $lockPath | ConvertFrom-Json
$goPolicy = $lock.tools.go
$goHash = Get-Sha256Hex $go
if ($goHash -ne $goPolicy.go_exe_windows_sha256) {
  throw 'Pinned Go executable digest mismatch.'
}
$version = (& $go version 2>$null)
if ($LASTEXITCODE -ne 0 -or $version -notmatch "^go version $([regex]::Escape($goPolicy.version)) windows/amd64$") {
  throw 'Pinned Go executable version mismatch.'
}
if ($EnrollmentManifestSHA256 -ne '' -and $EnrollmentManifestSHA256 -notmatch '^[0-9a-f]{64}$') {
  throw 'Enrollment manifest identity must be lowercase SHA-256.'
}

$outputDirectory = Split-Path -Parent $output
$headerDirectory = Split-Path -Parent $header
New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null
New-Item -ItemType Directory -Force -Path $headerDirectory | Out-Null

$env:GOTOOLCHAIN = 'local'
$env:GOOS = 'windows'
$env:GOARCH = 'amd64'
$env:CGO_ENABLED = '0'
$ldflags = "-X=github.com/m4teaaja/Motchi/client/provisioner.enrollmentManifestSHA256=$EnrollmentManifestSHA256"
Push-Location $repo
try {
  & $go build -mod=readonly -trimpath -buildvcs=false -ldflags $ldflags -o $output ./client/provisioner/cmd/standalone-helper
  if ($LASTEXITCODE -ne 0) { throw 'Go helper build failed.' }
}
finally { Pop-Location }

$artifactHash = Get-Sha256Hex $output
$length = (Get-Item -LiteralPath $output).Length
$bytes = for ($index = 0; $index -lt 32; $index++) {
  [Convert]::ToByte($artifactHash.Substring($index * 2, 2), 16)
}
$byteText = ($bytes | ForEach-Object { '0x{0:x2}' -f $_ }) -join ', '
$content = @"
// Generated from the exact standalone helper image. Do not edit.
#pragma once
#include <array>
#include <cstdint>
namespace motchi::startup::launch {
inline constexpr std::array<uint8_t, 32> kMotchiHelperSHA256{$byteText};
inline constexpr uint64_t kMotchiHelperLength = $length;
}
"@
[IO.File]::WriteAllText($header, $content, [Text.UTF8Encoding]::new($false))

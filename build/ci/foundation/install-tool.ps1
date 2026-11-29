<#
.SYNOPSIS
  Downloads a locked tool archive (go or gitleaks) from build/toolchains/toolchain-lock.json, verifies its
  SHA-256 before extraction and prints the directory containing the executable.
.DESCRIPTION
  Fails closed on an unknown tool or platform, a download error or any digest mismatch; nothing is
  extracted or executed before the digest matches. Used by CI (pwsh on Windows and Linux runners) and
  usable locally. When GITHUB_PATH is set the tool directory is appended to it.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][ValidateSet('go', 'gitleaks')][string] $Tool,
    [Parameter(Mandatory = $true)][string] $Destination
)
Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path (Join-Path (Join-Path $PSScriptRoot '..') '..') '..')).Path
$lock = Get-Content -Raw -LiteralPath (Join-Path $repo 'build/toolchains/toolchain-lock.json') | ConvertFrom-Json
$rti = [System.Runtime.InteropServices.RuntimeInformation]
$osp = [System.Runtime.InteropServices.OSPlatform]
if ($rti::OSArchitecture -ne 'X64') { throw 'only x64 runners are supported' }
$platform = if ($rti::IsOSPlatform($osp::Windows)) { 'windows-amd64' } elseif ($rti::IsOSPlatform($osp::Linux)) { 'linux-amd64' } else { throw 'unsupported platform' }
$entry = $lock.tools.$Tool.archives.$platform
if (-not $entry) { throw "no locked $Tool archive for $platform" }
if ($entry.sha256 -notmatch '^[0-9a-f]{64}$') { throw "lock has no valid SHA-256 for $Tool/$platform" }
if ($entry.url -notmatch '^https://(go\.dev|github\.com)/') { throw "unexpected download origin $($entry.url)" }

New-Item -ItemType Directory -Force -Path $Destination | Out-Null
$archive = Join-Path $Destination $entry.file
Invoke-WebRequest -Uri $entry.url -OutFile $archive -UseBasicParsing -MaximumRedirection 5
$actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash.ToLowerInvariant()
if ($actual -ne $entry.sha256) {
    Remove-Item -LiteralPath $archive -Force
    throw "SHA-256 mismatch for $($entry.file): expected $($entry.sha256), got $actual"
}
Write-Host "verified $($entry.file) sha256=$actual"

$extract = Join-Path $Destination "$Tool-extract"
New-Item -ItemType Directory -Force -Path $extract | Out-Null
if ($entry.file.EndsWith('.zip')) {
    Expand-Archive -LiteralPath $archive -DestinationPath $extract -Force
} else {
    tar -xzf $archive -C $extract
    if ($LASTEXITCODE -ne 0) { throw "extracting $($entry.file) failed" }
}
$bin = if ($Tool -eq 'go') { Join-Path $extract 'go/bin' } else { $extract }
$exe = if ($platform -eq 'windows-amd64') { "$Tool.exe" } else { $Tool }
if (-not (Test-Path -LiteralPath (Join-Path $bin $exe))) { throw "$exe not found after extraction" }
if ($env:GITHUB_PATH) { Add-Content -LiteralPath $env:GITHUB_PATH -Value $bin }
Write-Output $bin

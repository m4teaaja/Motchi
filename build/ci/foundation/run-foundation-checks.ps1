<#
.SYNOPSIS
  Runs the foundation policy checks: rejected-fixture self-test first, then the repository itself.
.PARAMETER Check
  deps, paths or cmake-graph (cmake-graph needs -BuildDir).
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][ValidateSet('deps', 'paths', 'cmake-graph')][string] $Check,
    [string] $BuildDir = ''
)
Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path (Join-Path (Join-Path $PSScriptRoot '..') '..') '..')).Path
Push-Location $repo
try {
    # Prove every rule still rejects its deliberately violating fixture before trusting a clean result.
    go run ./build/ci/foundation/foundationcheck selftest
    if ($LASTEXITCODE -ne 0) { throw "foundationcheck selftest failed ($LASTEXITCODE)" }
    if ($Check -eq 'cmake-graph') {
        if (-not $BuildDir) { throw 'cmake-graph needs -BuildDir' }
        go run ./build/ci/foundation/foundationcheck cmake-graph -root . -build $BuildDir -links (Join-Path $BuildDir 'direct-links.dot')
    } else {
        go run ./build/ci/foundation/foundationcheck $Check -root . -git
    }
    if ($LASTEXITCODE -ne 0) { throw "foundationcheck $Check failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}

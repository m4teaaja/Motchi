<#
.SYNOPSIS
  Verifies PE hardening of every executable or DLL in a directory (FND-02 hardening evidence).
.DESCRIPTION
  Requires dumpbin from the active MSVC developer environment. For each image it checks the
  DllCharacteristics flags (ASLR, high-entropy ASLR, DEP, Control Flow Guard), the CET shadow-stack
  compatibility flag, and that no dynamic C/C++ runtime is imported (static CRT). Fails closed: a missing
  tool, an empty directory or any missing property is a failure.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string] $Directory,
    # Comma-separated image names that must be present, so a partial build cannot pass.
    [string] $Require = ''
)
Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'

$dumpbin = Get-Command dumpbin.exe -ErrorAction SilentlyContinue
if (-not $dumpbin) {
    Write-Error 'dumpbin.exe not found: run inside the MSVC developer environment'
    exit 2
}
if (-not (Test-Path -LiteralPath $Directory -PathType Container)) {
    Write-Error "directory not found: $Directory"
    exit 2
}
$images = @(Get-ChildItem -LiteralPath $Directory -File | Where-Object { $_.Extension -in '.exe', '.dll' })
if ($images.Count -eq 0) {
    Write-Error "no PE images in $Directory"
    exit 2
}

$required = [ordered]@{
    'ASLR (Dynamic base)'     = 'Dynamic base'
    'High-entropy ASLR'       = 'High Entropy Virtual Addresses'
    'DEP (NX compatible)'     = 'NX compatible'
    'Control Flow Guard'      = 'Control Flow Guard'
    'CET shadow stack compat' = 'CET compatible'
}
$dynamicCrt = '^(vcruntime\d+.*|msvcp\d+.*|ucrtbase.*|api-ms-win-crt-.*|concrt\d+.*|vccorlib\d+.*)\.dll$'

$failures = 0
foreach ($name in @($Require -split ',' | Where-Object { $_ })) {
    if (@($images | Where-Object { $_.Name -ieq $name }).Count -eq 0) {
        $failures++
        Write-Output ("FAIL {0}: required image is missing" -f $name)
    }
}
foreach ($img in $images) {
    $headers = (& $dumpbin.Source /nologo /headers /loadconfig $img.FullName) -join "`n"
    if ($LASTEXITCODE -ne 0) { Write-Error "dumpbin failed on $($img.Name)"; exit 2 }
    $deps = @(& $dumpbin.Source /nologo /dependents $img.FullName |
        ForEach-Object { $_.Trim() } | Where-Object { $_ -match '\.dll$' })
    $missing = @()
    foreach ($k in $required.Keys) {
        $needle = $required[$k]
        $present = $headers -match [regex]::Escape($needle)
        if ($needle -eq 'Control Flow Guard') {
            # The DllCharacteristics flag alone is not enough: the load config must report CF instrumentation.
            $present = ($headers -match '(?m)^\s+Control Flow Guard\s*$') -and ($headers -match '(?m)^\s+CF instrumented\s*$')
        }
        if (-not $present) { $missing += $k }
    }
    $crt = @($deps | Where-Object { $_ -imatch $dynamicCrt })
    if ($crt.Count -gt 0) { $missing += "static CRT (imports $($crt -join ', '))" }
    if ($missing.Count -eq 0) {
        Write-Output ("PASS {0}: ASLR, HEASLR, DEP, CFG, CET, static CRT; imports: {1}" -f $img.Name, ($deps -join ', '))
    } else {
        $failures++
        Write-Output ("FAIL {0}: missing {1}" -f $img.Name, ($missing -join '; '))
    }
}
Write-Output ("pe-hardening: {0} images, {1} failures" -f $images.Count, $failures)
if ($failures -ne 0) { exit 1 }
exit 0

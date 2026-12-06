[CmdletBinding()]
param(
    [switch] $VerifyDependencyArchive
)
Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path (Split-Path $PSScriptRoot -Parent) '..')).Path
$lockPath = Join-Path $repo 'build/toolchains/toolchain-lock.json'
$lockBytes = [System.IO.File]::ReadAllBytes($lockPath)
$lock = [System.Text.Encoding]::UTF8.GetString($lockBytes) | ConvertFrom-Json
$checks = [ordered]@{}
$mismatches = [System.Collections.Generic.List[string]]::new()

function Add-FileCheck([string] $Name, [string] $CommandName, [string] $ExpectedHash, [string] $ExpectedFileVersion = '') {
    $command = Get-Command $CommandName -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $command -or -not (Test-Path -LiteralPath $command.Source -PathType Leaf)) {
        $checks[$Name] = [ordered]@{ present = $false; matchesLock = $false }
        $mismatches.Add("$Name executable is unavailable")
        return
    }
    $actualHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $command.Source).Hash.ToLowerInvariant()
    $actualVersion = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($command.Source).FileVersion
    $hashMatch = $actualHash -eq $ExpectedHash.ToLowerInvariant()
    $versionMatch = -not $ExpectedFileVersion -or $actualVersion -eq $ExpectedFileVersion
    $checks[$Name] = [ordered]@{
        present = $true
        fileVersion = $actualVersion
        sha256 = $actualHash
        matchesLock = ($hashMatch -and $versionMatch)
    }
    if (-not $hashMatch) { $mismatches.Add("$Name SHA-256 differs from toolchain-lock.json") }
    if (-not $versionMatch) { $mismatches.Add("$Name file version differs from toolchain-lock.json") }
}

function Add-SdkFileCheck([string] $Name, [string] $Path, [string] $ExpectedHash, [string] $ExpectedVersion) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        $checks[$Name] = [ordered]@{ present = $false; matchesLock = $false }
        $mismatches.Add("$Name SDK file is unavailable")
        return
    }
    $actualHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
    $actualVersion = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($Path).FileVersion
    $hashMatch = $actualHash -eq $ExpectedHash.ToLowerInvariant()
    # Windows SDK resources may append the build label to FileVersion even
    # when the locked executable bytes and numeric version are exact.
    $versionMatch = $actualVersion -eq $ExpectedVersion -or
        ($actualVersion.StartsWith("$ExpectedVersion (") -and $actualVersion.EndsWith(')'))
    $checks[$Name] = [ordered]@{
        present = $true
        fileVersion = $actualVersion
        sha256 = $actualHash
        matchesLock = ($hashMatch -and $versionMatch)
    }
    if (-not $hashMatch) { $mismatches.Add("$Name SHA-256 differs from toolchain-lock.json") }
    if (-not $versionMatch) { $mismatches.Add("$Name file version differs from toolchain-lock.json") }
}

$tools = $lock.tools
Add-FileCheck 'cmake' 'cmake' $tools.cmake.cmake_exe_sha256
Add-FileCheck 'ninja' 'ninja' $tools.ninja.ninja_exe_sha256
Add-FileCheck 'cl' 'cl.exe' $tools.msvc.cl_x64_sha256 $tools.msvc.cl_file_version
Add-FileCheck 'link' 'link.exe' $tools.msvc.link_x64_sha256 $tools.msvc.link_file_version

$dependencyLockPath = Join-Path $repo 'client/provisioner/native-qa/dependency-lock.json'
$dependencyLockBytes = [System.IO.File]::ReadAllBytes($dependencyLockPath)
$dependencyLock = [System.Text.Encoding]::UTF8.GetString($dependencyLockBytes) | ConvertFrom-Json
$expectedDependencyHash = $dependencyLock.nlohmann_json.archive_sha256.ToLowerInvariant()
if ($VerifyDependencyArchive) {
    $archivePath = Join-Path $repo 'out/build/ds08-native-tuf-transaction/_deps/nlohmann_json-subbuild/nlohmann_json-populate-prefix/src/json.tar.xz'
    if (-not (Test-Path -LiteralPath $archivePath -PathType Leaf)) {
        $checks.dependencyArchive = [ordered]@{ present = $false; matchesLock = $false }
        $mismatches.Add('verified nlohmann/json archive is missing from the isolated FetchContent area')
    } else {
        $actualDependencyHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $archivePath).Hash.ToLowerInvariant()
        $dependencyMatches = $actualDependencyHash -eq $expectedDependencyHash
        $checks.dependencyArchive = [ordered]@{ present = $true; sha256 = $actualDependencyHash; matchesLock = $dependencyMatches }
        if (-not $dependencyMatches) { $mismatches.Add('nlohmann/json archive SHA-256 differs from dependency-lock.json') }
    }
} else {
    $checks.dependencyArchive = [ordered]@{ present = $false; pending = $true; expectedSha256 = $expectedDependencyHash }
}

foreach ($spec in @(
        @{ Name = 'cmake'; Command = 'cmake'; Expected = $tools.cmake.version; Prefix = 'cmake version ' },
        @{ Name = 'ninja'; Command = 'ninja'; Expected = $tools.ninja.version; Prefix = '' })) {
    $command = Get-Command $spec.Command -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $command) { continue }
    $versionLines = & $command.Source --version 2>&1
    $versionExit = $LASTEXITCODE
    $reportedVersion = ($versionLines | Select-Object -First 1).ToString().Trim()
    if ($spec.Prefix -and $reportedVersion.StartsWith($spec.Prefix)) {
        $reportedVersion = $reportedVersion.Substring($spec.Prefix.Length)
    }
    $versionMatches = ($versionExit -eq 0 -and $reportedVersion -eq $spec.Expected)
    $checks[$spec.Name].commandVersion = $reportedVersion
    $checks[$spec.Name].matchesLock = ($checks[$spec.Name].matchesLock -and $versionMatches)
    if (-not $versionMatches) { $mismatches.Add("$($spec.Name) command version differs from toolchain-lock.json") }
}

$sdkVersion = ($env:WindowsSDKVersion -replace '[\\/]+$', '')
$sdkVersionMatches = $sdkVersion -eq $tools.windows_sdk.version
$checks.windows_sdk = [ordered]@{ version = $sdkVersion; matchesLock = $sdkVersionMatches }
if (-not $sdkVersionMatches) { $mismatches.Add('WindowsSDKVersion differs from toolchain-lock.json') }
$sdkBin = if ($env:WindowsSdkDir) { Join-Path (Join-Path (Join-Path $env:WindowsSdkDir 'bin') $tools.windows_sdk.version) 'x64' } else { '' }
if (-not $sdkBin) {
    $checks.fxc = [ordered]@{ present = $false; matchesLock = $false }
    $checks.dxc = [ordered]@{ present = $false; matchesLock = $false }
    $mismatches.Add('WindowsSdkDir is unset')
} else {
    Add-SdkFileCheck 'fxc' (Join-Path $sdkBin 'fxc.exe') $tools.windows_sdk.fxc_x64_sha256 $tools.windows_sdk.fxc_file_version
    Add-SdkFileCheck 'dxc' (Join-Path $sdkBin 'dxc.exe') $tools.windows_sdk.dxc_x64_sha256 $tools.windows_sdk.dxc_file_version
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$installationVersion = ''
if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion
    if ($LASTEXITCODE -eq 0) { $installationVersion = ($vs | Select-Object -First 1).Trim() }
}
$installationMatches = $installationVersion -eq $tools.msvc.installation_version
$toolsetVersion = if ($env:VCToolsInstallDir) { (Split-Path $env:VCToolsInstallDir.TrimEnd('\') -Leaf) } else { '' }
$toolsetMatches = $toolsetVersion -eq $tools.msvc.toolset
$checks.msvcInstallation = [ordered]@{ version = $installationVersion; matchesLock = $installationMatches }
$checks.msvcToolset = [ordered]@{ version = $toolsetVersion; matchesLock = $toolsetMatches }
if (-not $installationMatches) { $mismatches.Add('Visual Studio installation version differs from toolchain-lock.json') }
if (-not $toolsetMatches) { $mismatches.Add('MSVC toolset version differs from toolchain-lock.json') }

$result = [ordered]@{
    schema = 1
    toolchainLockSha256 = [Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData($lockBytes)).ToLowerInvariant()
    dependencyLockSha256 = [Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData($dependencyLockBytes)).ToLowerInvariant()
    checks = $checks
    mismatches = @($mismatches)
    matchesLock = ($mismatches.Count -eq 0)
}
$outputPath = Join-Path $repo 'out/ds08-native-tuf-toolchain.json'
$outputDirectory = Split-Path $outputPath -Parent
New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null
$json = $result | ConvertTo-Json -Depth 6
[System.IO.File]::WriteAllText($outputPath, $json + [Environment]::NewLine, [System.Text.UTF8Encoding]::new($false))
Write-Output $json
if ($mismatches.Count -ne 0) { throw 'DS-08 native transaction toolchain does not exactly match the locked toolchain' }

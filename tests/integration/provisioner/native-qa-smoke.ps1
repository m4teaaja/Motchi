param([string]$SodiumArchiveSource, [string]$NlohmannArchiveSource)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../..").Path
function Assert-NoReparseComponents([string]$path) {
    $full = [IO.Path]::GetFullPath($path)
    $volumeRoot = [IO.Path]::GetPathRoot($full)
    $current = $full
    while ($current -and $current.Length -ge $volumeRoot.Length) {
        if (Test-Path -LiteralPath $current) {
            $item = Get-Item -LiteralPath $current -Force
            if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
                throw "Refusing path containing a reparse point: $current"
            }
        }
        if ($current -ieq $volumeRoot) { break }
        $current = Split-Path -Parent $current
    }
}
function Invoke-PreflightCMake {
    Assert-NoReparseComponents $root
    Assert-NoReparseComponents $out
    for ($i = 0; $i -lt $args.Count; $i++) {
        if ($args[$i] -in @('-B','-P','--build') -and ($i + 1) -lt $args.Count) { Assert-NoReparseComponents $args[$i + 1] }
        elseif ($args[$i] -like '-B*' -or $args[$i] -like '-P*') { Assert-NoReparseComponents $args[$i].Substring(2) }
    }
    & $cmake @args
}
Assert-NoReparseComponents $root
$runId = [Guid]::NewGuid().ToString('N')
$out = Join-Path $root "out/native-qa-$runId"
Assert-NoReparseComponents (Split-Path -Parent $out)
if (Test-Path -LiteralPath $out) { throw 'Refusing a reused native QA output directory' }
New-Item -ItemType Directory -Path $out | Out-Null
$evidencePath = Join-Path $out 'smoke-evidence.txt'
@("Scope: Windows x64 native QA synthetic verifier, Pipe V2 lifecycle and owned startup smoke",
  "Output directory: $out",
  "Run ID: $runId") | Set-Content -LiteralPath $evidencePath -Encoding utf8
$dependency = Get-Content (Join-Path $root 'client/provisioner/native-qa/dependency-lock.json') -Raw | ConvertFrom-Json
$sodiumLock = $dependency.libsodium
$archive = Join-Path $out 'libsodium-1.0.22-msvc.zip'
$sodiumExtract = Join-Path $out 'libsodium-extracted'
$sodiumRoot = Join-Path $sodiumExtract 'libsodium'
$sodiumLibrary = Join-Path $sodiumRoot 'x64/Release/v143/static/libsodium.lib'
$sodiumHash = $sodiumLock.static_library_sha256
$vs = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/2022/BuildTools'
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ctest = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$lock = Get-Content (Join-Path $root 'build/toolchains/toolchain-lock.json') -Raw | ConvertFrom-Json
function Assert-PinnedFile([string]$path, [string]$digest, [string]$name) {
    if (!(Test-Path -LiteralPath $path)) { throw "$name is unavailable" }
    if ((Get-FileHash -LiteralPath $path).Hash.ToLowerInvariant() -ne $digest.ToLowerInvariant()) {
        throw "$name does not match the repository lock"
    }
}
Assert-PinnedFile $cmake $lock.tools.cmake.cmake_exe_sha256 'CMake'
Assert-PinnedFile $ninja $lock.tools.ninja.ninja_exe_sha256 'Ninja'
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$link = (Get-Command link.exe -ErrorAction Stop).Source
$dumpbin = Join-Path (Split-Path -Parent $cl) 'dumpbin.exe'
Assert-PinnedFile $cl $lock.tools.msvc.cl_x64_sha256 'MSVC compiler'
Assert-PinnedFile $link $lock.tools.msvc.link_x64_sha256 'MSVC linker'
if (!(Test-Path -LiteralPath $dumpbin)) { throw 'MSVC dumpbin.exe adjacent to the pinned compiler is unavailable' }
$toolchainEvidence = @(
    "CMake: $cmake SHA256 $((Get-FileHash -LiteralPath $cmake).Hash)",
    "Ninja: $ninja SHA256 $((Get-FileHash -LiteralPath $ninja).Hash)",
    "MSVC cl: $cl SHA256 $((Get-FileHash -LiteralPath $cl).Hash)",
    "MSVC link: $link SHA256 $((Get-FileHash -LiteralPath $link).Hash)",
    "MSVC dumpbin: $dumpbin SHA256 $((Get-FileHash -LiteralPath $dumpbin).Hash)",
    "Windows SDK: $($env:WindowsSDKVersion.TrimEnd('\'))",
    "PowerShell: $($PSVersionTable.PSVersion)")
$toolchainEvidence | Add-Content -LiteralPath $evidencePath -Encoding utf8
$toolPath = (Split-Path -Parent $cl) + ';' + (Split-Path -Parent $link) + ';' + $env:PATH
$env:PATH = $toolPath
if ((Get-Command cl.exe -ErrorAction Stop).Source -ine $cl -or
    (Get-Command link.exe -ErrorAction Stop).Source -ine $link) {
    throw 'The selected pinned MSVC compiler/linker are not first on PATH'
}
if ($env:WindowsSDKVersion.TrimEnd('\') -ne $lock.tools.windows_sdk.version) {
    throw 'Windows SDK version does not match the repository toolchain lock'
}
$downloadScript = Join-Path $out 'download-pinned-archive.cmake'
@'
if(NOT DEFINED MOTCHI_DOWNLOAD_URL OR NOT DEFINED MOTCHI_DOWNLOAD_PATH OR NOT DEFINED MOTCHI_DOWNLOAD_SHA256)
  message(FATAL_ERROR "Download arguments are required")
endif()
if(NOT DEFINED MOTCHI_DOWNLOAD_TIMEOUT)
  set(MOTCHI_DOWNLOAD_TIMEOUT 60)
endif()
if(NOT DEFINED MOTCHI_DOWNLOAD_INACTIVITY_TIMEOUT)
  set(MOTCHI_DOWNLOAD_INACTIVITY_TIMEOUT 20)
endif()
file(DOWNLOAD "${MOTCHI_DOWNLOAD_URL}" "${MOTCHI_DOWNLOAD_PATH}" TIMEOUT ${MOTCHI_DOWNLOAD_TIMEOUT} INACTIVITY_TIMEOUT ${MOTCHI_DOWNLOAD_INACTIVITY_TIMEOUT} STATUS result)
list(GET result 0 code)
if(NOT code EQUAL 0)
  file(REMOVE "${MOTCHI_DOWNLOAD_PATH}")
  list(GET result 1 detail)
  message(FATAL_ERROR "Pinned archive download failed: ${detail}")
endif()
file(SHA256 "${MOTCHI_DOWNLOAD_PATH}" actual_hash)
if(NOT actual_hash STREQUAL MOTCHI_DOWNLOAD_SHA256)
  file(REMOVE "${MOTCHI_DOWNLOAD_PATH}")
  message(FATAL_ERROR "Pinned archive SHA-256 mismatch")
endif()
'@ | Set-Content -LiteralPath $downloadScript -Encoding ascii
Assert-NoReparseComponents $downloadScript
Assert-NoReparseComponents (Join-Path $out 'download fixtures ü space')
$localDownloadOutput = (& python (Join-Path $PSScriptRoot 'cmake_download_timeout.py') $cmake $downloadScript $out 2>&1 | Out-String)
if ($LASTEXITCODE) { throw "Local CMake pinned-download success/timeout/mismatch probes failed: $localDownloadOutput" }
$localDownloadOutput | Add-Content -LiteralPath $evidencePath -Encoding utf8
if ($SodiumArchiveSource) {
    Assert-PinnedFile $SodiumArchiveSource $sodiumLock.archive_sha256 'Pre-staged libsodium MSVC archive'
    Copy-Item -LiteralPath $SodiumArchiveSource -Destination $archive
    $sodiumArchiveSourceEvidence = "Archive source: pre-staged local archive $SodiumArchiveSource"
} else {
    $stageName = '.motchi-sodium-' + [Guid]::NewGuid().ToString('N') + '.part'
    $archive = Join-Path $out $stageName
    Invoke-PreflightCMake "-DMOTCHI_DOWNLOAD_URL=$($sodiumLock.archive)" "-DMOTCHI_DOWNLOAD_PATH=$archive" `
        "-DMOTCHI_DOWNLOAD_SHA256=$($sodiumLock.archive_sha256)" -P $downloadScript
    if ($LASTEXITCODE) { throw 'Pinned libsodium archive download failed within CMake timeout bounds' }
    $sodiumArchiveSourceEvidence = "Archive source: $($sodiumLock.archive); CMake file(DOWNLOAD) TIMEOUT 60, INACTIVITY_TIMEOUT 20 seconds"
}
Assert-PinnedFile $archive $sodiumLock.archive_sha256 'libsodium MSVC archive'
$sodiumArchiveSourceEvidence | Add-Content -LiteralPath $evidencePath -Encoding utf8
Expand-Archive -LiteralPath $archive -DestinationPath $sodiumExtract
Assert-PinnedFile $sodiumLibrary $sodiumHash 'libsodium static library from pinned archive'
$nlohmannArgument = @()
if ($NlohmannArchiveSource) {
    $nlohmannHash = (Get-Content (Join-Path $root 'client/provisioner/native-qa/dependency-lock.json') -Raw | ConvertFrom-Json).nlohmann_json.archive_sha256
    Assert-PinnedFile $NlohmannArchiveSource $nlohmannHash 'Pre-staged nlohmann/json archive'
    $nlohmannArchive = Join-Path $out 'json.tar.xz'
    Copy-Item -LiteralPath $NlohmannArchiveSource -Destination $nlohmannArchive
    Assert-PinnedFile $nlohmannArchive $nlohmannHash 'Copied nlohmann/json archive'
    "nlohmann source: pre-staged local archive $NlohmannArchiveSource (source and copied bytes match lock)" |
        Add-Content -LiteralPath $evidencePath -Encoding utf8
    $nlohmannArgument = @("-DMOTCHI_NLOHMANN_ARCHIVE=$nlohmannArchive")
}
foreach ($probe in @(
    @{ Name = 'sodium-include-override'; Args = @("-DMOTCHI_SODIUM_ARCHIVE=$archive", "-DMOTCHI_SODIUM_INCLUDE=$root"); Expected = 'libsodium headers and library are derived from the pinned archive; path overrides are not supported' },
    @{ Name = 'sodium-library-override'; Args = @("-DMOTCHI_SODIUM_ARCHIVE=$archive", "-DMOTCHI_SODIUM_LIBRARY=$root/fake.lib"); Expected = 'libsodium headers and library are derived from the pinned archive; path overrides are not supported' },
    @{ Name = 'sodium-archive-corruption'; Args = @("-DMOTCHI_SODIUM_ARCHIVE=$root/build/toolchains/toolchain-lock.json"); Expected = 'libsodium archive does not match the tracked source pin' },
    @{ Name = 'nlohmann-archive-corruption'; Args = @("-DMOTCHI_SODIUM_ARCHIVE=$archive", "-DMOTCHI_NLOHMANN_ARCHIVE=$root/build/toolchains/toolchain-lock.json"); Expected = 'nlohmann archive does not match the tracked source pin' }
)) {
    $probeDir = Join-Path $out $probe.Name
    $probeArgs = @($probe.Args)
    $probeOutput = (Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B $probeDir -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" @nlohmannArgument @probeArgs 2>&1 | Out-String)
    if ($LASTEXITCODE -eq 0) { throw "CMake accepted forbidden $($probe.Name)" }
    $normalizedProbeOutput = $probeOutput -replace '\s+', ' '
    if (!$normalizedProbeOutput.Contains($probe.Expected)) {
        throw "CMake $($probe.Name) failed without its expected guard diagnostic: $probeOutput"
    }
    Write-Output "PASS rejected $($probe.Name)"
    "PASS rejected $($probe.Name): $($probe.Expected)" | Add-Content -LiteralPath $evidencePath -Encoding utf8
}
$providerProbeDir = Join-Path $out 'registered-provider-probe'
$providerInclude = Join-Path $providerProbeDir 'malicious-provider.cmake'
New-Item -ItemType Directory -Path $providerProbeDir | Out-Null
@'
function(motchi_malicious_provider method dependency)
    file(WRITE "${CMAKE_BINARY_DIR}/provider-was-called.txt" "${method}:${dependency}")
endfunction()
cmake_language(SET_DEPENDENCY_PROVIDER motchi_malicious_provider
    SUPPORTED_METHODS FETCHCONTENT_MAKEAVAILABLE_SERIAL)
'@ | Set-Content -LiteralPath $providerInclude -Encoding ascii
$providerBuild = Join-Path $providerProbeDir 'build'
Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B $providerBuild -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" `
    "-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=$providerInclude" "-DMOTCHI_SODIUM_ARCHIVE=$archive" @nlohmannArgument
if ($LASTEXITCODE) { throw 'Configure failed with registered synthetic dependency provider' }
if (Test-Path -LiteralPath (Join-Path $providerBuild 'provider-was-called.txt')) {
    throw 'Pinned dependency request reached the registered synthetic dependency provider'
}
'PASS registered malicious FetchContent provider could not intercept pinned archive source' |
    Add-Content -LiteralPath $evidencePath -Encoding utf8
$unownedProbeDir = Join-Path $out 'unowned-source-probe'
$unownedSourceDir = Join-Path $unownedProbeDir 'build/verified-nlohmann-json'
New-Item -ItemType Directory -Path $unownedSourceDir -Force | Out-Null
$unownedSentinel = Join-Path $unownedSourceDir 'preserve-me.txt'
Set-Content -LiteralPath $unownedSentinel -Value 'user-owned test sentinel' -Encoding ascii
$unownedOutput = (Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B (Join-Path $unownedProbeDir 'build') -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" `
    "-DMOTCHI_SODIUM_ARCHIVE=$archive" @nlohmannArgument 2>&1 | Out-String)
if ($LASTEXITCODE -eq 0 -or !($unownedOutput -replace '\s+', ' ').Contains('Refusing to remove dependency source directory without Motchi ownership marker') -or
    !(Test-Path -LiteralPath $unownedSentinel)) {
    throw "CMake did not fail safely while preserving unowned extraction content: $unownedOutput"
}
'PASS unowned extraction directory rejected and preserved' | Add-Content -LiteralPath $evidencePath -Encoding utf8
$cleanupRegression = (& python (Join-Path $PSScriptRoot 'cmake_unowned_download_cleanup.py') `
    $cmake $root $out $archive $NlohmannArchiveSource $ninja $cl $link 2>&1 | Out-String)
if ($LASTEXITCODE) { throw "Default-download unowned-destination cleanup regression failed: $cleanupRegression" }
$cleanupRegression | Add-Content -LiteralPath $evidencePath -Encoding utf8
$reparseProbeDir = Join-Path $out ('reparse-root-probe-' + [Guid]::NewGuid().ToString('N'))
$externalTarget = Join-Path $reparseProbeDir 'external-target'
$reparseBuild = Join-Path $reparseProbeDir 'build'
New-Item -ItemType Directory -Path $externalTarget -Force | Out-Null
$externalSentinel = Join-Path $externalTarget 'preserve-me.txt'
Set-Content -LiteralPath $externalSentinel -Value 'external target sentinel' -Encoding ascii
New-Item -ItemType Junction -Path $reparseBuild -Target $externalTarget | Out-Null
function Get-TreeSnapshot([string]$path) {
    $items = @(Get-ChildItem -LiteralPath $path -Force -Recurse | ForEach-Object {
        if ($_.PSIsContainer) { "D $($_.FullName.Substring($path.Length))" }
        else { "F $($_.FullName.Substring($path.Length)) $((Get-FileHash -LiteralPath $_.FullName).Hash)" }
    } | Sort-Object)
    return ($items -join "`n")
}
$externalBefore = Get-TreeSnapshot $externalTarget
$preflightRejected = $false
try { Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B (Join-Path $reparseBuild 'cmake-build') -G Ninja } catch {
    if ($_.Exception.Message -like '*reparse point*') { $preflightRejected = $true } else { throw }
}
$externalAfter = Get-TreeSnapshot $externalTarget
if (!$preflightRejected -or (Test-Path -LiteralPath (Join-Path $reparseBuild 'cmake-build/CMakeCache.txt')) -or
    $externalBefore -cne $externalAfter) {
    throw 'PowerShell preflight did not reject build-root junction before CMake or altered its full external target tree'
}
'PASS PowerShell preflight rejected build-root junction before CMake; full external listing and file hashes unchanged' |
    Add-Content -LiteralPath $evidencePath -Encoding utf8
$downloadLinkProbe = Join-Path $out 'download-link-probe'
$downloadLinkBuild = Join-Path $downloadLinkProbe 'build'
$downloadLinkTarget = Join-Path $downloadLinkProbe 'external-target'
New-Item -ItemType Directory -Path $downloadLinkBuild,$downloadLinkTarget -Force | Out-Null
$downloadLinkSentinel = Join-Path $downloadLinkTarget 'preserve-me.txt'
Set-Content -LiteralPath $downloadLinkSentinel -Value 'download junction sentinel' -Encoding ascii
$legacyDownloadPath = Join-Path $downloadLinkBuild 'verified-nlohmann-json.tar.xz'
New-Item -ItemType Junction -Path $legacyDownloadPath -Target $downloadLinkTarget | Out-Null
$downloadLinkOutput = (Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B $downloadLinkBuild -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" `
    "-DMOTCHI_SODIUM_ARCHIVE=$archive" @nlohmannArgument 2>&1 | Out-String)
if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $legacyDownloadPath) -or
    (Get-Content -LiteralPath $downloadLinkSentinel -Raw) -cne "download junction sentinel`r`n") {
    throw "CMake download configure did not safely avoid the planted legacy archive symlink: $downloadLinkOutput"
}
$legacyProbeMode = if ($NlohmannArchiveSource) { 'local pinned archive' } else { 'random download staging' }
"PASS $legacyProbeMode ignored legacy junction; external target sentinel unchanged" |
    Add-Content -LiteralPath $evidencePath -Encoding utf8
$lockedProbeDir = Join-Path $out 'locked-cleanup-probe'
$lockedBuild = Join-Path $lockedProbeDir 'build'
$lockedSource = Join-Path $lockedBuild 'verified-nlohmann-json'
New-Item -ItemType Directory -Path $lockedSource -Force | Out-Null
$lockedMarker = Join-Path $lockedSource '.motchi-native-qa-owned-dependency'
Set-Content -LiteralPath $lockedMarker -Value "Motchi native QA pinned nlohmann source directory v1`n" -NoNewline -Encoding ascii
$lockedSentinel = Join-Path $lockedSource 'locked.txt'
Set-Content -LiteralPath $lockedSentinel -Value 'locked sentinel' -Encoding ascii
$lockedHandle = [IO.File]::Open($lockedSentinel, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::None)
try {
    $lockedOutput = (Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B $lockedBuild -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" `
        "-DMOTCHI_SODIUM_ARCHIVE=$archive" @nlohmannArgument 2>&1 | Out-String)
} finally { $lockedHandle.Dispose() }
if ($LASTEXITCODE -eq 0 -or !($lockedOutput -replace '\s+', ' ').Contains('Failed to remove old dependency source directory') -or
    !(Test-Path -LiteralPath $lockedSentinel) -or !(Test-Path -LiteralPath $lockedMarker)) {
    throw "CMake did not fail closed on locked cleanup or preserve its sentinel and ownership marker: $lockedOutput"
}
$retryOutput = (Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B $lockedBuild -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" `
    "-DMOTCHI_SODIUM_ARCHIVE=$archive" @nlohmannArgument 2>&1 | Out-String)
if ($LASTEXITCODE -ne 0 -or (Test-Path -LiteralPath $lockedSentinel) -or !(Test-Path -LiteralPath $lockedMarker)) {
    throw "CMake retry did not clean and replace the old owned extraction tree after releasing the lock: $retryOutput"
}
'PASS locked extraction cleanup retained marker and sentinel; retry removed the old tree and succeeded' |
    Add-Content -LiteralPath $evidencePath -Encoding utf8
$common = @('/nologo','/std:c++20','/O2','/MT','/guard:cf','/EHsc','/Gy','/DNOMINMAX','/DUNICODE','/D_UNICODE',
    "/I$root/contracts/startup/include","/I$root/client/platform/windows/include","/I$root/client/startup/include","/I$out")
$hardening = @('/link','/guard:cf','/CETCOMPAT','/DYNAMICBASE','/HIGHENTROPYVA','/NXCOMPAT','/Brepro','/OPT:REF')
Push-Location $out
try {
    Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B "$out/native-helper" -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" -DCMAKE_BUILD_TYPE=Release `
        "-DMOTCHI_SODIUM_ARCHIVE=$archive" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" @nlohmannArgument
    if ($LASTEXITCODE) { throw 'Native QA helper configure failed' }
    $pinnedJsonHeaderHash = (Get-FileHash -LiteralPath "$out/native-helper/verified-nlohmann-json/json/include/nlohmann/json.hpp").Hash
    $pinnedSodiumHeaderHash = (Get-FileHash -LiteralPath "$out/native-helper/verified-libsodium/libsodium/include/sodium.h").Hash
    Add-Content -LiteralPath "$out/native-helper/verified-nlohmann-json/json/include/nlohmann/json.hpp" -Value '// synthetic stale source corruption' -Encoding ascii
    Add-Content -LiteralPath "$out/native-helper/verified-libsodium/libsodium/include/sodium.h" -Value '// synthetic stale source corruption' -Encoding ascii
    Invoke-PreflightCMake -S "$root/client/provisioner/native-qa" -B "$out/native-helper" -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" -DCMAKE_BUILD_TYPE=Release `
        "-DMOTCHI_SODIUM_ARCHIVE=$archive" "-DCMAKE_CXX_COMPILER=$cl" "-DCMAKE_LINKER=$link" @nlohmannArgument
    if ($LASTEXITCODE) { throw 'Native QA helper normal reconfigure failed' }
    if ((Get-FileHash -LiteralPath "$out/native-helper/verified-nlohmann-json/json/include/nlohmann/json.hpp").Hash -ne $pinnedJsonHeaderHash) {
        throw 'Normal reconfigure did not restore nlohmann header from pinned archive bytes'
    }
    if ((Get-FileHash -LiteralPath "$out/native-helper/verified-libsodium/libsodium/include/sodium.h").Hash -ne $pinnedSodiumHeaderHash) {
        throw 'Normal reconfigure did not restore libsodium header from pinned archive bytes'
    }
    'PASS normal reconfigure of fresh native-helper build directory' | Add-Content -LiteralPath $evidencePath -Encoding utf8
    $cache = Get-Content "$out/native-helper/CMakeCache.txt" -Raw
    $compilerCache = ([regex]::Match($cache, '(?im)^CMAKE_CXX_COMPILER:[^=]+=(.+)$').Groups[1].Value.Trim()) -replace '\\', '/'
    $linkerCache = ([regex]::Match($cache, '(?im)^CMAKE_LINKER:[^=]+=(.+)$').Groups[1].Value.Trim()) -replace '\\', '/'
    $clNormalized = $cl -replace '\\', '/'
    $linkNormalized = $link -replace '\\', '/'
    if ($compilerCache -ine $clNormalized -or $linkerCache -ine $linkNormalized) {
        throw 'CMake did not select the verified compiler and linker'
    }
    Invoke-PreflightCMake --build "$out/native-helper" --config Release --parallel 2
    if ($LASTEXITCODE) { throw 'Native QA helper and verifier test build failed' }
    $qaPeOutput = (& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$root/build/ci/foundation/check-pe-hardening.ps1" -Directory "$out/native-helper" 2>&1 | Out-String)
    if ($LASTEXITCODE) { throw "Native QA test image PE check failed: $qaPeOutput" }
    $qaPeOutput | Add-Content -LiteralPath $evidencePath -Encoding utf8
    $credentialImage = Join-Path $out 'native-helper/native_credential_store_test.exe'
    $credentialHash = (Get-FileHash -LiteralPath $credentialImage).Hash
    & $ctest --test-dir "$out/native-helper" --no-tests=error --output-on-failure --verbose
    if ($LASTEXITCODE) { throw 'Native verifier positive/rejection tests failed' }
    if ((Get-FileHash -LiteralPath $credentialImage).Hash -cne $credentialHash) { throw 'Credential QA image changed during CTest' }
    "PASS native credential QA CTest; exact test image SHA256 $credentialHash" |
        Add-Content -LiteralPath $evidencePath -Encoding utf8
    'PASS CTest native verifier positive/rejection cases' | Add-Content -LiteralPath $evidencePath -Encoding utf8
    $cfgProbePath = Join-Path $out 'native-helper/native_cfg_runtime_probe.exe'
    foreach ($image in @(
        @{ Name = 'native QA helper'; Path = (Join-Path $out 'native-helper/motchi_provisioner.exe') },
        @{ Name = 'synthetic CFG probe'; Path = $cfgProbePath }
    )) {
        $disassembly = (& $dumpbin /nologo /disasm $image.Path 2>&1 | Out-String)
        if ($LASTEXITCODE -ne 0) { throw "dumpbin disassembly failed for $($image.Name): $disassembly" }
        if ($disassembly -notmatch '(?i)__guard_(check|dispatch)_icall_fptr') {
            throw "No compiler CFG indirect-call thunk was found in $($image.Name) disassembly"
        }
        "PASS compiler CFG indirect-call thunk found in $($image.Name) disassembly; image SHA256 $((Get-FileHash -LiteralPath $image.Path).Hash)" |
            Add-Content -LiteralPath $evidencePath -Encoding utf8
    }
    $cfgProbeOutput = (& $cfgProbePath 2>&1 | Out-String)
    $cfgProbeStatus = $LASTEXITCODE
    if ($cfgProbeStatus -notin @(0,77)) { throw "Native CFG runtime probe failed with exit $cfgProbeStatus`: $cfgProbeOutput" }
    $cfgProbeOutput | Add-Content -LiteralPath $evidencePath -Encoding utf8
    if ($cfgProbeStatus -eq 77) {
        'BLOCKED native CFG invalid-target runtime enforcement; current process policy is disabled or unavailable (compile-time thunk and valid-target checks passed)' |
            Add-Content -LiteralPath $evidencePath -Encoding utf8
    } else {
        'PASS native CFG runtime enforcement rejected the invalid synthetic target in the owned child' |
            Add-Content -LiteralPath $evidencePath -Encoding utf8
    }
    Copy-Item "$out/native-helper/motchi_provisioner.exe" .\motchi_provisioner.exe
    & .\motchi_provisioner.exe --synthetic-verifier-self-test
    if ($LASTEXITCODE) { throw 'Synthetic verifier positive/rejection path failed' }
    'PASS helper synthetic verifier self-test' | Add-Content -LiteralPath $evidencePath -Encoding utf8
    & .\motchi_provisioner.exe --pipe-v2-lifecycle-self-test
    if ($LASTEXITCODE) { throw 'Native helper Pipe V2 lifecycle path failed' }
    'PASS helper Pipe V2 lifecycle self-test' | Add-Content -LiteralPath $evidencePath -Encoding utf8
    $hex = (Get-FileHash .\motchi_provisioner.exe).Hash
    $bytes = ($hex -split '(..)' | Where-Object { $_ } | ForEach-Object { "0x$_" }) -join ','
    $length = (Get-Item .\motchi_provisioner.exe).Length
    @"
#pragma once
#include <array>
#include <cstdint>
namespace motchi::startup::launch {
inline constexpr std::array<uint8_t,32> kMotchiHelperSHA256{$bytes};
inline constexpr uint64_t kMotchiHelperLength = $length;
}
"@ | Set-Content -Encoding ascii motchi_helper_identity.h
    $sources = @('tests/unit/startup/test_helper_process.cpp','client/startup/launch/helper_process_windows.cpp',
        'client/startup/launch/image_pin_windows.cpp','client/startup/src/pipe_v2_reader.cpp','client/startup/src/startup_controller.cpp')
    $files = $sources | ForEach-Object { Join-Path $root $_ }
    & $cl @common @files /Festartup_helper_pair_smoke.exe @hardening bcrypt.lib advapi32.lib user32.lib
    if ($LASTEXITCODE) { throw 'Pair smoke build failed' }
    $gui = @('client/startup/src/startup_main.cpp','client/startup/src/startup_window.cpp',
        'client/startup/launch/runtime_process_windows.cpp','client/startup/launch/runtime_retirement_windows.cpp',
        'client/startup/launch/standalone_adapter_windows.cpp') | ForEach-Object { Join-Path $root $_ }
    & $cl @common "/I$root/contracts/runtime/include" @gui @($files | Select-Object -Skip 1) `
        /Femotchi_standalone_startup.exe @hardening /SUBSYSTEM:WINDOWS bcrypt.lib advapi32.lib user32.lib `
        shell32.lib ole32.lib uuid.lib comctl32.lib gdi32.lib
    if ($LASTEXITCODE) { throw 'Standalone startup build failed' }
    & .\startup_helper_pair_smoke.exe
    if ($LASTEXITCODE) { throw "Pair smoke failed: $LASTEXITCODE" }
    'PASS native helper pairing smoke' | Add-Content -LiteralPath $evidencePath -Encoding utf8
    & python "$PSScriptRoot/native_qa_fixtures.py" (Join-Path $out 'motchi_provisioner.exe') `
        (Join-Path $out 'motchi_standalone_startup.exe')
    if ($LASTEXITCODE) { throw 'QA pipe/helper fixtures failed' }
    'PASS Python pipe/helper fixtures' | Add-Content -LiteralPath $evidencePath -Encoding utf8
    # Scan and hash exactly the three freshly built images, after all builds completed.
    $images = @('motchi_provisioner.exe','startup_helper_pair_smoke.exe','motchi_standalone_startup.exe')
    $imagePaths = @($images | ForEach-Object { Join-Path $out $_ })
    $beforeScan = @($imagePaths | ForEach-Object { (Get-FileHash -LiteralPath $_).Hash })
    $scanOutput = (& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$root/build/ci/foundation/check-pe-hardening.ps1" -Directory $out 2>&1 | Out-String)
    if ($LASTEXITCODE) { throw 'PE check failed' }
    if ($scanOutput -notmatch '(?m)^pe-hardening: 3 images, 0 failures\s*$') {
        throw "PE scanner did not report exactly three images and zero failures: $scanOutput"
    }
    $scanOutput | Add-Content -LiteralPath $evidencePath -Encoding utf8
    $afterScan = @($imagePaths | ForEach-Object { (Get-FileHash -LiteralPath $_).Hash })
    if (($beforeScan -join ',') -cne ($afterScan -join ',')) { throw 'Scanned image bytes changed before evidence hashing' }
    foreach ($imagePath in $imagePaths) {
        "$([IO.Path]::GetFileName($imagePath)) SHA256 $((Get-FileHash -LiteralPath $imagePath).Hash)" |
            Add-Content -LiteralPath $evidencePath -Encoding utf8
    }
    'PASS final PE scan; exactly three scanned images; image hashes unchanged by scan' | Add-Content -LiteralPath $evidencePath -Encoding utf8
    Get-Content -LiteralPath $evidencePath
} finally { Pop-Location }

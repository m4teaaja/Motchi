param()
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../..").Path
$out = Join-Path $root 'out/s06'
$tools = Join-Path (Split-Path $root) 'standalone-s09/out'
$sodium = Join-Path $tools 's09-libsodium-1.0.22/libsodium-1.0.22'
$sodiumInclude = Join-Path $sodium 'src/libsodium/include'
$sodiumLibrary = Join-Path $sodium 'bin/x64/Release/v143/static/libsodium.lib'
$sodiumHash = '44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9'
$vs = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/2022/BuildTools'
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ctest = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe'
$ninja = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$toolLock = Get-Content (Join-Path $root 'build/toolchains/toolchain-lock.json') -Raw | ConvertFrom-Json
function Assert-PinnedFile([string]$path, [string]$digest, [string]$name) {
    if (!(Test-Path $path)) { throw "$name is unavailable" }
    if ((Get-FileHash -LiteralPath $path).Hash.ToLowerInvariant() -ne $digest.ToLowerInvariant()) {
        throw "$name does not match the repository toolchain lock"
    }
}
Assert-PinnedFile $cmake $toolLock.tools.cmake.cmake_exe_sha256 'CMake'
Assert-PinnedFile $ninja $toolLock.tools.ninja.ninja_exe_sha256 'Ninja'
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$link = (Get-Command link.exe -ErrorAction Stop).Source
Assert-PinnedFile $cl $toolLock.tools.msvc.cl_x64_sha256 'MSVC compiler'
Assert-PinnedFile $link $toolLock.tools.msvc.link_x64_sha256 'MSVC linker'
if ($env:WindowsSDKVersion.TrimEnd('\') -ne $toolLock.tools.windows_sdk.version) {
    throw 'Windows SDK version does not match the repository toolchain lock'
}
New-Item -ItemType Directory -Force $out | Out-Null
Push-Location $out
try {
    if (!(Test-Path $sodiumInclude) -or !(Test-Path $sodiumLibrary)) { throw 'Pinned libsodium 1.0.22 dependency is unavailable' }
    if ((Get-FileHash $sodiumLibrary).Hash.ToLowerInvariant() -ne $sodiumHash) { throw 'Pinned libsodium digest mismatch' }
    $common = @('/nologo','/std:c++20','/O2','/MT','/guard:cf','/EHsc','/Gy','/DNOMINMAX','/DUNICODE','/D_UNICODE',
        "/I$root/contracts/startup/include","/I$root/client/platform/windows/include","/I$root/client/startup/include","/I$out")
    $hardening = @('/link','/guard:cf','/CETCOMPAT','/DYNAMICBASE','/HIGHENTROPYVA','/NXCOMPAT','/Brepro','/OPT:REF')
    & $cmake -S "$root/client/provisioner/native-qa" -B "$out/native-helper" -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" -DCMAKE_BUILD_TYPE=Release `
        "-DMOTCHI_SODIUM_INCLUDE=$sodiumInclude" "-DMOTCHI_SODIUM_LIBRARY=$sodiumLibrary" `
        "-DMOTCHI_SODIUM_LIB_SHA256=$sodiumHash"
    if ($LASTEXITCODE) { throw 'Native QA helper configure failed' }
    & $cmake --build "$out/native-helper" --config Release --parallel 2
    if ($LASTEXITCODE) { throw 'Native QA helper build failed' }
    & $cmake --build "$out/native-helper" --target native_handoff_verifier_test --config Release --parallel 2
    if ($LASTEXITCODE) { throw 'Native verifier test build failed' }
    & $ctest --test-dir "$out/native-helper" --output-on-failure --verbose
    if ($LASTEXITCODE) { throw 'Native verifier positive/rejection tests failed' }
    Copy-Item "$out/native-helper/motchi_provisioner.exe" .\motchi_provisioner.exe -Force
    if ($LASTEXITCODE) { throw 'Helper build failed' }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$root/build/ci/foundation/check-pe-hardening.ps1" -Directory $out
    if ($LASTEXITCODE) { throw 'PE check failed' }
    & .\motchi_provisioner.exe --synthetic-verifier-self-test
    if ($LASTEXITCODE) { throw 'Synthetic verifier positive/rejection path failed' }
    $hex = (Get-FileHash motchi_provisioner.exe).Hash
    $bytes = ($hex -split '(..)' | Where-Object { $_ } | ForEach-Object { "0x$_" }) -join ','
    $length = (Get-Item motchi_provisioner.exe).Length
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
    & cl @common @files /Festartup_helper_pair_smoke.exe @hardening bcrypt.lib advapi32.lib user32.lib
    if ($LASTEXITCODE) { throw 'Pair smoke build failed' }
    & .\startup_helper_pair_smoke.exe
    if ($LASTEXITCODE) { throw "Pair smoke failed: $LASTEXITCODE" }
    $gui = @('client/startup/src/startup_main.cpp','client/startup/src/startup_window.cpp',
        'client/startup/launch/runtime_process_windows.cpp','client/startup/launch/runtime_retirement_windows.cpp',
        'client/startup/launch/standalone_adapter_windows.cpp') | ForEach-Object { Join-Path $root $_ }
    & cl @common "/I$root/contracts/runtime/include" @gui @($files | Select-Object -Skip 1) /Femotchi_standalone_startup.exe @hardening /SUBSYSTEM:WINDOWS bcrypt.lib advapi32.lib user32.lib shell32.lib ole32.lib uuid.lib comctl32.lib gdi32.lib
    if ($LASTEXITCODE) { throw 'Standalone startup build failed' }
    & python "$PSScriptRoot/native_qa_fixtures.py"
    if ($LASTEXITCODE) { throw 'QA fixture failed' }
    Get-FileHash motchi_provisioner.exe,startup_helper_pair_smoke.exe,motchi_standalone_startup.exe
} finally { Pop-Location }

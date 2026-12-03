param()
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../..").Path
$out = Join-Path $root 'out/s06'
New-Item -ItemType Directory -Force $out | Out-Null
Push-Location $out
try {
    $common = @('/nologo','/std:c++20','/O2','/MT','/guard:cf','/EHsc','/Gy','/DNOMINMAX','/DUNICODE','/D_UNICODE',
        "/I$root/contracts/startup/include","/I$root/client/platform/windows/include","/I$root/client/startup/include","/I$out")
    $hardening = @('/link','/guard:cf','/CETCOMPAT','/DYNAMICBASE','/HIGHENTROPYVA','/NXCOMPAT','/Brepro','/OPT:REF')
    & cl @common /W4 /WX "$root/client/provisioner/native-qa/unenrolled_qa_helper.cpp" /Femotchi_provisioner.exe @hardening
    if ($LASTEXITCODE) { throw 'Helper build failed' }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$root/build/ci/foundation/check-pe-hardening.ps1" -Directory $out
    if ($LASTEXITCODE) { throw 'PE check failed' }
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

# Run in the pinned MSVC x64 environment.
param([string]$CaptureExecutable)

$ErrorActionPreference = 'Stop'

function Stop-Blocked([string]$Reason) {
    [Console]::Error.WriteLine("BLOCKED: $Reason")
    exit 3
}

function Assert-NativeResult([int]$Code, [string]$Step) {
    if ($Code -eq 3) { Stop-Blocked "$Step reported a missing prerequisite" }
    if ($Code -ne 0) { throw "$Step failed (exit $Code)" }
}

function New-OutputDirectory([string]$Path) {
    $directory = [IO.Directory]::CreateDirectory($Path)
    if ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Output directory must be local to the worktree: $Path"
    }
    return $directory.FullName
}

function Compare-Captures([string]$Replay, [string]$Product) {
    $expectedBytes = 854 * 480 * 4
    $replayHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $Replay).Hash.ToLowerInvariant()
    $productHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $Product).Hash.ToLowerInvariant()
    $hashes = "A replay SHA-256 $replayHash; product SHA-256 $productHash"
    $replaySize = (Get-Item -LiteralPath $Replay).Length
    $productSize = (Get-Item -LiteralPath $Product).Length
    if ($replaySize -ne $expectedBytes -or $productSize -ne $expectedBytes) {
        throw "Expected two 854x480 BGRA8 buffers ($expectedBytes bytes), got $replaySize and $productSize. $hashes"
    }

    $replayPixels = [IO.File]::ReadAllBytes($Replay)
    $productPixels = [IO.File]::ReadAllBytes($Product)
    for ($offset = 0; $offset -lt $expectedBytes; ++$offset) {
        if ($replayPixels[$offset] -ne $productPixels[$offset]) {
            throw "ClickGUI WARP pixel parity failed at byte $offset. $hashes"
        }
    }
    Write-Host "PASS: ClickGUI WARP pixel parity, $expectedBytes bytes compared, zero excluded pixels. $hashes"
}

$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).ProviderPath
$out = Join-Path $root 'out'
$ref = $env:MOTCHI_REFERENCE_A
if (-not $ref) { $ref = Join-Path $out 'ref-a' }
if (-not (Test-Path -LiteralPath $ref -PathType Container -ErrorAction SilentlyContinue)) {
    Stop-Blocked 'Reference A is unavailable. Set MOTCHI_REFERENCE_A or supply a disposable out/ref-a copy.'
}
$ref = (Resolve-Path -LiteralPath $ref).ProviderPath
if ($CaptureExecutable) { $CaptureExecutable = (Resolve-Path -LiteralPath $CaptureExecutable).ProviderPath }

$lock = (Get-Content -Raw -LiteralPath "$root/build/toolchains/toolchain-lock.json" | ConvertFrom-Json).tools
$compiler = Get-Command cl.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
$linker = Get-Command link.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $compiler -or -not $linker -or
    (Get-FileHash -Algorithm SHA256 -LiteralPath $compiler.Source -ErrorAction SilentlyContinue).Hash -ne $lock.msvc.cl_x64_sha256 -or
    (Get-FileHash -Algorithm SHA256 -LiteralPath $linker.Source -ErrorAction SilentlyContinue).Hash -ne $lock.msvc.link_x64_sha256) {
    Stop-Blocked "Pinned MSVC x64 compiler and linker are required ($($lock.msvc.compiler_version))."
}

$sdk = $lock.windows_sdk.version
if (-not $env:WindowsSdkDir -or
    $env:WindowsSDKVersion -notmatch ('^' + [regex]::Escape($sdk) + '[\\/]?$') -or
    $env:WindowsSDKLibVersion -notmatch ('^' + [regex]::Escape($sdk) + '[\\/]?$') -or
    -not (Test-Path -LiteralPath (Join-Path $env:WindowsSdkDir "Include/$sdk/um/dwrite_2.h") -PathType Leaf -ErrorAction SilentlyContinue) -or
    -not (Test-Path -LiteralPath (Join-Path $env:WindowsSdkDir "Lib/$sdk/um/x64/dwrite.lib") -PathType Leaf -ErrorAction SilentlyContinue) -or
    -not $env:INCLUDE -or -not $env:LIB) {
    Stop-Blocked "The pinned Windows SDK x64 developer environment ($sdk) is required."
}

$out = New-OutputDirectory $out
$work = Join-Path $out ('s01-reference-' + [guid]::NewGuid().ToString('N'))
[void](New-OutputDirectory $work)
try {
    $sourceRoot = Join-Path $work 'reference'
    $buildFrom = @(
        'app/config_store', 'app/module_registry', 'app/persistence', 'app/setting',
        'core/color', 'core/json', 'core/log', 'core/thread', 'core/utf',
        'gfx/draw_list', 'gfx/text_system'
    )
    $headersOnly = @(
        'core/geometry.h', 'core/platform.h', 'gfx/composition_surface.h',
        'gfx/gpu_device.h', 'gfx/gpu_types.h', 'gfx/renderer.h'
    )
    $sources = @()
    $verified = foreach ($entry in Get-Content -LiteralPath "$PSScriptRoot/baseline/reference-inputs.sha256") {
        if ($entry -notmatch '^([a-f0-9]{64})  (native/src/([a-z0-9_/-]+\.[a-z]+))$') {
            throw "Invalid reference input digest entry: $entry"
        }
        $digest = $Matches[1]
        $name = $Matches[2]
        $relative = $Matches[3]
        $extension = [IO.Path]::GetExtension($relative)
        $stem = $relative.Substring(0, $relative.Length - $extension.Length)
        $inBuild = $relative -match '^(ui|clickgui)/' -or $stem -in $buildFrom
        $compile = $extension -eq '.cpp' -and $inBuild
        if (-not $compile -and -not ($extension -eq '.h' -and
            ($inBuild -or $relative -in $headersOnly))) { continue }

        $inputFile = Join-Path $ref $name
        if (-not (Test-Path -LiteralPath $inputFile -PathType Leaf -ErrorAction SilentlyContinue)) {
            Stop-Blocked "Reference A input unavailable: $name"
        }
        $copy = Join-Path $sourceRoot $relative
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($copy))
        try {
            [IO.File]::Copy($inputFile, $copy)
        } catch [UnauthorizedAccessException], [IO.FileNotFoundException], [IO.DirectoryNotFoundException] {
            Stop-Blocked "Could not copy Reference A input: $name"
        }
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $copy).Hash -ne $digest) {
            throw "Reference A input digest mismatch: $name"
        }
        if ($compile) { $sources += $copy }
        $entry
    }
    Write-Host "Verified $($verified.Count) reference A inputs."

    $geometry = Join-Path $PSScriptRoot 'geometry.cpp'
    $headers = Join-Path $work 'reference-headers.h'
    [IO.File]::WriteAllLines($headers, [string[]]@(
        '#include "clickgui/click_gui.h"',
        '#include "ui/widgets/color_picker.h"',
        '#include "ui/widgets/dropdown.h"',
        '#include "ui/widgets/setting_group.h"'
    ), [Text.UTF8Encoding]::new($false))
    $options = @('/nologo', '/std:c++20', '/EHsc', '/O2', '/MT', '/utf-8', '/DS01_REFERENCE_A',
                 '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/DUNICODE', '/D_UNICODE', '/D_WIN32_WINNT=0x0A00',
                 '/D_CRT_SECURE_NO_WARNINGS', "/I$sourceRoot")
    Push-Location $work
    try {
        & $compiler.Source @options "/FI$headers" /c $geometry
        if ($LASTEXITCODE -ne 0) { throw "Reference fixture compile failed (exit $LASTEXITCODE)" }
        & $compiler.Source @options geometry.obj @sources /Fe:geometry-a.exe /link dwrite.lib user32.lib shell32.lib ole32.lib
        if ($LASTEXITCODE -ne 0) { throw "Reference A compile failed (exit $LASTEXITCODE)" }
        & ./geometry-a.exe reference-a.txt reference-a.draws
        Assert-NativeResult $LASTEXITCODE 'Reference A capture'

        if ($CaptureExecutable) {
            & $CaptureExecutable --adapter warp --case capture --out $work --reference "$work/reference-a.draws"
            Assert-NativeResult $LASTEXITCODE 'WARP reference replay'
            & $CaptureExecutable --adapter warp --case capture --out $work
            Assert-NativeResult $LASTEXITCODE 'WARP product capture'
            Compare-Captures "$work/clickgui-reference-a-warp-854x480.bgra" "$work/clickgui-warp-854x480.bgra"
        } else {
            $output = New-OutputDirectory (Join-Path $out 's01-reference')
            foreach ($file in @('reference-a.txt', 'reference-a.draws')) {
                Copy-Item -LiteralPath "$work/$file" -Destination $output -Force
            }
            $lf = [string][char]10
            [IO.File]::WriteAllText((Join-Path $output 'verified-inputs.sha256'), ($verified -join $lf) + $lf,
                                   [Text.UTF8Encoding]::new($false))
        }
    } finally {
        Pop-Location
    }
} finally {
    $resolved = Get-Item -LiteralPath $work
    if ($resolved.Parent.FullName -eq $out -and
        $resolved.Name -match '^s01-reference-[0-9a-f]{32}$' -and
        -not ($resolved.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        Remove-Item -LiteralPath $resolved.FullName -Recurse -Force
    }
}

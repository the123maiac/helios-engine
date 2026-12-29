#Requires -Version 5.1
<#
.SYNOPSIS
    Configures and builds Helios Engine (editor + standalone runtime) using Ninja + MSVC + C++20.
.EXAMPLE
    .\engine\scripts\build.ps1
    .\engine\scripts\build.ps1 -Config Debug
    .\engine\scripts\build.ps1 -Target helios_runtime
    .\engine\scripts\build.ps1 -Clean -Config Release
    .\engine\scripts\build.ps1 -ShadersOnly
#>
param(
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')]
    [string]$Config = 'Release',
    [switch]$Clean,
    [switch]$Reconfigure,
    [switch]$ShadersOnly,
    [int]$Jobs = 0,
    [string]$Target = ''
)

$ErrorActionPreference = 'Stop'
$sw = [System.Diagnostics.Stopwatch]::StartNew()

$SetupScript = Join-Path $PSScriptRoot 'setup_env.ps1'
. $SetupScript -Quiet -Strict

$EngineDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$BuildDir = Join-Path $EngineDir "build\$Config"

foreach ($tool in @('cl.exe', 'cmake.exe', 'ninja.exe', 'glslc.exe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "Required tool '$tool' not found in PATH after running setup_env.ps1."
    }
}

if ($Clean -and (Test-Path -LiteralPath $BuildDir)) {
    Write-Host "[Helios Build] Cleaning $BuildDir ..."
    Remove-Item -LiteralPath $BuildDir -Recurse -Force
}

$needConfigure = $Reconfigure -or $Clean -or -not (Test-Path -LiteralPath (Join-Path $BuildDir 'build.ninja'))
if ($needConfigure) {
    Write-Host "[Helios Build] Configuring ($Config) with Ninja + MSVC + C++20 ..."
    $cmakeArgs = @(
        '-S', $EngineDir,
        '-B', $BuildDir,
        '-G', 'Ninja',
        "-DCMAKE_BUILD_TYPE=$Config",
        '-DCMAKE_CXX_STANDARD=20',
        '-DCMAKE_CXX_STANDARD_REQUIRED=ON',
        '-DCMAKE_C_COMPILER=cl',
        '-DCMAKE_CXX_COMPILER=cl',
        '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON'
    )
    # CMake 4.x requires policy minimum override for older FetchContent subprojects (< 3.5)
    $cmakeVerLine = (& cmake --version | Select-Object -First 1)
    if ($cmakeVerLine -match '(\d+)\.(\d+)' -and [int]$Matches[1] -ge 4) {
        $cmakeArgs += '-DCMAKE_POLICY_VERSION_MINIMUM=3.5'
    }

    & cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configure failed with exit code $LASTEXITCODE"
    }
}

if ($ShadersOnly) {
    $buildTargets = @('helios_shaders')
} elseif ([string]::IsNullOrWhiteSpace($Target)) {
    $buildTargets = @('helios_engine', 'helios_runtime')
} else {
    $buildTargets = @($Target -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
}

Write-Host ("[Helios Build] Building target(s) '{0}' ({1}) ..." -f ($buildTargets -join ', '), $Config)
$buildArgs = @('--build', $BuildDir, '--target') + $buildTargets
if ($Jobs -gt 0) {
    $buildArgs += @('-j', "$Jobs")
}

& cmake @buildArgs
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}

$sw.Stop()
$builtSummary = @()
if (-not $ShadersOnly) {
    foreach ($t in $buildTargets) {
        $exePath = Join-Path $BuildDir "$t.exe"
        if (Test-Path -LiteralPath $exePath) {
            $exeMB = [math]::Round((Get-Item -LiteralPath $exePath).Length / 1MB, 2)
            $builtSummary += "$exePath ($exeMB MB)"
        }
    }
}

if ($builtSummary.Count -gt 0) {
    Write-Host ("[Helios Build] SUCCESS in {0:N1}s -> {1}" -f $sw.Elapsed.TotalSeconds, ($builtSummary -join '; '))
} else {
    Write-Host ("[Helios Build] SUCCESS ({0}) in {1:N1}s" -f ($buildTargets -join ', '), $sw.Elapsed.TotalSeconds)
}

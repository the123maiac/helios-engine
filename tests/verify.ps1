#Requires -Version 5.1
<#
.SYNOPSIS
    Automated build, Vulkan validation, screenshot, performance, and disk verification
    suite for Helios Engine (default blank scene + --demo Temple Courtyard).
.EXAMPLE
    .\engine\tests\verify.ps1
    .\engine\tests\verify.ps1 -SkipBuild
#>
param(
    [switch]$SkipBuild,
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')]
    [string]$Config = 'Release'
)

$ErrorActionPreference = 'Stop'

$TestsDir = $PSScriptRoot
$EngineDir = (Resolve-Path (Join-Path $TestsDir '..')).Path
$ExePath = Join-Path $EngineDir "build\$Config\helios_engine.exe"
$BuildScript = Join-Path $EngineDir 'scripts\build.ps1'
$DiskScript = Join-Path $EngineDir 'scripts\check_disk.ps1'

$failures = [System.Collections.Generic.List[string]]::new()

if (-not $SkipBuild) {
    Write-Host "`n[Verify] 1/4 Building Helios Engine ($Config) + shaders..."
    & powershell -ExecutionPolicy Bypass -File $BuildScript -Config $Config | Tee-Object -FilePath (Join-Path $TestsDir 'build_release.log')
    if ($LASTEXITCODE -ne 0) {
        $failures.Add("Build failed with exit code $LASTEXITCODE")
    }
}

if (-not (Test-Path -LiteralPath $ExePath)) {
    throw "Executable not found at $ExePath"
}

Write-Host "`n[Verify] 2/4 Running Vulkan validation pass on default blank scene (20 frames)..."
Push-Location $EngineDir
try {
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $valLog = Join-Path $TestsDir 'run_validation.log'
    & $ExePath --validation --frames 20 --res 1280x720 --screenshot 'tests/out_val.png' 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath $valLog | Out-Null
    $valExit = $LASTEXITCODE
    $ErrorActionPreference = $prevEap

    if ($valExit -ne 0) {
        $failures.Add("Validation run exited with code $valExit")
    }
    $valErrors = Get-Content -LiteralPath $valLog | Where-Object {
        $_ -match '\[ERROR\] \[Vulkan\]' -and $_ -notmatch 'EOSOverlayVkLayer'
    }
    $valWarns = Get-Content -LiteralPath $valLog | Where-Object {
        $_ -match '\[WARN \] \[Vulkan\]'
    }
    Write-Host ("  Validation exit={0} | engine Vulkan errors={1} | warnings={2}" -f $valExit, @($valErrors).Count, @($valWarns).Count)
    if (@($valErrors).Count -gt 0) {
        $failures.Add("Vulkan validation reported $(@($valErrors).Count) error(s)")
        $valErrors | ForEach-Object { Write-Host "    ERROR: $_" }
    }

    Write-Host "`n[Verify] 3/4 Capturing visual & benchmark runs..."
    $runs = @(
        @{ Name = 'blank';      Args = @('--screenshot', 'tests/out_blank.png',      '--frames', '90',  '--res', '1920x1080') },
        @{ Name = 'blank_play'; Args = @('--screenshot', 'tests/out_blank_play.png', '--frames', '90',  '--play', '--res', '1280x720') },
        @{ Name = 'morning';    Args = @('--demo', '--screenshot', 'tests/out_morning.png',  '--frames', '120', '--res', '1920x1080') },
        @{ Name = 'sunset';     Args = @('--demo', '--screenshot', 'tests/out_sunset.png',   '--frames', '90',  '--time-of-day', '17.5', '--res', '1920x1080') },
        @{ Name = 'twilight';   Args = @('--demo', '--screenshot', 'tests/out_twilight.png', '--frames', '90',  '--time-of-day', '18.28', '--res', '1920x1080') },
        @{ Name = 'noon';       Args = @('--demo', '--screenshot', 'tests/out_noon.png',     '--frames', '90',  '--time-of-day', '12.5', '--res', '1920x1080') },
        @{ Name = 'closeup';    Args = @('--demo', '--screenshot', 'tests/out_closeup.png',  '--camera', '1.8,2.2,6.2,10.3,-1.1', '--frames', '90', '--res', '1920x1080') },
        @{ Name = 'play';       Args = @('--demo', '--screenshot', 'tests/out_play.png',     '--frames', '90',  '--play', '--res', '1280x720') }
    )

    foreach ($run in $runs) {
        $logFile = Join-Path $TestsDir ("run_{0}.log" -f $run.Name)
        $outPng = Join-Path $TestsDir ("out_{0}.png" -f $run.Name)
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        & $ExePath @($run.Args) 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath $logFile | Out-Null
        $runExit = $LASTEXITCODE
        $ErrorActionPreference = $prevEap
        if ($runExit -ne 0) {
            $failures.Add("Run '$($run.Name)' exited with code $runExit")
        }
        if (-not (Test-Path -LiteralPath $outPng) -or (Get-Item -LiteralPath $outPng).Length -lt 10240) {
            $failures.Add("Screenshot missing or empty: $outPng")
        }
        $fpsLine = Get-Content -LiteralPath $logFile | Where-Object { $_ -match 'Avg FPS:' } | Select-Object -First 1
        $gpuLine = Get-Content -LiteralPath $logFile | Where-Object { $_ -match 'Last Frame CPU:' } | Select-Object -First 1
        Write-Host ("  [{0,-10}] {1}" -f $run.Name, ($fpsLine -replace '^.*\[Benchmark\]\s*', ''))
        if ($gpuLine) {
            Write-Host ("               {0}" -f ($gpuLine -replace '^.*\[Benchmark\]\s*', ''))
        }
    }
} finally {
    Pop-Location
}

Write-Host "`n[Verify] 4/4 Checking storage budget (< 50 GB)..."
$diskLog = Join-Path $TestsDir 'disk_usage.log'
& powershell -ExecutionPolicy Bypass -File $DiskScript 2>&1 | Tee-Object -FilePath $diskLog | Out-Null
if ($LASTEXITCODE -ne 0) {
    $failures.Add("Disk usage check exceeded 50 GB budget or failed (exit $LASTEXITCODE)")
}
$grandLine = Get-Content -LiteralPath $diskLog | Where-Object { $_ -match 'Budget:' } | Select-Object -First 1
Write-Host ("  {0}" -f $grandLine)

if ($failures.Count -gt 0) {
    Write-Host "`n[Verify] FAILED ($($failures.Count) issue(s)):"
    $failures | ForEach-Object { Write-Host "  - $_" }
    exit 1
}

Write-Host "`n[Verify] ALL AUTOMATED CHECKS PASSED."
exit 0

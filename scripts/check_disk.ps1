#Requires -Version 5.1
<#
.SYNOPSIS
    Reports disk usage of Helios Engine (source, assets, build, third_party)
    plus the installed C++20/Vulkan toolchain against the 50 GB hard budget.
.EXAMPLE
    .\engine\scripts\check_disk.ps1
#>
param(
    [double]$BudgetGB = 50.0
)

$ErrorActionPreference = 'Stop'

function Get-FolderSizeBytes {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path) -or -not (Test-Path -LiteralPath $Path)) {
        return [int64]0
    }
    $sum = [int64]0
    try {
        $items = Get-ChildItem -LiteralPath $Path -Recurse -File -Force -ErrorAction SilentlyContinue
        foreach ($item in $items) {
            $sum += $item.Length
        }
    } catch {
        # Ignore unreadable protected subdirectories
    }
    return $sum
}

function Format-SizeRow {
    param([string]$Label, [int64]$Bytes, [string]$PathNote = '')
    $gb = $Bytes / 1GB
    $mb = $Bytes / 1MB
    if ($gb -ge 1.0) {
        $sizeStr = ('{0,8:N2} GB' -f $gb)
    } else {
        $sizeStr = ('{0,8:N1} MB' -f $mb)
    }
    [PSCustomObject]@{
        Component = $Label
        Size      = $sizeStr
        GB        = [math]::Round($gb, 4)
        Bytes     = $Bytes
        Path      = $PathNote
    }
}

$EngineDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

# Discover toolchain paths (non-strict)
$setupScript = Join-Path $PSScriptRoot 'setup_env.ps1'
if (Test-Path -LiteralPath $setupScript) {
    . $setupScript -Quiet
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = $null
if (Test-Path -LiteralPath $vswhere) {
    $vsPath = & $vswhere -latest -products * -property installationPath 2>$null | Select-Object -First 1
}
$winKitsPath = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
$vulkanPath = $env:VULKAN_SDK
if (-not $vulkanPath -and (Test-Path -LiteralPath 'C:\VulkanSDK')) {
    $firstSdk = Get-ChildItem -LiteralPath 'C:\VulkanSDK' -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending | Select-Object -First 1
    if ($firstSdk) { $vulkanPath = $firstSdk.FullName }
}

$cmakeRoot = $null
foreach ($cand in @((Join-Path $env:ProgramFiles 'CMake'), (Join-Path ${env:ProgramFiles(x86)} 'CMake'), (Join-Path $env:LOCALAPPDATA 'Programs\CMake'))) {
    if (Test-Path -LiteralPath (Join-Path $cand 'bin\cmake.exe')) { $cmakeRoot = $cand; break }
}
$cmakeExe = if ($cmakeRoot) { Join-Path $cmakeRoot 'bin\cmake.exe' } else { (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source }
if (-not $cmakeRoot -and $cmakeExe) { $cmakeRoot = Split-Path (Split-Path $cmakeExe -Parent) -Parent }

$ninjaRoot = $null
$wingetPkgs = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages'
if (Test-Path -LiteralPath $wingetPkgs) {
    $ninjaPkg = Get-ChildItem -LiteralPath $wingetPkgs -Filter 'Ninja-build.Ninja*' -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($ninjaPkg) { $ninjaRoot = $ninjaPkg.FullName }
}
if (-not $ninjaRoot) {
    $ninjaExe = (Get-Command ninja.exe -ErrorAction SilentlyContinue).Source
    if ($ninjaExe) { $ninjaRoot = Split-Path $ninjaExe -Parent }
}

# Avoid double-counting CMake/Ninja when bundled inside VS Build Tools
if ($vsPath -and $cmakeRoot -and $cmakeRoot.StartsWith($vsPath, [StringComparison]::OrdinalIgnoreCase)) { $cmakeRoot = $null }
if ($vsPath -and $ninjaRoot -and $ninjaRoot.StartsWith($vsPath, [StringComparison]::OrdinalIgnoreCase)) { $ninjaRoot = $null }

# Measure engine breakdown
$srcBytes       = Get-FolderSizeBytes (Join-Path $EngineDir 'src')
$assetsBytes    = Get-FolderSizeBytes (Join-Path $EngineDir 'assets')
$scriptsBytes   = Get-FolderSizeBytes (Join-Path $EngineDir 'scripts')
$testsBytes     = Get-FolderSizeBytes (Join-Path $EngineDir 'tests')
$thirdPartyDir  = Join-Path $EngineDir 'third_party'
$thirdBytes     = Get-FolderSizeBytes $thirdPartyDir
$buildDir       = Join-Path $EngineDir 'build'
$buildBytes     = Get-FolderSizeBytes $buildDir
$engineBytes    = Get-FolderSizeBytes $EngineDir
$engineOther    = [Math]::Max([int64]0, $engineBytes - ($srcBytes + $assetsBytes + $scriptsBytes + $testsBytes + $thirdBytes + $buildBytes))

# Measure toolchain breakdown
$vsBytes      = Get-FolderSizeBytes $vsPath
$winKitsBytes = Get-FolderSizeBytes $winKitsPath
$vulkanBytes  = Get-FolderSizeBytes $vulkanPath
$cmakeBytes   = Get-FolderSizeBytes $cmakeRoot
$ninjaBytes   = Get-FolderSizeBytes $ninjaRoot

$toolchainBytes = $vsBytes + $winKitsBytes + $vulkanBytes + $cmakeBytes + $ninjaBytes
$grandTotalBytes = $engineBytes + $toolchainBytes
$grandTotalGB = $grandTotalBytes / 1GB

$rows = @(
    (Format-SizeRow 'engine/src'         $srcBytes       (Join-Path $EngineDir 'src'))
    (Format-SizeRow 'engine/assets'      $assetsBytes    (Join-Path $EngineDir 'assets'))
    (Format-SizeRow 'engine/scripts'     $scriptsBytes   (Join-Path $EngineDir 'scripts'))
    (Format-SizeRow 'engine/tests'       $testsBytes     (Join-Path $EngineDir 'tests'))
    (Format-SizeRow 'engine/third_party' $thirdBytes     $thirdPartyDir)
    (Format-SizeRow 'engine/build'       $buildBytes     $buildDir)
    (Format-SizeRow 'engine/(other)'     $engineOther    $EngineDir)
    (Format-SizeRow 'ENGINE SUBTOTAL'    $engineBytes    '')
    (Format-SizeRow 'VS Build Tools'     $vsBytes        $(if ($vsPath) { $vsPath } else { '(not installed)' }))
    (Format-SizeRow 'Windows 10/11 SDK'  $winKitsBytes   $(if (Test-Path $winKitsPath) { $winKitsPath } else { '(not installed)' }))
    (Format-SizeRow 'Vulkan SDK'         $vulkanBytes    $(if ($vulkanPath) { $vulkanPath } else { '(not installed)' }))
    (Format-SizeRow 'CMake (standalone)' $cmakeBytes     $(if ($cmakeRoot) { $cmakeRoot } else { '(bundled in VS)' }))
    (Format-SizeRow 'Ninja (standalone)' $ninjaBytes     $(if ($ninjaRoot) { $ninjaRoot } else { '(bundled in VS)' }))
    (Format-SizeRow 'TOOLCHAIN SUBTOTAL' $toolchainBytes '')
    (Format-SizeRow 'GRAND TOTAL'        $grandTotalBytes '')
)

Write-Host ''
Write-Host '=== Helios Engine Disk Usage Report ==='
$rows | Select-Object Component, Size, Path | Format-Table -AutoSize

# Build/_deps breakdown if present
if (Test-Path -LiteralPath $buildDir) {
    $cfgs = Get-ChildItem -LiteralPath $buildDir -Directory -ErrorAction SilentlyContinue
    if ($cfgs) {
        Write-Host '--- Build Configuration Breakdown ---'
        foreach ($cfg in $cfgs) {
            $cfgBytes = Get-FolderSizeBytes $cfg.FullName
            $depsBytes = Get-FolderSizeBytes (Join-Path $cfg.FullName '_deps')
            Write-Host ('  {0,-16} total={1,8:N2} MB   (_deps={2,8:N2} MB)' -f $cfg.Name, ($cfgBytes / 1MB), ($depsBytes / 1MB))
        }
        Write-Host ''
    }
}

$freeC = (Get-PSDrive C).Free / 1GB
$headroom = $BudgetGB - $grandTotalGB
$pct = ($grandTotalGB / $BudgetGB) * 100.0
Write-Host ('Budget: {0:N2} GB  |  Used: {1:N2} GB ({2:N1}%)  |  Headroom: {3:N2} GB  |  C: Free: {4:N2} GB' -f $BudgetGB, $grandTotalGB, $pct, $headroom, $freeC)

if ($grandTotalGB -le $BudgetGB) {
    Write-Host '[PASS] Within storage budget.' -ForegroundColor Green
    exit 0
} else {
    Write-Host '[FAIL] Exceeds storage budget!' -ForegroundColor Red
    exit 1
}

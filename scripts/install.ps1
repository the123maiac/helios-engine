#Requires -Version 5.1
<#
.SYNOPSIS
    Installs missing Helios Engine build prerequisites on Windows using winget.
.DESCRIPTION
    Detects Visual Studio 2022 Build Tools (C++ workload), CMake, Ninja, the
    Vulkan SDK, and Python 3, then installs only what is missing. Safe to
    re-run; never modifies the repository. Does not require administrator
    rights unless winget prompts for elevation.
.EXAMPLE
    .\scripts\install.ps1 -DryRun
    .\scripts\install.ps1 -Yes
    .\scripts\install.ps1 -SkipBuildTools -DryRun
#>
param(
    [switch]$DryRun,
    [switch]$Yes,
    [switch]$SkipBuildTools,
    [switch]$SkipVulkan,
    [switch]$SkipPython,
    [switch]$NoVerify
)

$ErrorActionPreference = 'Stop'

function Write-Info {
    param([string]$Message)
    Write-Host "[Helios Install] $Message"
}

function Test-CommandAvailable {
    param([string]$Name)
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if (-not $cmd) { return $false }
    if ($cmd.Source -and $cmd.Source -like '*\WindowsApps\*') { return $false }
    return $true
}

function Test-VsBuildTools {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $path = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath 2>$null | Select-Object -First 1
        if ($path) { return $true }
    }
    foreach ($year in @('2022')) {
        foreach ($edition in @('BuildTools', 'Community', 'Professional', 'Enterprise')) {
            $vcvars = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\$year\$edition\VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path -LiteralPath $vcvars) { return $true }
        }
    }
    return $false
}

function Test-VulkanSdk {
    $candidates = @()
    if ($env:VULKAN_SDK) { $candidates += $env:VULKAN_SDK }
    foreach ($scope in @('Machine', 'User')) {
        $value = [System.Environment]::GetEnvironmentVariable('VULKAN_SDK', $scope)
        if ($value) { $candidates += $value }
    }
    foreach ($dir in $candidates) {
        if ($dir -and (Test-Path -LiteralPath (Join-Path $dir 'Include\vulkan\vulkan.h'))) { return $true }
    }
    $roots = @(
        'C:\VulkanSDK',
        (Join-Path $env:ProgramFiles 'VulkanSDK'),
        (Join-Path $env:LOCALAPPDATA 'VulkanSDK')
    )
    foreach ($root in $roots) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        $versions = Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue |
            Sort-Object {
                try { [version]($_.Name -replace '[^0-9.]', '') } catch { [version]'0.0.0.0' }
            } -Descending
        foreach ($v in $versions) {
            if (Test-Path -LiteralPath (Join-Path $v.FullName 'Include\vulkan\vulkan.h')) { return $true }
        }
    }
    return $false
}

function Test-PythonReady {
    if (Test-CommandAvailable 'python.exe') {
        $cmd = Get-Command 'python.exe' -ErrorAction SilentlyContinue
        if ($cmd) {
            try {
                & $cmd.Source --version *> $null
                if ($LASTEXITCODE -eq 0) { return $true }
            } catch { }
        }
    }
    $py = Get-Command 'py.exe' -ErrorAction SilentlyContinue
    if ($py -and $py.Source) {
        try {
            & $py.Source -3 --version *> $null
            if ($LASTEXITCODE -eq 0) { return $true }
        } catch { }
    }
    return $false
}

$items = @(
    @{
        Key = 'BuildTools'
        Label = 'Visual Studio 2022 Build Tools (C++ workload)'
        WingetId = 'Microsoft.VisualStudio.2022.BuildTools'
        ExtraArgs = @('--override', '--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended')
        Present = (Test-VsBuildTools)
        Skip = [bool]$SkipBuildTools
        Manual = 'winget install Microsoft.VisualStudio.2022.BuildTools --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"'
    },
    @{
        Key = 'CMake'
        Label = 'CMake'
        WingetId = 'Kitware.CMake'
        ExtraArgs = @()
        Present = (Test-CommandAvailable 'cmake.exe')
        Skip = $false
        Manual = 'winget install Kitware.CMake'
    },
    @{
        Key = 'Ninja'
        Label = 'Ninja'
        WingetId = 'Ninja-build.Ninja'
        ExtraArgs = @()
        Present = (Test-CommandAvailable 'ninja.exe')
        Skip = $false
        Manual = 'winget install Ninja-build.Ninja'
    },
    @{
        Key = 'VulkanSDK'
        Label = 'Vulkan SDK'
        WingetId = 'KhronosGroup.VulkanSDK'
        ExtraArgs = @()
        Present = (Test-VulkanSdk)
        Skip = [bool]$SkipVulkan
        Manual = 'winget install KhronosGroup.VulkanSDK'
    },
    @{
        Key = 'Python'
        Label = 'Python 3'
        WingetId = 'Python.Python.3.13'
        ExtraArgs = @()
        Present = (Test-PythonReady)
        Skip = [bool]$SkipPython
        Manual = 'winget install Python.Python.3.13'
    }
)

$winget = Get-Command winget.exe -ErrorAction SilentlyContinue
$needInstall = @()
foreach ($item in $items) {
    if ($item.Skip) {
        Write-Info ("SKIP    {0} (disabled by switch)" -f $item.Label)
    } elseif ($item.Present) {
        Write-Info ("PRESENT {0}" -f $item.Label)
    } else {
        Write-Info ("MISSING {0}" -f $item.Label)
        $needInstall += $item
    }
}

if ($needInstall.Count -eq 0) {
    Write-Info 'All prerequisites are present.'
    if ($DryRun) {
        Write-Info 'Dry run complete; no packages were installed.'
    }
    Write-Info 'Next: . .\scripts\setup_env.ps1  then  .\scripts\build.ps1'
    exit 0
}

if (-not $winget) {
    if ($DryRun) {
        foreach ($item in $needInstall) {
            Write-Info ("DRY-RUN would run: {0}" -f $item.Manual)
        }
        Write-Info 'winget.exe not found; install commands above are for manual use.'
        Write-Info 'Dry run complete; no packages were installed.'
        exit 0
    }
    Write-Info 'winget.exe not found (App Installer). Install it, or run these commands manually:'
    foreach ($item in $needInstall) {
        Write-Host ("  {0}" -f $item.Manual)
    }
    exit 1
}

$failed = @()
foreach ($item in $needInstall) {
    $wingetArgs = @(
        'install', '--id', $item.WingetId, '-e', '--source', 'winget'
    )
    if ($Yes) {
        $wingetArgs += @('--accept-package-agreements', '--accept-source-agreements', '--disable-interactivity')
    }
    if ($item.ExtraArgs.Count -gt 0) {
        $wingetArgs += $item.ExtraArgs
    }

    if ($DryRun) {
        Write-Info ("DRY-RUN would run: winget {0}" -f ($wingetArgs -join ' '))
        continue
    }

    Write-Info ("Installing {0} ({1}) ..." -f $item.Label, $item.WingetId)
    & $winget.Source @wingetArgs
    if ($LASTEXITCODE -ne 0) {
        Write-Info ("FAILED  {0} (winget exit {1})" -f $item.Label, $LASTEXITCODE)
        $failed += $item
    } else {
        Write-Info ("INSTALLED {0}" -f $item.Label)
    }
}

if ($DryRun) {
    Write-Info 'Dry run complete; no packages were installed.'
    exit 0
}

if ($failed.Count -gt 0) {
    Write-Info 'Some packages failed to install:'
    foreach ($item in $failed) {
        Write-Host ("  {0}: {1}" -f $item.Label, $item.Manual)
    }
    exit 1
}

if (-not $NoVerify) {
    $setupScript = Join-Path $PSScriptRoot 'setup_env.ps1'
    if (Test-Path -LiteralPath $setupScript) {
        try {
            . $setupScript -Quiet
        } catch {
            Write-Info ("setup_env.ps1 reported: {0}" -f $_.Exception.Message)
        }
    }
}

Write-Info 'Install finished. Open a new terminal, then run:'
Write-Info '  . .\scripts\setup_env.ps1'
Write-Info '  .\scripts\build.ps1'
exit 0

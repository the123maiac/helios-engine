#Requires -Version 5.1
<#
.SYNOPSIS
    Configures the current PowerShell session with MSVC (VS 2022 Build Tools),
    Windows SDK, CMake, Ninja, and the Vulkan SDK for Helios Engine.
.EXAMPLE
    . .\engine\scripts\setup_env.ps1
#>
param(
    [switch]$Quiet,
    [switch]$Strict
)

$ErrorActionPreference = 'Stop'

function Prepend-PathIfMissing {
    param([string]$Dir)
    if ([string]::IsNullOrWhiteSpace($Dir) -or -not (Test-Path -LiteralPath $Dir)) {
        return
    }
    $normDir = $Dir.TrimEnd('\')
    $parts = $env:PATH -split ';' | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
    $exists = $parts | Where-Object { $_.TrimEnd('\') -ieq $normDir }
    if (-not $exists) {
        $env:PATH = "$normDir;$env:PATH"
    }
}

$script:HeliosEnvIssues = @()

# 1. Visual Studio 2022 Build Tools / MSVC (vcvars64.bat)
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vcvarsPath = $null
$vsInstallPath = $null

if (Test-Path -LiteralPath $vswhere) {
    $vsInstallPath = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath 2>$null | Select-Object -First 1
    if ($vsInstallPath) {
        $candidate = Join-Path $vsInstallPath 'VC\Auxiliary\Build\vcvars64.bat'
        if (Test-Path -LiteralPath $candidate) {
            $vcvarsPath = $candidate
        }
    }
}

if (-not $vcvarsPath) {
    # Fallback search in standard BuildTools paths
    foreach ($year in @('2022', '2026', '2019')) {
        foreach ($edition in @('BuildTools', 'Community', 'Professional', 'Enterprise')) {
            $candidate = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\$year\$edition\VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path -LiteralPath $candidate) {
                $vcvarsPath = $candidate
                $vsInstallPath = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\$year\$edition"
                break
            }
            $candidate64 = Join-Path $env:ProgramFiles "Microsoft Visual Studio\$year\$edition\VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path -LiteralPath $candidate64) {
                $vcvarsPath = $candidate64
                $vsInstallPath = Join-Path $env:ProgramFiles "Microsoft Visual Studio\$year\$edition"
                break
            }
        }
        if ($vcvarsPath) { break }
    }
}

if ($vcvarsPath) {
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue) -or -not $env:VCINSTALLDIR) {
        $envLines = cmd.exe /d /s /c "`"$vcvarsPath`" >nul 2>&1 && set"
        if ($LASTEXITCODE -eq 0 -and $envLines) {
            foreach ($line in $envLines) {
                $eqIdx = $line.IndexOf('=')
                if ($eqIdx -gt 0) {
                    $name = $line.Substring(0, $eqIdx)
                    $value = $line.Substring($eqIdx + 1)
                    if ($name -notmatch '^PROMPT$') {
                        [System.Environment]::SetEnvironmentVariable($name, $value, 'Process')
                    }
                }
            }
        } else {
            $script:HeliosEnvIssues += "Failed to import vcvars64.bat from $vcvarsPath (exit $LASTEXITCODE)"
        }
    }
} else {
    $script:HeliosEnvIssues += "MSVC vcvars64.bat not found (install Microsoft.VisualStudio.2022.BuildTools with VCTools workload)"
}

# 2. CMake
$cmakeCmd = Get-Command cmake.exe -ErrorAction SilentlyContinue
if (-not $cmakeCmd) {
    $cmakeCandidates = @(
        (Join-Path $env:ProgramFiles 'CMake\bin'),
        (Join-Path ${env:ProgramFiles(x86)} 'CMake\bin'),
        (Join-Path $env:LOCALAPPDATA 'Programs\CMake\bin')
    )
    $wingetPkgs = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages'
    if (Test-Path -LiteralPath $wingetPkgs) {
        $found = Get-ChildItem -LiteralPath $wingetPkgs -Filter 'Kitware.CMake*' -Directory -ErrorAction SilentlyContinue |
            ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Recurse -Filter 'cmake.exe' -ErrorAction SilentlyContinue } |
            Select-Object -First 1
        if ($found) { $cmakeCandidates += $found.DirectoryName }
    }
    foreach ($dir in $cmakeCandidates) {
        if (Test-Path -LiteralPath (Join-Path $dir 'cmake.exe')) {
            Prepend-PathIfMissing $dir
            break
        }
    }
    $cmakeCmd = Get-Command cmake.exe -ErrorAction SilentlyContinue
}
if (-not $cmakeCmd) {
    $script:HeliosEnvIssues += "cmake.exe not found (install Kitware.CMake)"
}

# 3. Ninja
$ninjaCmd = Get-Command ninja.exe -ErrorAction SilentlyContinue
if (-not $ninjaCmd) {
    $ninjaCandidates = @(
        (Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Links'),
        (Join-Path $env:ProgramFiles 'Ninja')
    )
    $wingetPkgs = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages'
    if (Test-Path -LiteralPath $wingetPkgs) {
        $found = Get-ChildItem -LiteralPath $wingetPkgs -Filter 'Ninja-build.Ninja*' -Directory -ErrorAction SilentlyContinue |
            ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Recurse -Filter 'ninja.exe' -ErrorAction SilentlyContinue } |
            Select-Object -First 1
        if ($found) { $ninjaCandidates = @($found.DirectoryName) + $ninjaCandidates }
    }
    foreach ($dir in $ninjaCandidates) {
        if (Test-Path -LiteralPath (Join-Path $dir 'ninja.exe')) {
            Prepend-PathIfMissing $dir
            break
        }
    }
    $ninjaCmd = Get-Command ninja.exe -ErrorAction SilentlyContinue
}
if (-not $ninjaCmd) {
    $script:HeliosEnvIssues += "ninja.exe not found (install Ninja-build.Ninja)"
}

# 4. Vulkan SDK
$vulkanSdk = $null
if ($env:VULKAN_SDK -and (Test-Path -LiteralPath (Join-Path $env:VULKAN_SDK 'Include\vulkan\vulkan.h'))) {
    $vulkanSdk = $env:VULKAN_SDK
}

if (-not $vulkanSdk) {
    # Check machine/user env vars in registry (in case installed after parent shell started)
    foreach ($scope in @('Machine', 'User')) {
        $regVal = [System.Environment]::GetEnvironmentVariable('VULKAN_SDK', $scope)
        if ($regVal -and (Test-Path -LiteralPath (Join-Path $regVal 'Include\vulkan\vulkan.h'))) {
            $vulkanSdk = $regVal
            break
        }
    }
}

if (-not $vulkanSdk) {
    $sdkRoots = @(
        'C:\VulkanSDK',
        (Join-Path $env:ProgramFiles 'VulkanSDK'),
        (Join-Path $env:LOCALAPPDATA 'VulkanSDK')
    )
    foreach ($root in $sdkRoots) {
        if (Test-Path -LiteralPath $root) {
            $versions = Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue |
                Sort-Object {
                    try { [version]($_.Name -replace '[^0-9.]', '') } catch { [version]'0.0.0.0' }
                } -Descending
            foreach ($v in $versions) {
                if (Test-Path -LiteralPath (Join-Path $v.FullName 'Include\vulkan\vulkan.h')) {
                    $vulkanSdk = $v.FullName
                    break
                }
            }
        }
        if ($vulkanSdk) { break }
    }
}

if ($vulkanSdk) {
    $env:VULKAN_SDK = $vulkanSdk.TrimEnd('\')
    $env:VK_SDK_PATH = $env:VULKAN_SDK
    Prepend-PathIfMissing (Join-Path $env:VULKAN_SDK 'Bin')
    $layerJson = Join-Path $env:VULKAN_SDK 'Bin\VkLayer_khronos_validation.json'
    if (-not (Test-Path -LiteralPath $layerJson)) {
        $script:HeliosEnvIssues += "VK_LAYER_KHRONOS_validation manifest missing in $($env:VULKAN_SDK)\Bin"
    }
} else {
    $script:HeliosEnvIssues += "Vulkan SDK not found (install KhronosGroup.VulkanSDK)"
}

if (-not $Quiet) {
    $clPath = (Get-Command cl.exe -ErrorAction SilentlyContinue).Source
    $cmakePath = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
    $ninjaPath = (Get-Command ninja.exe -ErrorAction SilentlyContinue).Source
    $glslcPath = (Get-Command glslc.exe -ErrorAction SilentlyContinue).Source
    Write-Host "[Helios Env] MSVC     : $(if ($clPath) { $clPath } else { 'MISSING' })"
    Write-Host "[Helios Env] CMake    : $(if ($cmakePath) { $cmakePath } else { 'MISSING' })"
    Write-Host "[Helios Env] Ninja    : $(if ($ninjaPath) { $ninjaPath } else { 'MISSING' })"
    Write-Host "[Helios Env] VulkanSDK: $(if ($env:VULKAN_SDK) { $env:VULKAN_SDK } else { 'MISSING' })"
    Write-Host "[Helios Env] glslc    : $(if ($glslcPath) { $glslcPath } else { 'MISSING' })"
    foreach ($issue in $script:HeliosEnvIssues) {
        Write-Warning "[Helios Env] $issue"
    }
}

if ($Strict -and $script:HeliosEnvIssues.Count -gt 0) {
    throw "Helios toolchain environment incomplete:`n - " + ($script:HeliosEnvIssues -join "`n - ")
}

#Requires -Version 5.1
<#
.SYNOPSIS
    Packages Helios Engine release archives and SHA256SUMS.txt for GitHub Releases.
.EXAMPLE
    .\scripts\package_release.ps1 -Version 3.3.0 -UsePrebuilt
    .\scripts\package_release.ps1 -Version 3.3.0 -OutDir dist\release
#>
param(
    [string]$Version = '3.4.0',
    [string]$OutDir = '',
    [switch]$UsePrebuilt
)

$ErrorActionPreference = 'Stop'

$CleanVersion = $Version.TrimStart('v', 'V')
if ([string]::IsNullOrWhiteSpace($CleanVersion)) {
    throw 'Version cannot be empty.'
}
$Tag = "v$CleanVersion"

$EngineDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $EngineDir 'dist\release'
} elseif (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path (Get-Location).Path $OutDir
}

New-Item -ItemType Directory -Path $OutDir -Force | Out-Null

# Locate compiled binaries & shaders (build/Release first unless -UsePrebuilt, fallback to assets/windows)
$BuildBinDir = Join-Path $EngineDir 'build\Release'
$PrebuiltDir = Join-Path $EngineDir 'assets\windows'

$UseBuildDir = $false
if (-not $UsePrebuilt) {
    if ((Test-Path (Join-Path $BuildBinDir 'helios_engine.exe')) -and
        (Test-Path (Join-Path $BuildBinDir 'helios_runtime.exe')) -and
        (Test-Path (Join-Path $BuildBinDir 'shaders'))) {
        $UseBuildDir = $true
    }
}

$BinSourceDir = if ($UseBuildDir) { $BuildBinDir } else { $PrebuiltDir }
$EditorExe = Join-Path $BinSourceDir 'helios_engine.exe'
$RuntimeExe = Join-Path $BinSourceDir 'helios_runtime.exe'
$ShadersDir = Join-Path $BinSourceDir 'shaders'

foreach ($required in @($EditorExe, $RuntimeExe, $ShadersDir)) {
    if (-not (Test-Path -LiteralPath $required)) {
        throw "Required release artifact missing: $required"
    }
}

function Copy-IfExists {
    param([string]$RelPath, [string]$DestRoot)
    $src = Join-Path $EngineDir $RelPath
    if (-not (Test-Path -LiteralPath $src)) { return }
    $dst = Join-Path $DestRoot $RelPath
    $parent = Split-Path $dst -Parent
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    if (Test-Path -LiteralPath $src -PathType Container) {
        Copy-Item -LiteralPath $src -Destination $dst -Recurse -Force
    } else {
        Copy-Item -LiteralPath $src -Destination $dst -Force
    }
}

function New-ZipFromDir {
    param([string]$SourceDir, [string]$ZipPath)
    if (Test-Path -LiteralPath $ZipPath) {
        Remove-Item -LiteralPath $ZipPath -Force
    }
    Compress-Archive -Path (Join-Path $SourceDir '*') -DestinationPath $ZipPath -CompressionLevel Optimal -Force
}

$StageRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("helios_release_" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $StageRoot -Force | Out-Null

try {
    Write-Host "[Helios Release] Packaging $Tag from $BinSourceDir -> $OutDir"

    # 1. HeliosEngine-v<Version>-win64.zip (full editor + runtime + shaders + assets + agent configs)
    $EngineStage = Join-Path $StageRoot "HeliosEngine-$Tag-win64"
    New-Item -ItemType Directory -Path $EngineStage -Force | Out-Null

    Copy-Item -LiteralPath $EditorExe -Destination (Join-Path $EngineStage 'helios_engine.exe') -Force
    Copy-Item -LiteralPath $RuntimeExe -Destination (Join-Path $EngineStage 'helios_runtime.exe') -Force
    Copy-Item -LiteralPath $ShadersDir -Destination (Join-Path $EngineStage 'shaders') -Recurse -Force

    foreach ($rootFile in @(
        'assets\windows\Launch_Helios_Editor.bat',
        'Setup_AI_Agents.bat',
        'README.md',
        'AGENTS.md',
        'CLAUDE.md',
        'GEMINI.md',
        'GROK.md',
        'MUSE.md',
        '.mcp.json',
        'opencode.json',
        'tools',
        'docs\scene.schema.json',
        'docs\AGENT_SETUP.md',
        'docs\BEGINNERS_GUIDE.md',
        'docs\LUAU_API.md',
        'docs\MULTIPLAYER_GUIDE.md',
        'scripts\install_agents.ps1',
        'assets\scenes',
        'assets\prefabs',
        'assets\scripts',
        'assets\world'
    )) {
        if ($rootFile -eq 'assets\windows\Launch_Helios_Editor.bat') {
            $batSrc = Join-Path $EngineDir $rootFile
            if (Test-Path -LiteralPath $batSrc) {
                Copy-Item -LiteralPath $batSrc -Destination (Join-Path $EngineStage 'Launch_Helios_Editor.bat') -Force
            }
        } else {
            Copy-IfExists -RelPath $rootFile -DestRoot $EngineStage
        }
    }

    # 2. HeliosRuntime-v<Version>-win64.zip (tiny standalone player runtime)
    $RuntimeStage = Join-Path $StageRoot "HeliosRuntime-$Tag-win64"
    New-Item -ItemType Directory -Path $RuntimeStage -Force | Out-Null
    Copy-Item -LiteralPath $RuntimeExe -Destination (Join-Path $RuntimeStage 'helios_runtime.exe') -Force
    Copy-Item -LiteralPath $ShadersDir -Destination (Join-Path $RuntimeStage 'shaders') -Recurse -Force
    @"
Helios Engine Standalone Runtime ($Tag, Windows x64)
===================================================

Minimal standalone player runtime with zero editor UI (Vulkan 1.3 + Hardware RT).

Usage:
  helios_runtime.exe --scene path\to\scene.json --res 1600x900
  helios_runtime.exe --scene path\to\scene.json --fullscreen

Requirements:
  - Windows 10 / 11 (x64)
  - Vulkan 1.3 GPU driver (VK_KHR_ray_query optional; raster fallback included)
"@ | Set-Content -Path (Join-Path $RuntimeStage 'README.txt') -Encoding UTF8

    # 3. HeliosAgentToolkit-v<Version>-any.zip (cross-platform zero-dependency AI agent kit)
    $ToolkitStage = Join-Path $StageRoot "HeliosAgentToolkit-$Tag-any"
    New-Item -ItemType Directory -Path $ToolkitStage -Force | Out-Null
    foreach ($kitItem in @(
        'tools',
        'tools_configs',
        'docs\scene.schema.json',
        'docs\AGENT_GUIDE.md',
        'docs\AGENT_SETUP.md',
        'docs\BEGINNERS_GUIDE.md',
        'docs\LUAU_API.md',
        'docs\MULTIPLAYER_GUIDE.md',
        'AGENTS.md',
        'CLAUDE.md',
        'GEMINI.md',
        'GROK.md',
        'MUSE.md',
        '.mcp.json',
        'opencode.json',
        '.codex',
        '.cursor',
        '.gemini',
        '.grok',
        '.muse',
        '.roo',
        '.vscode'
    )) {
        Copy-IfExists -RelPath $kitItem -DestRoot $ToolkitStage
    }

    $EngineZip = Join-Path $OutDir "HeliosEngine-$Tag-win64.zip"
    $RuntimeZip = Join-Path $OutDir "HeliosRuntime-$Tag-win64.zip"
    $ToolkitZip = Join-Path $OutDir "HeliosAgentToolkit-$Tag-any.zip"

    New-ZipFromDir -SourceDir $EngineStage -ZipPath $EngineZip
    New-ZipFromDir -SourceDir $RuntimeStage -ZipPath $RuntimeZip
    New-ZipFromDir -SourceDir $ToolkitStage -ZipPath $ToolkitZip

    # 4. SHA256SUMS.txt
    $SumLines = @()
    foreach ($zipPath in @($EngineZip, $RuntimeZip, $ToolkitZip)) {
        $hash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $name = Split-Path $zipPath -Leaf
        $SumLines += "$hash  $name"
    }
    $SumsPath = Join-Path $OutDir 'SHA256SUMS.txt'
    $SumLines | Set-Content -Path $SumsPath -Encoding Ascii

    Write-Host "[Helios Release] Created:"
    foreach ($p in @($EngineZip, $RuntimeZip, $ToolkitZip, $SumsPath)) {
        $bytes = (Get-Item -LiteralPath $p).Length
        $mb = [Math]::Round($bytes / 1MB, 2)
        Write-Host ("  - {0} ({1} bytes / {2} MB)" -f (Split-Path $p -Leaf), $bytes, $mb)
    }
} finally {
    if (Test-Path -LiteralPath $StageRoot) {
        Remove-Item -LiteralPath $StageRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}

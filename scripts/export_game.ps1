#Requires -Version 5.1
<#
.SYNOPSIS
    Packages a compact standalone Helios Engine game bundle using helios_runtime.exe.
.EXAMPLE
    .\engine\scripts\export_game.ps1 -Scene assets\scenes\sunlit_valley.json -OutDir dist\ValleyGame -Title "Valley Game"
    .\engine\scripts\export_game.ps1 -Scene assets\scenes\sunlit_valley.json -OutDir dist\ValleyGame -Title "Valley Game" -Json
#>
param(
    [string]$Scene = '',
    [string]$OutDir = '',
    [string]$Title = 'Helios Game',
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')]
    [string]$Config = 'Release',
    [int]$Width = 1600,
    [int]$Height = 900,
    [switch]$Fullscreen,
    [switch]$Vsync,
    [switch]$Voxel,
    [string]$WorldConfig = '',
    [switch]$SkipBuild,
    [switch]$Json
)

$ErrorActionPreference = 'Stop'

function Resolve-EngineFile {
    param([string]$RawPath, [string]$EngineDir, [string]$DefaultSubDir = '')
    if ([System.IO.Path]::IsPathRooted($RawPath)) {
        return [System.IO.Path]::GetFullPath($RawPath)
    }
    if (Test-Path -LiteralPath $RawPath) {
        return (Resolve-Path -LiteralPath $RawPath).Path
    }
    $underEngine = Join-Path $EngineDir $RawPath
    if (Test-Path -LiteralPath $underEngine) {
        return (Resolve-Path -LiteralPath $underEngine).Path
    }
    if ($DefaultSubDir) {
        $underSub = Join-Path (Join-Path $EngineDir $DefaultSubDir) $RawPath
        if (Test-Path -LiteralPath $underSub) {
            return (Resolve-Path -LiteralPath $underSub).Path
        }
    }
    return [System.IO.Path]::GetFullPath($underEngine)
}

function Get-DirBytes {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return [int64]0 }
    $sum = [int64]0
    foreach ($f in (Get-ChildItem -LiteralPath $Path -Recurse -File -Force -ErrorAction SilentlyContinue)) {
        $sum += $f.Length
    }
    return $sum
}

function Copy-AssetIfPresent {
    param(
        [string]$RefPath,
        [string]$EngineDir,
        [string]$OutAssetsDir,
        [string]$FallbackSubDir = '',
        [hashtable]$CopiedSet
    )
    if ([string]::IsNullOrWhiteSpace($RefPath)) { return $null }
    $src = Resolve-EngineFile -RawPath $RefPath -EngineDir $EngineDir -DefaultSubDir $FallbackSubDir
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { return $null }

    $assetsRoot = [System.IO.Path]::GetFullPath((Join-Path $EngineDir 'assets')).TrimEnd('\') + '\'
    $fullSrc = [System.IO.Path]::GetFullPath($src)
    if ($fullSrc.StartsWith($assetsRoot, [StringComparison]::OrdinalIgnoreCase)) {
        $rel = $fullSrc.Substring($assetsRoot.Length)
    } elseif ($FallbackSubDir -and $FallbackSubDir.StartsWith('assets\', [StringComparison]::OrdinalIgnoreCase)) {
        $subName = $FallbackSubDir.Substring('assets\'.Length)
        $rel = Join-Path $subName ([System.IO.Path]::GetFileName($fullSrc))
    } else {
        $rel = [System.IO.Path]::GetFileName($fullSrc)
    }

    $dst = Join-Path $OutAssetsDir $rel
    if (-not $CopiedSet.ContainsKey($dst)) {
        $dstParent = Split-Path $dst -Parent
        if (-not (Test-Path -LiteralPath $dstParent)) {
            New-Item -ItemType Directory -Path $dstParent -Force | Out-Null
        }
        Copy-Item -LiteralPath $fullSrc -Destination $dst -Force
        $CopiedSet[$dst] = $true
    }
    return $fullSrc
}

function Collect-JsonStrings {
    param($Node, [System.Collections.Generic.List[string]]$Out)
    if ($null -eq $Node) { return }
    if ($Node -is [string]) {
        $Out.Add($Node)
    } elseif ($Node -is [System.Collections.IDictionary]) {
        foreach ($v in $Node.Values) { Collect-JsonStrings $v $Out }
    } elseif ($Node -is [System.Management.Automation.PSCustomObject]) {
        foreach ($p in $Node.PSObject.Properties) { Collect-JsonStrings $p.Value $Out }
    } elseif ($Node -is [System.Collections.IEnumerable]) {
        foreach ($item in $Node) { Collect-JsonStrings $item $Out }
    }
}

$EngineDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$BuildDir = Join-Path $EngineDir "build\$Config"
$RuntimeExe = Join-Path $BuildDir 'helios_runtime.exe'
$ShadersSrc = Join-Path $BuildDir 'shaders'

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $err = "Missing required -OutDir parameter."
    if ($Json) {
        @{ ok = $false; error = $err } | ConvertTo-Json -Compress
        exit 1
    }
    throw $err
}

if ([string]::IsNullOrWhiteSpace($Scene)) {
    if ($Voxel) {
        $Scene = 'assets\scenes\blank_starter.json'
    } else {
        $err = "Missing required -Scene parameter (or pass -Voxel to default to blank_starter.json)."
        if ($Json) {
            @{ ok = $false; error = $err } | ConvertTo-Json -Compress
            exit 1
        }
        throw $err
    }
}

$ScenePath = Resolve-EngineFile -RawPath $Scene -EngineDir $EngineDir -DefaultSubDir 'assets\scenes'
if (-not (Test-Path -LiteralPath $ScenePath -PathType Leaf)) {
    $err = "Scene file not found: $ScenePath"
    if ($Json) {
        @{ ok = $false; error = $err } | ConvertTo-Json -Compress
        exit 1
    }
    throw $err
}

$OutPath = if ([System.IO.Path]::IsPathRooted($OutDir)) {
    [System.IO.Path]::GetFullPath($OutDir)
} else {
    [System.IO.Path]::GetFullPath((Join-Path $EngineDir $OutDir))
}

# Safety guard: never wipe drive root, engine root, parent of engine, or protected source/asset dirs
$normOut = $OutPath.TrimEnd('\')
$normRoot = [System.IO.Path]::GetPathRoot($OutPath).TrimEnd('\')
$normEngine = [System.IO.Path]::GetFullPath($EngineDir).TrimEnd('\')
$protectedDirs = @(
    $normRoot,
    $normEngine,
    (Join-Path $normEngine 'src'),
    (Join-Path $normEngine 'assets'),
    (Join-Path $normEngine 'scripts'),
    (Join-Path $normEngine 'tools'),
    (Join-Path $normEngine 'build'),
    (Join-Path $normEngine 'docs'),
    (Join-Path $normEngine 'tests')
)
$isUnsafeOut = ($protectedDirs | Where-Object { $normOut -ieq $_ }).Count -gt 0 -or
    $normEngine.StartsWith($normOut + '\', [StringComparison]::OrdinalIgnoreCase)
if ($isUnsafeOut) {
    $err = "Refusing to wipe unsafe OutDir: $OutPath"
    if ($Json) {
        @{ ok = $false; error = $err } | ConvertTo-Json -Compress
        exit 1
    }
    throw $err
}

if (-not (Test-Path -LiteralPath $RuntimeExe)) {
    if ($SkipBuild) {
        $err = "helios_runtime.exe not found at $RuntimeExe (and -SkipBuild was set)."
        if ($Json) {
            @{ ok = $false; error = $err } | ConvertTo-Json -Compress
            exit 1
        }
        throw $err
    }
    if (-not $Json) {
        Write-Host "[Helios Export] Building helios_runtime ($Config) ..."
    }
    $buildScript = Join-Path $PSScriptRoot 'build.ps1'
    if ($Json) {
        & $buildScript -Config $Config -Target 'helios_runtime' *> $null
    } else {
        & $buildScript -Config $Config -Target 'helios_runtime'
    }
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $RuntimeExe)) {
        $err = "Failed to build helios_runtime.exe"
        if ($Json) {
            @{ ok = $false; error = $err } | ConvertTo-Json -Compress
            exit 1
        }
        throw $err
    }
}

if (-not (Test-Path -LiteralPath $ShadersSrc)) {
    $err = "Compiled shaders directory not found at $ShadersSrc"
    if ($Json) {
        @{ ok = $false; error = $err } | ConvertTo-Json -Compress
        exit 1
    }
    throw $err
}

# Prepare output directories
if (Test-Path -LiteralPath $OutPath) {
    Remove-Item -LiteralPath $OutPath -Recurse -Force
}
$OutShaders = Join-Path $OutPath 'shaders'
$OutAssets = Join-Path $OutPath 'assets'
$OutScenes = Join-Path $OutAssets 'scenes'
New-Item -ItemType Directory -Path $OutShaders, $OutScenes -Force | Out-Null

# 1. Copy runtime binary and compiled SPIR-V shaders
$DstExe = Join-Path $OutPath 'helios_runtime.exe'
Copy-Item -LiteralPath $RuntimeExe -Destination $DstExe -Force
Copy-Item -Path (Join-Path $ShadersSrc '*') -Destination $OutShaders -Recurse -Force

# 2. Copy scene JSON as assets/scenes/main.json
$MainSceneRel = 'assets/scenes/main.json'
$DstScene = Join-Path $OutScenes 'main.json'
Copy-Item -LiteralPath $ScenePath -Destination $DstScene -Force

# 3. Copy referenced scripts, prefabs, heightmaps, models, and textures (recursive)
$copiedAssets = @{}
$queue = New-Object System.Collections.Generic.Queue[string]
$visitedJson = @{}
$queue.Enqueue($ScenePath)
$assetExts = @('.luau', '.json', '.gltf', '.glb', '.png', '.jpg', '.jpeg', '.hdr', '.bmp', '.raw', '.r16')

while ($queue.Count -gt 0) {
    $curJsonPath = $queue.Dequeue()
    if ($visitedJson.ContainsKey($curJsonPath)) { continue }
    $visitedJson[$curJsonPath] = $true

    try {
        $rawText = Get-Content -LiteralPath $curJsonPath -Raw -Encoding UTF8
        $doc = $rawText | ConvertFrom-Json
    } catch {
        continue
    }

    $strings = New-Object System.Collections.Generic.List[string]
    Collect-JsonStrings $doc $strings

    foreach ($s in $strings) {
        if ([string]::IsNullOrWhiteSpace($s)) { continue }
        $ext = [System.IO.Path]::GetExtension($s).ToLowerInvariant()
        if ($assetExts -notcontains $ext) { continue }
        $fallback = switch ($ext) {
            '.luau' { 'assets\scripts' }
            '.json' { if ($s -match '(?i)world') { 'assets\world' } else { 'assets\prefabs' } }
            default { 'assets' }
        }
        $copiedSrc = Copy-AssetIfPresent -RefPath $s -EngineDir $EngineDir -OutAssetsDir $OutAssets -FallbackSubDir $fallback -CopiedSet $copiedAssets
        if ($copiedSrc -and $ext -eq '.luau') {
            # Scan Luau script for spawnPrefab("...") references
            try {
                $luauText = Get-Content -LiteralPath $copiedSrc -Raw -Encoding UTF8
                $rxMatches = [regex]::Matches($luauText, 'spawnPrefab\s*\(\s*["'']([^"'']+)["'']')
                foreach ($m in $rxMatches) {
                    $prefabRef = $m.Groups[1].Value
                    $prefabSrc = Copy-AssetIfPresent -RefPath $prefabRef -EngineDir $EngineDir -OutAssetsDir $OutAssets -FallbackSubDir 'assets\prefabs' -CopiedSet $copiedAssets
                    if ($prefabSrc) { $queue.Enqueue($prefabSrc) }
                }
            } catch {
                # Skip unreadable script safely
            }
        } elseif ($copiedSrc -and $ext -eq '.json') {
            $queue.Enqueue($copiedSrc)
        }
    }
}

# 3b. Copy voxel world config if requested or referenced in assets/world/
$voxelConfigRel = $null
if ($WorldConfig) {
    $wcCopied = Copy-AssetIfPresent -RefPath $WorldConfig -EngineDir $EngineDir -OutAssetsDir $OutAssets -FallbackSubDir 'assets\world' -CopiedSet $copiedAssets
    if ($wcCopied) {
        $assetsRoot = [System.IO.Path]::GetFullPath((Join-Path $EngineDir 'assets')).TrimEnd('\') + '\'
        if ($wcCopied.StartsWith($assetsRoot, [StringComparison]::OrdinalIgnoreCase)) {
            $voxelConfigRel = 'assets/' + $wcCopied.Substring($assetsRoot.Length).Replace('\', '/')
        } else {
            $voxelConfigRel = 'assets/world/' + [System.IO.Path]::GetFileName($wcCopied)
        }
    }
} elseif ($Voxel) {
    $defaultWorldSrc = Join-Path $EngineDir 'assets\world\default_open_world.json'
    if (Test-Path -LiteralPath $defaultWorldSrc -PathType Leaf) {
        $null = Copy-AssetIfPresent -RefPath $defaultWorldSrc -EngineDir $EngineDir -OutAssetsDir $OutAssets -FallbackSubDir 'assets\world' -CopiedSet $copiedAssets
        $voxelConfigRel = 'assets/world/default_open_world.json'
    }
} else {
    foreach ($dstKey in @($copiedAssets.Keys)) {
        if ($dstKey -match '(?i)\\assets\\world\\.*\.json$') {
            $outAssetsRoot = [System.IO.Path]::GetFullPath($OutAssets).TrimEnd('\') + '\'
            if ($dstKey.StartsWith($outAssetsRoot, [StringComparison]::OrdinalIgnoreCase)) {
                $voxelConfigRel = 'assets/' + $dstKey.Substring($outAssetsRoot.Length).Replace('\', '/')
                break
            }
        }
    }
}

# 4. Write game.json manifest (UTF-8 without BOM)
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$gameManifest = [ordered]@{
    title      = $Title
    engine     = 'Helios Engine 3.0'
    scene      = $MainSceneRel
    width      = $Width
    height     = $Height
    fullscreen = [bool]$Fullscreen
    vsync      = [bool]$Vsync
}
if ($voxelConfigRel) {
    $gameManifest['voxelWorldConfig'] = $voxelConfigRel
}
$ManifestPath = Join-Path $OutPath 'game.json'
[System.IO.File]::WriteAllText($ManifestPath, ($gameManifest | ConvertTo-Json -Depth 4) + "`n", $utf8NoBom)

# 5. Write Windows launcher batch file
$SafeTitle = ($Title -replace '[^A-Za-z0-9_\-]+', '_').Trim('_')
if ([string]::IsNullOrWhiteSpace($SafeTitle)) { $SafeTitle = 'HeliosGame' }
$LauncherName = "Launch_$SafeTitle.bat"
$LauncherPath = Join-Path $OutPath $LauncherName
$launcherContent = @"
@echo off
cd /d "%~dp0"
start "" "%~dp0helios_runtime.exe"
"@
[System.IO.File]::WriteAllText($LauncherPath, $launcherContent.Replace("`n", "`r`n"), [System.Text.Encoding]::ASCII)

# 6. Verify outputs and compute exact size breakdown
$missing = @()
foreach ($req in @($DstExe, $ManifestPath, $LauncherPath, $DstScene)) {
    if (-not (Test-Path -LiteralPath $req)) { $missing += $req }
}

$exeBytes     = (Get-Item -LiteralPath $DstExe).Length
$shadersBytes = Get-DirBytes $OutShaders
$assetsBytes  = Get-DirBytes $OutAssets
$totalBytes   = Get-DirBytes $OutPath
$fileCount    = (Get-ChildItem -LiteralPath $OutPath -Recurse -File -Force).Count
$totalMB      = [math]::Round($totalBytes / 1MB, 2)

$result = [ordered]@{
    ok             = ($missing.Count -eq 0)
    title          = $Title
    outDir         = $OutPath
    sourceScene    = $ScenePath
    manifestPath   = $ManifestPath
    launcherPath   = $LauncherPath
    runtimeExe     = $DstExe
    exeMB          = [math]::Round($exeBytes / 1MB, 2)
    shadersMB      = [math]::Round($shadersBytes / 1MB, 2)
    assetsMB       = [math]::Round($assetsBytes / 1MB, 2)
    totalMB        = $totalMB
    fileCount      = $fileCount
    copiedAssetCnt = $copiedAssets.Count
    within50MB     = ($totalMB -le 50.0)
    missing        = $missing
}

if ($Json) {
    $result | ConvertTo-Json -Depth 4
} else {
    Write-Host ''
    Write-Host "=== Helios Standalone Game Export: $Title ==="
    Write-Host ("  Output   : {0}" -f $OutPath)
    Write-Host ("  Launcher : {0}" -f $LauncherPath)
    Write-Host ("  Exe      : {0:N2} MB" -f $result.exeMB)
    Write-Host ("  Shaders  : {0:N2} MB" -f $result.shadersMB)
    Write-Host ("  Assets   : {0:N2} MB ({1} referenced file(s) copied)" -f $result.assetsMB, ($result.copiedAssetCnt + 1))
    Write-Host ("  TOTAL    : {0:N2} MB ({1} files)  [Target <= 50 MB: {2}]" -f $result.totalMB, $result.fileCount, $(if ($result.within50MB) { 'PASS' } else { 'OVER' }))
}

if (-not $result.ok) {
    exit 1
}

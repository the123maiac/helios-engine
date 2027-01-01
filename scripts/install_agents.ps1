#Requires -Version 5.1
<#
.SYNOPSIS
    Generates local AI-agent MCP/CLI configuration for this Helios Engine checkout.
.DESCRIPTION
    Detects a working Python 3 interpreter, self-tests tools/helios_cli.py and
    tools/helios_mcp.py, and writes ready-to-use configs with absolute paths
    (Claude/Antigravity, OpenCode, Codex, Hermes, Muse) into .helios/agent-configs/.
    All generated files stay inside the checkout and are gitignored.
.EXAMPLE
    .\scripts\install_agents.ps1
    .\scripts\install_agents.ps1 -OutDir .helios\agent-configs -Force -Json
#>
param(
    [string]$OutDir = '',
    [switch]$Force,
    [switch]$SkipSelfTest,
    [switch]$InstallGlobal,
    [switch]$Json
)

$ErrorActionPreference = 'Stop'

$EngineDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$CliPath = Join-Path $EngineDir 'tools\helios_cli.py'
$McpPath = Join-Path $EngineDir 'tools\helios_mcp.py'
$MuseTemplate = Join-Path $EngineDir 'tools_configs\muse_agent.md'

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $EngineDir '.helios\agent-configs'
} elseif (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $EngineDir $OutDir
}
$OutDir = [System.IO.Path]::GetFullPath($OutDir)

function Write-Info {
    param([string]$Message)
    if (-not $Json) { Write-Host "[Helios Agents] $Message" }
}

function Resolve-PythonInfo {
    foreach ($name in @('python.exe', 'python3.exe')) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if (-not $cmd -or -not $cmd.Source) { continue }
        if ($cmd.Source -like '*\WindowsApps\*') { continue }
        try {
            $ver = & $cmd.Source -c "import sys; print('%d.%d.%d' % sys.version_info[:3])" 2>$null
            if ($LASTEXITCODE -eq 0 -and $ver) {
                return @{ Command = $cmd.Source; Prefix = @(); Version = ([string]$ver).Trim() }
            }
        } catch { }
    }
    $py = Get-Command 'py.exe' -ErrorAction SilentlyContinue
    if ($py -and $py.Source) {
        try {
            $ver = & $py.Source -3 -c "import sys; print('%d.%d.%d' % sys.version_info[:3])" 2>$null
            if ($LASTEXITCODE -eq 0 -and $ver) {
                return @{ Command = $py.Source; Prefix = @('-3'); Version = ([string]$ver).Trim() }
            }
        } catch { }
    }
    return $null
}

function Write-ConfigFile {
    param(
        [string]$Path,
        [string]$Content
    )
    $parent = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $normalized = $Content -replace "`r`n", "`n"
    $status = 'written'
    if (Test-Path -LiteralPath $Path) {
        $existing = [System.IO.File]::ReadAllText($Path) -replace "`r`n", "`n"
        if ($existing -eq $normalized) {
            $status = 'unchanged'
        } elseif (-not $Force) {
            return 'skipped-existing'
        }
    }
    if ($status -ne 'skipped-existing') {
        $utf8 = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($Path, $normalized, $utf8)
    }
    return $status
}

function Emit-Result {
    param([hashtable]$Payload, [int]$ExitCode)
    if ($Json) {
        $Payload | ConvertTo-Json -Depth 8
    } elseif (-not $Payload.ok) {
        Write-Host ("[Helios Agents] ERROR: {0}" -f $Payload.error)
    }
    exit $ExitCode
}

$python = Resolve-PythonInfo
if (-not $python) {
    Emit-Result @{ ok = $false; error = 'No working Python 3 interpreter found. Run scripts/install.ps1 or install Python 3.10+.' } 1
}
if ([version]$python.Version -lt [version]'3.10.0') {
    Emit-Result @{ ok = $false; error = "Python $($python.Version) is too old; Helios requires Python 3.10+." } 1
}
if (-not (Test-Path -LiteralPath $CliPath) -or -not (Test-Path -LiteralPath $McpPath)) {
    Emit-Result @{ ok = $false; error = 'tools/helios_cli.py or tools/helios_mcp.py missing from this checkout.' } 1
}

$checks = @{ cliStatus = $false; mcpHandshake = $false }
if (-not $SkipSelfTest) {
    $cliArgs = @($python.Prefix + @($CliPath, 'status'))
    try {
        $cliOut = & $python.Command @cliArgs 2>$null
        if ($LASTEXITCODE -eq 0) {
            $parsed = (($cliOut -join "`n") | ConvertFrom-Json)
            if ($parsed.ok -eq $true) { $checks.cliStatus = $true }
        }
    } catch { }

    $mcpPayload = @(
        '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"install_agents","version":"1.0"}}}'
        '{"jsonrpc":"2.0","method":"notifications/initialized"}'
        '{"jsonrpc":"2.0","id":2,"method":"tools/list"}'
    ) -join "`n"
    $mcpArgs = @($python.Prefix + @($McpPath))
    $prevEap = $ErrorActionPreference
    try {
        # Windows PowerShell 5.1 treats native stderr as an error record; keep it non-terminating.
        $ErrorActionPreference = 'Continue'
        $mcpOut = $mcpPayload | & $python.Command @mcpArgs 2>$null
        $mcpRc = $LASTEXITCODE
        if ($mcpRc -eq 0 -and (($mcpOut -join "`n") -match 'helios_scene_lint')) {
            $checks.mcpHandshake = $true
        }
    } catch {
    } finally {
        $ErrorActionPreference = $prevEap
    }

    if (-not ($checks.cliStatus -and $checks.mcpHandshake)) {
        Emit-Result @{
            ok = $false
            error = 'Agent self-test failed (CLI status or MCP tools/list).'
            python = @{ command = $python.Command; version = $python.Version }
            checks = $checks
        } 1
    }
    Write-Info ("Self-test OK: Python {0}, CLI status OK, MCP tools/list OK" -f $python.Version)
}

$engineFwd = $EngineDir -replace '\\', '/'
$mcpFwd = $McpPath -replace '\\', '/'
$pyFwd = $python.Command -replace '\\', '/'
$argsList = @($python.Prefix + @($mcpFwd))

$mcpConfig = @{
    mcpServers = @{
        helios = @{
            command = $pyFwd
            args = $argsList
            cwd = $engineFwd
            env = @{ PYTHONUNBUFFERED = '1' }
        }
    }
} | ConvertTo-Json -Depth 8

$opencodeConfig = @{
    '$schema' = 'https://opencode.ai/config.json'
    instructions = @("$engineFwd/AGENTS.md")
    mcp = @{
        helios = @{
            type = 'local'
            command = @($pyFwd) + $argsList
            enabled = $true
            environment = @{ PYTHONUNBUFFERED = '1' }
        }
    }
} | ConvertTo-Json -Depth 8

function Format-TomlString {
    param([string]$Value)
    return '"' + ($Value -replace '\\', '\\\\' -replace '"', '\"') + '"'
}

$tomlArgList = @()
foreach ($a in $argsList) { $tomlArgList += (Format-TomlString $a) }
$codexConfig = @(
    '# Helios Engine - generated Codex CLI MCP config (absolute paths for this checkout)'
    '# Append to ~/.codex/config.toml or .codex/config.toml inside this repo.'
    '[mcp_servers.helios]'
    ("command = {0}" -f (Format-TomlString $pyFwd))
    ("args = [{0}]" -f ($tomlArgList -join ', '))
    ("cwd = {0}" -f (Format-TomlString $engineFwd))
    'startup_timeout_sec = 20'
    ''
    '[mcp_servers.helios.env]'
    'PYTHONUNBUFFERED = "1"'
) -join "`n"

$claudeParts = @('claude', 'mcp', 'add', 'helios', '--', ('"' + $python.Command + '"'))
foreach ($p in $python.Prefix) { $claudeParts += $p }
$claudeParts += ('"' + $McpPath + '"')
$claudeAdd = ($claudeParts -join ' ') + "`n"

if (Test-Path -LiteralPath $MuseTemplate) {
    $museContent = ([System.IO.File]::ReadAllText($MuseTemplate)) -replace '<path-to-helios-engine>', $EngineDir
} else {
    $museContent = "# Helios Engine - Muse Agent Instructions`n`nWorking directory: $EngineDir`n`nRead AGENTS.md, then run ``python tools/helios_cli.py status --pretty``.`n"
}

$readmeContent = @(
    '# Helios Engine - local agent configs'
    ''
    ('Generated for: `{0}`' -f $EngineDir)
    ('Python: `{0}` ({1})' -f $python.Command, $python.Version)
    ''
    'Files in this folder (already wired with absolute paths for this checkout):'
    ''
    '- `mcp.json`, `claude_mcp.json`, `hermes_mcp.json`, `cursor_mcp.json`: stdio MCP server entry (`mcpServers.helios`).'
    '- `opencode.json`: OpenCode local MCP config.'
    '- `codex_config.toml`: Codex CLI `[mcp_servers.helios]` block.'
    '- `muse_agent.md`: Muse instruction prompt with paths filled in.'
    '- `claude_mcp_add.txt`: one-line `claude mcp add` command.'
    ''
    'Workspace files at the repo root (`.mcp.json`, `.cursor/mcp.json`, `opencode.json`, `AGENTS.md`, `CLAUDE.md`)',
    'are auto-discovered when the agent opens the Helios checkout, so no copying is required',
    'for Claude Code, OpenCode, Cursor, Windsurf, Codex, Hermes, Muse, or Antigravity.',
    'Re-run with `-InstallGlobal` to merge Helios into user-level OpenCode/Cursor/Codex configs.'
) -join "`n"

$files = New-Object System.Collections.ArrayList
$outputs = @(
    @{ Name = 'mcp.json'; Content = $mcpConfig },
    @{ Name = 'claude_mcp.json'; Content = $mcpConfig },
    @{ Name = 'hermes_mcp.json'; Content = $mcpConfig },
    @{ Name = 'cursor_mcp.json'; Content = $mcpConfig },
    @{ Name = 'opencode.json'; Content = $opencodeConfig },
    @{ Name = 'codex_config.toml'; Content = $codexConfig },
    @{ Name = 'muse_agent.md'; Content = $museContent },
    @{ Name = 'claude_mcp_add.txt'; Content = $claudeAdd },
    @{ Name = 'README.md'; Content = $readmeContent }
)
foreach ($entry in $outputs) {
    $path = Join-Path $OutDir $entry.Name
    $status = Write-ConfigFile -Path $path -Content $entry.Content
    [void]$files.Add(@{ path = $path; status = $status })
    Write-Info ("{0} {1}" -f $status.ToUpperInvariant(), $entry.Name)
}

function Merge-JsonKey {
    param([string]$TargetPath, [string]$ContainerKey, [string]$EntryKey, [hashtable]$EntryValue)
    $obj = [ordered]@{}
    if (Test-Path -LiteralPath $TargetPath) {
        try {
            $raw = [System.IO.File]::ReadAllText($TargetPath)
            if (-not [string]::IsNullOrWhiteSpace($raw)) {
                $parsed = $raw | ConvertFrom-Json
                foreach ($p in $parsed.PSObject.Properties) { $obj[$p.Name] = $p.Value }
            }
        } catch {
            return 'skipped-invalid-json'
        }
    }
    $container = [ordered]@{}
    if ($obj.Contains($ContainerKey) -and $null -ne $obj[$ContainerKey]) {
        foreach ($p in $obj[$ContainerKey].PSObject.Properties) { $container[$p.Name] = $p.Value }
    }
    $container[$EntryKey] = $EntryValue
    $obj[$ContainerKey] = $container
    $jsonOut = $obj | ConvertTo-Json -Depth 12
    $parent = Split-Path -Parent $TargetPath
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $normalized = $jsonOut -replace "`r`n", "`n"
    if (Test-Path -LiteralPath $TargetPath) {
        $existing = [System.IO.File]::ReadAllText($TargetPath) -replace "`r`n", "`n"
        if ($existing -eq $normalized) { return 'unchanged' }
    }
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($TargetPath, $normalized, $utf8)
    return 'updated'
}

$globalInstalled = New-Object System.Collections.ArrayList
if ($InstallGlobal) {
    $homeDir = [Environment]::GetFolderPath('UserProfile')
    if (-not [string]::IsNullOrWhiteSpace($homeDir)) {
        $ocGlobal = Join-Path $homeDir '.config\opencode\opencode.json'
        $ocStatus = Merge-JsonKey -TargetPath $ocGlobal -ContainerKey 'mcp' -EntryKey 'helios' -EntryValue @{
            type = 'local'
            command = @($pyFwd) + $argsList
            enabled = $true
            environment = @{ PYTHONUNBUFFERED = '1' }
        }
        [void]$globalInstalled.Add(@{ agent = 'opencode'; path = $ocGlobal; status = $ocStatus })
        Write-Info ("GLOBAL {0} {1}" -f $ocStatus.ToUpperInvariant(), $ocGlobal)

        $curGlobal = Join-Path $homeDir '.cursor\mcp.json'
        $curStatus = Merge-JsonKey -TargetPath $curGlobal -ContainerKey 'mcpServers' -EntryKey 'helios' -EntryValue @{
            command = $pyFwd
            args = $argsList
            cwd = $engineFwd
            env = @{ PYTHONUNBUFFERED = '1' }
        }
        [void]$globalInstalled.Add(@{ agent = 'cursor'; path = $curGlobal; status = $curStatus })
        Write-Info ("GLOBAL {0} {1}" -f $curStatus.ToUpperInvariant(), $curGlobal)

        $codexDir = Join-Path $homeDir '.codex'
        if (Test-Path -LiteralPath $codexDir) {
            $codexGlobal = Join-Path $codexDir 'config.toml'
            $existingToml = if (Test-Path -LiteralPath $codexGlobal) { [System.IO.File]::ReadAllText($codexGlobal) } else { '' }
            if ($existingToml -match '(?m)^\[mcp_servers\.helios\]') {
                $cxStatus = 'unchanged-existing'
            } else {
                $sep = if ($existingToml.Length -gt 0 -and -not $existingToml.EndsWith("`n")) { "`n`n" } elseif ($existingToml.Length -gt 0) { "`n" } else { '' }
                $utf8 = New-Object System.Text.UTF8Encoding($false)
                [System.IO.File]::WriteAllText($codexGlobal, ($existingToml + $sep + $codexConfig + "`n"), $utf8)
                $cxStatus = 'updated'
            }
            [void]$globalInstalled.Add(@{ agent = 'codex'; path = $codexGlobal; status = $cxStatus })
            Write-Info ("GLOBAL {0} {1}" -f $cxStatus.ToUpperInvariant(), $codexGlobal)
        }
    }
}

$result = @{
    ok = $true
    engineDir = $EngineDir
    outDir = $OutDir
    python = @{ command = $python.Command; prefix = $python.Prefix; version = $python.Version }
    checks = $checks
    files = $files
}
if ($InstallGlobal) {
    $result['globalInstalled'] = $globalInstalled
}
Write-Info ("Done. Configs written to {0}" -f $OutDir)
Emit-Result $result 0

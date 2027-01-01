# Helios Engine — Prebuilt Windows x64 Download

Run **Helios Engine** right away with **no Visual Studio, CMake, or Vulkan SDK build required**.

## What's Included

| File | Purpose |
| :--- | :--- |
| `helios_engine.exe` | Full docked **Vulkan 1.3 + Hardware RT Editor** (Dear ImGui, ImGuizmo, Luau script debugger, live AI agent IPC) |
| `helios_runtime.exe` | Lightweight standalone player runtime (zero editor UI) used for exported games |
| `shaders/` | Precompiled SPIR-V shaders required by both executables |
| `Launch_Helios_Editor.bat` | One-click launcher (forwards CLI flags such as `--demo` or `--valley`) |

## Requirements

- **Windows 10 / 11 (x64)**
- **Vulkan 1.3 GPU driver** (`VK_KHR_ray_query` enables hardware ray tracing; raster fallback is built in)
- **Python 3.10+** *(optional, stdlib only — needed only for AI agent CLI/MCP tooling)*

## Quick Start

From `assets/windows/`:

```powershell
.\Launch_Helios_Editor.bat                 # Blank starter scene (default)
.\Launch_Helios_Editor.bat --demo          # Temple Courtyard showcase
.\Launch_Helios_Editor.bat --valley        # Sunlit Valley open-world showcase
```

Or run `helios_engine.exe` directly with flags:

```powershell
.\helios_engine.exe --scene ..\scenes\valley_demo.json
.\helios_engine.exe --play --valley --res 1600x900
```

## Controls

- **Viewport camera:** Hold `RMB` + `WASD` (`Q`/`E` down/up), scroll to zoom
- **Gizmos:** `W` move, `E` rotate, `R` scale
- **Play / Stop:** `F5` (in Play mode: `WASD`, `Shift` sprint, `Space` jump, `LMB` launch physics sphere)
- **Luau Script Debugger:** `F6` pause/continue, `F7` step into, `F8` step over, `Shift+F8` step out, `F9` toggle breakpoint at paused line
- **General:** `Ctrl+S` save, `Ctrl+Z` / `Ctrl+Y` undo/redo, `F11` fullscreen

## Use with Any AI Agent

OpenCode, Claude Code, Antigravity, Cursor, Windsurf, Codex CLI, Hermes, and Muse work out of the box with zero `pip install`:

1. From the repository root (`..\..\`), double-click **`Setup_AI_Agents.bat`** (or run `.\scripts\install_agents.ps1 -Force`).
   - Pass `-InstallGlobal` to also register Helios into your user-level OpenCode / Cursor / Codex configs so you can use Helios from any folder.
2. Verify Python, CLI, and MCP:
   ```powershell
   python tools\helios_cli.py doctor --pretty
   python tools\helios_cli.py status --pretty
   python tools\helios_cli.py scene lint assets\scenes\blank_starter.json
   ```
3. Launch or drive the editor from any agent — `tools/helios_cli.py` automatically falls back to `assets/windows/helios_engine.exe` when `build/Release/helios_engine.exe` isn't present.

See [`docs/AGENT_SETUP.md`](../../docs/AGENT_SETUP.md) for full per-agent setup instructions.

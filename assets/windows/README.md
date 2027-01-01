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
- **Built-in AI Assistant:** Click **`AI`** in the toolbar (or `View -> AI Assistant`), paste your **NVIDIA NIM** (`nvapi-...`) or **Hugging Face** (`hf_...`) API key (or set env vars `NVIDIA_API_KEY` / `HF_TOKEN`), pick an open-source model, or use **Offline Recipes** with zero keys.
- **General:** `Ctrl+S` save, `Ctrl+Z` / `Ctrl+Y` undo/redo, `F11` fullscreen

## Use with Any AI Agent

**OpenCode, Codex CLI, Antigravity, Claude Code, Muse Code, Grok Code, Gemini CLI, Cursor, Windsurf, VS Code Copilot, Roo/Cline, and Hermes** work out of the box with zero `pip install`:

1. Open the repo root (`..\..\`) directly — project configs (`.mcp.json`, `opencode.json`, `.codex/config.toml`, `.grok/config.toml`, `.gemini/settings.json`, `.muse/mcp.json`, `.cursor/mcp.json`, `.vscode/mcp.json`, `.roo/mcp.json`) are auto-discovered.
2. Or double-click **`..\..\Setup_AI_Agents.bat`** (add **`-AutoWire`** to auto-detect and merge Helios into installed agents globally).
2. Verify Python, CLI, and MCP:
   ```powershell
   python tools\helios_cli.py doctor --pretty
   python tools\helios_cli.py status --pretty
   python tools\helios_cli.py scene lint assets\scenes\blank_starter.json
   ```
3. Launch or drive the editor from any agent — `tools/helios_cli.py` automatically falls back to `assets/windows/helios_engine.exe` when `build/Release/helios_engine.exe` isn't present.

See [`docs/AGENT_SETUP.md`](../../docs/AGENT_SETUP.md) for full per-agent setup instructions.

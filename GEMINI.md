# GEMINI.md — Helios Engine (Gemini CLI / Antigravity)

Read [`AGENTS.md`](AGENTS.md) first for architecture, invariants, and the full agent workflow.
Antigravity workspace skill: [`.agents/skills/helios-engine/SKILL.md`](.agents/skills/helios-engine/SKILL.md).

## MCP Server (Auto-Discovered)
- `.gemini/settings.json` registers the local stdio **`helios`** MCP server (`python tools/helios_mcp.py`, **31 tools**, pure Python 3 stdlib — no `pip install`).
- Run `Setup_AI_Agents.bat -AutoWire` to merge Helios into `~/.gemini/settings.json` and `~/.gemini/antigravity/mcp_config.json` for global use from any folder.

## Prebuilt Windows Binary & Quick Commands
- Prebuilt editor/runtime live in `assets/windows/` (`Launch_Helios_Editor.bat`). `tools/helios_cli.py` uses `assets/windows/helios_engine.exe` automatically when `build/Release/` isn't built.
- Quick checks:
  - `python tools/helios_cli.py doctor --pretty`
  - `python tools/helios_cli.py status --pretty`
  - `python tools/helios_cli.py scene lint assets/scenes/blank_starter.json`
  - `python tools/helios_cli.py capture --valley --screenshot tests/out_valley.png --frames 90 --res 1920x1080`

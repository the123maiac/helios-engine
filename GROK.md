# GROK.md — Helios Engine

Read [`AGENTS.md`](AGENTS.md) first for architecture, directory ownership, invariants, and the full agent workflow.
For deep API specs see [`docs/AGENT_GUIDE.md`](docs/AGENT_GUIDE.md) and [`docs/scene.schema.json`](docs/scene.schema.json).

## MCP Server (Auto-Discovered)
- `.grok/config.toml` registers the local stdio **`helios`** MCP server (`python tools/helios_mcp.py`, **31 tools**, pure Python 3 stdlib — no `pip install`).
- Global setup: `grok mcp add helios -- python tools/helios_mcp.py` (or run `Setup_AI_Agents.bat -AutoWire`).

## Prebuilt Windows Binary (No Build Needed)
- Ready-to-run editor & runtime: `assets/windows/helios_engine.exe` and `assets/windows/helios_runtime.exe` (see [`assets/windows/README.md`](assets/windows/README.md)).
- `tools/helios_cli.py` automatically falls back to `assets/windows/helios_engine.exe` when `build/Release/` is absent.

## Quick CLI Commands
```powershell
python tools/helios_cli.py doctor --pretty
python tools/helios_cli.py status --pretty
python tools/helios_cli.py scene lint assets/scenes/blank_starter.json
python tools/helios_cli.py capture --valley --screenshot tests/out_valley.png --frames 90 --res 1920x1080
python tools/helios_cli.py playtest --valley --frames 60 --res 1280x720
```

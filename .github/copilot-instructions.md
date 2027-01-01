# Helios Engine — GitHub Copilot Instructions

Read [`AGENTS.md`](../AGENTS.md) first for architecture, invariants, and workflow conventions.

- `.vscode/mcp.json` auto-registers the **`helios`** stdio MCP server (`python tools/helios_mcp.py`, **31 tools**, pure Python 3 stdlib).
- CLI fallback: `python tools/helios_cli.py <subcommand>` (structured JSON stdout).
- Prebuilt Windows editor/runtime: `assets/windows/helios_engine.exe` and `assets/windows/helios_runtime.exe` (automatically used by `helios_cli.py` when `build/Release/` is missing).
- Run `python tools/helios_cli.py scene lint <scene.json>` for offline scene validation, and `Setup_AI_Agents.bat -AutoWire` to configure detected local AI agents globally.

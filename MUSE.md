# MUSE.md — Helios Engine (Muse / Muse Code)

Read [`AGENTS.md`](AGENTS.md) and [`tools_configs/muse_agent.md`](tools_configs/muse_agent.md) first for invariants, conventions, and the full MCP/CLI reference.

## MCP Server (Auto-Discovered)
- `.muse/mcp.json` launches the local stdio **`helios`** MCP server (`python tools/helios_mcp.py`, **31 tools**, pure Python 3 stdlib — no `pip install`).
- CLI fallback works anywhere: `python tools/helios_cli.py <subcommand>` (strict JSON on stdout, exit `0` on success).

## Prebuilt Windows Binary (No Build Needed)
- Ready-to-run binaries live in `assets/windows/` (`helios_engine.exe`, `helios_runtime.exe`, `shaders/`).
- Quick verification:
  - `python tools/helios_cli.py doctor --pretty`
  - `python tools/helios_cli.py status --pretty`
  - `python tools/helios_cli.py scene lint assets/scenes/blank_starter.json`

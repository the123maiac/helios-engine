# Helios Engine — AI Agent Setup Guide

Connect **Helios Engine** to any major AI coding agent using either the zero-dependency **MCP stdio server** (`tools/helios_mcp.py`, Python 3 stdlib only — no `pip install`) or the **JSON-first CLI** (`tools/helios_cli.py`).

All project paths below are relative to `<path-to-helios-engine>`. Templates in `tools_configs/` use `<path-to-helios-engine>` placeholders — replace them with the absolute path to your checkout before use, and run CLI commands from the repository root. Global flags such as `--pretty` and `--config <Release|Debug|RelWithDebInfo>` are accepted before or after the subcommand.

> **Safety / Scope:** Keep all Helios files strictly inside `engine/`. All configs in this repository are self-contained inside `engine/`; copy templates from `tools_configs/` only if you want global user-level integration.

---

## Quick Verification (Any Agent / Shell)

From `engine/`:

```powershell
python tools/helios_cli.py doctor --pretty
python tools/helios_cli.py status --pretty
```

---

## 1. Antigravity (AGY)

1. **Workspace Skill (automatic):** Open `engine/` as your workspace — AGY auto-discovers `.agents/skills/helios-engine/SKILL.md` and `AGENTS.md`.
2. **MCP Server:** Point AGY's MCP configuration to `engine/tools/helios_mcp.py` (matching `.mcp.json`):
   ```json
   {
     "mcpServers": {
       "helios": {
         "command": "python",
         "args": ["tools/helios_mcp.py"],
         "cwd": "<path-to-helios-engine>"
       }
     }
   }
   ```
3. **Zero-config CLI fallback:** Run `python tools/helios_cli.py <subcommand>` directly from shell tools (every command outputs structured JSON).

---

## 2. Claude Code

1. Open Claude Code inside `<path-to-helios-engine>\`.
2. **`CLAUDE.md`** (references `AGENTS.md`) and **`.mcp.json`** are auto-discovered inside `engine/`.
3. Approve the project `helios` MCP server when prompted (or run `claude mcp list` to verify).
4. **CLI fallback:** `python tools/helios_cli.py ...` works with zero MCP approval.

To register manually instead of using `.mcp.json`:

```powershell
claude mcp add helios -- python "<path-to-helios-engine>\tools\helios_mcp.py"
```

---

## 3. OpenAI Codex CLI

1. Open Codex CLI inside `<path-to-helios-engine>\`. **`AGENTS.md`** is auto-loaded.
2. **MCP Server:** Copy the `[mcp_servers.helios]` block from `tools_configs/codex_config.toml` into `~/.codex/config.toml`:
   ```toml
   [mcp_servers.helios]
   command = "python"
   args = ["<path-to-helios-engine>\\tools\\helios_mcp.py"]
   cwd = "<path-to-helios-engine>"
   ```
3. **CLI fallback:** Invoke `python tools/helios_cli.py <cmd>` directly in Codex shell commands.

---

## 4. OpenCode

1. Open OpenCode inside `<path-to-helios-engine>\`.
2. **`opencode.json`** is auto-loaded, registering both `"instructions": ["AGENTS.md"]` and the local stdio `helios` MCP server (`python tools/helios_mcp.py`).
3. **CLI fallback:** Run `python tools/helios_cli.py <cmd>` in OpenCode's bash/powershell tool.

---

## 5. Hermes Agent

1. Open Hermes Agent with working directory `<path-to-helios-engine>\`. **`AGENTS.md`** provides automatic workspace instructions.
2. **MCP Server:** Merge `tools_configs/hermes_mcp.json` into your Hermes MCP config (stdlib stdio JSON-RPC 2.0, negotiates protocol `2024-11-05` / `2025-03-26`, logs strictly to `stderr`):
   ```json
   {
     "mcpServers": {
       "helios": {
         "command": "python",
         "args": ["<path-to-helios-engine>\\tools\\helios_mcp.py"],
         "cwd": "<path-to-helios-engine>"
       }
     }
   }
   ```
3. **CLI fallback:** Run `python tools/helios_cli.py <cmd>`.

---

## 6. Muse

1. Load **`tools_configs/muse_agent.md`** (or `AGENTS.md`) as Muse's workspace instruction file with cwd `<path-to-helios-engine>\`.
2. **MCP Server:** Add `python tools/helios_mcp.py` as a local stdio MCP server with `cwd` set to `<path-to-helios-engine>`.
3. **CLI fallback:** Use `python tools/helios_cli.py <cmd>` — returns machine-readable JSON on stdout with exit code `0` on success and non-zero on failure.

---

## How Live IPC Works (No Sockets, No Firewall Prompts)

When the editor launches interactively (or via `python tools/helios_cli.py launch`), it listens on a local file mailbox (default `.helios/ipc/`):

- `state.json` — written by the engine ~2×/second (and on start/command/shutdown with `"running": false`) with live entity list, camera, FPS/GPU stats, and `RenderSettings`.
- `cmd.json` — atomically written (tmp + rename) by `helios_cli.py live ...` or `helios_mcp.py` (`helios_live_command`). Supports single command or array; removed by the engine after parsing.
- `result.json` — written by the engine after executing `cmd.json` on the main thread (`cmd`, `ok`, `message`, `data`, optional `reqId`).

Automated `--screenshot` / `--frames` / `--batch-commands` runs disable IPC automatically unless `--agent-ipc <dir>` is explicitly passed, and interactive launches accept `--no-ipc` to opt out — so parallel agent runs never collide.

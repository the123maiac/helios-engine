# CLAUDE.md — Helios Engine 3.0

Read [`AGENTS.md`](AGENTS.md) first for architecture, directory ownership, invariants, and the full agent workflow.
For deep API specs see [`docs/AGENT_GUIDE.md`](docs/AGENT_GUIDE.md) and [`docs/scene.schema.json`](docs/scene.schema.json). Planned work is tracked in [`ROADMAP.md`](ROADMAP.md), with editor assistant and beginners guide designs in [`docs/EDITOR_ASSISTANT_PLAN.md`](docs/EDITOR_ASSISTANT_PLAN.md) and [`docs/BEGINNERS_GUIDE_PLAN.md`](docs/BEGINNERS_GUIDE_PLAN.md).

## Quick Command Sheet (run from `engine/`)

| Task | Command |
|---|---|
| Health check | `python tools/helios_cli.py doctor --pretty` |
| Install prerequisites | `.\scripts\install.ps1 -DryRun` then `.\scripts\install.ps1 -Yes` |
| Generate agent configs | `.\scripts\install_agents.ps1 -Force` (writes `.helios/agent-configs/`) |
| Build Editor + Runtime | `python tools/helios_cli.py build --config Release` *(or `./scripts/build.ps1`)* |
| Shaders + Vulkan validation | `python tools/helios_cli.py validate --valley` |
| List live assets & clips | `python tools/helios_cli.py assets` |
| Terrain / Foliage / Arch | `python tools/helios_cli.py world terrain\|foliage\|architecture ...` |
| Prefabs | `python tools/helios_cli.py prefab list\|save\|spawn ...` |
| Offline scene lint | `python tools/helios_cli.py scene lint <scene.json>` *(no binary/GPU needed)* |
| Create Luau script | `python tools/helios_cli.py script create assets/scripts/<name>.luau --template spin` (or `--content "..."` / `--content-file <path>`) |
| Attach Luau script | `python tools/helios_cli.py script attach <scene.json> --entity <name> --script assets/scripts/<name>.luau` |
| Capture Valley / Demo | `python tools/helios_cli.py capture --valley --screenshot tests/out_valley.png --frames 90 --res 1920x1080` |
| Automated Playtest Audit | `python tools/helios_cli.py playtest --valley --frames 60 --res 1280x720` |
| Export Standalone Game | `python tools/helios_cli.py export-game --scene <path> --out-dir dist/Game --title Game` |
| Live Editor IPC | `python tools/helios_cli.py launch --valley` -> `live state` / `spawn` / `undo` / `redo` / `screenshot` / `quit` |
| Disk budget check (< 50 GB) | `./scripts/check_disk.ps1` |

## MCP Integration

`.mcp.json` launches `python tools/helios_mcp.py` (**31 tools**, pure Python 3 stdlib, zero pip installs). Approve the `helios` server in Claude Code to use `helios_*` tools directly (including `helios_scene_lint`, `helios_script_attach`, `helios_generate_terrain`, `helios_scatter_foliage`, `helios_build_architecture`, `helios_save_prefab`, `helios_spawn_prefab`, `helios_undo`, `helios_redo`, `helios_playtest_audit`, `helios_export_game`). Run `.\scripts\install_agents.ps1` to generate absolute-path configs under `.helios/agent-configs/`.

## Key Rules

- Scope ALL edits strictly inside `engine/` (never touch parent workspace files).
- Default startup is the blank studio grid scene; use `--valley` (Open-World Valley RT showcase) or `--demo` (Temple Courtyard).
- Never add vendor-only Vulkan extensions (`VK_NV_*`, `VK_AMD_*`). Target Vulkan 1.3 + C++20 with graceful non-RT fallback.
- Always run `validate` (0 errors/warnings) and visually inspect captured PNGs after rendering/shader/scene changes.

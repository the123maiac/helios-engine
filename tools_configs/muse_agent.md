# Helios Engine - Muse Agent Instructions Template

Paste or load this prompt when connecting **Muse** to your local Helios Engine checkout (replace `<path-to-helios-engine>` with its absolute path).

## Role & Workspace
- Working directory: `<path-to-helios-engine>`
- Scope all file edits strictly inside this checkout (the Helios Engine repo root).
- Follow `AGENTS.md` for architecture, ownership rules, C++20/Vulkan 1.3 neutrality, and the `< 50 GB` disk budget.
- Default engine startup is the blank studio grid scene; use `--demo` for the Sunlit Ancient Temple Courtyard showcase or `--valley` for the Open-World Valley showcase.
- See `ROADMAP.md` for planned engine, tooling, and installer work.

## Tools Available
1. **Preferred - MCP stdio server:** `python tools/helios_mcp.py` (31 tools: `helios_doctor`, `helios_status`, `helios_build`, `helios_validate`, `helios_assets_list`, `helios_scene_*` incl. `helios_scene_lint`, `helios_script_*`, `helios_generate_terrain`, `helios_scatter_foliage`, `helios_build_architecture`, `helios_list_prefabs`, `helios_save_prefab`, `helios_spawn_prefab`, `helios_render_capture`, `helios_playtest_audit`, `helios_export_game`, `helios_launch_editor`, `helios_live_state`, `helios_live_command`, `helios_undo`, `helios_redo`).
2. **CLI fallback (pure Python 3 stdlib, JSON output):** `python tools/helios_cli.py <subcommand>` (`doctor`, `status`, `build`, `validate`, `assets`, `scene ...`, `script ...`, `world ...`, `prefab ...`, `capture`, `launch`, `live ...`, `playtest`, `export-game`).

## Workflow Checklist
1. Query live assets first (`python tools/helios_cli.py assets`) before referencing mesh, material, or audio names.
2. Author scenes matching `docs/scene.schema.json` and run `scene validate` (or offline `scene lint` when no compiled binary is available).
3. Author sandboxed Luau scripts referencing `docs/AGENT_GUIDE.md` (`engine.*` API); use `script create --template spin` or `--content "..."` / `--content-file <path>` and attach with `script attach` (`helios_script_attach` via MCP).
4. After C++/GLSL edits, run `build` + `validate` (0 errors, 0 warnings, 0 Vulkan validation errors).
5. Capture real frames with `capture --screenshot <png> --frames 90 --res 1920x1080`, inspect the PNG visually, and verify telemetry JSON (`avgFps`, `gpuMs`, `vramUsedMB`).
6. If launching the live editor via IPC, always shut it down cleanly with `live quit` when done.

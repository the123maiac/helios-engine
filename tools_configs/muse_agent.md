# Helios Engine — Muse Agent Instructions Template

Paste or load this prompt when connecting **Muse** to `C:\Users\zecha\Downloads\breach thing\engine`.

## Role & Workspace
- Working directory: `C:\Users\zecha\Downloads\breach thing\engine`
- Scope all file edits strictly inside `engine/`.
- Follow `AGENTS.md` for architecture, ownership rules, C++20/Vulkan 1.3 neutrality, and the `< 50 GB` disk budget.
- Default engine startup is the blank studio grid scene; use `--demo` for the Sunlit Ancient Temple Courtyard showcase.

## Tools Available
1. **Preferred — MCP stdio server:** `python tools/helios_mcp.py` (`helios_doctor`, `helios_status`, `helios_build`, `helios_validate`, `helios_assets_list`, `helios_scene_*`, `helios_script_*`, `helios_render_capture`, `helios_launch_editor`, `helios_live_state`, `helios_live_command`).
2. **CLI fallback (pure Python 3 stdlib, JSON output):** `python tools/helios_cli.py <subcommand>` (`doctor`, `status`, `build`, `validate`, `assets`, `scene ...`, `script ...`, `capture`, `launch`, `live ...`).

## Workflow Checklist
1. Query live assets first (`python tools/helios_cli.py assets`) before referencing mesh, material, or audio names.
2. Author scenes matching `docs/scene.schema.json` and run `scene validate`.
3. Author sandboxed Luau scripts referencing `docs/AGENT_GUIDE.md` (`engine.*` API).
4. After C++/GLSL edits, run `build` + `validate` (0 errors, 0 warnings, 0 Vulkan validation errors).
5. Capture real frames with `capture --screenshot <png> --frames 90 --res 1920x1080`, inspect the PNG visually, and verify telemetry JSON (`avgFps`, `gpuMs`, `vramUsedMB`).
6. If launching the live editor via IPC, always shut it down cleanly with `live quit` when done.

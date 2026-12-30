---
name: helios-engine
description: Build, validate, script, generate terrain/foliage/architecture, playtest, export standalone games, and visually test scenes in Helios Engine 3.0 (custom C++20 + Vulkan 1.3 engine with Hardware RT, TSR, clustered lighting, meshlets, skeletal animation, Jolt physics, and Luau scripting).
---

# Helios Engine 3.0 Skill

Use this skill whenever working inside `engine/` to build worlds, author Luau scripts/prefabs, tune RT/TSR/PBR shaders, run automated playtest audits, export standalone games (`helios_runtime.exe`), or drive a live editor via IPC.

Read `AGENTS.md` for ownership/invariants and `docs/AGENT_GUIDE.md` for full ECS, `RenderSettings`, IPC, and Luau `engine.*` specs.

## Interface Priority

1. **MCP tools** (`31` `helios_*` tools from `tools/helios_mcp.py`, including `helios_scene_lint`, `helios_script_create`, and `helios_script_attach`) when connected.
2. **CLI** (`python tools/helios_cli.py <cmd>`) — JSON output, zero pip deps.
3. **Scripts / binaries** (`./scripts/install.ps1`, `./scripts/install_agents.ps1`, `./scripts/build.ps1`, `./scripts/export_game.ps1`, `./scripts/check_disk.ps1`, `./build/Release/helios_engine.exe`, `./build/Release/helios_runtime.exe`).

## Core Workflows

### 1. Preflight & Live Catalog
```powershell
python tools/helios_cli.py doctor --pretty
python tools/helios_cli.py assets
python tools/helios_cli.py prefab list
```
Always pull exact mesh, material, animation clip, prefab, and audio clip names from `assets` / `prefab list`.

### 2. AI World-Builder & Scene Assembly
```powershell
python tools/helios_cli.py scene create assets/scenes/world.json --template blank
python tools/helios_cli.py world terrain --scene assets/scenes/world.json --style valley --size 120 --max-height 14 --seed 42
python tools/helios_cli.py world foliage --scene assets/scenes/world.json --mesh GrassTuft --material FoliageGrass --density 1.0 --radius 45
python tools/helios_cli.py world architecture --scene assets/scenes/world.json --style lantern_alley --count 6
python tools/helios_cli.py prefab spawn assets/prefabs/sentinel_npc.prefab.json --scene assets/scenes/world.json --pos 0,0,-6
python tools/helios_cli.py script create assets/scripts/custom.luau --content "function onStart(e) end"
python tools/helios_cli.py script attach assets/scenes/world.json --entity HeroRelic --script assets/scripts/custom.luau
python tools/helios_cli.py scene validate assets/scenes/world.json
python tools/helios_cli.py scene lint assets/scenes/world.json   # offline, no binary/GPU
```

### 3. Build, Validate & Playtest Audit
```powershell
python tools/helios_cli.py build --config Release
python tools/helios_cli.py validate --valley
python tools/helios_cli.py playtest --valley --frames 60 --res 1280x720 --screenshot tests/out_playtest.png
./scripts/check_disk.ps1
```
Pass bar: **0 build errors, 0 shader warnings, 0 Vulkan validation errors, `passed: true` playtest audit, `< 50 GB` total disk**.

### 4. Visual Capture & Standalone Export
```powershell
python tools/helios_cli.py capture --valley --screenshot tests/out_valley.png --frames 90 --res 1920x1080
python tools/helios_cli.py export-game --scene assets/scenes/world.json --out-dir dist/WorldGame --title "WorldGame"
```
Inspect saved PNGs visually and verify `avgFps`, `gpuMs`, `rtEnabled`, `vramUsedMB`, and exported folder size (`< 50 MB` target).

### 5. Live Editor IPC (Zero Sockets / Zero Firewall Prompts)
```powershell
python tools/helios_cli.py launch --valley
python tools/helios_cli.py live state
python tools/helios_cli.py live setting --key qualityPreset --value 3
python tools/helios_cli.py live undo
python tools/helios_cli.py live redo
python tools/helios_cli.py live screenshot tests/out_live.png
python tools/helios_cli.py live quit
```

## Guardrails
- Keep all changes strictly inside `engine/`.
- Never add vendor-only Vulkan extensions (`VK_NV_*`, `VK_AMD_*`).
- Always send `live quit` when finishing automated IPC sessions.

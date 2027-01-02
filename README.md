# Helios Engine

A from-scratch 3D game engine written in **C++20** on **Vulkan 1.3**, with hardware ray tracing, a docked editor, a tiny standalone runtime, and first-class tooling for AI coding agents.

Developed and tested on an Intel Arc B580 (Windows 11, Ryzen 5 5600X). It uses only vendor-neutral Vulkan extensions, with a raster fallback when ray tracing is unavailable.

> **Status:** active hobby project. Windows + MSVC only for now. Expect rough edges.

## Prebuilt Windows Download (No Build Needed)

Ready-to-run Windows x64 binaries (`helios_engine.exe`, `helios_runtime.exe`, precompiled `shaders/`, and `Launch_Helios_Editor.bat`) are bundled directly in **[`assets/windows/`](assets/windows/README.md)** — download the repo and launch immediately with no Visual Studio or Vulkan SDK required:

```powershell
.\assets\windows\Launch_Helios_Editor.bat --valley
```

## Releases & Packages

Tagged releases (`vX.Y.Z`) automatically build and publish downloadable archives and GitHub Packages via [`.github/workflows/release.yml`](.github/workflows/release.yml):

- **GitHub Releases** — download from the repo **Releases** page:
  - `HeliosEngine-vX.Y.Z-win64.zip` — Full Vulkan 1.3 + Hardware RT Editor, standalone runtime, precompiled shaders, scenes, scripts, and AI agent configs
  - `HeliosRuntime-vX.Y.Z-win64.zip` — Lightweight standalone Windows x64 player runtime + shaders
  - `HeliosAgentToolkit-vX.Y.Z-any.zip` — Cross-platform zero-dependency AI agent CLI, MCP server, schemas, and configs
  - `SHA256SUMS.txt` — SHA-256 checksums for all archives
- **Container Package (GHCR):**
  ```bash
  docker run --rm ghcr.io/the123maiac/helios-engine-tools:latest doctor --pretty
  ```
- **npm Package (GitHub Packages — `@the123maiac/helios-engine`):**
  ```bash
  npm config set @the123maiac:registry https://npm.pkg.github.com
  npm install -g @the123maiac/helios-engine
  helios-engine download ./helios-win64   # fetch latest Windows x64 release zip
  helios-mcp                              # launch stdio MCP server
  ```
- **Package locally or cut a release:**
  ```powershell
  .\scripts\package_release.ps1 -Version 3.3.0 -UsePrebuilt
  git tag -a v3.3.0 -m "Helios Engine v3.3.0"
  git push origin v3.3.0
  ```

## Features

**Rendering**
- Bindless deferred PBR with a 5-target G-Buffer and GPU-driven culling (frustum + Hi-Z occlusion + meshlet clusters)
- Hardware ray tracing via `VK_KHR_ray_query`: soft sun shadows, reflections, 1-bounce diffuse GI with a spatial-temporal denoiser (raster fallback included)
- Clustered many-light shading (16x9x24 froxels, up to 512 dynamic lights)
- 4-cascade 4096² soft shadows (PCSS), GTAO, SSGI, SSR, volumetric fog and god-rays
- Procedural Rayleigh/Mie sky with volumetric clouds and baked IBL (1024² sky, GGX prefilter)
- Temporal anti-aliasing plus a temporal super-resolution upscaler (Native / TSR / CAS)
- Auto-exposure, bloom, AgX / ACES tonemapping
- Compute vertex skinning and GPU-instanced, wind-animated foliage

**Engine and gameplay**
- Custom sparse-set ECS with hierarchy, JSON scene serialization, undo/redo and `.prefab.json` prefabs
- Jolt Physics: rigid bodies, character controller, heightfield terrain, joints, buoyancy, raycasts
- miniaudio with procedural clips, spatial audio, reverb zones and occlusion
- Luau scripting with hot reload (`engine.*` API: entities, physics, raycast, prefabs, HUD, camera shake, animation)
- Procedural terrain, foliage scattering and a skeletal animation system
- Open-world voxel core (`src/systems/open_world.*`): customizable block types, biomes, deterministic chunk generation (hills/mountains/caves/ores/trees), chunk streaming with LOD rings, greedy meshing with baked AO/face shading, draw-pass grouping, a dirty-only mesh cache and frustum culling — configured from `assets/world/default_open_world.json`, previewed with `world voxel` (renderer/editor integration is the next slice; see `docs/OPEN_WORLD.md`)

**Editor** (Dear ImGui docking + ImGuizmo)
- Viewport with gizmos and picking, Outliner, Inspector, Content Browser
- Environment and post-FX panel, material editor, sequencer, GPU profiler, console
- Script Debugger panel: breakpoints, call stack, frame locals/upvalues, runtime errors, step into/over/out and pause/continue over Luau's built-in debug hooks
- Built-in **AI Assistant** panel (right dock / toolbar `AI` button): live **SSE token streaming**, 4 modes (**Builder**, **Luau Coder**, **LookDev**, **Debugger**), premade **NVIDIA NIM** (`nvapi-...`) & **Hugging Face** (`hf_...`) open-source model integration (**Kimi K3.1 Pro**, **Mistral Large 4**, **Nemotron 3 Ultra**, **DeepSeek V4**, **live `/v1/models` catalog browser**, latency test) + rich **Offline Recipes**, deep live camera/script/console context, custom material & scene commands (`create_material`, `focus_entity`, `duplicate_entity`), multi-line composer (`Ctrl+Enter`), and per-action undoable Proposal Cards (`Apply Selected` / `Discard`)
- Compact status bar with mode/undo-readiness and debug pause location, plus debugger transport controls in the toolbar and View/Tools menus

**Tiny footprint**
- Editor executable is about 5 MB. The exported standalone game folder is about 5.4 MB.
- Everything is generated procedurally at startup. There are no large asset downloads.

## Build

Requirements (Windows x64): Visual Studio 2022 Build Tools (C++ workload + Windows SDK), CMake, Ninja, and the [Vulkan SDK](https://vulkan.lunarg.com/). A GPU with Vulkan 1.3 support is required, and ray-query support is needed for the ray-tracing path.

```powershell
.\scripts\install.ps1 -DryRun      # preview missing prerequisites (winget)
.\scripts\install.ps1 -Yes         # install VS Build Tools, CMake, Ninja, Vulkan SDK, Python 3
.\scripts\build.ps1                # builds helios_engine (editor) and helios_runtime
.\scripts\build.ps1 -Config Debug
.\scripts\build.ps1 -ShadersOnly
```

`scripts/install.ps1` is idempotent, detects what is already present, and never edits the repository. `scripts/install_agents.ps1` writes ready-to-use local agent configs (Claude/Antigravity, OpenCode, Codex, Hermes, Muse) into `.helios/agent-configs/` with absolute paths and self-tests the CLI and MCP server.

Dependencies (GLFW, GLM, volk, VMA, nlohmann_json, stb, tinygltf, Dear ImGui, ImGuizmo, JoltPhysics, miniaudio, Luau) are fetched shallowly by CMake on first configure.

## Run

```powershell
.\build\Release\helios_engine.exe            # blank scene (default)
.\build\Release\helios_engine.exe --demo     # Temple Courtyard showcase
.\build\Release\helios_engine.exe --valley   # open-world Sunlit Valley (terrain, foliage, animated guardian)
.\build\Release\helios_engine.exe --scene assets\scenes\blank_starter.json
```

**Controls:** hold `RMB` + `WASD/Q/E` to fly, `W/E/R` gizmos, `F5` Play/Stop, `F6` Pause/Continue scripts, `F7` Step Into, `F8` Step Over, `Shift+F8` Step Out, `F9` toggle breakpoint at the paused line, `Ctrl+S` save, `Ctrl+Z`/`Ctrl+Y` undo/redo, `F11` fullscreen. In Play mode: `WASD`, `Shift`, `Space`, and left-click launches a physics sphere.

Useful flags: `--screenshot <png> --frames N`, `--res WxH`, `--time-of-day <0-24>`, `--camera x,y,z,yawDeg,pitchDeg`, `--play`, `--validation`, `--json-report <path>`.

## Export a standalone game

```powershell
.\scripts\export_game.ps1 -Scene assets\scenes\valley_demo.json -OutDir dist\MyGame -Title "My Game"
```

This produces a small folder with `helios_runtime.exe` (no editor UI), the compiled shaders and only the assets the scene needs.

## Working with AI agents

Helios is designed to be driven by agents such as Antigravity, Claude Code, Codex, OpenCode, Hermes and Muse. No `pip install` is needed.

- `tools/helios_cli.py`: JSON-first CLI (`doctor`, `build`, `assets`, `scene`, `script`, `capture`, `world`, `prefab`, `live`, `playtest`, `export-game`)
- `tools/helios_mcp.py`: stdio MCP server exposing 31 tools, including `helios_scene_lint` for offline scene checks
- Offline workflow: `scene lint` validates scene JSON and `model validate <file.glb>` checks GLB/glTF structure, triangles and bounds without a compiled binary or GPU; `script create --content` / `--content-file` and `script attach` author and wire Luau scripts
- Installers: `scripts/install.ps1` (toolchain via winget) and `scripts/install_agents.ps1` (local agent configs under `.helios/agent-configs/`)
- Live IPC: a file mailbox (`.helios/ipc/cmd.json` to `result.json` and `state.json`) for controlling a running editor, with no sockets
- Headless flags: `--list-assets`, `--validate-scene`, `--export-blank`, `--export-demo`, `--batch-commands`
- Debugger automation: `--batch-commands` and live IPC expose `debug_state`, `debug_set_breakpoints`, `debug_add_breakpoint`, `debug_clear_breakpoints`, `debug_pause`, `debug_continue`, `debug_step`, `debug_abort` and `debug_clear_errors` for deterministic script debugging
- Scene format: JSON with a schema in `docs/scene.schema.json`

`scene validate` also works without a compiled binary: it structurally checks ids, parents, transforms, and render settings on any OS (asset names are only verified by the engine check).

See [`AGENTS.md`](AGENTS.md), [`docs/AGENT_GUIDE.md`](docs/AGENT_GUIDE.md), [`docs/AGENT_SETUP.md`](docs/AGENT_SETUP.md) and [`ROADMAP.md`](ROADMAP.md). Zero-config project files are auto-discovered across all major agents:

| AI Agent | Auto-Discovered Config |
| :--- | :--- |
| **OpenCode** | `opencode.json` + `AGENTS.md` |
| **Codex CLI** | `.codex/config.toml` + `AGENTS.md` |
| **Antigravity / Gemini CLI** | `.gemini/settings.json` + `GEMINI.md` + `.agents/skills/helios-engine/SKILL.md` |
| **Claude Code** | `.mcp.json` + `CLAUDE.md` |
| **Muse / Muse Code** | `.muse/mcp.json` + `MUSE.md` + `tools_configs/muse_agent.md` |
| **Grok Code / Grok CLI** | `.grok/config.toml` + `GROK.md` |
| **Cursor / Windsurf** | `.cursor/mcp.json` + `.cursor/rules/helios-engine.mdc` + `.windsurfrules` |
| **VS Code Copilot / Roo / Cline** | `.vscode/mcp.json` + `.github/copilot-instructions.md` + `.roo/mcp.json` + `.clinerules` |
| **Hermes / Any other agent** | `tools_configs/hermes_mcp.json` / `python tools\helios_cli.py <cmd>` (auto-uses `assets/windows/helios_engine.exe` if unbuilt) |

Run **`Setup_AI_Agents.bat`** for local absolute-path configs, or **`Setup_AI_Agents.bat -AutoWire`** (`.\scripts\install_agents.ps1 -Force -InstallGlobal`) to auto-detect and merge Helios into installed agents globally.

Planned editor features are designed in [`docs/EDITOR_ASSISTANT_PLAN.md`](docs/EDITOR_ASSISTANT_PLAN.md) and [`docs/BEGINNERS_GUIDE_PLAN.md`](docs/BEGINNERS_GUIDE_PLAN.md).

## Learn & Build Games

- **[`docs/BEGINNERS_GUIDE.md`](docs/BEGINNERS_GUIDE.md)** — Step-by-step guide from launching the editor to exporting a ~5.5 MB standalone game
- **[`docs/LUAU_API.md`](docs/LUAU_API.md)** — Full `engine.*` Luau scripting, physics (`overlapSphere`, `isPlayerGrounded`, `setGravity`, `spawnDynamicBox`), and multiplayer API reference
- **[`docs/MULTIPLAYER_GUIDE.md`](docs/MULTIPLAYER_GUIDE.md)** — Multi-peer LAN UDP + internet room relay server ([`tools/helios_relay.py`](tools/helios_relay.py))
- **[`assets/scenes/arena_starter.json`](assets/scenes/arena_starter.json)** (`File -> Open Playable Arena Example`) — Complete **Solar Arena** game example with collectibles, jump pad, stacked physics crates, HUD, and `[H]` Host / `[J]` Join multiplayer

```powershell
.\Setup_AI_Agents.bat
python tools\helios_cli.py doctor --pretty
python tools\helios_cli.py scene lint assets\scenes\blank_starter.json
.\scripts\install_agents.ps1
```

## Project layout

```
src/core/       application, ECS, scene I/O, undo, prefabs, agent bridge
src/renderer/   Vulkan context, render passes, ray tracing, mesh/texture management
src/shaders/    GLSL 460 (compute, graphics, ray query)
src/systems/    physics, audio, scripting, procedural assets, terrain, animation
src/editor/     ImGui editor
assets/         scenes, prefabs, Luau scripts
tools/          CLI and MCP server
scripts/        installers, build, disk check, game export
docs/           agent guide, agent setup, scene schema
```

## Roadmap

See [`ROADMAP.md`](ROADMAP.md) for shipped v3.0 capabilities and planned work across agent tooling, content validation, rendering, scripting, editor workflow, and distribution.

## Performance

Measured on an Intel Arc B580 at 1920x1080 with ray tracing on: roughly 120-230 FPS across the demo scenes (about 1.6-4.5 ms GPU). Details are in `tests/v3_verification_report.md`.

## License

No license has been chosen yet, so all rights are reserved by default. Third-party libraries keep their own licenses.

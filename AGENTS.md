# Helios Engine 3.0 — Agent Instructions

**Helios Engine** is a custom, vendor-neutral **C++20 + Vulkan 1.3** real-time 3D game engine featuring **Hardware Ray Tracing** (`VK_KHR_ray_query` + `VK_KHR_acceleration_structure`: RT soft shadows, reflections, 1-bounce GI with À-trous wavelet denoiser, automatic raster fallback), **Clustered Lighting** (512 lights / 3456 froxels), **Meshlet Culling**, **Helios TSR / CAS Upscaling**, **GPU Vertex Skinning**, **Wind-Swaying Foliage Instancing**, **Procedural Terrain** (Jolt `HeightFieldShape` + buoyancy + joints), **Schroeder Reverb + Wall-Occlusion Audio**, **Sandboxed Hot-Reloaded Luau Scripting**, **100-level Undo/Redo**, **Prefabs**, **Material Editor & Sequencer**, and a standalone **`helios_runtime.exe`** exporter (`< 50 MB` per exported game).

- **Default startup:** Clean blank studio grid scene (`SunLight` + `Ground` floor at `y = 0`).
- **Showcase demos:** Pass `--valley` (Sunlit Open-World Valley: RT, foliage, 32 lanterns, skeletal Sentinel Guardian, pavilion reverb zone) or `--demo` (Sunlit Ancient Temple Courtyard).
- **Coordinate system:** Right-handed, **Y-up**, meters, radians internally (degrees in UI and JSON).
- **Hard disk budget:** Keep toolchain + source + build + assets **well under 50 GB** (~7.0 GB currently).
- **GPU neutrality:** Pure Vulkan 1.3 — **never** require vendor-only `VK_NV_*` / `VK_AMD_*` extensions.

## Directory & Ownership Map

| Path | Responsibility |
|---|---|
| `src/core/` | ECS (`Registry`), `types.hpp`, `interfaces.hpp`, `SceneSerializer`, `UndoStack`, `PrefabSystem`, `Window`, `Application`, `agent_bridge` |
| `src/main.cpp` / `src/runtime_main.cpp` | Editor binary (`helios_engine.exe`) and standalone player binary (`helios_runtime.exe`, `HELIOS_RUNTIME_ONLY`) |
| `src/renderer/` | Vulkan 1.3 context, hardware RT (`ray_tracing.*`), VMA, render graph, `gpu_abi.hpp`, bindless `MeshManager` + glTF, `IblBaker`, clustered/meshlet/skinning/foliage/TSR deferred PBR `Renderer` |
| `src/shaders/` | 34 GLSL 460 compute/vert/frag shaders (`common/`, `ibl/`, `cull/`, `shadow/`, `gbuffer/`, `lighting/`, `post/`) |
| `src/systems/` | Jolt physics (`physics.*`), terrain/foliage (`terrain_foliage.*`), open-world voxel core (`open_world.*`: blocks/biomes/chunk streaming/LOD/greedy meshing+AO/mesh cache/frustum culling, see `docs/OPEN_WORLD.md`), skeletal animation (`animation.*`), miniaudio reverb/occlusion (`audio.*`), Luau VM (`scripting.*`), procedural PBR assets & scenes (`procedural_assets.*`) |
| `src/editor/` | Pure ImGui docking + ImGuizmo UI (`editor.hpp/.cpp`) incl. Material Editor & Sequencer — no Vulkan headers |
| `assets/scenes/` | Scene JSON files (`blank_starter.json`, `temple_courtyard.json`, etc.) |
| `assets/prefabs/` | Reusable `.prefab.json` hierarchies (`brazier`, `lantern_post`, `crate_stack`, `sentinel_npc`) |
| `assets/scripts/` | Hot-reloaded Luau scripts (`.luau`) |
| `tools/` | Zero-dependency Python 3 stdlib CLI (`helios_cli.py`) & MCP stdio server (`helios_mcp.py`, 31 tools) |
| `scripts/` | PowerShell scripts (`install.ps1`, `install_agents.ps1`, `setup_env.ps1`, `build.ps1`, `export_game.ps1`, `check_disk.ps1`) |
| `docs/` | `AGENT_GUIDE.md`, `AGENT_SETUP.md`, `scene.schema.json`; roadmap in root `ROADMAP.md` |
| `tests/` | Automated verification (`verify.ps1`), screenshots, logs, reports |

## Quick Commands (run from `engine/`)

### Python Agent CLI (JSON-first, zero dependencies)
```powershell
python tools/helios_cli.py doctor --pretty
python tools/helios_cli.py status --pretty
python tools/helios_cli.py build --config Release
python tools/helios_cli.py validate --valley
python tools/helios_cli.py assets
python tools/helios_cli.py world voxel --pretty   # validate/preview customizable open-world config (assets/world/default_open_world.json)
python tools/helios_cli.py world terrain --scene assets/scenes/my.json --style valley --size 120 --max-height 14 --seed 42
python tools/helios_cli.py world foliage --scene assets/scenes/my.json --mesh GrassTuft --material FoliageGrass --density 1.0 --radius 45
python tools/helios_cli.py world architecture --scene assets/scenes/my.json --style lantern_alley --count 6
python tools/helios_cli.py prefab list
python tools/helios_cli.py prefab validate assets/prefabs/brazier.prefab.json   # offline structure/hierarchy/script check
python tools/helios_cli.py prefab spawn assets/prefabs/lantern_post.prefab.json --scene assets/scenes/my.json --pos 3,0,-4
python tools/helios_cli.py script create assets/scripts/my_script.luau --template spin
python tools/helios_cli.py script create assets/scripts/custom.luau --content "function onStart(e) end"
python tools/helios_cli.py script attach assets/scenes/my.json --entity HeroRelic --script assets/scripts/my_script.luau
python tools/helios_cli.py scene validate assets/scenes/my.json   # structural check runs offline (no exe/GPU); engine check added when binary exists
python tools/helios_cli.py scene lint assets/scenes/my.json

python tools/helios_cli.py scene audit assets/scenes/my.json --pretty   # offline health + perf budgets, no binary/GPU
python tools/helios_cli.py capture --valley --screenshot tests/out_valley.png --frames 90 --res 1920x1080
python tools/helios_cli.py playtest --valley --frames 60 --res 1280x720 --screenshot tests/out_playtest.png
python tools/helios_cli.py export-game --scene assets/scenes/my.json --out-dir dist/MyGame --title "MyGame"
python tools/helios_cli.py launch --valley
python tools/helios_cli.py live state
python tools/helios_cli.py live spawn --name Box1 --mesh CarvedStoneBlock --material MossyStone --pos 1,2,0
python tools/helios_cli.py live setting --key timeOfDay --value 17.5
python tools/helios_cli.py live undo
python tools/helios_cli.py live redo
python tools/helios_cli.py live screenshot tests/out_live.png
python tools/helios_cli.py live quit
```

### Direct Scripts & Engine Flags
```powershell
./scripts/install.ps1 -DryRun                                             # Preview missing Windows prerequisites (winget)
./scripts/install.ps1 -Yes                                                # Install VS Build Tools, CMake, Ninja, Vulkan SDK, Python
./scripts/install_agents.ps1                                              # Generate local agent configs under .helios/agent-configs/
./scripts/build.ps1                                                       # Builds BOTH helios_engine + helios_runtime (Release)
./scripts/export_game.ps1 -Scene assets/scenes/my.json -OutDir dist/Game -Title MyGame
./scripts/check_disk.ps1                                                  # Verify storage vs 50 GB budget
./build/Release/helios_engine.exe --help
```
Key native flags: `--valley`, `--demo`/`--temple`, `--scene <path>`, `--res <WxH>`, `--time-of-day <0..24>`, `--camera <x,y,z,yawDeg,pitchDeg>`, `--play`, `--no-ui`, `--validation`, `--screenshot <path> --frames <N>`, `--json-report <path>`, `--list-assets [path|-]`, `--validate-scene <path>`, `--export-blank <path>`, `--export-demo <path>`, `--export-valley <path>`, `--export-game <outDir> --title <Name>`, `--batch-commands <path>`, `--agent-ipc [dir]` / `--no-ipc`.

## MCP Server (`tools/helios_mcp.py` — 31 tools)

Pre-configured in `.mcp.json` and `opencode.json` (pure Python 3 stdlib stdio JSON-RPC 2.0):
- Environment & Build: `helios_doctor`, `helios_status`, `helios_build`, `helios_validate`
- Assets & Scenes: `helios_assets_list`, `helios_scene_list`, `helios_scene_info`, `helios_scene_create`, `helios_scene_validate`, `helios_scene_lint`, `helios_scene_add_entity`, `helios_scene_update_entity`, `helios_scene_delete_entity`, `helios_scene_set_settings`
- AI World-Builder & Prefabs: `helios_generate_terrain`, `helios_scatter_foliage`, `helios_build_architecture`, `helios_list_prefabs`, `helios_save_prefab`, `helios_spawn_prefab`
- Scripting & History: `helios_script_list`, `helios_script_create`, `helios_script_attach`, `helios_undo`, `helios_redo`
- Rendering, QA, Live IPC & Ship: `helios_render_capture`, `helios_playtest_audit`, `helios_export_game`, `helios_launch_editor`, `helios_live_state`, `helios_live_command`

## Standard Agent Loop
1. Run `assets` (and `prefab list`) before referencing mesh, material, animation, prefab, or audio names.
2. Build scenes with `world terrain` / `world foliage` / `world architecture` / `prefab spawn` / `scene add-entity`, then run `scene validate` (exit `0` with the binary) or `scene lint` (offline structural check, no binary/GPU needed).
3. If editing C++/GLSL: run `build` (both targets), `validate` (0 shader warnings, 0 Vulkan validation errors), and `check_disk.ps1`.
4. Run `capture` / `playtest` (inspect PNG + JSON report: `passed`, `avgFps`, `gpuMs`, `rtEnabled`, `vramUsedMB`).
5. Package standalone builds with `export-game` (`< 50 MB`) and always send `live quit` after interactive IPC sessions.

See `docs/AGENT_GUIDE.md` for full ECS/RT/TSR/Luau/IPC reference (including `debug_*` script debugger batch/IPC commands), `docs/AGENT_SETUP.md` for per-agent setup, `docs/EDITOR_ASSISTANT_PLAN.md` and `docs/BEGINNERS_GUIDE_PLAN.md` for planned editor features, and `ROADMAP.md` for planned tools, installers, and engine milestones.

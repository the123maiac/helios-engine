# Helios Engine 3.0 — AI Agent Technical Guide

High-signal reference for AI coding agents building scenes, scripts, assets, standalone games, and engine changes in **Helios Engine 3.0** (custom C++20 + Vulkan 1.3 engine with Hardware RT, TSR, clustered lighting, meshlets, foliage instancing, GPU skinning, Jolt Physics v5.1.0, Schroeder reverb/occlusion audio, and sandboxed Luau scripting, `< 50 GB` total disk budget).

> **Hard boundary:** Keep all files strictly inside `engine/`. Do not touch files in the parent directory.

---

## 1. Architecture & Directory Ownership

| Path | Role |
|---|---|
| `src/core/` | Types (`types.hpp`), ECS (`ecs.hpp/.cpp`), JSON scene serializer (`scene.hpp/.cpp`), logging, GLFW window, `Application`, agent bridge (`agent_bridge.hpp/.cpp`) |
| `src/renderer/` | Vulkan 1.3 context (`vk_context`), VMA resources, `MeshManager` (mega-buffer + bindless Set 1 + `tinygltf`), `IblBaker` (1024² sky, 64² irradiance, 256² prefilter), 15-pass deferred renderer (4096² CSM, GTAO, SSGI, SSR, water, fog, TAA, bloom, AgX/ACES) |
| `src/shaders/` | GLSL 460 compute/vert/frag shaders compiled via `glslc --target-env=vulkan1.3 -O` |
| `src/systems/` | Jolt Physics v5.1.0 (`physics`), miniaudio 0.11.21 (`audio`), sandboxed Luau VM (`scripting`), procedural PBR assets & scenes (`procedural_assets`) |
| `src/editor/` | Dear ImGui (docking) + ImGuizmo UE5-style editor (zero Vulkan headers) |
| `assets/scripts/` | Hot-reloaded `.luau` scripts (`brazier_flicker.luau`, `rotating_relic.luau`, `floating_orb.luau`, `sun_cycle.luau`) |
| `assets/scenes/` | Serialized `.json` scenes validated against `docs/scene.schema.json` |
| `tools/` | Pure-stdlib Python 3 `helios_cli.py` and MCP stdio server `helios_mcp.py` |
| `scripts/` | PowerShell helpers: `install.ps1`, `install_agents.ps1`, `setup_env.ps1`, `build.ps1`, `check_disk.ps1`, `export_game.ps1` |
| `tests/` | Automated verification (`verify.ps1`), screenshots, reports |

---

## 2. Coordinate System, Units & Startup Defaults

- **Space:** Right-handed, **Y-up** (`+X` right/east, `+Y` up, `-Z` forward/north), meters.
- **Angles:** **Radians** internally (C++ & Luau `get/setEntityRot`); **degrees** in JSON scenes, CLI `--camera`, and Editor UI.
- **Quaternions:** `[w, x, y, z]` in `rotationQuat` (takes precedence over `rotationDeg` when loading JSON).
- **Default launch:** Clean **blank starter scene** (`buildBlankScene`) with exactly 2 entities: `SunLight` and `Ground` (`120×0.2×120` m `Cube` flush at `y = 0`, `EditorGrid` material, Static `Box` collider, `waterLevel = -100.0`, `dustEnabled = false`).
- **Demo showcase:** Pass `--demo` (alias `--temple`) or `File -> Open Temple Courtyard Demo` for the 127-entity Sunlit Ancient Temple Courtyard.
- **Scene schema:** `docs/scene.schema.json` (Draft 2020-12). `EntityId` `0` is `kInvalidEntity`; valid IDs are unique integers `>= 1`.

---

## 3. Recommended Agent Workflow (Build -> Validate -> Capture -> Inspect)

1. **Preflight:** `python tools/helios_cli.py doctor --pretty` (missing prerequisites? run `.\scripts\install.ps1 -DryRun` then `.\scripts\install.ps1 -Yes`; local agent configs: `.\scripts\install_agents.ps1`)
2. **Discover assets:** `python tools/helios_cli.py assets` (or `helios_engine.exe --list-assets out.json`)
3. **Create / edit scene & scripts:** Use `helios_cli.py scene ...` / `script ...` (or edit JSON matching `docs/scene.schema.json` and `.luau` files under `assets/scripts/`). Create scripts from verified templates (`script create <path> --template spin`), inline source (`--content "..."`), or a file (`--content-file src.luau`), then attach with `script attach <scene> --entity <name-or-id> --script <path>` (or MCP `helios_script_create` / `helios_script_attach`).
4. **Validate headlessly (no GPU window, `< 1s`):** `helios_engine.exe --validate-scene assets/scenes/my_scene.json`; without a compiled binary, use offline structural lint `python tools/helios_cli.py scene lint assets/scenes/my_scene.json` (MCP: `helios_scene_lint`). Lint checks JSON shape, IDs, parents/cycles, transforms, components, scripts, and `RenderSettings`, and returns `errors[]`, `warnings[]`, `missingScripts[]`.
5. **Rebuild (if C++/GLSL changed):** `python tools/helios_cli.py build --config Release` (or `engine\scripts\build.ps1`)
6. **Render & benchmark on GPU:** `helios_engine.exe --scene assets/scenes/my_scene.json --frames 90 --res 1920x1080 --screenshot tests/out.png --json-report tests/out.json`
7. **Visually inspect PNG** with your image reader and verify JSON metrics (`validationErrors == 0`, `errorCount == 0`, strong FPS, clean framing).
8. **Interactive editing (optional):** Launch editor (`helios_cli.py launch`) and steer live via `.helios/ipc/` mailbox (`helios_cli.py live ...`).

---

## 4. Engine Binary CLI Flags (`engine/build/Release/helios_engine.exe`)

| Flag | Description |
|---|---|
| `--valley` | Start with Sunlit Open-World Valley showcase (`128x128` terrain, 5 foliage layers, 32 lanterns, skeletal `SentinelGuardian`, reverb pavilion, RT Quality preset) |
| `--demo`, `--temple` | Start with Sunlit Ancient Temple Courtyard (127 entities) instead of blank scene |
| `--export-valley <path>` | Headless: exports Open-World Valley scene JSON and exits `0` |
| `--export-game <outDir> --title <Name>` | Packages standalone `helios_runtime.exe` bundle (`< 50 MB` target) |
| `--scene <path>` | Load scene JSON (loads procedural assets first; falls back to blank scene on error) |
| `--screenshot <path>` | Render `--frames N` then save final frame PNG and exit `0` |
| `--frames <N>` | Frame count before exiting in screenshot/batch runs |
| `--res <WxH>` | Window resolution (e.g. `1920x1080`, `1280x720`) |
| `--time-of-day <float>` | Override `RenderSettings::timeOfDay` (`0..24`) |
| `--camera <x,y,z,yawDeg,pitchDeg>` | Override initial camera position & Euler angles (degrees) |
| `--play` | Start immediately in Play mode (Jolt physics & FPS controller active) |
| `--no-ui` | Hide docked ImGui editor UI for clean viewport captures |
| `--validation` | Enable `VK_LAYER_KHRONOS_validation` |
| `--headless` | Offscreen / headless mode |
| `--json-report <path>` | Write structured JSON report on exit (`engine`, `gpuName`, `mode`, `scenePath`, `framesRendered`, `outputRes`, `renderRes`, `avgFps`, `minFps`, `p99Fps`, `avgFrameMs`, `p99FrameMs`, `minFrameMs`, `maxFrameMs`, `gpuMs`, `cpuMs`, `drawCalls`, `culledDrawCalls`, `triangleCount`, `entityCount`, `vramUsedMB`, `camera`, `renderSettings`, `screenshotPath`, `passTimingsMs`, `validationErrors`, `warningCount`, `errorCount`, `recentLogs[]`, `batchResults[]`) |
| `--list-assets [path\|-]` | Headless (logs to `stderr`, pure JSON to `stdout` when `-`/omitted): dumps `{engine, meshes, materials, textures, audioClips}` and exits `0` |
| `--validate-scene <path>` | Headless (optional `--json-report <path>`): validates JSON, duplicate/0 IDs, missing/cyclic parents, NaN/Inf transforms, `scale <= 0`, missing meshes/materials/scripts, audio clips, dynamic mass `> 0`, finite lights/settings; exits `0` valid / `1` errors |
| `--export-blank <path>` | Headless (optional `--json-report <path>`): exports built-in blank starter scene JSON and exits `0` |
| `--export-demo <path>` | Headless (optional `--json-report <path>`): exports built-in Temple Courtyard JSON and exits `0` |
| `--batch-commands <path>` | Run JSON array (or `{"commands":[...]}`) of bridge commands sequentially after init; exits cleanly after batch + any pending screenshot completes |
| `--agent-ipc [dir]` | Enable file-mailbox IPC (default `.helios/ipc`; auto-enabled on interactive runs, off during `--screenshot`/`--frames`/`--batch-commands` unless passed explicitly) |
| `--no-ipc` | Disable file-mailbox IPC even on interactive launches |
| `--help` | Print CLI usage |

---

## 5. Live IPC & Batch Command Contract

IPC uses a zero-socket atomic write-tmp + rename file mailbox (default `.helios/ipc/`):
- `state.json` — engine snapshot refreshed ~every `0.5s`, plus on start, command, and shutdown (`"running": false`)
- `cmd.json` — single JSON command (`{"id?":"...","cmd":"...",...}`) or JSON array; engine removes `cmd.json` after parse
- `result.json` — engine response (`{cmd, ok, message, data, reqId?}`)

Supported commands (`--batch-commands` JSON array items or `cmd.json`):

| `cmd` | Key Fields |
|---|---|
| `get_state` | — |
| `set_camera` | `pos`/`position: [x,y,z]`, `yawDeg`/`pitchDeg` **or** `lookAt: [x,y,z]` |
| `set_setting` | `key` + `value` **or** `settings: { ... }` (any `RenderSettings` field) |
| `spawn_entity` | `name`, `meshName`, `materialName`, `position`, `rotationDeg`, `scale`, `parent`, `tag`, optional `meshRenderer`/`light`/`rigidBody`/`collider`/`audioSource`/`script`/`camera`/`playerController` |
| `modify_entity` | `id` or `name`, plus patch fields (`newName`, `visible`, transform, or any component) |
| `delete_entity` | `id` or `name` |
| `select_entity` | `id` or `name` |
| `load_scene` / `save_scene` | `path` (optional for `save_scene`) |
| `new_blank` / `load_demo` | — |
| `play` / `pause` / `stop` | optional `paused` bool for `pause` |
| `launch_sphere` | optional `speed`, `radius`, `origin`, `direction` |
| `step_frames` | `count` (for `--batch-commands`) |
| `screenshot` | `path` (waits for capture completion) |
| `reload_shaders` / `reload_scripts` | — |
| `get_logs` | optional `limit` |
| `load_valley` | — |
| `undo` / `redo` | 100-level coalesced editor snapshot stack |
| `save_prefab` / `spawn_prefab` / `list_prefabs` | `path`, `entity` (`id`/`name`), optional transform overrides |
| `scatter_foliage` | `id`/`name` (or all) — re-scatters `FoliageComponent` instances |
| `set_terrain` | `id`/`name` + terrain params (`resolution`, `worldSize`, `maxHeight`, `seed`, `uvTiling`) |
| `playtest_audit` | Runs floating-prop/NaN/missing-asset/clipping/perf checks -> `{passed, issues[]}` |
| `get_hud_items` | Returns current Luau `HudItem[]` drawlist |
| `debug_state` | Returns script debugger snapshot: `active`, `paused`, paused script/function/line, `breakpoints`, `callStack` (frames with `locals`/`upvalues`), `errors`, `breakpointHits`, `statusText` |
| `debug_set_breakpoints` | `breakpoints: [{script, line, enabled?}]` (replaces list; `script` matches basename or relative path) |
| `debug_add_breakpoint` | `script`, `line`, optional `enabled` |
| `debug_clear_breakpoints` | - |
| `debug_pause` / `debug_continue` / `debug_abort` | Pause running scripts at the next instruction, continue until next breakpoint, or abort the paused debugger frame work |
| `debug_step` | `mode: "into" \| "over" \| "out"` (alias `stepMode`) |
| `debug_clear_errors` | Clear captured debugger runtime errors |
| `quit` | - |

---

## 6. `RenderSettings` Reference

All fields match `src/core/types.hpp` and `src/core/scene.cpp`:

| Key | Type / Range | Default | Notes |
|---|---|---|---|
| `timeOfDay` | float `[0..24]` | `8.3` (blank `10.6`, demo `8.2`) | `6` sunrise, `10.6` studio day, `12.5` noon, `17.5` sunset, `18.3` twilight |
| `sunAzimuth` | float deg | `225.0` (demo `248.0`, blank `215.0`) | Compass angle around `+Y` |
| `sunIntensity` | float `>= 0` | `8.5` (demo `12.8`, blank `9.5`) | Directional sun radiance |
| `fogDensity` | float `>= 0` | `0.011` (demo `0.0068`, blank `0.0012`) | Exponential height fog density |
| `fogHeightFalloff` | float `>= 0` | `0.14` | Height attenuation rate |
| `volumetricIntensity` | float `>= 0` | `0.72` (blank `0.08`) | Sun shaft Mie scattering strength |
| `gtaoStrength` | float `>= 0` | `0.90` | Ground-truth ambient occlusion |
| `ssgiStrength` | float `>= 0` | `0.55` | Half-res screen-space indirect bounce |
| `ssrStrength` | float `>= 0` | `0.75` | Half-res screen-space reflections |
| `bloomIntensity` | float `>= 0` | `0.18` | Energy-conserving bloom composite |
| `exposureBias` | float stops | `0.0` | EV adjustment |
| `autoExposure` | bool | `true` | Center-weighted log-luminance adaptation |
| `taaEnabled` | bool | `true` | Halton-jittered TAA + RCAS sharpen |
| `shadowsEnabled` | bool | `true` | 4-cascade 4096² PCSS CSM |
| `fogEnabled` | bool | `true` | Aerial perspective & shafts |
| `iblEnabled` | bool | `true` | 1024² sky cube + irradiance/prefilter |
| `dustEnabled` | bool | `true` (blank `false`) | Sunlit floating dust motes |
| `tonemapMode` | int `0 \| 1` | `0` | `0 = AgX (Punchy)`, `1 = ACES` |
| `renderScale` | float `[0.5..1.0]` | `1.0` | Offscreen scene resolution scale |
| `dynamicRes` | bool | `false` | Dynamic resolution scaling |
| `targetFps` | float `> 0` | `60.0` | Target FPS when `dynamicRes` enabled |
| `vsync` | bool | `false` | Swapchain present mode |
| `wireframe` | bool | `false` | G-buffer wireframe toggle |
| `showDebugBounds` | bool | `false` | Debug bounding visualization |
| `waterLevel` | float m | `-0.18` (blank `-100.0`) | `< -50` disables pool-proximity wetness |
| `skyTint` | `[r,g,b]` | `[1.0, 1.0, 1.0]` | Linear sky multiplier |
| `rayTracingEnabled` | bool | `true` | Master `VK_KHR_ray_query` RT toggle (graceful raster fallback) |
| `rtShadows` | bool | `true` | 2-ray jittered sun-cone RT soft shadows |
| `rtReflections` | bool | `true` | HW RT specular hit reflections + A-trous denoise |
| `rtGi` | bool | `false` (Ultra RT `true`) | 1-bounce cosine-hemisphere RT diffuse GI |
| `upscalerMode` | int `0 \| 1 \| 2` | `1` | `0 = Native/TAA`, `1 = Helios TSR`, `2 = CAS` |
| `qualityPreset` | int `0..3` | `2` | `0 = Perf`, `1 = Balanced`, `2 = Quality`, `3 = Ultra RT` |
| `clusteredLighting` | bool | `true` | 16x9x24 froxel clustering (up to 512 lights) |
| `meshletCulling` | bool | `true` | Per-meshlet frustum/Hi-Z/cone culling |
| `foliageEnabled` | bool | `true` | Wind-swaying instanced botanical foliage |
| `windSpeed` | float `>= 0` | `1.0` | Global wind speed multiplier |
| `windDirectionDeg` | float deg | `35.0` | Wind compass angle |

---

## 7. Built-in Procedural Assets

**Meshes (40):**
- Architecture: `FlutedColumn`, `BrokenColumnDrum`, `EntablatureBeam`, `TemplePediment`, `StoneArchway`, `BalustradeWall`, `StonePillarPost`, `CourtyardDeck`, `PoolRimCurb`, `PoolBed`, `StylobateTier1`, `StylobateTier2`, `StylobateTier3`, `FrontStep1`, `FrontStep2`, `FrontStep3`, `SanctuaryRoofBeam`
- Props / Hero / Animated: `BronzeBrazier`, `BrazierCoals`, `AltarPedestal`, `AstrolabeRing`, `SunRelicCore`, `MarbleUrn`, `WeatheredBoulder`, `WoodenCrate`, `CarvedStoneBlock`, `StoneLantern`, `LanternCore`, `SentinelGuardian` (13-bone skinned rig, clips: `Idle`, `Walk`, `Wave`)
- Foliage: `GrassTuft`, `WildflowerTuft`, `CypressTree`, `OliveTree`, `MediterraneanShrub`
- Primitives / FX: `Cube` (1×1×1), `Sphere` (diam 1.0), `LaunchSphere` (diam 1.0), `WaterPoolPlane` (8.8×9.8m), `OuterTerrain` (190×190m ridges), `DustMoteQuad`

**Materials (20):**
`TravertineFlagstone`, `CarvedMarble`, `MossyStone`, `CarvedLimestone`, `AgedBronze`, `GildedBronze`, `CedarWood`, `PoolMosaic`, `GlowingCoals`, `SunCoreEmissive`, `OrbEmissive`, `TempleWater` (`isWater=true`), `EditorGrid` (procedural anti-aliased `fwidth()` 1m/5m grid + X/Z axes + horizon fade), `MediterraneanTerrain`, `SanctuaryEarth`, `FoliageGrass`, `WildflowerFoliage`, `CypressFoliage`, `OliveFoliage`, `LanternEmissive`.

**Textures (31):** 7 hero `1024²` PBR sets (`Travertine`, `Marble`, `MossyStone`, `Bronze`, `CedarWood`, `PoolMosaic`, `Terrain` — Albedo/Normal/ORM each), `Coals` `256²` (Albedo/Normal/ORM/Emissive), `EditorGrid` `512²`, and `Foliage` `512²` (Albedo/Normal/ORM).

**Prefabs (`assets/prefabs/`):** `brazier.prefab.json`, `lantern_post.prefab.json`, `crate_stack.prefab.json`, `sentinel_npc.prefab.json`.

**v3 ECS Components:** `TerrainComponent`, `FoliageComponent`, `SkeletonComponent`, `AnimatorComponent`, `AudioReverbZoneComponent`, `JointComponent` (`Fixed`/`Hinge`/`Distance`), and `TagComponent::prefabSource`.

---

## 8. Built-in Procedural Audio Clips (`src/systems/audio.cpp`)

48 kHz mono PCM synthesized in memory (silent fallback if no audio output device exists):

| Canonical `clipName` | Aliases | Typical Use |
|---|---|---|
| `wind_ambience` | `wind`, `ambience` | Non-spatial looping ambient breeze |
| `fire_brazier` | `fire`, `brazier` | Spatial looping hearth rumble & ember crackle |
| `footstep_stone` | `footstep`, `step` | Player footstep foley |
| `impact_stone` | `stone_impact`, `impact` | Physics stone/marble collision |
| `impact_wood` | `wood_impact` | Physics wooden crate collision |
| `launch_whoosh` | `whoosh`, `launch` | Sphere launch impulse swoosh |
| `relic_hum` | `relic` | Spatial looping harmonic drone |

---

## 9. Luau Scripting API (`src/systems/scripting.cpp`)

Each entity with a `ScriptComponent` runs in an isolated sandboxed Luau thread (`luaL_sandbox` + `luaL_sandboxthread`) and hot-reloads automatically when the `.luau` file's modification timestamp changes (~0.35s poll). Compile/runtime errors are captured per entity in `ScriptComponent::errorState` / `lastError` and logged to `Log` without crashing the engine.

**CLI / MCP script helpers:**
```powershell
python tools/helios_cli.py script create assets/scripts/my_script.luau --template spin
python tools/helios_cli.py script create assets/scripts/custom.luau --content "function onStart(entity) end"
python tools/helios_cli.py script create assets/scripts/from_file.luau --content-file path/to/source.luau
python tools/helios_cli.py script attach assets/scenes/my_scene.json --entity HeroRelic --script assets/scripts/custom.luau
python tools/helios_cli.py script list
```
`helios_script_create` (with optional `content`) and `helios_script_attach` provide the same behavior through MCP.

**Offline scene lint (no binary/GPU):**
```powershell
python tools/helios_cli.py scene lint assets/scenes/my_scene.json
```
Returns `{ok, valid, offline, path, entityCount, errors[], warnings[], missingScripts[]}`. Use `scene validate` when the compiled binary is available for full asset-table validation; use `scene lint` in offline environments or as a fast pre-check. MCP: `helios_scene_lint`.

**Script debugger:** The editor's `Script Debugger` panel (`View -> Script Debugger`) and `debug_*` batch/IPC commands use Luau debug hooks to pause scripts at breakpoints or on request. While paused, the engine freezes play-mode physics/script stepping, reports the paused entity/script/function/line, call stack, and per-frame locals/upvalues, and lets you step into/over/out, continue, abort, or toggle a breakpoint at the paused line. Shortcuts: `F6` Pause/Continue, `F7` Step Into, `F8` Step Over, `Shift+F8` Step Out, `F9` toggle breakpoint at paused line. See `tests/test_debugger.py` for a deterministic runtime example.

**Lifecycle callbacks:**
```lua
function onStart(entity) -- called once after load or hot-reload
end

function onUpdate(entity, dt) -- called every frame; dt in seconds
end

function onCollision(entity, otherId, speed, x, y, z) -- physics contact callback
end
```

**`engine` table bindings (angles in radians):**

| Function | Signature / Behavior |
|---|---|
| `engine.getEntityPos` | `(entity) -> x, y, z` |
| `engine.setEntityPos` | `(entity, x, y, z)` |
| `engine.getEntityRot` | `(entity) -> pitch, yaw, roll` *(radians)* |
| `engine.setEntityRot` | `(entity, pitch, yaw, roll)` *(radians)* |
| `engine.getEntityScale` | `(entity) -> x, y, z` |
| `engine.setEntityScale` | `(entity, x, y, z)` |
| `engine.getLightIntensity` | `(entity) -> number` |
| `engine.setLightIntensity` | `(entity, intensity)` *(clamped `>= 0`)* |
| `engine.setLightColor` | `(entity, r, g, b)` *(clamped `>= 0`)* |
| `engine.getTime` | `() -> seconds` |
| `engine.getDeltaTime` | `() -> seconds` |
| `engine.getTimeOfDay` | `() -> hours` (`0..24`) |
| `engine.setTimeOfDay` | `(hours)` *(wraps modulo 24)* |
| `engine.isKeyDown` | `(name) -> bool` |
| `engine.log` | `(msg)` *(logs under category `Luau`)* |
| `engine.playSound` | `(name [, volume [, x, y, z]])` *(spatial if `x, y, z` supplied)* |
| `engine.findEntity` | `(name) -> entityId` (`0` if not found) |
| `engine.getEntityName` | `(entity) -> string` |
| `engine.raycast` | `(ox, oy, oz, dx, dy, dz, maxDist) -> hit, entityId, x, y, z, nx, ny, nz, dist` |
| `engine.spawnEntity` | `(name, meshName, materialName, x, y, z) -> entityId` |
| `engine.spawnPrefab` | `(prefabPath, x, y, z) -> entityId` |
| `engine.destroyEntity` | `(entity)` |
| `engine.applyImpulse` | `(entity, ix, iy, iz)` |
| `engine.setVelocity` | `(entity, vx, vy, vz)` |
| `engine.getEntityVelocity` | `(entity) -> vx, vy, vz` |
| `engine.cameraShake` | `(intensity, duration [, frequency])` |
| `engine.drawHudRect` | `(x, y, w, h, r, g, b, a [, normalized])` |
| `engine.drawHudText` | `(x, y, text [, scale, r, g, b, a, normalized])` |
| `engine.playAnimation` | `(entity, clipName [, blendDuration, loop])` |
| `engine.after` | `(seconds, fn)` *(one-shot delayed timer; cleared on reload/destroy)* |

**Offline model validate (no binary/GPU):** `python tools/helios_cli.py model validate assets/models/prop.glb --max-triangles 250000` — checks GLB/glTF structure, counts, triangles, bounds, missing normals/UVs, external buffers and required extensions before import (e.g. TRELLIS.2 output).

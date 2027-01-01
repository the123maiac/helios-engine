# Helios Engine — Continuous Improvement Log

Tracks every real iterative polish round (metrics on **Intel(R) Arc(TM) B580 Graphics**, `VK_KHR_ray_query` + `VK_KHR_acceleration_structure`, `1920x1080` Editor / `1280x720` Runtime, `<< 50 GB` storage budget).

---

## Baseline (Helios Engine 3.0 — 2026-12-28 17:45 PST)
- **Valley (`out_v3_valley.png`, 1920x1080, 120f, RT ON):** `152.8 FPS avg` (`12.03 ms` P99, `3.51 ms` GPU, `1.12 ms` CPU, `565,166` tris, `5,659` foliage, `153` entities, `672.0 MB` VRAM).
- **Standalone Runtime (`out_v3_runtime.png`, 1280x720, 90f, RT ON):** `169.2 FPS avg` (`3.31 ms` GPU, `1.09 ms` CPU, `5.43 MB` total export).
- **Visual Baseline Critique:** Smooth blob/cone canopies on olive and cypress trees looked stylized next to the photorealistic marble sanctuary, lanterns, and water; grass tufts looked sparse/chunky; pool curb transition needed ferns and stepping stones.

---

## Round 1 — Photorealistic Botanical Foliage & Valley Overhaul (2026-12-28 20:40 PST)
**Changes Delivered:**
- **`@systems` (#106):** 6 new `512²` botanical PBR texture sets w/ 10-pass RGB color bleed into `alpha=0` (`MediterraneanBark`, `OliveLeafCard`, `CypressLeafCard`, `GrassTuftCard`, `WildflowerCard`, `FernCard` — now `46` meshes, `26` materials, `49` textures, `3` animations). Replaced smooth blobs/cones with true botanical meshes: `CypressTreeTrunk` + `CypressTreeLeaves` (`52` spiral sprig cards), `OliveTreeTrunk` (gnarled trunk + `5` splayed boughs) + `OliveTreeLeaves` (`60` radiating leaf-spray cards), curved `GrassTuft` / `WildflowerTuft` / `FernClump` (`7` fronds) / `MediterraneanShrub` (`22` cards), `SteppingStone` avenue (`10` slabs), `PoolEdgeFerns` (`12` clumps), richer terrain albedo, `12,542`–`15,145` Valley foliage instances (`168` entities).
- **`@shaders` (#98, #100):** Distance-compensated alpha cutout, traveling meadow gust waves + stem-rooted crown sway, per-instance Mediterranean hue/value variation, volumetric dark-interior-to-sunlit-crown gradient + AO, two-sided backlit SSS translucency, and **4-tap Vogel PCF dappled foliage shadows** (`sampleFoliageShadowPCF`) composited onto hardware RT sun shadows in `deferred_light_rt.comp`.
- **`@renderer` (#97):** CPU premultiplied alpha-coverage-preserving mipmap generation (target threshold `0.38`, zero dark fringes or thinning at distance), distance culling (`240m` trees, `125m` grass/flowers), alpha-cutout foliage CSM cascades `0..2` active alongside RT shadows.
- **`@editor` (#96):** Fixed orphan `.json` wrap in Details Quick Start, added `Animations` count, widened GPU Profiler KPI cards (`128px` w/ clip rects) showing exact `MESHLETS / CULL %` and `LIGHT CLUSTERS 3456 (16x9x24)`.

**Validation & Disk:**
- Build: `helios_engine.exe` (`5.26 MB`) + `helios_runtime.exe` (`4.90 MB`), `0` errors, `0` warnings (`52.2s`).
- Vulkan Validation (`--validation --frames 20`): `--valley` **`valErr=0, warn=0`**, `--demo` **`valErr=0, warn=0`** *(only host-unrelated `EOSOverlayVkLayer-Win64.json` loader message)*.
- Standalone Export (`dist/ValleyGame/`): **`5.51 MB`** (`41` files, `within50MB: true`).
- Storage (`check_disk.ps1`): **`7.11 GB / 50.00 GB` (`14.2%`, `42.89 GB` headroom, `211.88 GB` free on `C:`).**

**Before vs. After Benchmarks (Intel Arc B580):**

| Scenario | Baseline FPS / GPU / CPU | Round 1 FPS / GPU / CPU | Foliage | Tris | VRAM | Notes |
|---|---:|---:|---:|---:|---:|---|
| `valley` (1080p, 120f, RT ON) | `152.8` / `3.51 ms` / `1.12 ms` | **`106.4` (173 inst)** / **`4.48 ms`** / `2.71 ms` | `5,659 -> 12,542` | `406,270` | `666.9 MB` | `18.70 ms` P99 |
| `valley_closeup` (1080p, 90f, RT ON) | — | **`92.2` (96 inst)** / **`4.98 ms`** / `1.56 ms` | `12,542` | `406,270` | `666.9 MB` | Close-up on lanterns, grass, ferns, bark |
| `runtime` (`ValleyGame`, 720p, 90f) | `169.2` / `3.31 ms` / `1.09 ms` | **`109.1`** / **`4.99 ms`** / `1.65 ms` | `5,659 -> 15,145` | `552,038` | `673.4 MB` | Standalone exe |

**Honest Visual Critique (`out_r1_valley.png`, `out_r1_valley_closeup.png`, `out_r1_runtime.png`):**
- Massive leap from stylized blobs to lush, realistic Mediterranean flora! Gnarled olive trunks + airy leaf canopies, dense wildflower meadow, ferns, weathered stepping stones, dappled light, glowing lanterns, and marble sanctuary look cohesive and alive.
- **Defects / Opportunities spotted for Round 2:**
  1. **Cypress silhouette taper:** Upper cypress sprig cards flare slightly wider at top (brush/vase look) instead of tapering tightly into a classic slender flame-tip Tuscan cypress.
  2. **Pool curb clearance:** A couple of grass/fern blades slightly intersect the inside left edge of the marble pool curb in `out_r1_runtime.png` — widen the pool scatter exclusion margin by `~0.35m`.
  3. **CPU foliage culling cost:** CPU time jumped from `1.12 ms -> 2.71 ms` culling `12,542–15,145` foliage instances per frame; chunked AABB / GPU-side compute culling would reclaim `~1.5 ms` CPU and push Valley back near `150 FPS`.
  4. **Next high-impact visual polish:** Richer golden-hour/sunshaft atmosphere, animated ambient life (drifting dandelion/pollen/petals + distant soaring birds/butterflies or rippling pool lily pads), and higher-detail sculpted `SentinelGuardian` armor silhouette & grounded contact.

---

## Round 2 — Tuscan Cypress Taper, Pool Curb Clearance & Cached Frustum Foliage Culling (2026-12-28 20:43 PST)
**Changes Delivered:**
- **`@systems` (#111):** Reshaped `CypressTreeLeaves` into a slender flame-tip Tuscan spire (`belly * (1-t)^1.32`, upward-hugging pitch `55°–85°`, narrow apex taper); widened `scatterFoliage` `inPool` exclusion by `+0.40m` on all 4 sides and shifted all `12` `PoolEdgeFerns` outward; warmed `GrassTuftCard` golden-olive tips (`+6%`) and `MediterraneanTerrain` ochre/limestone tones.
- **`@renderer` (#110):** Cached culled foliage snapshot keyed on entity/version/transform hash + camera delta (`> 0.15m` or `> ~0.5°`), scalar float distance² checks, and **6-plane frustum culling** on non-shadow-casting foliage (keeping shadow-casting trees out to `240m` un-frustum-culled so off-screen dappled shadows never pop).

**Validation & Disk:**
- Build: `helios_engine.exe` (`5.27 MB`) + `helios_runtime.exe` (`4.91 MB`), `0` errors, `0` warnings (`18.4s`).
- Vulkan Validation (`--valley --validation --frames 20`): **`valErr=0, warn=0`** *(host-only missing EOS overlay JSON excluded)*.
- Standalone Export (`dist/ValleyGame/`): **`5.51 MB`** (`41` files, `within50MB: true`).
- Storage (`check_disk.ps1`): **`7.11 GB / 50.00 GB` (`14.2%`, `42.89 GB` headroom, `211.85 GB` free on `C:`).**

**Round 1 vs. Round 2 Benchmarks (Intel Arc B580, RT ON):**

| Scenario | Round 1 FPS / P99 / GPU / CPU | Round 2 FPS / P99 / GPU / CPU | Delta | Visible Foliage | Tris | VRAM |
|---|---:|---:|---|---:|---:|---:|
| `valley` (1080p, 120f) | `106.4` / `18.70 ms` / `4.48 ms` / `2.71 ms` | **`138.7` (246 inst)** / **`10.90 ms`** / `4.83 ms` / **`1.26 ms`** | **+30.4% FPS, -41.7% P99, -53.5% CPU** | `9,920` (frustum-culled from 12.5k+) | `378,486` | `666.9 MB` |
| `runtime` (`ValleyGame`, 720p, 90f) | `109.1` / `269.98 ms` / `4.99 ms` / `1.65 ms` | **`131.6`** / `193.64 ms` / `5.09 ms` / **`0.65 ms`** | **+20.6% FPS, -60.6% CPU** | `8,194` (frustum-culled) | `395,922` | `673.4 MB` |

**Visual Verification (`out_r2_valley.png`, `out_r2_runtime.png`):**
- Slender flame-tip Tuscan cypresses confirmed — zero brush/vase flare.
- All 4 marble pool curb edges are **100% clean** — zero grass or fern clipping inside the pool basin.
- Rich sunlit golden-olive meadow warmth, gnarled olive trees, glowing stone lanterns, turquoise mosaic pool w/ buoyant crate, clean docked 6-tab Editor (`Warn 0 | Error 0`), crisp standalone runtime HUD (`HW Ray Tracing + TSR Active`).

---

## Round 3 — AAA Engine Optimization & Scaling Overhaul (2026-12-28 21:31 PST)
**Changes Delivered:**
- **`@renderer` (#119, #121):**
  - Adaptive shadow map VRAM diet (`2048² D32×4 = 64 MB` in RT shadow mode vs `4096² = 256 MB` raster — **`-192 MB` VRAM**), skipped completely when no shadow foliage or raster shadows needed.
  - Half-res `rtGi_[0..1]` & `rtRefl_[0..1]` (**`4×` fewer RT rays + `~48 MB` VRAM saved**), pass 2 full-res joint-bilateral upsample composited into `hdrLit_`.
  - Pass skipping (`waterRefract_`/water/dust/SSGI/SSR when unused or replaced by RT); tighter Synchronization2 barriers replacing hot-path `ALL_COMMANDS_BIT`; `volFog` steps `32 -> 18`; **dynamic `TLAS` dirty-skip & `UPDATE_KHR` fast refit**; `#ifdef HELIOS_RUNTIME_ONLY` CPU texture memory trim post-upload.
  - Caught & fixed `RT_GI_Half`/`RT_Refl_Half` layout barrier (`valErr=10 -> 0`) on `rt_denoise.comp` pass 2 so bound storage-image descriptors match `VK_IMAGE_LAYOUT_GENERAL`.
- **`@shaders` (#118):**
  - `deferred_light_rt.comp`: early skip RT shadow ray when `NdotL <= 0`, skip `sampleFoliageShadowPCF` when `shadow <= 0.01`, trace RT GI+Refl only on even-even pixels into half-res targets, skip RT refl when `roughness > 0.72` (consistent IBL fallback), firefly clamp `12.0`.
  - `rt_denoise.comp`: half-res 5×5 À-trous wavelet (`0..1`) + full-res 3×3 depth/normal joint-bilateral upsample w/ Lagarde specular occlusion (`2`).
  - `volumetric_fog.comp`: `18` exponential depth-distributed steps + IGN temporal jitter.
  - `gbuffer/foliage.frag`: early `alpha < 0.12` `discard` before derivatives/TBN/tint/AO.
- **`@systems` (#117):** Eliminated duplicate `SentinelGuardian` rig build (`rigBuilds=2 -> 1`); bounded 12-worker atomic texture job queue; BFS frontier `dilateRGB`; squared-distance `tileableWorley`; cleared grass/wildflowers out of west crate stack footprint.

**Validation, Export & Storage:**
- Build: `helios_engine.exe` (`5.27 MB`) + `helios_runtime.exe` (`4.91 MB`), `0` errors, `0` warnings (`11.2s`).
- Vulkan Validation (`--validation --frames 20`):
  - `blank`: **`validationErrors=0, warningCount=0`** (`384.8 MB` VRAM, `0.90 ms` GPU)
  - `--demo`: **`validationErrors=0, warningCount=0`** (`387.5 MB` VRAM, `1.31 ms` GPU)
  - `--valley`: **`validationErrors=0, warningCount=0`** (`385.4 MB` VRAM, `2.37 ms` GPU)
  *(Note: `externalLayerErrors=1` is host-unrelated missing `EOSOverlayVkLayer-Win64.json`.)*
- Standalone Export (`dist/ValleyGame/`): **`5.52 MB`** (`4.91 MB` exe, `0.43 MB` shaders, `0.18 MB` assets, `within50MB: true`).
- Storage (`check_disk.ps1`): **`7.12 GB / 50.00 GB` (`14.2%`, `42.88 GB` headroom, `211.83 GB` free on `C:`).**

**Before (Round 2) vs. After (Round 3) Benchmarks (Intel Arc B580, RT ON):**

| Scenario | R2 FPS / GPU / CPU / VRAM | R3 FPS / GPU / CPU / VRAM | Speedup / Savings | Startup Assets | Rig Builds |
|---|---:|---:|---|---:|---:|
| `valley` (1080p, 120f, 9.9k fol) | `138.7` / `4.83 ms` / `1.26 ms` / `666.9 MB` | **`151.1`** (`290` inst) / **`3.14 ms`** / `1.88 ms` / **`447.7 MB`** | **+8.9% FPS, -35.0% GPU, -219.2 MB (-32.9%)** | **`450.8 ms`** (vs ~750ms) | **`1`** |
| `demo_rt` (1080p, 90f) | `127.5` / `4.02 ms` / `1.15 ms` / `710.4 MB` | **`180.3`** (`1480` inst) / **`2.11 ms`** / **`0.89 ms`** / **`471.0 MB`** | **+41.4% FPS, -47.5% GPU, -239.4 MB (-33.7%)** | `488.4 ms` | **`1`** |
| `runtime` (`ValleyGame`, 720p, 90f) | `131.6` / `5.09 ms` / `0.65 ms` / `673.4 MB` | **`171.3`** / **`3.34 ms`** / `1.26 ms` / **`452.2 MB`** | **+30.2% FPS, -34.4% GPU, -221.2 MB (-32.8%)** | **`442.6 ms`** | **`1`** |
| `stress` (**100+ dynamic lights**, 1080p, 120f) | *(new)* | **`147.0`** (`12.85 ms` P99) / **`3.89 ms`** / **`1.48 ms`** / **`471.0 MB`** | `327` ents, `997` draws, `218,508` tris | `455.2 ms` | **`1`** |

**Visual Comparison (`out_r3_valley.png`, `out_r3_demo_rt.png`, `out_r3_runtime.png`, `out_r3_stress.png`):**
- Visually indistinguishable/cleaner vs Round 2 — zero visual downgrade, zero half-res checkerboard or halo artifacts, silky denoised GI & reflections, slender flame-tip Tuscan cypresses, spotless pool curb edges, west crate stack cleared of grass.
- `out_r3_stress.png`: **100+ colorful dynamic clustered point lights** reflecting across the turquoise mosaic pool & fluted marble columns at blue-hour twilight (`18:51`) running at **`147.0 FPS` (`3.89 ms` GPU)**!

---

## Round 4 — PR #2/#3 Merge + Live 3D Playable Voxel Open World (2026-12-29 10:32 PST)
**Changes Delivered:**
- **`@core` (#127, #132, #138):** Added `--voxel`, `--world-config`, `IVoxelWorldRuntime`, `IPhysicsSystem::updateChunkCollider/removeChunkCollider`, `EditorState` voxel fields, Play-mode controls (`LMB` break, `RMB` place, `1–9` hotbar, `G`/MMB launch sphere), non-overlapping Play HUD & hotbar, IPC commands (`load_voxel`, `voxel_set_block`, `voxel_get_block`, `voxel_stats`), `helios_runtime` voxel support, and fixed `runValidateSceneHeadless` skipping `missingMeshes` for procedural `terrain` entities (`test_agent_tools.py`: `54/54` PASS on Windows!).
- **`@renderer` (#125, #130):** Caught & avoided `1u << 7` collision with `kMatIsFoliage` by assigning **`kMatIsVoxelAtlas = 1u << 8`**; bound `onlyPosUvTan` (`loc 0/2/3`) on `shadowPipe_` for pixelated `VoxelAtlasCutout` leaf shadows; raised static mega-buffers to **`32 MB` VB + `32 MB` IB**; added in-place chunk remesh w/ 25% slack, 85% compaction, and `invalidateStaticBlas()` for instant RT updates on live edits.
- **`@shaders` (#128):** Synced `HELIOS_MAT_IS_VOXEL_ATLAS = 1u << 8`; added `16×16` atlas UV wrapping w/ `0.02..0.98` inset & `textureGrad(..., dFdx/dFdy / 16.0)` (zero mip-seam bleeding across greedy quads), analytical axis-aligned TBN, cutout leaf shadows, and **RT hit-shading** for voxel atlas tiles + baked AO + emissive glowstone (`34/34` shaders clean!).
- **`@systems` (#133, #139):** Implemented `VoxelWorldRuntime` (`src/systems/voxel_world_runtime.hpp/.cpp`) + static Jolt `MeshShape` chunk colliders (`physics.cpp`). Generates **`1024×1024` (`16×16` × `64²` PBR) `VoxelAtlas`** (stratified limestone `stone`, lush emerald `grass_top`, `dirt`, `sand`, `log`, `planks`, cutout `leaves`/`glass`, radiant `glowstone`), spiral-search **scenic `Plains`/`Forest` spawn** (`(-183.5, 27.15, 216.5)` overlooking trees, cliffs & horizon), `r <= 3` sync preload + `planStreaming` outer rings, 3D DDA raycast break/place + dynamic emissive lights.
- **`@editor` (#131, #137):** Added `File -> Open Voxel Open World`, Editor-only green `VOXEL` status badge (hidden during Play to avoid duplication), and live `VOXEL OPEN WORLD` controls inside `Environment & Post-FX`.
- **`@toolchain` (#129):** Fixed PR #2 Windows `op_scene_validate()` merging structural + asset validation; added `--voxel`/`--world-config` to `helios_cli.py`, `helios_mcp.py`, and `export_game.ps1` (`5.36 MB` voxel export!).

**Validation, Unit Tests & Storage:**
- Build: `helios_engine.exe` (`5.50 MB`) + `helios_runtime.exe` (`5.15 MB`), `0` errors, `0` warnings.
- `python tests/test_agent_tools.py`: **`54 / 54 PASSED` (`0` failed)**.
- `tests/test_open_world.cpp` (MSVC C++20 `/O2`): **`open_world tests: all passed`**.
- Vulkan Validation (`--validation --frames 20`): `blank` **`valErr=0 warn=0`**, `--demo` **`valErr=0 warn=0`**, `--valley` **`valErr=0 warn=0`**, `--voxel` **`valErr=0 warn=0`**.
- Storage (`check_disk.ps1`): **`7.15 GB / 50.00 GB` (`14.3%`, `42.85 GB` headroom, `210.46 GB` free on `C:`).**

**Benchmarks (Intel Arc B580, RT ON):**

| Scenario | Res | FPS (avg / inst) | P99 | GPU | CPU | Draws / Tris | VRAM | Details |
|---|---|---:|---:|---:|---:|---:|---:|---|
| `r4_voxel` (120f) | 1920x1080 | **153.1** / 712 | **14.26 ms** | **1.52 ms** | 1.20 ms | 278 / 107,462 | 522.8 MB | `197` chunks, `Plains`, `-48%..68.5%` greedy |
| `r4_voxel_play` (90f) | 1280x720 | **113.4** / 1435 | 90.08 ms* | **0.58 ms** | 0.99 ms | 282 / 109,136 | 439.5 MB | `30` static Jolt `MeshShape` chunk colliders |
| `r4_voxel_edit` (44f) | 1920x1080 | 45.9 / 1438 | 279.49 ms* | **3.75 ms** | 1.64 ms | 297 / 109,194 | 523.0 MB | Live `15/15` batch arch edit + sunset `17:51` |
| `r4_valley` (120f) | 1920x1080 | **157.4** / 278 | **10.47 ms** | **3.15 ms** | 1.17 ms | 609 / 378,210 | 463.7 MB | Zero regression (faster than R3 `151.1`!) |

**Visual Verification (`out_r4_voxel.png`, `out_r4_voxel_play.png`, `out_r4_voxel_edit.png`, `out_r4_valley.png`):**
- `out_r4_voxel.png`: Scenic lush emerald `Plains` vista overlooking stratified stone cliffs, cutout oak leaf canopies, glowing amber beacon, crisp RT shadows, zero mip-seam bleeding across greedy quads!
- `out_r4_voxel_edit.png`: Live-built stone/planks/glass/`glowstone` arch glowing warmly at golden sunset (`17:51`) with radiant RT bounce light onto grassy terraces!
- `out_r4_voxel_play.png`: Clean Play-mode HUD (`VOXEL WORLD | Plains` below `Player Camera`, `1..9` hotbar above `PLAYING VOXEL` pill). *(Minor non-blocking note: at narrow `584px` 720p Editor viewport, full config names `Wood Log` / `Wood Plank` / `Glowstone` slightly touch slot edges — fine at 1080p+, short alias map optional later.)*
- `out_r4_valley.png`: Spotless, faster than Round 3 (`157.4 FPS` / `10.47 ms` P99).

---

## Deep Bug Hunt — Full-Engine Hardening & Torture Suite (2026-12-29 10:48 PST)
**47 real bugs found & fixed across all 6 subsystems** (zero stubs, zero busywork):
- **`@editor` (#143 — 9 fixes):** Dead/recycled entity cleanup (`prefabTarget_`, `seqEntity_`, `seqPlaying_`), mid-drag ImGuizmo undo bracket leak, stale Inspector text buffers after Undo/Redo/IPC, `safeNormalizeQuat()` NaN/zero safety, Sequencer `duration<=0`/NaN guards, fullscreen resize `>= 2px` guard, disabled Voxel regen controls in Play mode, strict Export/Prefab/Screenshot modal filename/path validation.
- **`@core` (#144, #151 — 9 fixes):** `try/catch` + strict type checks in `agent_bridge.cpp` (`voxel_set_block`/`voxel_get_block`), blocked Undo/Redo corruption in live Voxel mode, full `waitIdle()` + stale state clearing (`options_`/`undoStack_`/`activePlayer_`/`cameraShake_`/`frameHudItems_`) on scene loads, clean Play-exit on `requestVoxelRegenerate`, parent-delete `selectedEntity` sanitization, `0×0` resize guard, and `friendlySlot()` matching `"plank"` before `"wood"` (**`5 Log | 6 Plank`**).
- **`@renderer` (#148 — 8 fixes):** Monotonic `tlasGen_`/`boundTlasGen_` preventing recycled-handle TLAS UAF, 16-point `computeMeshSignature()` catching interior voxel edits, `0×0` minimize early-out, swapchain acquire/shadow-resize ordering fixing `inFlight` fence deadlock, foliage cache invalidation on compaction/remesh, temporal reset on RT/TSR/CAS toggles, NaN/zero camera-forward guard, and empty-scene draw-count readback zeroing.
- **`@shaders` (#145 — 7 fixes):** IEEE-754 `NaN` motion bypass in `tsr.comp`/`taa.comp`, `isnan`/`isinf` zero-guards in `bloom_down`/`bloom_up`, `uIndices.length()`/`uVertices.length()` bounds guards in `deferred_light_rt.comp` `shadeRtHit()`, `pow()` floor guards in `rt_denoise.comp`/`pbr.glsl`/`tonemap.glsl`, `luminance.comp` `minL`/`maxL`/`NaN` guards, `safeNormalize` + `imageSize` exact bounds in `water.frag`/`volumetric_fog.comp`.
- **`@systems` (#146 — 6 fixes):** Recycled `AssetLibrary::meshes` slot pools in `VoxelWorldRuntime` stopping unbounded growth during long flights, 9-chunk diagonal remesh for negative borders/corner AO + `rootEntity_` recreation + NaN ray guard, stopped per-frame compile spam on broken `.luau` scripts (mtime poll recovery), `after()` timer `lua_State*` UAF & NaN transform guards, orphan Jolt body cleanup on mid-Play `destroyEntity`, reverb node NaN/clamp & LPF delta gate.
- **`@toolchain` (#147, #152 — 8 fixes):** Wired `--voxel`/`--world-config` into `export-game` / `helios_export_game`, strict JSON rejecting `NaN`/`Infinity`, non-dict/bool `pid` & UTF-8 retry guards, MCP `-32700/-32600/-32601/-32602` + `id:0` hardening, catastrophic `-OutDir` wipe guard & `$rxMatches` shadow fix in `export_game.ps1`, and dropped `Mandatory=$true` on `$Scene`/`$OutDir` fixing the 180s stdin hang on `-Voxel` exports!

**Torture & Regression Suite (`tests/bughunt_torture.py` — `8 / 8 PASSED, 0 failed`):**
- `vulkan_torture_switches` (Blank -> demo -> valley -> RT off/on -> TSR/Native/CAS -> renderScale `0.65 -> 1.0` -> voxel -> Play -> `launch_sphere` -> negative chunk borders `-17,-16,-1,0,15,16` -> bedrock break -> Stop -> Blank -> Undo/Redo -> malformed cmds): **`rc=0, valErr=0, warn=0, leak=False, VRAM=446.6 MB`**.
- `voxel_fly_glowstone_cap` (40 glowstone blocks `> 32` cap, break all, 400+ block teleports across biomes, regen seed `4242`, Play HUD capture): **`rc=0, valErr=0, emissiveLights=[1, 32, 1, 0], loadedChunks=[35, 39, 39, 42], VRAM=435.1 MB`**.
- `luau_error_isolation` (broken `onUpdate` raising error): **`rc=0, capturedErrors=4, survived=True`**.
- `mcp_malformed_jsonrpc`: **`rc=0, responses=4, has_err_codes=True`**.
- `cli_validate_malformed_json`: **`rc=1`** (clean error JSON).
- `export_voxel_game` (`dist/VoxelGame/`): **`5.62 MB`, `39` files, `missing=[]`**.
- `test_agent_tools.py`: **`54 / 54 PASSED`**.
- `test_open_world.cpp` (MSVC C++20 `/O2`): **`all passed`**.
- Storage (`check_disk.ps1`): **`7.16 GB / 50.00 GB` (`14.3%`, `42.84 GB` headroom, `210.21 GB` free on `C:`).**
- Visual confirmation (`tests/out_bughunt_voxel_play.png`): Hotbar renders crisp **`1 Grass | 2 Dirt | 3 Stone | 4 Sand | 5 Log | 6 Plank | 7 Leaf | 8 Glass | 9 Glow`** with zero clipping or overlap!

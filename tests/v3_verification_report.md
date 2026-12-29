# Helios Engine 3.0 — Independent Verification Report

**Verdict: PASS**  
**Date:** 2026-12-28  
**Hardware:** Intel(R) Arc(TM) B580 Graphics (driver `32.0.101.6252`, Vulkan `1.3.295`, `VK_KHR_ray_query` + `VK_KHR_acceleration_structure`, scratch align `128B`)  
**Binaries:** `engine/build/Release/helios_engine.exe` (`5.2 MB`) & `engine/build/Release/helios_runtime.exe` (`4.85 MB`)

---

## 1. Build, Shaders & Vulkan Validation

- **Shaders:** `34 / 34` GLSL 460 + `VK_KHR_ray_query` entrypoints compiled via `glslc --target-env=vulkan1.3 -O` & validated via `spirv-val` (`0` errors, `0` warnings).
- **C++20 Release Build:** Both `helios_engine.exe` (`5.2 MB`) and `helios_runtime.exe` (`4.85 MB`) built cleanly (`0` errors, `0` warnings).
- **Vulkan Validation (`--validation --frames 20`):**
  - Default **Blank** (RT ON): **`0` engine errors, `0` warnings**
  - **`--demo`** Courtyard (RT ON): **`0` engine errors, `0` warnings**
  - **`--valley`** Open World (RT ON): **`0` engine errors, `0` warnings**

### Defects Caught & Verified Fixed
1. `src/core/application.cpp:659` (`@core`, #89): `mr` redefinition -> `addedMr`.
2. `src/renderer/renderer.cpp:2226` (`@renderer`, #88): `VK_PIPELINE_STAGE_2_COMPUTE_BIT` -> `VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT`.
3. `src/systems/physics.cpp` (`@systems`, #87): added missing `<Jolt/Physics/Body/BodyLockMulti.h>`.
4. `src/editor/editor.cpp` (`@editor`, #91): bumped dockspace ID to `HeliosMainDockSpace_v3` and docked `Material Editor` & `Sequencer` cleanly into `dockBottom` (eliminating first-launch floating popup overlap).

---

## 2. Performance & RT Benchmarks (Intel Arc B580)

| Scenario | Res | FPS (avg / inst) | P99 | GPU | CPU | Draws (Culled) | Tris | Foliage / Skin | RT / BLAS / TLAS | VRAM |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `v3_valley` (RT ON, 120f) | 1920x1080 | **152.8** / 437 | **12.03 ms** | **3.51 ms** | 1.12 ms | 602 (11) | 565,166 | 5,659 / 1 | ON / 21 / 110 | 672.0 MB |
| `v3_valley_rt_off` (RASTER, batch) | 1920x1080 | 95.5 / 1246 | 274.41 ms* | 3.91 ms | 0.86 ms | 602 (11) | 565,166 | 5,659 / 1 | OFF / 0 / 0 | 664.5 MB |
| `v3_demo_rt` (RT ON, 90f) | 1920x1080 | **127.5** / 217 | 274.06 ms* | **4.02 ms** | 1.15 ms | 669 (85) | 90,508 | 0 / 0 | ON / 28 / 110 | 710.4 MB |
| `v3_closeup_rt` (RT ON, 90f) | 1920x1080 | **120.2** / 1398 | 279.26 ms* | **4.39 ms** | 1.28 ms | 475 (279) | 90,508 | 0 / 0 | ON / 28 / 110 | 710.4 MB |
| `v3_blank` (RT ON, 90f) | 1920x1080 | **229.8** / 2771 | 224.10 ms* | **1.64 ms** | 0.88 ms | 1 (0) | 12 | 0 / 0 | ON / 1 / 1 | 707.7 MB |
| `v3_runtime` (`ValleyGame`, 90f) | 1280x720 | **169.2** | 190.83 ms* | **3.31 ms** | 1.09 ms | 570 (43) | 565,166 | 5,659 / 1 | ON / 21 / 110 | 646.4 MB |

*\*90-frame runs include the single Frame-1 shader/BLAS warmup inside the top 1%; 120-frame `v3_valley` steady-state P99 = `12.03 ms`.*

---

## 3. Feature, Exporter, MCP & World-Builder Verification

- **Standalone Export (`scripts/export_game.ps1` -> `dist/ValleyGame/`):** **`5.43 MB` total** (`4.85 MB` `helios_runtime.exe` + `0.42 MB` shaders + `0.17 MB` assets, `41` files, `within50MB: true`, `missing: []`). Boots directly into Play mode with Luau HUD (`HELIOS VALLEY 08:48`, `HW Ray Tracing + TSR Active`) and floating buoyant pool crate.
- **Undo/Redo + Prefabs + Playtest Audit (`v3_prefab_report.json`):** **`7 / 7 ok=True`** (`spawn_entity`, `undo`, `redo`, `save_prefab`, `spawn_prefab` custom + `assets/prefabs/lantern_post.prefab.json`, `playtest_audit` -> `passed: true, issues: [], warnings: []`).
- **MCP Stdio (`tools/helios_mcp.py`):** **`29` tools**, `rc=0`, `isError=False`, pure JSON-RPC stdout.
- **AI World-Builder (`helios_cli.py world`):** `scene create`, `terrain` (`valley`), `foliage` (`GrassTuft`), `architecture` (`lantern_alley`), `scene validate` — **`5 / 5 ok=True`**.
- **Storage (`scripts/check_disk.ps1`):** **`7.10 GB / 50.00 GB` (`14.2%`, `42.90 GB` headroom, `212.81 GB` free on `C:`).**

---

## 4. Visual Inspection Summary

- `tests/out_v3_valley.png`: Clean docked 6-tab Editor (`Content Browser | Environment & Post-FX | Material Editor | Sequencer | GPU Profiler | Console Log`), `RT ON`, `Quality` preset, lush valley terrain, 5,659 wind-swaying foliage instances, 32 glowing stone lanterns, buoyant wooden crate in turquoise pool, skeletal bronze `SentinelGuardian` patrolling east lawn, `Warn (0) | Error (0)`.
- `tests/out_v3_valley_rt_off.png`: Clean `RASTER` A/B fallback confirmed.
- `tests/out_v3_demo_rt.png`, `tests/out_v3_closeup_rt.png`, `tests/out_v3_blank.png`: Spotless docked Editor, sharp RT shadows/reflections, zero warnings/errors.
- `tests/out_v3_runtime.png`: Clean fullscreen editor-free game runtime with crisp Luau HUD, crosshair, RT+TSR active.

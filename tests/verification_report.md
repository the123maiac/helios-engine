# Helios Engine — Independent Verification Report

**Verdict: PASS**  
**Date:** 2026-12-28  
**Target Hardware:** Intel(R) Arc(TM) B580 Graphics (driver `32.0.101.6252`, Vulkan API `1.3.295`, loader `1.4.370.0`)  
**Executable:** `engine/build/Release/helios_engine.exe` (`4.67 MB`, MSVC `19.44.35230`, C++20, Ninja)

---

## 1. Build, Shader & Integration Summary

- **Shaders:** 24/24 GLSL 460 entrypoints compiled cleanly via `glslc --target-env=vulkan1.3 -O` (`0` errors, `0` warnings) and validated with `spirv-val --target-env vulkan1.3`.
- **C++20 Build:** Clean Release build (`helios_engine.exe`, `4.66 MB`) with `0` compiler errors, `0` linker errors, and `0` warnings across all engine TUs (`core`, `renderer`, `systems`, `editor`, `main.cpp`).
- **Vulkan Validation (`--validation --frames 20`):** **`0` engine validation errors, `0` validation warnings.**  
  *(Note: the single loader message for `C:\Program Files (x86)\Epic Games\Epic Online Services\...\EOSOverlayVkLayer-Win64.json` is an unrelated missing system overlay JSON on the host machine.)*

### Defects Caught & Verified Fixed
1. `cmake/Dependencies.cmake`: ImGuizmo sources reside under `src/ImGuizmo.cpp` (fixed by `@core`).
2. `cmake/Dependencies.cmake`: Removed `TINYGLTF_NO_EXTERNAL_IMAGE=0` which disabled external textures under `#ifdef` (fixed by `@core`).
3. `CMakeLists.txt`: Split `-I "${CMAKE_SOURCE_DIR}/src/shaders"` into two args so spaces in `breach thing` do not insert literal quotes under `VERBATIM` (fixed by `@core`).
4. `src/editor/editor.cpp`: ImGui `19313` compatibility (`ImTextureID` as `ImU64` + `ImGuiCol_NavCursor`) (fixed by `@editor`).
5. `src/renderer/mesh_manager.cpp`: Added `#define STB_IMAGE_IMPLEMENTATION` before `#include <tiny_gltf.h>` to resolve the 7 `stbi_*` symbols (fixed by `@renderer`).
6. `src/core/application.cpp` & `src/core/types.hpp`: Fixed Editor hero camera override (was copying `Player` feet transform at `y=0.04m`, hiding the pool and clipping the pediment) -> elevated cinematic framing `{2.6, 3.3, 15.0}` (fixed by `@core`).
7. `src/renderer/renderer.cpp`, `gpu_resources.hpp/.cpp`, `render_graph.cpp`: Added `VK_DESCRIPTOR_TYPE_SAMPLER` & `VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE` to `imguiPool_`; trimmed vertex attributes on `shadowPipe_`/`waterPipe_` (`pos`+`uv`); switched `GpuPassScope` to `ALL_COMMANDS_BIT` (eliminated all 6 Vulkan validation warnings — fixed by `@renderer`).
8. `src/systems/procedural_assets.cpp` & `assets/scripts/brazier_flicker.luau`: Fixed double-parented brazier coal offset (now sits squarely inside all 4 bronze bowls), boosted `sunIntensity` (`11.5`), angled `sunAzimuth` (`248°`), and warmed brazier firelight (`38.0` intensity) (fixed by `@systems`).
9. `src/shaders/ibl/sky_cube.comp`, `lighting/deferred_light.comp`, `lighting/volumetric_fog.comp`, `lighting/dust.*`, `common/tonemap.glsl`: Fixed premature stars above horizon (`nightFactor` shifted below `sunElev=-0.01`), enriched azure sky & golden sunset haze, improved sun-vs-IBL contrast (`diffuse=0.52`, `specular=0.90`), softened sunlit bokeh dust motes, tuned AgX Punchy (fixed by `@shaders`).
10. `src/editor/editor.cpp`: Replaced UTF-8 em-dash (`?` glyph) with ASCII `-`, clipped Outliner row text before right-edge eye toggle with ellipsis, separated toolbar `Sun` `HH:MM` pill from slider handle, balanced dock splits (fixed by `@editor`).
11. `src/systems/procedural_assets.cpp`: Added dedicated seamless `512²` `MediterraneanTerrain` PBR texture set (`Terrain_Albedo`, `Terrain_Normal`, `Terrain_ORM` — sandy soil, dry grass, olive scrub, pale limestone, zero masonry seams) for `OuterTerrain` (`25` textures, `14` materials) (fixed by `@systems`).
12. `src/core/types.hpp`: Pulled default Editor hero camera to `{2.7f, 3.25f, 16.8f}`, `yaw=0.13f`, `pitch=-0.04f` for clean sky headroom above the pediment and symmetric foreground framing of both braziers + broken column ruins (fixed by `@core`).

---

## 2. Performance & Telemetry (Intel Arc B580)

All runs execute the full 15-pass Vulkan 1.3 deferred pipeline (IBL bake, GPU frustum+Hi-Z cull, 4-cascade `2048²` CSM, 5-MRT G-Buffer, Hi-Z, half-res GTAO+blur, half-res SSGI+SSR, Deferred PBR, Water+Dust, Volumetric Fog, TAA, Auto-Exposure, 6-mip Bloom, Composite+AgX, ImGui).

| Scenario | Window | Viewport | Frames | Avg FPS | Avg Frame | Min | P99 | Max* | CPU (last) | GPU (last) | Draws (Culled) | Tris | VRAM |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `morning` (08:18) | 1920x1080 | 1453x817 | 120 | **206.45** | 4.84 ms | 0.47 ms | **5.12 ms** | 286.38 ms | 0.79 ms | **1.86 ms** | 94 (17) | 90,508 | 283.8 MB |
| `sunset` (17:30) | 1920x1080 | 1453x817 | 90 | **172.65** | 5.79 ms | 0.46 ms | 280.90 ms | 280.90 ms | 0.65 ms | **1.85 ms** | 94 (17) | 90,508 | 283.8 MB |
| `twilight` (18:17) | 1920x1080 | 1453x817 | 90 | **174.86** | 5.72 ms | 0.53 ms | 294.11 ms | 294.11 ms | 0.91 ms | **1.62 ms** | 94 (17) | 90,508 | 283.8 MB |
| `noon` (12:30) | 1920x1080 | 1453x817 | 90 | **165.67** | 6.04 ms | 0.47 ms | 307.31 ms | 307.31 ms | 0.83 ms | **1.88 ms** | 94 (17) | 90,508 | 283.8 MB |
| `play` (08:18, Jolt active) | 1280x720 | 813x457 | 90 | **350.82** | 2.85 ms | 0.46 ms | 122.59 ms | 122.59 ms | 0.77 ms | **1.05 ms** | 80 (31) | 90,508 | 203.9 MB |
| `validation` (08:18) | 1280x720 | 813x457 | 20 | **107.49** | 9.30 ms | 1.30 ms | 115.02 ms | 115.02 ms | 2.59 ms | **0.99 ms** | 92 (19) | 90,508 | 199.4 MB |

*\*Note: `Max` reflects one-time Frame-1 IBL bake / PSO warm-up. In the 120-frame `morning` run, steady-state `P99` is **5.12 ms** (~195 FPS). In 90-frame runs, the single startup frame falls inside the top 1% (`P99 == Max`). Play mode logs confirm Jolt initialized cleanly with `58 static, 14 dynamic, 0 kinematic` bodies, `7` procedural 48 kHz audio clips, and sandboxed Luau VM.*

---

## 3. Visual Inspection Verdict

Screenshots reviewed at high resolution:
- `engine/tests/out_morning.png` (08:18 golden morning)
- `engine/tests/out_sunset.png` (17:30 golden-hour sunset)
- `engine/tests/out_twilight.png` (18:17 starry twilight)
- `engine/tests/out_noon.png` (12:30 bright midday)
- `engine/tests/out_play.png` (1280x720 Play mode HUD + active physics)

**Assessment:**
- **Textures & Materials:** Crisp, varied, seamless procedural PBR sets (travertine flagstones, veined white Carrara marble, carved limestone blocks, cedar wood crates, hammered bronze tripod braziers, glowing ember beds, sunken turquoise mosaic tiles). Zero missing-texture pink surfaces, zero obvious UV stretching.
- **Shadows & Grounding:** Soft, well-anchored shadows beneath columns, altar, urns, braziers, wooden crates, and carved stone block stacks. No severe peter-panning or shadow acne. All 4 brazier coal beds sit cleanly inside their bowls.
- **Reflective Pool:** Convincing water with dual animated ripples, Fresnel reflections of the sky/columns, Beer-Lambert turquoise-to-emerald absorption, visible mosaic pool bed, and golden specular shimmer at sunset.
- **Atmosphere & Tonemapping:** `out_sunset.png` is genuinely cinematic — golden sun pouring through the archway with bloom/volumetric haze, warm amber firelight from braziers kissing the fluted marble, starry dusk sky isolated properly to `out_twilight.png`, clean azure midday sky in `out_noon.png`. No blown-out whiteout, crushed blacks, or TAA ghosting.
- **Editor UI:** Sharp UE5-inspired charcoal-slate + amber docked theme. Outliner ellipsis truncation clears eye toggles cleanly, Toolbar `Sun` `HH:MM` pill does not overlap the handle, Play banner uses crisp ASCII `-`, Console Log shows `Warn (0)  Error (0)`.
- **Framing:** Hero Editor camera (`{2.7, 3.25, 16.8}`) cleanly frames the full pool, both foreground bronze braziers, broken marble ruins, fluted portico with clean sky headroom above the pediment peak, archway, astrolabe, rolling Mediterranean scrub hills, and both physics stacks.

### Minor Non-Blocking Notes
1. **Compute pass timestamp granularity:** Total GPU frame time (`1.05–1.88 ms`) is accurate, and `CSM`, `G-Buffer`, `Hi-Z`, `GTAO`, `Water+Dust`, `Bloom`, `UI` measure cleanly, while back-to-back compute passes (`SSGI+SSR`, `Deferred PBR`, `Volumetric Fog`, `TAA`, `Composite`) collapse to `0.001–0.002 ms` on Arc B580 without per-pass execution barriers in the query scopes.

---

## 4. Storage Usage vs. 50 GB Budget

From `engine/scripts/check_disk.ps1`:

| Component | Size |
|---|---:|
| VS 2022 Build Tools | 3.34 GB |
| Windows 10/11 SDK | 1.68 GB |
| Vulkan SDK 1.4.370.0 | 1.17 GB |
| CMake (standalone) | 142.9 MB |
| Ninja (standalone) | 0.6 MB |
| **Toolchain Subtotal** | **6.33 GB** |
| `engine/build` (`Release`, incl. `_deps` 551.65 MB) | 644.8 MB |
| `engine/tests` (logs + 6 PNG screenshots) | 13.2 MB |
| `engine/src` | 0.8 MB |
| **Engine Subtotal** | **658.9 MB** |
| **GRAND TOTAL** | **6.98 GB / 50.00 GB (14.0%)** |

Headroom: **43.02 GB** (`213.72 GB` free on `C:`).

---

## 5. Blank Default Scene & `--demo` Mode Verification (2026-12-28)

**Verdict: PASS**  
Default launch now opens a clean, usable **Blank Scene** (`2` entities: `SunLight` + `Ground` with crisp procedural matte slate-gray 1m/5m `EditorGrid` PBR floor, `120m×120m` static `Box` collider, zero phantom water/dust/props), while the full **Sunlit Ancient Temple Courtyard** demo remains accessible via `--demo` (`--temple`) and `File -> Open Temple Courtyard Demo`.

| Scenario | Args | Entities | Draws | Tris | Avg FPS | GPU (last) | VRAM |
|---|---|---:|---:|---:|---:|---:|---:|
| `validation` | `--validation --frames 20` (default blank) | 2 | 1 | 12 | — | — | — |
| `blank` | default (1920x1080 / 1453x817, 90f) | 2 | 1 | 12 | **147.43** (`2942` inst.) | **2.24 ms** | 288.3 MB |
| `blank_play` | default `--play` (1280x720 / 813x457, 90f) | 3 | 1 | 12 | **327.18** (`545` inst.) | **0.88 ms** | 208.4 MB |
| `morning` | `--demo` (1920x1080 / 1453x817, 120f) | 127 | 94 (17 culled) | 90,508 | **175.16** (`9.11 ms` P99) | **1.85 ms** | 288.3 MB |
| `sunset` | `--demo --time-of-day 17.5` (90f) | 127 | 94 (17 culled) | 90,508 | **142.18** | **2.98 ms** | 288.3 MB |
| `twilight` | `--demo --time-of-day 18.3` (90f) | 127 | 94 (17 culled) | 90,508 | **164.90** | **1.62 ms** | 288.3 MB |
| `noon` | `--demo --time-of-day 12.5` (90f) | 127 | 94 (17 culled) | 90,508 | **158.31** | **1.89 ms** | 288.3 MB |
| `play` | `--demo --play` (1280x720 / 813x457, 90f) | 127 | 80 (31 culled) | 90,508 | **249.06** | **1.04 ms** | 208.4 MB |

- **Vulkan validation (default blank scene):** `0` engine Vulkan errors, `0` warnings.
- **Visual check (`out_blank.png`, `out_blank_play.png`, `out_morning.png`):** Clean bright daylight sky + crisp slate architectural 1m/5m grid floor; zero phantom water, dust, or temple props; Play mode spawns `Player` solidly on the `1 static` ground collider; `Details` panel displays Quick Start instructions and scene summary (`32` meshes, `15` materials, `28` textures); `--demo` renders the full Temple Courtyard intact.
- **Disk usage:** **`6.98 GB / 50.00 GB` (`14.0%`, `43.02 GB` headroom).**

---

## 6. UE5-Class Graphics Upgrade Verification (2026-12-28)

**Verdict: PASS**  
Night-and-day visual leap confirmed across all 8 captures (`4096²` CSM, `1024²` SkyCube, `64²` irradiance w/ 96 samples, `256²` prefilter w/ 128 samples, `16×` anisotropy, seven parallel-generated `1024²` hero PBR sets, volumetric-shaded cumulus+cirrus clouds, procedural `fwidth()` `EditorGrid` w/ red X / blue Z axes & horizon fade, 16-step contact shadows, pool-proximity wetness, AgX Punchy, chromatic Voronoi caustics, RCAS TAA sharpening).

| Scenario | Args | Entities | Draws (Culled) | Avg FPS | Inst. FPS | GPU (last) | CPU (last) | VRAM |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `validation` | `--validation --frames 20` (blank) | 2 | 1 | — | — | — | — | — |
| `blank` | default (1920x1080 / 1453x817, 90f) | 2 | 1 (0) | **170.96** | 327 | **1.16 ms** | 0.71 ms | 612.9 MB |
| `blank_play` | default `--play` (1280x720 / 813x457, 90f) | 3 | 1 (0) | **464.39** | 1187 | **0.51 ms** | 1.32 ms | 533.0 MB |
| `morning` | `--demo` (1920x1080 / 1453x817, 120f) | 127 | 94 (17) | **146.50** | 1950 | **2.68 ms** (`13.36 ms` P99) | 0.67 ms | 612.9 MB |
| `sunset` | `--demo --time-of-day 17.5` (90f) | 127 | 94 (17) | **139.85** | 319 | **2.59 ms** | 1.02 ms | 612.9 MB |
| `twilight` | `--demo --time-of-day 18.28` (90f) | 127 | 94 (17) | **134.44** | — | **3.00 ms** | 1.11 ms | 612.9 MB |
| `noon` | `--demo --time-of-day 12.5` (90f) | 127 | 94 (17) | **130.43** | — | **2.75 ms** | 1.20 ms | 612.9 MB |
| `closeup` | `--demo --camera 1.8,2.2,6.2,10.3,-1.1` (90f) | 127 | 58 (53) | **120.34** | 207 | **4.92 ms** | 1.89 ms | 612.9 MB |
| `play` | `--demo --play` (1280x720 / 813x457, 90f) | 127 | 80 (31) | **242.46** | — | **1.78 ms** | 1.56 ms | 533.0 MB |

- **Polish round caught & verified fixed (`@shaders`, #54 -> #55):** Lifted stormy cumulus undersides to sunny pale blue/white clouds in `out_blank.png` / `out_blank_play.png`; tightened `EditorGrid` distance fade (`14–34m` minor / `30–56m` major) eliminating 720p moiré; softened AgX Punchy (`power=1.28`) + shadow toe so shadowed cedar crates keep crisp wood grain.
- **Vulkan validation (default blank):** **`0` engine Vulkan errors, `0` warnings.**
- **Build:** `engine/build/Release/helios_engine.exe` (`4.68 MB`, `0` errors, `0` warnings; shader rebuild `5.0s`).
- **Disk usage:** **`6.98 GB / 50.00 GB` (`14.0%`, `43.02 GB` headroom, `201.25 GB` free on `C:`).**

---

## 7. Automated Re-Run Script

Run `.\engine\tests\verify.ps1` (or `-SkipBuild`) to repeat build, default-blank validation (`0` engine Vulkan errors), all 8 screenshot/benchmark scenarios (blank + `--demo` + closeup), and disk budget checks.

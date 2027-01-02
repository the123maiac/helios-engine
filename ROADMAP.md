# Helios Engine Roadmap

This roadmap tracks where Helios Engine is, what comes next, and how AI-agent
tooling fits into the larger engine. Items are grouped by release theme; each
checkbox is a concrete deliverable. Nothing here is a promise of a date.

> **Baseline:** Helios Engine 3.0 - custom C++20 + Vulkan 1.3 engine with hardware
> ray tracing (`VK_KHR_ray_query`), clustered lighting, meshlets, TSR/CAS, GPU
> skinning, foliage instancing, procedural terrain, Jolt physics, miniaudio
> reverb/occlusion, sandboxed Luau scripting, Dear ImGui editor, standalone
> `helios_runtime.exe` exporter, and zero-dependency Python CLI/MCP agent tools.

See [`docs/BIG_3D_ROADMAP.md`](docs/BIG_3D_ROADMAP.md) for the realistic
Unity/Unreal comparison: win on AI-made big 3D games, not everywhere.

## Guiding Principles

- **Vendor-neutral Vulkan 1.3** - never require `VK_NV_*` or `VK_AMD_*`
  extensions; keep the raster fallback healthy.
- **Windows + MSVC first** - build scripts target VS 2022 Build Tools, CMake,
  Ninja, and the Vulkan SDK. Other platforms are evaluated only after the core
  pipeline is stable.
- **Tiny footprint** - keep toolchain + source + build + assets well under the
  `50 GB` hard budget, and exported games under `50 MB`.
- **Text-first content** - scenes, prefabs, and scripts are reviewable JSON and
  `.luau` files; no opaque binary project format.
- **Agent-operable by default** - every workflow should be reachable from the
  JSON-first CLI, the stdlib-only MCP server, or a documented script, and
  should work offline when a GPU or compiled binary is unavailable.
- **No sockets, no surprises** - live editor control uses the `.helios/ipc/`
  file mailbox; automated runs never collide with interactive sessions.
- **Keep edits inside the checkout** - generated configs and runtime state live
  under the gitignored `.helios/` directory.

## Milestone Overview

| Milestone | Theme | Status |
|---|---|---|
| v3.0 | Engine 3.0 core, editor, runtime, CLI/MCP tools, installers, offline tests | Shipped |
| v3.1 | Agent tooling hardening and onboarding | In progress |
| v3.2 | Content pipeline and validation parity | Planned |
| v3.3 | Rendering and performance work | Planned |
| v3.4 | Gameplay and scripting depth | Planned |
| v3.5 | Editor and live workflow polish | Planned |
| v3.6 | Distribution, packaging, and CI | Planned |
| v4.0 | Next-generation engine exploration | Exploratory |

---

## v3.0 - Shipped Baseline

- [x] Vulkan 1.3 deferred renderer with bindless resources, clustered lighting,
      Hi-Z/meshlet culling, 4-cascade CSM, GTAO, SSGI, SSR, volumetric fog,
      TAA, bloom, AgX/ACES tonemapping
- [x] Hardware ray tracing (`VK_KHR_ray_query`) for soft sun shadows,
      reflections, and 1-bounce diffuse GI with raster fallback
- [x] Sparse-set ECS, hierarchy, JSON scene serializer, undo/redo, prefabs
- [x] Jolt Physics, procedural terrain, foliage scattering, skeletal animation,
      miniaudio spatial audio with reverb zones and occlusion
- [x] Sandboxed hot-reloading Luau scripting
- [x] Dear ImGui editor and tiny standalone runtime exporter
- [x] Zero-dependency `tools/helios_cli.py` and stdio MCP server
      `tools/helios_mcp.py` (31 tools)
- [x] Offline agent tooling test suite (`tests/test_agent_tools.py`)
- [x] Script Debugger in the editor: Luau debug hooks with breakpoints, call
      stack, frame locals/upvalues, runtime errors, step into/over/out,
      pause/continue, toolbar/menu controls, and `debug_*` batch/IPC commands

## v3.1 - Agent Tooling Hardening and Onboarding

Goal: make it fast and safe for an agent to go from a clean checkout to a
valid scene, script, build, and packaged game without guessing.

- [x] `scene lint` CLI + `helios_scene_lint` MCP tool for offline structural
      validation (IDs, parents/cycles, transforms, components, scripts,
      `RenderSettings`) with no compiled binary or GPU
- [x] `scripts/install.ps1` - idempotent Windows prerequisite installer
      (VS 2022 Build Tools C++ workload, CMake, Ninja, Vulkan SDK, Python 3)
      with `-DryRun` and per-component skip switches
- [x] `scripts/install_agents.ps1` - generates absolute-path agent configs
      (Claude/Antigravity, OpenCode, Codex, Hermes, Muse) under
      `.helios/agent-configs/` and self-tests CLI + MCP
- [x] Portable workspace configs and docs with no machine-specific paths
- [x] Script Debugger UI and runtime integration with deterministic debugger
      batch test (`tests/test_debugger.py`)
- [x] Editor Assistant and Beginners Guide design plans:
      `docs/EDITOR_ASSISTANT_PLAN.md` and `docs/BEGINNERS_GUIDE_PLAN.md`
- [x] Implement the Editor Assistant (NVIDIA NIM, Hugging Face, live `/v1/models` fetch, SSE streaming, 4 modes, Offline Recipes, proposal checkboxes, undo integration)
- [x] Write `docs/BEGINNERS_GUIDE.md`, `docs/LUAU_API.md`, `docs/MULTIPLAYER_GUIDE.md`, and playable `assets/scenes/arena_starter.json` example
- [x] `--content` / `--content-file` script creation and `script attach` / `helios_script_attach` parity across CLI and MCP
- [ ] Keep C++ `--validate-scene` and offline `scene lint` error categories in
      lockstep with a shared fixture corpus in `tests/`
- [ ] `scene diff` (semantic entity/settings diff) and safe `scene merge` / patch
      application for iterative agent edits
- [ ] Luau static checks in CLI/MCP: undefined `engine.*` calls, callback
      signature hints, and hot-reload-safe warnings
- [ ] Reusable task recipes under `docs/` or `tools_configs/` (e.g. "add a lit
      lantern path", "build and export a playable arena") with expected JSON
- [ ] Optional user-scope installer flag on `install_agents.ps1` (explicit
      opt-in) for agents that only read global configs
- [ ] CI-friendly offline checks: run `tests/test_agent_tools.py` on pull
      requests without requiring MSVC or a Vulkan GPU
- [ ] Structured JSON error codes on CLI/MCP failures (stable machine-readable
      `errorCode` field instead of only message strings)

## v3.2 - Content Pipeline and Validation Parity

Goal: make scene/prefab/asset workflows predictable as projects grow.

- [ ] Single asset manifest consumed by C++ `validate-scene`, Python
      `scene lint`, and MCP tools
- [ ] Validate mesh, material, animation, prefab, and audio references
      consistently in both C++ and Python
- [ ] Prefab overrides, nested prefab references, and safe instance unpacking
- [ ] Scene schema versioning + migration helper for older scene JSON
- [ ] Deterministic procedural generators (terrain/foliage/architecture) with
      golden-output tests and seed-stable previews
- [ ] Import pipeline for glTF meshes and PBR textures with validation reports
- [ ] Better diagnostics: entity path + component + JSON pointer in every error

## v3.3 - Rendering and Performance

Goal: push quality and frame-time stability on vendor-neutral hardware while
keeping the raster fallback healthy.

- [ ] RT denoiser and reflection/GI quality passes with regression captures
- [ ] TSR/CAS upscaler tuning and per-preset image-quality comparisons
- [ ] Shader hot-reload status surfaced through IPC `state.json`
- [ ] Automated performance regression harness (`--json-report` baselines in CI)
- [ ] GPU profiler timeline improvements in the editor
- [ ] GPU-driven culling and meshlet LOD refinements
- [ ] Renderer settings presets validated by schema and CLI

## v3.4 - Gameplay and Scripting Depth

Goal: make small games built in Helios feel complete without C++ changes.

- [ ] Broaden Luau `engine.*` API: entity queries, prefab helpers, input
      actions, timers, and structured events
- [ ] Save/load game state integration
- [ ] Input rebinding and controller support
- [ ] Animation state machine or layered playback helpers
- [ ] More audio controls (bus volumes, snapshots, occlusion tuning)
- [ ] Joint/constraint presets in scene JSON and CLI
- [ ] Deterministic playtest scenarios with pass/fail assertions in
      `playtest_audit`

## v3.5 - Editor and Live Workflow Polish

Goal: make interactive editing and live agent steering feel seamless.

- [ ] Batched live IPC commands with a single coalesced result
- [ ] Grouped undo transactions for scripts, world generators, and prefab spawns
- [ ] Inspector and content browser quality-of-life improvements
- [ ] Sequencer timeline editing improvements
- [ ] Live editor crash recovery and autosave snapshots under `.helios/`
- [ ] More MCP tools that mirror editor panels (material/sequencer/env)

## v3.6 - Distribution, Packaging, and CI

Goal: make builds and exported games easy to ship and reproduce.

- [ ] Export presets (resolution, fullscreen, default scene, icon/title metadata)
- [ ] Reproducible export verification (size budget, referenced asset manifest)
- [x] Automated GitHub Releases & Packages pipeline (`.github/workflows/release.yml`, GHCR container, GitHub npm, Win64 zips)
- [x] Cross-platform CI (`ubuntu-latest` + `windows-latest`) running offline agent tooling tests (`tests/test_agent_tools.py`)
- [ ] Code-signing hook for exported runtime (optional)
- [ ] Evaluate a Linux/Vulkan build path after the Windows pipeline stabilizes

## v4.0 - Exploration

Longer-horizon ideas, not yet committed:

- [ ] Multi-scene streaming / open-world cell loading
- [ ] Advanced global illumination / reflections beyond current RT pass
- [ ] Editor plugin or extension surface for custom tools
- [ ] Cloud-free collaborative scene workflow built on text scenes + IPC

---

## AI Agent Tooling Track

The CLI and MCP server are the primary interface for AI coding agents. This
track is prioritized inside each milestone whenever it unblocks the core loop
**discover -> author -> validate -> build -> capture -> inspect -> export**.

### Current Surface (v3.1)

| Area | CLI | MCP | Notes |
|---|---|---|---|
| Health/build | `doctor`, `status`, `build`, `validate` | `helios_doctor`, `helios_status`, `helios_build`, `helios_validate` | JSON output, pretty flag global |
| Scenes | `scene list/info/create/validate/lint/export-*/add-entity/update-entity/delete-entity/set-settings` | `helios_scene_*` (incl. `helios_scene_lint`) | `lint` is offline; `validate` uses the binary |
| Scripts | `script list/create/attach` | `helios_script_list/create/attach` | templates, `--content`, `--content-file` |
| World/prefabs | `world terrain/foliage/architecture`, `prefab list/save/spawn` | `helios_generate_terrain`, `helios_scatter_foliage`, `helios_build_architecture`, `helios_*_prefab` | deterministic seeds |
| Capture/QA/export | `capture`, `playtest`, `export-game` | `helios_render_capture`, `helios_playtest_audit`, `helios_export_game` | JSON reports |
| Live editor | `launch`, `live ...` | `helios_launch_editor`, `helios_live_*`, `helios_undo`, `helios_redo` | file mailbox IPC, no sockets |
| Script debugger | `--batch-commands`, `live` | `debug_state`, `debug_set_breakpoints`, `debug_step`, `debug_continue`, `debug_abort` | Luau debug hooks, deterministic fixtures |

### Next Agent Tooling Deliverables

- [x] Offline scene lint + MCP exposure
- [x] One-shot prerequisite installer (`scripts/install.ps1`)
- [x] Local agent config generator (`scripts/install_agents.ps1`)
- [x] Editor script debugger with batch/IPC control flow and runtime test
- [ ] Shared validation fixtures between C++ and Python
- [ ] `scene diff` / patch workflow
- [ ] Luau static diagnostics
- [ ] Machine-readable CLI/MCP error codes
- [ ] Agent recipe library with golden reports
- [ ] Optional global config install mode

### Non-Goals for Now

- No cloud services, telemetry, or network sockets in agent tooling.
- No Python package dependencies outside the standard library.
- No vendor-specific Vulkan extensions as a requirement.
- No binary-only scene format that agents cannot review.

---

## How to Help / Verify

- Offline agent tooling suite (no GPU or compiled binary):
  ```powershell
  python tests/test_agent_tools.py
  ```
- Install build prerequisites:
  ```powershell
  .\scripts\install.ps1 -DryRun
  .\scripts\install.ps1 -Yes
  ```
- Generate local agent configs after changes:
  ```powershell
  .\scripts\install_agents.ps1 -Force
  ```
- See [`AGENTS.md`](AGENTS.md), [`docs/AGENT_GUIDE.md`](docs/AGENT_GUIDE.md),
  [`docs/AGENT_SETUP.md`](docs/AGENT_SETUP.md), and
  [`docs/scene.schema.json`](docs/scene.schema.json).

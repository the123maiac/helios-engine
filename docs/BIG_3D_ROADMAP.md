# Helios vs Unity/Unreal: Realistic Big-3D Roadmap

Helios will not beat Unreal Engine everywhere. Unreal has decades of work,
huge teams, console pipelines, and a massive asset ecosystem. The realistic
win is narrower and achievable:

> **Be the best engine for AI-made big 3D games**: an AI agent (or a solo
> dev with one) goes from idea to a playable, good-looking, multiplayer big
> 3D game faster in Helios than in Unity or Unreal, with proof (FPS,
> screenshots, tests) at every step.

## Where Helios can win

1. **AI-native workflow** - JSON CLI + MCP tools, text-first scenes/prefabs/
   scripts, offline validators (`scene lint/audit`, `model validate`,
   `prefab validate`) that catch broken AI-generated content before import.
2. **AI asset pipeline** - image-to-3D (e.g. TRELLIS.2) -> GLB validation ->
   auto LOD/collision -> in-engine import, no manual Blender round-trip.
3. **Tiny + fast** - ~5 MB runtime, instant startup, vendor-neutral Vulkan 1.3
   ray tracing that runs well on mid GPUs (Arc B580 class), not just flagships.
4. **Big worlds without the bloat** - streaming/LOD/floating origin, voxel +
   terrain, foliage instancing, steady-state FPS telemetry in every capture.

## Hard systems (lead: engine/core work)

- Renderer/RT: denoise quality, GI, shadows, SSR, upscaling, perf budgets
- Open world: chunk streaming, LOD, floating origin, save/load at scale
- Editor: viewport, gizmos, multi-select, autosave, live AI assistant panel
- Gameplay: Jolt physics/vehicles, animation, spatial audio, Luau depth
- Multiplayer: UDP + dedicated server, interest culling, bandwidth budgets
- Export: one-click standalone game, quality presets, packaging size budget
- Proof game: one big sample game (open-world parkour/city) that exercises
  all of the above and is benchmarked every sprint

## Support systems (validators, docs, tests, CI)

- Offline validation for every AI-generated asset type (scene, prefab, GLB,
  script, world config) with triangle/light/draw-call budgets
- Docs an agent can follow without guessing; benchmark tables kept current
- Offline test suite green on every PR; no merge without owner approval

## Rules

- No fake numbers: FPS/GPU ms/VRAM from real captures, before/after.
- API keys from secure environment variables only; never printed/committed.
- No paid credits or merges without Elijah's approval.
- Each sprint ends with PR links, screenshots, and a bridge status reply.

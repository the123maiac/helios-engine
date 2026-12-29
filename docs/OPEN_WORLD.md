# Helios Open World — voxel terrain, streaming, LOD, biomes

A Minecraft-style open-world core for Helios: chunked voxel terrain generated
deterministically from a seed, streamed around the player with LOD rings,
with **everything customizable from data** — block types, biomes, chunk size,
render/simulation distance, generation parameters, LOD policy, and rendering
(meshing mode, ambient occlusion, face shading, draw passes, mesh cache).

## What exists today

| Piece | Where |
|---|---|
| Block registry (custom block types as data) | `src/systems/open_world.hpp` `BlockRegistry` |
| Biome definitions + climate selection | `BiomeDefinition`, `VoxelWorld::sampleClimate/selectBiome` |
| World generation (hills, mountains, caves, ores, trees, water) | `VoxelWorld::generateChunk` |
| Chunk storage + world-space editing | `VoxelChunk`, `VoxelWorld::getBlock/setBlock` |
| Greedy chunk meshing (AO + face shading, draw-pass groups) | `buildChunkMesh` |
| Dirty-only chunk mesh cache (LRU) | `ChunkMeshCache` |
| Frustum culling + chunk bounds | `frustumFromViewProjection`, `frustumCullChunks`, `chunkBounds` |
| Streaming planner (load/unload/re-LOD, budgets, hysteresis) | `planStreaming` |
| Customizable world config | `assets/world/default_open_world.json` + `docs/open_world.schema.json` |
| Config validation + streaming preview CLI | `python tools/helios_cli.py world voxel` |
| Tests (no GPU needed) | `tests/test_open_world.cpp`, run via `tests/test_agent_tools.py` |

The core is dependency-free C++20 (no Vulkan/GLM/Jolt), so it is unit-testable
anywhere. **Not yet wired into the renderer/editor/physics** — see
"Integration roadmap" below. Nothing about existing scenes changes.

## Quick start

```powershell
python tools/helios_cli.py world voxel --pretty
python tools/helios_cli.py world voxel --world-config assets/world/default_open_world.json --center-chunk 12,-4 --pretty
```

The preview validates the config and reports the streaming plan geometry:
desired/simulated chunk counts, chunks per LOD ring, estimated block memory,
and how many frames the per-frame load budget needs to fill render distance.

## Customizing everything

Copy `assets/world/default_open_world.json` and edit:

- **Chunk geometry** — `chunk.width/depth/height`, `blockSizeMeters`.
- **Streaming** — `renderDistanceChunks` (circular), `simulationDistanceChunks`,
  `unloadHysteresisChunks` (prevents load/unload thrash at the edge),
  `maxChunksLoadedPerFrame` / `maxChunksMeshedPerFrame` budgets (0 = unlimited).
- **LOD rings** — distance → `lod`, `meshStride` (1 = full detail, 2/4 = coarse
  distant mesh), `generateFeatures` (trees), `simulate` (physics/AI).
- **Generation** — `seed`, sea level, base height/amplitude, terrain frequency/
  octaves/persistence/lacunarity, mountain amplitude/frequency, cave
  threshold/frequency/depth, ore density, tree density multiplier, beach/snow
  heights, and which block names fill each generation role.
- **Climate** — temperature/moisture frequencies driving biome selection.
- **Blocks** — add your own: unique `id` + `name`, material, solid/opaque/
  collidable/liquid flags, hardness, friction, light emission, atlas tiles.
  Air must stay id 0. Then reference the name from biomes/generation roles.
- **Biomes** — temperature/moisture/elevation ranges, height offset/scale,
  surface/subsurface/underwater blocks, tree/foliage density. Selection picks
  the best climate fit, so overlapping ranges blend by score.
- **Rendering** — `rendering.meshing` (`greedy`/`naive`), `ambientOcclusion` +
  `aoStrength`, `faceShading` + per-direction shades (`topShade`/`bottomShade`/
  `xShade`/`zShade`), `separateTransparentPass`, `cullBottomFaces`,
  `treatUnloadedAsAir`, `uvPadding` (atlas bleeding), `maxCachedChunkMeshes`,
  `frustumCulling`. Blocks may also set `renderPass`
  (`auto`/`opaque`/`transparent`/`liquid`).

In C++, the same knobs are `helios::openworld::WorldConfig`, and custom blocks
register at runtime:

```cpp
using namespace helios::openworld;
BlockRegistry registry;
BlockDefinition ruby{100, "ruby_block", "Ruby Block", "VoxelRuby"};
ruby.hardness = 5.0f;
registry.registerBlock(ruby);

WorldConfig cfg;
cfg.seed = 42;
cfg.renderDistanceChunks = 12;
VoxelWorld world(cfg, registry);
auto plan = planStreaming(cfg, playerChunk, loadedLodByChunk);
for (const auto& req : plan.toLoad) {
    world.generateChunk(req.coord, req.generateFeatures);
    VoxelMesh mesh = buildChunkMesh(world, req.coord, req.meshStride);
    // upload mesh, spawn collider, ...
}
```

## Design notes

- **Deterministic**: climate, height, caves, ores, and trees are pure functions
  of seed + config + world position. Chunks generate identically in any order,
  including negative coordinates; tree canopies crossing chunk borders are
  handled with a 2-block feature apron.
- **Meshing**: only exposed faces are emitted; opaque neighbours cull shared
  faces, transparent blocks (glass/water/leaves) cull only against themselves.
  Border edits dirty neighbouring chunks for remeshing. Greedy mode (default,
  stride 1) merges coplanar faces with the same block/tile/AO pattern into
  rectangles — a generated chunk drops from ~2,180 faces to ~630 quads
  (−71%, mesh bytes 488 KB → 141 KB). `VoxelMesh::sourceFaceCount` reports the
  pre-merge count. Merged UVs repeat the atlas tile, so wrap inside the tile
  in the shader using the per-vertex `tiles` attribute:
  `uv = tileOrigin + fract((uv - tileOrigin) * atlasDims) / atlasDims`.
- **Shading**: per-vertex colours bake block tint × directional face shade ×
  ambient occlusion (edge/diagonal occluders in front of the face); emissive
  blocks glow at their light level. The AO-aware triangulation diagonal keeps
  interpolation gradients following the occlusion. No per-frame cost.
- **Draw passes**: faces are grouped opaque → transparent → liquid, then by
  material (`VoxelMesh::groups`: one bind + one draw per group; opaque first
  for early-Z, liquid last for correct blending).
- **Mesh cache**: `ChunkMeshCache::getOrBuild` rebuilds only dirty chunks (or
  stride/render-config changes), clears the dirty flag, and LRU-evicts past
  `maxCachedChunkMeshes` — unchanged chunks are a hash lookup per frame.
- **Culling**: `chunkBounds` + `frustumFromViewProjection`/`frustumCullChunks`
  give visible chunks front-to-back for early-Z; mesh-local `bounds` are in
  `VoxelMesh`. `cullBottomFaces` skips the never-visible chunk underside, and
  `treatUnloadedAsAir=false` hides border walls against unloaded chunks.
- **LOD**: distant rings skip feature generation and mesh at stride 2/4,
  sampling every Nth block into larger cubes — cheap silhouettes for the
  horizon while nearby chunks stay full detail.
- **Streaming**: nearest-first load order, per-frame load/mesh budgets (with
  deferred counts), unload hysteresis, LOD hysteresis dead-band around ring
  boundaries (no remesh thrash when strafing an edge), and explicit re-LOD
  requests when the player moves.

## Integration roadmap (next slices)

1. Renderer: upload `VoxelMesh` groups per chunk into the bindless mesh
   manager (atlas material with tile-repeat wrapping, vertex-colour AO/shade),
   drive `ChunkMeshCache` + `frustumCullChunks` per frame.
2. Physics: Jolt static compound/box colliders for simulated chunks only,
   rebuilt on edit.
3. Editor: open-world panel (config editor, biome/block palettes, brush),
   play-mode chunk streaming around the player controller.
4. Persistence: save edited chunks (delta vs. generated) + config in scene JSON.
5. Lighting: per-block light propagation for emissive blocks/caves (baked AO
   and face shading already cover the cheap ambient term).

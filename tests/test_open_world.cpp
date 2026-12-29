// Standalone open-world core tests: no Vulkan/GPU/window required.
// Build: g++ -std=c++20 -I src tests/test_open_world.cpp src/systems/open_world.cpp
#include "systems/open_world.hpp"

#include <cassert>
#include <cstdio>
#include <algorithm>
#include <array>
#include <unordered_map>

using namespace helios::openworld;

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("[FAIL] %s:%d %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

int main() {
    // Negative coordinates map to the correct chunk/local cell.
    WorldConfig cfg;
    CHECK(chunkCoordForBlock(cfg, -1, -17) == (ChunkCoord{-1, -2}));
    CHECK(localBlockCoord(cfg, {-1, 5, -17}) == (Vec3i{15, 5, 15}));
    CHECK(validateWorldConfig(cfg, BlockRegistry{}).empty());

    // Custom blocks are data-only.
    BlockRegistry registry;
    BlockDefinition ruby;
    ruby.id = 100;
    ruby.name = "ruby_block";
    ruby.displayName = "Ruby Block";
    ruby.materialName = "VoxelRuby";
    ruby.hardness = 5.0f;
    ruby.lightEmission = 4;
    CHECK(registry.registerBlock(ruby));
    CHECK(!registry.registerBlock(ruby)); // duplicate rejected without replace
    CHECK(registry.idOf("ruby_block") == 100);

    // Invalid configs are reported, not silently accepted.
    WorldConfig bad = cfg;
    bad.simulationDistanceChunks = bad.renderDistanceChunks + 1;
    bad.biomes = defaultBiomes();
    bad.biomes[0].surfaceBlock = "does_not_exist";
    CHECK(validateWorldConfig(bad, registry).size() >= 2);

    // Deterministic generation: same seed/config -> identical chunk.
    VoxelWorld worldA(cfg, registry);
    VoxelWorld worldB(cfg, registry);
    const VoxelChunk& a = worldA.generateChunk({0, 0});
    const VoxelChunk& b = worldB.generateChunk({0, 0});
    CHECK(a.blocks == b.blocks);
    CHECK(a.solidBlockCount() > 1000);
    CHECK(a.get(0, 0, 0) == registry.idOf("bedrock"));

    WorldConfig otherSeed = cfg;
    otherSeed.seed = 9999;
    VoxelWorld worldC(otherSeed, registry);
    CHECK(worldC.generateChunk({0, 0}).blocks != a.blocks);

    // Custom chunk geometry + generation params are honoured.
    WorldConfig small = cfg;
    small.chunkWidth = 8;
    small.chunkDepth = 8;
    small.chunkHeight = 32;
    small.seaLevel = 10;
    small.baseHeight = 14.0f;
    small.caveThreshold = 2.0f; // caves off
    VoxelWorld smallWorld(small, registry);
    const VoxelChunk& sc = smallWorld.generateChunk({-3, 2});
    CHECK(sc.width == 8 && sc.height == 32 && sc.blocks.size() == 8u * 32u * 8u);

    // Biome selection follows climate ranges.
    const BiomeDefinition& desert = worldA.selectBiome({0.9f, 0.1f, 0.3f});
    CHECK(desert.id == "desert");
    const BiomeDefinition& snowy = worldA.selectBiome({0.1f, 0.6f, 0.3f});
    CHECK(snowy.id == "snowy");

    // Editing across a border dirties the neighbour chunk.
    worldA.generateChunk({1, 0});
    CHECK(worldA.setBlock({15, 40, 8}, registry.idOf("ruby_block")));
    CHECK(worldA.getBlock({15, 40, 8}) == 100);
    CHECK(worldA.chunk({1, 0})->dirty);
    CHECK(!worldA.setBlock({500, 40, 8}, 100)); // unloaded chunk

    // Meshing: isolated block = 6 faces; opaque neighbour culls shared faces.
    WorldConfig flat = cfg;
    flat.baseHeight = 4.0f;
    flat.heightAmplitude = 0.0f;
    flat.mountainAmplitude = 0.0f;
    flat.seaLevel = 0;
    flat.caveThreshold = 2.0f;
    flat.treeDensityMultiplier = 0.0f;
    VoxelWorld flatWorld(flat, registry);
    flatWorld.generateChunk({0, 0}, false);
    RenderConfig naive;
    naive.meshing = MeshingMode::Naive;
    const VoxelMesh naiveTerrain = buildChunkMesh(flatWorld, {0, 0}, 1, &naive);
    const size_t terrainFaces = naiveTerrain.faceCount();
    CHECK(terrainFaces > 0);
    // Greedy meshing merges the flat terrain into far fewer quads while
    // covering exactly the same exposed faces.
    const VoxelMesh greedyTerrain = buildChunkMesh(flatWorld, {0, 0});
    CHECK(greedyTerrain.sourceFaceCount == terrainFaces);
    CHECK(greedyTerrain.faceCount() < terrainFaces / 2);
    CHECK(greedyTerrain.colors.size() == greedyTerrain.positions.size());
    CHECK(greedyTerrain.tiles.size() == greedyTerrain.positions.size());
    // A merged rectangle repeats its atlas tile (UV span wider than one tile).
    bool hasRepeatedTile = false;
    for (size_t f = 0; f < greedyTerrain.faceCount(); ++f) {
        float minU = 1e9f, maxU = -1e9f;
        for (size_t i = 0; i < 4; ++i) {
            minU = std::min(minU, greedyTerrain.uvs[f * 4 + i][0]);
            maxU = std::max(maxU, greedyTerrain.uvs[f * 4 + i][0]);
        }
        if (maxU - minU > 1.0f / 16.0f + 0.001f) hasRepeatedTile = true;
    }
    CHECK(hasRepeatedTile);
    // Draw groups partition the index buffer, opaque first.
    size_t groupedIndices = 0;
    for (size_t i = 0; i < greedyTerrain.groups.size(); ++i) {
        groupedIndices += greedyTerrain.groups[i].indexCount;
        if (i > 0) CHECK(greedyTerrain.groups[i].pass >= greedyTerrain.groups[i - 1].pass);
    }
    CHECK(groupedIndices == greedyTerrain.indices.size());
    CHECK(greedyTerrain.bounds.max[1] > greedyTerrain.bounds.min[1]);

    CHECK(flatWorld.setBlock({8, 20, 8}, registry.idOf("stone")));
    CHECK(buildChunkMesh(flatWorld, {0, 0}, 1, &naive).faceCount() == terrainFaces + 6);
    const size_t greedyOneBlock = buildChunkMesh(flatWorld, {0, 0}).faceCount();
    CHECK(flatWorld.setBlock({9, 20, 8}, registry.idOf("stone")));
    CHECK(buildChunkMesh(flatWorld, {0, 0}, 1, &naive).faceCount() == terrainFaces + 10);
    // Greedy: the second block merges into the first (one box, still 6 quads).
    CHECK(buildChunkMesh(flatWorld, {0, 0}).faceCount() == greedyOneBlock);
    // Coarse LOD mesh is cheaper than full-detail naive.
    CHECK(buildChunkMesh(flatWorld, {0, 0}, 4).faceCount() < terrainFaces);
    // Bottom-face culling saves the whole underside of the chunk.
    RenderConfig noBottomCull = naive;
    noBottomCull.cullBottomFaces = false;
    CHECK(buildChunkMesh(flatWorld, {0, 0}, 1, &noBottomCull).faceCount() ==
          buildChunkMesh(flatWorld, {0, 0}, 1, &naive).faceCount() + 16 * 16);
    // Hiding border faces against unloaded chunks removes the chunk walls.
    RenderConfig hideBorders;
    hideBorders.treatUnloadedAsAir = false;
    CHECK(buildChunkMesh(flatWorld, {0, 0}, 1, &hideBorders).faceCount() <
          buildChunkMesh(flatWorld, {0, 0}).faceCount());

    // Baked AO + face shading: vertex colours are not uniform, and disabling
    // AO brightens occluded corners.
    CHECK(flatWorld.setBlock({9, 21, 8}, registry.idOf("stone"))); // occluder
    const VoxelMesh aoMesh = buildChunkMesh(flatWorld, {0, 0}, 1, &naive);
    float minLight = 1e9f, maxLight = -1e9f;
    for (const auto& c : aoMesh.colors) {
        minLight = std::min(minLight, c[0]);
        maxLight = std::max(maxLight, c[0]);
    }
    CHECK(minLight < maxLight);
    RenderConfig noAo = naive;
    noAo.ambientOcclusion = false;
    const VoxelMesh noAoMesh = buildChunkMesh(flatWorld, {0, 0}, 1, &noAo);
    double meanLight = 0.0, meanLightNoAo = 0.0;
    for (const auto& c : aoMesh.colors) meanLight += c[0];
    for (const auto& c : noAoMesh.colors) meanLightNoAo += c[0];
    CHECK(meanLightNoAo > meanLight); // AO only ever darkens

    // Transparent/liquid blocks land in later draw passes than opaque.
    CHECK(flatWorld.setBlock({4, 20, 4}, registry.idOf("glass")));
    CHECK(flatWorld.setBlock({5, 20, 4}, registry.idOf("water")));
    const VoxelMesh passMesh = buildChunkMesh(flatWorld, {0, 0});
    bool sawTransparent = false, sawLiquid = false;
    for (const auto& group : passMesh.groups) {
        if (group.pass == RenderPass::Transparent) sawTransparent = true;
        if (group.pass == RenderPass::Liquid) sawLiquid = true;
    }
    CHECK(sawTransparent && sawLiquid);
    CHECK(passMesh.groups.front().pass == RenderPass::Opaque);
    CHECK(passMesh.groups.back().pass == RenderPass::Liquid);

    // Mesh cache: clean chunks hit, edits/stride changes rebuild, LRU caps.
    WorldConfig cacheCfg = flat;
    cacheCfg.rendering.maxCachedChunkMeshes = 2;
    VoxelWorld cacheWorld(cacheCfg, registry);
    cacheWorld.generateChunk({0, 0}, false);
    cacheWorld.generateChunk({1, 0}, false);
    cacheWorld.generateChunk({2, 0}, false);
    ChunkMeshCache cache;
    const auto firstMesh = cache.getOrBuild(cacheWorld, {0, 0});
    CHECK(firstMesh && !cacheWorld.chunk({0, 0})->dirty);
    CHECK(cache.getOrBuild(cacheWorld, {0, 0}) == firstMesh);
    CHECK(cache.stats().hits == 1 && cache.stats().misses == 1);
    CHECK(cacheWorld.setBlock({8, 20, 8}, registry.idOf("stone")));
    CHECK(cache.getOrBuild(cacheWorld, {0, 0}) != firstMesh);
    CHECK(cache.stats().misses == 2);
    CHECK(cache.getOrBuild(cacheWorld, {0, 0}, 2) != nullptr); // stride change
    CHECK(cache.stats().misses == 3);
    CHECK(cache.getOrBuild(cacheWorld, {9, 9}) == nullptr);    // unloaded
    cache.getOrBuild(cacheWorld, {1, 0});
    cache.getOrBuild(cacheWorld, {2, 0});
    CHECK(cache.stats().entries <= 2 && cache.stats().evictions >= 1);
    CHECK(cache.stats().bytes > 0);

    // Frustum culling from a view-projection matrix (identity = NDC cube).
    std::array<float, 16> identity{};
    identity[0] = identity[5] = identity[10] = identity[15] = 1.0f;
    const Frustum frustum = frustumFromViewProjection(identity);
    CHECK(frustumIntersects(frustum, Aabb{{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}}));
    CHECK(!frustumIntersects(frustum, Aabb{{5.0f, 0.0f, 0.0f}, {6.0f, 1.0f, 1.0f}}));
    const Aabb bounds00 = chunkBounds(cfg, {0, 0});
    CHECK(bounds00.min[0] == 0.0f && bounds00.max[0] == 16.0f && bounds00.max[1] == 64.0f);
    const std::vector<ChunkDrawItem> drawItems{
        {{2, 0}, Aabb{{0.6f, -0.5f, -0.5f}, {0.9f, 0.5f, 0.5f}}},
        {{9, 9}, Aabb{{5.0f, 0.0f, 0.0f}, {6.0f, 1.0f, 1.0f}}},   // culled
        {{0, 0}, Aabb{{-0.2f, -0.2f, -0.2f}, {0.2f, 0.2f, 0.2f}}},
    };
    const auto visible = frustumCullChunks(drawItems, frustum, {0.0f, 0.0f, 0.0f});
    CHECK(visible.size() == 2 && visible[0] == 2 && visible[1] == 0); // front-to-back

    // Render config validation.
    WorldConfig badRender = cfg;
    badRender.rendering.aoStrength = 2.0f;
    badRender.rendering.uvPadding = 1.0f;
    CHECK(validateWorldConfig(badRender, registry).size() >= 2);
    CHECK(sanitizedWorldConfig(badRender).rendering.aoStrength == 1.0f);

    // Streaming: nearest-first loads, budget, LOD rings, hysteresis unload.
    WorldConfig stream = cfg;
    stream.renderDistanceChunks = 4;
    stream.simulationDistanceChunks = 2;
    stream.maxChunksLoadedPerFrame = 5;
    std::unordered_map<ChunkCoord, uint32_t, ChunkCoordHash> loaded;
    loaded[{0, 0}] = 99;   // wrong LOD -> update
    loaded[{6, 0}] = 3;    // inside hysteresis (4+2) -> keep
    loaded[{20, 0}] = 3;   // far away -> unload
    const StreamingPlan plan = planStreaming(stream, {0, 0}, loaded);
    CHECK(plan.desiredChunkCount == 49); // circle r=4: rows 1,7,7,7,9,7,7,7,1 -> 53? see below
    CHECK(plan.toLoad.size() == 5);
    CHECK(plan.deferredLoadCount == 43); // 48 missing - 5 budgeted
    CHECK(plan.toLoad.front().distanceChunks <= plan.toLoad.back().distanceChunks);
    CHECK(plan.toUnload.size() == 1 && plan.toUnload[0] == (ChunkCoord{20, 0}));
    CHECK(plan.toUpdateLod.size() == 1 && plan.toUpdateLod[0].coord == (ChunkCoord{0, 0}));
    CHECK(plan.simulatedChunkCount > 0 && plan.simulatedChunkCount < plan.desiredChunkCount);
    CHECK(lodRingForDistance(stream, 1.0f).lod == 0);
    CHECK(lodRingForDistance(stream, 7.0f).meshStride == 4);

    // LOD hysteresis: no remesh inside the dead-band, remesh outside it.
    WorldConfig hyst = cfg;
    hyst.renderDistanceChunks = 8;
    std::unordered_map<ChunkCoord, uint32_t, ChunkCoordHash> hystLoaded;
    hystLoaded[{2, 1}] = 0; // dist 2.24, desired lod 1, inside 2+0.5 dead-band
    hystLoaded[{1, 0}] = 1; // dist 1, desired lod 0, outside dead-band
    const StreamingPlan hystPlan = planStreaming(hyst, {0, 0}, hystLoaded);
    bool updatesBorder = false, updatesNear = false;
    for (const auto& req : hystPlan.toUpdateLod) {
        if (req.coord == (ChunkCoord{2, 1})) updatesBorder = true;
        if (req.coord == (ChunkCoord{1, 0})) updatesNear = true;
    }
    CHECK(!updatesBorder && updatesNear);
    hyst.lodHysteresisChunks = 0.0f;
    hyst.maxChunksMeshedPerFrame = 0; // unlimited, so both updates surface
    const StreamingPlan noHystPlan = planStreaming(hyst, {0, 0}, hystLoaded);
    bool updatesBorderNow = false;
    for (const auto& req : noHystPlan.toUpdateLod) {
        if (req.coord == (ChunkCoord{2, 1})) updatesBorderNow = true;
    }
    CHECK(updatesBorderNow);

    if (g_failures == 0) std::printf("open_world tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}

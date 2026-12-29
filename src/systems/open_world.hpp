#pragma once

// Open-world voxel core: customizable blocks, biomes, world generation,
// chunk streaming/LOD planning, greedy chunk meshing with baked ambient
// occlusion / face shading, draw-pass grouping, a dirty-only mesh cache,
// and frustum-culling helpers.
//
// This layer is intentionally dependency-free (no Vulkan/GLM/Jolt) so it can
// be unit-tested anywhere and reused by the renderer, physics, editor, and
// agent tooling. It does not by itself draw anything: integration code turns
// VoxelMesh + StreamingPlan into GPU meshes / colliders / editor entities.

#include <array>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace helios::openworld {

using BlockId = uint16_t;
inline constexpr BlockId kAirBlock = 0;

struct Vec3i {
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;
    bool operator==(const Vec3i&) const = default;
};

struct ChunkCoord {
    int32_t x = 0;
    int32_t z = 0;
    bool operator==(const ChunkCoord&) const = default;
};

struct ChunkCoordHash {
    std::size_t operator()(const ChunkCoord& c) const noexcept {
        // splitmix64-style mix of the two signed coordinates.
        uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(c.x)) * 0x9E3779B97F4A7C15ull;
        h ^= static_cast<uint64_t>(static_cast<uint32_t>(c.z)) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h ^= h >> 30;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 27;
        return static_cast<std::size_t>(h);
    }
};

// ---------------------------------------------------------------------------
// Blocks: every gameplay/render property is data, so games can register
// their own block types without touching engine code.
// ---------------------------------------------------------------------------
// Draw pass a block's faces land in. Auto derives it: liquid -> Liquid,
// non-opaque -> Transparent, otherwise Opaque.
enum class BlockRenderPass : uint8_t { Auto, Opaque, Transparent, Liquid };
enum class RenderPass : uint8_t { Opaque, Transparent, Liquid };

struct BlockDefinition {
    BlockId id = kAirBlock;
    std::string name{};          // stable id used in configs/saves, e.g. "grass"
    std::string displayName{};
    std::string materialName{};  // Helios material to render with
    bool solid = true;
    bool opaque = true;          // opaque neighbours cull shared faces
    bool collidable = true;
    bool liquid = false;
    float hardness = 1.0f;       // seconds-ish; <0 = unbreakable
    float friction = 0.6f;
    uint8_t lightEmission = 0;   // 0..15
    BlockRenderPass renderPass = BlockRenderPass::Auto;
    // Texture-atlas tile indices per face group.
    uint16_t topTile = 0;
    uint16_t sideTile = 0;
    uint16_t bottomTile = 0;
    std::array<float, 4> color{1.0f, 1.0f, 1.0f, 1.0f}; // tint / fallback colour
};

class BlockRegistry {
public:
    BlockRegistry(); // pre-populated with the default block set (air = 0)

    // Registers or (with replace=true) overwrites a definition.
    // Returns false for id/name collisions when replace is false.
    bool registerBlock(BlockDefinition def, bool replace = false);
    [[nodiscard]] const BlockDefinition* find(BlockId id) const;
    [[nodiscard]] const BlockDefinition* findByName(const std::string& name) const;
    [[nodiscard]] BlockId idOf(const std::string& name, BlockId fallback = kAirBlock) const;
    [[nodiscard]] const std::vector<BlockDefinition>& blocks() const { return blocks_; }
    [[nodiscard]] std::vector<std::string> validate() const;

private:
    std::vector<BlockDefinition> blocks_{};
    std::unordered_map<std::string, BlockId> byName_{};
};

// ---------------------------------------------------------------------------
// Biomes: selected from deterministic temperature / moisture / elevation
// climate noise. All ranges and surface rules are customizable.
// ---------------------------------------------------------------------------
struct BiomeDefinition {
    std::string id{};
    std::string displayName{};
    float temperatureMin = 0.0f;
    float temperatureMax = 1.0f;
    float moistureMin = 0.0f;
    float moistureMax = 1.0f;
    float elevationMin = 0.0f;   // mountain-noise value, 0..1
    float elevationMax = 1.0f;
    float heightOffset = 0.0f;   // blocks added to base height
    float heightScale = 1.0f;    // multiplier on terrain amplitude
    std::string surfaceBlock = "grass";
    std::string subsurfaceBlock = "dirt";
    std::string underwaterBlock = "sand";
    float treeDensity = 0.01f;   // probability per surface column, 0..1
    float foliageDensity = 0.25f;
};

struct ClimateSample {
    float temperature = 0.5f; // 0..1
    float moisture = 0.5f;    // 0..1
    float elevation = 0.5f;   // 0..1 mountain noise
};

// ---------------------------------------------------------------------------
// LOD rings: chunk distance -> detail level. meshStride > 1 builds a coarse
// mesh sampling every Nth block (cheap distant terrain).
// ---------------------------------------------------------------------------
struct LodRing {
    int32_t maxDistanceChunks = 2;
    uint32_t lod = 0;
    uint32_t meshStride = 1;
    bool generateFeatures = true; // trees etc.
    bool simulate = true;         // physics/AI ticking
};

// ---------------------------------------------------------------------------
// Rendering: meshing + shading + culling knobs, all customizable.
// ---------------------------------------------------------------------------
enum class MeshingMode : uint8_t {
    Greedy, // merge coplanar same-block/same-AO faces into rectangles (default)
    Naive,  // one quad per exposed face (debug / exact per-face data)
};

struct RenderConfig {
    MeshingMode meshing = MeshingMode::Greedy;
    bool ambientOcclusion = true;   // per-vertex AO baked into vertex colours
    float aoStrength = 0.65f;       // 0..1, how dark fully-occluded corners get
    bool faceShading = true;        // directional shade baked into vertex colours
    float topShade = 1.0f;
    float bottomShade = 0.55f;
    float xShade = 0.80f;           // +/-X faces
    float zShade = 0.68f;           // +/-Z faces
    bool separateTransparentPass = true; // opaque -> transparent -> liquid groups
    bool cullBottomFaces = true;    // skip underside of y=0 (never visible)
    bool treatUnloadedAsAir = true; // false: hide border faces vs unloaded chunks
    float uvPadding = 0.02f;        // tile-edge inset (fraction) vs atlas bleeding
    uint32_t maxCachedChunkMeshes = 512; // ChunkMeshCache LRU cap, 0 = unlimited
    bool frustumCulling = true;     // hint for integration code / cull helper
};

// ---------------------------------------------------------------------------
// World configuration: the single customizable knob-set for an open world.
// Mirrored by assets/world/default_open_world.json (see docs/OPEN_WORLD.md).
// ---------------------------------------------------------------------------
struct WorldConfig {
    uint32_t seed = 1337;

    // Chunk geometry
    uint32_t chunkWidth = 16;
    uint32_t chunkDepth = 16;
    uint32_t chunkHeight = 64;
    float blockSizeMeters = 1.0f;

    // Streaming
    int32_t renderDistanceChunks = 8;
    int32_t simulationDistanceChunks = 4;
    int32_t unloadHysteresisChunks = 2; // keep chunks this far past render distance
    float lodHysteresisChunks = 0.5f;   // dead-band around LOD ring boundaries
    uint32_t maxChunksLoadedPerFrame = 4;  // 0 = unlimited
    uint32_t maxChunksMeshedPerFrame = 2;  // 0 = unlimited
    std::vector<LodRing> lodRings{
        {2, 0, 1, true, true},
        {4, 1, 1, true, false},
        {6, 2, 2, false, false},
        {8, 3, 4, false, false},
    };

    // Terrain generation
    int32_t seaLevel = 22;
    float baseHeight = 28.0f;
    float heightAmplitude = 10.0f;
    float terrainFrequency = 0.012f;
    uint32_t terrainOctaves = 4;
    float terrainPersistence = 0.5f;
    float terrainLacunarity = 2.0f;
    float mountainAmplitude = 14.0f;
    float mountainFrequency = 0.004f;
    uint32_t subsurfaceDepth = 3;
    uint32_t bedrockDepth = 1;
    int32_t beachHeightAboveSea = 1;
    int32_t snowHeightAboveSea = 26;
    float caveThreshold = 0.72f;  // 3D noise above this carves caves; >=1 disables
    float caveFrequency = 0.045f;
    int32_t caveMinDepthBelowSurface = 4;
    float oreDensity = 0.012f;    // fraction of stone replaced by oreBlock
    float treeDensityMultiplier = 1.0f;

    // Climate / biomes
    float biomeFrequency = 0.0025f;
    float temperatureFrequency = 0.0018f;
    float moistureFrequency = 0.0022f;
    std::vector<BiomeDefinition> biomes{}; // empty = defaults (see defaultBiomes())

    // Generation block roles (names resolved through the BlockRegistry)
    std::string bedrockBlock = "bedrock";
    std::string stoneBlock = "stone";
    std::string sandBlock = "sand";
    std::string snowBlock = "snow";
    std::string waterBlock = "water";
    std::string trunkBlock = "wood";
    std::string leavesBlock = "leaves";
    std::string oreBlock = "coal_ore";

    // Texture atlas used by chunk meshing UVs
    uint32_t atlasColumns = 16;
    uint32_t atlasRows = 16;

    RenderConfig rendering{};
};

[[nodiscard]] std::vector<BiomeDefinition> defaultBiomes();
[[nodiscard]] std::vector<std::string> validateWorldConfig(const WorldConfig& cfg, const BlockRegistry& registry);
// Returns a copy with out-of-range values clamped into safe ranges.
[[nodiscard]] WorldConfig sanitizedWorldConfig(WorldConfig cfg);

// Coordinate helpers (correct for negative world coordinates).
[[nodiscard]] int32_t floorDiv(int32_t a, int32_t b);
[[nodiscard]] ChunkCoord chunkCoordForBlock(const WorldConfig& cfg, int32_t blockX, int32_t blockZ);
[[nodiscard]] Vec3i localBlockCoord(const WorldConfig& cfg, Vec3i worldBlock);

// ---------------------------------------------------------------------------
// Chunk storage
// ---------------------------------------------------------------------------
enum class ChunkState : uint8_t { Queued, Generating, Ready, Meshing, Active };

struct VoxelChunk {
    ChunkCoord coord{};
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    uint32_t lod = 0;
    ChunkState state = ChunkState::Queued;
    bool dirty = true; // needs (re)meshing
    std::vector<BlockId> blocks{}; // index = (y * depth + z) * width + x

    [[nodiscard]] bool inBounds(int32_t x, int32_t y, int32_t z) const {
        return x >= 0 && y >= 0 && z >= 0 &&
               x < static_cast<int32_t>(width) && y < static_cast<int32_t>(height) &&
               z < static_cast<int32_t>(depth);
    }
    [[nodiscard]] BlockId get(int32_t x, int32_t y, int32_t z) const {
        return inBounds(x, y, z) ? blocks[(static_cast<size_t>(y) * depth + z) * width + x] : kAirBlock;
    }
    void set(int32_t x, int32_t y, int32_t z, BlockId id) {
        if (inBounds(x, y, z)) blocks[(static_cast<size_t>(y) * depth + z) * width + x] = id;
    }
    [[nodiscard]] size_t solidBlockCount() const;
};

// ---------------------------------------------------------------------------
// Voxel world: chunk map + deterministic generation + editing
// ---------------------------------------------------------------------------
class VoxelWorld {
public:
    explicit VoxelWorld(WorldConfig config = {}, BlockRegistry registry = {});

    [[nodiscard]] const WorldConfig& config() const { return config_; }
    [[nodiscard]] const BlockRegistry& registry() const { return registry_; }
    [[nodiscard]] const std::vector<BiomeDefinition>& biomes() const { return biomes_; }
    [[nodiscard]] size_t loadedChunkCount() const { return chunks_.size(); }
    [[nodiscard]] const VoxelChunk* chunk(ChunkCoord coord) const;
    [[nodiscard]] std::vector<ChunkCoord> loadedChunks() const;

    // Climate / biome / height sampling is pure: same seed + config + column
    // always gives the same answer, in any chunk, in any order.
    [[nodiscard]] ClimateSample sampleClimate(int32_t blockX, int32_t blockZ) const;
    [[nodiscard]] const BiomeDefinition& selectBiome(const ClimateSample& climate) const;
    [[nodiscard]] int32_t sampleSurfaceHeight(int32_t blockX, int32_t blockZ) const;

    // Generates (or returns the existing) chunk. generateFeatures=false is
    // the cheap distant-LOD path: terrain strata only, no trees.
    VoxelChunk& generateChunk(ChunkCoord coord, bool generateFeatures = true);
    bool unloadChunk(ChunkCoord coord);
    // Clears a chunk's dirty flag after its mesh has been (re)built.
    bool markChunkMeshed(ChunkCoord coord);

    // World-space block access. Unloaded chunks read as air; setBlock only
    // writes into loaded chunks and dirties border neighbours for remeshing.
    [[nodiscard]] BlockId getBlock(Vec3i worldBlock) const;
    bool setBlock(Vec3i worldBlock, BlockId id);

private:
    WorldConfig config_;
    BlockRegistry registry_;
    std::vector<BiomeDefinition> biomes_;
    std::unordered_map<ChunkCoord, VoxelChunk, ChunkCoordHash> chunks_{};
};

// ---------------------------------------------------------------------------
// Chunk meshing: greedy rectangles (or naive exposed faces), baked AO +
// directional shading in vertex colours, faces grouped into draw passes.
// ---------------------------------------------------------------------------
struct Aabb {
    std::array<float, 3> min{0.0f, 0.0f, 0.0f};
    std::array<float, 3> max{0.0f, 0.0f, 0.0f};
    [[nodiscard]] std::array<float, 3> center() const {
        return {(min[0] + max[0]) * 0.5f, (min[1] + max[1]) * 0.5f, (min[2] + max[2]) * 0.5f};
    }
};

// One contiguous draw range: same pass + material, so the renderer can bind
// once and draw the range (groups are ordered opaque, transparent, liquid).
struct MeshGroup {
    RenderPass pass = RenderPass::Opaque;
    std::string materialName{};
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
    uint32_t faceOffset = 0;
    uint32_t faceCount = 0;
};

struct VoxelMesh {
    std::vector<std::array<float, 3>> positions{};
    std::vector<std::array<float, 3>> normals{};
    // Atlas-space UVs. Greedy rectangles repeat the tile, so UVs may extend
    // past one tile: wrap inside the tile in the shader using `tiles`, e.g.
    // uv = tileOrigin + fract((uv - tileOrigin) * atlasDims) / atlasDims.
    std::vector<std::array<float, 2>> uvs{};
    std::vector<std::array<float, 4>> colors{}; // tint * face shade * AO
    std::vector<uint16_t> tiles{};              // atlas tile per vertex
    std::vector<uint32_t> indices{};
    std::vector<BlockId> faceBlocks{}; // one entry per quad, for material splits
    std::vector<MeshGroup> groups{};
    Aabb bounds{};                     // local to chunk origin, meters
    size_t sourceFaceCount = 0;        // exposed faces before greedy merging
    uint32_t meshStride = 1;
    [[nodiscard]] size_t faceCount() const { return faceBlocks.size(); }
    [[nodiscard]] bool empty() const { return indices.empty(); }
    // Approximate GPU upload size of all vertex/index arrays.
    [[nodiscard]] size_t memoryBytes() const {
        return positions.size() * sizeof(positions[0]) + normals.size() * sizeof(normals[0]) +
               uvs.size() * sizeof(uvs[0]) + colors.size() * sizeof(colors[0]) +
               tiles.size() * sizeof(tiles[0]) + indices.size() * sizeof(indices[0]);
    }
};

// meshStride 1 = full detail; 2/4 = coarse LOD mesh (naive meshing; greedy
// merging applies at stride 1). Positions are in meters, local to the chunk
// origin (add coord * chunkSize * blockSizeMeters). `renderOverride` replaces
// cfg.rendering when given.
[[nodiscard]] VoxelMesh buildChunkMesh(const VoxelWorld& world, ChunkCoord coord,
                                       uint32_t meshStride = 1,
                                       const RenderConfig* renderOverride = nullptr);

// World-space bounds of a chunk column, for frustum / distance culling.
[[nodiscard]] Aabb chunkBounds(const WorldConfig& cfg, ChunkCoord coord);

// ---------------------------------------------------------------------------
// Chunk mesh cache: rebuilds only dirty chunks (or stride/config changes),
// LRU-evicts past RenderConfig::maxCachedChunkMeshes. This is the per-frame
// hot path: unchanged chunks are a hash lookup, not a remesh.
// ---------------------------------------------------------------------------
class ChunkMeshCache {
public:
    struct Stats {
        size_t hits = 0;
        size_t misses = 0;    // builds (first build + rebuilds)
        size_t evictions = 0;
        size_t entries = 0;
        size_t bytes = 0;     // sum of cached mesh memoryBytes()
    };

    // Returns the cached mesh when the chunk is clean and stride/config are
    // unchanged; otherwise rebuilds, clears the chunk's dirty flag, caches.
    // nullptr when the chunk is not loaded.
    std::shared_ptr<const VoxelMesh> getOrBuild(VoxelWorld& world, ChunkCoord coord,
                                                uint32_t meshStride = 1);
    void invalidate(ChunkCoord coord);
    void clear();
    [[nodiscard]] Stats stats() const;

private:
    struct Entry {
        std::shared_ptr<const VoxelMesh> mesh;
        uint32_t meshStride = 1;
        uint64_t configFingerprint = 0;
        uint64_t lastUsed = 0;
    };
    std::unordered_map<ChunkCoord, Entry, ChunkCoordHash> entries_{};
    uint64_t tick_ = 0;
    size_t hits_ = 0;
    size_t misses_ = 0;
    size_t evictions_ = 0;
};

// ---------------------------------------------------------------------------
// Frustum culling (dependency-free; planes from a view-projection matrix)
// ---------------------------------------------------------------------------
struct Plane {
    std::array<float, 3> normal{0.0f, 1.0f, 0.0f};
    float d = 0.0f; // signed distance: dot(normal, p) + d >= 0 is inside
};
struct Frustum {
    std::array<Plane, 6> planes{}; // left, right, bottom, top, near, far
};

// Column-major 4x4 (GLM/Vulkan convention). depthZeroToOne=true for Vulkan/D3D
// clip space, false for OpenGL -1..1 depth.
[[nodiscard]] Frustum frustumFromViewProjection(const std::array<float, 16>& viewProjection,
                                                bool depthZeroToOne = true);
[[nodiscard]] bool frustumIntersects(const Frustum& frustum, const Aabb& bounds);

struct ChunkDrawItem {
    ChunkCoord coord{};
    Aabb bounds{}; // world-space
};

// Indices of items inside the frustum, sorted front-to-back from `cameraPos`
// (early-Z friendly for opaque; reverse for transparent) when requested.
[[nodiscard]] std::vector<size_t> frustumCullChunks(const std::vector<ChunkDrawItem>& items,
                                                    const Frustum& frustum,
                                                    std::array<float, 3> cameraPos,
                                                    bool sortFrontToBack = true);

// ---------------------------------------------------------------------------
// Streaming planner: what to load / unload / re-LOD around a moving player,
// nearest first, respecting per-frame budgets and unload hysteresis.
// ---------------------------------------------------------------------------
struct ChunkRequest {
    ChunkCoord coord{};
    float distanceChunks = 0.0f;
    uint32_t lod = 0;
    uint32_t meshStride = 1;
    bool generateFeatures = true;
    bool simulate = false;
};

struct StreamingPlan {
    std::vector<ChunkRequest> toLoad{};       // budgeted, nearest first
    std::vector<ChunkCoord> toUnload{};       // farthest first
    std::vector<ChunkRequest> toUpdateLod{};  // loaded chunks whose LOD changed
    size_t desiredChunkCount = 0;             // chunks inside render distance
    size_t simulatedChunkCount = 0;
    size_t deferredLoadCount = 0;             // missing chunks past the load budget
    size_t deferredLodCount = 0;              // LOD updates past the mesh budget
};

[[nodiscard]] const LodRing& lodRingForDistance(const WorldConfig& cfg, float distanceChunks);
[[nodiscard]] StreamingPlan planStreaming(const WorldConfig& cfg, ChunkCoord centerChunk,
                                          const std::unordered_map<ChunkCoord, uint32_t, ChunkCoordHash>& loadedLodByChunk);

} // namespace helios::openworld

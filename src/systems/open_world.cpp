#include "systems/open_world.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace helios::openworld {
namespace {

float clampf(float v, float lo, float hi) { return std::clamp(v, lo, hi); }
bool finite(float v) { return std::isfinite(v); }

// Deterministic integer hash -> [0,1). Same inputs, same value, everywhere.
uint32_t hash32(int32_t x, int32_t y, int32_t z, uint32_t seed) {
    uint32_t h = seed + 0x9E3779B9u;
    h ^= static_cast<uint32_t>(x) * 0x85EBCA6Bu;
    h = (h << 13) | (h >> 19);
    h ^= static_cast<uint32_t>(y) * 0xC2B2AE35u;
    h = (h << 11) | (h >> 21);
    h ^= static_cast<uint32_t>(z) * 0x27D4EB2Fu;
    h ^= h >> 15;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return h;
}
float hash01(int32_t x, int32_t y, int32_t z, uint32_t seed) {
    return static_cast<float>(hash32(x, y, z, seed) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

float smooth(float t) { return t * t * (3.0f - 2.0f * t); }

float valueNoise2D(float x, float z, uint32_t seed) {
    const int32_t x0 = static_cast<int32_t>(std::floor(x));
    const int32_t z0 = static_cast<int32_t>(std::floor(z));
    const float fx = smooth(x - static_cast<float>(x0));
    const float fz = smooth(z - static_cast<float>(z0));
    const float a = hash01(x0, 0, z0, seed);
    const float b = hash01(x0 + 1, 0, z0, seed);
    const float c = hash01(x0, 0, z0 + 1, seed);
    const float d = hash01(x0 + 1, 0, z0 + 1, seed);
    return std::lerp(std::lerp(a, b, fx), std::lerp(c, d, fx), fz);
}

float fbm2D(float x, float z, uint32_t octaves, float persistence, float lacunarity, uint32_t seed) {
    float sum = 0.0f;
    float amp = 1.0f;
    float norm = 0.0f;
    float freq = 1.0f;
    for (uint32_t i = 0; i < octaves; ++i) {
        sum += amp * valueNoise2D(x * freq, z * freq, seed + i * 197u);
        norm += amp;
        amp *= persistence;
        freq *= lacunarity;
    }
    return norm > 0.0f ? sum / norm : 0.5f;
}

float valueNoise3D(float x, float y, float z, uint32_t seed) {
    const int32_t x0 = static_cast<int32_t>(std::floor(x));
    const int32_t y0 = static_cast<int32_t>(std::floor(y));
    const int32_t z0 = static_cast<int32_t>(std::floor(z));
    const float fx = smooth(x - static_cast<float>(x0));
    const float fy = smooth(y - static_cast<float>(y0));
    const float fz = smooth(z - static_cast<float>(z0));
    auto corner = [&](int32_t dx, int32_t dy, int32_t dz) {
        return hash01(x0 + dx, y0 + dy, z0 + dz, seed);
    };
    const float x00 = std::lerp(corner(0, 0, 0), corner(1, 0, 0), fx);
    const float x10 = std::lerp(corner(0, 1, 0), corner(1, 1, 0), fx);
    const float x01 = std::lerp(corner(0, 0, 1), corner(1, 0, 1), fx);
    const float x11 = std::lerp(corner(0, 1, 1), corner(1, 1, 1), fx);
    return std::lerp(std::lerp(x00, x10, fy), std::lerp(x01, x11, fy), fz);
}

BlockDefinition makeBlock(BlockId id, const char* name, const char* display, const char* material,
                          uint16_t top, uint16_t side, uint16_t bottom,
                          std::array<float, 4> color, float hardness) {
    BlockDefinition d;
    d.id = id;
    d.name = name;
    d.displayName = display;
    d.materialName = material;
    d.topTile = top;
    d.sideTile = side;
    d.bottomTile = bottom;
    d.color = color;
    d.hardness = hardness;
    return d;
}

} // namespace

// ---------------------------------------------------------------------------
// Block registry
// ---------------------------------------------------------------------------
BlockRegistry::BlockRegistry() {
    BlockDefinition air;
    air.id = kAirBlock;
    air.name = "air";
    air.displayName = "Air";
    air.solid = false;
    air.opaque = false;
    air.collidable = false;
    air.hardness = 0.0f;
    air.color = {0.0f, 0.0f, 0.0f, 0.0f};
    registerBlock(air);

    registerBlock(makeBlock(1, "grass", "Grass Block", "VoxelGrass", 0, 1, 2, {0.35f, 0.72f, 0.28f, 1.0f}, 0.6f));
    registerBlock(makeBlock(2, "dirt", "Dirt", "VoxelDirt", 2, 2, 2, {0.48f, 0.34f, 0.22f, 1.0f}, 0.5f));
    registerBlock(makeBlock(3, "stone", "Stone", "VoxelStone", 3, 3, 3, {0.52f, 0.52f, 0.55f, 1.0f}, 1.5f));
    registerBlock(makeBlock(4, "sand", "Sand", "VoxelSand", 4, 4, 4, {0.85f, 0.78f, 0.55f, 1.0f}, 0.5f));
    registerBlock(makeBlock(5, "wood", "Wood Log", "VoxelWood", 5, 6, 5, {0.45f, 0.33f, 0.20f, 1.0f}, 2.0f));
    registerBlock(makeBlock(6, "planks", "Wood Planks", "VoxelPlanks", 7, 7, 7, {0.68f, 0.54f, 0.34f, 1.0f}, 2.0f));
    registerBlock(makeBlock(7, "leaves", "Leaves", "VoxelLeaves", 8, 8, 8, {0.22f, 0.55f, 0.20f, 1.0f}, 0.2f));
    registerBlock(makeBlock(8, "glass", "Glass", "VoxelGlass", 9, 9, 9, {0.85f, 0.95f, 1.0f, 0.35f}, 0.3f));
    registerBlock(makeBlock(9, "bedrock", "Bedrock", "VoxelBedrock", 10, 10, 10, {0.16f, 0.16f, 0.18f, 1.0f}, -1.0f));
    registerBlock(makeBlock(10, "snow", "Snow", "VoxelSnow", 11, 11, 2, {0.95f, 0.97f, 1.0f, 1.0f}, 0.4f));
    registerBlock(makeBlock(11, "coal_ore", "Coal Ore", "VoxelCoalOre", 12, 12, 12, {0.30f, 0.30f, 0.32f, 1.0f}, 3.0f));
    registerBlock(makeBlock(12, "gravel", "Gravel", "VoxelGravel", 13, 13, 13, {0.55f, 0.50f, 0.48f, 1.0f}, 0.6f));

    BlockDefinition water = makeBlock(13, "water", "Water", "VoxelWater", 14, 14, 14,
                                      {0.15f, 0.35f, 0.85f, 0.7f}, 0.0f);
    water.solid = false;
    water.opaque = false;
    water.collidable = false;
    water.liquid = true;
    registerBlock(water);

    BlockDefinition glow = makeBlock(14, "glowstone", "Glowstone", "VoxelGlowstone", 15, 15, 15,
                                     {1.0f, 0.75f, 0.35f, 1.0f}, 0.4f);
    glow.lightEmission = 15;
    registerBlock(glow);

    if (auto* leaves = const_cast<BlockDefinition*>(findByName("leaves"))) leaves->opaque = false;
    if (auto* glass = const_cast<BlockDefinition*>(findByName("glass"))) glass->opaque = false;
}

bool BlockRegistry::registerBlock(BlockDefinition def, bool replace) {
    if (def.name.empty()) return false;
    const auto nameIt = byName_.find(def.name);
    if (nameIt != byName_.end() && nameIt->second != def.id && !replace) return false;
    for (auto& existing : blocks_) {
        if (existing.id == def.id) {
            if (!replace) return false;
            byName_.erase(existing.name);
            existing = std::move(def);
            byName_[existing.name] = existing.id;
            return true;
        }
    }
    byName_[def.name] = def.id;
    blocks_.push_back(std::move(def));
    std::sort(blocks_.begin(), blocks_.end(),
              [](const BlockDefinition& a, const BlockDefinition& b) { return a.id < b.id; });
    return true;
}

const BlockDefinition* BlockRegistry::find(BlockId id) const {
    for (const auto& b : blocks_) {
        if (b.id == id) return &b;
    }
    return nullptr;
}

const BlockDefinition* BlockRegistry::findByName(const std::string& name) const {
    const auto it = byName_.find(name);
    return it == byName_.end() ? nullptr : find(it->second);
}

BlockId BlockRegistry::idOf(const std::string& name, BlockId fallback) const {
    const auto it = byName_.find(name);
    return it == byName_.end() ? fallback : it->second;
}

std::vector<std::string> BlockRegistry::validate() const {
    std::vector<std::string> errors;
    if (!find(kAirBlock)) errors.push_back("block registry is missing air (id 0)");
    for (const auto& b : blocks_) {
        if (b.name.empty()) errors.push_back("block id " + std::to_string(b.id) + " has no name");
        if (b.lightEmission > 15) errors.push_back("block '" + b.name + "' lightEmission > 15");
        if (!finite(b.hardness) || !finite(b.friction)) {
            errors.push_back("block '" + b.name + "' has non-finite hardness/friction");
        }
    }
    return errors;
}

// ---------------------------------------------------------------------------
// Biomes + config
// ---------------------------------------------------------------------------
std::vector<BiomeDefinition> defaultBiomes() {
    auto biome = [](const char* id, const char* display, float t0, float t1, float m0, float m1,
                    float e0, float e1, float heightOffset, float heightScale,
                    const char* surface, const char* subsurface, float trees) {
        BiomeDefinition b;
        b.id = id;
        b.displayName = display;
        b.temperatureMin = t0;
        b.temperatureMax = t1;
        b.moistureMin = m0;
        b.moistureMax = m1;
        b.elevationMin = e0;
        b.elevationMax = e1;
        b.heightOffset = heightOffset;
        b.heightScale = heightScale;
        b.surfaceBlock = surface;
        b.subsurfaceBlock = subsurface;
        b.treeDensity = trees;
        return b;
    };
    return {
        biome("plains", "Plains", 0.30f, 0.80f, 0.25f, 0.65f, 0.0f, 0.72f, 0.0f, 1.0f, "grass", "dirt", 0.004f),
        biome("forest", "Forest", 0.35f, 0.75f, 0.55f, 1.0f, 0.0f, 0.72f, 1.0f, 1.1f, "grass", "dirt", 0.035f),
        biome("desert", "Desert", 0.65f, 1.0f, 0.0f, 0.35f, 0.0f, 0.75f, 0.0f, 0.7f, "sand", "sand", 0.0f),
        biome("snowy", "Snowy Tundra", 0.0f, 0.32f, 0.25f, 1.0f, 0.0f, 0.78f, 0.0f, 0.9f, "snow", "dirt", 0.008f),
        biome("swamp", "Swamp", 0.55f, 0.90f, 0.75f, 1.0f, 0.0f, 0.45f, -3.0f, 0.35f, "grass", "dirt", 0.02f),
        biome("mountains", "Mountains", 0.20f, 0.75f, 0.25f, 0.85f, 0.68f, 1.0f, 8.0f, 1.8f, "stone", "stone", 0.006f),
    };
}

std::vector<std::string> validateWorldConfig(const WorldConfig& cfg, const BlockRegistry& registry) {
    std::vector<std::string> errors = registry.validate();
    auto bad = [&](bool cond, const std::string& msg) {
        if (cond) errors.push_back(msg);
    };
    bad(cfg.chunkWidth < 4 || cfg.chunkWidth > 64, "chunkWidth must be 4..64");
    bad(cfg.chunkDepth < 4 || cfg.chunkDepth > 64, "chunkDepth must be 4..64");
    bad(cfg.chunkHeight < 16 || cfg.chunkHeight > 512, "chunkHeight must be 16..512");
    bad(!finite(cfg.blockSizeMeters) || cfg.blockSizeMeters <= 0.0f, "blockSizeMeters must be > 0");
    bad(cfg.renderDistanceChunks < 1 || cfg.renderDistanceChunks > 64, "renderDistanceChunks must be 1..64");
    bad(cfg.simulationDistanceChunks < 0 || cfg.simulationDistanceChunks > cfg.renderDistanceChunks,
        "simulationDistanceChunks must be 0..renderDistanceChunks");
    bad(cfg.unloadHysteresisChunks < 0, "unloadHysteresisChunks must be >= 0");
    bad(cfg.seaLevel < 0 || cfg.seaLevel >= static_cast<int32_t>(cfg.chunkHeight), "seaLevel outside chunk height");
    bad(!finite(cfg.baseHeight) || cfg.baseHeight < 0.0f ||
            cfg.baseHeight > static_cast<float>(cfg.chunkHeight),
        "baseHeight outside chunk height");
    bad(!finite(cfg.heightAmplitude) || cfg.heightAmplitude < 0.0f, "heightAmplitude must be >= 0");
    bad(!finite(cfg.terrainFrequency) || cfg.terrainFrequency <= 0.0f, "terrainFrequency must be > 0");
    bad(cfg.terrainOctaves < 1 || cfg.terrainOctaves > 8, "terrainOctaves must be 1..8");
    bad(!finite(cfg.terrainPersistence) || cfg.terrainPersistence <= 0.0f || cfg.terrainPersistence > 1.0f,
        "terrainPersistence must be (0,1]");
    bad(!finite(cfg.terrainLacunarity) || cfg.terrainLacunarity < 1.0f, "terrainLacunarity must be >= 1");
    bad(!finite(cfg.mountainAmplitude) || cfg.mountainAmplitude < 0.0f, "mountainAmplitude must be >= 0");
    bad(!finite(cfg.caveThreshold) || cfg.caveThreshold < 0.0f, "caveThreshold must be >= 0 (>=1 disables caves)");
    bad(cfg.oreDensity < 0.0f || cfg.oreDensity > 1.0f, "oreDensity must be 0..1");
    bad(cfg.treeDensityMultiplier < 0.0f, "treeDensityMultiplier must be >= 0");
    bad(cfg.atlasColumns == 0 || cfg.atlasRows == 0, "atlas dimensions must be > 0");
    bad(!finite(cfg.lodHysteresisChunks) || cfg.lodHysteresisChunks < 0.0f,
        "lodHysteresisChunks must be >= 0");
    const RenderConfig& rc = cfg.rendering;
    bad(!finite(rc.aoStrength) || rc.aoStrength < 0.0f || rc.aoStrength > 1.0f,
        "rendering.aoStrength must be 0..1");
    for (float shade : {rc.topShade, rc.bottomShade, rc.xShade, rc.zShade}) {
        bad(!finite(shade) || shade < 0.0f || shade > 2.0f, "rendering face shades must be 0..2");
    }
    bad(!finite(rc.uvPadding) || rc.uvPadding < 0.0f || rc.uvPadding > 0.25f,
        "rendering.uvPadding must be 0..0.25");

    bad(cfg.lodRings.empty(), "lodRings must not be empty");
    for (size_t i = 0; i < cfg.lodRings.size(); ++i) {
        const auto& ring = cfg.lodRings[i];
        bad(ring.meshStride == 0 || (ring.meshStride & (ring.meshStride - 1)) != 0,
            "lodRings[" + std::to_string(i) + "].meshStride must be a power of two");
        if (i > 0) {
            bad(ring.maxDistanceChunks <= cfg.lodRings[i - 1].maxDistanceChunks,
                "lodRings must be sorted by increasing maxDistanceChunks");
            bad(ring.lod <= cfg.lodRings[i - 1].lod, "lodRings lod values must increase");
        }
    }

    const auto& biomes = cfg.biomes.empty() ? defaultBiomes() : cfg.biomes;
    for (const auto& b : biomes) {
        bad(b.id.empty(), "biome with empty id");
        bad(b.temperatureMin > b.temperatureMax || b.moistureMin > b.moistureMax ||
                b.elevationMin > b.elevationMax,
            "biome '" + b.id + "' has an inverted climate range");
        bad(b.treeDensity < 0.0f || b.treeDensity > 1.0f, "biome '" + b.id + "' treeDensity must be 0..1");
        for (const std::string& blockName : {b.surfaceBlock, b.subsurfaceBlock, b.underwaterBlock}) {
            bad(registry.findByName(blockName) == nullptr,
                "biome '" + b.id + "' references unknown block '" + blockName + "'");
        }
    }
    for (const std::string& blockName :
         {cfg.bedrockBlock, cfg.stoneBlock, cfg.sandBlock, cfg.snowBlock, cfg.waterBlock,
          cfg.trunkBlock, cfg.leavesBlock, cfg.oreBlock}) {
        bad(registry.findByName(blockName) == nullptr, "unknown generation block '" + blockName + "'");
    }
    return errors;
}

WorldConfig sanitizedWorldConfig(WorldConfig cfg) {
    cfg.chunkWidth = std::clamp(cfg.chunkWidth, 4u, 64u);
    cfg.chunkDepth = std::clamp(cfg.chunkDepth, 4u, 64u);
    cfg.chunkHeight = std::clamp(cfg.chunkHeight, 16u, 512u);
    if (!finite(cfg.blockSizeMeters) || cfg.blockSizeMeters <= 0.0f) cfg.blockSizeMeters = 1.0f;
    cfg.renderDistanceChunks = std::clamp(cfg.renderDistanceChunks, 1, 64);
    cfg.simulationDistanceChunks = std::clamp(cfg.simulationDistanceChunks, 0, cfg.renderDistanceChunks);
    cfg.unloadHysteresisChunks = std::max(0, cfg.unloadHysteresisChunks);
    cfg.seaLevel = std::clamp(cfg.seaLevel, 0, static_cast<int32_t>(cfg.chunkHeight) - 1);
    cfg.baseHeight = clampf(finite(cfg.baseHeight) ? cfg.baseHeight : 28.0f, 0.0f,
                            static_cast<float>(cfg.chunkHeight));
    cfg.heightAmplitude = std::max(0.0f, finite(cfg.heightAmplitude) ? cfg.heightAmplitude : 10.0f);
    if (!finite(cfg.terrainFrequency) || cfg.terrainFrequency <= 0.0f) cfg.terrainFrequency = 0.012f;
    cfg.terrainOctaves = std::clamp(cfg.terrainOctaves, 1u, 8u);
    cfg.terrainPersistence = clampf(finite(cfg.terrainPersistence) ? cfg.terrainPersistence : 0.5f, 0.05f, 1.0f);
    cfg.terrainLacunarity = std::max(1.0f, finite(cfg.terrainLacunarity) ? cfg.terrainLacunarity : 2.0f);
    cfg.oreDensity = clampf(cfg.oreDensity, 0.0f, 1.0f);
    cfg.treeDensityMultiplier = std::max(0.0f, cfg.treeDensityMultiplier);
    if (cfg.lodRings.empty()) cfg.lodRings = WorldConfig{}.lodRings;
    std::sort(cfg.lodRings.begin(), cfg.lodRings.end(),
              [](const LodRing& a, const LodRing& b) { return a.maxDistanceChunks < b.maxDistanceChunks; });
    if (cfg.biomes.empty()) cfg.biomes = defaultBiomes();
    cfg.atlasColumns = std::max(1u, cfg.atlasColumns);
    cfg.atlasRows = std::max(1u, cfg.atlasRows);
    cfg.lodHysteresisChunks = std::max(0.0f, finite(cfg.lodHysteresisChunks) ? cfg.lodHysteresisChunks : 0.5f);
    RenderConfig& rc = cfg.rendering;
    rc.aoStrength = clampf(finite(rc.aoStrength) ? rc.aoStrength : 0.65f, 0.0f, 1.0f);
    auto clampShade = [](float v, float fallback) {
        return clampf(finite(v) ? v : fallback, 0.0f, 2.0f);
    };
    rc.topShade = clampShade(rc.topShade, 1.0f);
    rc.bottomShade = clampShade(rc.bottomShade, 0.55f);
    rc.xShade = clampShade(rc.xShade, 0.80f);
    rc.zShade = clampShade(rc.zShade, 0.68f);
    rc.uvPadding = clampf(finite(rc.uvPadding) ? rc.uvPadding : 0.02f, 0.0f, 0.25f);
    return cfg;
}

int32_t floorDiv(int32_t a, int32_t b) {
    const int32_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

ChunkCoord chunkCoordForBlock(const WorldConfig& cfg, int32_t blockX, int32_t blockZ) {
    return {floorDiv(blockX, static_cast<int32_t>(cfg.chunkWidth)),
            floorDiv(blockZ, static_cast<int32_t>(cfg.chunkDepth))};
}

Vec3i localBlockCoord(const WorldConfig& cfg, Vec3i worldBlock) {
    const ChunkCoord c = chunkCoordForBlock(cfg, worldBlock.x, worldBlock.z);
    return {worldBlock.x - c.x * static_cast<int32_t>(cfg.chunkWidth), worldBlock.y,
            worldBlock.z - c.z * static_cast<int32_t>(cfg.chunkDepth)};
}

size_t VoxelChunk::solidBlockCount() const {
    return static_cast<size_t>(std::count_if(blocks.begin(), blocks.end(),
                                             [](BlockId id) { return id != kAirBlock; }));
}

// ---------------------------------------------------------------------------
// Voxel world generation
// ---------------------------------------------------------------------------
VoxelWorld::VoxelWorld(WorldConfig config, BlockRegistry registry)
    : config_(sanitizedWorldConfig(std::move(config))), registry_(std::move(registry)) {
    biomes_ = config_.biomes;
}

const VoxelChunk* VoxelWorld::chunk(ChunkCoord coord) const {
    const auto it = chunks_.find(coord);
    return it == chunks_.end() ? nullptr : &it->second;
}

std::vector<ChunkCoord> VoxelWorld::loadedChunks() const {
    std::vector<ChunkCoord> out;
    out.reserve(chunks_.size());
    for (const auto& [coord, _] : chunks_) out.push_back(coord);
    return out;
}

ClimateSample VoxelWorld::sampleClimate(int32_t blockX, int32_t blockZ) const {
    const float x = static_cast<float>(blockX);
    const float z = static_cast<float>(blockZ);
    ClimateSample s;
    s.temperature = clampf(fbm2D(x * config_.temperatureFrequency, z * config_.temperatureFrequency,
                                 3, 0.5f, 2.0f, config_.seed ^ 0x71A3u),
                           0.0f, 1.0f);
    s.moisture = clampf(fbm2D(x * config_.moistureFrequency, z * config_.moistureFrequency,
                              3, 0.5f, 2.0f, config_.seed ^ 0xB529u),
                        0.0f, 1.0f);
    // Ridged elevation drives the mountain biome + extra height.
    const float n = fbm2D(x * config_.mountainFrequency, z * config_.mountainFrequency,
                          4, 0.5f, 2.0f, config_.seed ^ 0x3D7Fu);
    s.elevation = clampf(1.0f - std::abs(2.0f * n - 1.0f), 0.0f, 1.0f);
    (void)config_.biomeFrequency; // reserved for future biome-region noise
    return s;
}

const BiomeDefinition& VoxelWorld::selectBiome(const ClimateSample& climate) const {
    const BiomeDefinition* best = &biomes_.front();
    float bestScore = std::numeric_limits<float>::max();
    auto axisScore = [](float v, float lo, float hi) {
        if (v < lo) return (lo - v) * 4.0f;
        if (v > hi) return (v - hi) * 4.0f;
        return std::abs(v - (lo + hi) * 0.5f) * 0.25f; // prefer centred matches
    };
    for (const auto& b : biomes_) {
        const float score = axisScore(climate.temperature, b.temperatureMin, b.temperatureMax) +
                            axisScore(climate.moisture, b.moistureMin, b.moistureMax) +
                            axisScore(climate.elevation, b.elevationMin, b.elevationMax);
        if (score < bestScore) {
            bestScore = score;
            best = &b;
        }
    }
    return *best;
}

int32_t VoxelWorld::sampleSurfaceHeight(int32_t blockX, int32_t blockZ) const {
    const ClimateSample climate = sampleClimate(blockX, blockZ);
    const BiomeDefinition& biome = selectBiome(climate);
    const float hills = fbm2D(static_cast<float>(blockX) * config_.terrainFrequency,
                              static_cast<float>(blockZ) * config_.terrainFrequency,
                              config_.terrainOctaves, config_.terrainPersistence,
                              config_.terrainLacunarity, config_.seed);
    const float mountain = std::max(0.0f, climate.elevation - 0.62f) / 0.38f;
    const float h = config_.baseHeight + biome.heightOffset +
                    (hills - 0.5f) * 2.0f * config_.heightAmplitude * biome.heightScale +
                    mountain * mountain * config_.mountainAmplitude;
    return std::clamp(static_cast<int32_t>(std::floor(h)), 1,
                      static_cast<int32_t>(config_.chunkHeight) - 2);
}

VoxelChunk& VoxelWorld::generateChunk(ChunkCoord coord, bool generateFeatures) {
    const auto existing = chunks_.find(coord);
    if (existing != chunks_.end()) return existing->second;

    VoxelChunk chunk;
    chunk.coord = coord;
    chunk.width = config_.chunkWidth;
    chunk.depth = config_.chunkDepth;
    chunk.height = config_.chunkHeight;
    chunk.state = ChunkState::Generating;
    chunk.blocks.assign(static_cast<size_t>(chunk.width) * chunk.height * chunk.depth, kAirBlock);

    const BlockId bedrock = registry_.idOf(config_.bedrockBlock);
    const BlockId stone = registry_.idOf(config_.stoneBlock);
    const BlockId sand = registry_.idOf(config_.sandBlock);
    const BlockId snow = registry_.idOf(config_.snowBlock);
    const BlockId water = registry_.idOf(config_.waterBlock);
    const BlockId ore = registry_.idOf(config_.oreBlock);
    const int32_t originX = coord.x * static_cast<int32_t>(chunk.width);
    const int32_t originZ = coord.z * static_cast<int32_t>(chunk.depth);

    for (uint32_t lz = 0; lz < chunk.depth; ++lz) {
        for (uint32_t lx = 0; lx < chunk.width; ++lx) {
            const int32_t wx = originX + static_cast<int32_t>(lx);
            const int32_t wz = originZ + static_cast<int32_t>(lz);
            const BiomeDefinition& biome = selectBiome(sampleClimate(wx, wz));
            const int32_t surfaceY = sampleSurfaceHeight(wx, wz);
            const BlockId surface = registry_.idOf(biome.surfaceBlock);
            const BlockId subsurface = registry_.idOf(biome.subsurfaceBlock);
            const BlockId underwater = registry_.idOf(biome.underwaterBlock);

            for (int32_t y = 0; y < static_cast<int32_t>(chunk.height); ++y) {
                BlockId id = kAirBlock;
                if (y < static_cast<int32_t>(config_.bedrockDepth)) {
                    id = bedrock;
                } else if (y < surfaceY - static_cast<int32_t>(config_.subsurfaceDepth)) {
                    id = stone;
                    if (hash01(wx, y, wz, config_.seed ^ 0x0E12u) < config_.oreDensity) id = ore;
                    // Caves: 3D noise carve, kept away from the surface/bedrock.
                    if (config_.caveThreshold < 1.0f &&
                        y < surfaceY - config_.caveMinDepthBelowSurface &&
                        valueNoise3D(static_cast<float>(wx) * config_.caveFrequency,
                                     static_cast<float>(y) * config_.caveFrequency * 1.6f,
                                     static_cast<float>(wz) * config_.caveFrequency,
                                     config_.seed ^ 0xCA7Eu) > config_.caveThreshold) {
                        id = kAirBlock;
                    }
                } else if (y < surfaceY) {
                    id = subsurface;
                } else if (y == surfaceY) {
                    if (surfaceY <= config_.seaLevel) {
                        id = underwater;
                    } else if (surfaceY <= config_.seaLevel + config_.beachHeightAboveSea) {
                        id = sand;
                    } else if (surfaceY >= config_.seaLevel + config_.snowHeightAboveSea) {
                        id = snow;
                    } else {
                        id = surface;
                    }
                } else if (y <= config_.seaLevel) {
                    id = water;
                }
                chunk.set(static_cast<int32_t>(lx), y, static_cast<int32_t>(lz), id);
            }
        }
    }

    if (generateFeatures) {
        const BlockId trunk = registry_.idOf(config_.trunkBlock);
        const BlockId leaves = registry_.idOf(config_.leavesBlock);
        const BlockId grass = registry_.idOf("grass");
        // Scan a 2-block apron so canopies from neighbouring chunks still
        // land correctly inside this chunk (no clipped trees at borders).
        for (int32_t wz = originZ - 2; wz < originZ + static_cast<int32_t>(chunk.depth) + 2; ++wz) {
            for (int32_t wx = originX - 2; wx < originX + static_cast<int32_t>(chunk.width) + 2; ++wx) {
                const BiomeDefinition& biome = selectBiome(sampleClimate(wx, wz));
                const float density = biome.treeDensity * config_.treeDensityMultiplier;
                if (density <= 0.0f || hash01(wx, 0, wz, config_.seed ^ 0x7EE5u) >= density) continue;
                const int32_t groundY = sampleSurfaceHeight(wx, wz);
                if (groundY <= config_.seaLevel + config_.beachHeightAboveSea) continue;
                if (registry_.idOf(biome.surfaceBlock) != grass) continue;
                const int32_t trunkHeight = 4 + static_cast<int32_t>(hash01(wx, 1, wz, config_.seed) * 2.0f);
                auto place = [&](int32_t bx, int32_t by, int32_t bz, BlockId id, bool onlyAir) {
                    const int32_t lx = bx - originX;
                    const int32_t lz = bz - originZ;
                    if (!chunk.inBounds(lx, by, lz)) return;
                    if (onlyAir && chunk.get(lx, by, lz) != kAirBlock) return;
                    chunk.set(lx, by, lz, id);
                };
                for (int32_t dy = -2; dy <= 1; ++dy) {
                    const int32_t radius = dy <= -1 ? 2 : 1;
                    const int32_t ly = groundY + trunkHeight + dy;
                    for (int32_t dx = -radius; dx <= radius; ++dx) {
                        for (int32_t dz = -radius; dz <= radius; ++dz) {
                            if (dx == 0 && dz == 0 && dy <= 0) continue;
                            if (std::abs(dx) == radius && std::abs(dz) == radius &&
                                hash01(wx + dx, ly, wz + dz, config_.seed ^ 0x1EA7u) < 0.5f) {
                                continue; // ragged canopy corners
                            }
                            place(wx + dx, ly, wz + dz, leaves, true);
                        }
                    }
                }
                for (int32_t dy = 1; dy <= trunkHeight; ++dy) {
                    place(wx, groundY + dy, wz, trunk, false);
                }
            }
        }
    }

    chunk.state = ChunkState::Ready;
    chunk.dirty = true;
    auto [it, _] = chunks_.emplace(coord, std::move(chunk));
    return it->second;
}

bool VoxelWorld::unloadChunk(ChunkCoord coord) { return chunks_.erase(coord) > 0; }

bool VoxelWorld::markChunkMeshed(ChunkCoord coord) {
    auto it = chunks_.find(coord);
    if (it == chunks_.end()) return false;
    it->second.dirty = false;
    return true;
}

BlockId VoxelWorld::getBlock(Vec3i worldBlock) const {
    if (worldBlock.y < 0 || worldBlock.y >= static_cast<int32_t>(config_.chunkHeight)) return kAirBlock;
    const VoxelChunk* c = chunk(chunkCoordForBlock(config_, worldBlock.x, worldBlock.z));
    if (!c) return kAirBlock;
    const Vec3i local = localBlockCoord(config_, worldBlock);
    return c->get(local.x, local.y, local.z);
}

bool VoxelWorld::setBlock(Vec3i worldBlock, BlockId id) {
    if (worldBlock.y < 0 || worldBlock.y >= static_cast<int32_t>(config_.chunkHeight)) return false;
    const ChunkCoord coord = chunkCoordForBlock(config_, worldBlock.x, worldBlock.z);
    auto it = chunks_.find(coord);
    if (it == chunks_.end()) return false;
    const Vec3i local = localBlockCoord(config_, worldBlock);
    it->second.set(local.x, local.y, local.z, id);
    it->second.dirty = true;
    // Border edits change the neighbour chunk's exposed faces too.
    auto dirtyNeighbour = [&](ChunkCoord n) {
        auto nit = chunks_.find(n);
        if (nit != chunks_.end()) nit->second.dirty = true;
    };
    if (local.x == 0) dirtyNeighbour({coord.x - 1, coord.z});
    if (local.x == static_cast<int32_t>(config_.chunkWidth) - 1) dirtyNeighbour({coord.x + 1, coord.z});
    if (local.z == 0) dirtyNeighbour({coord.x, coord.z - 1});
    if (local.z == static_cast<int32_t>(config_.chunkDepth) - 1) dirtyNeighbour({coord.x, coord.z + 1});
    return true;
}

// ---------------------------------------------------------------------------
// Meshing: greedy rectangles + baked AO/shading + draw-pass groups
// ---------------------------------------------------------------------------
namespace {

struct FaceDef {
    Vec3i dir;
    int axis;  // normal axis 0=x 1=y 2=z
    int uAxis;
    int vAxis;
    std::array<bool, 4> cornerU;
    std::array<bool, 4> cornerV;
    bool texUFlip;
    bool texVFlip;
    int tileGroup; // 0 top, 1 side, 2 bottom
};
// Corner order is CCW seen from outside (matches the original naive mesher).
constexpr std::array<FaceDef, 6> kFaces{{
    {{1, 0, 0}, 0, 2, 1, {true, false, false, true}, {false, false, true, true}, true, true, 1},
    {{-1, 0, 0}, 0, 2, 1, {false, true, true, false}, {false, false, true, true}, false, true, 1},
    {{0, 1, 0}, 1, 0, 2, {false, true, true, false}, {true, true, false, false}, false, false, 0},
    {{0, -1, 0}, 1, 0, 2, {false, true, true, false}, {false, false, true, true}, false, true, 2},
    {{0, 0, 1}, 2, 0, 1, {false, true, true, false}, {false, false, true, true}, false, true, 1},
    {{0, 0, -1}, 2, 0, 1, {true, false, false, true}, {false, false, true, true}, true, true, 1},
}};

int32_t coordAxis(Vec3i c, int axis) { return axis == 0 ? c.x : axis == 1 ? c.y : c.z; }
void setAxis(Vec3i& c, int axis, int32_t v) {
    if (axis == 0) c.x = v;
    else if (axis == 1) c.y = v;
    else c.z = v;
}

struct Quad {
    std::array<std::array<float, 3>, 4> positions{};
    std::array<float, 3> normal{};
    std::array<std::array<float, 2>, 4> uvs{};
    std::array<std::array<float, 4>, 4> colors{};
    std::array<uint8_t, 4> ao{3, 3, 3, 3};
    uint16_t tile = 0;
    BlockId block = kAirBlock;
    RenderPass pass = RenderPass::Opaque;
    std::string material{};
};

} // namespace

VoxelMesh buildChunkMesh(const VoxelWorld& world, ChunkCoord coord, uint32_t meshStride,
                         const RenderConfig* renderOverride) {
    VoxelMesh mesh;
    const VoxelChunk* chunk = world.chunk(coord);
    if (!chunk) return mesh;
    const WorldConfig& cfg = world.config();
    const RenderConfig& rc = renderOverride ? *renderOverride : cfg.rendering;
    const BlockRegistry& registry = world.registry();
    const uint32_t stride = std::max(1u, meshStride);
    mesh.meshStride = stride;
    const float blockMeters = cfg.blockSizeMeters;
    const int32_t originX = coord.x * static_cast<int32_t>(cfg.chunkWidth);
    const int32_t originZ = coord.z * static_cast<int32_t>(cfg.chunkDepth);
    const std::array<int32_t, 3> dims{static_cast<int32_t>(chunk->width),
                                      static_cast<int32_t>(chunk->height),
                                      static_cast<int32_t>(chunk->depth)};

    auto isOpaque = [&](BlockId id) {
        const BlockDefinition* def = registry.find(id);
        return def && def->opaque;
    };
    // Exposed-face test: opaque neighbours hide faces; transparent blocks
    // hide only against themselves (glass/water/leaves vs a different block
    // stays visible).
    auto faceVisible = [&](BlockId current, Vec3i cell, const FaceDef& face, int32_t step) {
        if (rc.cullBottomFaces && face.dir.y < 0 && cell.y == 0) return false;
        const Vec3i nWorld{originX + cell.x + face.dir.x * step,
                           cell.y + face.dir.y * step,
                           originZ + cell.z + face.dir.z * step};
        if (!rc.treatUnloadedAsAir && face.dir.y == 0) {
            const ChunkCoord nCoord = chunkCoordForBlock(cfg, nWorld.x, nWorld.z);
            if (!(nCoord == coord) && !world.chunk(nCoord)) return false;
        }
        const BlockId neighbour = world.getBlock(nWorld);
        if (neighbour == kAirBlock) return true;
        if (isOpaque(neighbour)) return false;
        return neighbour != current;
    };

    // Per-corner ambient occlusion (0 = fully occluded .. 3 = open), from the
    // two edge neighbours and the diagonal in the cell in front of the face.
    auto cornerAo = [&](Vec3i cell, const FaceDef& face, int32_t step) {
        std::array<uint8_t, 4> ao{3, 3, 3, 3};
        if (!rc.ambientOcclusion) return ao;
        Vec3i front{originX + cell.x + face.dir.x * step, cell.y + face.dir.y * step,
                    originZ + cell.z + face.dir.z * step};
        for (size_t i = 0; i < 4; ++i) {
            Vec3i side1 = front, side2 = front, diag = front;
            setAxis(side1, face.uAxis, coordAxis(side1, face.uAxis) + (face.cornerU[i] ? step : -step));
            setAxis(side2, face.vAxis, coordAxis(side2, face.vAxis) + (face.cornerV[i] ? step : -step));
            diag = side1;
            setAxis(diag, face.vAxis, coordAxis(diag, face.vAxis) + (face.cornerV[i] ? step : -step));
            const bool s1 = isOpaque(world.getBlock(side1));
            const bool s2 = isOpaque(world.getBlock(side2));
            const bool c = isOpaque(world.getBlock(diag));
            ao[i] = (s1 && s2) ? 0 : static_cast<uint8_t>(3 - (s1 + s2 + c));
        }
        return ao;
    };

    auto tileFor = [&](const BlockDefinition* def, const FaceDef& face) -> uint16_t {
        if (!def) return 0;
        return face.tileGroup == 0 ? def->topTile
               : face.tileGroup == 2 ? def->bottomTile
                                     : def->sideTile;
    };
    auto passFor = [&](const BlockDefinition* def) {
        if (!rc.separateTransparentPass || !def) return RenderPass::Opaque;
        switch (def->renderPass) {
            case BlockRenderPass::Opaque: return RenderPass::Opaque;
            case BlockRenderPass::Transparent: return RenderPass::Transparent;
            case BlockRenderPass::Liquid: return RenderPass::Liquid;
            case BlockRenderPass::Auto: break;
        }
        if (def->liquid) return RenderPass::Liquid;
        return def->opaque ? RenderPass::Opaque : RenderPass::Transparent;
    };
    auto shadeFor = [&](const BlockDefinition* def, const FaceDef& face) {
        float shade = 1.0f;
        if (rc.faceShading) {
            shade = face.axis == 1 ? (face.dir.y > 0 ? rc.topShade : rc.bottomShade)
                    : face.axis == 0 ? rc.xShade
                                     : rc.zShade;
        }
        if (def && def->lightEmission > 0) {
            shade = std::max(shade, static_cast<float>(def->lightEmission) / 15.0f);
        }
        return shade;
    };

    std::vector<Quad> quads;
    // Emits one quad for `cell` (local block coords) spanning w x h blocks
    // along the face's u/v axes; extentA is the cube depth along the normal.
    auto emitQuad = [&](Vec3i cell, const FaceDef& face, int32_t w, int32_t h, int32_t extentA,
                        BlockId id, const std::array<uint8_t, 4>& ao) {
        const BlockDefinition* def = registry.find(id);
        Quad q;
        q.block = id;
        q.tile = tileFor(def, face);
        q.pass = passFor(def);
        q.material = def ? def->materialName : std::string{};
        q.ao = ao;
        q.normal = {static_cast<float>(face.dir.x), static_cast<float>(face.dir.y),
                    static_cast<float>(face.dir.z)};
        const float shade = shadeFor(def, face);
        const float u0 = static_cast<float>(q.tile % cfg.atlasColumns) /
                         static_cast<float>(cfg.atlasColumns);
        const float v0 = static_cast<float>(q.tile / cfg.atlasColumns) /
                         static_cast<float>(cfg.atlasRows);
        const float du = 1.0f / static_cast<float>(cfg.atlasColumns);
        const float dv = 1.0f / static_cast<float>(cfg.atlasRows);
        const std::array<float, 4> tint = def ? def->color : std::array<float, 4>{1, 1, 1, 1};
        for (size_t i = 0; i < 4; ++i) {
            std::array<float, 3> pos{};
            const int32_t dirSign = coordAxis(face.dir, face.axis);
            pos[static_cast<size_t>(face.axis)] =
                static_cast<float>(coordAxis(cell, face.axis) + (dirSign > 0 ? extentA : 0));
            pos[static_cast<size_t>(face.uAxis)] =
                static_cast<float>(coordAxis(cell, face.uAxis) + (face.cornerU[i] ? w : 0));
            pos[static_cast<size_t>(face.vAxis)] =
                static_cast<float>(coordAxis(cell, face.vAxis) + (face.cornerV[i] ? h : 0));
            for (float& c : pos) c *= blockMeters;
            q.positions[i] = pos;

            float texU = face.texUFlip ? (face.cornerU[i] ? 0.0f : static_cast<float>(w))
                                       : (face.cornerU[i] ? static_cast<float>(w) : 0.0f);
            float texV = face.texVFlip ? (face.cornerV[i] ? 0.0f : static_cast<float>(h))
                                       : (face.cornerV[i] ? static_cast<float>(h) : 0.0f);
            if (w == 1) texU = rc.uvPadding + texU * (1.0f - 2.0f * rc.uvPadding);
            if (h == 1) texV = rc.uvPadding + texV * (1.0f - 2.0f * rc.uvPadding);
            q.uvs[i] = {u0 + du * texU, v0 + dv * texV};

            const float aoFactor = 1.0f - rc.aoStrength * static_cast<float>(3 - ao[i]) / 3.0f;
            const float light = shade * aoFactor;
            q.colors[i] = {tint[0] * light, tint[1] * light, tint[2] * light, tint[3]};
        }
        quads.push_back(std::move(q));
    };

    if (rc.meshing == MeshingMode::Greedy && stride == 1) {
        // Classic greedy meshing: per face direction, build a mask of exposed
        // faces per slice, then merge equal keys (block + tile + AO pattern)
        // into the largest rectangles available.
        struct MaskCell {
            BlockId block = kAirBlock;
            uint16_t tile = 0;
            uint32_t aoPacked = 0;
            bool operator==(const MaskCell&) const = default;
        };
        for (const FaceDef& face : kFaces) {
            const int32_t sliceDim = dims[static_cast<size_t>(face.axis)];
            const int32_t uDim = dims[static_cast<size_t>(face.uAxis)];
            const int32_t vDim = dims[static_cast<size_t>(face.vAxis)];
            std::vector<MaskCell> mask(static_cast<size_t>(uDim) * static_cast<size_t>(vDim));
            std::vector<char> visited(mask.size());
            for (int32_t slice = 0; slice < sliceDim; ++slice) {
                std::fill(mask.begin(), mask.end(), MaskCell{});
                std::fill(visited.begin(), visited.end(), 0);
                for (int32_t v = 0; v < vDim; ++v) {
                    for (int32_t u = 0; u < uDim; ++u) {
                        Vec3i cell{};
                        setAxis(cell, face.axis, slice);
                        setAxis(cell, face.uAxis, u);
                        setAxis(cell, face.vAxis, v);
                        const BlockId id = chunk->get(cell.x, cell.y, cell.z);
                        if (id == kAirBlock || !faceVisible(id, cell, face, 1)) continue;
                        ++mesh.sourceFaceCount;
                        const auto ao = cornerAo(cell, face, 1);
                        uint32_t packed = 0;
                        for (size_t i = 0; i < 4; ++i) packed |= uint32_t{ao[i]} << (i * 2);
                        mask[static_cast<size_t>(v) * uDim + u] = {
                            id, tileFor(registry.find(id), face), packed};
                    }
                }
                for (int32_t v = 0; v < vDim; ++v) {
                    for (int32_t u = 0; u < uDim; ++u) {
                        const size_t idx = static_cast<size_t>(v) * uDim + u;
                        if (visited[idx] || mask[idx].block == kAirBlock) continue;
                        const MaskCell key = mask[idx];
                        int32_t w = 1;
                        while (u + w < uDim && !visited[idx + w] && mask[idx + w] == key) ++w;
                        int32_t h = 1;
                        bool grow = true;
                        while (v + h < vDim && grow) {
                            for (int32_t du2 = 0; du2 < w; ++du2) {
                                const size_t j = static_cast<size_t>(v + h) * uDim + u + du2;
                                if (visited[j] || !(mask[j] == key)) { grow = false; break; }
                            }
                            if (grow) ++h;
                        }
                        for (int32_t dv2 = 0; dv2 < h; ++dv2) {
                            for (int32_t du2 = 0; du2 < w; ++du2) {
                                visited[static_cast<size_t>(v + dv2) * uDim + u + du2] = 1;
                            }
                        }
                        Vec3i cell{};
                        setAxis(cell, face.axis, slice);
                        setAxis(cell, face.uAxis, u);
                        setAxis(cell, face.vAxis, v);
                        std::array<uint8_t, 4> ao{};
                        for (size_t i = 0; i < 4; ++i) {
                            ao[i] = static_cast<uint8_t>((key.aoPacked >> (i * 2)) & 3u);
                        }
                        emitQuad(cell, face, w, h, 1, key.block, ao);
                    }
                }
            }
        }
    } else {
        const int32_t step = static_cast<int32_t>(stride);
        for (int32_t y = 0; y < dims[1]; y += step) {
            for (int32_t z = 0; z < dims[2]; z += step) {
                for (int32_t x = 0; x < dims[0]; x += step) {
                    const BlockId id = chunk->get(x, y, z);
                    if (id == kAirBlock) continue;
                    for (const FaceDef& face : kFaces) {
                        if (!faceVisible(id, {x, y, z}, face, step)) continue;
                        ++mesh.sourceFaceCount;
                        emitQuad({x, y, z}, face, step, step, step, id,
                                 cornerAo({x, y, z}, face, step));
                    }
                }
            }
        }
    }

    // Group into draw passes (opaque first for early-Z, liquid last), then by
    // material/tile so each group is one bind + one draw.
    std::stable_sort(quads.begin(), quads.end(), [](const Quad& a, const Quad& b) {
        if (a.pass != b.pass) return a.pass < b.pass;
        if (a.material != b.material) return a.material < b.material;
        return a.tile < b.tile;
    });
    mesh.positions.reserve(quads.size() * 4);
    mesh.indices.reserve(quads.size() * 6);
    bool firstPos = true;
    for (const Quad& q : quads) {
        if (mesh.groups.empty() || mesh.groups.back().pass != q.pass ||
            mesh.groups.back().materialName != q.material) {
            MeshGroup group;
            group.pass = q.pass;
            group.materialName = q.material;
            group.indexOffset = static_cast<uint32_t>(mesh.indices.size());
            group.faceOffset = static_cast<uint32_t>(mesh.faceBlocks.size());
            mesh.groups.push_back(std::move(group));
        }
        MeshGroup& group = mesh.groups.back();
        group.indexCount += 6;
        group.faceCount += 1;

        const uint32_t base = static_cast<uint32_t>(mesh.positions.size());
        for (size_t i = 0; i < 4; ++i) {
            mesh.positions.push_back(q.positions[i]);
            mesh.normals.push_back(q.normal);
            mesh.uvs.push_back(q.uvs[i]);
            mesh.colors.push_back(q.colors[i]);
            mesh.tiles.push_back(q.tile);
            if (firstPos) {
                mesh.bounds.min = mesh.bounds.max = q.positions[i];
                firstPos = false;
            } else {
                for (size_t a = 0; a < 3; ++a) {
                    mesh.bounds.min[a] = std::min(mesh.bounds.min[a], q.positions[i][a]);
                    mesh.bounds.max[a] = std::max(mesh.bounds.max[a], q.positions[i][a]);
                }
            }
        }
        // Flip the triangulation diagonal toward the brighter AO pair so the
        // interpolation gradient follows the occlusion.
        if (q.ao[1] + q.ao[3] > q.ao[0] + q.ao[2]) {
            mesh.indices.insert(mesh.indices.end(),
                                {base + 1, base + 2, base + 3, base + 1, base + 3, base});
        } else {
            mesh.indices.insert(mesh.indices.end(),
                                {base, base + 1, base + 2, base, base + 2, base + 3});
        }
        mesh.faceBlocks.push_back(q.block);
    }
    return mesh;
}

Aabb chunkBounds(const WorldConfig& cfg, ChunkCoord coord) {
    const float w = static_cast<float>(cfg.chunkWidth) * cfg.blockSizeMeters;
    const float d = static_cast<float>(cfg.chunkDepth) * cfg.blockSizeMeters;
    const float h = static_cast<float>(cfg.chunkHeight) * cfg.blockSizeMeters;
    Aabb bounds;
    bounds.min = {static_cast<float>(coord.x) * w, 0.0f, static_cast<float>(coord.z) * d};
    bounds.max = {bounds.min[0] + w, h, bounds.min[2] + d};
    return bounds;
}

// ---------------------------------------------------------------------------
// Chunk mesh cache
// ---------------------------------------------------------------------------
namespace {
uint64_t renderFingerprint(const WorldConfig& cfg) {
    uint64_t h = 0x9E3779B97F4A7C15ull;
    auto mix = [&](uint64_t v) {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    };
    auto mixFloat = [&](float f) { mix(static_cast<uint64_t>(std::bit_cast<uint32_t>(f))); };
    const RenderConfig& rc = cfg.rendering;
    mix(static_cast<uint64_t>(rc.meshing));
    mix(rc.ambientOcclusion ? 1 : 0);
    mixFloat(rc.aoStrength);
    mix(rc.faceShading ? 1 : 0);
    mixFloat(rc.topShade);
    mixFloat(rc.bottomShade);
    mixFloat(rc.xShade);
    mixFloat(rc.zShade);
    mix(rc.separateTransparentPass ? 1 : 0);
    mix(rc.cullBottomFaces ? 1 : 0);
    mix(rc.treatUnloadedAsAir ? 1 : 0);
    mixFloat(rc.uvPadding);
    mix(cfg.atlasColumns);
    mix(cfg.atlasRows);
    mixFloat(cfg.blockSizeMeters);
    mix(cfg.chunkWidth);
    mix(cfg.chunkDepth);
    mix(cfg.chunkHeight);
    return h;
}
} // namespace

std::shared_ptr<const VoxelMesh> ChunkMeshCache::getOrBuild(VoxelWorld& world, ChunkCoord coord,
                                                            uint32_t meshStride) {
    const VoxelChunk* chunk = world.chunk(coord);
    if (!chunk) return nullptr;
    const uint64_t fingerprint = renderFingerprint(world.config());
    auto it = entries_.find(coord);
    if (it != entries_.end() && it->second.meshStride == meshStride &&
        it->second.configFingerprint == fingerprint && !chunk->dirty) {
        it->second.lastUsed = ++tick_;
        ++hits_;
        return it->second.mesh;
    }
    auto mesh = std::make_shared<const VoxelMesh>(buildChunkMesh(world, coord, meshStride));
    world.markChunkMeshed(coord);
    ++misses_;
    Entry entry{mesh, meshStride, fingerprint, ++tick_};
    entries_[coord] = std::move(entry);
    const uint32_t cap = world.config().rendering.maxCachedChunkMeshes;
    while (cap > 0 && entries_.size() > cap) {
        auto lru = std::min_element(entries_.begin(), entries_.end(),
                                    [](const auto& a, const auto& b) {
                                        return a.second.lastUsed < b.second.lastUsed;
                                    });
        entries_.erase(lru);
        ++evictions_;
    }
    return mesh;
}

void ChunkMeshCache::invalidate(ChunkCoord coord) { entries_.erase(coord); }
void ChunkMeshCache::clear() { entries_.clear(); }

ChunkMeshCache::Stats ChunkMeshCache::stats() const {
    Stats stats;
    stats.hits = hits_;
    stats.misses = misses_;
    stats.evictions = evictions_;
    stats.entries = entries_.size();
    for (const auto& [_, entry] : entries_) stats.bytes += entry.mesh->memoryBytes();
    return stats;
}

// ---------------------------------------------------------------------------
// Frustum culling
// ---------------------------------------------------------------------------
Frustum frustumFromViewProjection(const std::array<float, 16>& m, bool depthZeroToOne) {
    auto row = [&](int r) {
        return std::array<float, 4>{m[static_cast<size_t>(r)], m[static_cast<size_t>(4 + r)],
                                    m[static_cast<size_t>(8 + r)], m[static_cast<size_t>(12 + r)]};
    };
    auto combine = [](std::array<float, 4> a, std::array<float, 4> b, float sign) {
        Plane plane;
        plane.normal = {a[0] + sign * b[0], a[1] + sign * b[1], a[2] + sign * b[2]};
        plane.d = a[3] + sign * b[3];
        const float len = std::sqrt(plane.normal[0] * plane.normal[0] +
                                    plane.normal[1] * plane.normal[1] +
                                    plane.normal[2] * plane.normal[2]);
        if (len > 0.0f) {
            for (float& c : plane.normal) c /= len;
            plane.d /= len;
        }
        return plane;
    };
    const auto r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
    Frustum frustum;
    frustum.planes = {combine(r3, r0, 1.0f),  combine(r3, r0, -1.0f),
                      combine(r3, r1, 1.0f),  combine(r3, r1, -1.0f),
                      depthZeroToOne ? combine(r2, r2, 0.0f) : combine(r3, r2, 1.0f),
                      combine(r3, r2, -1.0f)};
    return frustum;
}

bool frustumIntersects(const Frustum& frustum, const Aabb& bounds) {
    for (const Plane& plane : frustum.planes) {
        // P-vertex: the corner farthest along the plane normal.
        const std::array<float, 3> p{plane.normal[0] >= 0 ? bounds.max[0] : bounds.min[0],
                                     plane.normal[1] >= 0 ? bounds.max[1] : bounds.min[1],
                                     plane.normal[2] >= 0 ? bounds.max[2] : bounds.min[2]};
        if (plane.normal[0] * p[0] + plane.normal[1] * p[1] + plane.normal[2] * p[2] + plane.d < 0.0f) {
            return false;
        }
    }
    return true;
}

std::vector<size_t> frustumCullChunks(const std::vector<ChunkDrawItem>& items,
                                      const Frustum& frustum, std::array<float, 3> cameraPos,
                                      bool sortFrontToBack) {
    std::vector<size_t> visible;
    for (size_t i = 0; i < items.size(); ++i) {
        if (frustumIntersects(frustum, items[i].bounds)) visible.push_back(i);
    }
    if (sortFrontToBack) {
        auto distSq = [&](size_t i) {
            const auto c = items[i].bounds.center();
            const float dx = c[0] - cameraPos[0];
            const float dy = c[1] - cameraPos[1];
            const float dz = c[2] - cameraPos[2];
            return dx * dx + dy * dy + dz * dz;
        };
        std::sort(visible.begin(), visible.end(),
                  [&](size_t a, size_t b) { return distSq(a) < distSq(b); });
    }
    return visible;
}

// ---------------------------------------------------------------------------
// Streaming planner
// ---------------------------------------------------------------------------
const LodRing& lodRingForDistance(const WorldConfig& cfg, float distanceChunks) {
    for (const auto& ring : cfg.lodRings) {
        if (distanceChunks <= static_cast<float>(ring.maxDistanceChunks)) return ring;
    }
    return cfg.lodRings.back();
}

StreamingPlan planStreaming(
    const WorldConfig& cfgIn, ChunkCoord centerChunk,
    const std::unordered_map<ChunkCoord, uint32_t, ChunkCoordHash>& loadedLodByChunk) {
    const WorldConfig cfg = sanitizedWorldConfig(cfgIn);
    StreamingPlan plan;
    std::vector<ChunkRequest> missing;

    const int32_t r = cfg.renderDistanceChunks;
    for (int32_t dz = -r; dz <= r; ++dz) {
        for (int32_t dx = -r; dx <= r; ++dx) {
            const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist > static_cast<float>(r)) continue; // circular render distance
            ++plan.desiredChunkCount;
            const ChunkCoord coord{centerChunk.x + dx, centerChunk.z + dz};
            const LodRing& ring = lodRingForDistance(cfg, dist);
            ChunkRequest req;
            req.coord = coord;
            req.distanceChunks = dist;
            req.lod = ring.lod;
            req.meshStride = ring.meshStride;
            req.generateFeatures = ring.generateFeatures;
            req.simulate = ring.simulate &&
                           dist <= static_cast<float>(cfg.simulationDistanceChunks);
            if (req.simulate) ++plan.simulatedChunkCount;

            const auto loaded = loadedLodByChunk.find(coord);
            if (loaded == loadedLodByChunk.end()) {
                missing.push_back(req);
            } else if (loaded->second != req.lod) {
                // LOD hysteresis: keep the current detail level inside a
                // dead-band around the ring boundary so chunks do not
                // remesh back and forth as the player strafes the edge.
                bool inDeadBand = false;
                if (cfg.lodHysteresisChunks > 0.0f) {
                    if (req.lod > loaded->second) { // moving away, would coarsen
                        for (const auto& r2 : cfg.lodRings) {
                            if (r2.lod == loaded->second) {
                                inDeadBand = dist <= static_cast<float>(r2.maxDistanceChunks) +
                                                         cfg.lodHysteresisChunks;
                            }
                        }
                    } else { // approaching, would refine
                        inDeadBand = dist >= static_cast<float>(ring.maxDistanceChunks) -
                                                 cfg.lodHysteresisChunks;
                    }
                }
                if (!inDeadBand) plan.toUpdateLod.push_back(req);
            }
        }
    }

    std::sort(missing.begin(), missing.end(), [](const ChunkRequest& a, const ChunkRequest& b) {
        if (a.distanceChunks != b.distanceChunks) return a.distanceChunks < b.distanceChunks;
        if (a.coord.x != b.coord.x) return a.coord.x < b.coord.x;
        return a.coord.z < b.coord.z;
    });
    if (cfg.maxChunksLoadedPerFrame > 0 && missing.size() > cfg.maxChunksLoadedPerFrame) {
        plan.deferredLoadCount = missing.size() - cfg.maxChunksLoadedPerFrame;
        missing.resize(cfg.maxChunksLoadedPerFrame);
    }
    plan.toLoad = std::move(missing);

    std::sort(plan.toUpdateLod.begin(), plan.toUpdateLod.end(),
              [](const ChunkRequest& a, const ChunkRequest& b) {
                  if (a.distanceChunks != b.distanceChunks) {
                      return a.distanceChunks < b.distanceChunks;
                  }
                  if (a.coord.x != b.coord.x) return a.coord.x < b.coord.x;
                  return a.coord.z < b.coord.z;
              });
    if (cfg.maxChunksMeshedPerFrame > 0 &&
        plan.toUpdateLod.size() > cfg.maxChunksMeshedPerFrame) {
        plan.deferredLodCount = plan.toUpdateLod.size() - cfg.maxChunksMeshedPerFrame;
        plan.toUpdateLod.resize(cfg.maxChunksMeshedPerFrame);
    }

    const float unloadDistance =
        static_cast<float>(cfg.renderDistanceChunks + cfg.unloadHysteresisChunks);
    std::vector<std::pair<float, ChunkCoord>> unload;
    for (const auto& [coord, _] : loadedLodByChunk) {
        const float dx = static_cast<float>(coord.x - centerChunk.x);
        const float dz = static_cast<float>(coord.z - centerChunk.z);
        const float dist = std::sqrt(dx * dx + dz * dz);
        if (dist > unloadDistance) unload.emplace_back(dist, coord);
    }
    std::sort(unload.begin(), unload.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [_, coord] : unload) plan.toUnload.push_back(coord);
    return plan;
}

} // namespace helios::openworld

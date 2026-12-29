#pragma once

#include "core/interfaces.hpp"
#include "systems/open_world.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace helios {

// Live streaming runtime bridging the dependency-free helios::openworld voxel
// core into Helios Engine's Vulkan 1.3 RT renderer (16x16 PBR VoxelAtlas +
// TempleWater), Jolt Physics static chunk MeshShapes, procedural audio, and
// interactive block editing (DDA raycast + emissive block point lights).
class VoxelWorldRuntime final : public IVoxelWorldRuntime {
public:
    VoxelWorldRuntime() = default;
    ~VoxelWorldRuntime() override = default;

    VoxelWorldRuntime(const VoxelWorldRuntime&) = delete;
    VoxelWorldRuntime& operator=(const VoxelWorldRuntime&) = delete;

    bool init(
        const std::string& configPath,
        Registry& registry,
        AssetLibrary& assets,
        RenderSettings& settings) override;
    void shutdown(Registry& registry, IPhysicsSystem* physics = nullptr) override;
    void update(
        const glm::vec3& cameraPos,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics,
        EditorState& editor) override;

    bool breakBlock(
        const glm::vec3& rayOrigin,
        const glm::vec3& rayDir,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics,
        IAudioSystem* audio) override;
    bool placeBlock(
        const glm::vec3& rayOrigin,
        const glm::vec3& rayDir,
        uint32_t blockId,
        const glm::vec3& playerPos,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics,
        IAudioSystem* audio) override;
    bool setBlock(
        int32_t x,
        int32_t y,
        int32_t z,
        const std::string& blockName,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics) override;
    std::string getBlockName(int32_t x, int32_t y, int32_t z) const override;
    bool regenerate(
        uint32_t seed,
        int renderDist,
        bool greedy,
        float aoStrength,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics) override;

    bool isActive() const override { return active_; }
    glm::vec3 getSpawnPoint() const override { return spawnPoint_; }
    std::vector<std::string> getHotbarNames() const override;
    std::string getStatsJson() const override;

    // Generates the 1024x1024 (16x16 grid of 64x64 tiles) procedural PBR
    // VoxelAtlas texture set and registers VoxelAtlasOpaque / VoxelAtlasCutout.
    static void ensureVoxelAtlasAssets(AssetLibrary& assets);

private:
    struct ChunkEntities {
        EntityId opaqueEntity = kInvalidEntity;
        EntityId cutoutEntity = kInvalidEntity;
        EntityId liquidEntity = kInvalidEntity;
        std::string opaqueMeshName{};
        std::string cutoutMeshName{};
        std::string liquidMeshName{};
        uint32_t lod = 0;
        uint32_t meshStride = 1;
        bool hasCollider = false;
        bool simulated = false;
        size_t sourceFaces = 0;
        size_t emittedFaces = 0;
    };

    struct Vec3iHash {
        std::size_t operator()(const openworld::Vec3i& v) const noexcept {
            uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(v.x)) * 0x9E3779B97F4A7C15ull;
            h ^= static_cast<uint64_t>(static_cast<uint32_t>(v.y)) * 0xBF58476D1CE4E5B9ull + (h << 6) + (h >> 2);
            h ^= static_cast<uint64_t>(static_cast<uint32_t>(v.z)) * 0x94D049BB133111EBull + (h << 6) + (h >> 2);
            return static_cast<std::size_t>(h);
        }
    };

    struct DdaHit {
        bool hit = false;
        openworld::Vec3i block{};
        openworld::Vec3i normal{};
        glm::vec3 position{0.0f};
        float distance = 0.0f;
    };

    void setupAtmosphereAndSun(Registry& registry, RenderSettings& settings);
    void computeSafeSpawnPoint();
    void loadWorldConfigFromFile(const std::string& configPath,
                                 openworld::WorldConfig& cfg,
                                 openworld::BlockRegistry& blockRegistry) const;
    void buildAndUploadChunkEntities(
        const openworld::ChunkCoord& coord,
        uint32_t lod,
        uint32_t meshStride,
        bool simulated,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics);
    void destroyChunkEntities(
        const openworld::ChunkCoord& coord,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics);
    std::string acquireMeshSlot(std::vector<std::string>& freePool, uint32_t& nextIdx, const char* prefix);
    void recycleMeshSlot(std::string& slotName, std::vector<std::string>& freePool, AssetLibrary* assets);
    void remeshDirtyChunksAround(
        openworld::Vec3i worldBlock,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics);
    void syncEmissiveBlockLight(
        openworld::Vec3i worldBlock,
        openworld::BlockId newId,
        Registry& registry);
    void scanChunkEmissiveLights(
        const openworld::ChunkCoord& coord,
        Registry& registry);
    void removeEmissiveLightsInChunk(
        const openworld::ChunkCoord& coord,
        Registry& registry);
    DdaHit raycastVoxel(const glm::vec3& origin, const glm::vec3& dir, float maxDist) const;
    void recomputeGreedyStats();
    void destroyAllChunkEntities(Registry& registry, AssetLibrary* assets, IPhysicsSystem* physics);
    void syncEditorState(const glm::vec3& cameraPos, EditorState& editor) const;

    bool active_ = false;
    std::string configPath_{};
    openworld::WorldConfig config_{};
    openworld::BlockRegistry baseRegistry_{};
    std::unique_ptr<openworld::VoxelWorld> world_;
    openworld::ChunkMeshCache meshCache_;

    EntityId rootEntity_ = kInvalidEntity;
    EntityId sunEntity_ = kInvalidEntity;
    glm::vec3 spawnPoint_{0.0f, 34.0f, 0.0f};
    std::unordered_map<openworld::ChunkCoord, ChunkEntities, openworld::ChunkCoordHash> chunkEntities_;
    std::unordered_map<openworld::Vec3i, EntityId, Vec3iHash> emissiveLights_;

    double greedyReductionPct_ = 0.0;
    size_t totalSourceFaces_ = 0;
    size_t totalEmittedFaces_ = 0;
    size_t lastLoadedChunks_ = 0;
    size_t lastCachedMeshes_ = 0;
    std::string lastBiomeName_{"Plains"};
    std::vector<openworld::BlockId> hotbarIds_;

    // Recycled AssetLibrary mesh slot pools so flying thousands of blocks never grows assets.meshes unboundedly
    std::vector<std::string> freeOpaqueSlots_;
    std::vector<std::string> freeCutoutSlots_;
    std::vector<std::string> freeLiquidSlots_;
    uint32_t nextOpaqueSlot_ = 0;
    uint32_t nextCutoutSlot_ = 0;
    uint32_t nextLiquidSlot_ = 0;
};

} // namespace helios

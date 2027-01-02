#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"
#include "renderer/gpu_abi.hpp"
#include "renderer/gpu_resources.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace helios {

struct MeshAllocation {
    static constexpr uint32_t kMaxMeshLods = 3;

    uint32_t meshInfoIndex = 0;
    uint32_t indexCount = 0;
    uint32_t indexCapacity = 0;
    uint32_t firstIndex = 0;
    int32_t  vertexOffset = 0;
    uint32_t vertexCount = 0;
    uint32_t vertexCapacity = 0;
    uint32_t firstMeshlet = 0;
    uint32_t meshletCount = 0;
    uint32_t meshletCapacity = 0;
    uint32_t lodCount = 1;
    uint32_t lodFirstIndex[kMaxMeshLods]{};
    uint32_t lodIndexCount[kMaxMeshLods]{};
    uint32_t lodMeshInfoSlot[kMaxMeshLods]{};
    float    lodDistances[kMaxMeshLods]{0.0f, 35.0f, 80.0f};
    uint64_t signature = 0;
    bool     hasSkinning = false;
    uint32_t skinAttrOffset = 0; // in vertices inside skinAttrBuffer_
    AABB     bounds{};
    BoundingSphere sphere{};
};

class MeshManager {
public:
    static constexpr VkDeviceSize kStaticVertexBytes  = 32ULL * 1024 * 1024; // ~699k static verts (250+ voxel chunks)
    static constexpr VkDeviceSize kDynamicVertexBytes =  8ULL * 1024 * 1024; // ~174k skinned verts
    static constexpr VkDeviceSize kVertexBufferBytes  = kStaticVertexBytes + kDynamicVertexBytes;
    static constexpr uint32_t     kDynamicVertexBase  = static_cast<uint32_t>(kStaticVertexBytes / sizeof(gpu::Vertex));
    static constexpr VkDeviceSize kIndexBufferBytes   = 32ULL * 1024 * 1024; // ~8M indices
    static constexpr VkDeviceSize kSkinAttrBytes      =  8ULL * 1024 * 1024; // ~262k skinned verts
    static constexpr uint32_t     kMaxStaticMeshes    = gpu::kMaxMeshes - gpu::kMaxSkinnedEntities;

    MeshManager() = default;
    ~MeshManager() = default;

    bool init(const VkContext& ctx);
    void shutdown(const VkContext& ctx);

    void syncAssetLibrary(const VkContext& ctx, const AssetLibrary& assets);

    MeshHandle uploadMesh(const VkContext& ctx, const MeshData& mesh);
    TextureHandle uploadTexture(const VkContext& ctx, const TextureData& tex);
    MaterialHandle registerMaterial(const MaterialDesc& mat);

    void flushGpuBuffers(const VkContext& ctx);
    void setDynamicMeshInfo(uint32_t slotFrom0, const gpu::GpuMeshInfo& info);

    void bindSkyCubemap(const VkContext& ctx, VkImageView cubeView, VkSampler sampler);
    bool loadGltf(const VkContext& ctx, const std::string& path, Registry& registry,
                  AssetLibrary& assets, EntityId parent = kInvalidEntity);

    // Lookup helpers
    int32_t findMeshIndex(const std::string& name) const;
    int32_t findMaterialIndex(const std::string& name) const;
    uint32_t findTextureSlot(const std::string& name, uint32_t fallbackSlot) const;
    const MeshAllocation* getMeshAlloc(uint32_t idx) const;
    const std::string& meshName(uint32_t idx) const {
        static const std::string kEmpty{};
        return (idx < meshNames_.size()) ? meshNames_[idx] : kEmpty;
    }
    const std::string& materialName(uint32_t idx) const {
        static const std::string kEmpty{};
        return (idx < materialNames_.size()) ? materialNames_[idx] : kEmpty;
    }
    const std::vector<MeshAllocation>& meshes() const { return meshes_; }
    const std::vector<gpu::GpuMaterial>& gpuMaterials() const { return materials_; }

    // Vulkan objects
    VkBuffer vertexBuffer() const { return vertexBuffer_.buffer; }
    VkBuffer indexBuffer() const { return indexBuffer_.buffer; }
    VkBuffer skinAttrBuffer() const { return skinAttrBuffer_.buffer; }
    VkBuffer meshletBuffer() const { return meshletBuffer_.buffer; }
    VkBuffer materialBuffer() const { return materialBuffer_.buffer; }
    VkBuffer meshInfoBuffer() const { return meshInfoBuffer_.buffer; }
    VkDescriptorSetLayout bindlessLayout() const { return bindlessLayout_; }
    VkDescriptorSet bindlessSet() const { return bindlessSet_; }
    uint32_t materialCount() const { return static_cast<uint32_t>(materials_.size()); }
    uint32_t meshCount() const { return static_cast<uint32_t>(meshes_.size()); }
    uint32_t meshletCount() const { return static_cast<uint32_t>(meshlets_.size()); }

    bool takeAllBlasDirty() {
        bool v = allBlasDirty_;
        allBlasDirty_ = false;
        return v;
    }
    std::vector<uint32_t> takeDirtyBlasMeshes() {
        std::vector<uint32_t> out;
        out.swap(dirtyBlasMeshes_);
        return out;
    }

private:
    bool createBindlessSet(const VkContext& ctx);
    void createDefaultTextures(const VkContext& ctx);
    void writeTextureDescriptor(const VkContext& ctx, uint32_t slot, VkImageView view);
    uint32_t uploadTextureRaw(const VkContext& ctx, const std::string& name, const TextureData& tex);
    void buildMeshlets(const MeshData& mesh, uint32_t meshInfoIdx, int32_t vertexOffset,
                       uint32_t firstIndex, std::vector<uint32_t>& outReorderedIndices,
                       std::vector<gpu::GpuMeshlet>& outMeshlets);
    void buildLodIndices(const MeshData& mesh, uint32_t gridRes, std::vector<uint32_t>& outIndices);
    void updateMeshInPlaceOrRealloc(const VkContext& ctx, uint32_t meshInfoIdx, const MeshData& mesh, uint64_t newSig);
    void compactAllMeshes(const VkContext& ctx, const AssetLibrary& assets);

    // Mega-buffers
    GpuBuffer vertexBuffer_;
    GpuBuffer indexBuffer_;
    GpuBuffer skinAttrBuffer_;
    GpuBuffer meshletBuffer_;
    VkDeviceSize vertexCursor_ = 0;
    VkDeviceSize indexCursor_ = 0;
    uint32_t vertexCount_ = 0;
    uint32_t indexCount_ = 0;
    uint32_t skinVertCursor_ = 0;

    // Scene SSBOs owned by MeshManager
    GpuBuffer materialBuffer_;
    GpuBuffer meshInfoBuffer_;
    bool materialsDirty_ = true;
    bool meshesDirty_ = true;
    bool meshletsDirty_ = true;

    // Bindless descriptor set (Set 1)
    VkDescriptorSetLayout bindlessLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool bindlessPool_ = VK_NULL_HANDLE;
    VkDescriptorSet bindlessSet_ = VK_NULL_HANDLE;
    VkSampler textureSampler_ = VK_NULL_HANDLE;
    VkSampler cubeSampler_ = VK_NULL_HANDLE;

    // Uploaded assets
    std::vector<GpuImage> textures_;
    std::unordered_map<std::string, uint32_t> textureSlots_;
    std::vector<MeshAllocation> meshes_;
    std::vector<std::string> meshNames_;
    std::vector<gpu::GpuMeshInfo> meshInfos_;
    std::vector<gpu::GpuMeshlet> meshlets_;
    std::unordered_map<std::string, uint32_t> meshMap_;
    std::vector<gpu::GpuMaterial> materials_;
    std::vector<std::string> materialNames_;
    std::unordered_map<std::string, uint32_t> materialMap_;

    uint64_t syncedAssetVersion_ = 0;
    size_t syncedTexCount_ = 0;
    size_t syncedMatCount_ = 0;
    size_t syncedMeshCount_ = 0;
    bool allBlasDirty_ = false;
    std::vector<uint32_t> dirtyBlasMeshes_;
};

// Preload all meshes, PBR materials (incl. KHR_materials_emissive_strength & ORM),
// and embedded textures from a .glb/.gltf directly into AssetLibrary by Blender mesh name.
bool loadGltfIntoAssetLibrary(const std::string& path, AssetLibrary& assets);

} // namespace helios

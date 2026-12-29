#pragma once

#include "renderer/gpu_abi.hpp"
#include "renderer/gpu_resources.hpp"

#include <glm/glm.hpp>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace helios {

struct BlasEntry {
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    GpuBuffer buffer;
    uint64_t deviceAddress = 0;
    uint32_t primitiveCount = 0;
    uint32_t vertexCount = 0;
    int32_t  vertexOffset = 0;
    uint32_t firstIndex = 0;
};

struct RtInstanceDesc {
    uint64_t blasAddress = 0;
    glm::mat4 model{1.0f};
    uint32_t instanceCustomIndex = 0; // exact GpuInstance index
    uint32_t mask = 0x03;             // 0x01=shadow+refl+gi, 0x02=refl+gi only
};

class RayTracingContext {
public:
    RayTracingContext() = default;
    ~RayTracingContext() = default;

    bool init(const VkContext& ctx);
    void shutdown(const VkContext& ctx);

    bool isSupported() const { return supported_; }

    // Ensures static BLAS exists for a mesh slice in the mega-buffer.
    uint64_t ensureStaticBlas(
        const VkContext& ctx,
        uint32_t meshIdx,
        uint64_t vbBaseAddr,
        uint64_t ibBaseAddr,
        uint32_t vertexCount,
        int32_t  vertexOffset,
        uint32_t indexCount,
        uint32_t firstIndex);

    void invalidateStaticBlas(const VkContext& ctx, uint32_t meshIdx);
    void invalidateAllStaticBlas(const VkContext& ctx);

    // Rebuilds or updates a dynamic BLAS for a skinned entity inside the command buffer.
    // Returns BLAS device address (0 on failure). Caller must insert AS_BUILD -> AS_READ barrier
    // (or let buildTlas insert it before TLAS build).
    uint64_t buildDynamicBlas(
        VkCommandBuffer cmd,
        const VkContext& ctx,
        uint32_t frameIdx,
        uint32_t dynamicKey,
        uint64_t vbBaseAddr,
        uint64_t ibBaseAddr,
        uint32_t vertexCount,
        int32_t  vertexOffset,
        uint32_t indexCount,
        uint32_t firstIndex);

    // Rebuilds the frame's TLAS from gathered instances. Always leaves TLAS valid (even if 0 instances).
    void buildTlas(
        VkCommandBuffer cmd,
        const VkContext& ctx,
        uint32_t frameIdx,
        const std::vector<RtInstanceDesc>& instances);

    VkAccelerationStructureKHR tlas(uint32_t frameIdx) const {
        return (frameIdx < gpu::kMaxFramesInFlight) ? tlas_[frameIdx].handle : VK_NULL_HANDLE;
    }
    uint64_t tlasGeneration(uint32_t frameIdx) const {
        return (frameIdx < gpu::kMaxFramesInFlight) ? tlasGen_[frameIdx] : 0;
    }
    uint32_t blasCount() const {
        return static_cast<uint32_t>(staticBlas_.size() + dynamicBlas_[0].size());
    }
    uint32_t lastTlasInstances() const { return lastTlasInstances_; }

private:
    bool ensureScratch(const VkContext& ctx, GpuBuffer& scratch, VkDeviceSize requiredBytes, uint64_t& outAlignedAddr);
    void destroyBlas(const VkContext& ctx, BlasEntry& entry);

    bool supported_ = false;
    uint32_t scratchAlign_ = 256;

    std::unordered_map<uint32_t, BlasEntry> staticBlas_;
    std::unordered_map<uint32_t, BlasEntry> dynamicBlas_[gpu::kMaxFramesInFlight];
    GpuBuffer dynScratch_[gpu::kMaxFramesInFlight];

    BlasEntry tlas_[gpu::kMaxFramesInFlight];
    GpuBuffer tlasInstanceBuf_[gpu::kMaxFramesInFlight];
    GpuBuffer tlasScratch_[gpu::kMaxFramesInFlight];
    uint32_t tlasInstanceCap_[gpu::kMaxFramesInFlight]{};
    uint32_t prevTlasCount_[gpu::kMaxFramesInFlight]{};
    uint64_t prevTlasTopologySig_[gpu::kMaxFramesInFlight]{};
    uint64_t prevTlasTransformSig_[gpu::kMaxFramesInFlight]{};
    uint64_t tlasGen_[gpu::kMaxFramesInFlight]{};
    bool     tlasBuilt_[gpu::kMaxFramesInFlight]{};
    uint32_t lastTlasInstances_ = 0;
};

} // namespace helios

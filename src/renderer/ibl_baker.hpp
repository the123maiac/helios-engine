#pragma once

#include "renderer/gpu_abi.hpp"
#include "renderer/gpu_resources.hpp"
#include "renderer/render_graph.hpp"

#include <glm/glm.hpp>
#include <array>

namespace helios {

class IblBaker {
public:
    IblBaker() = default;
    ~IblBaker() = default;

    bool init(const VkContext& ctx);
    void shutdown(const VkContext& ctx);
    bool createPipelines(const VkContext& ctx);
    void destroyPipelines(const VkContext& ctx);

    void invalidate() { forceRebake_ = true; }

    // Records BRDF LUT (once) and sky/irradiance/prefilter compute passes into cmd if dirty.
    // Returns true if a bake was recorded (caller should wait/keep descriptors valid).
    bool bakeIfNeeded(
        VkCommandBuffer cmd,
        const VkContext& ctx,
        const glm::vec3& sunDir,
        float sunIntensity,
        const glm::vec3& skyTint,
        float timeOfDay);

    VkImageView skyCubeView() const { return skyCube_.view; }
    VkImageView irradianceView() const { return irradianceCube_.view; }
    VkImageView prefilterView() const { return prefilterCube_.view; }
    VkImageView brdfLutView() const { return brdfLut_.view; }
    VkSampler cubeSampler() const { return cubeSampler_; }
    VkSampler lutSampler() const { return lutSampler_; }
    bool isBaked() const { return baked_; }

private:
    bool createDescriptors(const VkContext& ctx);

    GpuImage skyCube_;
    GpuImage irradianceCube_;
    GpuImage prefilterCube_;
    GpuImage brdfLut_;

    VkImageView skyCubeArrayView_ = VK_NULL_HANDLE;
    VkImageView irradianceArrayView_ = VK_NULL_HANDLE;
    std::array<VkImageView, gpu::kPrefilterMipLevels> prefilterMipArrayViews_{};

    VkSampler cubeSampler_ = VK_NULL_HANDLE;
    VkSampler lutSampler_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout writeOnlyLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout convLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout writeOnlyPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout convPipeLayout_ = VK_NULL_HANDLE;

    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    VkDescriptorSet skySet_ = VK_NULL_HANDLE;
    VkDescriptorSet brdfSet_ = VK_NULL_HANDLE;
    VkDescriptorSet irrSet_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, gpu::kPrefilterMipLevels> prefilterSets_{};

    VkPipeline skyPipe_ = VK_NULL_HANDLE;
    VkPipeline irrPipe_ = VK_NULL_HANDLE;
    VkPipeline prefilterPipe_ = VK_NULL_HANDLE;
    VkPipeline brdfPipe_ = VK_NULL_HANDLE;

    bool brdfBaked_ = false;
    bool baked_ = false;
    bool forceRebake_ = true;
    glm::vec3 lastSunDir_{0.0f, -1.0f, 0.0f};
    glm::vec3 lastSkyTint_{1.0f};
    float lastSunIntensity_ = -1.0f;
};

} // namespace helios

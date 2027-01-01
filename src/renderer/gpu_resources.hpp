#pragma once

#include "renderer/vk_context.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace helios {

struct GpuBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;

    bool create(const VkContext& ctx, VkDeviceSize byteSize, VkBufferUsageFlags usage,
                VmaMemoryUsage memUsage, VmaAllocationCreateFlags allocFlags = 0, const char* debugName = nullptr);
    void destroy(const VkContext& ctx);
    void upload(const void* data, VkDeviceSize byteSize, VkDeviceSize offset = 0) const;
};

struct GpuImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 1;
    uint32_t layers = 1;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    bool isCube = false;

    bool create(const VkContext& ctx, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                VkImageAspectFlags aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                uint32_t mips = 1, uint32_t arrayLayers = 1, bool cube = false,
                const char* debugName = nullptr);
    void destroy(const VkContext& ctx);

    VkImageView createView(const VkContext& ctx, VkImageViewType viewType, uint32_t baseMip,
                           uint32_t mipCount, uint32_t baseLayer, uint32_t layerCount) const;
};

namespace vkutil {

uint32_t calcMipLevels(uint32_t width, uint32_t height);

VkSampler createSampler(
    VkDevice device,
    VkFilter filter,
    VkSamplerAddressMode addressMode,
    float maxAnisotropy = 1.0f,
    uint32_t mipLevels = 1,
    VkSamplerMipmapMode mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
    VkBorderColor borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE);

std::string resolveShaderPath(const std::string& relPath);
VkShaderModule loadShaderModule(VkDevice device, const std::string& relPath);

void generateMipmaps(
    VkCommandBuffer cmd,
    VkPhysicalDevice physDev,
    VkImage image,
    VkFormat format,
    uint32_t width,
    uint32_t height,
    uint32_t mipLevels,
    uint32_t layers = 1);

void uploadBufferStaged(
    const VkContext& ctx,
    const GpuBuffer& dst,
    const void* data,
    VkDeviceSize size,
    VkDeviceSize dstOffset = 0);

VkPipeline createComputePipeline(
    VkDevice device,
    VkPipelineLayout layout,
    const std::string& shaderRelPath);

struct GraphicsPipelineDesc {
    std::string vertPath;
    std::string fragPath;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::vector<VkFormat> colorFormats;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    bool useVertexInput = true;
    bool onlyPosUv = false; // bind only loc 0 (pos) and loc 2 (uv) to avoid dead-input warnings
    bool onlyPosUvTan = false; // bind loc 0 (pos), loc 2 (uv), loc 3 (tangent) for voxel shadow cutout
    bool depthTest = true;
    bool depthWrite = true;
    VkCompareOp depthCompare = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkCullModeFlags cullMode = VK_CULL_MODE_BACK_BIT;
    VkFrontFace frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPolygonMode polygonMode = VK_POLYGON_MODE_FILL;
    bool depthBias = false;
    float depthBiasConstant = 0.0f;
    float depthBiasSlope = 0.0f;
    bool additiveBlend = false;
    bool alphaBlend = false;
    bool depthClamp = false;
};

VkPipeline createGraphicsPipeline(VkDevice device, const GraphicsPipelineDesc& desc);

VkDescriptorSetLayout createSetLayout(
    VkDevice device,
    const std::vector<VkDescriptorSetLayoutBinding>& bindings,
    const std::vector<VkDescriptorBindingFlags>& bindingFlags = {},
    VkDescriptorSetLayoutCreateFlags layoutFlags = 0);

} // namespace vkutil

} // namespace helios

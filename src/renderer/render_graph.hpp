#pragma once

#include "renderer/vk_context.hpp"

#include <cstdint>
#include <string>

namespace helios {

struct ImageTransition {
    VkImage image = VK_NULL_HANDLE;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageLayout oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 srcStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkPipelineStageFlags2 dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkAccessFlags2 srcAccess = VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkAccessFlags2 dstAccess = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    uint32_t baseMip = 0;
    uint32_t mipCount = VK_REMAINING_MIP_LEVELS;
    uint32_t baseLayer = 0;
    uint32_t layerCount = VK_REMAINING_ARRAY_LAYERS;
};

struct TrackedImageState {
    VkImage image = VK_NULL_HANDLE;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
    VkAccessFlags2 access = 0;
    uint32_t mipCount = 1;
    uint32_t layerCount = 1;
};

namespace rg {

void imageBarrier(VkCommandBuffer cmd, const ImageTransition& t);

void transition(
    VkCommandBuffer cmd,
    TrackedImageState& img,
    VkImageLayout newLayout,
    VkPipelineStageFlags2 dstStage,
    VkAccessFlags2 dstAccess);

void bufferBarrier(
    VkCommandBuffer cmd,
    VkBuffer buffer,
    VkPipelineStageFlags2 srcStage,
    VkAccessFlags2 srcAccess,
    VkPipelineStageFlags2 dstStage,
    VkAccessFlags2 dstAccess,
    VkDeviceSize offset = 0,
    VkDeviceSize size = VK_WHOLE_SIZE);

void memoryBarrier(
    VkCommandBuffer cmd,
    VkPipelineStageFlags2 srcStage,
    VkAccessFlags2 srcAccess,
    VkPipelineStageFlags2 dstStage,
    VkAccessFlags2 dstAccess);

} // namespace rg

class GpuPassScope {
public:
    GpuPassScope(VkContext& ctx, VkCommandBuffer cmd, uint32_t frameIdx, const char* name);
    ~GpuPassScope();

    GpuPassScope(const GpuPassScope&) = delete;
    GpuPassScope& operator=(const GpuPassScope&) = delete;

private:
    VkContext& ctx_;
    VkCommandBuffer cmd_;
    uint32_t frameIdx_;
    bool hasLabel_ = false;
    bool hasTimestamps_ = false;
};

} // namespace helios

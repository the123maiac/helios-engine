#include "renderer/render_graph.hpp"

namespace helios {

namespace rg {

void imageBarrier(VkCommandBuffer cmd, const ImageTransition& t) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = t.srcStage;
    b.srcAccessMask = t.srcAccess;
    b.dstStageMask = t.dstStage;
    b.dstAccessMask = t.dstAccess;
    b.oldLayout = t.oldLayout;
    b.newLayout = t.newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image;
    b.subresourceRange.aspectMask = t.aspect;
    b.subresourceRange.baseMipLevel = t.baseMip;
    b.subresourceRange.levelCount = t.mipCount;
    b.subresourceRange.baseArrayLayer = t.baseLayer;
    b.subresourceRange.layerCount = t.layerCount;

    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

void transition(
    VkCommandBuffer cmd,
    TrackedImageState& img,
    VkImageLayout newLayout,
    VkPipelineStageFlags2 dstStage,
    VkAccessFlags2 dstAccess) {
    if (img.image == VK_NULL_HANDLE) return;

    ImageTransition t{};
    t.image = img.image;
    t.aspect = img.aspect;
    t.oldLayout = img.layout;
    t.newLayout = newLayout;
    t.srcStage = img.stage;
    t.srcAccess = img.access;
    t.dstStage = dstStage;
    t.dstAccess = dstAccess;
    t.baseMip = 0;
    t.mipCount = img.mipCount;
    t.baseLayer = 0;
    t.layerCount = img.layerCount;
    imageBarrier(cmd, t);

    img.layout = newLayout;
    img.stage = dstStage;
    img.access = dstAccess;
}

void bufferBarrier(
    VkCommandBuffer cmd,
    VkBuffer buffer,
    VkPipelineStageFlags2 srcStage,
    VkAccessFlags2 srcAccess,
    VkPipelineStageFlags2 dstStage,
    VkAccessFlags2 dstAccess,
    VkDeviceSize offset,
    VkDeviceSize size) {
    VkBufferMemoryBarrier2 b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.buffer = buffer;
    b.offset = offset;
    b.size = size;

    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

void memoryBarrier(
    VkCommandBuffer cmd,
    VkPipelineStageFlags2 srcStage,
    VkAccessFlags2 srcAccess,
    VkPipelineStageFlags2 dstStage,
    VkAccessFlags2 dstAccess) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;

    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

} // namespace rg

GpuPassScope::GpuPassScope(VkContext& ctx, VkCommandBuffer cmd, uint32_t frameIdx, const char* name)
    : ctx_(ctx), cmd_(cmd), frameIdx_(frameIdx) {
    if (ctx_.features().debugUtils && vkCmdBeginDebugUtilsLabelEXT) {
        VkDebugUtilsLabelEXT lbl{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
        lbl.pLabelName = name;
        vkCmdBeginDebugUtilsLabelEXT(cmd_, &lbl);
        hasLabel_ = true;
    }
    auto& f = ctx_.frame(frameIdx_);
    if (ctx_.features().timestampsSupported && f.queryPool != VK_NULL_HANDLE &&
        f.queryCount + 2 <= VkContext::kMaxQueriesPerFrame) {
        f.passNames.emplace_back(name);
        ctx_.writeTimestamp(cmd_, frameIdx_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        hasTimestamps_ = true;
    }
}

GpuPassScope::~GpuPassScope() {
    if (hasTimestamps_) {
        ctx_.writeTimestamp(cmd_, frameIdx_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    }
    if (hasLabel_ && vkCmdEndDebugUtilsLabelEXT) {
        vkCmdEndDebugUtilsLabelEXT(cmd_);
    }
}

} // namespace helios

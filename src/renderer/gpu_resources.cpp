#include "renderer/gpu_resources.hpp"
#include "renderer/gpu_abi.hpp"
#include "renderer/render_graph.hpp"
#include "core/log.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace helios {

bool GpuBuffer::create(const VkContext& ctx, VkDeviceSize byteSize, VkBufferUsageFlags usage,
                       VmaMemoryUsage memUsage, VmaAllocationCreateFlags allocFlags, const char* debugName) {
    destroy(ctx);
    size = byteSize;

    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = byteSize;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo aci{};
    aci.usage = memUsage;
    aci.flags = allocFlags;

    VmaAllocationInfo info{};
    VkResult res = vmaCreateBuffer(ctx.allocator(), &bci, &aci, &buffer, &allocation, &info);
    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vmaCreateBuffer failed for '{}' (size={}, err={})",
                     debugName ? debugName : "buffer", static_cast<uint64_t>(byteSize), static_cast<int>(res));
        return false;
    }
    mapped = info.pMappedData;
    if (debugName) {
        ctx.setObjectName(VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(buffer), debugName);
    }
    return true;
}

void GpuBuffer::destroy(const VkContext& ctx) {
    if (buffer != VK_NULL_HANDLE && ctx.allocator() != VK_NULL_HANDLE) {
        vmaDestroyBuffer(ctx.allocator(), buffer, allocation);
    }
    buffer = VK_NULL_HANDLE;
    allocation = VK_NULL_HANDLE;
    size = 0;
    mapped = nullptr;
}

void GpuBuffer::upload(const void* data, VkDeviceSize byteSize, VkDeviceSize offset) const {
    if (!mapped || !data || byteSize == 0 || offset + byteSize > size) return;
    std::memcpy(static_cast<uint8_t*>(mapped) + offset, data, static_cast<size_t>(byteSize));
}

bool GpuImage::create(const VkContext& ctx, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                      VkImageAspectFlags aspectMask, uint32_t mips, uint32_t arrayLayers, bool cube,
                      const char* debugName) {
    destroy(ctx);
    width = std::max(w, 1u);
    height = std::max(h, 1u);
    format = fmt;
    mipLevels = std::max(mips, 1u);
    layers = std::max(arrayLayers, 1u);
    aspect = aspectMask;
    isCube = cube;

    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = {width, height, 1};
    ici.mipLevels = mipLevels;
    ici.arrayLayers = layers;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (cube) {
        ici.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }

    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    VkResult res = vmaCreateImage(ctx.allocator(), &ici, &aci, &image, &allocation, nullptr);
    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vmaCreateImage failed for '{}' ({}x{}, err={})",
                     debugName ? debugName : "image", width, height, static_cast<int>(res));
        return false;
    }

    VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D;
    if (cube) {
        viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    } else if (layers > 1) {
        viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    }
    view = createView(ctx, viewType, 0, mipLevels, 0, layers);

    if (debugName) {
        ctx.setObjectName(VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(image), debugName);
    }
    return view != VK_NULL_HANDLE;
}

VkImageView GpuImage::createView(const VkContext& ctx, VkImageViewType viewType, uint32_t baseMip,
                                 uint32_t mipCount, uint32_t baseLayer, uint32_t layerCount) const {
    VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ivci.image = image;
    ivci.viewType = viewType;
    ivci.format = format;
    ivci.subresourceRange.aspectMask = aspect;
    ivci.subresourceRange.baseMipLevel = baseMip;
    ivci.subresourceRange.levelCount = mipCount;
    ivci.subresourceRange.baseArrayLayer = baseLayer;
    ivci.subresourceRange.layerCount = layerCount;

    VkImageView out = VK_NULL_HANDLE;
    if (vkCreateImageView(ctx.device(), &ivci, nullptr, &out) != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vkCreateImageView failed");
        return VK_NULL_HANDLE;
    }
    return out;
}

void GpuImage::destroy(const VkContext& ctx) {
    if (view != VK_NULL_HANDLE && ctx.device() != VK_NULL_HANDLE) {
        vkDestroyImageView(ctx.device(), view, nullptr);
    }
    if (image != VK_NULL_HANDLE && ctx.allocator() != VK_NULL_HANDLE) {
        vmaDestroyImage(ctx.allocator(), image, allocation);
    }
    image = VK_NULL_HANDLE;
    view = VK_NULL_HANDLE;
    allocation = VK_NULL_HANDLE;
    width = 0;
    height = 0;
    mipLevels = 1;
    layers = 1;
    isCube = false;
}

namespace vkutil {

uint32_t calcMipLevels(uint32_t width, uint32_t height) {
    const uint32_t maxDim = std::max(width, height);
    return static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(std::max(maxDim, 1u))))) + 1u;
}

VkSampler createSampler(
    VkDevice device,
    VkFilter filter,
    VkSamplerAddressMode addressMode,
    float maxAnisotropy,
    uint32_t mipLevels,
    VkSamplerMipmapMode mipmapMode,
    VkBorderColor borderColor) {
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    ci.magFilter = filter;
    ci.minFilter = filter;
    ci.mipmapMode = mipmapMode;
    ci.addressModeU = addressMode;
    ci.addressModeV = addressMode;
    ci.addressModeW = addressMode;
    ci.mipLodBias = 0.0f;
    ci.anisotropyEnable = (maxAnisotropy > 1.0f) ? VK_TRUE : VK_FALSE;
    ci.maxAnisotropy = maxAnisotropy;
    ci.compareEnable = VK_FALSE;
    ci.minLod = 0.0f;
    ci.maxLod = static_cast<float>(std::max(mipLevels, 1u));
    ci.borderColor = borderColor;
    ci.unnormalizedCoordinates = VK_FALSE;

    VkSampler sampler = VK_NULL_HANDLE;
    vkCreateSampler(device, &ci, nullptr, &sampler);
    return sampler;
}

std::string resolveShaderPath(const std::string& relPath) {
    namespace fs = std::filesystem;
    std::string spvName = relPath;
    if (spvName.size() < 4 || spvName.substr(spvName.size() - 4) != ".spv") {
        spvName += ".spv";
    }

    wchar_t exeBuf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    fs::path exeDir = (len > 0) ? fs::path(exeBuf).parent_path() : fs::current_path();

    const fs::path candidates[] = {
        exeDir / "shaders" / spvName,
        fs::current_path() / "shaders" / spvName,
        fs::current_path() / "build" / "Release" / "shaders" / spvName,
        fs::current_path() / "build" / "Debug" / "shaders" / spvName,
        fs::current_path() / "engine" / "build" / "Release" / "shaders" / spvName,
        fs::current_path() / "engine" / "build" / "Debug" / "shaders" / spvName,
    };

    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(c, ec) && fs::is_regular_file(c, ec)) {
            return c.string();
        }
    }
    return (exeDir / "shaders" / spvName).string();
}

VkShaderModule loadShaderModule(VkDevice device, const std::string& relPath) {
    const std::string path = resolveShaderPath(relPath);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        HELIOS_ERROR("Shader", "Failed to open SPIR-V shader '{}'", path);
        return VK_NULL_HANDLE;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0 || (size % 4) != 0) {
        HELIOS_ERROR("Shader", "Invalid SPIR-V size for '{}' ({})", path, static_cast<long long>(size));
        return VK_NULL_HANDLE;
    }
    file.seekg(0, std::ios::beg);
    std::vector<uint32_t> code(static_cast<size_t>(size) / 4);
    file.read(reinterpret_cast<char*>(code.data()), size);

    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = static_cast<size_t>(size);
    ci.pCode = code.data();

    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &ci, nullptr, &mod) != VK_SUCCESS) {
        HELIOS_ERROR("Shader", "vkCreateShaderModule failed for '{}'", path);
        return VK_NULL_HANDLE;
    }
    return mod;
}

void generateMipmaps(
    VkCommandBuffer cmd,
    VkPhysicalDevice physDev,
    VkImage image,
    VkFormat format,
    uint32_t width,
    uint32_t height,
    uint32_t mipLevels,
    uint32_t layers) {
    if (mipLevels <= 1) return;

    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(physDev, format, &fp);
    const VkFilter filter = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
        ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

    int32_t mipW = static_cast<int32_t>(width);
    int32_t mipH = static_cast<int32_t>(height);

    for (uint32_t i = 1; i < mipLevels; ++i) {
        ImageTransition toSrc{};
        toSrc.image = image;
        toSrc.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toSrc.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toSrc.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toSrc.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toSrc.srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toSrc.dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
        toSrc.baseMip = i - 1;
        toSrc.mipCount = 1;
        toSrc.baseLayer = 0;
        toSrc.layerCount = layers;
        rg::imageBarrier(cmd, toSrc);

        const int32_t nextW = std::max(mipW / 2, 1);
        const int32_t nextH = std::max(mipH / 2, 1);

        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, layers};
        blit.srcOffsets[0] = {0, 0, 0};
        blit.srcOffsets[1] = {mipW, mipH, 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, layers};
        blit.dstOffsets[0] = {0, 0, 0};
        blit.dstOffsets[1] = {nextW, nextH, 1};

        vkCmdBlitImage(cmd,
            image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, filter);

        ImageTransition toRead{};
        toRead.image = image;
        toRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toRead.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        toRead.srcAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
        toRead.dstAccess = VK_ACCESS_2_SHADER_READ_BIT;
        toRead.baseMip = i - 1;
        toRead.mipCount = 1;
        toRead.baseLayer = 0;
        toRead.layerCount = layers;
        rg::imageBarrier(cmd, toRead);

        mipW = nextW;
        mipH = nextH;
    }

    ImageTransition lastToRead{};
    lastToRead.image = image;
    lastToRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    lastToRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    lastToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    lastToRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    lastToRead.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    lastToRead.srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    lastToRead.dstAccess = VK_ACCESS_2_SHADER_READ_BIT;
    lastToRead.baseMip = mipLevels - 1;
    lastToRead.mipCount = 1;
    lastToRead.baseLayer = 0;
    lastToRead.layerCount = layers;
    rg::imageBarrier(cmd, lastToRead);
}

void uploadBufferStaged(
    const VkContext& ctx,
    const GpuBuffer& dst,
    const void* data,
    VkDeviceSize size,
    VkDeviceSize dstOffset) {
    if (!data || size == 0) return;
    GpuBuffer staging;
    if (!staging.create(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                        "StagingUpload")) {
        return;
    }
    staging.upload(data, size, 0);
    ctx.immediateSubmit([&](VkCommandBuffer cmd) {
        VkBufferCopy copy{};
        copy.srcOffset = 0;
        copy.dstOffset = dstOffset;
        copy.size = size;
        vkCmdCopyBuffer(cmd, staging.buffer, dst.buffer, 1, &copy);
    });
    staging.destroy(ctx);
}

VkPipeline createComputePipeline(
    VkDevice device,
    VkPipelineLayout layout,
    const std::string& shaderRelPath) {
    VkShaderModule mod = loadShaderModule(device, shaderRelPath);
    if (mod == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = mod;
    stage.pName = "main";

    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = stage;
    ci.layout = layout;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult res = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
    vkDestroyShaderModule(device, mod, nullptr);
    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Shader", "vkCreateComputePipelines failed for '{}' ({})", shaderRelPath, static_cast<int>(res));
        return VK_NULL_HANDLE;
    }
    return pipe;
}

VkPipeline createGraphicsPipeline(VkDevice device, const GraphicsPipelineDesc& desc) {
    VkShaderModule vertMod = loadShaderModule(device, desc.vertPath);
    if (vertMod == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    VkShaderModule fragMod = VK_NULL_HANDLE;
    if (!desc.fragPath.empty()) {
        fragMod = loadShaderModule(device, desc.fragPath);
        if (fragMod == VK_NULL_HANDLE) {
            vkDestroyShaderModule(device, vertMod, nullptr);
            return VK_NULL_HANDLE;
        }
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    uint32_t stageCount = 1;
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertMod;
    stages[0].pName = "main";
    if (fragMod != VK_NULL_HANDLE) {
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragMod;
        stages[1].pName = "main";
        stageCount = 2;
    }

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = sizeof(gpu::Vertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription attrs[4]{};
    attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gpu::Vertex, pos)};
    attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gpu::Vertex, normal)};
    attrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu::Vertex, uv)};
    attrs[3] = {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(gpu::Vertex, tangent)};

    VkVertexInputAttributeDescription posUvAttrs[2]{};
    posUvAttrs[0] = attrs[0];
    posUvAttrs[1] = attrs[2];

    VkVertexInputAttributeDescription posUvTanAttrs[3]{};
    posUvTanAttrs[0] = attrs[0];
    posUvTanAttrs[1] = attrs[2];
    posUvTanAttrs[2] = attrs[3];

    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (desc.useVertexInput) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &binding;
        if (desc.onlyPosUvTan) {
            vertexInput.vertexAttributeDescriptionCount = 3;
            vertexInput.pVertexAttributeDescriptions = posUvTanAttrs;
        } else if (desc.onlyPosUv) {
            vertexInput.vertexAttributeDescriptionCount = 2;
            vertexInput.pVertexAttributeDescriptions = posUvAttrs;
        } else {
            vertexInput.vertexAttributeDescriptionCount = 4;
            vertexInput.pVertexAttributeDescriptions = attrs;
        }
    }

    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rast.depthClampEnable = desc.depthClamp ? VK_TRUE : VK_FALSE;
    rast.polygonMode = desc.polygonMode;
    rast.cullMode = desc.cullMode;
    rast.frontFace = desc.frontFace;
    rast.depthBiasEnable = desc.depthBias ? VK_TRUE : VK_FALSE;
    rast.depthBiasConstantFactor = desc.depthBiasConstant;
    rast.depthBiasSlopeFactor = desc.depthBiasSlope;
    rast.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = desc.depthTest ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = desc.depthWrite ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = desc.depthCompare;

    std::vector<VkPipelineColorBlendAttachmentState> blendAtts(desc.colorFormats.size());
    for (size_t i = 0; i < desc.colorFormats.size(); ++i) {
        auto& b = blendAtts[i];
        b.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (desc.additiveBlend) {
            b.blendEnable = VK_TRUE;
            b.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            b.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            b.colorBlendOp = VK_BLEND_OP_ADD;
            b.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            b.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            b.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (desc.alphaBlend) {
            b.blendEnable = VK_TRUE;
            b.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            b.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            b.colorBlendOp = VK_BLEND_OP_ADD;
            b.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            b.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            b.alphaBlendOp = VK_BLEND_OP_ADD;
        }
    }

    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = static_cast<uint32_t>(blendAtts.size());
    cb.pAttachments = blendAtts.data();

    VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynStates;

    VkPipelineRenderingCreateInfo rend{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rend.colorAttachmentCount = static_cast<uint32_t>(desc.colorFormats.size());
    rend.pColorAttachmentFormats = desc.colorFormats.data();
    rend.depthAttachmentFormat = desc.depthFormat;

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext = &rend;
    ci.stageCount = stageCount;
    ci.pStages = stages;
    ci.pVertexInputState = &vertexInput;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rast;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dyn;
    ci.layout = desc.layout;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult res = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
    vkDestroyShaderModule(device, vertMod, nullptr);
    if (fragMod != VK_NULL_HANDLE) vkDestroyShaderModule(device, fragMod, nullptr);

    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Shader", "vkCreateGraphicsPipelines failed for '{}' ({})", desc.vertPath, static_cast<int>(res));
        return VK_NULL_HANDLE;
    }
    return pipe;
}

VkDescriptorSetLayout createSetLayout(
    VkDevice device,
    const std::vector<VkDescriptorSetLayoutBinding>& bindings,
    const std::vector<VkDescriptorBindingFlags>& bindingFlags,
    VkDescriptorSetLayoutCreateFlags layoutFlags) {
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    ci.flags = layoutFlags;
    ci.bindingCount = static_cast<uint32_t>(bindings.size());
    ci.pBindings = bindings.data();
    if (!bindingFlags.empty()) {
        flagsInfo.bindingCount = static_cast<uint32_t>(bindingFlags.size());
        flagsInfo.pBindingFlags = bindingFlags.data();
        ci.pNext = &flagsInfo;
    }

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(device, &ci, nullptr, &layout) != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vkCreateDescriptorSetLayout failed");
        return VK_NULL_HANDLE;
    }
    return layout;
}

} // namespace vkutil

} // namespace helios

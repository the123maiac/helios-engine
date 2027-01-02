#include "renderer/mesh_manager.hpp"
#include "renderer/render_graph.hpp"
#include "core/log.hpp"

// Use tinygltf with stb headers supplied via CMake include paths.
// Define STB_IMAGE_IMPLEMENTATION here (renderer.cpp defines STB_IMAGE_WRITE_IMPLEMENTATION).
#define STB_IMAGE_IMPLEMENTATION
#ifndef TINYGLTF_NO_INCLUDE_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#endif
#define TINYGLTF_IMPLEMENTATION
#include <tiny_gltf.h>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <numeric>

namespace helios {

namespace {

bool isFoliageMaterialName(const std::string& name) {
    std::string low = name;
    std::transform(low.begin(), low.end(), low.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const char* kKeys[] = {
        "foliage", "grass", "leaf", "leaves", "cypress", "canopy",
        "wildflower", "flower", "bush", "shrub", "fern", "ivy"
    };
    for (const char* k : kKeys) {
        if (low.find(k) != std::string::npos) return true;
    }
    return false;
}

} // namespace

bool MeshManager::init(const VkContext& ctx) {
    VkBufferUsageFlags rtFlags = 0;
    if (ctx.features().bufferDeviceAddress) {
        rtFlags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    if (ctx.features().rayTracingSupported) {
        rtFlags |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }

    if (!vertexBuffer_.create(ctx, kVertexBufferBytes,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | rtFlags,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "MegaVertexBuffer")) {
        return false;
    }
    if (!indexBuffer_.create(ctx, kIndexBufferBytes,
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | rtFlags,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "MegaIndexBuffer")) {
        return false;
    }
    if (!skinAttrBuffer_.create(ctx, kSkinAttrBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "SkinAttrSSBO")) {
        return false;
    }
    if (!meshletBuffer_.create(ctx, sizeof(gpu::GpuMeshlet) * gpu::kMaxMeshlets,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
            "MeshletsSSBO")) {
        return false;
    }
    if (!materialBuffer_.create(ctx, sizeof(gpu::GpuMaterial) * gpu::kMaxMaterials,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
            "MaterialsSSBO")) {
        return false;
    }
    if (!meshInfoBuffer_.create(ctx, sizeof(gpu::GpuMeshInfo) * gpu::kMaxMeshes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
            "MeshInfoSSBO")) {
        return false;
    }

    const float aniso = ctx.features().samplerAnisotropy
        ? std::min(16.0f, ctx.features().maxAnisotropy) : 1.0f;
    textureSampler_ = vkutil::createSampler(ctx.device(), VK_FILTER_LINEAR,
        VK_SAMPLER_ADDRESS_MODE_REPEAT, aniso, 12, VK_SAMPLER_MIPMAP_MODE_LINEAR);
    cubeSampler_ = vkutil::createSampler(ctx.device(), VK_FILTER_LINEAR,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1.0f, 8, VK_SAMPLER_MIPMAP_MODE_LINEAR);

    if (!createBindlessSet(ctx)) {
        return false;
    }

    createDefaultTextures(ctx);

    gpu::GpuMaterial defMat{};
    defMat.baseColorFactor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
    defMat.emissiveFactor = glm::vec4(0.0f);
    defMat.pbrParams = glm::vec4(0.55f, 0.0f, 0.5f, 1.0f);
    defMat.albedoTex = gpu::kTexWhite;
    defMat.normalTex = gpu::kTexNormal;
    defMat.ormTex = gpu::kTexORM;
    defMat.emissiveTex = gpu::kTexBlack;
    defMat.uvScaleX = 1.0f;
    defMat.uvScaleY = 1.0f;
    materials_.push_back(defMat);
    materialNames_.push_back("default");
    materialMap_["default"] = 0;
    materialsDirty_ = true;

    flushGpuBuffers(ctx);
    return true;
}

void MeshManager::shutdown(const VkContext& ctx) {
    for (auto& img : textures_) {
        img.destroy(ctx);
    }
    textures_.clear();
    textureSlots_.clear();

    if (textureSampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(ctx.device(), textureSampler_, nullptr);
        textureSampler_ = VK_NULL_HANDLE;
    }
    if (cubeSampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(ctx.device(), cubeSampler_, nullptr);
        cubeSampler_ = VK_NULL_HANDLE;
    }
    if (bindlessPool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(ctx.device(), bindlessPool_, nullptr);
        bindlessPool_ = VK_NULL_HANDLE;
    }
    if (bindlessLayout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(ctx.device(), bindlessLayout_, nullptr);
        bindlessLayout_ = VK_NULL_HANDLE;
    }
    bindlessSet_ = VK_NULL_HANDLE;

    materialBuffer_.destroy(ctx);
    meshInfoBuffer_.destroy(ctx);
    meshletBuffer_.destroy(ctx);
    skinAttrBuffer_.destroy(ctx);
    vertexBuffer_.destroy(ctx);
    indexBuffer_.destroy(ctx);
}

bool MeshManager::createBindlessSet(const VkContext& ctx) {
    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[0].descriptorCount = gpu::kMaxBindlessTextures;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;

    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = gpu::kMaxBindlessCubemaps;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorBindingFlags flags[2] = {0, 0};
    VkDescriptorSetLayoutCreateFlags layoutFlags = 0;
    if (ctx.features().descriptorIndexing) {
        VkDescriptorBindingFlags commonFlags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
        if (ctx.features().updateAfterBind) {
            commonFlags |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                           VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
            layoutFlags |= VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        }
        flags[0] = commonFlags;
        flags[1] = commonFlags;
    }

    bindlessLayout_ = vkutil::createSetLayout(
        ctx.device(),
        {bindings[0], bindings[1]},
        {flags[0], flags[1]},
        layoutFlags);
    if (bindlessLayout_ == VK_NULL_HANDLE) return false;

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = gpu::kMaxBindlessTextures + gpu::kMaxBindlessCubemaps;

    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.flags = ctx.features().updateAfterBind ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0;
    pci.maxSets = 1;
    pci.poolSizeCount = 1;
    pci.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(ctx.device(), &pci, nullptr, &bindlessPool_) != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "Failed to create bindless descriptor pool");
        return false;
    }

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = bindlessPool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &bindlessLayout_;
    if (vkAllocateDescriptorSets(ctx.device(), &ai, &bindlessSet_) != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "Failed to allocate bindless descriptor set");
        return false;
    }
    return true;
}

void MeshManager::createDefaultTextures(const VkContext& ctx) {
    auto make1x1 = [&](const std::string& name, uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb) {
        TextureData td;
        td.name = name;
        td.width = 1;
        td.height = 1;
        td.channels = 4;
        td.srgb = srgb;
        td.hdr = false;
        td.pixels = {r, g, b, a};
        return uploadTextureRaw(ctx, name, td);
    };

    make1x1("__white", 255, 255, 255, 255, false);
    make1x1("__normal", 128, 128, 255, 255, false);
    make1x1("__orm", 255, 128, 0, 255, false);
    make1x1("__black", 0, 0, 0, 255, false);
}

void MeshManager::writeTextureDescriptor(const VkContext& ctx, uint32_t slot, VkImageView view) {
    if (slot >= gpu::kMaxBindlessTextures || view == VK_NULL_HANDLE) return;
    VkDescriptorImageInfo dii{};
    dii.sampler = textureSampler_;
    dii.imageView = view;
    dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = bindlessSet_;
    w.dstBinding = 0;
    w.dstArrayElement = slot;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &dii;
    vkUpdateDescriptorSets(ctx.device(), 1, &w, 0, nullptr);
}

void MeshManager::bindSkyCubemap(const VkContext& ctx, VkImageView cubeView, VkSampler sampler) {
    if (cubeView == VK_NULL_HANDLE) return;
    VkDescriptorImageInfo dii{};
    dii.sampler = sampler ? sampler : cubeSampler_;
    dii.imageView = cubeView;
    dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = bindlessSet_;
    w.dstBinding = 1;
    w.dstArrayElement = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &dii;
    vkUpdateDescriptorSets(ctx.device(), 1, &w, 0, nullptr);
}

uint32_t MeshManager::uploadTextureRaw(const VkContext& ctx, const std::string& name, const TextureData& tex) {
    if (tex.width == 0 || tex.height == 0) return gpu::kTexWhite;
    if (textures_.size() >= gpu::kMaxBindlessTextures) {
        HELIOS_WARN("Renderer", "Bindless texture array full; falling back to white texture");
        return gpu::kTexWhite;
    }

    const uint32_t pixelCount = tex.width * tex.height;
    VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    std::vector<uint8_t> rgba8;
    std::vector<float> rgbaF;
    const void* srcPtr = nullptr;
    VkDeviceSize byteSize = 0;
    bool genMips = (tex.width > 1 || tex.height > 1);

    if (tex.hdr && !tex.hdrPixels.empty()) {
        fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
        rgbaF.resize(static_cast<size_t>(pixelCount) * 4);
        const uint32_t ch = std::max(tex.channels, 1u);
        for (uint32_t i = 0; i < pixelCount; ++i) {
            const float r = tex.hdrPixels[i * ch + 0];
            const float g = (ch >= 2) ? tex.hdrPixels[i * ch + 1] : r;
            const float b = (ch >= 3) ? tex.hdrPixels[i * ch + 2] : r;
            const float a = (ch >= 4) ? tex.hdrPixels[i * ch + 3] : 1.0f;
            rgbaF[i * 4 + 0] = r;
            rgbaF[i * 4 + 1] = g;
            rgbaF[i * 4 + 2] = b;
            rgbaF[i * 4 + 3] = a;
        }
        srcPtr = rgbaF.data();
        byteSize = rgbaF.size() * sizeof(float);
        genMips = false;
    } else if (!tex.pixels.empty()) {
        fmt = tex.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        rgba8.resize(static_cast<size_t>(pixelCount) * 4);
        const uint32_t ch = std::max(tex.channels, 1u);
        for (uint32_t i = 0; i < pixelCount; ++i) {
            const uint8_t r = tex.pixels[i * ch + 0];
            const uint8_t g = (ch >= 2) ? tex.pixels[i * ch + 1] : r;
            const uint8_t b = (ch >= 3) ? tex.pixels[i * ch + 2] : r;
            const uint8_t a = (ch >= 4) ? tex.pixels[i * ch + 3] : 255;
            rgba8[i * 4 + 0] = r;
            rgba8[i * 4 + 1] = g;
            rgba8[i * 4 + 2] = b;
            rgba8[i * 4 + 3] = a;
        }
        srcPtr = rgba8.data();
        byteSize = rgba8.size();
    } else {
        return gpu::kTexWhite;
    }

    const uint32_t mips = genMips ? vkutil::calcMipLevels(tex.width, tex.height) : 1u;
    // Detect alpha-cutout textures (foliage leaf/needle/grass cards) and build
    // premultiplied alpha-coverage-preserving mips on CPU so distant canopies
    // stay lush with zero dark edge fringes instead of thinning out under blit mips.
    bool useCutoutMips = false;
    std::vector<std::vector<uint8_t>> mipChain;
    std::vector<std::pair<uint32_t, uint32_t>> mipDims;
    if (!tex.hdr && tex.srgb && mips > 1 && tex.width >= 8 && tex.height >= 8 && !rgba8.empty()) {
        size_t transPx = 0, opaqPx = 0;
        for (uint32_t i = 0; i < pixelCount; ++i) {
            const uint8_t a = rgba8[i * 4 + 3];
            if (a < 64) ++transPx;
            else if (a >= 160) ++opaqPx;
        }
        if (transPx > pixelCount / 50 && opaqPx > pixelCount / 50) {
            useCutoutMips = true;
            constexpr float kAlphaCut = 0.38f;
            auto calcCov = [&](const std::vector<uint8_t>& buf, float scale) {
                size_t pass = 0;
                const size_t n = buf.size() / 4;
                for (size_t i = 0; i < n; ++i) {
                    const float a = std::min(1.0f, (buf[i * 4 + 3] / 255.0f) * scale);
                    if (a >= kAlphaCut) ++pass;
                }
                return static_cast<float>(pass) / static_cast<float>(std::max<size_t>(n, 1));
            };
            const float targetCov = calcCov(rgba8, 1.0f);
            mipChain.push_back(rgba8);
            mipDims.emplace_back(tex.width, tex.height);

            uint32_t pw = tex.width, ph = tex.height;
            for (uint32_t m = 1; m < mips; ++m) {
                const uint32_t nw = std::max(pw / 2, 1u);
                const uint32_t nh = std::max(ph / 2, 1u);
                const auto& prev = mipChain.back();
                std::vector<uint8_t> cur(static_cast<size_t>(nw) * nh * 4, 0);
                for (uint32_t y = 0; y < nh; ++y) {
                    for (uint32_t x = 0; x < nw; ++x) {
                        float sr = 0, sg = 0, sb = 0, sa = 0, wSum = 0;
                        for (uint32_t dy = 0; dy < 2; ++dy) {
                            const uint32_t sy = std::min(y * 2 + dy, ph - 1);
                            for (uint32_t dx = 0; dx < 2; ++dx) {
                                const uint32_t sx = std::min(x * 2 + dx, pw - 1);
                                const size_t si = (static_cast<size_t>(sy) * pw + sx) * 4;
                                const float a = prev[si + 3] / 255.0f;
                                // Weight RGB by alpha to prevent dark fringes bleeding into leaves
                                const float w = std::max(a, 0.001f);
                                sr += std::pow(prev[si + 0] / 255.0f, 2.2f) * w;
                                sg += std::pow(prev[si + 1] / 255.0f, 2.2f) * w;
                                sb += std::pow(prev[si + 2] / 255.0f, 2.2f) * w;
                                sa += a;
                                wSum += w;
                            }
                        }
                        const float invW = 1.0f / std::max(wSum, 1e-4f);
                        const size_t di = (static_cast<size_t>(y) * nw + x) * 4;
                        cur[di + 0] = static_cast<uint8_t>(std::clamp(std::pow(sr * invW, 1.0f / 2.2f) * 255.0f, 0.0f, 255.0f));
                        cur[di + 1] = static_cast<uint8_t>(std::clamp(std::pow(sg * invW, 1.0f / 2.2f) * 255.0f, 0.0f, 255.0f));
                        cur[di + 2] = static_cast<uint8_t>(std::clamp(std::pow(sb * invW, 1.0f / 2.2f) * 255.0f, 0.0f, 255.0f));
                        cur[di + 3] = static_cast<uint8_t>(std::clamp(sa * 0.25f * 255.0f, 0.0f, 255.0f));
                    }
                }
                // Binary search alpha scale to preserve mip 0 cutout coverage
                float lo = 0.5f, hi = 4.0f, bestScale = 1.0f;
                for (int it = 0; it < 10; ++it) {
                    const float mid = 0.5f * (lo + hi);
                    if (calcCov(cur, mid) < targetCov) lo = mid;
                    else hi = mid;
                    bestScale = mid;
                }
                for (size_t i = 0; i < cur.size(); i += 4) {
                    cur[i + 3] = static_cast<uint8_t>(std::clamp(cur[i + 3] * bestScale, 0.0f, 255.0f));
                }
                mipChain.push_back(std::move(cur));
                mipDims.emplace_back(nw, nh);
                pw = nw;
                ph = nh;
            }
        }
    }

    GpuImage img;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (mips > 1 && !useCutoutMips) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    if (!img.create(ctx, tex.width, tex.height, fmt, usage, VK_IMAGE_ASPECT_COLOR_BIT, mips, 1, false, name.c_str())) {
        return gpu::kTexWhite;
    }

    VkDeviceSize totalStagingBytes = byteSize;
    std::vector<VkDeviceSize> mipOffsets;
    if (useCutoutMips) {
        totalStagingBytes = 0;
        mipOffsets.reserve(mips);
        for (uint32_t m = 0; m < mips; ++m) {
            mipOffsets.push_back(totalStagingBytes);
            totalStagingBytes += mipChain[m].size();
        }
    }

    GpuBuffer staging;
    if (!staging.create(ctx, totalStagingBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                        "TexStaging")) {
        img.destroy(ctx);
        return gpu::kTexWhite;
    }
    if (useCutoutMips) {
        for (uint32_t m = 0; m < mips; ++m) {
            staging.upload(mipChain[m].data(), mipChain[m].size(), mipOffsets[m]);
        }
    } else {
        staging.upload(srcPtr, byteSize, 0);
    }

    ctx.immediateSubmit([&](VkCommandBuffer cmd) {
        ImageTransition toDst{};
        toDst.image = img.image;
        toDst.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toDst.srcStage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        toDst.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toDst.srcAccess = 0;
        toDst.dstAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toDst.mipCount = mips;
        rg::imageBarrier(cmd, toDst);

        if (useCutoutMips) {
            std::vector<VkBufferImageCopy> regions(mips);
            for (uint32_t m = 0; m < mips; ++m) {
                regions[m] = {};
                regions[m].bufferOffset = mipOffsets[m];
                regions[m].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
                regions[m].imageExtent = {mipDims[m].first, mipDims[m].second, 1};
            }
            vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   static_cast<uint32_t>(regions.size()), regions.data());
            ImageTransition toRead{};
            toRead.image = img.image;
            toRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            toRead.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            toRead.srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            toRead.dstAccess = VK_ACCESS_2_SHADER_READ_BIT;
            toRead.mipCount = mips;
            rg::imageBarrier(cmd, toRead);
        } else {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {tex.width, tex.height, 1};
            vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            if (mips > 1) {
                vkutil::generateMipmaps(cmd, ctx.physicalDevice(), img.image, fmt, tex.width, tex.height, mips, 1);
            } else {
                ImageTransition toRead{};
                toRead.image = img.image;
                toRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                toRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                toRead.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                toRead.srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                toRead.dstAccess = VK_ACCESS_2_SHADER_READ_BIT;
                toRead.mipCount = 1;
                rg::imageBarrier(cmd, toRead);
            }
        }
    });

    staging.destroy(ctx);

    const uint32_t slot = static_cast<uint32_t>(textures_.size());
    textures_.push_back(img);
    if (!name.empty()) {
        textureSlots_[name] = slot;
    }
    writeTextureDescriptor(ctx, slot, img.view);
    return slot;
}

TextureHandle MeshManager::uploadTexture(const VkContext& ctx, const TextureData& tex) {
    auto it = textureSlots_.find(tex.name);
    if (it != textureSlots_.end()) {
        return it->second;
    }
    return uploadTextureRaw(ctx, tex.name, tex);
}

MaterialHandle MeshManager::registerMaterial(const MaterialDesc& mat) {
    gpu::GpuMaterial gm{};
    gm.baseColorFactor = mat.baseColor;
    gm.emissiveFactor = glm::vec4(mat.emissiveColor, mat.emissiveIntensity);
    gm.pbrParams = glm::vec4(mat.roughness, mat.metallic, mat.alphaCutoff, mat.normalScale);
    gm.albedoTex = findTextureSlot(mat.albedoTexture, gpu::kTexWhite);
    gm.normalTex = findTextureSlot(mat.normalTexture, gpu::kTexNormal);
    gm.ormTex = findTextureSlot(mat.ormTexture, gpu::kTexORM);
    gm.emissiveTex = findTextureSlot(mat.emissiveTexture, gpu::kTexBlack);
    gm.uvScaleX = (mat.uvScale != 0.0f) ? mat.uvScale : 1.0f;
    gm.uvScaleY = gm.uvScaleX;

    uint32_t flags = 0;
    if (mat.alphaCutout) flags |= gpu::kMatAlphaCutout;
    if (mat.doubleSided) flags |= gpu::kMatDoubleSided;
    if (mat.isWater) flags |= gpu::kMatIsWater;
    if (mat.name == "EditorGrid") flags |= gpu::kMatIsGrid;
    if (mat.name.rfind("VoxelAtlas", 0) == 0) flags |= gpu::kMatIsVoxelAtlas;
    if (!mat.isWater && isFoliageMaterialName(mat.name)) flags |= gpu::kMatIsFoliage;
    if (!mat.normalTexture.empty() && gm.normalTex != gpu::kTexNormal) flags |= gpu::kMatHasNormalMap;
    if (!mat.ormTexture.empty() && gm.ormTex != gpu::kTexORM) flags |= gpu::kMatHasOrmMap;
    if (!mat.emissiveTexture.empty() && gm.emissiveTex != gpu::kTexBlack) flags |= gpu::kMatHasEmissiveMap;
    gm.flags = flags;

    auto it = materialMap_.find(mat.name);
    if (it != materialMap_.end()) {
        materials_[it->second] = gm;
        materialsDirty_ = true;
        return it->second;
    }
    if (materials_.size() >= gpu::kMaxMaterials) {
        HELIOS_WARN("Renderer", "Material limit reached; returning default material");
        return 0;
    }
    const uint32_t idx = static_cast<uint32_t>(materials_.size());
    materials_.push_back(gm);
    materialNames_.push_back(mat.name);
    materialMap_[mat.name] = idx;
    materialsDirty_ = true;
    return idx;
}

static uint64_t computeMeshSignature(const MeshData& mesh) {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ULL; };
    mix(mesh.vertices.size());
    mix(mesh.indices.size());
    mix(mesh.skinVertices.size());
    auto mixVec = [&](const glm::vec3& v) {
        uint32_t a, b, c;
        std::memcpy(&a, &v.x, 4);
        std::memcpy(&b, &v.y, 4);
        std::memcpy(&c, &v.z, 4);
        mix(a); mix(b); mix(c);
    };
    auto mixVec4 = [&](const glm::vec4& v) {
        uint32_t a, b, c, d;
        std::memcpy(&a, &v.x, 4);
        std::memcpy(&b, &v.y, 4);
        std::memcpy(&c, &v.z, 4);
        std::memcpy(&d, &v.w, 4);
        mix(a); mix(b); mix(c); mix(d);
    };
    if (mesh.bounds.valid()) {
        mixVec(mesh.bounds.min);
        mixVec(mesh.bounds.max);
    }
    const size_t nv = mesh.vertices.size();
    if (nv > 0) {
        // Sample 16 evenly spaced vertices (pos + uv + tangent) so interior chunk edits never collide
        const size_t step = std::max<size_t>(1, nv / 16);
        for (size_t s = 0; s < nv; s += step) {
            mixVec(mesh.vertices[s].pos);
            mixVec4(mesh.vertices[s].tangent);
            uint32_t u0, v0;
            std::memcpy(&u0, &mesh.vertices[s].uv.x, 4);
            std::memcpy(&v0, &mesh.vertices[s].uv.y, 4);
            mix(u0); mix(v0);
        }
        mixVec(mesh.vertices[nv - 1].pos);
        mixVec4(mesh.vertices[nv - 1].tangent);
    }
    const size_t ni = mesh.indices.size();
    if (ni > 0) {
        mix(mesh.indices[0]);
        mix(mesh.indices[ni / 2]);
        mix(mesh.indices[ni - 1]);
    }
    return h;
}

void MeshManager::buildLodIndices(const MeshData& mesh, uint32_t gridRes, std::vector<uint32_t>& outIndices) {
    outIndices.clear();
    const uint32_t triCount = static_cast<uint32_t>(mesh.indices.size() / 3);
    if (triCount == 0 || gridRes < 2) return;

    const glm::vec3 bmin = mesh.bounds.min;
    const glm::vec3 size = glm::max(mesh.bounds.max - bmin, glm::vec3(1e-4f));
    const float gMax = static_cast<float>(gridRes - 1);

    // Map each vertex to its spatial quantization cell and pick a representative vertex index
    std::unordered_map<uint64_t, uint32_t> cellRep;
    cellRep.reserve(mesh.vertices.size());
    std::vector<uint32_t> remap(mesh.vertices.size(), 0);

    for (size_t vi = 0; vi < mesh.vertices.size(); ++vi) {
        const glm::vec3 t = glm::clamp((mesh.vertices[vi].pos - bmin) / size, glm::vec3(0.0f), glm::vec3(1.0f));
        const uint64_t cx = static_cast<uint64_t>(t.x * gMax + 0.5f);
        const uint64_t cy = static_cast<uint64_t>(t.y * gMax + 0.5f);
        const uint64_t cz = static_cast<uint64_t>(t.z * gMax + 0.5f);
        const uint64_t key = (cx) | (cy << 21) | (cz << 42);
        auto [it, inserted] = cellRep.emplace(key, static_cast<uint32_t>(vi));
        remap[vi] = it->second;
    }

    outIndices.reserve(mesh.indices.size() / 2);
    for (uint32_t t = 0; t < triCount; ++t) {
        const uint32_t i0 = remap[mesh.indices[t * 3 + 0]];
        const uint32_t i1 = remap[mesh.indices[t * 3 + 1]];
        const uint32_t i2 = remap[mesh.indices[t * 3 + 2]];
        if (i0 == i1 || i1 == i2 || i2 == i0) continue;
        outIndices.push_back(i0);
        outIndices.push_back(i1);
        outIndices.push_back(i2);
    }
}

void MeshManager::buildMeshlets(
    const MeshData& mesh,
    uint32_t meshInfoIdx,
    int32_t vertexOffset,
    uint32_t firstIndex,
    std::vector<uint32_t>& outReorderedIndices,
    std::vector<gpu::GpuMeshlet>& outMeshlets) {
    outMeshlets.clear();

    const uint32_t triCount = static_cast<uint32_t>(mesh.indices.size() / 3);
    if (triCount == 0) {
        outReorderedIndices = mesh.indices;
        return;
    }

    // Spatial sort along longest AABB axis gives tight local meshlet bounding spheres & normal cones
    struct TriKey {
        uint32_t tri;
        float key;
    };
    const glm::vec3 ext = mesh.bounds.extents();
    const int axis = (ext.x >= ext.y && ext.x >= ext.z) ? 0 : ((ext.y >= ext.z) ? 1 : 2);
    std::vector<TriKey> order(triCount);
    for (uint32_t t = 0; t < triCount; ++t) {
        const uint32_t i0 = mesh.indices[t * 3 + 0];
        const uint32_t i1 = mesh.indices[t * 3 + 1];
        const uint32_t i2 = mesh.indices[t * 3 + 2];
        const float c = (mesh.vertices[i0].pos[axis] + mesh.vertices[i1].pos[axis] + mesh.vertices[i2].pos[axis]) / 3.0f;
        order[t] = {t, c};
    }
    if (triCount > gpu::kMeshletMaxTris) {
        std::sort(order.begin(), order.end(), [](const TriKey& a, const TriKey& b) { return a.key < b.key; });
    }

    outReorderedIndices.reserve(mesh.indices.size());
    for (uint32_t start = 0; start < triCount; start += gpu::kMeshletMaxTris) {
        const uint32_t end = std::min(start + gpu::kMeshletMaxTris, triCount);
        const uint32_t localFirst = static_cast<uint32_t>(outReorderedIndices.size());

        AABB mBounds{};
        glm::vec3 avgNormal(0.0f);
        std::vector<glm::vec3> triNormals;
        triNormals.reserve(end - start);

        for (uint32_t k = start; k < end; ++k) {
            const uint32_t t = order[k].tri;
            const uint32_t i0 = mesh.indices[t * 3 + 0];
            const uint32_t i1 = mesh.indices[t * 3 + 1];
            const uint32_t i2 = mesh.indices[t * 3 + 2];
            outReorderedIndices.push_back(i0);
            outReorderedIndices.push_back(i1);
            outReorderedIndices.push_back(i2);

            const glm::vec3& p0 = mesh.vertices[i0].pos;
            const glm::vec3& p1 = mesh.vertices[i1].pos;
            const glm::vec3& p2 = mesh.vertices[i2].pos;
            mBounds.expand(p0);
            mBounds.expand(p1);
            mBounds.expand(p2);

            const glm::vec3 fn = glm::cross(p1 - p0, p2 - p0);
            const float fnLen = glm::length(fn);
            if (fnLen > 1e-6f) {
                const glm::vec3 n = fn / fnLen;
                triNormals.push_back(n);
                avgNormal += n;
            }
        }

        const glm::vec3 center = mBounds.center();
        float maxDistSq = 0.0f;
        for (uint32_t k = localFirst; k < static_cast<uint32_t>(outReorderedIndices.size()); ++k) {
            const glm::vec3 d = mesh.vertices[outReorderedIndices[k]].pos - center;
            maxDistSq = std::max(maxDistSq, glm::dot(d, d));
        }

        glm::vec3 coneAxis(0.0f, 1.0f, 0.0f);
        float coneCutoff = 1.0f; // >= 1.0 disables backface cone cull safely
        const float avgLen = glm::length(avgNormal);
        if (!triNormals.empty() && avgLen > 1e-4f) {
            coneAxis = avgNormal / avgLen;
            float minDot = 1.0f;
            for (const auto& n : triNormals) {
                minDot = std::min(minDot, glm::dot(n, coneAxis));
            }
            // Only enable normal cone cull for genuine convex-ish patches (half-angle < 80 deg)
            // Convention matches meshlet_cull.comp: w = cos(halfAngle + 90deg) = -sin(halfAngle)
            if (minDot > 0.17f) {
                const float sinHalf = std::sqrt(std::max(0.0f, 1.0f - minDot * minDot));
                coneCutoff = -std::clamp(sinHalf + 0.05f, 0.0f, 0.99f);
            }
        }

        gpu::GpuMeshlet ml{};
        ml.sphereBounds = glm::vec4(center, std::sqrt(maxDistSq));
        ml.coneAxisCutoff = glm::vec4(coneAxis, coneCutoff);
        ml.firstIndex = firstIndex + localFirst;
        ml.indexCount = (end - start) * 3;
        ml.vertexOffset = vertexOffset;
        ml.meshIndex = meshInfoIdx;
        outMeshlets.push_back(ml);
    }
}

MeshHandle MeshManager::uploadMesh(const VkContext& ctx, const MeshData& mesh) {
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        return kInvalidHandle;
    }
    auto existing = meshMap_.find(mesh.name);
    if (existing != meshMap_.end()) {
        return existing->second + 1;
    }
    if (meshes_.size() >= kMaxStaticMeshes) {
        HELIOS_WARN("Renderer", "Mesh limit reached for '{}'", mesh.name);
        return kInvalidHandle;
    }

    MeshData bounded = mesh;
    if (!bounded.bounds.valid()) {
        bounded.computeBounds();
    }

    const uint32_t meshInfoIdx = static_cast<uint32_t>(meshes_.size());
    std::vector<uint32_t> reorderedIndices;
    std::vector<gpu::GpuMeshlet> localMeshlets;
    buildMeshlets(bounded, meshInfoIdx, static_cast<int32_t>(vertexCount_), indexCount_,
                  reorderedIndices, localMeshlets);

    const uint32_t vertCount = static_cast<uint32_t>(bounded.vertices.size());
    const uint32_t idxCount = static_cast<uint32_t>(reorderedIndices.size());
    const bool isChunk = (mesh.name.rfind("voxel_", 0) == 0) || (mesh.name.rfind("Chunk", 0) == 0);
    // Give voxel chunk allocations 25% slack so live block edits fit in-place without realloc
    const uint32_t vertCap = isChunk ? (vertCount + std::max(vertCount / 4u, 256u)) : vertCount;
    const uint32_t idxCap = isChunk ? (idxCount + std::max(idxCount / 4u, 384u)) : idxCount;

    const VkDeviceSize vbWriteBytes = static_cast<VkDeviceSize>(vertCount) * sizeof(gpu::Vertex);
    const VkDeviceSize ibWriteBytes = static_cast<VkDeviceSize>(idxCount) * sizeof(uint32_t);
    const VkDeviceSize vbReserveBytes = static_cast<VkDeviceSize>(vertCap) * sizeof(gpu::Vertex);
    const VkDeviceSize ibReserveBytes = static_cast<VkDeviceSize>(idxCap) * sizeof(uint32_t);
    if (vertexCursor_ + vbReserveBytes > kStaticVertexBytes || indexCursor_ + ibReserveBytes > kIndexBufferBytes) {
        HELIOS_ERROR("Renderer", "Mega-buffer out of space uploading mesh '{}' (v={}B, i={}B)",
                     mesh.name, static_cast<uint64_t>(vbReserveBytes), static_cast<uint64_t>(ibReserveBytes));
        return kInvalidHandle;
    }

    static_assert(sizeof(Vertex) == sizeof(gpu::Vertex), "CPU Vertex and GPU Vertex size mismatch");
    vkutil::uploadBufferStaged(ctx, vertexBuffer_, bounded.vertices.data(), vbWriteBytes, vertexCursor_);
    vkutil::uploadBufferStaged(ctx, indexBuffer_, reorderedIndices.data(), ibWriteBytes, indexCursor_);

    uint32_t firstMeshlet = static_cast<uint32_t>(meshlets_.size());
    uint32_t meshletCount = 0;
    uint32_t meshletCap = 0;
    if (firstMeshlet + localMeshlets.size() <= gpu::kMaxMeshlets) {
        meshletCount = static_cast<uint32_t>(localMeshlets.size());
        meshletCap = isChunk ? (meshletCount + 4u) : meshletCount;
        if (firstMeshlet + meshletCap > gpu::kMaxMeshlets) meshletCap = meshletCount;
        meshlets_.insert(meshlets_.end(), localMeshlets.begin(), localMeshlets.end());
        if (meshletCap > meshletCount) {
            meshlets_.resize(firstMeshlet + meshletCap, gpu::GpuMeshlet{});
        }
        meshletsDirty_ = true;
    }

    bool hasSkin = false;
    uint32_t skinOffset = 0;
    if (!bounded.skinVertices.empty() && bounded.skinVertices.size() == bounded.vertices.size()) {
        const VkDeviceSize skinBytes = bounded.skinVertices.size() * sizeof(gpu::GpuSkinVertex);
        const VkDeviceSize dstOff = static_cast<VkDeviceSize>(skinVertCursor_) * sizeof(gpu::GpuSkinVertex);
        if (dstOff + skinBytes <= kSkinAttrBytes) {
            static_assert(sizeof(SkinVertex) == sizeof(gpu::GpuSkinVertex), "SkinVertex size mismatch");
            vkutil::uploadBufferStaged(ctx, skinAttrBuffer_, bounded.skinVertices.data(), skinBytes, dstOff);
            hasSkin = true;
            skinOffset = skinVertCursor_;
            skinVertCursor_ += static_cast<uint32_t>(bounded.skinVertices.size());
        } else {
            HELIOS_WARN("Renderer", "SkinAttrSSBO full for mesh '{}'", mesh.name);
        }
    }

    MeshAllocation alloc{};
    alloc.meshInfoIndex = meshInfoIdx;
    alloc.indexCount = idxCount;
    alloc.indexCapacity = idxCap;
    alloc.firstIndex = indexCount_;
    alloc.vertexOffset = static_cast<int32_t>(vertexCount_);
    alloc.vertexCount = vertCount;
    alloc.vertexCapacity = vertCap;
    alloc.firstMeshlet = firstMeshlet;
    alloc.meshletCount = meshletCount;
    alloc.meshletCapacity = meshletCap;
    alloc.lodCount = 1;
    alloc.lodFirstIndex[0] = alloc.firstIndex;
    alloc.lodIndexCount[0] = alloc.indexCount;
    alloc.lodMeshInfoSlot[0] = meshInfoIdx;
    alloc.lodDistances[0] = 0.0f;
    alloc.lodDistances[1] = 28.0f;
    alloc.lodDistances[2] = 64.0f;
    alloc.signature = computeMeshSignature(bounded);
    alloc.hasSkinning = hasSkin;
    alloc.skinAttrOffset = skinOffset;
    alloc.bounds = bounded.bounds;
    alloc.sphere = bounded.sphere;

    gpu::GpuMeshInfo info{};
    info.sphereBounds = glm::vec4(bounded.sphere.center, bounded.sphere.radius);
    info.aabbMin = glm::vec4(bounded.bounds.min, 0.0f);
    info.aabbMax = glm::vec4(bounded.bounds.max, 0.0f);
    info.indexCount = alloc.indexCount;
    info.firstIndex = alloc.firstIndex;
    info.vertexOffset = alloc.vertexOffset;
    info.flags = hasSkin ? 1u : 0u;
    info.firstMeshlet = firstMeshlet;
    info.meshletCount = meshletCount;
    info.vertexCount = alloc.vertexCount;

    vertexCursor_ += vbReserveBytes;
    indexCursor_ += ibReserveBytes;
    vertexCount_ += vertCap;
    indexCount_ += idxCap;

    meshes_.push_back(alloc);
    meshNames_.push_back(mesh.name);
    meshInfos_.push_back(info);
    meshMap_[mesh.name] = meshInfoIdx;
    meshesDirty_ = true;

    // Automatic spatial vertex-clustering LOD generation for dense static meshes (> 1000 tris)
    const uint32_t baseTris = idxCount / 3;
    if (!isChunk && !hasSkin && baseTris > 1000) {
        static const uint32_t kGridRes[2] = {24u, 12u};
        static const float kMaxRatio[2] = {0.82f, 0.55f};
        for (int li = 0; li < 2; ++li) {
            std::vector<uint32_t> lodIdx;
            buildLodIndices(bounded, kGridRes[li], lodIdx);
            const uint32_t lodTris = static_cast<uint32_t>(lodIdx.size() / 3);
            const uint32_t prevTris = meshes_[meshInfoIdx].lodIndexCount[meshes_[meshInfoIdx].lodCount - 1] / 3;
            if (lodTris < 24 || lodTris >= static_cast<uint32_t>(prevTris * kMaxRatio[li])) continue;
            const VkDeviceSize lodBytes = static_cast<VkDeviceSize>(lodIdx.size()) * sizeof(uint32_t);
            if (indexCursor_ + lodBytes > kIndexBufferBytes || meshes_.size() >= kMaxStaticMeshes) break;

            vkutil::uploadBufferStaged(ctx, indexBuffer_, lodIdx.data(), lodBytes, indexCursor_);
            const uint32_t lodFirstIdx = indexCount_;
            const uint32_t lodCountIdx = static_cast<uint32_t>(lodIdx.size());
            const uint32_t lodSlot = static_cast<uint32_t>(meshes_.size());

            gpu::GpuMeshInfo lInfo = info;
            lInfo.firstIndex = lodFirstIdx;
            lInfo.indexCount = lodCountIdx;
            lInfo.firstMeshlet = 0;
            lInfo.meshletCount = 0;

            MeshAllocation lAlloc{};
            lAlloc.meshInfoIndex = lodSlot;
            lAlloc.indexCount = lodCountIdx;
            lAlloc.indexCapacity = lodCountIdx;
            lAlloc.firstIndex = lodFirstIdx;
            lAlloc.vertexOffset = alloc.vertexOffset;
            lAlloc.vertexCount = alloc.vertexCount;
            lAlloc.vertexCapacity = alloc.vertexCapacity;
            lAlloc.bounds = bounded.bounds;
            lAlloc.sphere = bounded.sphere;
            lAlloc.lodCount = 1;
            lAlloc.lodFirstIndex[0] = lodFirstIdx;
            lAlloc.lodIndexCount[0] = lodCountIdx;
            lAlloc.lodMeshInfoSlot[0] = lodSlot;

            indexCursor_ += lodBytes;
            indexCount_ += lodCountIdx;

            meshes_.push_back(lAlloc);
            meshNames_.push_back(mesh.name + "__lod" + std::to_string(meshes_[meshInfoIdx].lodCount));
            meshInfos_.push_back(lInfo);

            const uint32_t targetLod = meshes_[meshInfoIdx].lodCount++;
            meshes_[meshInfoIdx].lodFirstIndex[targetLod] = lodFirstIdx;
            meshes_[meshInfoIdx].lodIndexCount[targetLod] = lodCountIdx;
            meshes_[meshInfoIdx].lodMeshInfoSlot[targetLod] = lodSlot;
        }
        if (meshes_[meshInfoIdx].lodCount > 1) {
            HELIOS_INFO("LOD", "Generated {} LODs for '{}' ({} -> {} / {} tris)",
                        meshes_[meshInfoIdx].lodCount, mesh.name, baseTris,
                        meshes_[meshInfoIdx].lodIndexCount[1] / 3,
                        meshes_[meshInfoIdx].lodCount > 2 ? (meshes_[meshInfoIdx].lodIndexCount[2] / 3) : 0u);
        }
    }

    return meshInfoIdx + 1;
}

void MeshManager::updateMeshInPlaceOrRealloc(const VkContext& ctx, uint32_t meshInfoIdx, const MeshData& mesh, uint64_t newSig) {
    if (meshInfoIdx >= meshes_.size()) return;
    ctx.waitIdle();

    auto& alloc = meshes_[meshInfoIdx];
    auto& info = meshInfos_[meshInfoIdx];
    dirtyBlasMeshes_.push_back(meshInfoIdx);

    if (mesh.vertices.empty() || mesh.indices.empty()) {
        alloc.indexCount = 0;
        alloc.vertexCount = 0;
        alloc.meshletCount = 0;
        alloc.signature = newSig;
        info.indexCount = 0;
        info.vertexCount = 0;
        info.meshletCount = 0;
        meshesDirty_ = true;
        return;
    }

    MeshData bounded = mesh;
    if (!bounded.bounds.valid()) bounded.computeBounds();

    const uint32_t vertCount = static_cast<uint32_t>(bounded.vertices.size());
    const uint32_t idxCount = static_cast<uint32_t>(bounded.indices.size());
    const bool fitsInPlace = (vertCount <= alloc.vertexCapacity && idxCount <= alloc.indexCapacity);

    int32_t dstVertexOffset = alloc.vertexOffset;
    uint32_t dstFirstIndex = alloc.firstIndex;
    uint32_t dstVertCap = alloc.vertexCapacity;
    uint32_t dstIdxCap = alloc.indexCapacity;

    if (!fitsInPlace) {
        const uint32_t newVertCap = vertCount + std::max(vertCount / 4u, 256u);
        const uint32_t newIdxCap = idxCount + std::max(idxCount / 4u, 384u);
        const VkDeviceSize vbReserve = static_cast<VkDeviceSize>(newVertCap) * sizeof(gpu::Vertex);
        const VkDeviceSize ibReserve = static_cast<VkDeviceSize>(newIdxCap) * sizeof(uint32_t);
        if (vertexCursor_ + vbReserve > kStaticVertexBytes || indexCursor_ + ibReserve > kIndexBufferBytes) {
            // Caller will trigger compactAllMeshes if needed
            alloc.signature = 0;
            return;
        }
        dstVertexOffset = static_cast<int32_t>(vertexCount_);
        dstFirstIndex = indexCount_;
        dstVertCap = newVertCap;
        dstIdxCap = newIdxCap;
        vertexCursor_ += vbReserve;
        indexCursor_ += ibReserve;
        vertexCount_ += newVertCap;
        indexCount_ += newIdxCap;
    }

    std::vector<uint32_t> reorderedIndices;
    std::vector<gpu::GpuMeshlet> localMeshlets;
    buildMeshlets(bounded, meshInfoIdx, dstVertexOffset, dstFirstIndex, reorderedIndices, localMeshlets);

    vkutil::uploadBufferStaged(ctx, vertexBuffer_, bounded.vertices.data(),
                               static_cast<VkDeviceSize>(vertCount) * sizeof(gpu::Vertex),
                               static_cast<VkDeviceSize>(dstVertexOffset) * sizeof(gpu::Vertex));
    vkutil::uploadBufferStaged(ctx, indexBuffer_, reorderedIndices.data(),
                               static_cast<VkDeviceSize>(idxCount) * sizeof(uint32_t),
                               static_cast<VkDeviceSize>(dstFirstIndex) * sizeof(uint32_t));

    if (localMeshlets.size() <= alloc.meshletCapacity && alloc.firstMeshlet + alloc.meshletCapacity <= meshlets_.size()) {
        std::copy(localMeshlets.begin(), localMeshlets.end(), meshlets_.begin() + alloc.firstMeshlet);
        alloc.meshletCount = static_cast<uint32_t>(localMeshlets.size());
        meshletsDirty_ = true;
    } else if (meshlets_.size() + localMeshlets.size() <= gpu::kMaxMeshlets) {
        alloc.firstMeshlet = static_cast<uint32_t>(meshlets_.size());
        alloc.meshletCount = static_cast<uint32_t>(localMeshlets.size());
        alloc.meshletCapacity = alloc.meshletCount + 4u;
        if (alloc.firstMeshlet + alloc.meshletCapacity > gpu::kMaxMeshlets) alloc.meshletCapacity = alloc.meshletCount;
        meshlets_.insert(meshlets_.end(), localMeshlets.begin(), localMeshlets.end());
        if (alloc.meshletCapacity > alloc.meshletCount) {
            meshlets_.resize(alloc.firstMeshlet + alloc.meshletCapacity, gpu::GpuMeshlet{});
        }
        meshletsDirty_ = true;
    } else {
        alloc.meshletCount = 0; // safely disables meshlets only if SSBO maxed out
    }

    alloc.vertexOffset = dstVertexOffset;
    alloc.firstIndex = dstFirstIndex;
    alloc.vertexCount = vertCount;
    alloc.indexCount = idxCount;
    alloc.vertexCapacity = dstVertCap;
    alloc.indexCapacity = dstIdxCap;
    alloc.bounds = bounded.bounds;
    alloc.sphere = bounded.sphere;
    alloc.signature = newSig;

    info.sphereBounds = glm::vec4(bounded.sphere.center, bounded.sphere.radius);
    info.aabbMin = glm::vec4(bounded.bounds.min, 0.0f);
    info.aabbMax = glm::vec4(bounded.bounds.max, 0.0f);
    info.indexCount = alloc.indexCount;
    info.firstIndex = alloc.firstIndex;
    info.vertexOffset = alloc.vertexOffset;
    info.firstMeshlet = alloc.firstMeshlet;
    info.meshletCount = alloc.meshletCount;
    info.vertexCount = alloc.vertexCount;
    meshesDirty_ = true;
}

void MeshManager::compactAllMeshes(const VkContext& ctx, const AssetLibrary& assets) {
    ctx.waitIdle();
    HELIOS_INFO("Renderer", "Compacting static mega-buffer ({} meshes)...", assets.meshes.size());
    vertexCursor_ = 0;
    indexCursor_ = 0;
    vertexCount_ = 0;
    indexCount_ = 0;
    skinVertCursor_ = 0;
    meshes_.clear();
    meshNames_.clear();
    meshInfos_.clear();
    meshlets_.clear();
    meshMap_.clear();
    for (const auto& mesh : assets.meshes) {
        uploadMesh(ctx, mesh);
    }
    allBlasDirty_ = true;
    dirtyBlasMeshes_.clear();
    meshesDirty_ = true;
    meshletsDirty_ = true;
}

void MeshManager::setDynamicMeshInfo(uint32_t slotFrom0, const gpu::GpuMeshInfo& info) {
    if (slotFrom0 >= gpu::kMaxSkinnedEntities) return;
    const uint32_t gpuSlot = kMaxStaticMeshes + slotFrom0;
    meshInfoBuffer_.upload(&info, sizeof(gpu::GpuMeshInfo), static_cast<VkDeviceSize>(gpuSlot) * sizeof(gpu::GpuMeshInfo));
}

void MeshManager::syncAssetLibrary(const VkContext& ctx, const AssetLibrary& assets) {
    if (assets.version == syncedAssetVersion_ &&
        assets.textures.size() == syncedTexCount_ &&
        assets.materials.size() == syncedMatCount_ &&
        assets.meshes.size() == syncedMeshCount_) {
        return;
    }

    for (size_t i = 0; i < assets.textures.size(); ++i) {
        const auto& t = assets.textures[i];
        if (textureSlots_.find(t.name) == textureSlots_.end()) {
            uploadTexture(ctx, t);
        }
#ifdef HELIOS_RUNTIME_ONLY
        if (!t.pixels.empty() || !t.hdrPixels.empty()) {
            auto& mut = const_cast<TextureData&>(t);
            std::vector<uint8_t>().swap(mut.pixels);
            std::vector<float>().swap(mut.hdrPixels);
        }
#endif
    }
    for (size_t i = 0; i < assets.materials.size(); ++i) {
        registerMaterial(assets.materials[i]);
    }

    bool needCompact = (vertexCursor_ > (kStaticVertexBytes * 85ULL) / 100ULL) ||
                       (indexCursor_ > (kIndexBufferBytes * 85ULL) / 100ULL) ||
                       (meshlets_.size() > (gpu::kMaxMeshlets * 85ULL) / 100ULL);
    if (!needCompact) {
        for (size_t i = 0; i < assets.meshes.size(); ++i) {
            const auto& mesh = assets.meshes[i];
            auto it = meshMap_.find(mesh.name);
            if (it == meshMap_.end()) {
                if (!mesh.vertices.empty() && !mesh.indices.empty()) {
                    if (uploadMesh(ctx, mesh) == kInvalidHandle) {
                        needCompact = true;
                        break;
                    }
                }
            } else {
                const uint64_t newSig = computeMeshSignature(mesh);
                if (newSig != meshes_[it->second].signature) {
                    updateMeshInPlaceOrRealloc(ctx, it->second, mesh, newSig);
                    if (meshes_[it->second].signature == 0 && !mesh.vertices.empty()) {
                        needCompact = true;
                        break;
                    }
                }
            }
        }
    }
    if (needCompact) {
        compactAllMeshes(ctx, assets);
    }

    flushGpuBuffers(ctx);

    syncedAssetVersion_ = assets.version;
    syncedTexCount_ = assets.textures.size();
    syncedMatCount_ = assets.materials.size();
    syncedMeshCount_ = assets.meshes.size();
}

void MeshManager::flushGpuBuffers(const VkContext& ctx) {
    (void)ctx;
    if (materialsDirty_ && !materials_.empty()) {
        materialBuffer_.upload(materials_.data(), materials_.size() * sizeof(gpu::GpuMaterial));
        materialsDirty_ = false;
    }
    if (meshesDirty_ && !meshInfos_.empty()) {
        meshInfoBuffer_.upload(meshInfos_.data(), meshInfos_.size() * sizeof(gpu::GpuMeshInfo));
        meshesDirty_ = false;
    }
    if (meshletsDirty_ && !meshlets_.empty()) {
        meshletBuffer_.upload(meshlets_.data(), meshlets_.size() * sizeof(gpu::GpuMeshlet));
        meshletsDirty_ = false;
    }
}

int32_t MeshManager::findMeshIndex(const std::string& name) const {
    auto it = meshMap_.find(name);
    return (it != meshMap_.end()) ? static_cast<int32_t>(it->second) : -1;
}

int32_t MeshManager::findMaterialIndex(const std::string& name) const {
    auto it = materialMap_.find(name);
    return (it != materialMap_.end()) ? static_cast<int32_t>(it->second) : -1;
}

uint32_t MeshManager::findTextureSlot(const std::string& name, uint32_t fallbackSlot) const {
    if (name.empty()) return fallbackSlot;
    auto it = textureSlots_.find(name);
    return (it != textureSlots_.end()) ? it->second : fallbackSlot;
}

const MeshAllocation* MeshManager::getMeshAlloc(uint32_t idx) const {
    return (idx < meshes_.size()) ? &meshes_[idx] : nullptr;
}

bool MeshManager::loadGltf(const VkContext& ctx, const std::string& path, Registry& registry,
                           AssetLibrary& assets, EntityId parent) {
    namespace fs = std::filesystem;
    if (!fs::exists(path)) {
        HELIOS_ERROR("glTF", "File not found: '{}'", path);
        return false;
    }

    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    std::string err, warn;
    const std::string ext = fs::path(path).extension().string();
    bool ok = (ext == ".glb" || ext == ".GLB")
        ? loader.LoadBinaryFromFile(&model, &err, &warn, path)
        : loader.LoadASCIIFromFile(&model, &err, &warn, path);

    if (!warn.empty()) HELIOS_WARN("glTF", "{}: {}", path, warn);
    if (!ok) {
        HELIOS_ERROR("glTF", "Failed to load '{}': {}", path, err);
        return false;
    }

    const std::string stem = fs::path(path).stem().string();

    std::vector<std::string> imageNames(model.images.size());
    for (size_t i = 0; i < model.images.size(); ++i) {
        const auto& img = model.images[i];
        TextureData td;
        td.name = stem + "_tex_" + std::to_string(i);
        td.width = static_cast<uint32_t>(img.width);
        td.height = static_cast<uint32_t>(img.height);
        td.channels = static_cast<uint32_t>(img.component > 0 ? img.component : 4);
        td.srgb = false;
        td.pixels = img.image;
        imageNames[i] = td.name;
        assets.addTexture(std::move(td));
    }

    std::vector<std::string> matNames(model.materials.size());
    for (size_t i = 0; i < model.materials.size(); ++i) {
        const auto& gm = model.materials[i];
        MaterialDesc md;
        md.name = stem + "_mat_" + (gm.name.empty() ? std::to_string(i) : gm.name);
        const auto& pbr = gm.pbrMetallicRoughness;
        md.baseColor = glm::vec4(
            static_cast<float>(pbr.baseColorFactor[0]),
            static_cast<float>(pbr.baseColorFactor[1]),
            static_cast<float>(pbr.baseColorFactor[2]),
            static_cast<float>(pbr.baseColorFactor[3]));
        md.roughness = static_cast<float>(pbr.roughnessFactor);
        md.metallic = static_cast<float>(pbr.metallicFactor);
        md.emissiveColor = glm::vec3(
            static_cast<float>(gm.emissiveFactor[0]),
            static_cast<float>(gm.emissiveFactor[1]),
            static_cast<float>(gm.emissiveFactor[2]));
        float emissiveStrength = glm::length(md.emissiveColor) > 0.0f ? 1.0f : 0.0f;
        if (auto extIt = gm.extensions.find("KHR_materials_emissive_strength");
            extIt != gm.extensions.end() && extIt->second.IsObject() && extIt->second.Has("emissiveStrength")) {
            emissiveStrength = static_cast<float>(extIt->second.Get("emissiveStrength").GetNumberAsDouble());
        }
        md.emissiveIntensity = emissiveStrength;
        md.doubleSided = gm.doubleSided;
        md.alphaCutout = (gm.alphaMode == "MASK");
        md.alphaCutoff = static_cast<float>(gm.alphaCutoff);

        if (pbr.baseColorTexture.index >= 0 && pbr.baseColorTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[pbr.baseColorTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.albedoTexture = imageNames[src];
                if (auto* t = const_cast<TextureData*>(assets.findTexture(md.albedoTexture))) {
                    t->srgb = true;
                }
            }
        }
        if (gm.normalTexture.index >= 0 && gm.normalTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[gm.normalTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.normalTexture = imageNames[src];
            }
        }
        if (pbr.metallicRoughnessTexture.index >= 0 && pbr.metallicRoughnessTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[pbr.metallicRoughnessTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.ormTexture = imageNames[src];
            }
        } else if (gm.occlusionTexture.index >= 0 && gm.occlusionTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[gm.occlusionTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.ormTexture = imageNames[src];
            }
        }
        if (gm.emissiveTexture.index >= 0 && gm.emissiveTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[gm.emissiveTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.emissiveTexture = imageNames[src];
                if (auto* t = const_cast<TextureData*>(assets.findTexture(md.emissiveTexture))) {
                    t->srgb = true;
                }
            }
        }
        matNames[i] = md.name;
        assets.addMaterial(std::move(md));
    }

    std::vector<std::vector<std::pair<std::string, std::string>>> meshPrims(model.meshes.size());
    for (size_t mi = 0; mi < model.meshes.size(); ++mi) {
        const auto& m = model.meshes[mi];
        for (size_t pi = 0; pi < m.primitives.size(); ++pi) {
            const auto& prim = m.primitives[pi];
            if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1) continue;
            auto posIt = prim.attributes.find("POSITION");
            if (posIt == prim.attributes.end()) continue;

            const auto& posAcc = model.accessors[posIt->second];
            const auto& posView = model.bufferViews[posAcc.bufferView];
            const uint8_t* posBase = model.buffers[posView.buffer].data.data() + posView.byteOffset + posAcc.byteOffset;
            const size_t posStride = posAcc.ByteStride(posView) ? static_cast<size_t>(posAcc.ByteStride(posView)) : 12;

            const uint8_t* nrmBase = nullptr; size_t nrmStride = 12;
            if (auto it = prim.attributes.find("NORMAL"); it != prim.attributes.end()) {
                const auto& a = model.accessors[it->second];
                const auto& v = model.bufferViews[a.bufferView];
                nrmBase = model.buffers[v.buffer].data.data() + v.byteOffset + a.byteOffset;
                nrmStride = a.ByteStride(v) ? static_cast<size_t>(a.ByteStride(v)) : 12;
            }
            const uint8_t* uvBase = nullptr; size_t uvStride = 8;
            if (auto it = prim.attributes.find("TEXCOORD_0"); it != prim.attributes.end()) {
                const auto& a = model.accessors[it->second];
                const auto& v = model.bufferViews[a.bufferView];
                uvBase = model.buffers[v.buffer].data.data() + v.byteOffset + a.byteOffset;
                uvStride = a.ByteStride(v) ? static_cast<size_t>(a.ByteStride(v)) : 8;
            }
            const uint8_t* tanBase = nullptr; size_t tanStride = 16;
            if (auto it = prim.attributes.find("TANGENT"); it != prim.attributes.end()) {
                const auto& a = model.accessors[it->second];
                const auto& v = model.bufferViews[a.bufferView];
                tanBase = model.buffers[v.buffer].data.data() + v.byteOffset + a.byteOffset;
                tanStride = a.ByteStride(v) ? static_cast<size_t>(a.ByteStride(v)) : 16;
            }

            MeshData md;
            md.name = stem + "_mesh_" + std::to_string(mi) + "_" + std::to_string(pi);
            md.vertices.resize(posAcc.count);
            for (size_t vi = 0; vi < posAcc.count; ++vi) {
                Vertex vert{};
                std::memcpy(&vert.pos, posBase + vi * posStride, 12);
                if (nrmBase) std::memcpy(&vert.normal, nrmBase + vi * nrmStride, 12);
                if (uvBase) std::memcpy(&vert.uv, uvBase + vi * uvStride, 8);
                if (tanBase) std::memcpy(&vert.tangent, tanBase + vi * tanStride, 16);
                md.vertices[vi] = vert;
            }

            // Optional glTF skin weights/joints
            auto jIt = prim.attributes.find("JOINTS_0");
            auto wIt = prim.attributes.find("WEIGHTS_0");
            if (jIt != prim.attributes.end() && wIt != prim.attributes.end()) {
                const auto& ja = model.accessors[jIt->second];
                const auto& jv = model.bufferViews[ja.bufferView];
                const uint8_t* jBase = model.buffers[jv.buffer].data.data() + jv.byteOffset + ja.byteOffset;
                const size_t jCompSz = (ja.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) ? 2 : 1;
                const size_t jStride = ja.ByteStride(jv) ? static_cast<size_t>(ja.ByteStride(jv)) : (jCompSz * 4);

                const auto& wa = model.accessors[wIt->second];
                const auto& wv = model.bufferViews[wa.bufferView];
                const uint8_t* wBase = model.buffers[wv.buffer].data.data() + wv.byteOffset + wa.byteOffset;
                const size_t wStride = wa.ByteStride(wv) ? static_cast<size_t>(wa.ByteStride(wv)) : 16;

                md.skinVertices.resize(posAcc.count);
                for (size_t vi = 0; vi < posAcc.count; ++vi) {
                    SkinVertex sv{};
                    for (int k = 0; k < 4; ++k) {
                        if (jCompSz == 2) {
                            uint16_t j = 0;
                            std::memcpy(&j, jBase + vi * jStride + k * 2, 2);
                            sv.joints[k] = j;
                        } else {
                            sv.joints[k] = jBase[vi * jStride + k];
                        }
                    }
                    std::memcpy(&sv.weights, wBase + vi * wStride, 16);
                    md.skinVertices[vi] = sv;
                }
            }

            if (prim.indices >= 0) {
                const auto& idxAcc = model.accessors[prim.indices];
                const auto& idxView = model.bufferViews[idxAcc.bufferView];
                const uint8_t* idxBase = model.buffers[idxView.buffer].data.data() + idxView.byteOffset + idxAcc.byteOffset;
                md.indices.resize(idxAcc.count);
                for (size_t ii = 0; ii < idxAcc.count; ++ii) {
                    if (idxAcc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) {
                        uint32_t v = 0; std::memcpy(&v, idxBase + ii * 4, 4); md.indices[ii] = v;
                    } else if (idxAcc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
                        uint16_t v = 0; std::memcpy(&v, idxBase + ii * 2, 2); md.indices[ii] = v;
                    } else if (idxAcc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE) {
                        md.indices[ii] = idxBase[ii];
                    }
                }
            } else {
                md.indices.resize(posAcc.count);
                for (size_t ii = 0; ii < posAcc.count; ++ii) md.indices[ii] = static_cast<uint32_t>(ii);
            }

            // Smooth face-normal synthesis when NORMAL attribute is absent
            if (!nrmBase && md.indices.size() >= 3) {
                for (size_t ii = 0; ii + 2 < md.indices.size(); ii += 3) {
                    const uint32_t i0 = md.indices[ii];
                    const uint32_t i1 = md.indices[ii + 1];
                    const uint32_t i2 = md.indices[ii + 2];
                    if (i0 >= md.vertices.size() || i1 >= md.vertices.size() || i2 >= md.vertices.size()) continue;
                    const glm::vec3 fn = glm::cross(md.vertices[i1].pos - md.vertices[i0].pos,
                                                    md.vertices[i2].pos - md.vertices[i0].pos);
                    md.vertices[i0].normal += fn;
                    md.vertices[i1].normal += fn;
                    md.vertices[i2].normal += fn;
                }
            }
            for (auto& vert : md.vertices) {
                const float nlen = glm::length(vert.normal);
                vert.normal = (std::isfinite(nlen) && nlen > 1e-6f) ? (vert.normal / nlen) : glm::vec3(0.0f, 1.0f, 0.0f);
            }

            // UV-aligned tangent synthesis when TANGENT attribute is absent
            if (!tanBase) {
                std::vector<glm::vec3> tanAccum(md.vertices.size(), glm::vec3(0.0f));
                for (size_t ii = 0; ii + 2 < md.indices.size(); ii += 3) {
                    const uint32_t i0 = md.indices[ii];
                    const uint32_t i1 = md.indices[ii + 1];
                    const uint32_t i2 = md.indices[ii + 2];
                    if (i0 >= md.vertices.size() || i1 >= md.vertices.size() || i2 >= md.vertices.size()) continue;
                    const glm::vec3 e1 = md.vertices[i1].pos - md.vertices[i0].pos;
                    const glm::vec3 e2 = md.vertices[i2].pos - md.vertices[i0].pos;
                    const glm::vec2 duv1 = md.vertices[i1].uv - md.vertices[i0].uv;
                    const glm::vec2 duv2 = md.vertices[i2].uv - md.vertices[i0].uv;
                    const float det = duv1.x * duv2.y - duv2.x * duv1.y;
                    if (std::abs(det) > 1e-7f) {
                        const float invDet = 1.0f / det;
                        const glm::vec3 t = (e1 * duv2.y - e2 * duv1.y) * invDet;
                        if (std::isfinite(t.x) && std::isfinite(t.y) && std::isfinite(t.z)) {
                            tanAccum[i0] += t;
                            tanAccum[i1] += t;
                            tanAccum[i2] += t;
                        }
                    }
                }
                for (size_t vi = 0; vi < md.vertices.size(); ++vi) {
                    const glm::vec3& n = md.vertices[vi].normal;
                    glm::vec3 t = tanAccum[vi] - n * glm::dot(n, tanAccum[vi]);
                    const float tlen = glm::length(t);
                    if (std::isfinite(tlen) && tlen > 1e-6f) {
                        md.vertices[vi].tangent = glm::vec4(t / tlen, 1.0f);
                    } else {
                        const glm::vec3 ref = (std::abs(n.y) < 0.99f) ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
                        md.vertices[vi].tangent = glm::vec4(glm::normalize(glm::cross(ref, n)), 1.0f);
                    }
                }
            }

            md.computeBounds();
            std::string matName = (prim.material >= 0 && prim.material < static_cast<int>(matNames.size()))
                ? matNames[prim.material] : "default";
            md.materialName = matName;
            assets.addMesh(std::move(md));
            meshPrims[mi].emplace_back(stem + "_mesh_" + std::to_string(mi) + "_" + std::to_string(pi), matName);
        }
    }

    syncAssetLibrary(ctx, assets);

    auto spawnNode = [&](auto&& self, int nodeIdx, EntityId parentId) -> void {
        const auto& node = model.nodes[nodeIdx];
        EntityId ent = registry.createEntity(node.name.empty() ? (stem + "_node_" + std::to_string(nodeIdx)) : node.name);
        auto& tc = registry.add<TransformComponent>(ent);
        if (node.matrix.size() == 16) {
            glm::mat4 m(1.0f);
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    m[c][r] = static_cast<float>(node.matrix[static_cast<size_t>(c * 4 + r)]);
                }
            }
            glm::vec3 scale(1.0f), pos(0.0f), skew(0.0f);
            glm::vec4 persp(0.0f);
            glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
            if (glm::decompose(m, scale, rot, pos, skew, persp)) {
                tc.position = pos;
                tc.rotation = glm::normalize(rot);
                tc.scale = scale;
            }
        } else {
            if (node.translation.size() == 3) {
                tc.position = glm::vec3(node.translation[0], node.translation[1], node.translation[2]);
            }
            if (node.rotation.size() == 4) {
                tc.rotation = glm::normalize(glm::quat(
                    static_cast<float>(node.rotation[3]),
                    static_cast<float>(node.rotation[0]),
                    static_cast<float>(node.rotation[1]),
                    static_cast<float>(node.rotation[2])));
            }
            if (node.scale.size() == 3) {
                tc.scale = glm::vec3(node.scale[0], node.scale[1], node.scale[2]);
            }
        }
        if (parentId != kInvalidEntity) {
            registry.setParent(ent, parentId);
        }
        if (node.mesh >= 0 && node.mesh < static_cast<int>(meshPrims.size())) {
            const auto& prims = meshPrims[node.mesh];
            auto attachAutoCollision = [&](EntityId targetEnt, const std::string& meshName) {
                const MeshData* md = assets.findMesh(meshName);
                if (!md || !md->bounds.valid()) return;
                if (!registry.has<RigidBodyComponent>(targetEnt)) {
                    auto& rb = registry.add<RigidBodyComponent>(targetEnt);
                    rb.type = RigidBodyType::Static;
                }
                if (!registry.has<ColliderComponent>(targetEnt)) {
                    auto& col = registry.add<ColliderComponent>(targetEnt);
                    const uint32_t triCount = static_cast<uint32_t>(md->indices.size() / 3);
                    if (triCount > 0 && triCount <= 8000 && !md->vertices.empty()) {
                        col.type = ColliderType::Mesh;
                        col.halfExtents = glm::max(md->bounds.extents(), glm::vec3(0.05f));
                        col.offset = md->bounds.center();
                    } else {
                        col.type = ColliderType::Box;
                        col.halfExtents = glm::max(md->bounds.extents(), glm::vec3(0.05f));
                        col.offset = md->bounds.center();
                    }
                }
            };
            if (prims.size() == 1) {
                auto& mr = registry.add<MeshRendererComponent>(ent);
                mr.meshName = prims[0].first;
                mr.materialName = prims[0].second;
                attachAutoCollision(ent, mr.meshName);
            } else {
                for (size_t pi = 0; pi < prims.size(); ++pi) {
                    EntityId child = registry.createEntity(registry.getName(ent) + "_p" + std::to_string(pi));
                    registry.add<TransformComponent>(child);
                    registry.setParent(child, ent);
                    auto& mr = registry.add<MeshRendererComponent>(child);
                    mr.meshName = prims[pi].first;
                    mr.materialName = prims[pi].second;
                    attachAutoCollision(child, mr.meshName);
                }
            }
        }
        for (int childIdx : node.children) {
            self(self, childIdx, ent);
        }
    };

    EntityId root = registry.createEntity(stem);
    registry.add<TransformComponent>(root);
    if (parent != kInvalidEntity) registry.setParent(root, parent);

    const int sceneIdx = (model.defaultScene >= 0) ? model.defaultScene : 0;
    if (sceneIdx < static_cast<int>(model.scenes.size())) {
        for (int rootNode : model.scenes[sceneIdx].nodes) {
            spawnNode(spawnNode, rootNode, root);
        }
    }
    registry.updateHierarchy();
    HELIOS_INFO("glTF", "Loaded '{}' ({} meshes, {} materials)", path, model.meshes.size(), model.materials.size());
    return true;
}

bool loadGltfIntoAssetLibrary(const std::string& path, AssetLibrary& assets) {
    namespace fs = std::filesystem;
    if (!fs::exists(path)) {
        HELIOS_ERROR("glTF", "File not found: '{}'", path);
        return false;
    }

    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    std::string err, warn;
    const std::string ext = fs::path(path).extension().string();
    bool ok = (ext == ".glb" || ext == ".GLB")
        ? loader.LoadBinaryFromFile(&model, &err, &warn, path)
        : loader.LoadASCIIFromFile(&model, &err, &warn, path);

    if (!warn.empty()) HELIOS_WARN("glTF", "{}: {}", path, warn);
    if (!ok) {
        HELIOS_ERROR("glTF", "Failed to preload '{}': {}", path, err);
        return false;
    }

    const std::string stem = fs::path(path).stem().string();

    std::vector<std::string> imageNames(model.images.size());
    for (size_t i = 0; i < model.images.size(); ++i) {
        const auto& img = model.images[i];
        TextureData td;
        td.name = stem + "_tex_" + std::to_string(i);
        td.width = static_cast<uint32_t>(img.width);
        td.height = static_cast<uint32_t>(img.height);
        td.channels = static_cast<uint32_t>(img.component > 0 ? img.component : 4);
        td.srgb = false;
        td.pixels = img.image;
        imageNames[i] = td.name;
        assets.addTexture(std::move(td));
    }

    std::vector<std::string> matNames(model.materials.size());
    for (size_t i = 0; i < model.materials.size(); ++i) {
        const auto& gm = model.materials[i];
        MaterialDesc md;
        md.name = stem + "_mat_" + (gm.name.empty() ? std::to_string(i) : gm.name);
        const auto& pbr = gm.pbrMetallicRoughness;
        md.baseColor = glm::vec4(
            static_cast<float>(pbr.baseColorFactor[0]),
            static_cast<float>(pbr.baseColorFactor[1]),
            static_cast<float>(pbr.baseColorFactor[2]),
            static_cast<float>(pbr.baseColorFactor[3]));
        md.roughness = static_cast<float>(pbr.roughnessFactor);
        md.metallic = static_cast<float>(pbr.metallicFactor);
        md.emissiveColor = glm::vec3(
            static_cast<float>(gm.emissiveFactor[0]),
            static_cast<float>(gm.emissiveFactor[1]),
            static_cast<float>(gm.emissiveFactor[2]));
        float emissiveStrength = glm::length(md.emissiveColor) > 0.0f ? 1.0f : 0.0f;
        if (auto extIt = gm.extensions.find("KHR_materials_emissive_strength"); extIt != gm.extensions.end() && extIt->second.IsObject()) {
            if (extIt->second.Has("emissiveStrength")) {
                emissiveStrength = static_cast<float>(extIt->second.Get("emissiveStrength").GetNumberAsDouble());
            }
        }
        md.emissiveIntensity = emissiveStrength;
        md.doubleSided = gm.doubleSided;
        md.alphaCutout = (gm.alphaMode == "MASK");
        md.alphaCutoff = static_cast<float>(gm.alphaCutoff);

        if (pbr.baseColorTexture.index >= 0 && pbr.baseColorTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[pbr.baseColorTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.albedoTexture = imageNames[src];
                if (auto* t = const_cast<TextureData*>(assets.findTexture(md.albedoTexture))) t->srgb = true;
            }
        }
        if (gm.normalTexture.index >= 0 && gm.normalTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[gm.normalTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.normalTexture = imageNames[src];
            }
        }
        if (pbr.metallicRoughnessTexture.index >= 0 && pbr.metallicRoughnessTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[pbr.metallicRoughnessTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.ormTexture = imageNames[src];
            }
        }
        if (gm.emissiveTexture.index >= 0 && gm.emissiveTexture.index < static_cast<int>(model.textures.size())) {
            int src = model.textures[gm.emissiveTexture.index].source;
            if (src >= 0 && src < static_cast<int>(imageNames.size())) {
                md.emissiveTexture = imageNames[src];
                if (auto* t = const_cast<TextureData*>(assets.findTexture(md.emissiveTexture))) t->srgb = true;
            }
        }
        matNames[i] = md.name;
        assets.addMaterial(std::move(md));
    }

    uint32_t addedMeshes = 0;
    for (size_t mi = 0; mi < model.meshes.size(); ++mi) {
        const auto& m = model.meshes[mi];
        const std::string baseName = m.name.empty() ? (stem + "_mesh_" + std::to_string(mi)) : m.name;
        for (size_t pi = 0; pi < m.primitives.size(); ++pi) {
            const auto& prim = m.primitives[pi];
            if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1) continue;
            auto posIt = prim.attributes.find("POSITION");
            if (posIt == prim.attributes.end()) continue;

            const auto& posAcc = model.accessors[posIt->second];
            const auto& posView = model.bufferViews[posAcc.bufferView];
            const uint8_t* posBase = model.buffers[posView.buffer].data.data() + posView.byteOffset + posAcc.byteOffset;
            const size_t posStride = posAcc.ByteStride(posView) ? static_cast<size_t>(posAcc.ByteStride(posView)) : 12;

            const uint8_t* nrmBase = nullptr; size_t nrmStride = 12;
            if (auto it = prim.attributes.find("NORMAL"); it != prim.attributes.end()) {
                const auto& a = model.accessors[it->second];
                const auto& v = model.bufferViews[a.bufferView];
                nrmBase = model.buffers[v.buffer].data.data() + v.byteOffset + a.byteOffset;
                nrmStride = a.ByteStride(v) ? static_cast<size_t>(a.ByteStride(v)) : 12;
            }
            const uint8_t* uvBase = nullptr; size_t uvStride = 8;
            if (auto it = prim.attributes.find("TEXCOORD_0"); it != prim.attributes.end()) {
                const auto& a = model.accessors[it->second];
                const auto& v = model.bufferViews[a.bufferView];
                uvBase = model.buffers[v.buffer].data.data() + v.byteOffset + a.byteOffset;
                uvStride = a.ByteStride(v) ? static_cast<size_t>(a.ByteStride(v)) : 8;
            }
            const uint8_t* tanBase = nullptr; size_t tanStride = 16;
            if (auto it = prim.attributes.find("TANGENT"); it != prim.attributes.end()) {
                const auto& a = model.accessors[it->second];
                const auto& v = model.bufferViews[a.bufferView];
                tanBase = model.buffers[v.buffer].data.data() + v.byteOffset + a.byteOffset;
                tanStride = a.ByteStride(v) ? static_cast<size_t>(a.ByteStride(v)) : 16;
            }

            MeshData md;
            md.name = (m.primitives.size() == 1) ? baseName : (baseName + "_" + std::to_string(pi));
            md.vertices.resize(posAcc.count);
            for (size_t vi = 0; vi < posAcc.count; ++vi) {
                Vertex vert{};
                std::memcpy(&vert.pos, posBase + vi * posStride, 12);
                if (nrmBase) std::memcpy(&vert.normal, nrmBase + vi * nrmStride, 12);
                else vert.normal = glm::vec3(0.0f, 1.0f, 0.0f);
                if (uvBase) std::memcpy(&vert.uv, uvBase + vi * uvStride, 8);
                if (tanBase) {
                    std::memcpy(&vert.tangent, tanBase + vi * tanStride, 16);
                } else {
                    const glm::vec3 n = glm::length(vert.normal) > 1e-6f ? glm::normalize(vert.normal) : glm::vec3(0.0f, 1.0f, 0.0f);
                    vert.normal = n;
                    const glm::vec3 ref = (std::abs(n.y) < 0.99f) ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
                    vert.tangent = glm::vec4(glm::normalize(glm::cross(ref, n)), 1.0f);
                }
                md.vertices[vi] = vert;
            }

            if (prim.indices >= 0) {
                const auto& idxAcc = model.accessors[prim.indices];
                const auto& idxView = model.bufferViews[idxAcc.bufferView];
                const uint8_t* idxBase = model.buffers[idxView.buffer].data.data() + idxView.byteOffset + idxAcc.byteOffset;
                md.indices.resize(idxAcc.count);
                for (size_t ii = 0; ii < idxAcc.count; ++ii) {
                    if (idxAcc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) {
                        uint32_t v = 0; std::memcpy(&v, idxBase + ii * 4, 4); md.indices[ii] = v;
                    } else if (idxAcc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
                        uint16_t v = 0; std::memcpy(&v, idxBase + ii * 2, 2); md.indices[ii] = v;
                    } else if (idxAcc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE) {
                        md.indices[ii] = idxBase[ii];
                    }
                }
            } else {
                md.indices.resize(posAcc.count);
                for (size_t ii = 0; ii < posAcc.count; ++ii) md.indices[ii] = static_cast<uint32_t>(ii);
            }

            // Smooth face-normal synthesis when NORMAL attribute is absent
            if (!nrmBase && md.indices.size() >= 3) {
                for (size_t ii = 0; ii + 2 < md.indices.size(); ii += 3) {
                    const uint32_t i0 = md.indices[ii];
                    const uint32_t i1 = md.indices[ii + 1];
                    const uint32_t i2 = md.indices[ii + 2];
                    if (i0 >= md.vertices.size() || i1 >= md.vertices.size() || i2 >= md.vertices.size()) continue;
                    const glm::vec3 fn = glm::cross(md.vertices[i1].pos - md.vertices[i0].pos,
                                                    md.vertices[i2].pos - md.vertices[i0].pos);
                    md.vertices[i0].normal += fn;
                    md.vertices[i1].normal += fn;
                    md.vertices[i2].normal += fn;
                }
            }
            for (auto& vert : md.vertices) {
                const float nlen = glm::length(vert.normal);
                vert.normal = (std::isfinite(nlen) && nlen > 1e-6f) ? (vert.normal / nlen) : glm::vec3(0.0f, 1.0f, 0.0f);
            }

            // UV-aligned tangent synthesis when TANGENT attribute is absent
            if (!tanBase) {
                std::vector<glm::vec3> tanAccum(md.vertices.size(), glm::vec3(0.0f));
                for (size_t ii = 0; ii + 2 < md.indices.size(); ii += 3) {
                    const uint32_t i0 = md.indices[ii];
                    const uint32_t i1 = md.indices[ii + 1];
                    const uint32_t i2 = md.indices[ii + 2];
                    if (i0 >= md.vertices.size() || i1 >= md.vertices.size() || i2 >= md.vertices.size()) continue;
                    const glm::vec3 e1 = md.vertices[i1].pos - md.vertices[i0].pos;
                    const glm::vec3 e2 = md.vertices[i2].pos - md.vertices[i0].pos;
                    const glm::vec2 duv1 = md.vertices[i1].uv - md.vertices[i0].uv;
                    const glm::vec2 duv2 = md.vertices[i2].uv - md.vertices[i0].uv;
                    const float det = duv1.x * duv2.y - duv2.x * duv1.y;
                    if (std::abs(det) > 1e-7f) {
                        const float invDet = 1.0f / det;
                        const glm::vec3 t = (e1 * duv2.y - e2 * duv1.y) * invDet;
                        if (std::isfinite(t.x) && std::isfinite(t.y) && std::isfinite(t.z)) {
                            tanAccum[i0] += t;
                            tanAccum[i1] += t;
                            tanAccum[i2] += t;
                        }
                    }
                }
                for (size_t vi = 0; vi < md.vertices.size(); ++vi) {
                    const glm::vec3& n = md.vertices[vi].normal;
                    glm::vec3 t = tanAccum[vi] - n * glm::dot(n, tanAccum[vi]);
                    const float tlen = glm::length(t);
                    if (std::isfinite(tlen) && tlen > 1e-6f) {
                        md.vertices[vi].tangent = glm::vec4(t / tlen, 1.0f);
                    } else {
                        const glm::vec3 ref = (std::abs(n.y) < 0.99f) ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
                        md.vertices[vi].tangent = glm::vec4(glm::normalize(glm::cross(ref, n)), 1.0f);
                    }
                }
            }

            md.computeBounds();
            if (prim.material >= 0 && prim.material < static_cast<int>(matNames.size())) {
                md.materialName = matNames[prim.material];
            }
            assets.addMesh(std::move(md));
            ++addedMeshes;
        }
    }

    HELIOS_INFO("glTF", "Preloaded '{}' into AssetLibrary ({} meshes, {} materials, {} textures)",
                path, addedMeshes, model.materials.size(), model.images.size());
    return true;
}

} // namespace helios

#include "renderer/ibl_baker.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <cmath>

namespace helios {

bool IblBaker::init(const VkContext& ctx) {
    const VkImageUsageFlags cubeUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!skyCube_.create(ctx, gpu::kSkyCubeSize, gpu::kSkyCubeSize, VK_FORMAT_R16G16B16A16_SFLOAT,
            cubeUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 6, true, "IBL_SkyCube")) {
        return false;
    }
    if (!irradianceCube_.create(ctx, gpu::kIrradianceSize, gpu::kIrradianceSize, VK_FORMAT_R16G16B16A16_SFLOAT,
            cubeUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 6, true, "IBL_Irradiance")) {
        return false;
    }
    if (!prefilterCube_.create(ctx, gpu::kPrefilterSize, gpu::kPrefilterSize, VK_FORMAT_R16G16B16A16_SFLOAT,
            cubeUsage, VK_IMAGE_ASPECT_COLOR_BIT, gpu::kPrefilterMipLevels, 6, true, "IBL_Prefilter")) {
        return false;
    }
    if (!brdfLut_.create(ctx, gpu::kBrdfLutSize, gpu::kBrdfLutSize, VK_FORMAT_R16G16_SFLOAT,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "IBL_BrdfLUT")) {
        return false;
    }

    skyCubeArrayView_ = skyCube_.createView(ctx, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 0, 1, 0, 6);
    irradianceArrayView_ = irradianceCube_.createView(ctx, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 0, 1, 0, 6);
    for (uint32_t m = 0; m < gpu::kPrefilterMipLevels; ++m) {
        prefilterMipArrayViews_[m] = prefilterCube_.createView(ctx, VK_IMAGE_VIEW_TYPE_2D_ARRAY, m, 1, 0, 6);
    }

    cubeSampler_ = vkutil::createSampler(ctx.device(), VK_FILTER_LINEAR,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1.0f, gpu::kPrefilterMipLevels, VK_SAMPLER_MIPMAP_MODE_LINEAR);
    lutSampler_ = vkutil::createSampler(ctx.device(), VK_FILTER_LINEAR,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1.0f, 1, VK_SAMPLER_MIPMAP_MODE_NEAREST);

    if (!createDescriptors(ctx)) {
        return false;
    }
    return createPipelines(ctx);
}

bool IblBaker::createDescriptors(const VkContext& ctx) {
    VkDescriptorSetLayoutBinding writeB0{};
    writeB0.binding = 0;
    writeB0.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writeB0.descriptorCount = 1;
    writeB0.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    writeOnlyLayout_ = vkutil::createSetLayout(ctx.device(), {writeB0});

    VkDescriptorSetLayoutBinding convB[2]{};
    convB[0].binding = 0;
    convB[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    convB[0].descriptorCount = 1;
    convB[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    convB[1].binding = 1;
    convB[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    convB[1].descriptorCount = 1;
    convB[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    convLayout_ = vkutil::createSetLayout(ctx.device(), {convB[0], convB[1]});

    VkPushConstantRange pc{};
    pc.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pc.offset = 0;
    pc.size = sizeof(gpu::IblPushConstants);

    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &writeOnlyLayout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pc;
    vkCreatePipelineLayout(ctx.device(), &plci, nullptr, &writeOnlyPipeLayout_);

    plci.pSetLayouts = &convLayout_;
    vkCreatePipelineLayout(ctx.device(), &plci, nullptr, &convPipeLayout_);

    const uint32_t totalSets = 2 + 1 + gpu::kPrefilterMipLevels;
    VkDescriptorPoolSize sizes[2]{};
    sizes[0] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, totalSets};
    sizes[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 + gpu::kPrefilterMipLevels};

    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = totalSets;
    pci.poolSizeCount = 2;
    pci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(ctx.device(), &pci, nullptr, &descPool_) != VK_SUCCESS) {
        return false;
    }

    auto allocSet = [&](VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descPool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet s = VK_NULL_HANDLE;
        vkAllocateDescriptorSets(ctx.device(), &ai, &s);
        return s;
    };

    skySet_ = allocSet(writeOnlyLayout_);
    brdfSet_ = allocSet(writeOnlyLayout_);
    irrSet_ = allocSet(convLayout_);
    for (uint32_t m = 0; m < gpu::kPrefilterMipLevels; ++m) {
        prefilterSets_[m] = allocSet(convLayout_);
    }

    auto writeStorage = [&](VkDescriptorSet dst, uint32_t binding, VkImageView view) {
        VkDescriptorImageInfo dii{};
        dii.imageView = view;
        dii.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = dst;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        w.pImageInfo = &dii;
        vkUpdateDescriptorSets(ctx.device(), 1, &w, 0, nullptr);
    };
    auto writeSampler = [&](VkDescriptorSet dst, uint32_t binding, VkImageView view, VkSampler smp) {
        VkDescriptorImageInfo dii{};
        dii.sampler = smp;
        dii.imageView = view;
        dii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = dst;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &dii;
        vkUpdateDescriptorSets(ctx.device(), 1, &w, 0, nullptr);
    };

    writeStorage(skySet_, 0, skyCubeArrayView_);
    writeStorage(brdfSet_, 0, brdfLut_.view);
    writeSampler(irrSet_, 0, skyCube_.view, cubeSampler_);
    writeStorage(irrSet_, 1, irradianceArrayView_);
    for (uint32_t m = 0; m < gpu::kPrefilterMipLevels; ++m) {
        writeSampler(prefilterSets_[m], 0, skyCube_.view, cubeSampler_);
        writeStorage(prefilterSets_[m], 1, prefilterMipArrayViews_[m]);
    }
    return true;
}

bool IblBaker::createPipelines(const VkContext& ctx) {
    destroyPipelines(ctx);
    skyPipe_ = vkutil::createComputePipeline(ctx.device(), writeOnlyPipeLayout_, "ibl/sky_cube.comp");
    brdfPipe_ = vkutil::createComputePipeline(ctx.device(), writeOnlyPipeLayout_, "ibl/brdf_lut.comp");
    irrPipe_ = vkutil::createComputePipeline(ctx.device(), convPipeLayout_, "ibl/irradiance.comp");
    prefilterPipe_ = vkutil::createComputePipeline(ctx.device(), convPipeLayout_, "ibl/prefilter.comp");
    return skyPipe_ && brdfPipe_ && irrPipe_ && prefilterPipe_;
}

void IblBaker::destroyPipelines(const VkContext& ctx) {
    if (ctx.device() == VK_NULL_HANDLE) return;
    if (skyPipe_) { vkDestroyPipeline(ctx.device(), skyPipe_, nullptr); skyPipe_ = VK_NULL_HANDLE; }
    if (brdfPipe_) { vkDestroyPipeline(ctx.device(), brdfPipe_, nullptr); brdfPipe_ = VK_NULL_HANDLE; }
    if (irrPipe_) { vkDestroyPipeline(ctx.device(), irrPipe_, nullptr); irrPipe_ = VK_NULL_HANDLE; }
    if (prefilterPipe_) { vkDestroyPipeline(ctx.device(), prefilterPipe_, nullptr); prefilterPipe_ = VK_NULL_HANDLE; }
}

void IblBaker::shutdown(const VkContext& ctx) {
    destroyPipelines(ctx);
    if (ctx.device() != VK_NULL_HANDLE) {
        if (descPool_) { vkDestroyDescriptorPool(ctx.device(), descPool_, nullptr); descPool_ = VK_NULL_HANDLE; }
        if (writeOnlyPipeLayout_) { vkDestroyPipelineLayout(ctx.device(), writeOnlyPipeLayout_, nullptr); writeOnlyPipeLayout_ = VK_NULL_HANDLE; }
        if (convPipeLayout_) { vkDestroyPipelineLayout(ctx.device(), convPipeLayout_, nullptr); convPipeLayout_ = VK_NULL_HANDLE; }
        if (writeOnlyLayout_) { vkDestroyDescriptorSetLayout(ctx.device(), writeOnlyLayout_, nullptr); writeOnlyLayout_ = VK_NULL_HANDLE; }
        if (convLayout_) { vkDestroyDescriptorSetLayout(ctx.device(), convLayout_, nullptr); convLayout_ = VK_NULL_HANDLE; }
        if (cubeSampler_) { vkDestroySampler(ctx.device(), cubeSampler_, nullptr); cubeSampler_ = VK_NULL_HANDLE; }
        if (lutSampler_) { vkDestroySampler(ctx.device(), lutSampler_, nullptr); lutSampler_ = VK_NULL_HANDLE; }
        if (skyCubeArrayView_) { vkDestroyImageView(ctx.device(), skyCubeArrayView_, nullptr); skyCubeArrayView_ = VK_NULL_HANDLE; }
        if (irradianceArrayView_) { vkDestroyImageView(ctx.device(), irradianceArrayView_, nullptr); irradianceArrayView_ = VK_NULL_HANDLE; }
        for (auto& iv : prefilterMipArrayViews_) {
            if (iv) { vkDestroyImageView(ctx.device(), iv, nullptr); iv = VK_NULL_HANDLE; }
        }
    }
    skyCube_.destroy(ctx);
    irradianceCube_.destroy(ctx);
    prefilterCube_.destroy(ctx);
    brdfLut_.destroy(ctx);
    brdfBaked_ = false;
    baked_ = false;
}

bool IblBaker::bakeIfNeeded(
    VkCommandBuffer cmd,
    const VkContext& /*ctx*/,
    const glm::vec3& sunDir,
    float sunIntensity,
    const glm::vec3& skyTint,
    float timeOfDay) {
    if (!skyPipe_ || !irrPipe_ || !prefilterPipe_ || !brdfPipe_) return false;

    const glm::vec3 normSun = glm::normalize(sunDir);
    const bool sunMoved = glm::dot(normSun, lastSunDir_) < 0.9997f;
    const bool tintChanged = glm::length(skyTint - lastSkyTint_) > 0.01f;
    const bool intensityChanged = std::abs(sunIntensity - lastSunIntensity_) > 0.05f;
    if (baked_ && brdfBaked_ && !forceRebake_ && !sunMoved && !tintChanged && !intensityChanged) {
        return false;
    }

    auto barrierToGeneral = [&](const GpuImage& img) {
        ImageTransition t{};
        t.image = img.image;
        t.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        t.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        t.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        t.srcStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        t.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        t.srcAccess = 0;
        t.dstAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        t.mipCount = img.mipLevels;
        t.layerCount = img.layers;
        rg::imageBarrier(cmd, t);
    };

    auto barrierToRead = [&](const GpuImage& img, VkPipelineStageFlags2 dstStage) {
        ImageTransition t{};
        t.image = img.image;
        t.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        t.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        t.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        t.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        t.dstStage = dstStage;
        t.srcAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        t.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        t.mipCount = img.mipLevels;
        t.layerCount = img.layers;
        rg::imageBarrier(cmd, t);
    };

    // 1. BRDF LUT (once)
    if (!brdfBaked_) {
        barrierToGeneral(brdfLut_);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, brdfPipe_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, writeOnlyPipeLayout_, 0, 1, &brdfSet_, 0, nullptr);
        gpu::IblPushConstants pc{};
        pc.size = gpu::kBrdfLutSize;
        pc.sampleCount = 256;
        vkCmdPushConstants(cmd, writeOnlyPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (gpu::kBrdfLutSize + 7) / 8, (gpu::kBrdfLutSize + 7) / 8, 1);
        barrierToRead(brdfLut_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        brdfBaked_ = true;
    }

    // 2. Procedural Nishita/Rayleigh+Mie HDR Sky Cubemap
    barrierToGeneral(skyCube_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skyPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, writeOnlyPipeLayout_, 0, 1, &skySet_, 0, nullptr);
    {
        gpu::IblPushConstants pc{};
        pc.sunDir = glm::vec4(normSun, sunIntensity);
        pc.skyTint = glm::vec4(skyTint, 0.0f);
        pc.size = gpu::kSkyCubeSize;
        pc.mipLevel = 0;
        pc.sampleCount = 16;
        pc.timeOfDay = timeOfDay;
        vkCmdPushConstants(cmd, writeOnlyPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (gpu::kSkyCubeSize + 7) / 8, (gpu::kSkyCubeSize + 7) / 8, 6);
    }
    barrierToRead(skyCube_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);

    // 3. Diffuse Irradiance Cubemap
    barrierToGeneral(irradianceCube_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, irrPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, convPipeLayout_, 0, 1, &irrSet_, 0, nullptr);
    {
        gpu::IblPushConstants pc{};
        pc.sunDir = glm::vec4(normSun, sunIntensity);
        pc.skyTint = glm::vec4(skyTint, 0.0f);
        pc.size = gpu::kIrradianceSize;
        pc.sampleCount = 96;
        pc.timeOfDay = timeOfDay;
        vkCmdPushConstants(cmd, convPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (gpu::kIrradianceSize + 7) / 8, (gpu::kIrradianceSize + 7) / 8, 6);
    }
    barrierToRead(irradianceCube_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);

    // 4. Prefiltered GGX Specular Cubemap (5 roughness mips)
    barrierToGeneral(prefilterCube_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, prefilterPipe_);
    for (uint32_t m = 0; m < gpu::kPrefilterMipLevels; ++m) {
        const uint32_t mipSize = std::max(gpu::kPrefilterSize >> m, 1u);
        const float roughness = static_cast<float>(m) / static_cast<float>(gpu::kPrefilterMipLevels - 1);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, convPipeLayout_, 0, 1, &prefilterSets_[m], 0, nullptr);
        gpu::IblPushConstants pc{};
        pc.sunDir = glm::vec4(normSun, sunIntensity);
        pc.skyTint = glm::vec4(skyTint, roughness);
        pc.size = mipSize;
        pc.mipLevel = m;
        pc.sampleCount = (m == 0) ? 32u : 128u;
        pc.timeOfDay = timeOfDay;
        vkCmdPushConstants(cmd, convPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (mipSize + 7) / 8, (mipSize + 7) / 8, 6);
    }
    barrierToRead(prefilterCube_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);

    lastSunDir_ = normSun;
    lastSkyTint_ = skyTint;
    lastSunIntensity_ = sunIntensity;
    baked_ = true;
    forceRebake_ = false;
    return true;
}

} // namespace helios

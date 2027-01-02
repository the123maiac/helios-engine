#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include "renderer/renderer.hpp"
#include "core/log.hpp"
#include "core/window.hpp"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace helios {

namespace {

float halton(uint32_t index, uint32_t base) {
    float f = 1.0f;
    float r = 0.0f;
    while (index > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(index % base);
        index /= base;
    }
    return r;
}

uint32_t divUp(uint32_t a, uint32_t b) {
    return (a + b - 1) / b;
}

void writeCombinedSampler(VkDevice dev, VkDescriptorSet dst, uint32_t binding, VkImageView view,
                          VkSampler smp, VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
    VkDescriptorImageInfo dii{};
    dii.sampler = smp;
    dii.imageView = view;
    dii.imageLayout = layout;
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = dst;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &dii;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
}

void writeStorageImage(VkDevice dev, VkDescriptorSet dst, uint32_t binding, VkImageView view) {
    VkDescriptorImageInfo dii{};
    dii.imageView = view;
    dii.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = dst;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w.pImageInfo = &dii;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
}

void writeBuffer(VkDevice dev, VkDescriptorSet dst, uint32_t binding, VkBuffer buf,
                 VkDeviceSize size, VkDescriptorType type) {
    VkDescriptorBufferInfo dbi{};
    dbi.buffer = buf;
    dbi.offset = 0;
    dbi.range = size;
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = dst;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = type;
    w.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
}

void writeAccelStruct(VkDevice dev, VkDescriptorSet dst, uint32_t binding, VkAccelerationStructureKHR as) {
    VkWriteDescriptorSetAccelerationStructureKHR asWrite{
        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    asWrite.accelerationStructureCount = 1;
    asWrite.pAccelerationStructures = &as;

    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.pNext = &asWrite;
    w.dstSet = dst;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
}

bool rayIntersectAABB(const glm::vec3& orig, const glm::vec3& invDir,
                      const glm::vec3& bmin, const glm::vec3& bmax, float& tOut) {
    float tmin = 0.0f;
    float tmax = 1e30f;
    for (int i = 0; i < 3; ++i) {
        float t1 = (bmin[i] - orig[i]) * invDir[i];
        float t2 = (bmax[i] - orig[i]) * invDir[i];
        if (t1 > t2) std::swap(t1, t2);
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        if (tmin > tmax) return false;
    }
    tOut = tmin;
    return tmax >= 0.0f;
}

} // namespace

Renderer::~Renderer() {
    shutdown();
}

bool Renderer::init(Window& window, bool enableValidation) {
    window_ = &window;
    const uint32_t initW = std::max(window.width(), 64u);
    const uint32_t initH = std::max(window.height(), 64u);

    if (!ctx_.init(window.nativeHandle(), enableValidation, initW, initH, false)) {
        return false;
    }
    if (!createSamplers()) return false;
    if (!meshMgr_.init(ctx_)) return false;
    if (!rt_.init(ctx_)) {
        HELIOS_WARN("Renderer", "Hardware RT init failed; falling back to raster path.");
    }
    if (!iblBaker_.init(ctx_)) {
        HELIOS_WARN("Renderer", "IBL baker pipelines not ready yet; continuing.");
    }
    if (!createDescriptorLayouts()) return false;
    if (!createPipelineLayouts()) return false;
    if (!createPersistentResources()) return false;
    if (!createPipelines()) {
        HELIOS_WARN("Renderer", "One or more pipelines failed to create; check compiled shaders.");
    }
    if (!initImGui(window)) return false;

    if (!createRenderTargets(initW, initH, initW, initH)) {
        return false;
    }

    meshMgr_.bindSkyCubemap(ctx_, iblBaker_.skyCubeView(), iblBaker_.cubeSampler());
    initialized_ = true;
    HELIOS_INFO("Renderer", "Helios 3.0 Renderer initialized ({}x{}, RT={}, VRAM={:.1f} MB)",
                initW, initH, rt_.isSupported(), ctx_.getVramUsedMB());
    return true;
}

void Renderer::shutdown() {
    if (!initialized_ && ctx_.device() == VK_NULL_HANDLE) return;
    ctx_.waitIdle();

    shutdownImGui();
    destroyRenderTargets();
    destroyPipelines();

    if (ctx_.device() != VK_NULL_HANDLE) {
        auto destroyPL = [&](VkPipelineLayout& pl) {
            if (pl) { vkDestroyPipelineLayout(ctx_.device(), pl, nullptr); pl = VK_NULL_HANDLE; }
        };
        destroyPL(cullPipeLayout_);
        destroyPL(meshletCullPipeLayout_);
        destroyPL(clusterCullPipeLayout_);
        destroyPL(skinningPipeLayout_);
        destroyPL(shadowPipeLayout_);
        destroyPL(foliageShadowPipeLayout_);
        destroyPL(gbufferPipeLayout_);
        destroyPL(foliagePipeLayout_);
        destroyPL(gtaoPipeLayout_);
        destroyPL(ssgiPipeLayout_);
        destroyPL(ssrPipeLayout_);
        destroyPL(deferredPipeLayout_);
        destroyPL(deferredRtPipeLayout_);
        destroyPL(rtDenoisePipeLayout_);
        destroyPL(waterPipeLayout_);
        destroyPL(volFogPipeLayout_);
        destroyPL(dustPipeLayout_);
        destroyPL(taaPipeLayout_);
        destroyPL(hizPipeLayout_);
        destroyPL(luminancePipeLayout_);
        destroyPL(bloomPipeLayout_);
        destroyPL(compositePipeLayout_);

        auto destroyDSL = [&](VkDescriptorSetLayout& l) {
            if (l) { vkDestroyDescriptorSetLayout(ctx_.device(), l, nullptr); l = VK_NULL_HANDLE; }
        };
        destroyDSL(globalSetLayout_);
        destroyDSL(sceneSetLayout_);
        destroyDSL(cullPassLayout_);
        destroyDSL(meshletCullPassLayout_);
        destroyDSL(clusterPassLayout_);
        destroyDSL(rtClusterLayout_);
        destroyDSL(foliagePassLayout_);
        destroyDSL(gtaoPassLayout_);
        destroyDSL(ssgiPassLayout_);
        destroyDSL(ssrPassLayout_);
        destroyDSL(deferredPassLayout_);
        destroyDSL(deferredRtPassLayout_);
        destroyDSL(rtDenoisePassLayout_);
        destroyDSL(waterPassLayout_);
        destroyDSL(volFogPassLayout_);
        destroyDSL(dustPassLayout_);
        destroyDSL(taaPassLayout_);
        destroyDSL(skinningLayout_);
        destroyDSL(hizLayout_);
        destroyDSL(luminanceLayout_);
        destroyDSL(bloomLayout_);
        destroyDSL(compositeLayout_);

        if (globalPool_) { vkDestroyDescriptorPool(ctx_.device(), globalPool_, nullptr); globalPool_ = VK_NULL_HANDLE; }
        if (linearClampSampler_) { vkDestroySampler(ctx_.device(), linearClampSampler_, nullptr); linearClampSampler_ = VK_NULL_HANDLE; }
        if (nearestClampSampler_) { vkDestroySampler(ctx_.device(), nearestClampSampler_, nullptr); nearestClampSampler_ = VK_NULL_HANDLE; }
        if (shadowSampler_) { vkDestroySampler(ctx_.device(), shadowSampler_, nullptr); shadowSampler_ = VK_NULL_HANDLE; }

        for (auto& iv : shadowLayerViews_) {
            if (iv) { vkDestroyImageView(ctx_.device(), iv, nullptr); iv = VK_NULL_HANDLE; }
        }
    }

    shadowMap_.destroy(ctx_);
    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        frameUbo_[i].destroy(ctx_);
        instanceBuf_[i].destroy(ctx_);
        lightBuf_[i].destroy(ctx_);
        drawCountReadback_[i].destroy(ctx_);
        clusterGridBuf_[i].destroy(ctx_);
        clusterIndicesBuf_[i].destroy(ctx_);
        meshletJobBuf_[i].destroy(ctx_);
        foliageBuf_[i].destroy(ctx_);
        boneMatrixBuf_[i].destroy(ctx_);
    }
    indirectCmdBuf_.destroy(ctx_);
    drawCountBuf_.destroy(ctx_);
    exposureBuf_.destroy(ctx_);
    pickReadbackBuf_.destroy(ctx_);

    rt_.shutdown(ctx_);
    iblBaker_.shutdown(ctx_);
    meshMgr_.shutdown(ctx_);
    ctx_.shutdown();
    initialized_ = false;
}

void Renderer::waitIdle() {
    ctx_.waitIdle();
}

void Renderer::onResize(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return;
    pendingResize_ = true;
    pendingResizeW_ = width;
    pendingResizeH_ = height;
}

bool Renderer::createSamplers() {
    linearClampSampler_ = vkutil::createSampler(
        ctx_.device(), VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1.0f, 12, VK_SAMPLER_MIPMAP_MODE_LINEAR);
    nearestClampSampler_ = vkutil::createSampler(
        ctx_.device(), VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1.0f, 12, VK_SAMPLER_MIPMAP_MODE_NEAREST);
    shadowSampler_ = vkutil::createSampler(
        ctx_.device(), VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, 1.0f, 1,
        VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE);
    return linearClampSampler_ && nearestClampSampler_ && shadowSampler_;
}

bool Renderer::createDescriptorLayouts() {
    auto b = [](uint32_t binding, VkDescriptorType type, VkShaderStageFlags stages) {
        VkDescriptorSetLayoutBinding d{};
        d.binding = binding;
        d.descriptorType = type;
        d.descriptorCount = 1;
        d.stageFlags = stages;
        return d;
    };
    const VkShaderStageFlags allMain = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    const VkShaderStageFlags comp = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkShaderStageFlags frag = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkShaderStageFlags vert = VK_SHADER_STAGE_VERTEX_BIT;

    // Set 0: Frame Globals (unchanged bindings 0..5)
    globalSetLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, allMain),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, allMain),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, allMain),
        b(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, allMain),
        b(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, allMain),
        b(5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, allMain),
    });

    // Set 2: Scene SSBOs (unchanged bindings 0..5)
    sceneSetLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allMain),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allMain),
        b(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allMain),
        b(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allMain),
        b(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allMain),
        b(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, allMain),
    });

    // Per-pass Set 3 layouts
    cullPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
    });
    meshletCullPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
        b(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
    });
    clusterPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
    });
    if (rt_.isSupported()) {
        rtClusterLayout_ = vkutil::createSetLayout(ctx_.device(), {
            b(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
            b(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
            b(2, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, comp),
            b(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
            b(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
        });
    }
    foliagePassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, vert | frag),
    });
    gtaoPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    ssgiPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    ssrPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    deferredPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(7, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    deferredRtPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(7, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
        b(8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
        b(9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    rtDenoisePassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(7, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
        b(8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
        b(9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    waterPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, frag),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, frag),
    });
    volFogPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    dustPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, frag),
    });
    taaPassLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });

    // Standalone Set 0 layouts
    skinningLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
        b(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
        b(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
    });
    hizLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    luminanceLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
    });
    bloomLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });
    compositeLayout_ = vkutil::createSetLayout(ctx_.device(), {
        b(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, comp),
        b(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, comp),
        b(4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, comp),
    });

    return globalSetLayout_ && sceneSetLayout_ && deferredPassLayout_ && compositeLayout_;
}

bool Renderer::createPipelineLayouts() {
    auto makePL = [&](const std::vector<VkDescriptorSetLayout>& sets,
                      VkShaderStageFlags pushStages, uint32_t pushSize) {
        VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = static_cast<uint32_t>(sets.size());
        ci.pSetLayouts = sets.data();
        VkPushConstantRange pc{};
        if (pushSize > 0) {
            pc.stageFlags = pushStages;
            pc.offset = 0;
            pc.size = pushSize;
            ci.pushConstantRangeCount = 1;
            ci.pPushConstantRanges = &pc;
        }
        VkPipelineLayout pl = VK_NULL_HANDLE;
        vkCreatePipelineLayout(ctx_.device(), &ci, nullptr, &pl);
        return pl;
    };

    const VkDescriptorSetLayout s0 = globalSetLayout_;
    const VkDescriptorSetLayout s1 = meshMgr_.bindlessLayout();
    const VkDescriptorSetLayout s2 = sceneSetLayout_;
    const VkShaderStageFlags comp = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkShaderStageFlags vf = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    cullPipeLayout_          = makePL({s0, s1, s2, cullPassLayout_}, comp, sizeof(gpu::CullPushConstants));
    meshletCullPipeLayout_   = makePL({s0, s1, s2, meshletCullPassLayout_}, comp, sizeof(gpu::MeshletCullPushConstants));
    clusterCullPipeLayout_   = makePL({s0, s1, s2, clusterPassLayout_}, comp, sizeof(gpu::ClusterCullPushConstants));
    skinningPipeLayout_      = makePL({skinningLayout_}, comp, sizeof(gpu::SkinningPushConstants));
    shadowPipeLayout_        = makePL({s0, s1, s2}, vf, sizeof(gpu::ShadowPushConstants));
    foliageShadowPipeLayout_ = makePL({s0, s1, s2, foliagePassLayout_}, vf, sizeof(gpu::FoliagePushConstants));
    gbufferPipeLayout_       = makePL({s0, s1, s2}, vf, 0);
    foliagePipeLayout_       = makePL({s0, s1, s2, foliagePassLayout_}, vf, sizeof(gpu::FoliagePushConstants));
    gtaoPipeLayout_          = makePL({s0, s1, s2, gtaoPassLayout_}, comp, sizeof(gpu::GtaoPushConstants));
    ssgiPipeLayout_          = makePL({s0, s1, s2, ssgiPassLayout_}, comp, sizeof(gpu::SsgiPushConstants));
    ssrPipeLayout_           = makePL({s0, s1, s2, ssrPassLayout_}, comp, sizeof(gpu::SsrPushConstants));
    deferredPipeLayout_      = makePL({s0, s1, s2, deferredPassLayout_, clusterPassLayout_}, comp, 0);
    if (rt_.isSupported() && rtClusterLayout_) {
        deferredRtPipeLayout_ = makePL({s0, s1, s2, deferredRtPassLayout_, rtClusterLayout_}, comp, sizeof(gpu::RtLightPushConstants));
    }
    rtDenoisePipeLayout_     = makePL({s0, s1, s2, rtDenoisePassLayout_}, comp, sizeof(gpu::RtDenoisePushConstants));
    waterPipeLayout_         = makePL({s0, s1, s2, waterPassLayout_}, vf, sizeof(gpu::WaterPushConstants));
    volFogPipeLayout_        = makePL({s0, s1, s2, volFogPassLayout_}, comp, sizeof(gpu::VolumetricPushConstants));
    dustPipeLayout_          = makePL({s0, s1, s2, dustPassLayout_}, vf, sizeof(gpu::DustPushConstants));
    taaPipeLayout_           = makePL({s0, s1, s2, taaPassLayout_}, comp, sizeof(gpu::TsrPushConstants));

    hizPipeLayout_           = makePL({hizLayout_}, comp, sizeof(gpu::HiZPushConstants));
    luminancePipeLayout_     = makePL({luminanceLayout_}, comp, sizeof(gpu::LuminancePushConstants));
    bloomPipeLayout_         = makePL({bloomLayout_}, comp, sizeof(gpu::BloomPushConstants));
    compositePipeLayout_     = makePL({compositeLayout_}, comp, sizeof(gpu::CompositePushConstants));
    return true;
}

bool Renderer::createShadowMap(uint32_t res) {
    if (shadowMapRes_ == res && shadowMap_.image != VK_NULL_HANDLE) return true;
    for (auto& iv : shadowLayerViews_) {
        if (iv) { vkDestroyImageView(ctx_.device(), iv, nullptr); iv = VK_NULL_HANDLE; }
    }
    shadowMap_.destroy(ctx_);

    shadowMapRes_ = res;
    if (!shadowMap_.create(ctx_, res, res, VK_FORMAT_D32_SFLOAT,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT, 1, gpu::kMaxCascades, false, "CSM_ShadowMap")) {
        return false;
    }
    for (uint32_t c = 0; c < gpu::kMaxCascades; ++c) {
        shadowLayerViews_[c] = shadowMap_.createView(ctx_, VK_IMAGE_VIEW_TYPE_2D, 0, 1, c, 1);
    }

    // Clear all 4 layers to 1.0f once so skipping CSM when RT shadows + no foliage reads clean 1.0
    ctx_.immediateSubmit([&](VkCommandBuffer cmd) {
        ImageTransition toDepth{};
        toDepth.image = shadowMap_.image; toDepth.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        toDepth.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; toDepth.newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        toDepth.srcStage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        toDepth.dstStage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        toDepth.srcAccess = 0;
        toDepth.dstAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        toDepth.mipCount = 1; toDepth.layerCount = gpu::kMaxCascades;
        rg::imageBarrier(cmd, toDepth);

        for (uint32_t c = 0; c < gpu::kMaxCascades; ++c) {
            VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            da.imageView = shadowLayerViews_[c];
            da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            da.clearValue.depthStencil = {1.0f, 0};
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {res, res}};
            ri.layerCount = 1;
            ri.pDepthAttachment = &da;
            vkCmdBeginRendering(cmd, &ri);
            vkCmdEndRendering(cmd);
        }

        ImageTransition toRead{};
        toRead.image = shadowMap_.image; toRead.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        toRead.oldLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL; toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toRead.srcStage = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        toRead.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        toRead.srcAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        toRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        toRead.mipCount = 1; toRead.layerCount = gpu::kMaxCascades;
        rg::imageBarrier(cmd, toRead);
    });

    if (globalSets_[0] != VK_NULL_HANDLE) {
        for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
            writeCombinedSampler(ctx_.device(), globalSets_[i], 1, shadowMap_.view, shadowSampler_);
        }
    }
    return true;
}

bool Renderer::createPersistentResources() {
    // Default to lean 2048^2 shadow map when RT is supported (saves 192 MB VRAM); auto-upgrades to 4096^2 in raster mode
    if (!createShadowMap(rt_.isSupported() ? 2048u : gpu::kShadowMapSize)) {
        return false;
    }

    const VkDeviceSize indirectBytes =
        static_cast<VkDeviceSize>(gpu::kMaxMeshletJobs) * gpu::kMaxDrawLists * sizeof(gpu::DrawIndexedIndirectCmd);
    // Keep indirect buffer sized for max(kMaxMeshletJobs, kMaxInstances) on slice 0 + kMaxInstances on slices 1..4
    const VkDeviceSize leanIndirectBytes =
        static_cast<VkDeviceSize>(gpu::kMaxMeshletJobs + gpu::kMaxInstances * 4) * sizeof(gpu::DrawIndexedIndirectCmd);
    (void)indirectBytes;
    if (!indirectCmdBuf_.create(ctx_, leanIndirectBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "IndirectCmds")) {
        return false;
    }
    if (!drawCountBuf_.create(ctx_, sizeof(uint32_t) * gpu::kMaxDrawLists,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "DrawCounts")) {
        return false;
    }

    struct ExposureInit { float exposure; float avgLogLum; } expInit{1.0f, 0.0f};
    if (!exposureBuf_.create(ctx_, sizeof(ExposureInit),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "ExposureBuf")) {
        return false;
    }
    vkutil::uploadBufferStaged(ctx_, exposureBuf_, &expInit, sizeof(expInit), 0);

    if (!pickReadbackBuf_.create(ctx_, sizeof(uint32_t),
            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
            "PickReadback")) {
        return false;
    }

    const VkDeviceSize clusterGridBytes = static_cast<VkDeviceSize>(gpu::kTotalClusters) * sizeof(glm::uvec2);
    const VkDeviceSize clusterIdxBytes  = static_cast<VkDeviceSize>(gpu::kTotalClusters) * gpu::kMaxLightsPerCluster * sizeof(uint32_t);
    const VkDeviceSize boneBytes        = static_cast<VkDeviceSize>(gpu::kMaxSkinnedEntities) * gpu::kMaxSkinBones * sizeof(glm::mat4);

    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        if (!frameUbo_[i].create(ctx_, sizeof(gpu::FrameUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "FrameUBO")) return false;
        if (!instanceBuf_[i].create(ctx_, sizeof(gpu::GpuInstance) * gpu::kMaxInstances, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "InstancesSSBO")) return false;
        if (!lightBuf_[i].create(ctx_, sizeof(gpu::GpuLight) * gpu::kMaxLights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "LightsSSBO")) return false;
        if (!drawCountReadback_[i].create(ctx_, sizeof(uint32_t) * gpu::kMaxDrawLists, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "DrawCountReadback")) return false;
        std::memset(drawCountReadback_[i].mapped, 0, sizeof(uint32_t) * gpu::kMaxDrawLists);

        if (!clusterGridBuf_[i].create(ctx_, clusterGridBytes,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "ClusterGridSSBO")) return false;
        if (!clusterIndicesBuf_[i].create(ctx_, clusterIdxBytes,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "ClusterIndicesSSBO")) return false;
        if (!meshletJobBuf_[i].create(ctx_, sizeof(gpu::GpuMeshletJob) * gpu::kMaxMeshletJobs,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "MeshletJobsSSBO")) return false;
        if (!foliageBuf_[i].create(ctx_, sizeof(gpu::GpuFoliageInstance) * gpu::kMaxFoliageInstances,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "FoliageSSBO")) return false;
        if (!boneMatrixBuf_[i].create(ctx_, boneBytes,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "BoneMatricesSSBO")) return false;
    }

    // Initialize cluster grids to zero cleanly
    ctx_.immediateSubmit([&](VkCommandBuffer cmd) {
        for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
            vkCmdFillBuffer(cmd, clusterGridBuf_[i].buffer, 0, clusterGridBytes, 0);
        }
    });

    std::vector<VkDescriptorPoolSize> poolSizes = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, gpu::kMaxFramesInFlight},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, gpu::kMaxFramesInFlight * 5},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, gpu::kMaxFramesInFlight * 24},
    };
    if (rt_.isSupported()) {
        poolSizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, gpu::kMaxFramesInFlight});
    }
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = gpu::kMaxFramesInFlight * 6;
    pci.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    pci.pPoolSizes = poolSizes.data();
    if (vkCreateDescriptorPool(ctx_.device(), &pci, nullptr, &globalPool_) != VK_SUCCESS) {
        return false;
    }

    auto allocSet = [&](VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = globalPool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet s = VK_NULL_HANDLE;
        vkAllocateDescriptorSets(ctx_.device(), &ai, &s);
        return s;
    };

    const VkDevice dev = ctx_.device();
    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        globalSets_[i] = allocSet(globalSetLayout_);
        sceneSets_[i] = allocSet(sceneSetLayout_);
        clusterSets_[i] = allocSet(clusterPassLayout_);
        foliageSets_[i] = allocSet(foliagePassLayout_);
        skinningSets_[i] = allocSet(skinningLayout_);

        writeBuffer(dev, globalSets_[i], 0, frameUbo_[i].buffer, sizeof(gpu::FrameUBO), VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
        writeCombinedSampler(dev, globalSets_[i], 1, shadowMap_.view, shadowSampler_);
        writeCombinedSampler(dev, globalSets_[i], 2, iblBaker_.skyCubeView(), iblBaker_.cubeSampler());
        writeCombinedSampler(dev, globalSets_[i], 3, iblBaker_.irradianceView(), iblBaker_.cubeSampler());
        writeCombinedSampler(dev, globalSets_[i], 4, iblBaker_.prefilterView(), iblBaker_.cubeSampler());
        writeCombinedSampler(dev, globalSets_[i], 5, iblBaker_.brdfLutView(), iblBaker_.lutSampler());

        writeBuffer(dev, sceneSets_[i], 0, meshMgr_.materialBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, sceneSets_[i], 1, instanceBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, sceneSets_[i], 2, lightBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, sceneSets_[i], 3, meshMgr_.meshInfoBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, sceneSets_[i], 4, indirectCmdBuf_.buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, sceneSets_[i], 5, drawCountBuf_.buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

        writeBuffer(dev, clusterSets_[i], 0, clusterGridBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, clusterSets_[i], 1, clusterIndicesBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

        writeBuffer(dev, foliageSets_[i], 0, foliageBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

        writeBuffer(dev, skinningSets_[i], 0, meshMgr_.vertexBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, skinningSets_[i], 1, meshMgr_.skinAttrBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, skinningSets_[i], 2, boneMatrixBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, skinningSets_[i], 3, meshMgr_.vertexBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

        if (rt_.isSupported() && rtClusterLayout_) {
            rtClusterSets_[i] = allocSet(rtClusterLayout_);
            writeBuffer(dev, rtClusterSets_[i], 0, clusterGridBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            writeBuffer(dev, rtClusterSets_[i], 1, clusterIndicesBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            writeAccelStruct(dev, rtClusterSets_[i], 2, rt_.tlas(i));
            boundTlas_[i] = rt_.tlas(i);
            boundTlasGen_[i] = rt_.tlasGeneration(i);
            writeBuffer(dev, rtClusterSets_[i], 3, meshMgr_.vertexBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
            writeBuffer(dev, rtClusterSets_[i], 4, meshMgr_.indexBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        }
    }
    return true;
}

bool Renderer::createPipelines() {
    destroyPipelines();
    bool ok = true;
    auto check = [&](VkPipeline p, const char* name) {
        if (p == VK_NULL_HANDLE) {
            HELIOS_ERROR("Renderer", "Failed to create pipeline '{}'", name);
            ok = false;
        }
        return p;
    };

    cullPipe_        = check(vkutil::createComputePipeline(ctx_.device(), cullPipeLayout_, "cull/gpu_cull.comp"), "gpu_cull");
    meshletCullPipe_ = vkutil::createComputePipeline(ctx_.device(), meshletCullPipeLayout_, "cull/meshlet_cull.comp");
    clusterCullPipe_ = vkutil::createComputePipeline(ctx_.device(), clusterCullPipeLayout_, "cull/cluster_cull.comp");
    skinningPipe_    = vkutil::createComputePipeline(ctx_.device(), skinningPipeLayout_, "cull/skinning.comp");
    hizPipe_         = check(vkutil::createComputePipeline(ctx_.device(), hizPipeLayout_, "cull/hiz_gen.comp"), "hiz_gen");
    gtaoPipe_        = check(vkutil::createComputePipeline(ctx_.device(), gtaoPipeLayout_, "lighting/gtao.comp"), "gtao");
    ssgiPipe_        = check(vkutil::createComputePipeline(ctx_.device(), ssgiPipeLayout_, "lighting/ssgi.comp"), "ssgi");
    ssrPipe_         = check(vkutil::createComputePipeline(ctx_.device(), ssrPipeLayout_, "lighting/ssr.comp"), "ssr");
    deferredPipe_    = check(vkutil::createComputePipeline(ctx_.device(), deferredPipeLayout_, "lighting/deferred_light.comp"), "deferred_light");
    if (rt_.isSupported() && deferredRtPipeLayout_) {
        deferredRtPipe_ = vkutil::createComputePipeline(ctx_.device(), deferredRtPipeLayout_, "lighting/deferred_light_rt.comp");
        rtDenoisePipe_  = vkutil::createComputePipeline(ctx_.device(), rtDenoisePipeLayout_, "lighting/rt_denoise.comp");
    }
    volFogPipe_      = check(vkutil::createComputePipeline(ctx_.device(), volFogPipeLayout_, "lighting/volumetric_fog.comp"), "volumetric_fog");
    taaPipe_         = check(vkutil::createComputePipeline(ctx_.device(), taaPipeLayout_, "post/taa.comp"), "taa");
    tsrPipe_         = vkutil::createComputePipeline(ctx_.device(), taaPipeLayout_, "post/tsr.comp");
    luminancePipe_   = check(vkutil::createComputePipeline(ctx_.device(), luminancePipeLayout_, "post/luminance.comp"), "luminance");
    bloomDownPipe_   = check(vkutil::createComputePipeline(ctx_.device(), bloomPipeLayout_, "post/bloom_down.comp"), "bloom_down");
    bloomUpPipe_     = check(vkutil::createComputePipeline(ctx_.device(), bloomPipeLayout_, "post/bloom_up.comp"), "bloom_up");
    compositePipe_   = check(vkutil::createComputePipeline(ctx_.device(), compositePipeLayout_, "post/composite.comp"), "composite");

    // Shadow CSM pipeline (binds loc 0, 2, 3 so voxel alpha-cutout shadows read inTangent.w with 0 warnings)
    {
        vkutil::GraphicsPipelineDesc d{};
        d.vertPath = "shadow/csm_depth.vert";
        d.fragPath = "shadow/csm_depth.frag";
        d.layout = shadowPipeLayout_;
        d.depthFormat = VK_FORMAT_D32_SFLOAT;
        d.onlyPosUv = false;
        d.onlyPosUvTan = true;
        d.cullMode = VK_CULL_MODE_NONE;
        d.depthBias = true;
        d.depthBiasConstant = 0.90f;
        d.depthBiasSlope = 1.50f;
        shadowPipe_ = check(vkutil::createGraphicsPipeline(ctx_.device(), d), "csm_depth");
    }

    // Foliage CSM Shadow pipeline
    {
        vkutil::GraphicsPipelineDesc d{};
        d.vertPath = "shadow/csm_foliage.vert";
        d.fragPath = "shadow/csm_foliage.frag";
        d.layout = foliageShadowPipeLayout_;
        d.depthFormat = VK_FORMAT_D32_SFLOAT;
        d.onlyPosUv = true;
        d.cullMode = VK_CULL_MODE_NONE;
        d.depthBias = true;
        d.depthBiasConstant = 1.0f;
        d.depthBiasSlope = 1.6f;
        foliageShadowPipe_ = vkutil::createGraphicsPipeline(ctx_.device(), d);
    }

    // G-Buffer MRT pipeline
    {
        vkutil::GraphicsPipelineDesc d{};
        d.vertPath = "gbuffer/gbuffer.vert";
        d.fragPath = "gbuffer/gbuffer.frag";
        d.layout = gbufferPipeLayout_;
        d.colorFormats = {
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16_SFLOAT,
            VK_FORMAT_R32_UINT
        };
        d.depthFormat = VK_FORMAT_D32_SFLOAT;
        d.cullMode = VK_CULL_MODE_BACK_BIT;
        gbufferPipe_ = check(vkutil::createGraphicsPipeline(ctx_.device(), d), "gbuffer");

        if (ctx_.features().fillModeNonSolid) {
            d.polygonMode = VK_POLYGON_MODE_LINE;
            gbufferWirePipe_ = vkutil::createGraphicsPipeline(ctx_.device(), d);
        }
    }

    // Foliage G-Buffer MRT pipeline (two-sided wind sway + alpha cutout)
    {
        vkutil::GraphicsPipelineDesc d{};
        d.vertPath = "gbuffer/foliage.vert";
        d.fragPath = "gbuffer/foliage.frag";
        d.layout = foliagePipeLayout_;
        d.colorFormats = {
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16_SFLOAT,
            VK_FORMAT_R32_UINT
        };
        d.depthFormat = VK_FORMAT_D32_SFLOAT;
        d.cullMode = VK_CULL_MODE_NONE;
        foliagePipe_ = vkutil::createGraphicsPipeline(ctx_.device(), d);
    }

    // Forward Water pipeline
    {
        vkutil::GraphicsPipelineDesc d{};
        d.vertPath = "lighting/water.vert";
        d.fragPath = "lighting/water.frag";
        d.layout = waterPipeLayout_;
        d.colorFormats = {VK_FORMAT_R16G16B16A16_SFLOAT};
        d.depthFormat = VK_FORMAT_D32_SFLOAT;
        d.onlyPosUv = true;
        d.depthTest = true;
        d.depthWrite = false;
        d.depthCompare = VK_COMPARE_OP_LESS_OR_EQUAL;
        d.cullMode = VK_CULL_MODE_NONE;
        waterPipe_ = check(vkutil::createGraphicsPipeline(ctx_.device(), d), "water");
    }

    // Floating sunlit dust motes pipeline
    {
        vkutil::GraphicsPipelineDesc d{};
        d.vertPath = "lighting/dust.vert";
        d.fragPath = "lighting/dust.frag";
        d.layout = dustPipeLayout_;
        d.colorFormats = {VK_FORMAT_R16G16B16A16_SFLOAT};
        d.depthFormat = VK_FORMAT_D32_SFLOAT;
        d.useVertexInput = false;
        d.depthTest = true;
        d.depthWrite = false;
        d.depthCompare = VK_COMPARE_OP_LESS_OR_EQUAL;
        d.cullMode = VK_CULL_MODE_NONE;
        d.additiveBlend = true;
        dustPipe_ = check(vkutil::createGraphicsPipeline(ctx_.device(), d), "dust");
    }

    return ok;
}

void Renderer::destroyPipelines() {
    if (ctx_.device() == VK_NULL_HANDLE) return;
    auto d = [&](VkPipeline& p) {
        if (p) { vkDestroyPipeline(ctx_.device(), p, nullptr); p = VK_NULL_HANDLE; }
    };
    d(cullPipe_);
    d(meshletCullPipe_);
    d(clusterCullPipe_);
    d(skinningPipe_);
    d(hizPipe_);
    d(shadowPipe_);
    d(foliageShadowPipe_);
    d(gbufferPipe_);
    d(gbufferWirePipe_);
    d(foliagePipe_);
    d(gtaoPipe_);
    d(ssgiPipe_);
    d(ssrPipe_);
    d(deferredPipe_);
    d(deferredRtPipe_);
    d(rtDenoisePipe_);
    d(waterPipe_);
    d(volFogPipe_);
    d(dustPipe_);
    d(taaPipe_);
    d(tsrPipe_);
    d(luminancePipe_);
    d(bloomDownPipe_);
    d(bloomUpPipe_);
    d(compositePipe_);
}

bool Renderer::initImGui(Window& window) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    VkDescriptorPoolSize poolSizes[] = {
        {VK_DESCRIPTOR_TYPE_SAMPLER, 64},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64},
    };
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pci.maxSets = 64;
    pci.poolSizeCount = static_cast<uint32_t>(std::size(poolSizes));
    pci.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(ctx_.device(), &pci, nullptr, &imguiPool_) != VK_SUCCESS) {
        return false;
    }

    ImGui_ImplGlfw_InitForVulkan(window.nativeHandle(), true);

    VkFormat colorFormat = ctx_.swapchainFormat();
    VkPipelineRenderingCreateInfo rendCI{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendCI.colorAttachmentCount = 1;
    rendCI.pColorAttachmentFormats = &colorFormat;

    ImGui_ImplVulkan_InitInfo ii{};
    ii.Instance = ctx_.instance();
    ii.PhysicalDevice = ctx_.physicalDevice();
    ii.Device = ctx_.device();
    ii.QueueFamily = ctx_.graphicsFamily();
    ii.Queue = ctx_.graphicsQueue();
    ii.DescriptorPool = imguiPool_;
    ii.MinImageCount = std::max<uint32_t>(2, static_cast<uint32_t>(ctx_.swapchainImages().size()));
    ii.ImageCount = std::max<uint32_t>(2, static_cast<uint32_t>(ctx_.swapchainImages().size()));
    ii.UseDynamicRendering = true;
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19230
    ii.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo = rendCI;
#else
    ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.PipelineRenderingCreateInfo = rendCI;
#endif
    if (!ImGui_ImplVulkan_Init(&ii)) {
        HELIOS_ERROR("Renderer", "ImGui_ImplVulkan_Init failed");
        return false;
    }
    imguiReady_ = true;
    return true;
}

void Renderer::shutdownImGui() {
    if (!imguiReady_) return;
    if (viewportImGuiSet_) {
        ImGui_ImplVulkan_RemoveTexture(viewportImGuiSet_);
        viewportImGuiSet_ = VK_NULL_HANDLE;
    }
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    if (imguiPool_) {
        vkDestroyDescriptorPool(ctx_.device(), imguiPool_, nullptr);
        imguiPool_ = VK_NULL_HANDLE;
    }
    imguiReady_ = false;
}

bool Renderer::createRenderTargets(uint32_t renderW, uint32_t renderH, uint32_t outputW, uint32_t outputH) {
    renderW_ = std::clamp(renderW, 64u, 4096u);
    renderH_ = std::clamp(renderH, 64u, 4096u);
    halfW_   = std::max((renderW_ + 1u) / 2u, 1u);
    halfH_   = std::max((renderH_ + 1u) / 2u, 1u);
    outputW_ = std::clamp(outputW, 64u, 4096u);
    outputH_ = std::clamp(outputH, 64u, 4096u);

    const VkImageUsageFlags gbUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageUsageFlags storUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageUsageFlags hdrUsage = storUsage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    if (!gbAlbedoMetal_.create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, gbUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GB_AlbedoMetal")) return false;
    if (!gbNormalRough_.create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, gbUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GB_NormalRough")) return false;
    if (!gbEmissiveAo_.create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, gbUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GB_EmissiveAo")) return false;
    if (!gbMotion_.create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16_SFLOAT, gbUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GB_Motion")) return false;
    if (!gbEntityId_.create(ctx_, renderW_, renderH_, VK_FORMAT_R32_UINT, gbUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GB_EntityId")) return false;
    if (!gbDepth_.create(ctx_, renderW_, renderH_, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1, false, "GB_Depth")) return false;

    hizMipCount_ = std::min(vkutil::calcMipLevels(renderW_, renderH_), 10u);
    if (!hiZ_.create(ctx_, renderW_, renderH_, VK_FORMAT_R32_SFLOAT, storUsage, VK_IMAGE_ASPECT_COLOR_BIT, hizMipCount_, 1, false, "HiZ_Pyramid")) return false;
    hiZMipViews_.resize(hizMipCount_);
    for (uint32_t m = 0; m < hizMipCount_; ++m) {
        hiZMipViews_[m] = hiZ_.createView(ctx_, VK_IMAGE_VIEW_TYPE_2D, m, 1, 0, 1);
    }

    if (!gtaoRaw_.create(ctx_, halfW_, halfH_, VK_FORMAT_R16_SFLOAT, storUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GTAO_Raw")) return false;
    if (!gtaoTemp_.create(ctx_, halfW_, halfH_, VK_FORMAT_R16_SFLOAT, storUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GTAO_Temp")) return false;
    if (!gtaoFinal_.create(ctx_, halfW_, halfH_, VK_FORMAT_R16_SFLOAT, storUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "GTAO_Final")) return false;
    if (!ssgi_.create(ctx_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, storUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "SSGI")) return false;
    if (!ssr_.create(ctx_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, storUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "SSR")) return false;
    if (!volFog_.create(ctx_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, storUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "VolumetricFog")) return false;

    // Half-res RT GI & Reflections (4x fewer rays + 4x less VRAM & bandwidth)
    for (int i = 0; i < 2; ++i) {
        if (!rtGi_[i].create(ctx_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, storUsage | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "RT_GI_Half")) return false;
        if (!rtRefl_[i].create(ctx_, halfW_, halfH_, VK_FORMAT_R16G16B16A16_SFLOAT, storUsage | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "RT_Refl_Half")) return false;
    }

    if (!hdrLit_.create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, hdrUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "HDR_Lit")) return false;
    if (!waterRefract_.create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "WaterRefract")) return false;
    if (!prevLit_.create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "PrevLit")) return false;
    if (!taaHistory_[0].create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, hdrUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "TAA_History0")) return false;
    if (!taaHistory_[1].create(ctx_, renderW_, renderH_, VK_FORMAT_R16G16B16A16_SFLOAT, hdrUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "TAA_History1")) return false;
    if (!tsrHistory_[0].create(ctx_, outputW_, outputH_, VK_FORMAT_R16G16B16A16_SFLOAT, hdrUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "TSR_History0")) return false;
    if (!tsrHistory_[1].create(ctx_, outputW_, outputH_, VK_FORMAT_R16G16B16A16_SFLOAT, hdrUsage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "TSR_History1")) return false;

    uint32_t bw = std::max(outputW_ / 2, 1u);
    uint32_t bh = std::max(outputH_ / 2, 1u);
    for (uint32_t m = 0; m < kBloomMipCount; ++m) {
        if (!bloomMips_[m].create(ctx_, bw, bh, VK_FORMAT_R16G16B16A16_SFLOAT, storUsage | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                  VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "BloomMip")) return false;
        bw = std::max(bw / 2, 1u);
        bh = std::max(bh / 2, 1u);
    }

    if (!ldrViewport_.create(ctx_, outputW_, outputH_, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, false, "LDR_Viewport")) return false;

    ctx_.immediateSubmit([&](VkCommandBuffer cmd) {
        auto initColor = [&](const GpuImage& img, bool clearBlack) {
            if (clearBlack) {
                ImageTransition toDst{};
                toDst.image = img.image; toDst.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                toDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                toDst.srcStage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT; toDst.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                toDst.srcAccess = 0; toDst.dstAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                toDst.mipCount = img.mipLevels;
                rg::imageBarrier(cmd, toDst);
                VkClearColorValue zero{};
                VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, img.mipLevels, 0, 1};
                vkCmdClearColorImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &rng);
                ImageTransition toRead{};
                toRead.image = img.image; toRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                toRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT; toRead.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                toRead.srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT; toRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
                toRead.mipCount = img.mipLevels;
                rg::imageBarrier(cmd, toRead);
            } else {
                ImageTransition toRead{};
                toRead.image = img.image; toRead.aspect = img.aspect;
                toRead.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                toRead.newLayout = (img.aspect == VK_IMAGE_ASPECT_DEPTH_BIT)
                    ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                toRead.srcStage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT; toRead.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                toRead.srcAccess = 0; toRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
                toRead.mipCount = img.mipLevels;
                rg::imageBarrier(cmd, toRead);
            }
        };
        initColor(prevLit_, true);
        initColor(waterRefract_, true);
        initColor(taaHistory_[0], true);
        initColor(taaHistory_[1], true);
        initColor(tsrHistory_[0], true);
        initColor(tsrHistory_[1], true);
        initColor(rtGi_[0], true);
        initColor(rtGi_[1], true);
        initColor(rtRefl_[0], true);
        initColor(rtRefl_[1], true);
        initColor(ldrViewport_, false);
        initColor(hiZ_, false);
        initColor(gtaoFinal_, false);
        initColor(ssgi_, false);
        initColor(ssr_, false);
        initColor(volFog_, false);
        for (uint32_t m = 0; m < kBloomMipCount; ++m) initColor(bloomMips_[m], true);
        initColor(gbDepth_, false);
        initColor(gbEntityId_, false);
    });

    allocateAndUpdatePassDescriptors();

    if (imguiReady_) {
        if (viewportImGuiSet_) {
            ImGui_ImplVulkan_RemoveTexture(viewportImGuiSet_);
            viewportImGuiSet_ = VK_NULL_HANDLE;
        }
        viewportImGuiSet_ = ImGui_ImplVulkan_AddTexture(
            linearClampSampler_, ldrViewport_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    hasPrevLit_ = false;
    hasTaaHistory_ = false;
    hasTsrHistory_ = false;
    hasHiZ_ = false;
    resetTemporal_ = true;
    return true;
}

void Renderer::destroyRenderTargets() {
    if (ctx_.device() != VK_NULL_HANDLE) {
        for (auto& iv : hiZMipViews_) {
            if (iv) vkDestroyImageView(ctx_.device(), iv, nullptr);
        }
        hiZMipViews_.clear();
        if (passDescPool_) {
            vkDestroyDescriptorPool(ctx_.device(), passDescPool_, nullptr);
            passDescPool_ = VK_NULL_HANDLE;
        }
    }
    gbAlbedoMetal_.destroy(ctx_);
    gbNormalRough_.destroy(ctx_);
    gbEmissiveAo_.destroy(ctx_);
    gbMotion_.destroy(ctx_);
    gbEntityId_.destroy(ctx_);
    gbDepth_.destroy(ctx_);
    hiZ_.destroy(ctx_);
    gtaoRaw_.destroy(ctx_);
    gtaoTemp_.destroy(ctx_);
    gtaoFinal_.destroy(ctx_);
    ssgi_.destroy(ctx_);
    ssr_.destroy(ctx_);
    volFog_.destroy(ctx_);
    for (int i = 0; i < 2; ++i) {
        rtGi_[i].destroy(ctx_);
        rtRefl_[i].destroy(ctx_);
        taaHistory_[i].destroy(ctx_);
        tsrHistory_[i].destroy(ctx_);
    }
    hdrLit_.destroy(ctx_);
    waterRefract_.destroy(ctx_);
    prevLit_.destroy(ctx_);
    for (auto& b : bloomMips_) b.destroy(ctx_);
    ldrViewport_.destroy(ctx_);
}

void Renderer::allocateAndUpdatePassDescriptors() {
    VkDescriptorPoolSize sizes[3]{};
    sizes[0] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256};
    sizes[1] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 96};
    sizes[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 96;
    pci.poolSizeCount = 3;
    pci.pPoolSizes = sizes;
    vkCreateDescriptorPool(ctx_.device(), &pci, nullptr, &passDescPool_);

    auto alloc = [&](VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = passDescPool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet s = VK_NULL_HANDLE;
        vkAllocateDescriptorSets(ctx_.device(), &ai, &s);
        return s;
    };

    const VkDevice dev = ctx_.device();
    const VkImageLayout depthRead = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;

    cullSet_ = alloc(cullPassLayout_);
    writeCombinedSampler(dev, cullSet_, 0, hiZ_.view, nearestClampSampler_);

    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        meshletCullSets_[i] = alloc(meshletCullPassLayout_);
        writeCombinedSampler(dev, meshletCullSets_[i], 0, hiZ_.view, nearestClampSampler_);
        writeBuffer(dev, meshletCullSets_[i], 1, meshMgr_.meshletBuffer(), VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeBuffer(dev, meshletCullSets_[i], 2, meshletJobBuf_[i].buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }

    hizSets_.resize(hizMipCount_);
    for (uint32_t m = 0; m < hizMipCount_; ++m) {
        hizSets_[m] = alloc(hizLayout_);
        if (m == 0) {
            writeCombinedSampler(dev, hizSets_[m], 0, gbDepth_.view, nearestClampSampler_, depthRead);
        } else {
            writeCombinedSampler(dev, hizSets_[m], 0, hiZMipViews_[m - 1], nearestClampSampler_);
        }
        writeStorageImage(dev, hizSets_[m], 1, hiZMipViews_[m]);
    }

    for (int p = 0; p < 3; ++p) {
        gtaoSets_[p] = alloc(gtaoPassLayout_);
        writeCombinedSampler(dev, gtaoSets_[p], 0, gbDepth_.view, nearestClampSampler_, depthRead);
        writeCombinedSampler(dev, gtaoSets_[p], 1, gbNormalRough_.view, nearestClampSampler_);
    }
    writeCombinedSampler(dev, gtaoSets_[0], 2, gtaoFinal_.view, linearClampSampler_);
    writeStorageImage(dev, gtaoSets_[0], 3, gtaoRaw_.view);
    writeCombinedSampler(dev, gtaoSets_[1], 2, gtaoRaw_.view, linearClampSampler_);
    writeStorageImage(dev, gtaoSets_[1], 3, gtaoTemp_.view);
    writeCombinedSampler(dev, gtaoSets_[2], 2, gtaoTemp_.view, linearClampSampler_);
    writeStorageImage(dev, gtaoSets_[2], 3, gtaoFinal_.view);

    ssgiSet_ = alloc(ssgiPassLayout_);
    writeCombinedSampler(dev, ssgiSet_, 0, gbDepth_.view, nearestClampSampler_, depthRead);
    writeCombinedSampler(dev, ssgiSet_, 1, gbNormalRough_.view, nearestClampSampler_);
    writeCombinedSampler(dev, ssgiSet_, 2, prevLit_.view, linearClampSampler_);
    writeCombinedSampler(dev, ssgiSet_, 3, gbMotion_.view, nearestClampSampler_);
    writeStorageImage(dev, ssgiSet_, 4, ssgi_.view);

    ssrSet_ = alloc(ssrPassLayout_);
    writeCombinedSampler(dev, ssrSet_, 0, gbDepth_.view, nearestClampSampler_, depthRead);
    writeCombinedSampler(dev, ssrSet_, 1, gbNormalRough_.view, nearestClampSampler_);
    writeCombinedSampler(dev, ssrSet_, 2, prevLit_.view, linearClampSampler_);
    writeCombinedSampler(dev, ssrSet_, 3, hiZ_.view, nearestClampSampler_);
    writeStorageImage(dev, ssrSet_, 4, ssr_.view);

    deferredSet_ = alloc(deferredPassLayout_);
    writeCombinedSampler(dev, deferredSet_, 0, gbAlbedoMetal_.view, nearestClampSampler_);
    writeCombinedSampler(dev, deferredSet_, 1, gbNormalRough_.view, nearestClampSampler_);
    writeCombinedSampler(dev, deferredSet_, 2, gbEmissiveAo_.view, nearestClampSampler_);
    writeCombinedSampler(dev, deferredSet_, 3, gbDepth_.view, nearestClampSampler_, depthRead);
    writeCombinedSampler(dev, deferredSet_, 4, gtaoFinal_.view, linearClampSampler_);
    writeCombinedSampler(dev, deferredSet_, 5, ssgi_.view, linearClampSampler_);
    writeCombinedSampler(dev, deferredSet_, 6, ssr_.view, linearClampSampler_);
    writeStorageImage(dev, deferredSet_, 7, hdrLit_.view);

    deferredRtSet_ = alloc(deferredRtPassLayout_);
    writeCombinedSampler(dev, deferredRtSet_, 0, gbAlbedoMetal_.view, nearestClampSampler_);
    writeCombinedSampler(dev, deferredRtSet_, 1, gbNormalRough_.view, nearestClampSampler_);
    writeCombinedSampler(dev, deferredRtSet_, 2, gbEmissiveAo_.view, nearestClampSampler_);
    writeCombinedSampler(dev, deferredRtSet_, 3, gbDepth_.view, nearestClampSampler_, depthRead);
    writeCombinedSampler(dev, deferredRtSet_, 4, gtaoFinal_.view, linearClampSampler_);
    writeCombinedSampler(dev, deferredRtSet_, 5, ssgi_.view, linearClampSampler_);
    writeCombinedSampler(dev, deferredRtSet_, 6, ssr_.view, linearClampSampler_);
    writeStorageImage(dev, deferredRtSet_, 7, hdrLit_.view);
    writeStorageImage(dev, deferredRtSet_, 8, rtGi_[0].view);
    writeStorageImage(dev, deferredRtSet_, 9, rtRefl_[0].view);

    // 3-pass À-trous RT denoise (0->1, 1->0, 0->1 + composite to hdrLit)
    for (int p = 0; p < 3; ++p) {
        const int src = p & 1;
        const int dst = 1 - src;
        rtDenoiseSets_[p] = alloc(rtDenoisePassLayout_);
        writeCombinedSampler(dev, rtDenoiseSets_[p], 0, gbAlbedoMetal_.view, nearestClampSampler_);
        writeCombinedSampler(dev, rtDenoiseSets_[p], 1, gbNormalRough_.view, nearestClampSampler_);
        writeCombinedSampler(dev, rtDenoiseSets_[p], 2, gbEmissiveAo_.view, nearestClampSampler_);
        writeCombinedSampler(dev, rtDenoiseSets_[p], 3, gbDepth_.view, nearestClampSampler_, depthRead);
        writeCombinedSampler(dev, rtDenoiseSets_[p], 4, gbMotion_.view, nearestClampSampler_);
        writeCombinedSampler(dev, rtDenoiseSets_[p], 5, rtGi_[src].view, nearestClampSampler_);
        writeCombinedSampler(dev, rtDenoiseSets_[p], 6, rtRefl_[src].view, nearestClampSampler_);
        writeStorageImage(dev, rtDenoiseSets_[p], 7, rtGi_[dst].view);
        writeStorageImage(dev, rtDenoiseSets_[p], 8, rtRefl_[dst].view);
        writeStorageImage(dev, rtDenoiseSets_[p], 9, hdrLit_.view);
    }

    waterSet_ = alloc(waterPassLayout_);
    writeCombinedSampler(dev, waterSet_, 0, waterRefract_.view, linearClampSampler_);
    writeCombinedSampler(dev, waterSet_, 1, gbDepth_.view, nearestClampSampler_, depthRead);

    dustSet_ = alloc(dustPassLayout_);
    writeCombinedSampler(dev, dustSet_, 0, gbDepth_.view, nearestClampSampler_, depthRead);

    volFogSet_ = alloc(volFogPassLayout_);
    writeCombinedSampler(dev, volFogSet_, 0, gbDepth_.view, nearestClampSampler_, depthRead);
    writeStorageImage(dev, volFogSet_, 1, volFog_.view);

    for (int p = 0; p < 2; ++p) {
        taaSets_[p] = alloc(taaPassLayout_);
        writeCombinedSampler(dev, taaSets_[p], 0, hdrLit_.view, linearClampSampler_);
        writeCombinedSampler(dev, taaSets_[p], 1, taaHistory_[1 - p].view, linearClampSampler_);
        writeCombinedSampler(dev, taaSets_[p], 2, gbMotion_.view, nearestClampSampler_);
        writeCombinedSampler(dev, taaSets_[p], 3, gbDepth_.view, nearestClampSampler_, depthRead);
        writeStorageImage(dev, taaSets_[p], 4, taaHistory_[p].view);

        tsrSets_[p] = alloc(taaPassLayout_);
        writeCombinedSampler(dev, tsrSets_[p], 0, hdrLit_.view, linearClampSampler_);
        writeCombinedSampler(dev, tsrSets_[p], 1, tsrHistory_[1 - p].view, linearClampSampler_);
        writeCombinedSampler(dev, tsrSets_[p], 2, gbMotion_.view, nearestClampSampler_);
        writeCombinedSampler(dev, tsrSets_[p], 3, gbDepth_.view, nearestClampSampler_, depthRead);
        writeStorageImage(dev, tsrSets_[p], 4, tsrHistory_[p].view);

        luminanceSets_[p] = alloc(luminanceLayout_);
        writeCombinedSampler(dev, luminanceSets_[p], 0, taaHistory_[p].view, linearClampSampler_);
        writeBuffer(dev, luminanceSets_[p], 1, exposureBuf_.buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

        luminanceTsrSets_[p] = alloc(luminanceLayout_);
        writeCombinedSampler(dev, luminanceTsrSets_[p], 0, tsrHistory_[p].view, linearClampSampler_);
        writeBuffer(dev, luminanceTsrSets_[p], 1, exposureBuf_.buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

        compositeSets_[p] = alloc(compositeLayout_);
        writeCombinedSampler(dev, compositeSets_[p], 0, taaHistory_[p].view, linearClampSampler_);
        writeCombinedSampler(dev, compositeSets_[p], 1, volFog_.view, linearClampSampler_);
        writeCombinedSampler(dev, compositeSets_[p], 2, bloomMips_[0].view, linearClampSampler_);
        writeBuffer(dev, compositeSets_[p], 3, exposureBuf_.buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeStorageImage(dev, compositeSets_[p], 4, ldrViewport_.view);

        compositeTsrSets_[p] = alloc(compositeLayout_);
        writeCombinedSampler(dev, compositeTsrSets_[p], 0, tsrHistory_[p].view, linearClampSampler_);
        writeCombinedSampler(dev, compositeTsrSets_[p], 1, volFog_.view, linearClampSampler_);
        writeCombinedSampler(dev, compositeTsrSets_[p], 2, bloomMips_[0].view, linearClampSampler_);
        writeBuffer(dev, compositeTsrSets_[p], 3, exposureBuf_.buffer, VK_WHOLE_SIZE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writeStorageImage(dev, compositeTsrSets_[p], 4, ldrViewport_.view);

        bloomDown0Sets_[p] = alloc(bloomLayout_);
        writeCombinedSampler(dev, bloomDown0Sets_[p], 0, taaHistory_[p].view, linearClampSampler_);
        writeStorageImage(dev, bloomDown0Sets_[p], 1, bloomMips_[0].view);

        bloomDown0TsrSets_[p] = alloc(bloomLayout_);
        writeCombinedSampler(dev, bloomDown0TsrSets_[p], 0, tsrHistory_[p].view, linearClampSampler_);
        writeStorageImage(dev, bloomDown0TsrSets_[p], 1, bloomMips_[0].view);
    }
    bloomDownSets_[0] = bloomDown0Sets_[0];
    for (uint32_t m = 1; m < kBloomMipCount; ++m) {
        bloomDownSets_[m] = alloc(bloomLayout_);
        writeStorageImage(dev, bloomDownSets_[m], 1, bloomMips_[m].view);
        writeCombinedSampler(dev, bloomDownSets_[m], 0, bloomMips_[m - 1].view, linearClampSampler_);
    }
    for (uint32_t m = 0; m < kBloomMipCount - 1; ++m) {
        bloomUpSets_[m] = alloc(bloomLayout_);
        writeCombinedSampler(dev, bloomUpSets_[m], 0, bloomMips_[m + 1].view, linearClampSampler_);
        writeStorageImage(dev, bloomUpSets_[m], 1, bloomMips_[m].view);
    }
}

void Renderer::uploadAssets(const AssetLibrary& assets) {
    meshMgr_.syncAssetLibrary(ctx_, assets);
    {
        const bool allDirty = meshMgr_.takeAllBlasDirty();
        auto dirtyMeshes = meshMgr_.takeDirtyBlasMeshes();
        if (allDirty || !dirtyMeshes.empty()) {
            // Invalidate foliage mesh-index cache whenever mega-buffer compacts or chunk meshes remesh
            cachedFoliageValid_ = false;
            if (allDirty) resetTemporal_ = true;
            if (rt_.isSupported()) {
                ctx_.waitIdle();
                if (allDirty) {
                    rt_.invalidateAllStaticBlas(ctx_);
                } else {
                    for (uint32_t mIdx : dirtyMeshes) {
                        rt_.invalidateStaticBlas(ctx_, mIdx);
                    }
                }
            }
        }
    }
}

MeshHandle Renderer::uploadMesh(const MeshData& mesh) {
    MeshHandle h = meshMgr_.uploadMesh(ctx_, mesh);
    meshMgr_.flushGpuBuffers(ctx_);
    return h;
}

TextureHandle Renderer::uploadTexture(const TextureData& tex) {
    return meshMgr_.uploadTexture(ctx_, tex);
}

MaterialHandle Renderer::registerMaterial(const MaterialDesc& mat) {
    MaterialHandle h = meshMgr_.registerMaterial(mat);
    meshMgr_.flushGpuBuffers(ctx_);
    return h;
}

bool Renderer::loadGltf(const std::string& path, Registry& registry, AssetLibrary& assets, EntityId parent) {
    return meshMgr_.loadGltf(ctx_, path, registry, assets, parent);
}

void Renderer::reloadShaders() {
    ctx_.waitIdle();
    iblBaker_.createPipelines(ctx_);
    if (createPipelines()) {
        HELIOS_INFO("Renderer", "All Helios 3.0 shader pipelines reloaded.");
    }
    iblBaker_.invalidate();
    resetTemporalHistory();
}

void Renderer::resetTemporalHistory() {
    resetTemporal_ = true;
    hasTaaHistory_ = false;
    hasTsrHistory_ = false;
    hasPrevLit_ = false;
    hasHiZ_ = false;
}

void Renderer::rebuildIBL() {
    iblBaker_.invalidate();
}

void Renderer::captureNextFrame(const std::string& outputPath) {
    screenshotPath_ = outputPath;
    screenshotPending_ = true;
}

void Renderer::computeCascades(const CameraState& camera, float aspect, const glm::vec3& sunDir,
                               glm::mat4 outViewProj[gpu::kMaxCascades], glm::vec4& outSplits) const {
    const float nearZ = std::max(camera.nearPlane, 0.05f);
    const float farZ = std::min(camera.farPlane, 120.0f);
    const float lambda = 0.78f;
    float splits[gpu::kMaxCascades]{};
    for (uint32_t i = 0; i < gpu::kMaxCascades; ++i) {
        const float p = static_cast<float>(i + 1) / static_cast<float>(gpu::kMaxCascades);
        const float logS = nearZ * std::pow(farZ / nearZ, p);
        const float linS = nearZ + (farZ - nearZ) * p;
        splits[i] = linS + lambda * (logS - linS);
    }
    outSplits = glm::vec4(splits[0], splits[1], splits[2], splits[3]);

    const glm::mat4 camView = glm::lookAtRH(camera.position, camera.position + camera.forward, camera.up);
    const glm::vec3 lightDir = glm::normalize(sunDir);
    const glm::vec3 upRef = (std::abs(lightDir.y) > 0.96f) ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);

    float prevSplit = nearZ;
    for (uint32_t c = 0; c < gpu::kMaxCascades; ++c) {
        const float curSplit = splits[c];
        const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(camera.fovDeg), aspect, prevSplit, curSplit);
        const glm::mat4 invVP = glm::inverse(proj * camView);

        glm::vec3 corners[8];
        glm::vec3 center(0.0f);
        int idx = 0;
        for (int z = 0; z < 2; ++z) {
            for (int y = 0; y < 2; ++y) {
                for (int x = 0; x < 2; ++x) {
                    const glm::vec4 pt = invVP * glm::vec4(
                        x ? 1.0f : -1.0f, y ? 1.0f : -1.0f, z ? 1.0f : 0.0f, 1.0f);
                    corners[idx] = glm::vec3(pt) / pt.w;
                    center += corners[idx++];
                }
            }
        }
        center /= 8.0f;

        float radius = 0.0f;
        for (int i = 0; i < 8; ++i) {
            radius = std::max(radius, glm::length(corners[i] - center));
        }
        radius = std::ceil(radius * 16.0f) / 16.0f;

        const glm::mat4 rawLightView = glm::lookAtRH(center + lightDir * (radius + 60.0f), center, upRef);
        const float worldUnitsPerTexel = (radius * 2.0f) / static_cast<float>(std::max(shadowMapRes_, 256u));
        glm::vec3 centerLS = glm::vec3(rawLightView * glm::vec4(center, 1.0f));
        centerLS.x = std::floor(centerLS.x / worldUnitsPerTexel) * worldUnitsPerTexel;
        centerLS.y = std::floor(centerLS.y / worldUnitsPerTexel) * worldUnitsPerTexel;
        const glm::vec3 snappedCenter = glm::vec3(glm::inverse(rawLightView) * glm::vec4(centerLS, 1.0f));

        const glm::mat4 lightView = glm::lookAtRH(snappedCenter + lightDir * (radius + 60.0f), snappedCenter, upRef);
        glm::mat4 lightProj = glm::orthoRH_ZO(-radius, radius, -radius, radius, 0.1f, radius * 2.0f + 140.0f);
        lightProj[1][1] *= -1.0f;
        outViewProj[c] = lightProj * lightView;

        prevSplit = curSplit;
    }
}

void Renderer::drawHudOverlay(uint32_t vpW, uint32_t vpH) const {
    if (hudItems_.empty()) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (!dl) return;
    const float fw = static_cast<float>(std::max(vpW, 1u));
    const float fh = static_cast<float>(std::max(vpH, 1u));
    for (const auto& it : hudItems_) {
        const bool norm = (std::abs(it.x) <= 1.5f && std::abs(it.y) <= 1.5f);
        const float px = norm ? it.x * fw : it.x;
        const float py = norm ? it.y * fh : it.y;
        const ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(it.color.r, it.color.g, it.color.b, it.color.a));
        if (it.isText) {
            const float fontSize = ImGui::GetFontSize() * std::max(it.scale, 0.5f);
            dl->AddText(nullptr, fontSize, ImVec2(px + 1.0f, py + 1.0f), IM_COL32(0, 0, 0, 175), it.text.c_str());
            dl->AddText(nullptr, fontSize, ImVec2(px, py), col, it.text.c_str());
        } else {
            const float pw = norm ? it.w * fw : it.w;
            const float ph = norm ? it.h * fh : it.h;
            dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph), col, 4.0f);
        }
    }
}

void Renderer::renderFrame(
    Registry& registry,
    const AssetLibrary& assets,
    const CameraState& camera,
    RenderSettings& settings,
    EditorState& editor,
    FrameStats& stats,
    float dt,
    float totalTime,
    const ImGuiDrawCallback& imguiDrawFn) {
    if (!initialized_ || !window_) return;

    // Skip rendering completely while window is minimized (0x0 framebuffer)
    if (window_->isMinimized() || window_->width() == 0 || window_->height() == 0) {
        return;
    }

    if (pendingResize_ || window_->wasResized()) {
        const uint32_t w = pendingResize_ ? pendingResizeW_ : window_->width();
        const uint32_t h = pendingResize_ ? pendingResizeH_ : window_->height();
        pendingResize_ = false;
        window_->clearResized();
        if (w > 0 && h > 0) {
            ctx_.recreateSwapchain(w, h, settings.vsync);
            resetTemporalHistory();
        }
    }
    if (ctx_.swapchainExtent().width == 0 || ctx_.swapchainExtent().height == 0) return;

    if (settings.vsync != ctx_.vsync()) {
        ctx_.recreateSwapchain(ctx_.swapchainExtent().width, ctx_.swapchainExtent().height, settings.vsync);
    }

    if (settings.dynamicRes && smoothedGpuMs_ > 0.1f) {
        dynResCooldown_ -= dt;
        if (dynResCooldown_ <= 0.0f) {
            const float budget = 1000.0f / std::max(settings.targetFps, 30.0f);
            float nextScale = settings.renderScale;
            if (smoothedGpuMs_ > budget * 1.06f) nextScale -= 0.05f;
            else if (smoothedGpuMs_ < budget * 0.78f) nextScale += 0.05f;
            nextScale = std::round(std::clamp(nextScale, 0.5f, 1.0f) * 20.0f) / 20.0f;
            if (std::abs(nextScale - settings.renderScale) > 0.001f) {
                settings.renderScale = nextScale;
                dynResCooldown_ = 0.5f;
            }
        }
    }

    uint32_t desiredOutW = ctx_.swapchainExtent().width;
    uint32_t desiredOutH = ctx_.swapchainExtent().height;
    if (editor.showEditorUI && editor.viewportSize.x >= 64.0f && editor.viewportSize.y >= 64.0f) {
        desiredOutW = static_cast<uint32_t>(editor.viewportSize.x);
        desiredOutH = static_cast<uint32_t>(editor.viewportSize.y);
    }
    const float clampedScale = std::clamp(settings.renderScale, 0.5f, 1.0f);
    const uint32_t desiredRenW = std::max(64u, static_cast<uint32_t>(std::round(desiredOutW * clampedScale)));
    const uint32_t desiredRenH = std::max(64u, static_cast<uint32_t>(std::round(desiredOutH * clampedScale)));

    if (desiredOutW != outputW_ || desiredOutH != outputH_ || desiredRenW != renderW_ || desiredRenH != renderH_) {
        ctx_.waitIdle();
        destroyRenderTargets();
        if (!createRenderTargets(desiredRenW, desiredRenH, desiredOutW, desiredOutH)) {
            return;
        }
    }
    editor.viewportTextureId = getViewportTextureId();

    meshMgr_.syncAssetLibrary(ctx_, assets);
    {
        const bool allDirty = meshMgr_.takeAllBlasDirty();
        auto dirtyMeshes = meshMgr_.takeDirtyBlasMeshes();
        if (allDirty || !dirtyMeshes.empty()) {
            // Invalidate foliage mesh-index cache whenever mega-buffer compacts or chunk meshes remesh
            cachedFoliageValid_ = false;
            if (allDirty) resetTemporal_ = true;
            if (rt_.isSupported()) {
                ctx_.waitIdle();
                if (allDirty) {
                    rt_.invalidateAllStaticBlas(ctx_);
                } else {
                    for (uint32_t mIdx : dirtyMeshes) {
                        rt_.invalidateStaticBlas(ctx_, mIdx);
                    }
                }
            }
        }
    }

    const bool useRt = rt_.isSupported() && settings.rayTracingEnabled && deferredRtPipe_ && rtDenoisePipe_;
    if (useRt != prevUseRt_ || settings.upscalerMode != prevUpscalerMode_) {
        resetTemporal_ = true;
        prevUseRt_ = useRt;
        prevUpscalerMode_ = settings.upscalerMode;
    }
    // Adaptive shadow map sizing BEFORE acquire/resetFence so ctx_.waitIdle() / failure never deadlocks frame.inFlight
    const uint32_t desiredShadowRes = (useRt && settings.rtShadows) ? 2048u : gpu::kShadowMapSize;
    if (desiredShadowRes != shadowMapRes_) {
        ctx_.waitIdle();
        if (!createShadowMap(desiredShadowRes)) {
            return;
        }
    }

    const uint32_t fIdx = frameSlot_;
    auto& frame = ctx_.frame(fIdx);
    vkWaitForFences(ctx_.device(), 1, &frame.inFlight, VK_TRUE, UINT64_MAX);
    ctx_.readBackTimestamps(fIdx);
    {
        float gpuMs = 0.0f;
        ctx_.recordFrameStats(fIdx, stats.passTimingsMs, gpuMs);
        stats.gpuTimeMs = gpuMs;
        if (gpuMs > 0.01f) {
            smoothedGpuMs_ = (smoothedGpuMs_ == 0.0f) ? gpuMs : (smoothedGpuMs_ * 0.9f + gpuMs * 0.1f);
        }
        uint32_t readCounts[gpu::kMaxDrawLists]{};
        if (drawCountReadback_[fIdx].mapped) {
            std::memcpy(readCounts, drawCountReadback_[fIdx].mapped, sizeof(readCounts));
        }
        lastVisibleDraws_ = readCounts[0];
    }

    uint32_t imageIndex = 0;
    VkResult acqRes = vkAcquireNextImageKHR(
        ctx_.device(), ctx_.swapchain(), UINT64_MAX, frame.imageAvailable, VK_NULL_HANDLE, &imageIndex);
    if (acqRes == VK_ERROR_OUT_OF_DATE_KHR || acqRes == VK_ERROR_SURFACE_LOST_KHR) {
        ctx_.recreateSwapchain(ctx_.swapchainExtent().width, ctx_.swapchainExtent().height, settings.vsync);
        return;
    }
    if (acqRes != VK_SUCCESS && acqRes != VK_SUBOPTIMAL_KHR) {
        HELIOS_ERROR("Vulkan", "vkAcquireNextImageKHR failed ({})", static_cast<int>(acqRes));
        return;
    }
    vkResetFences(ctx_.device(), 1, &frame.inFlight);

    const float camJump = glm::length(camera.position - prevCamPos_);
    const float fwdLen = glm::length(camera.forward);
    const glm::vec3 safeFwd = (fwdLen > 1e-5f && std::isfinite(fwdLen))
        ? (camera.forward / fwdLen)
        : glm::vec3(0.0f, 0.0f, -1.0f);
    if (camera.teleported || !std::isfinite(camJump) || camJump > 6.0f || glm::dot(safeFwd, prevCamDir_) < 0.25f) {
        resetTemporal_ = true;
    }
    prevCamPos_ = camera.position;
    prevCamDir_ = safeFwd;

    const float aspect = static_cast<float>(renderW_) / static_cast<float>(std::max(renderH_, 1u));
    const glm::mat4 view = glm::lookAtRH(camera.position, camera.position + camera.forward, camera.up);
    glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(camera.fovDeg), aspect, camera.nearPlane, camera.farPlane);
    proj[1][1] *= -1.0f;

    glm::vec2 jitterUV(0.0f);
    glm::mat4 projJittered = proj;
    if (settings.taaEnabled && !settings.wireframe && settings.upscalerMode != 2) {
        const uint32_t hIdx = static_cast<uint32_t>((frameCounter_ % 16) + 1);
        const float jx = (halton(hIdx, 2) - 0.5f);
        const float jy = (halton(hIdx, 3) - 0.5f);
        jitterUV = glm::vec2(jx / static_cast<float>(renderW_), jy / static_cast<float>(renderH_));
        projJittered[2][0] += jx * 2.0f / static_cast<float>(renderW_);
        projJittered[2][1] += jy * 2.0f / static_cast<float>(renderH_);
    }

    const glm::mat4 unjitteredVP = proj * view;
    const glm::mat4 viewProj = projJittered * view;
    if (frameCounter_ == 0 || resetTemporal_) {
        prevUnjitteredViewProj_ = unjitteredVP;
        prevJitterUV_ = jitterUV;
    }

    editor.activeView = view;
    editor.activeProj = proj;
    editor.activeCamPos = camera.position;
    editor.activeCamNear = camera.nearPlane;
    editor.activeCamFar = camera.farPlane;

    const glm::vec3 sunDir = computeSunDirection(settings.timeOfDay, settings.sunAzimuth);
    const float sunElev = sunDir.y;
    const float warmFactor = glm::clamp(1.0f - (sunElev / 0.55f), 0.0f, 1.0f);
    const glm::vec3 noonColor(1.0f, 0.97f, 0.92f);
    const glm::vec3 sunsetColor(1.0f, 0.48f, 0.18f);
    const glm::vec3 sunColor = glm::mix(noonColor, sunsetColor, warmFactor * warmFactor);
    const float dayVisibility = glm::smoothstep(-0.08f, 0.14f, sunElev);

    const bool useClustered = (clusterCullPipe_ != VK_NULL_HANDLE) && settings.clusteredLighting;
    const bool useMeshlets = (meshletCullPipe_ != VK_NULL_HANDLE) && settings.meshletCulling && !settings.wireframe;
    const bool useTsr = (tsrPipe_ != VK_NULL_HANDLE) && (settings.upscalerMode == 1 || settings.upscalerMode == 2) && !settings.wireframe;

    const uint64_t vbAddr = rt_.isSupported() ? ctx_.getBufferDeviceAddress(meshMgr_.vertexBuffer()) : 0;
    const uint64_t ibAddr = rt_.isSupported() ? ctx_.getBufferDeviceAddress(meshMgr_.indexBuffer()) : 0;

    // Gather ECS renderable instances, skinned rigs & RT instances (reusing persistent vectors to eliminate per-frame heap allocs)
    auto& instances = frameInstances_;
    auto& meshletJobs = frameMeshletJobs_;
    auto& rtInstances = frameRtInstances_;
    instances.clear();
    meshletJobs.clear();
    rtInstances.clear();
    if (instances.capacity() < registry.entityCount()) instances.reserve(registry.entityCount() + 64);
    waterItems_.clear();
    skinnedDraws_.clear();
    lodDraws_.clear();
    uint64_t totalTris = 0;

    uint32_t dynVertCursor = MeshManager::kDynamicVertexBase;
    uint32_t skinSlot = 0;
    uint32_t lodDowngrades = 0;
    auto* boneDst = static_cast<glm::mat4*>(boneMatrixBuf_[fIdx].mapped);

    registry.each<MeshRendererComponent>([&](EntityId ent, MeshRendererComponent& mr) {
        if (!mr.visible) return;
        const auto* tc = registry.tryGet<TransformComponent>(ent);
        if (!tc) return;

        int32_t mIdx = -1;
        if (mr.meshHandle > 0 && mr.meshHandle <= meshMgr_.meshCount() &&
            (mr.meshName.empty() || meshMgr_.meshName(mr.meshHandle - 1) == mr.meshName)) {
            mIdx = static_cast<int32_t>(mr.meshHandle - 1);
        } else {
            mIdx = meshMgr_.findMeshIndex(mr.meshName);
            if (mIdx >= 0) mr.meshHandle = static_cast<uint32_t>(mIdx + 1);
        }
        const MeshAllocation* alloc = (mIdx >= 0) ? meshMgr_.getMeshAlloc(static_cast<uint32_t>(mIdx)) : nullptr;
        if (!alloc || alloc->indexCount == 0 || alloc->vertexCount == 0) return;

        int32_t matIdx = -1;
        if (mr.materialHandle > 0 && mr.materialHandle <= meshMgr_.materialCount() &&
            (mr.materialName.empty() || meshMgr_.materialName(mr.materialHandle - 1) == mr.materialName)) {
            matIdx = static_cast<int32_t>(mr.materialHandle - 1);
        } else {
            matIdx = meshMgr_.findMaterialIndex(mr.materialName);
            if (matIdx >= 0) mr.materialHandle = static_cast<uint32_t>(matIdx + 1);
        }
        if (matIdx < 0 || static_cast<uint32_t>(matIdx) >= meshMgr_.materialCount()) matIdx = 0;

        const bool isWater = (meshMgr_.gpuMaterials()[matIdx].flags & gpu::kMatIsWater) != 0;
        if (isWater) {
            waterItems_.push_back({static_cast<uint32_t>(mIdx), ent, tc->world});
        }
        if (instances.size() >= gpu::kMaxInstances) return;

        uint32_t activeMeshIdx = static_cast<uint32_t>(mIdx);
        const MeshAllocation* activeAlloc = alloc;
        if (!isWater && alloc->lodCount > 1 && !alloc->hasSkinning) {
            const glm::vec3 worldCenter = glm::vec3(tc->world * glm::vec4(alloc->sphere.center, 1.0f));
            const float camDist = glm::length(worldCenter - camera.position);
            uint32_t chosenLod = 0;
            if (alloc->lodCount > 2 && camDist >= alloc->lodDistances[2]) chosenLod = 2;
            else if (camDist >= alloc->lodDistances[1]) chosenLod = 1;
            if (chosenLod > 0) {
                activeMeshIdx = alloc->lodMeshInfoSlot[chosenLod];
                activeAlloc = meshMgr_.getMeshAlloc(activeMeshIdx);
                if (!activeAlloc) {
                    activeMeshIdx = static_cast<uint32_t>(mIdx);
                    activeAlloc = alloc;
                } else {
                    ++lodDowngrades;
                }
            }
        }

        const uint32_t instIdx = static_cast<uint32_t>(instances.size());
        gpu::GpuInstance gi{};
        gi.model = tc->world;
        gi.prevModel = (resetTemporal_ || frameCounter_ == 0) ? tc->world : tc->prevWorld;
        gi.albedoTint = mr.albedoTint;
        gi.roughnessMul = mr.roughnessMul;
        gi.metallicMul = mr.metallicMul;
        gi.emissiveMul = mr.emissiveMul;
        gi.meshIndex = activeMeshIdx;
        gi.materialIndex = static_cast<uint32_t>(matIdx);
        gi.entityId = ent;
        gi.flags = gpu::kInstVisible;
        if (mr.castShadows && !isWater) gi.flags |= gpu::kInstCastShadow;
        if (isWater) gi.flags |= gpu::kInstIsWater | gpu::kInstNoCull;

        // Check compute vertex skinning
        bool isSkinned = false;
        const auto* skel = registry.tryGet<SkeletonComponent>(ent);
        if (skel && alloc->hasSkinning && !skel->finalSkinMatrices.empty() &&
            skinningPipe_ && skinSlot < gpu::kMaxSkinnedEntities &&
            dynVertCursor + alloc->vertexCount <= (MeshManager::kVertexBufferBytes / sizeof(gpu::Vertex))) {
            const uint32_t boneCount = std::min<uint32_t>(static_cast<uint32_t>(skel->finalSkinMatrices.size()), gpu::kMaxSkinBones);
            const uint32_t boneOff = skinSlot * gpu::kMaxSkinBones;
            std::memcpy(boneDst + boneOff, skel->finalSkinMatrices.data(), boneCount * sizeof(glm::mat4));

            const uint32_t gpuMeshSlot = MeshManager::kMaxStaticMeshes + skinSlot;
            gpu::GpuMeshInfo dInfo{};
            dInfo.sphereBounds = glm::vec4(alloc->sphere.center, alloc->sphere.radius * 1.4f);
            dInfo.aabbMin = glm::vec4(alloc->bounds.min - glm::vec3(0.5f), 0.0f);
            dInfo.aabbMax = glm::vec4(alloc->bounds.max + glm::vec3(0.5f), 0.0f);
            dInfo.indexCount = alloc->indexCount;
            dInfo.firstIndex = alloc->firstIndex;
            dInfo.vertexOffset = static_cast<int32_t>(dynVertCursor);
            dInfo.flags = 1u;
            dInfo.vertexCount = alloc->vertexCount;
            meshMgr_.setDynamicMeshInfo(skinSlot, dInfo);

            gi.meshIndex = gpuMeshSlot;
            gi.flags |= gpu::kInstSkinned | gpu::kInstNoCull;

            skinnedDraws_.push_back({
                instIdx, static_cast<uint32_t>(mIdx), skinSlot, dynVertCursor,
                alloc->vertexCount, alloc->indexCount, alloc->firstIndex,
                boneOff, boneCount, alloc->skinAttrOffset, alloc->vertexOffset,
                mr.castShadows && !isWater, tc->world
            });
            dynVertCursor += alloc->vertexCount;
            ++skinSlot;
            isSkinned = true;
        }

        instances.push_back(gi);
        totalTris += activeAlloc->indexCount / 3;

        if (!isWater) {
            if (!isSkinned && useMeshlets && activeMeshIdx == static_cast<uint32_t>(mIdx) && alloc->meshletCount > 0) {
                for (uint32_t m = 0; m < alloc->meshletCount; ++m) {
                    if (meshletJobs.size() < gpu::kMaxMeshletJobs) {
                        meshletJobs.push_back({instIdx, alloc->firstMeshlet + m});
                    }
                }
            } else if (!isSkinned && useMeshlets && activeMeshIdx != static_cast<uint32_t>(mIdx)) {
                lodDraws_.push_back({instIdx, activeAlloc->indexCount, activeAlloc->firstIndex, activeAlloc->vertexOffset});
            }
            if (useRt && !isSkinned) {
                const uint64_t blasAddr = rt_.ensureStaticBlas(
                    ctx_, activeMeshIdx, vbAddr, ibAddr,
                    activeAlloc->vertexCount, activeAlloc->vertexOffset, activeAlloc->indexCount, activeAlloc->firstIndex);
                if (blasAddr != 0) {
                    const uint32_t mask = (gi.flags & gpu::kInstCastShadow) ? 0x03u : 0x02u;
                    rtInstances.push_back({blasAddr, tc->world, instIdx, mask});
                }
            }
        }
    });

    lastSkinnedCount_ = skinSlot;
    lastLodDowngrades_ = lodDowngrades;
    lastTotalInstances_ = static_cast<uint32_t>(instances.size());
    lastTotalTriangles_ = totalTris;
    lastClusterCount_ = static_cast<uint32_t>(meshletJobs.size());

    if (!instances.empty()) {
        instanceBuf_[fIdx].upload(instances.data(), instances.size() * sizeof(gpu::GpuInstance));
    }
    if (!meshletJobs.empty()) {
        meshletJobBuf_[fIdx].upload(meshletJobs.data(), meshletJobs.size() * sizeof(gpu::GpuMeshletJob));
    }

    // Gather GPU-instanced Foliage batches (cached + frustum/distance culled to keep CPU < 0.1ms)
    foliageBatches_.clear();
    uint32_t foliageCursor = 0;
    if (settings.foliageEnabled) {
        uint64_t sig = 14695981039346656037ULL;
        auto mixHash = [&](uint64_t v) { sig = (sig ^ v) * 1099511628211ULL; };
        mixHash(static_cast<uint64_t>(settings.foliageEnabled ? 1 : 0));
        registry.each<FoliageComponent>([&](EntityId ent, FoliageComponent& fc) {
            mixHash(ent);
            mixHash(fc.gpuVersion);
            mixHash(fc.instances.size());
            mixHash(fc.castShadows ? 1u : 0u);
            if (const auto* tc = registry.tryGet<TransformComponent>(ent)) {
                uint32_t px, py, pz;
                std::memcpy(&px, &tc->world[3].x, 4);
                std::memcpy(&py, &tc->world[3].y, 4);
                std::memcpy(&pz, &tc->world[3].z, 4);
                mixHash(px); mixHash(py); mixHash(pz);
            }
        });

        const glm::vec3 camPos = camera.position;
        const glm::vec3 camDir = glm::normalize(camera.forward);
        const bool camMoved = glm::dot(camPos - cachedFoliageCamPos_, camPos - cachedFoliageCamPos_) > (0.15f * 0.15f) ||
                              glm::dot(camDir, cachedFoliageCamDir_) < 0.99996f;
        const bool needRebuild = !cachedFoliageValid_ || sig != cachedFoliageSig_ || camMoved;

        if (needRebuild) {
            cachedFoliage_.clear();
            cachedFoliageBatches_.clear();
            cachedFoliageTris_ = 0;

            // Extract 6 inward-pointing frustum planes from unjittered VP
            glm::vec4 fPlanes[6];
            const glm::mat4& vp = unjitteredVP;
            const glm::vec4 r0(vp[0][0], vp[1][0], vp[2][0], vp[3][0]);
            const glm::vec4 r1(vp[0][1], vp[1][1], vp[2][1], vp[3][1]);
            const glm::vec4 r2(vp[0][2], vp[1][2], vp[2][2], vp[3][2]);
            const glm::vec4 r3(vp[0][3], vp[1][3], vp[2][3], vp[3][3]);
            fPlanes[0] = r3 + r0;
            fPlanes[1] = r3 - r0;
            fPlanes[2] = r3 + r1;
            fPlanes[3] = r3 - r1;
            fPlanes[4] = r2;
            fPlanes[5] = r3 - r2;
            for (int p = 0; p < 6; ++p) {
                const float len = glm::length(glm::vec3(fPlanes[p]));
                if (len > 1e-6f) fPlanes[p] /= len;
            }

            const float cx = camPos.x, cy = camPos.y, cz = camPos.z;
            registry.each<FoliageComponent>([&](EntityId ent, FoliageComponent& fc) {
                if (fc.instances.empty()) return;
                const auto* tc = registry.tryGet<TransformComponent>(ent);
                const glm::mat4 baseModel = tc ? tc->world : glm::mat4(1.0f);
                const bool isIdentity = !tc ||
                    (baseModel[0] == glm::vec4(1, 0, 0, 0) && baseModel[1] == glm::vec4(0, 1, 0, 0) &&
                     baseModel[2] == glm::vec4(0, 0, 1, 0) && baseModel[3] == glm::vec4(0, 0, 0, 1));
                const int32_t mIdx = meshMgr_.findMeshIndex(fc.meshName);
                if (mIdx < 0) return;
                const MeshAllocation* alloc = meshMgr_.getMeshAlloc(static_cast<uint32_t>(mIdx));
                if (!alloc) return;
                int32_t matIdx = meshMgr_.findMaterialIndex(fc.materialName);
                if (matIdx < 0) matIdx = 0;

                const float maxDist = fc.castShadows ? 240.0f : 125.0f;
                const float maxDistSq = maxDist * maxDist;
                // Keep shadow-casting trees even slightly off-screen so RT/CSM leaf shadows never vanish
                const bool frustumCull = !fc.castShadows;
                const float boundR = fc.castShadows ? 9.0f : 2.0f;
                const uint32_t startOffset = static_cast<uint32_t>(cachedFoliage_.size());
                uint32_t written = 0;

                for (const auto& lm : fc.instances) {
                    if (cachedFoliage_.size() >= gpu::kMaxFoliageInstances) break;
                    const float wx = isIdentity ? lm[3].x : (baseModel[0].x * lm[3].x + baseModel[1].x * lm[3].y + baseModel[2].x * lm[3].z + baseModel[3].x);
                    const float wy = isIdentity ? lm[3].y : (baseModel[0].y * lm[3].x + baseModel[1].y * lm[3].y + baseModel[2].y * lm[3].z + baseModel[3].y);
                    const float wz = isIdentity ? lm[3].z : (baseModel[0].z * lm[3].x + baseModel[1].z * lm[3].y + baseModel[2].z * lm[3].z + baseModel[3].z);
                    const float dx = wx - cx, dy = wy - cy, dz = wz - cz;
                    if (dx * dx + dy * dy + dz * dz > maxDistSq) continue;

                    if (frustumCull) {
                        bool inside = true;
                        for (int p = 0; p < 6; ++p) {
                            if (fPlanes[p].x * wx + fPlanes[p].y * wy + fPlanes[p].z * wz + fPlanes[p].w < -boundR) {
                                inside = false;
                                break;
                            }
                        }
                        if (!inside) continue;
                    }

                    gpu::GpuFoliageInstance dst{};
                    dst.model = isIdentity ? lm : (baseModel * lm);
                    dst.windStrength = fc.windStrength;
                    dst.materialIndex = static_cast<uint32_t>(matIdx);
                    dst.entityId = ent;
                    dst.flags = fc.castShadows ? 1u : 0u;
                    cachedFoliage_.push_back(dst);
                    ++written;
                }
                if (written > 0) {
                    cachedFoliageBatches_.push_back({static_cast<uint32_t>(mIdx), startOffset, written, fc.castShadows});
                    cachedFoliageTris_ += static_cast<uint64_t>(alloc->indexCount / 3) * written;
                }
            });

            cachedFoliageSig_ = sig;
            cachedFoliageCamPos_ = camPos;
            cachedFoliageCamDir_ = camDir;
            cachedFoliageValid_ = true;
            ++foliageCacheGen_;
        }

        if (foliageUploadedGen_[fIdx] != foliageCacheGen_) {
            if (!cachedFoliage_.empty()) {
                std::memcpy(foliageBuf_[fIdx].mapped, cachedFoliage_.data(),
                            cachedFoliage_.size() * sizeof(gpu::GpuFoliageInstance));
            }
            foliageUploadedGen_[fIdx] = foliageCacheGen_;
        }

        foliageBatches_ = cachedFoliageBatches_;
        foliageCursor = static_cast<uint32_t>(cachedFoliage_.size());
        lastTotalTriangles_ += cachedFoliageTris_;
    } else {
        cachedFoliageValid_ = false;
    }
    lastFoliageCount_ = foliageCursor;

    // Gather ECS dynamic lights (up to 512) reusing persistent vector
    auto& lights = frameLights_;
    lights.clear();
    if (lights.capacity() < 64) lights.reserve(64);
    registry.each<LightComponent>([&](EntityId ent, LightComponent& lc) {
        if (lc.type == LightType::Directional) return;
        if (lights.size() >= gpu::kMaxLights) return;
        const auto* tc = registry.tryGet<TransformComponent>(ent);
        if (!tc) return;
        gpu::GpuLight gl{};
        gl.positionType = glm::vec4(tc->worldPosition(), static_cast<float>(static_cast<uint32_t>(lc.type)));
        gl.colorIntensity = glm::vec4(lc.color, lc.intensity);
        gl.directionRange = glm::vec4(glm::normalize(tc->forward()), lc.range);
        gl.spotAngles = glm::vec4(std::cos(lc.innerCone), std::cos(lc.outerCone), lc.castShadows ? 1.0f : 0.0f, 0.0f);
        lights.push_back(gl);
    });
    if (!lights.empty()) {
        lightBuf_[fIdx].upload(lights.data(), lights.size() * sizeof(gpu::GpuLight));
    }

    // Fill FrameUBO
    gpu::FrameUBO ubo{};
    ubo.view = view;
    ubo.proj = proj;
    ubo.projJittered = projJittered;
    ubo.viewProj = viewProj;
    ubo.invView = glm::inverse(view);
    ubo.invProj = glm::inverse(projJittered);
    ubo.invViewProj = glm::inverse(viewProj);
    ubo.prevViewProj = prevUnjitteredViewProj_;
    ubo.unjitteredViewProj = unjitteredVP;
    computeCascades(camera, aspect, sunDir, ubo.cascadeViewProj, ubo.cascadeSplits);

    ubo.cameraPos = glm::vec4(camera.position, camera.nearPlane);
    ubo.cameraDir = glm::vec4(glm::normalize(camera.forward), camera.farPlane);
    ubo.renderSize = glm::vec4(static_cast<float>(renderW_), static_cast<float>(renderH_),
                               1.0f / static_cast<float>(renderW_), 1.0f / static_cast<float>(renderH_));
    ubo.outputSize = glm::vec4(static_cast<float>(outputW_), static_cast<float>(outputH_),
                               1.0f / static_cast<float>(outputW_), 1.0f / static_cast<float>(outputH_));
    ubo.jitter = glm::vec4(jitterUV, prevJitterUV_);
    ubo.sunDir = glm::vec4(sunDir, settings.sunIntensity * std::max(dayVisibility, 0.05f));
    ubo.sunColor = glm::vec4(sunColor, settings.timeOfDay);
    ubo.skyTint = glm::vec4(settings.skyTint, settings.waterLevel);
    ubo.fogParams = glm::vec4(settings.fogDensity, settings.fogHeightFalloff, settings.volumetricIntensity, totalTime);
    ubo.postParams = glm::vec4(settings.gtaoStrength, settings.ssgiStrength, settings.ssrStrength, settings.bloomIntensity);
    ubo.exposureParams = glm::vec4(settings.exposureBias, dt, static_cast<float>(frameCounter_),
                                   settings.iblEnabled ? 1.0f : 0.0f);
    ubo.lightCount = static_cast<uint32_t>(lights.size());
    ubo.materialCount = meshMgr_.materialCount();
    ubo.instanceCount = static_cast<uint32_t>(instances.size());
    ubo.meshCount = skinnedDraws_.empty() ? meshMgr_.meshCount() : gpu::kMaxMeshes;

    uint32_t flags = 0;
    if (settings.shadowsEnabled) flags |= gpu::kFlagShadowsEnabled;
    if (settings.iblEnabled) flags |= gpu::kFlagIblEnabled;
    if (settings.fogEnabled) flags |= gpu::kFlagFogEnabled;
    if (settings.taaEnabled && !settings.wireframe) flags |= gpu::kFlagTaaEnabled;
    if (settings.autoExposure) flags |= gpu::kFlagAutoExposure;
    if (settings.showDebugBounds) flags |= gpu::kFlagDebugBounds;
    if (resetTemporal_) flags |= gpu::kFlagCameraReset;
    if (useRt) flags |= gpu::kFlagRtEnabled;
    if (useRt && settings.rtShadows) flags |= gpu::kFlagRtShadows;
    if (useRt && settings.rtReflections) flags |= gpu::kFlagRtReflections;
    if (useRt && settings.rtGi) flags |= gpu::kFlagRtGi;
    if (useClustered) flags |= gpu::kFlagClustered;
    if (useMeshlets) flags |= gpu::kFlagMeshlets;
    if (settings.foliageEnabled) flags |= gpu::kFlagFoliage;
    ubo.flags = flags;
    ubo.tonemapMode = static_cast<uint32_t>(std::clamp(settings.tonemapMode, 0, 1));

    const float windRad = glm::radians(settings.windDirectionDeg);
    ubo.windParams = glm::vec4(std::cos(windRad), std::sin(windRad), settings.windSpeed,
                               settings.foliageEnabled ? 1.0f : 0.0f);
    ubo.clusterParams = glm::uvec4(gpu::kClusterX, gpu::kClusterY, gpu::kClusterZ, gpu::kMaxLightsPerCluster);
    ubo.upscalerMode = static_cast<uint32_t>(std::clamp(settings.upscalerMode, 0, 2));
    ubo.meshletJobCount = static_cast<uint32_t>(meshletJobs.size());
    ubo.foliageCount = foliageCursor;
    ubo.rtFrameFlags = static_cast<uint32_t>(frameCounter_ & 0xFFFFu);
    frameUbo_[fIdx].upload(&ubo, sizeof(ubo));

    // Record Command Buffer
    VkCommandBuffer cmd = frame.commandBuffer;
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    ctx_.resetTimestamps(cmd, fIdx);

    const VkDescriptorSet globalSets3[3] = {globalSets_[fIdx], meshMgr_.bindlessSet(), sceneSets_[fIdx]};

    // 1. IBL Bake (if sun moved / first frame)
    {
        GpuPassScope scope(ctx_, cmd, fIdx, "IBL Bake");
        iblBaker_.bakeIfNeeded(cmd, ctx_, sunDir, settings.sunIntensity * std::max(dayVisibility, 0.08f),
                               settings.skyTint, settings.timeOfDay);
    }

    // 2. Compute Skinning + Dynamic BLAS + TLAS Build
    if (!skinnedDraws_.empty() || useRt) {
        GpuPassScope scope(ctx_, cmd, fIdx, "Skinning + RT AS");
        if (!skinnedDraws_.empty() && skinningPipe_) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skinningPipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skinningPipeLayout_, 0, 1, &skinningSets_[fIdx], 0, nullptr);
            for (const auto& sd : skinnedDraws_) {
                gpu::SkinningPushConstants spc{};
                spc.vertexCount = sd.vertexCount;
                spc.restVertexOffset = static_cast<uint32_t>(sd.restVertexOffset);
                spc.skinAttrOffset = sd.skinAttrOffset;
                spc.boneOffset = sd.boneOffset;
                spc.dstVertexOffset = sd.dstVertexOffset;
                spc.boneCount = sd.boneCount;
                vkCmdPushConstants(cmd, skinningPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(spc), &spc);
                vkCmdDispatch(cmd, divUp(sd.vertexCount, 64), 1, 1);
            }
            rg::bufferBarrier(cmd, meshMgr_.vertexBuffer(),
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT);
        }

        if (useRt) {
            for (const auto& sd : skinnedDraws_) {
                const uint64_t dynBlas = rt_.buildDynamicBlas(
                    cmd, ctx_, fIdx, sd.dynMeshInfoSlot, vbAddr, ibAddr,
                    sd.vertexCount, static_cast<int32_t>(sd.dstVertexOffset),
                    sd.indexCount, sd.firstIndex);
                if (dynBlas != 0) {
                    const uint32_t mask = sd.castShadows ? 0x03u : 0x02u;
                    rtInstances.push_back({dynBlas, sd.model, sd.instanceIndex, mask});
                }
            }
            rt_.buildTlas(cmd, ctx_, fIdx, rtInstances);
            if (rt_.tlas(fIdx) != boundTlas_[fIdx] || rt_.tlasGeneration(fIdx) != boundTlasGen_[fIdx]) {
                writeAccelStruct(ctx_.device(), rtClusterSets_[fIdx], 2, rt_.tlas(fIdx));
                boundTlas_[fIdx] = rt_.tlas(fIdx);
                boundTlasGen_[fIdx] = rt_.tlasGeneration(fIdx);
            }
        }
    }

    // 3. Clustered Light Culling + GPU/Meshlet Culling
    const VkDeviceSize slice1Offset = static_cast<VkDeviceSize>(gpu::kMaxMeshletJobs) * sizeof(gpu::DrawIndexedIndirectCmd);
    const bool useMeshletsThisFrame = useMeshlets && !meshletJobs.empty();
    {
        GpuPassScope scope(ctx_, cmd, fIdx, "Cluster + Cull");
        if (useClustered) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, clusterCullPipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, clusterCullPipeLayout_, 0, 3, globalSets3, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, clusterCullPipeLayout_, 3, 1, &clusterSets_[fIdx], 0, nullptr);
            gpu::ClusterCullPushConstants cpc{};
            cpc.screenSize = ubo.renderSize;
            cpc.zNear = camera.nearPlane;
            cpc.zFar = camera.farPlane;
            cpc.lightCount = ubo.lightCount;
            cpc.maxLightsPerCluster = gpu::kMaxLightsPerCluster;
            cpc.gridX = gpu::kClusterX;
            cpc.gridY = gpu::kClusterY;
            cpc.gridZ = gpu::kClusterZ;
            vkCmdPushConstants(cmd, clusterCullPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
            vkCmdDispatch(cmd, divUp(gpu::kTotalClusters, 64), 1, 1);

            rg::bufferBarrier(cmd, clusterGridBuf_[fIdx].buffer,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
            rg::bufferBarrier(cmd, clusterIndicesBuf_[fIdx].buffer,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        }

        if (ubo.instanceCount > 0 && cullPipe_) {
            vkCmdFillBuffer(cmd, drawCountBuf_.buffer, 0, sizeof(uint32_t) * gpu::kMaxDrawLists, 0);
            rg::bufferBarrier(cmd, drawCountBuf_.buffer,
                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

            if (useMeshletsThisFrame) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, meshletCullPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, meshletCullPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, meshletCullPipeLayout_, 3, 1, &meshletCullSets_[fIdx], 0, nullptr);
                gpu::MeshletCullPushConstants mpc{};
                mpc.viewProj = unjitteredVP;
                mpc.cameraPos = camera.position;
                mpc.jobCount = static_cast<uint32_t>(meshletJobs.size());
                mpc.hizSize = glm::vec2(static_cast<float>(renderW_), static_cast<float>(renderH_));
                mpc.hizMipCount = hizMipCount_;
                mpc.hizValid = (hasHiZ_ && !resetTemporal_) ? 1u : 0u;
                mpc.drawListIndex = 0;
                mpc.cmdSliceOffset = 0;
                vkCmdPushConstants(cmd, meshletCullPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mpc), &mpc);
                vkCmdDispatch(cmd, divUp(mpc.jobCount, 64), 1, 1);
            } else {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeLayout_, 3, 1, &cullSet_, 0, nullptr);
                gpu::CullPushConstants mainPC{};
                mainPC.viewProj = unjitteredVP;
                mainPC.hizSize = glm::vec2(static_cast<float>(renderW_), static_cast<float>(renderH_));
                mainPC.hizMipCount = hizMipCount_;
                mainPC.hizValid = (hasHiZ_ && !resetTemporal_) ? 1u : 0u;
                mainPC.instanceCount = ubo.instanceCount;
                mainPC.drawListIndex = 0;
                mainPC.cmdSliceOffset = 0;
                mainPC.cullMode = 0;
                vkCmdPushConstants(cmd, cullPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mainPC), &mainPC);
                vkCmdDispatch(cmd, divUp(ubo.instanceCount, 64), 1, 1);
            }

            if (settings.shadowsEnabled && !(useRt && settings.rtShadows)) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeLayout_, 3, 1, &cullSet_, 0, nullptr);
                const uint32_t groups = divUp(ubo.instanceCount, 64);
                for (uint32_t c = 0; c < gpu::kMaxCascades; ++c) {
                    gpu::CullPushConstants cpc{};
                    cpc.viewProj = ubo.cascadeViewProj[c];
                    cpc.instanceCount = ubo.instanceCount;
                    cpc.drawListIndex = 1 + c;
                    cpc.cmdSliceOffset = gpu::kMaxMeshletJobs + c * gpu::kMaxInstances;
                    cpc.cullMode = 1;
                    vkCmdPushConstants(cmd, cullPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
                    vkCmdDispatch(cmd, groups, 1, 1);
                }
            }

            rg::bufferBarrier(cmd, indirectCmdBuf_.buffer,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
            rg::bufferBarrier(cmd, drawCountBuf_.buffer,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);

            VkBufferCopy cntCopy{0, 0, sizeof(uint32_t) * gpu::kMaxDrawLists};
            vkCmdCopyBuffer(cmd, drawCountBuf_.buffer, drawCountReadback_[fIdx].buffer, 1, &cntCopy);
        } else if (ubo.instanceCount == 0) {
            if (drawCountReadback_[fIdx].mapped) {
                std::memset(drawCountReadback_[fIdx].mapped, 0, sizeof(uint32_t) * gpu::kMaxDrawLists);
            }
            lastVisibleDraws_ = 0;
        }
    }

    const VkDeviceSize vbOffset = 0;
    const VkBuffer vb = meshMgr_.vertexBuffer();
    const VkBuffer ib = meshMgr_.indexBuffer();

    // 4. Cascaded Shadow Maps (skip unused far cascades when RT Shadows handle distant sun shadows)
    const bool runCsm = settings.shadowsEnabled && !(useRt && settings.rtShadows);
    bool hasShadowFoliage = false;
    if (settings.shadowsEnabled && foliageShadowPipe_) {
        for (const auto& fb : foliageBatches_) {
            if (fb.castShadows) { hasShadowFoliage = true; break; }
        }
    }
    const uint32_t maxShadowCascades = runCsm ? (settings.qualityPreset >= 3 ? gpu::kMaxCascades : 3u) : (settings.qualityPreset >= 3 ? 3u : 2u);
    if (runCsm || hasShadowFoliage) {
        GpuPassScope scope(ctx_, cmd, fIdx, "CSM Shadows");
        ImageTransition toDepth{};
        toDepth.image = shadowMap_.image; toDepth.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        toDepth.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toDepth.newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        toDepth.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        toDepth.dstStage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        toDepth.srcAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        toDepth.dstAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        toDepth.layerCount = gpu::kMaxCascades;
        rg::imageBarrier(cmd, toDepth);

        for (uint32_t c = 0; c < maxShadowCascades; ++c) {
            VkRenderingAttachmentInfo depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            depthAtt.imageView = shadowLayerViews_[c];
            depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            depthAtt.clearValue.depthStencil = {1.0f, 0};

            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {shadowMapRes_, shadowMapRes_}};
            ri.layerCount = 1;
            ri.pDepthAttachment = &depthAtt;
            vkCmdBeginRendering(cmd, &ri);

            if ((runCsm && shadowPipe_ && ubo.instanceCount > 0) || (hasShadowFoliage && c < 3)) {
                VkViewport vp{0.0f, 0.0f, static_cast<float>(shadowMapRes_), static_cast<float>(shadowMapRes_), 0.0f, 1.0f};
                VkRect2D sc{{0, 0}, {shadowMapRes_, shadowMapRes_}};
                vkCmdSetViewport(cmd, 0, 1, &vp);
                vkCmdSetScissor(cmd, 0, 1, &sc);
                vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
                vkCmdBindIndexBuffer(cmd, ib, 0, VK_INDEX_TYPE_UINT32);

                if (runCsm && shadowPipe_ && ubo.instanceCount > 0) {
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipe_);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                    gpu::ShadowPushConstants spc{c};
                    vkCmdPushConstants(cmd, shadowPipeLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(spc), &spc);
                    const VkDeviceSize cmdOff = slice1Offset + static_cast<VkDeviceSize>(c) * gpu::kMaxInstances * sizeof(gpu::DrawIndexedIndirectCmd);
                    const VkDeviceSize cntOff = static_cast<VkDeviceSize>(1 + c) * sizeof(uint32_t);
                    vkCmdDrawIndexedIndirectCount(cmd, indirectCmdBuf_.buffer, cmdOff, drawCountBuf_.buffer, cntOff,
                                                  ubo.instanceCount, sizeof(gpu::DrawIndexedIndirectCmd));
                }

                if (hasShadowFoliage && (runCsm ? c < 2 : c < 2)) {
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, foliageShadowPipe_);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, foliageShadowPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, foliageShadowPipeLayout_, 3, 1, &foliageSets_[fIdx], 0, nullptr);
                    for (const auto& fb : foliageBatches_) {
                        if (!fb.castShadows) continue;
                        const MeshAllocation* alloc = meshMgr_.getMeshAlloc(fb.meshIdx);
                        if (!alloc) continue;
                        gpu::FoliagePushConstants fpc{totalTime, fb.offset, 1u, c};
                        vkCmdPushConstants(cmd, foliageShadowPipeLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(fpc), &fpc);
                        vkCmdDrawIndexed(cmd, alloc->indexCount, fb.count, alloc->firstIndex, alloc->vertexOffset, 0);
                    }
                }
            }
            vkCmdEndRendering(cmd);
        }

        ImageTransition toRead{};
        toRead.image = shadowMap_.image; toRead.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        toRead.oldLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toRead.srcStage = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        toRead.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        toRead.srcAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        toRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        toRead.layerCount = gpu::kMaxCascades;
        rg::imageBarrier(cmd, toRead);
    }

    // 5. G-Buffer MRT Pass (Static/Meshlets + Skinned + Instanced Foliage)
    {
        GpuPassScope scope(ctx_, cmd, fIdx, "G-Buffer");
        auto toColorAtt = [&](const GpuImage& img) {
            ImageTransition t{};
            t.image = img.image; t.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            t.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; t.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            t.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            t.dstStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            t.srcAccess = 0; t.dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            rg::imageBarrier(cmd, t);
        };
        toColorAtt(gbAlbedoMetal_);
        toColorAtt(gbNormalRough_);
        toColorAtt(gbEmissiveAo_);
        toColorAtt(gbMotion_);
        toColorAtt(gbEntityId_);
        {
            ImageTransition td{};
            td.image = gbDepth_.image; td.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
            td.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; td.newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            td.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            td.dstStage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            td.srcAccess = 0;
            td.dstAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            rg::imageBarrier(cmd, td);
        }

        VkRenderingAttachmentInfo colorAtts[5]{};
        auto setupAtt = [&](int i, VkImageView v, bool isUint) {
            colorAtts[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            colorAtts[i].imageView = v;
            colorAtts[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            colorAtts[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            colorAtts[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            if (isUint) colorAtts[i].clearValue.color.uint32[0] = 0;
            else colorAtts[i].clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        };
        setupAtt(0, gbAlbedoMetal_.view, false);
        setupAtt(1, gbNormalRough_.view, false);
        setupAtt(2, gbEmissiveAo_.view, false);
        setupAtt(3, gbMotion_.view, false);
        setupAtt(4, gbEntityId_.view, true);

        VkRenderingAttachmentInfo depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depthAtt.imageView = gbDepth_.view;
        depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depthAtt.clearValue.depthStencil = {1.0f, 0};

        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {renderW_, renderH_}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 5;
        ri.pColorAttachments = colorAtts;
        ri.pDepthAttachment = &depthAtt;
        vkCmdBeginRendering(cmd, &ri);

        VkViewport vp{0.0f, 0.0f, static_cast<float>(renderW_), static_cast<float>(renderH_), 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {renderW_, renderH_}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);

        VkPipeline activeGBPipe = (settings.wireframe && gbufferWirePipe_) ? gbufferWirePipe_ : gbufferPipe_;
        if (activeGBPipe && ubo.instanceCount > 0) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeGBPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gbufferPipeLayout_, 0, 3, globalSets3, 0, nullptr);
            vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
            vkCmdBindIndexBuffer(cmd, ib, 0, VK_INDEX_TYPE_UINT32);
            const uint32_t maxDraws = useMeshletsThisFrame ? static_cast<uint32_t>(meshletJobs.size()) : ubo.instanceCount;
            vkCmdDrawIndexedIndirectCount(cmd, indirectCmdBuf_.buffer, 0, drawCountBuf_.buffer, 0,
                                          maxDraws, sizeof(gpu::DrawIndexedIndirectCmd));

            // Direct draw skinned characters and LOD-downgraded instances cleanly when meshlet culling skips them
            if (useMeshletsThisFrame) {
                for (const auto& sd : skinnedDraws_) {
                    vkCmdDrawIndexed(cmd, sd.indexCount, 1, sd.firstIndex, static_cast<int32_t>(sd.dstVertexOffset), sd.instanceIndex);
                }
                for (const auto& ld : lodDraws_) {
                    vkCmdDrawIndexed(cmd, ld.indexCount, 1, ld.firstIndex, ld.vertexOffset, ld.instanceIndex);
                }
            }
        }

        // Instanced wind-swaying foliage
        if (foliagePipe_ && !foliageBatches_.empty()) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, foliagePipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, foliagePipeLayout_, 0, 3, globalSets3, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, foliagePipeLayout_, 3, 1, &foliageSets_[fIdx], 0, nullptr);
            vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
            vkCmdBindIndexBuffer(cmd, ib, 0, VK_INDEX_TYPE_UINT32);
            for (const auto& fb : foliageBatches_) {
                const MeshAllocation* alloc = meshMgr_.getMeshAlloc(fb.meshIdx);
                if (!alloc) continue;
                gpu::FoliagePushConstants fpc{totalTime, fb.offset, 0u, 0u};
                vkCmdPushConstants(cmd, foliagePipeLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(fpc), &fpc);
                vkCmdDrawIndexed(cmd, alloc->indexCount, fb.count, alloc->firstIndex, alloc->vertexOffset, 0);
            }
        }
        vkCmdEndRendering(cmd);

        auto toRead = [&](const GpuImage& img) {
            ImageTransition t{};
            t.image = img.image; t.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            t.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            t.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            t.srcStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            t.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            t.srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            t.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            rg::imageBarrier(cmd, t);
        };
        toRead(gbAlbedoMetal_);
        toRead(gbNormalRough_);
        toRead(gbEmissiveAo_);
        toRead(gbMotion_);
        toRead(gbEntityId_);
        {
            ImageTransition td{};
            td.image = gbDepth_.image; td.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
            td.oldLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            td.newLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
            td.srcStage = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            td.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT;
            td.srcAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            td.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            rg::imageBarrier(cmd, td);
        }
    }

    // 6. Hi-Z Pyramid
    if (hizPipe_) {
        GpuPassScope scope(ctx_, cmd, fIdx, "Hi-Z Pyramid");
        ImageTransition toGen{};
        toGen.image = hiZ_.image; toGen.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toGen.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; toGen.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        toGen.srcStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; toGen.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        toGen.srcAccess = 0; toGen.dstAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        toGen.mipCount = hizMipCount_;
        rg::imageBarrier(cmd, toGen);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hizPipe_);
        uint32_t srcW = renderW_, srcH = renderH_;
        for (uint32_t m = 0; m < hizMipCount_; ++m) {
            const uint32_t dstW = (m == 0) ? renderW_ : std::max(srcW / 2, 1u);
            const uint32_t dstH = (m == 0) ? renderH_ : std::max(srcH / 2, 1u);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hizPipeLayout_, 0, 1, &hizSets_[m], 0, nullptr);
            gpu::HiZPushConstants pc{};
            pc.srcSize = glm::vec2(static_cast<float>(srcW), static_cast<float>(srcH));
            pc.dstSize = glm::vec2(static_cast<float>(dstW), static_cast<float>(dstH));
            pc.srcMip = (m == 0) ? 0u : (m - 1);
            pc.isFirstPass = (m == 0) ? 1u : 0u;
            vkCmdPushConstants(cmd, hizPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, divUp(dstW, 8), divUp(dstH, 8), 1);

            ImageTransition mipToRead{};
            mipToRead.image = hiZ_.image; mipToRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            mipToRead.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            mipToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            mipToRead.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            mipToRead.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            mipToRead.srcAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            mipToRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            mipToRead.baseMip = m; mipToRead.mipCount = 1;
            rg::imageBarrier(cmd, mipToRead);
            srcW = dstW; srcH = dstH;
        }
        hasHiZ_ = true;
    }

    auto imgToGeneral = [&](const GpuImage& img) {
        ImageTransition t{};
        t.image = img.image; t.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        t.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; t.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        t.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        t.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        t.srcAccess = 0; t.dstAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        rg::imageBarrier(cmd, t);
    };
    auto imgToRead = [&](const GpuImage& img, VkPipelineStageFlags2 dstStage) {
        ImageTransition t{};
        t.image = img.image; t.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        t.oldLayout = VK_IMAGE_LAYOUT_GENERAL; t.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        t.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; t.dstStage = dstStage;
        t.srcAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT; t.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        rg::imageBarrier(cmd, t);
    };

    // 7. GTAO (grounding AO kept active for deep crevices in both RT & Raster!)
    if (gtaoPipe_) {
        GpuPassScope scope(ctx_, cmd, fIdx, "GTAO");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gtaoPipe_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gtaoPipeLayout_, 0, 3, globalSets3, 0, nullptr);
        const GpuImage* targets[3] = {&gtaoRaw_, &gtaoTemp_, &gtaoFinal_};
        for (uint32_t p = 0; p < 3; ++p) {
            imgToGeneral(*targets[p]);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gtaoPipeLayout_, 3, 1, &gtaoSets_[p], 0, nullptr);
            gpu::GtaoPushConstants pc{};
            pc.invSize = glm::vec2(1.0f / halfW_, 1.0f / halfH_);
            pc.passMode = p;
            pc.frameIndex = static_cast<uint32_t>(frameCounter_);
            pc.radius = 1.85f;
            pc.strength = settings.gtaoStrength;
            vkCmdPushConstants(cmd, gtaoPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, divUp(halfW_, 8), divUp(halfH_, 8), 1);
            imgToRead(*targets[p], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        }
    }

    // 8. Lighting Branch: Hardware RT (ray_query + À-trous denoise) OR Raster SSGI/SSR + Deferred
    if (useRt) {
        {
            GpuPassScope scope(ctx_, cmd, fIdx, "RT Deferred Light");
            imgToGeneral(hdrLit_);
            imgToGeneral(rtGi_[0]);
            imgToGeneral(rtRefl_[0]);

            // Still run SSGI/SSR if only one RT sub-feature is disabled
            if (!settings.rtGi && ssgiPipe_) {
                imgToGeneral(ssgi_);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssgiPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssgiPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssgiPipeLayout_, 3, 1, &ssgiSet_, 0, nullptr);
                gpu::SsgiPushConstants pc{glm::vec2(1.0f / halfW_, 1.0f / halfH_), static_cast<uint32_t>(frameCounter_), (hasPrevLit_ && !resetTemporal_) ? 1u : 0u, settings.ssgiStrength, 5.5f, 0.0f, 0.0f};
                vkCmdPushConstants(cmd, ssgiPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                vkCmdDispatch(cmd, divUp(halfW_, 8), divUp(halfH_, 8), 1);
                imgToRead(ssgi_, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
            }
            if (!settings.rtReflections && ssrPipe_) {
                imgToGeneral(ssr_);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssrPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssrPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssrPipeLayout_, 3, 1, &ssrSet_, 0, nullptr);
                gpu::SsrPushConstants pc{glm::vec2(1.0f / halfW_, 1.0f / halfH_), static_cast<uint32_t>(frameCounter_), (hasPrevLit_ && !resetTemporal_) ? 1u : 0u, settings.ssrStrength, 0.68f, 0.0f, 0.0f};
                vkCmdPushConstants(cmd, ssrPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                vkCmdDispatch(cmd, divUp(halfW_, 8), divUp(halfH_, 8), 1);
                imgToRead(ssr_, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
            }

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredRtPipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredRtPipeLayout_, 0, 3, globalSets3, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredRtPipeLayout_, 3, 1, &deferredRtSet_, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredRtPipeLayout_, 4, 1, &rtClusterSets_[fIdx], 0, nullptr);
            gpu::RtLightPushConstants rpc{};
            rpc.rtShadows = settings.rtShadows ? 1u : 0u;
            rpc.rtReflections = settings.rtReflections ? 1u : 0u;
            rpc.rtGi = settings.rtGi ? 1u : 0u;
            rpc.frameIndex = static_cast<uint32_t>(frameCounter_);
            vkCmdPushConstants(cmd, deferredRtPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rpc), &rpc);
            vkCmdDispatch(cmd, divUp(renderW_, 8), divUp(renderH_, 8), 1);

            imgToRead(rtGi_[0], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
            imgToRead(rtRefl_[0], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        }

        if (settings.rtGi || settings.rtReflections) {
            GpuPassScope scope(ctx_, cmd, fIdx, "RT Denoise");
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rtDenoisePipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rtDenoisePipeLayout_, 0, 3, globalSets3, 0, nullptr);
            // Passes 0 & 1 run at half-res (4x faster!); Pass 2 runs full-res joint-bilateral upsample + composite into hdrLit
            const uint32_t steps[3] = {1u, 2u, 2u};
            for (int p = 0; p < 3; ++p) {
                const bool isFinal = (p == 2);
                const int dst = 1 - (p & 1);
                // Keep bound descriptor layouts matching GENERAL on all 3 passes (pass 2 doesn't store to dst)
                imgToGeneral(rtGi_[dst]);
                imgToGeneral(rtRefl_[dst]);
                if (isFinal) {
                    ImageTransition litRW{};
                    litRW.image = hdrLit_.image; litRW.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                    litRW.oldLayout = VK_IMAGE_LAYOUT_GENERAL; litRW.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                    litRW.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; litRW.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                    litRW.srcAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
                    litRW.dstAccess = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
                    rg::imageBarrier(cmd, litRW);
                }
                const uint32_t dw = isFinal ? renderW_ : halfW_;
                const uint32_t dh = isFinal ? renderH_ : halfH_;
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rtDenoisePipeLayout_, 3, 1, &rtDenoiseSets_[p], 0, nullptr);
                gpu::RtDenoisePushConstants dpc{};
                dpc.invSize = glm::vec2(1.0f / dw, 1.0f / dh);
                dpc.stepSize = steps[p];
                dpc.applyToLit = isFinal ? 1u : 0u;
                dpc.rtGi = settings.rtGi ? 1u : 0u;
                dpc.rtReflections = settings.rtReflections ? 1u : 0u;
                dpc.frameIndex = static_cast<uint32_t>(frameCounter_);
                vkCmdPushConstants(cmd, rtDenoisePipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dpc), &dpc);
                vkCmdDispatch(cmd, divUp(dw, 8), divUp(dh, 8), 1);

                imgToRead(rtGi_[dst], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
                imgToRead(rtRefl_[dst], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
            }
        }
    } else {
        if (ssgiPipe_ && ssrPipe_) {
            GpuPassScope scope(ctx_, cmd, fIdx, "SSGI + SSR");
            imgToGeneral(ssgi_);
            imgToGeneral(ssr_);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssgiPipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssgiPipeLayout_, 0, 3, globalSets3, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssgiPipeLayout_, 3, 1, &ssgiSet_, 0, nullptr);
            gpu::SsgiPushConstants spc{glm::vec2(1.0f / halfW_, 1.0f / halfH_), static_cast<uint32_t>(frameCounter_), (hasPrevLit_ && !resetTemporal_) ? 1u : 0u, settings.ssgiStrength, 5.5f, 0.0f, 0.0f};
            vkCmdPushConstants(cmd, ssgiPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(spc), &spc);
            vkCmdDispatch(cmd, divUp(halfW_, 8), divUp(halfH_, 8), 1);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssrPipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssrPipeLayout_, 0, 3, globalSets3, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssrPipeLayout_, 3, 1, &ssrSet_, 0, nullptr);
            gpu::SsrPushConstants rpc{glm::vec2(1.0f / halfW_, 1.0f / halfH_), static_cast<uint32_t>(frameCounter_), (hasPrevLit_ && !resetTemporal_) ? 1u : 0u, settings.ssrStrength, 0.68f, 0.0f, 0.0f};
            vkCmdPushConstants(cmd, ssrPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rpc), &rpc);
            vkCmdDispatch(cmd, divUp(halfW_, 8), divUp(halfH_, 8), 1);

            imgToRead(ssgi_, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
            imgToRead(ssr_, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        }
        if (deferredPipe_) {
            GpuPassScope scope(ctx_, cmd, fIdx, "Deferred PBR");
            imgToGeneral(hdrLit_);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredPipe_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredPipeLayout_, 0, 3, globalSets3, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredPipeLayout_, 3, 1, &deferredSet_, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredPipeLayout_, 4, 1, &clusterSets_[fIdx], 0, nullptr);
            vkCmdDispatch(cmd, divUp(renderW_, 8), divUp(renderH_, 8), 1);
        }
    }

    const bool hasWaterOrDust = (waterPipe_ && !waterItems_.empty()) || (dustPipe_ && settings.dustEnabled);
    // Skip refraction snapshot + Water/Dust render pass entirely when unused (e.g. Blank scene)
    if (hasWaterOrDust) {
        if (waterPipe_ && !waterItems_.empty()) {
            ImageTransition litSrc{};
            litSrc.image = hdrLit_.image; litSrc.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            litSrc.oldLayout = VK_IMAGE_LAYOUT_GENERAL; litSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            litSrc.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; litSrc.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            litSrc.srcAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT; litSrc.dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
            rg::imageBarrier(cmd, litSrc);

            ImageTransition refDst{};
            refDst.image = waterRefract_.image; refDst.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            refDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; refDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            refDst.srcStage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT; refDst.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            refDst.srcAccess = 0; refDst.dstAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            rg::imageBarrier(cmd, refDst);

            VkImageCopy copy{};
            copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.extent = {renderW_, renderH_, 1};
            vkCmdCopyImage(cmd, hdrLit_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           waterRefract_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

            ImageTransition refRead{};
            refRead.image = waterRefract_.image; refRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            refRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; refRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            refRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT; refRead.dstStage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            refRead.srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT; refRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            rg::imageBarrier(cmd, refRead);

            ImageTransition litAtt{};
            litAtt.image = hdrLit_.image; litAtt.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            litAtt.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; litAtt.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            litAtt.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT; litAtt.dstStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            litAtt.srcAccess = VK_ACCESS_2_TRANSFER_READ_BIT; litAtt.dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            rg::imageBarrier(cmd, litAtt);
        } else {
            ImageTransition litAtt{};
            litAtt.image = hdrLit_.image; litAtt.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            litAtt.oldLayout = VK_IMAGE_LAYOUT_GENERAL; litAtt.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            litAtt.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; litAtt.dstStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            litAtt.srcAccess = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT; litAtt.dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            rg::imageBarrier(cmd, litAtt);
        }

        // 9. Forward Water + Sunlit Dust Motes
        {
            GpuPassScope scope(ctx_, cmd, fIdx, "Water + Dust");
            VkRenderingAttachmentInfo colorAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            colorAtt.imageView = hdrLit_.view;
            colorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

            VkRenderingAttachmentInfo depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            depthAtt.imageView = gbDepth_.view;
            depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
            depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_NONE;

            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {renderW_, renderH_}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &colorAtt;
            ri.pDepthAttachment = &depthAtt;
            vkCmdBeginRendering(cmd, &ri);

            VkViewport vp{0.0f, 0.0f, static_cast<float>(renderW_), static_cast<float>(renderH_), 0.0f, 1.0f};
            VkRect2D sc{{0, 0}, {renderW_, renderH_}};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &sc);

            if (waterPipe_ && !waterItems_.empty()) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipeLayout_, 3, 1, &waterSet_, 0, nullptr);
                vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vbOffset);
                vkCmdBindIndexBuffer(cmd, ib, 0, VK_INDEX_TYPE_UINT32);
                for (const auto& wi : waterItems_) {
                    const MeshAllocation* alloc = meshMgr_.getMeshAlloc(wi.meshIdx);
                    if (!alloc) continue;
                    gpu::WaterPushConstants wpc{wi.model, glm::vec2(1.0f / renderW_, 1.0f / renderH_), totalTime, settings.waterLevel, wi.entityId, 0u};
                    vkCmdPushConstants(cmd, waterPipeLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(wpc), &wpc);
                    vkCmdDrawIndexed(cmd, alloc->indexCount, 1, alloc->firstIndex, alloc->vertexOffset, 0);
                }
            }
            if (dustPipe_ && settings.dustEnabled) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dustPipe_);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dustPipeLayout_, 0, 3, globalSets3, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dustPipeLayout_, 3, 1, &dustSet_, 0, nullptr);
                gpu::DustPushConstants dpc{};
                dpc.volumeCenter = glm::vec3(0.0f, 3.8f, -1.5f);
                dpc.time = totalTime;
                dpc.volumeHalfExtent = glm::vec3(15.0f, 4.5f, 15.0f);
                dpc.particleSize = 0.075f;
                dpc.particleCount = kDustParticleCount;
                dpc.sunIntensity = settings.sunIntensity * std::max(dayVisibility, 0.0f);
                vkCmdPushConstants(cmd, dustPipeLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(dpc), &dpc);
                vkCmdDraw(cmd, 6, kDustParticleCount, 0, 0);
            }
            vkCmdEndRendering(cmd);
        }
    }

    // Copy hdrLit -> prevLit
    {
        ImageTransition litSrc{};
        litSrc.image = hdrLit_.image; litSrc.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        litSrc.oldLayout = hasWaterOrDust ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
        litSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        litSrc.srcStage = hasWaterOrDust ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        litSrc.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        litSrc.srcAccess = hasWaterOrDust ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        litSrc.dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
        rg::imageBarrier(cmd, litSrc);

        ImageTransition prevDst{};
        prevDst.image = prevLit_.image; prevDst.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        prevDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; prevDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        prevDst.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; prevDst.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        prevDst.srcAccess = 0; prevDst.dstAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        rg::imageBarrier(cmd, prevDst);

        VkImageCopy copy{};
        copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {renderW_, renderH_, 1};
        vkCmdCopyImage(cmd, hdrLit_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       prevLit_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

        ImageTransition prevRead{};
        prevRead.image = prevLit_.image; prevRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        prevRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; prevRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        prevRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT; prevRead.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        prevRead.srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT; prevRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        rg::imageBarrier(cmd, prevRead);

        ImageTransition litRead{};
        litRead.image = hdrLit_.image; litRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        litRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; litRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        litRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT; litRead.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        litRead.srcAccess = VK_ACCESS_2_TRANSFER_READ_BIT; litRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        rg::imageBarrier(cmd, litRead);
        hasPrevLit_ = true;
    }

    // 10. Volumetric Fog / God-Rays
    if (volFogPipe_) {
        GpuPassScope scope(ctx_, cmd, fIdx, "Volumetric Fog");
        imgToGeneral(volFog_);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, volFogPipe_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, volFogPipeLayout_, 0, 3, globalSets3, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, volFogPipeLayout_, 3, 1, &volFogSet_, 0, nullptr);
        gpu::VolumetricPushConstants pc{};
        pc.invSize = glm::vec2(1.0f / halfW_, 1.0f / halfH_);
        pc.frameIndex = static_cast<uint32_t>(frameCounter_);
        pc.steps = 18;
        pc.density = settings.fogEnabled ? settings.fogDensity : 0.0f;
        pc.heightFalloff = settings.fogHeightFalloff;
        pc.intensity = settings.fogEnabled ? settings.volumetricIntensity : 0.0f;
        pc.maxDistance = 85.0f;
        vkCmdPushConstants(cmd, volFogPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, divUp(halfW_, 8), divUp(halfH_, 8), 1);
        imgToRead(volFog_, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    }

    // 11. Upscaler: Helios TSR / CAS (output-res) OR TAA (render-res)
    const uint32_t taaOut = taaPing_;
    if (useTsr) {
        GpuPassScope scope(ctx_, cmd, fIdx, "Helios TSR");
        imgToGeneral(tsrHistory_[taaOut]);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tsrPipe_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, taaPipeLayout_, 0, 3, globalSets3, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, taaPipeLayout_, 3, 1, &tsrSets_[taaOut], 0, nullptr);
        gpu::TsrPushConstants pc{};
        pc.renderInvSize = glm::vec2(1.0f / renderW_, 1.0f / renderH_);
        pc.outputInvSize = glm::vec2(1.0f / outputW_, 1.0f / outputH_);
        pc.resetHistory = (resetTemporal_ || !hasTsrHistory_) ? 1u : 0u;
        pc.upscalerMode = static_cast<uint32_t>(settings.upscalerMode);
        pc.sharpness = 0.42f;
        pc.blendFactor = 0.08f;
        vkCmdPushConstants(cmd, taaPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, divUp(outputW_, 8), divUp(outputH_, 8), 1);
        imgToRead(tsrHistory_[taaOut], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        hasTsrHistory_ = true;
    } else if (taaPipe_) {
        GpuPassScope scope(ctx_, cmd, fIdx, "TAA");
        imgToGeneral(taaHistory_[taaOut]);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, taaPipe_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, taaPipeLayout_, 0, 3, globalSets3, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, taaPipeLayout_, 3, 1, &taaSets_[taaOut], 0, nullptr);
        gpu::TaaPushConstants pc{};
        pc.invSize = glm::vec2(1.0f / renderW_, 1.0f / renderH_);
        pc.resetHistory = (resetTemporal_ || !hasTaaHistory_) ? 1u : 0u;
        pc.enabled = (settings.taaEnabled && !settings.wireframe) ? 1u : 0u;
        pc.sharpness = 0.38f;
        pc.blendFactor = 0.08f;
        vkCmdPushConstants(cmd, taaPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, divUp(renderW_, 8), divUp(renderH_, 8), 1);
        imgToRead(taaHistory_[taaOut], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        hasTaaHistory_ = true;
    }

    const uint32_t postW = useTsr ? outputW_ : renderW_;
    const uint32_t postH = useTsr ? outputH_ : renderH_;

    // 12. Auto-Exposure Luminance
    if (luminancePipe_) {
        GpuPassScope scope(ctx_, cmd, fIdx, "Auto-Exposure");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, luminancePipe_);
        VkDescriptorSet ls = useTsr ? luminanceTsrSets_[taaOut] : luminanceSets_[taaOut];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, luminancePipeLayout_, 0, 1, &ls, 0, nullptr);
        gpu::LuminancePushConstants pc{};
        pc.invSize = glm::vec2(1.0f / postW, 1.0f / postH);
        pc.width = postW;
        pc.height = postH;
        pc.minLogLum = -8.0f;
        pc.maxLogLum = 5.0f;
        pc.deltaTime = std::clamp(dt, 0.001f, 0.25f);
        pc.adaptSpeed = 2.4f;
        pc.resetAdaptation = resetAdaptation_ ? 1u : 0u;
        vkCmdPushConstants(cmd, luminancePipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, 1, 1, 1);
        rg::bufferBarrier(cmd, exposureBuf_.buffer,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        resetAdaptation_ = false;
    }

    // 13. Physical Bloom
    if (bloomDownPipe_ && bloomUpPipe_) {
        GpuPassScope scope(ctx_, cmd, fIdx, "Bloom");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomDownPipe_);
        uint32_t srcW = postW, srcH = postH;
        for (uint32_t m = 0; m < kBloomMipCount; ++m) {
            imgToGeneral(bloomMips_[m]);
            VkDescriptorSet ds = (m == 0) ? (useTsr ? bloomDown0TsrSets_[taaOut] : bloomDown0Sets_[taaOut]) : bloomDownSets_[m];
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomPipeLayout_, 0, 1, &ds, 0, nullptr);
            gpu::BloomPushConstants pc{};
            pc.srcInvSize = glm::vec2(1.0f / srcW, 1.0f / srcH);
            pc.dstInvSize = glm::vec2(1.0f / bloomMips_[m].width, 1.0f / bloomMips_[m].height);
            pc.threshold = 1.15f;
            pc.knee = 0.45f;
            pc.filterRadius = 1.0f;
            pc.isFirstPass = (m == 0) ? 1u : 0u;
            vkCmdPushConstants(cmd, bloomPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, divUp(bloomMips_[m].width, 8), divUp(bloomMips_[m].height, 8), 1);
            imgToRead(bloomMips_[m], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
            srcW = bloomMips_[m].width;
            srcH = bloomMips_[m].height;
        }

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomUpPipe_);
        for (int m = static_cast<int>(kBloomMipCount) - 2; m >= 0; --m) {
            ImageTransition rw{};
            rw.image = bloomMips_[m].image; rw.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            rw.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; rw.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            rw.srcStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; rw.dstStage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            rw.srcAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            rw.dstAccess = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            rg::imageBarrier(cmd, rw);

            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bloomPipeLayout_, 0, 1, &bloomUpSets_[m], 0, nullptr);
            gpu::BloomPushConstants pc{};
            pc.srcInvSize = glm::vec2(1.0f / bloomMips_[m + 1].width, 1.0f / bloomMips_[m + 1].height);
            pc.dstInvSize = glm::vec2(1.0f / bloomMips_[m].width, 1.0f / bloomMips_[m].height);
            pc.filterRadius = 1.15f;
            vkCmdPushConstants(cmd, bloomPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, divUp(bloomMips_[m].width, 8), divUp(bloomMips_[m].height, 8), 1);
            imgToRead(bloomMips_[m], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        }
    }

    // 14. Composite & AgX/ACES Tonemap -> LDR viewport texture
    if (compositePipe_) {
        GpuPassScope scope(ctx_, cmd, fIdx, "Composite + Tonemap");
        imgToGeneral(ldrViewport_);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compositePipe_);
        VkDescriptorSet cs = useTsr ? compositeTsrSets_[taaOut] : compositeSets_[taaOut];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compositePipeLayout_, 0, 1, &cs, 0, nullptr);
        gpu::CompositePushConstants pc{};
        pc.invOutputSize = glm::vec2(1.0f / outputW_, 1.0f / outputH_);
        pc.bloomIntensity = settings.bloomIntensity;
        pc.exposureBias = settings.exposureBias;
        pc.autoExposure = settings.autoExposure ? 1u : 0u;
        pc.tonemapMode = static_cast<uint32_t>(std::clamp(settings.tonemapMode, 0, 1));
        pc.vignetteStrength = 0.18f;
        pc.fogEnabled = settings.fogEnabled ? 1u : 0u;
        vkCmdPushConstants(cmd, compositePipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, divUp(outputW_, 8), divUp(outputH_, 8), 1);
        imgToRead(ldrViewport_, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    }

    // 15. Swapchain Render Pass (Editor UI or Standalone Runtime + Luau HUD)
    {
        GpuPassScope scope(ctx_, cmd, fIdx, "UI + Present");
        const VkImage swapImg = ctx_.swapchainImages()[imageIndex];
        const VkExtent2D ext = ctx_.swapchainExtent();

        ImageTransition toAtt{};
        toAtt.image = swapImg; toAtt.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toAtt.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; toAtt.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toAtt.srcStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        toAtt.dstStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        toAtt.srcAccess = 0; toAtt.dstAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        rg::imageBarrier(cmd, toAtt);

        if (imguiReady_) {
            ImGui_ImplVulkan_NewFrame();
            ImGui_ImplGlfw_NewFrame();
            ImGui::NewFrame();
            if (editor.showEditorUI && imguiDrawFn) {
                imguiDrawFn();
            } else {
                ImGui::SetNextWindowPos(ImVec2(0, 0));
                ImGui::SetNextWindowSize(ImVec2(static_cast<float>(ext.width), static_cast<float>(ext.height)));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
                ImGui::Begin("##FullscreenViewport", nullptr,
                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoInputs);
                ImGui::Image(static_cast<ImTextureID>(getViewportTextureId()),
                             ImVec2(static_cast<float>(ext.width), static_cast<float>(ext.height)));
                ImGui::End();
                ImGui::PopStyleVar(2);
                drawHudOverlay(ext.width, ext.height);
                if (imguiDrawFn) imguiDrawFn();
            }
            ImGui::Render();
        }

        VkRenderingAttachmentInfo swapAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        swapAtt.imageView = ctx_.swapchainImageViews()[imageIndex];
        swapAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        swapAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        swapAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        swapAtt.clearValue.color = {{0.06f, 0.065f, 0.08f, 1.0f}};

        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, ext};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &swapAtt;
        vkCmdBeginRendering(cmd, &ri);
        if (imguiReady_) {
            ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
        }
        vkCmdEndRendering(cmd);

        ImageTransition toPres{};
        toPres.image = swapImg; toPres.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toPres.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; toPres.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        toPres.srcStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        toPres.dstStage = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
        toPres.srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT; toPres.dstAccess = 0;
        rg::imageBarrier(cmd, toPres);
    }

    vkEndCommandBuffer(cmd);

    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSemaphore renderFinished = ctx_.renderFinishedSemaphores()[imageIndex];
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &frame.imageAvailable;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &renderFinished;
    vkQueueSubmit(ctx_.graphicsQueue(), 1, &si, frame.inFlight);
    frame.hasSubmitted = true;

    if (screenshotPending_) {
        vkWaitForFences(ctx_.device(), 1, &frame.inFlight, VK_TRUE, UINT64_MAX);
        saveScreenshot(imageIndex, screenshotPath_);
        screenshotPending_ = false;
    }

    VkSwapchainKHR sc = ctx_.swapchain();
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderFinished;
    pi.swapchainCount = 1;
    pi.pSwapchains = &sc;
    pi.pImageIndices = &imageIndex;
    VkResult presRes = vkQueuePresentKHR(ctx_.presentQueue(), &pi);
    if (presRes == VK_ERROR_OUT_OF_DATE_KHR || presRes == VK_SUBOPTIMAL_KHR) {
        ctx_.recreateSwapchain(ctx_.swapchainExtent().width, ctx_.swapchainExtent().height, settings.vsync);
    }

    prevUnjitteredViewProj_ = unjitteredVP;
    prevJitterUV_ = jitterUV;
    resetTemporal_ = false;
    taaPing_ ^= 1;
    frameSlot_ = (frameSlot_ + 1) % gpu::kMaxFramesInFlight;
    ++frameCounter_;

    // Direct draw LOD-downgraded instances count cleanly inside drawCalls
    stats.drawCalls = lastVisibleDraws_ + static_cast<uint32_t>(foliageBatches_.size()) + (useMeshletsThisFrame ? static_cast<uint32_t>(lodDraws_.size()) : 0u);
    stats.culledDrawCalls = useMeshletsThisFrame
        ? ((lastClusterCount_ >= lastVisibleDraws_) ? (lastClusterCount_ - lastVisibleDraws_) : 0)
        : ((lastTotalInstances_ >= lastVisibleDraws_) ? (lastTotalInstances_ - lastVisibleDraws_) : 0);
    stats.triangleCount = lastTotalTriangles_;
    stats.entityCount = static_cast<uint32_t>(registry.entityCount());
    stats.vramUsedMB = ctx_.getVramUsedMB();
    stats.renderWidth = renderW_;
    stats.renderHeight = renderH_;
    stats.outputWidth = outputW_;
    stats.outputHeight = outputH_;
    stats.rtSupported = rt_.isSupported();
    stats.rtEnabled = useRt;
    stats.blasCount = rt_.blasCount();
    stats.tlasInstances = rt_.lastTlasInstances();
    stats.clusterCount = lastClusterCount_;
    stats.culledClusters = (useMeshletsThisFrame && lastClusterCount_ >= lastVisibleDraws_)
        ? (lastClusterCount_ - lastVisibleDraws_) : 0;
    stats.foliageInstances = lastFoliageCount_;
    stats.skinnedEntities = lastSkinnedCount_;
    stats.lodDowngrades = lastLodDowngrades_;
}

EntityId Renderer::pickEntity(int viewportX, int viewportY, const Registry& registry,
                              const CameraState& camera, const EditorState& editor) {
    if (!initialized_ || gbEntityId_.image == VK_NULL_HANDLE) return kInvalidEntity;
    if (outputW_ == 0 || outputH_ == 0) return kInvalidEntity;
    if (viewportX < 0 || viewportY < 0 || viewportX >= static_cast<int>(outputW_) || viewportY >= static_cast<int>(outputH_)) {
        return kInvalidEntity;
    }

    const uint32_t rx = std::min(static_cast<uint32_t>((static_cast<float>(viewportX) / outputW_) * renderW_), renderW_ - 1);
    const uint32_t ry = std::min(static_cast<uint32_t>((static_cast<float>(viewportY) / outputH_) * renderH_), renderH_ - 1);

    ctx_.waitIdle();
    ctx_.immediateSubmit([&](VkCommandBuffer cmd) {
        ImageTransition toSrc{};
        toSrc.image = gbEntityId_.image; toSrc.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toSrc.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toSrc.srcStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        toSrc.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toSrc.srcAccess = 0; toSrc.dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
        rg::imageBarrier(cmd, toSrc);

        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {static_cast<int32_t>(rx), static_cast<int32_t>(ry), 0};
        region.imageExtent = {1, 1, 1};
        vkCmdCopyImageToBuffer(cmd, gbEntityId_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, pickReadbackBuf_.buffer, 1, &region);

        ImageTransition toRead{};
        toRead.image = gbEntityId_.image; toRead.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toRead.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toRead.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        toRead.srcAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
        toRead.dstAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        rg::imageBarrier(cmd, toRead);
    });

    uint32_t picked = 0;
    std::memcpy(&picked, pickReadbackBuf_.mapped, sizeof(uint32_t));
    if (picked != kInvalidEntity && registry.isAlive(picked)) {
        return picked;
    }
    return rayPickFallback(viewportX, viewportY, registry, camera, editor);
}

EntityId Renderer::rayPickFallback(int viewportX, int viewportY, const Registry& registry,
                                   const CameraState& camera, const EditorState& editor) const {
    const float w = std::max(editor.viewportSize.x, 1.0f);
    const float h = std::max(editor.viewportSize.y, 1.0f);
    const float ndcX = (static_cast<float>(viewportX) / w) * 2.0f - 1.0f;
    const float ndcY = (static_cast<float>(viewportY) / h) * 2.0f - 1.0f;
    const glm::mat4 invVP = glm::inverse(editor.activeProj * editor.activeView);
    glm::vec4 nearPt = invVP * glm::vec4(ndcX, ndcY, 0.0f, 1.0f);
    glm::vec4 farPt = invVP * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
    nearPt /= nearPt.w;
    farPt /= farPt.w;
    const glm::vec3 orig = camera.position;
    const glm::vec3 dir = glm::normalize(glm::vec3(farPt - nearPt));
    const glm::vec3 invDir = 1.0f / glm::vec3(
        std::abs(dir.x) < 1e-6f ? 1e-6f : dir.x,
        std::abs(dir.y) < 1e-6f ? 1e-6f : dir.y,
        std::abs(dir.z) < 1e-6f ? 1e-6f : dir.z);

    float bestT = 1e30f;
    EntityId best = kInvalidEntity;
    registry.each<MeshRendererComponent>([&](EntityId ent, const MeshRendererComponent& mr) {
        if (!mr.visible) return;
        const auto* tc = registry.tryGet<TransformComponent>(ent);
        if (!tc) return;
        int32_t mIdx = meshMgr_.findMeshIndex(mr.meshName);
        if (mIdx < 0) return;
        const MeshAllocation* alloc = meshMgr_.getMeshAlloc(static_cast<uint32_t>(mIdx));
        if (!alloc || !alloc->bounds.valid()) return;

        const glm::vec3 c = glm::vec3(tc->world * glm::vec4(alloc->bounds.center(), 1.0f));
        const glm::vec3 e = alloc->bounds.extents() * glm::abs(glm::vec3(
            glm::length(glm::vec3(tc->world[0])),
            glm::length(glm::vec3(tc->world[1])),
            glm::length(glm::vec3(tc->world[2]))));
        float t = 0.0f;
        if (rayIntersectAABB(orig, invDir, c - e, c + e, t) && t < bestT) {
            bestT = t;
            best = ent;
        }
    });
    return best;
}

void Renderer::saveScreenshot(uint32_t swapImageIndex, const std::string& outputPath) {
    namespace fs = std::filesystem;
    if (!outputPath.empty()) {
        std::error_code ec;
        const fs::path p(outputPath);
        if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    }

    const bool useSwap = ctx_.swapchainSupportsTransferSrc();
    const VkImage srcImg = useSwap ? ctx_.swapchainImages()[swapImageIndex] : ldrViewport_.image;
    const uint32_t w = useSwap ? ctx_.swapchainExtent().width : outputW_;
    const uint32_t h = useSwap ? ctx_.swapchainExtent().height : outputH_;
    const bool swapRB = useSwap && (ctx_.swapchainFormat() == VK_FORMAT_B8G8R8A8_UNORM ||
                                    ctx_.swapchainFormat() == VK_FORMAT_B8G8R8A8_SRGB);
    const VkImageLayout origLayout = useSwap ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    const VkDeviceSize byteSize = static_cast<VkDeviceSize>(w) * h * 4;
    GpuBuffer staging;
    if (!staging.create(ctx_, byteSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                        "ScreenshotStaging")) {
        return;
    }

    ctx_.immediateSubmit([&](VkCommandBuffer cmd) {
        ImageTransition toSrc{};
        toSrc.image = srcImg; toSrc.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toSrc.oldLayout = origLayout; toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toSrc.srcStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        toSrc.dstStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toSrc.srcAccess = 0; toSrc.dstAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
        rg::imageBarrier(cmd, toSrc);

        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w, h, 1};
        vkCmdCopyImageToBuffer(cmd, srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.buffer, 1, &region);

        ImageTransition toOrig{};
        toOrig.image = srcImg; toOrig.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        toOrig.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; toOrig.newLayout = origLayout;
        toOrig.srcStage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toOrig.dstStage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        toOrig.srcAccess = VK_ACCESS_2_TRANSFER_READ_BIT; toOrig.dstAccess = 0;
        rg::imageBarrier(cmd, toOrig);
    });

    std::vector<uint8_t> rgba(static_cast<size_t>(byteSize));
    std::memcpy(rgba.data(), staging.mapped, static_cast<size_t>(byteSize));
    staging.destroy(ctx_);

    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
        if (swapRB) std::swap(rgba[i * 4 + 0], rgba[i * 4 + 2]);
        rgba[i * 4 + 3] = 255;
    }

    if (stbi_write_png(outputPath.c_str(), static_cast<int>(w), static_cast<int>(h), 4, rgba.data(), static_cast<int>(w * 4))) {
        HELIOS_INFO("Renderer", "Saved screenshot '{}' ({}x{})", outputPath, w, h);
    } else {
        HELIOS_ERROR("Renderer", "Failed to write screenshot '{}'", outputPath);
    }
}

} // namespace helios

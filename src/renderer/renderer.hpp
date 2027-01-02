#pragma once

#include "core/interfaces.hpp"
#include "renderer/gpu_abi.hpp"
#include "renderer/gpu_resources.hpp"
#include "renderer/ibl_baker.hpp"
#include "renderer/mesh_manager.hpp"
#include "renderer/ray_tracing.hpp"
#include "renderer/render_graph.hpp"
#include "renderer/vk_context.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace helios {

class Renderer final : public IRenderer {
public:
    static constexpr uint32_t kBloomMipCount = 6;
    static constexpr uint32_t kDustParticleCount = 512;

    Renderer() = default;
    ~Renderer() override;

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init(Window& window, bool enableValidation) override;
    void shutdown() override;
    void waitIdle() override;
    void onResize(uint32_t width, uint32_t height) override;

    void uploadAssets(const AssetLibrary& assets) override;
    MeshHandle uploadMesh(const MeshData& mesh) override;
    TextureHandle uploadTexture(const TextureData& tex) override;
    MaterialHandle registerMaterial(const MaterialDesc& mat) override;
    bool loadGltf(const std::string& path, Registry& registry, AssetLibrary& assets, EntityId parent = kInvalidEntity) override;

    void renderFrame(
        Registry& registry,
        const AssetLibrary& assets,
        const CameraState& camera,
        RenderSettings& settings,
        EditorState& editor,
        FrameStats& stats,
        float dt,
        float totalTime,
        const ImGuiDrawCallback& imguiDrawFn = nullptr) override;

    uint64_t getViewportTextureId() const override { return reinterpret_cast<uint64_t>(viewportImGuiSet_); }
    EntityId pickEntity(int viewportX, int viewportY, const Registry& registry, const CameraState& camera, const EditorState& editor) override;

    void captureNextFrame(const std::string& outputPath) override;
    bool isScreenshotPending() const override { return screenshotPending_; }

    void reloadShaders() override;
    void resetTemporalHistory() override;
    void rebuildIBL() override;
    std::string getDeviceName() const override { return ctx_.deviceName(); }

    bool isRayTracingSupported() const override { return rt_.isSupported(); }
    void setHudItems(const std::vector<HudItem>& items) override { hudItems_ = items; }

private:
    bool initImGui(Window& window);
    void shutdownImGui();

    bool createSamplers();
    bool createDescriptorLayouts();
    bool createPipelineLayouts();
    bool createPersistentResources();
    bool createPipelines();
    void destroyPipelines();

    bool createRenderTargets(uint32_t renderW, uint32_t renderH, uint32_t outputW, uint32_t outputH);
    bool createShadowMap(uint32_t res);
    void destroyRenderTargets();
    void allocateAndUpdatePassDescriptors();

    void computeCascades(const CameraState& camera, float aspect, const glm::vec3& sunDir,
                         glm::mat4 outViewProj[gpu::kMaxCascades], glm::vec4& outSplits) const;
    void saveScreenshot(uint32_t swapImageIndex, const std::string& outputPath);
    EntityId rayPickFallback(int viewportX, int viewportY, const Registry& registry,
                             const CameraState& camera, const EditorState& editor) const;
    void drawHudOverlay(uint32_t vpW, uint32_t vpH) const;

    VkContext ctx_;
    MeshManager meshMgr_;
    IblBaker iblBaker_;
    RayTracingContext rt_;
    Window* window_ = nullptr;

    // ImGui resources
    VkDescriptorPool imguiPool_ = VK_NULL_HANDLE;
    VkDescriptorSet viewportImGuiSet_ = VK_NULL_HANDLE;
    bool imguiReady_ = false;
    std::vector<HudItem> hudItems_;

    // Samplers
    VkSampler linearClampSampler_ = VK_NULL_HANDLE;
    VkSampler nearestClampSampler_ = VK_NULL_HANDLE;
    VkSampler shadowSampler_ = VK_NULL_HANDLE;

    // Global & scene descriptor layouts
    VkDescriptorSetLayout globalSetLayout_ = VK_NULL_HANDLE; // Set 0
    VkDescriptorSetLayout sceneSetLayout_ = VK_NULL_HANDLE;  // Set 2

    // Per-pass Set 3 layouts
    VkDescriptorSetLayout cullPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout meshletCullPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout clusterPassLayout_ = VK_NULL_HANDLE; // Set 3 for cluster_cull, Set 4 for deferred_light
    VkDescriptorSetLayout rtClusterLayout_ = VK_NULL_HANDLE;   // Set 4 for deferred_light_rt
    VkDescriptorSetLayout foliagePassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout gtaoPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout ssgiPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout ssrPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout deferredPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout deferredRtPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout rtDenoisePassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout waterPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout volFogPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dustPassLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout taaPassLayout_ = VK_NULL_HANDLE;

    // Standalone Set 0 layouts
    VkDescriptorSetLayout skinningLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout hizLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout luminanceLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout bloomLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout compositeLayout_ = VK_NULL_HANDLE;

    // Pipeline layouts
    VkPipelineLayout cullPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout meshletCullPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout clusterCullPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout skinningPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout shadowPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout foliageShadowPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout gbufferPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout foliagePipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout gtaoPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout ssgiPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout ssrPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout deferredPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout deferredRtPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout rtDenoisePipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout waterPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout volFogPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout dustPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout taaPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout hizPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout luminancePipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout bloomPipeLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout compositePipeLayout_ = VK_NULL_HANDLE;

    // Pipelines
    VkPipeline cullPipe_ = VK_NULL_HANDLE;
    VkPipeline meshletCullPipe_ = VK_NULL_HANDLE;
    VkPipeline clusterCullPipe_ = VK_NULL_HANDLE;
    VkPipeline skinningPipe_ = VK_NULL_HANDLE;
    VkPipeline hizPipe_ = VK_NULL_HANDLE;
    VkPipeline shadowPipe_ = VK_NULL_HANDLE;
    VkPipeline foliageShadowPipe_ = VK_NULL_HANDLE;
    VkPipeline gbufferPipe_ = VK_NULL_HANDLE;
    VkPipeline gbufferWirePipe_ = VK_NULL_HANDLE;
    VkPipeline foliagePipe_ = VK_NULL_HANDLE;
    VkPipeline gtaoPipe_ = VK_NULL_HANDLE;
    VkPipeline ssgiPipe_ = VK_NULL_HANDLE;
    VkPipeline ssrPipe_ = VK_NULL_HANDLE;
    VkPipeline deferredPipe_ = VK_NULL_HANDLE;
    VkPipeline deferredRtPipe_ = VK_NULL_HANDLE;
    VkPipeline rtDenoisePipe_ = VK_NULL_HANDLE;
    VkPipeline waterPipe_ = VK_NULL_HANDLE;
    VkPipeline volFogPipe_ = VK_NULL_HANDLE;
    VkPipeline dustPipe_ = VK_NULL_HANDLE;
    VkPipeline taaPipe_ = VK_NULL_HANDLE;
    VkPipeline tsrPipe_ = VK_NULL_HANDLE;
    VkPipeline luminancePipe_ = VK_NULL_HANDLE;
    VkPipeline bloomDownPipe_ = VK_NULL_HANDLE;
    VkPipeline bloomUpPipe_ = VK_NULL_HANDLE;
    VkPipeline compositePipe_ = VK_NULL_HANDLE;

    // Per-frame pools & buffers
    VkDescriptorPool globalPool_ = VK_NULL_HANDLE;
    VkDescriptorSet globalSets_[gpu::kMaxFramesInFlight]{};
    VkDescriptorSet sceneSets_[gpu::kMaxFramesInFlight]{};
    VkDescriptorSet clusterSets_[gpu::kMaxFramesInFlight]{};
    VkDescriptorSet rtClusterSets_[gpu::kMaxFramesInFlight]{};
    VkDescriptorSet foliageSets_[gpu::kMaxFramesInFlight]{};
    VkDescriptorSet skinningSets_[gpu::kMaxFramesInFlight]{};
    VkAccelerationStructureKHR boundTlas_[gpu::kMaxFramesInFlight]{};
    uint64_t boundTlasGen_[gpu::kMaxFramesInFlight]{};

    GpuBuffer frameUbo_[gpu::kMaxFramesInFlight]{};
    GpuBuffer instanceBuf_[gpu::kMaxFramesInFlight]{};
    GpuBuffer lightBuf_[gpu::kMaxFramesInFlight]{};
    GpuBuffer drawCountReadback_[gpu::kMaxFramesInFlight]{};
    GpuBuffer clusterGridBuf_[gpu::kMaxFramesInFlight]{};
    GpuBuffer clusterIndicesBuf_[gpu::kMaxFramesInFlight]{};
    GpuBuffer meshletJobBuf_[gpu::kMaxFramesInFlight]{};
    GpuBuffer foliageBuf_[gpu::kMaxFramesInFlight]{};
    GpuBuffer boneMatrixBuf_[gpu::kMaxFramesInFlight]{};

    // GPU-driven indirect command & count buffers
    GpuBuffer indirectCmdBuf_;
    GpuBuffer drawCountBuf_;
    GpuBuffer exposureBuf_;
    GpuBuffer pickReadbackBuf_;

    // Adaptive shadow map (2048^2 in RT-shadow mode saves 192 MB VRAM; 4096^2 for raster shadows)
    GpuImage shadowMap_;
    std::array<VkImageView, gpu::kMaxCascades> shadowLayerViews_{};
    uint32_t shadowMapRes_ = 0;

    // Resolution-dependent descriptor pool
    VkDescriptorPool passDescPool_ = VK_NULL_HANDLE;
    VkDescriptorSet cullSet_ = VK_NULL_HANDLE;
    VkDescriptorSet meshletCullSets_[gpu::kMaxFramesInFlight]{};
    VkDescriptorSet gtaoSets_[3]{};
    VkDescriptorSet ssgiSet_ = VK_NULL_HANDLE;
    VkDescriptorSet ssrSet_ = VK_NULL_HANDLE;
    VkDescriptorSet deferredSet_ = VK_NULL_HANDLE;
    VkDescriptorSet deferredRtSet_ = VK_NULL_HANDLE;
    VkDescriptorSet rtDenoiseSets_[3]{};
    VkDescriptorSet waterSet_ = VK_NULL_HANDLE;
    VkDescriptorSet volFogSet_ = VK_NULL_HANDLE;
    VkDescriptorSet dustSet_ = VK_NULL_HANDLE;
    VkDescriptorSet taaSets_[2]{};
    VkDescriptorSet tsrSets_[2]{};
    VkDescriptorSet luminanceSets_[2]{};
    VkDescriptorSet luminanceTsrSets_[2]{};
    VkDescriptorSet compositeSets_[2]{};
    VkDescriptorSet compositeTsrSets_[2]{};
    std::vector<VkDescriptorSet> hizSets_;
    std::array<VkDescriptorSet, 2> bloomDown0Sets_{};
    std::array<VkDescriptorSet, 2> bloomDown0TsrSets_{};
    std::array<VkDescriptorSet, kBloomMipCount> bloomDownSets_{};
    std::array<VkDescriptorSet, kBloomMipCount - 1> bloomUpSets_{};

    // Resolution-dependent render targets
    uint32_t renderW_ = 0;
    uint32_t renderH_ = 0;
    uint32_t halfW_ = 0;
    uint32_t halfH_ = 0;
    uint32_t outputW_ = 0;
    uint32_t outputH_ = 0;
    uint32_t hizMipCount_ = 1;

    GpuImage gbAlbedoMetal_;
    GpuImage gbNormalRough_;
    GpuImage gbEmissiveAo_;
    GpuImage gbMotion_;
    GpuImage gbEntityId_;
    GpuImage gbDepth_;

    GpuImage hiZ_;
    std::vector<VkImageView> hiZMipViews_;

    GpuImage gtaoRaw_;
    GpuImage gtaoTemp_;
    GpuImage gtaoFinal_;
    GpuImage ssgi_;
    GpuImage ssr_;
    GpuImage volFog_;

    GpuImage rtGi_[2]{};
    GpuImage rtRefl_[2]{};

    GpuImage hdrLit_;
    GpuImage waterRefract_;
    GpuImage prevLit_;
    GpuImage taaHistory_[2]{};
    GpuImage tsrHistory_[2]{}; // output-resolution temporal super-resolution history

    std::array<GpuImage, kBloomMipCount> bloomMips_{};
    GpuImage ldrViewport_;

    // Temporal & frame tracking state
    uint32_t frameSlot_ = 0;
    uint64_t frameCounter_ = 0;
    uint32_t taaPing_ = 0;
    bool hasTaaHistory_ = false;
    bool hasTsrHistory_ = false;
    bool hasPrevLit_ = false;
    bool hasHiZ_ = false;
    bool prevUseRt_ = false;
    int  prevUpscalerMode_ = -1;
    bool resetTemporal_ = true;
    bool resetAdaptation_ = true;
    glm::mat4 prevUnjitteredViewProj_{1.0f};
    glm::vec2 prevJitterUV_{0.0f};
    glm::vec3 prevCamPos_{0.0f};
    glm::vec3 prevCamDir_{0.0f, 0.0f, -1.0f};

    bool pendingResize_ = false;
    uint32_t pendingResizeW_ = 0;
    uint32_t pendingResizeH_ = 0;

    bool screenshotPending_ = false;
    std::string screenshotPath_;

    // Dynamic resolution & telemetry
    float smoothedGpuMs_ = 0.0f;
    float dynResCooldown_ = 0.0f;
    uint32_t lastVisibleDraws_ = 0;
    uint32_t lastTotalInstances_ = 0;
    uint64_t lastTotalTriangles_ = 0;
    uint32_t lastClusterCount_ = 0;
    uint32_t lastFoliageCount_ = 0;
    uint32_t lastSkinnedCount_ = 0;
    uint32_t lastLodDowngrades_ = 0;
    bool initialized_ = false;

    struct WaterDrawItem {
        uint32_t meshIdx;
        uint32_t entityId;
        glm::mat4 model;
    };
    struct FoliageBatch {
        uint32_t meshIdx;
        uint32_t offset;
        uint32_t count;
        bool castShadows;
    };
    struct SkinnedDrawItem {
        uint32_t instanceIndex;
        uint32_t origMeshIdx;
        uint32_t dynMeshInfoSlot;
        uint32_t dstVertexOffset;
        uint32_t vertexCount;
        uint32_t indexCount;
        uint32_t firstIndex;
        uint32_t boneOffset;
        uint32_t boneCount;
        uint32_t skinAttrOffset;
        int32_t  restVertexOffset;
        bool     castShadows;
        glm::mat4 model;
    };

    struct LodDrawItem {
        uint32_t instanceIndex;
        uint32_t indexCount;
        uint32_t firstIndex;
        int32_t  vertexOffset;
    };

    std::vector<WaterDrawItem> waterItems_;
    std::vector<FoliageBatch> foliageBatches_;
    std::vector<SkinnedDrawItem> skinnedDraws_;
    std::vector<LodDrawItem> lodDraws_;
    std::vector<gpu::GpuInstance> frameInstances_;
    std::vector<gpu::GpuMeshletJob> frameMeshletJobs_;
    std::vector<RtInstanceDesc> frameRtInstances_;
    std::vector<gpu::GpuLight> frameLights_;

    // Cached culled foliage buffers to keep CPU overhead near zero
    std::vector<gpu::GpuFoliageInstance> cachedFoliage_;
    std::vector<FoliageBatch> cachedFoliageBatches_;
    uint64_t cachedFoliageTris_ = 0;
    uint64_t cachedFoliageSig_ = 0;
    uint64_t foliageCacheGen_ = 1;
    uint64_t foliageUploadedGen_[gpu::kMaxFramesInFlight]{};
    glm::vec3 cachedFoliageCamPos_{1e9f};
    glm::vec3 cachedFoliageCamDir_{0.0f, 0.0f, -1.0f};
    bool cachedFoliageValid_ = false;
};

} // namespace helios

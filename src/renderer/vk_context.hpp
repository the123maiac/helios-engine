#pragma once

#include "renderer/gpu_abi.hpp"

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <volk.h>
#include <vk_mem_alloc.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct GLFWwindow;

namespace helios {

struct VkContextFeatures {
    bool dynamicRendering = false;
    bool synchronization2 = false;
    bool descriptorIndexing = false;
    bool updateAfterBind = false;
    bool bufferDeviceAddress = false;
    bool drawIndirectCount = false;
    bool multiDrawIndirect = false;
    bool scalarBlockLayout = false;
    bool timelineSemaphore = false;
    bool shaderDrawParameters = false;
    bool samplerAnisotropy = false;
    bool fillModeNonSolid = false;
    bool rayTracingSupported = false;
    bool rayQuery = false;
    bool accelerationStructure = false;
    uint32_t asScratchAlignment = 256;
    bool debugUtils = false;
    bool validationEnabled = false;
    float maxAnisotropy = 1.0f;
    float timestampPeriodNs = 0.0f;
    bool timestampsSupported = false;
};

struct FrameSync {
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkSemaphore imageAvailable = VK_NULL_HANDLE;
    VkFence inFlight = VK_NULL_HANDLE;
    VkQueryPool queryPool = VK_NULL_HANDLE;
    uint32_t queryCount = 0;
    std::vector<std::string> passNames;
    std::vector<std::pair<std::string, float>> lastPassTimingsMs;
    float lastTotalGpuMs = 0.0f;
    bool hasSubmitted = false;
};

class VkContext {
public:
    static constexpr uint32_t kMaxQueriesPerFrame = 64;

    VkContext() = default;
    ~VkContext();

    VkContext(const VkContext&) = delete;
    VkContext& operator=(const VkContext&) = delete;

    bool init(GLFWwindow* window, bool enableValidation, uint32_t width, uint32_t height, bool vsync);
    void shutdown();
    void waitIdle() const;

    bool recreateSwapchain(uint32_t width, uint32_t height, bool vsync);
    void immediateSubmit(const std::function<void(VkCommandBuffer)>& fn) const;
    void setObjectName(VkObjectType type, uint64_t handle, const char* name) const;

    void readBackTimestamps(uint32_t frameIdx);
    void resetTimestamps(VkCommandBuffer cmd, uint32_t frameIdx);
    uint32_t writeTimestamp(VkCommandBuffer cmd, uint32_t frameIdx, VkPipelineStageFlags2 stage);

    // Getters
    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physicalDevice() const { return physicalDevice_; }
    VkDevice device() const { return device_; }
    VmaAllocator allocator() const { return allocator_; }
    VkSurfaceKHR surface() const { return surface_; }
    VkQueue graphicsQueue() const { return graphicsQueue_; }
    VkQueue presentQueue() const { return presentQueue_; }
    uint32_t graphicsFamily() const { return graphicsFamily_; }
    uint32_t presentFamily() const { return presentFamily_; }
    VkCommandPool uploadPool() const { return uploadPool_; }

    VkSwapchainKHR swapchain() const { return swapchain_; }
    VkFormat swapchainFormat() const { return swapchainFormat_; }
    VkExtent2D swapchainExtent() const { return swapchainExtent_; }
    const std::vector<VkImage>& swapchainImages() const { return swapchainImages_; }
    const std::vector<VkImageView>& swapchainImageViews() const { return swapchainImageViews_; }
    const std::vector<VkSemaphore>& renderFinishedSemaphores() const { return renderFinished_; }
    bool swapchainSupportsTransferSrc() const { return swapchainTransferSrc_; }
    bool vsync() const { return vsync_; }

    FrameSync& frame(uint32_t idx) { return frames_[idx]; }
    const FrameSync& frame(uint32_t idx) const { return frames_[idx]; }
    const VkContextFeatures& features() const { return features_; }
    const std::string& deviceName() const { return deviceName_; }
    float getVramUsedMB() const;
    uint64_t getBufferDeviceAddress(VkBuffer buffer) const;

    void recordFrameStats(uint32_t frameIdx, std::vector<std::pair<std::string, float>>& outTimings, float& outTotalMs) const;

private:
    bool createInstance(bool enableValidation);
    bool pickPhysicalDevice();
    bool createDevice();
    bool createAllocator();
    bool createSwapchain(uint32_t width, uint32_t height, bool vsync);
    void destroySwapchain();
    bool createCommandResources();

    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VmaAllocator allocator_ = VK_NULL_HANDLE;

    uint32_t graphicsFamily_ = 0;
    uint32_t presentFamily_ = 0;
    VkQueue graphicsQueue_ = VK_NULL_HANDLE;
    VkQueue presentQueue_ = VK_NULL_HANDLE;

    VkCommandPool uploadPool_ = VK_NULL_HANDLE;
    VkFence uploadFence_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkColorSpaceKHR swapchainColorSpace_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D swapchainExtent_{0, 0};
    std::vector<VkImage> swapchainImages_;
    std::vector<VkImageView> swapchainImageViews_;
    std::vector<VkSemaphore> renderFinished_;
    bool swapchainTransferSrc_ = false;
    bool vsync_ = false;

    FrameSync frames_[gpu::kMaxFramesInFlight]{};
    VkContextFeatures features_{};
    std::string deviceName_{"Unknown GPU"};
};

} // namespace helios

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1

#include "renderer/vk_context.hpp"
#include "core/log.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstring>
#include <set>

namespace helios {

namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT /*type*/,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void* /*userData*/) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        HELIOS_ERROR("Vulkan", "{}", data->pMessage ? data->pMessage : "(null)");
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        HELIOS_WARN("Vulkan", "{}", data->pMessage ? data->pMessage : "(null)");
    }
    return VK_FALSE;
}

bool hasLayer(const std::vector<VkLayerProperties>& layers, const char* name) {
    for (const auto& l : layers) {
        if (std::strcmp(l.layerName, name) == 0) return true;
    }
    return false;
}

bool hasExtension(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

} // namespace

VkContext::~VkContext() {
    shutdown();
}

bool VkContext::init(GLFWwindow* window, bool enableValidation, uint32_t width, uint32_t height, bool vsync) {
    if (volkInitialize() != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "Failed to initialize volk (Vulkan loader missing?)");
        return false;
    }

    if (!createInstance(enableValidation)) {
        return false;
    }

    if (glfwCreateWindowSurface(instance_, window, nullptr, &surface_) != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "Failed to create GLFW Vulkan window surface");
        return false;
    }

    if (!pickPhysicalDevice()) {
        return false;
    }

    if (!createDevice()) {
        return false;
    }

    if (!createAllocator()) {
        return false;
    }

    if (!createCommandResources()) {
        return false;
    }

    if (!createSwapchain(width, height, vsync)) {
        return false;
    }

    HELIOS_INFO("Vulkan", "Initialized Vulkan 1.3 on '{}' (validation={}, timestamps={}, dynamicRes-ready)",
                deviceName_, features_.validationEnabled, features_.timestampsSupported);
    return true;
}

void VkContext::shutdown() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
    }

    destroySwapchain();

    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        auto& f = frames_[i];
        if (f.queryPool != VK_NULL_HANDLE) {
            vkDestroyQueryPool(device_, f.queryPool, nullptr);
            f.queryPool = VK_NULL_HANDLE;
        }
        if (f.inFlight != VK_NULL_HANDLE) {
            vkDestroyFence(device_, f.inFlight, nullptr);
            f.inFlight = VK_NULL_HANDLE;
        }
        if (f.imageAvailable != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, f.imageAvailable, nullptr);
            f.imageAvailable = VK_NULL_HANDLE;
        }
        if (f.commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, f.commandPool, nullptr);
            f.commandPool = VK_NULL_HANDLE;
        }
    }

    if (uploadFence_ != VK_NULL_HANDLE) {
        vkDestroyFence(device_, uploadFence_, nullptr);
        uploadFence_ = VK_NULL_HANDLE;
    }
    if (uploadPool_ != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device_, uploadPool_, nullptr);
        uploadPool_ = VK_NULL_HANDLE;
    }

    if (allocator_ != VK_NULL_HANDLE) {
        vmaDestroyAllocator(allocator_);
        allocator_ = VK_NULL_HANDLE;
    }

    if (device_ != VK_NULL_HANDLE) {
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }

    if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }

    if (debugMessenger_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        vkDestroyDebugUtilsMessengerEXT(instance_, debugMessenger_, nullptr);
        debugMessenger_ = VK_NULL_HANDLE;
    }

    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
}

void VkContext::waitIdle() const {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
    }
}

bool VkContext::createInstance(bool enableValidation) {
    uint32_t layerCount = 0;
    vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
    std::vector<VkLayerProperties> availableLayers(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data());

    uint32_t extCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> availableExts(extCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &extCount, availableExts.data());

    std::vector<const char*> layers;
    if (enableValidation) {
        const char* valLayer = "VK_LAYER_KHRONOS_validation";
        if (hasLayer(availableLayers, valLayer)) {
            layers.push_back(valLayer);
            features_.validationEnabled = true;
        } else {
            HELIOS_WARN("Vulkan", "Validation layer requested but '{}' not found; continuing without validation.", valLayer);
        }
    }

    uint32_t glfwExtCount = 0;
    const char** glfwExts = glfwGetRequiredInstanceExtensions(&glfwExtCount);
    std::vector<const char*> extensions;
    for (uint32_t i = 0; i < glfwExtCount; ++i) {
        extensions.push_back(glfwExts[i]);
    }

    if (hasExtension(availableExts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        features_.debugUtils = true;
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "Helios Engine";
    appInfo.applicationVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
    appInfo.pEngineName = "Helios";
    appInfo.engineVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
    appInfo.apiVersion = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT debugCI{};
    debugCI.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    debugCI.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    debugCI.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    debugCI.pfnUserCallback = debugCallback;

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &appInfo;
    ci.enabledLayerCount = static_cast<uint32_t>(layers.size());
    ci.ppEnabledLayerNames = layers.data();
    ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
    if (features_.validationEnabled && features_.debugUtils) {
        ci.pNext = &debugCI;
    }

    VkResult res = vkCreateInstance(&ci, nullptr, &instance_);
    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vkCreateInstance failed ({})", static_cast<int>(res));
        return false;
    }

    volkLoadInstance(instance_);

    if (features_.validationEnabled && features_.debugUtils && vkCreateDebugUtilsMessengerEXT) {
        if (vkCreateDebugUtilsMessengerEXT(instance_, &debugCI, nullptr, &debugMessenger_) != VK_SUCCESS) {
            HELIOS_WARN("Vulkan", "Failed to create debug utils messenger");
        }
    }

    return true;
}

bool VkContext::pickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    if (count == 0) {
        HELIOS_ERROR("Vulkan", "No Vulkan physical devices found");
        return false;
    }
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    int bestScore = -1;
    VkPhysicalDevice bestDev = VK_NULL_HANDLE;
    uint32_t bestGfx = 0;
    uint32_t bestPresent = 0;

    for (VkPhysicalDevice dev : devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(dev, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }

        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &extCount, exts.data());
        if (!hasExtension(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            continue;
        }

        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qProps(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, qProps.data());

        int gfxIdx = -1;
        int presIdx = -1;
        for (uint32_t i = 0; i < qCount; ++i) {
            const bool gfx = (qProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                             (qProps[i].queueFlags & VK_QUEUE_COMPUTE_BIT);
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &present);
            if (gfx && present) {
                gfxIdx = static_cast<int>(i);
                presIdx = static_cast<int>(i);
                break;
            }
            if (gfx && gfxIdx < 0) gfxIdx = static_cast<int>(i);
            if (present && presIdx < 0) presIdx = static_cast<int>(i);
        }
        if (gfxIdx < 0 || presIdx < 0) continue;

        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 10000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 1000;

        VkPhysicalDeviceMemoryProperties memProps{};
        vkGetPhysicalDeviceMemoryProperties(dev, &memProps);
        for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i) {
            if (memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                score += static_cast<int>(std::min<uint64_t>(memProps.memoryHeaps[i].size / (256ULL * 1024 * 1024), 500));
            }
        }

        if (score > bestScore) {
            bestScore = score;
            bestDev = dev;
            bestGfx = static_cast<uint32_t>(gfxIdx);
            bestPresent = static_cast<uint32_t>(presIdx);
        }
    }

    if (bestDev == VK_NULL_HANDLE) {
        HELIOS_ERROR("Vulkan", "No suitable Vulkan 1.3 GPU found");
        return false;
    }

    physicalDevice_ = bestDev;
    graphicsFamily_ = bestGfx;
    presentFamily_ = bestPresent;

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physicalDevice_, &props);
    deviceName_ = props.deviceName;
    features_.maxAnisotropy = props.limits.maxSamplerAnisotropy;
    features_.timestampPeriodNs = props.limits.timestampPeriod;

    uint32_t qCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &qCount, nullptr);
    std::vector<VkQueueFamilyProperties> qProps(qCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &qCount, qProps.data());
    features_.timestampsSupported = (props.limits.timestampComputeAndGraphics ||
                                     qProps[graphicsFamily_].timestampValidBits > 0) &&
                                    props.limits.timestampPeriod > 0.0f;

    return true;
}

bool VkContext::createDevice() {
    VkPhysicalDeviceVulkan13Features sup13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features sup12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features sup11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 sup2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    sup2.pNext = &sup11;
    sup11.pNext = &sup12;
    sup12.pNext = &sup13;

    // Query optional vendor-neutral Hardware Ray Tracing extensions
    uint32_t extCount = 0;
    vkEnumerateDeviceExtensionProperties(physicalDevice_, nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> availExts(extCount);
    vkEnumerateDeviceExtensionProperties(physicalDevice_, nullptr, &extCount, availExts.data());
    const bool hasAS = hasExtension(availExts, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
    const bool hasRQ = hasExtension(availExts, VK_KHR_RAY_QUERY_EXTENSION_NAME);
    const bool hasDHO = hasExtension(availExts, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);

    VkPhysicalDeviceAccelerationStructureFeaturesKHR supAS{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR supRQ{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    if (hasAS && hasRQ && hasDHO) {
        sup13.pNext = &supAS;
        supAS.pNext = &supRQ;
    }

    vkGetPhysicalDeviceFeatures2(physicalDevice_, &sup2);

    if (!sup13.dynamicRendering || !sup13.synchronization2) {
        HELIOS_ERROR("Vulkan", "GPU lacks required Vulkan 1.3 dynamicRendering / synchronization2");
        return false;
    }

    VkPhysicalDeviceFeatures2 en2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan11Features en11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features en12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features en13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    en2.pNext = &en11;
    en11.pNext = &en12;
    en12.pNext = &en13;

    // Vulkan 1.0 core features
    if (sup2.features.samplerAnisotropy) {
        en2.features.samplerAnisotropy = VK_TRUE;
        features_.samplerAnisotropy = true;
    }
    if (sup2.features.multiDrawIndirect) {
        en2.features.multiDrawIndirect = VK_TRUE;
        features_.multiDrawIndirect = true;
    }
    if (sup2.features.fillModeNonSolid) {
        en2.features.fillModeNonSolid = VK_TRUE;
        features_.fillModeNonSolid = true;
    }
    if (sup2.features.fragmentStoresAndAtomics) {
        en2.features.fragmentStoresAndAtomics = VK_TRUE;
    }
    if (sup2.features.shaderImageGatherExtended) {
        en2.features.shaderImageGatherExtended = VK_TRUE;
    }
    if (sup2.features.shaderSampledImageArrayDynamicIndexing) {
        en2.features.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
    }
    if (sup2.features.independentBlend) {
        en2.features.independentBlend = VK_TRUE;
    }
    if (sup2.features.depthClamp) {
        en2.features.depthClamp = VK_TRUE;
    }

    // Vulkan 1.1 features
    if (sup11.shaderDrawParameters) {
        en11.shaderDrawParameters = VK_TRUE;
        features_.shaderDrawParameters = true;
    }

    // Vulkan 1.2 features
    if (sup12.descriptorIndexing &&
        sup12.runtimeDescriptorArray &&
        sup12.descriptorBindingPartiallyBound &&
        sup12.shaderSampledImageArrayNonUniformIndexing) {
        en12.descriptorIndexing = VK_TRUE;
        en12.runtimeDescriptorArray = VK_TRUE;
        en12.descriptorBindingPartiallyBound = VK_TRUE;
        en12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        features_.descriptorIndexing = true;
    }
    if (sup12.descriptorBindingSampledImageUpdateAfterBind &&
        sup12.descriptorBindingUpdateUnusedWhilePending) {
        en12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        en12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        features_.updateAfterBind = true;
    }
    if (sup12.drawIndirectCount) {
        en12.drawIndirectCount = VK_TRUE;
        features_.drawIndirectCount = true;
    }
    if (sup12.bufferDeviceAddress) {
        en12.bufferDeviceAddress = VK_TRUE;
        features_.bufferDeviceAddress = true;
    }
    if (sup12.scalarBlockLayout) {
        en12.scalarBlockLayout = VK_TRUE;
        features_.scalarBlockLayout = true;
    }
    if (sup12.timelineSemaphore) {
        en12.timelineSemaphore = VK_TRUE;
        features_.timelineSemaphore = true;
    }

    // Vulkan 1.3 features
    en13.dynamicRendering = VK_TRUE;
    en13.synchronization2 = VK_TRUE;
    features_.dynamicRendering = true;
    features_.synchronization2 = true;
    if (sup13.shaderDemoteToHelperInvocation) {
        en13.shaderDemoteToHelperInvocation = VK_TRUE;
    }
    if (sup13.maintenance4) {
        en13.maintenance4 = VK_TRUE;
    }

    std::vector<const char*> deviceExts = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR enAS{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR enRQ{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};

    if (hasAS && hasRQ && hasDHO &&
        features_.bufferDeviceAddress &&
        supAS.accelerationStructure &&
        supRQ.rayQuery) {
        enAS.accelerationStructure = VK_TRUE;
        enRQ.rayQuery = VK_TRUE;
        en13.pNext = &enAS;
        enAS.pNext = &enRQ;
        deviceExts.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        deviceExts.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        deviceExts.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        features_.accelerationStructure = true;
        features_.rayQuery = true;
        features_.rayTracingSupported = true;

        VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &asProps;
        vkGetPhysicalDeviceProperties2(physicalDevice_, &p2);
        features_.asScratchAlignment = std::max<uint32_t>(asProps.minAccelerationStructureScratchOffsetAlignment, 128u);
    }

    std::set<uint32_t> uniqueFamilies = {graphicsFamily_, presentFamily_};
    std::vector<VkDeviceQueueCreateInfo> queueCIs;
    float priority = 1.0f;
    for (uint32_t fam : uniqueFamilies) {
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = fam;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;
        queueCIs.push_back(qci);
    }

    VkDeviceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    ci.pNext = &en2;
    ci.queueCreateInfoCount = static_cast<uint32_t>(queueCIs.size());
    ci.pQueueCreateInfos = queueCIs.data();
    ci.enabledExtensionCount = static_cast<uint32_t>(deviceExts.size());
    ci.ppEnabledExtensionNames = deviceExts.data();

    VkResult res = vkCreateDevice(physicalDevice_, &ci, nullptr, &device_);
    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vkCreateDevice failed ({})", static_cast<int>(res));
        return false;
    }

    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, graphicsFamily_, 0, &graphicsQueue_);
    vkGetDeviceQueue(device_, presentFamily_, 0, &presentQueue_);

    HELIOS_INFO("Vulkan", "Features: indirectCount={} multiDraw={} descIdx={} bda={} rayQuery={} asScratchAlign={} aniso={:.0f}x",
                features_.drawIndirectCount, features_.multiDrawIndirect,
                features_.descriptorIndexing, features_.bufferDeviceAddress,
                features_.rayTracingSupported, features_.asScratchAlignment, features_.maxAnisotropy);
    return true;
}

bool VkContext::createAllocator() {
    VmaVulkanFunctions funcs{};
    funcs.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    funcs.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo ci{};
    ci.vulkanApiVersion = VK_API_VERSION_1_3;
    ci.physicalDevice = physicalDevice_;
    ci.device = device_;
    ci.instance = instance_;
    ci.pVulkanFunctions = &funcs;
    if (features_.bufferDeviceAddress) {
        ci.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    }

    VkResult res = vmaCreateAllocator(&ci, &allocator_);
    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vmaCreateAllocator failed ({})", static_cast<int>(res));
        return false;
    }
    return true;
}

bool VkContext::createCommandResources() {
    VkCommandPoolCreateInfo uploadPCI{};
    uploadPCI.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    uploadPCI.queueFamilyIndex = graphicsFamily_;
    uploadPCI.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(device_, &uploadPCI, nullptr, &uploadPool_) != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "Failed to create upload command pool");
        return false;
    }

    VkFenceCreateInfo fenceCI{};
    fenceCI.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(device_, &fenceCI, nullptr, &uploadFence_) != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "Failed to create upload fence");
        return false;
    }

    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        auto& f = frames_[i];
        VkCommandPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.queueFamilyIndex = graphicsFamily_;
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        if (vkCreateCommandPool(device_, &pci, nullptr, &f.commandPool) != VK_SUCCESS) {
            return false;
        }

        VkCommandBufferAllocateInfo cbAI{};
        cbAI.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbAI.commandPool = f.commandPool;
        cbAI.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbAI.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(device_, &cbAI, &f.commandBuffer) != VK_SUCCESS) {
            return false;
        }

        VkSemaphoreCreateInfo semCI{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (vkCreateSemaphore(device_, &semCI, nullptr, &f.imageAvailable) != VK_SUCCESS) {
            return false;
        }

        VkFenceCreateInfo fCI{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fCI.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(device_, &fCI, nullptr, &f.inFlight) != VK_SUCCESS) {
            return false;
        }

        if (features_.timestampsSupported) {
            VkQueryPoolCreateInfo qpCI{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qpCI.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qpCI.queryCount = kMaxQueriesPerFrame;
            if (vkCreateQueryPool(device_, &qpCI, nullptr, &f.queryPool) != VK_SUCCESS) {
                f.queryPool = VK_NULL_HANDLE;
            }
        }
    }
    return true;
}

bool VkContext::createSwapchain(uint32_t width, uint32_t height, bool vsync) {
    vsync_ = vsync;

    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice_, surface_, &caps);

    uint32_t fmtCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fmtCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, formats.data());

    VkSurfaceFormatKHR chosenFmt = formats[0];
    for (const auto& f : formats) {
        // Prefer B8G8R8A8_UNORM + sRGB nonlinear because composite.comp already encodes sRGB
        // and ImGui renders sRGB UI colors directly without double-gamma.
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosenFmt = f;
            break;
        }
    }

    uint32_t pmCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice_, surface_, &pmCount, nullptr);
    std::vector<VkPresentModeKHR> modes(pmCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice_, surface_, &pmCount, modes.data());

    VkPresentModeKHR chosenMode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync) {
        for (auto m : modes) {
            if (m == VK_PRESENT_MODE_MAILBOX_KHR) {
                chosenMode = m;
                break;
            }
            if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) {
                chosenMode = m;
            }
        }
    }

    VkExtent2D extent{};
    if (caps.currentExtent.width != UINT32_MAX) {
        extent = caps.currentExtent;
    } else {
        extent.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        return false;
    }

    uint32_t imageCount = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount) {
        imageCount = caps.maxImageCount;
    }

    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    swapchainTransferSrc_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    if (swapchainTransferSrc_) {
        usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }

    VkSwapchainCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface = surface_;
    ci.minImageCount = imageCount;
    ci.imageFormat = chosenFmt.format;
    ci.imageColorSpace = chosenFmt.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = usage;
    uint32_t qIndices[2] = {graphicsFamily_, presentFamily_};
    if (graphicsFamily_ != presentFamily_) {
        ci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = 2;
        ci.pQueueFamilyIndices = qIndices;
    } else {
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = chosenMode;
    ci.clipped = VK_TRUE;

    VkResult res = vkCreateSwapchainKHR(device_, &ci, nullptr, &swapchain_);
    if (res != VK_SUCCESS) {
        HELIOS_ERROR("Vulkan", "vkCreateSwapchainKHR failed ({})", static_cast<int>(res));
        return false;
    }

    swapchainFormat_ = chosenFmt.format;
    swapchainColorSpace_ = chosenFmt.colorSpace;
    swapchainExtent_ = extent;

    uint32_t actualCount = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &actualCount, nullptr);
    swapchainImages_.resize(actualCount);
    vkGetSwapchainImagesKHR(device_, swapchain_, &actualCount, swapchainImages_.data());

    swapchainImageViews_.resize(actualCount);
    renderFinished_.resize(actualCount);
    VkSemaphoreCreateInfo semCI{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < actualCount; ++i) {
        VkImageViewCreateInfo ivCI{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivCI.image = swapchainImages_[i];
        ivCI.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivCI.format = swapchainFormat_;
        ivCI.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivCI.subresourceRange.levelCount = 1;
        ivCI.subresourceRange.layerCount = 1;
        vkCreateImageView(device_, &ivCI, nullptr, &swapchainImageViews_[i]);
        vkCreateSemaphore(device_, &semCI, nullptr, &renderFinished_[i]);
    }
    return true;
}

void VkContext::destroySwapchain() {
    for (auto sem : renderFinished_) {
        if (sem != VK_NULL_HANDLE) vkDestroySemaphore(device_, sem, nullptr);
    }
    renderFinished_.clear();

    for (auto iv : swapchainImageViews_) {
        if (iv != VK_NULL_HANDLE) vkDestroyImageView(device_, iv, nullptr);
    }
    swapchainImageViews_.clear();
    swapchainImages_.clear();

    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

bool VkContext::recreateSwapchain(uint32_t width, uint32_t height, bool vsync) {
    if (width == 0 || height == 0) return false;
    waitIdle();
    destroySwapchain();
    return createSwapchain(width, height, vsync);
}

void VkContext::immediateSubmit(const std::function<void(VkCommandBuffer)>& fn) const {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = uploadPool_;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device_, &ai, &cmd);

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    fn(cmd);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkResetFences(device_, 1, &uploadFence_);
    vkQueueSubmit(graphicsQueue_, 1, &si, uploadFence_);
    vkWaitForFences(device_, 1, &uploadFence_, VK_TRUE, UINT64_MAX);
    vkFreeCommandBuffers(device_, uploadPool_, 1, &cmd);
}

void VkContext::setObjectName(VkObjectType type, uint64_t handle, const char* name) const {
    if (!features_.debugUtils || !vkSetDebugUtilsObjectNameEXT || !handle || !name) return;
    VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    info.objectType = type;
    info.objectHandle = handle;
    info.pObjectName = name;
    vkSetDebugUtilsObjectNameEXT(device_, &info);
}

void VkContext::readBackTimestamps(uint32_t frameIdx) {
    auto& f = frames_[frameIdx];
    if (!features_.timestampsSupported || f.queryPool == VK_NULL_HANDLE || !f.hasSubmitted || f.queryCount < 2) {
        return;
    }
    std::vector<uint64_t> values(f.queryCount, 0);
    VkResult res = vkGetQueryPoolResults(
        device_, f.queryPool, 0, f.queryCount,
        values.size() * sizeof(uint64_t), values.data(),
        sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
    if (res != VK_SUCCESS) {
        return;
    }
    const double nsToMs = static_cast<double>(features_.timestampPeriodNs) * 1e-6;
    f.lastPassTimingsMs.clear();
    const size_t pairCount = std::min(f.passNames.size(), static_cast<size_t>(f.queryCount / 2));
    for (size_t i = 0; i < pairCount; ++i) {
        const uint64_t t0 = values[i * 2];
        const uint64_t t1 = values[i * 2 + 1];
        const float ms = (t1 >= t0) ? static_cast<float>(static_cast<double>(t1 - t0) * nsToMs) : 0.0f;
        f.lastPassTimingsMs.emplace_back(f.passNames[i], ms);
    }
    const uint64_t first = values.front();
    const uint64_t last = values[f.queryCount - 1];
    f.lastTotalGpuMs = (last >= first) ? static_cast<float>(static_cast<double>(last - first) * nsToMs) : 0.0f;
}

void VkContext::resetTimestamps(VkCommandBuffer cmd, uint32_t frameIdx) {
    auto& f = frames_[frameIdx];
    f.queryCount = 0;
    f.passNames.clear();
    if (features_.timestampsSupported && f.queryPool != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(cmd, f.queryPool, 0, kMaxQueriesPerFrame);
    }
}

uint32_t VkContext::writeTimestamp(VkCommandBuffer cmd, uint32_t frameIdx, VkPipelineStageFlags2 stage) {
    auto& f = frames_[frameIdx];
    if (!features_.timestampsSupported || f.queryPool == VK_NULL_HANDLE || f.queryCount >= kMaxQueriesPerFrame) {
        return UINT32_MAX;
    }
    const uint32_t q = f.queryCount++;
    vkCmdWriteTimestamp2(cmd, stage, f.queryPool, q);
    return q;
}

void VkContext::recordFrameStats(uint32_t frameIdx, std::vector<std::pair<std::string, float>>& outTimings, float& outTotalMs) const {
    const auto& f = frames_[frameIdx];
    outTimings = f.lastPassTimingsMs;
    outTotalMs = f.lastTotalGpuMs;
}

float VkContext::getVramUsedMB() const {
    if (allocator_ == VK_NULL_HANDLE) return 0.0f;
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(allocator_, budgets);
    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memProps);
    uint64_t used = 0;
    for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i) {
        if (memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            used += budgets[i].statistics.allocationBytes;
        }
    }
    return static_cast<float>(static_cast<double>(used) / (1024.0 * 1024.0));
}

uint64_t VkContext::getBufferDeviceAddress(VkBuffer buffer) const {
    if (!features_.bufferDeviceAddress || buffer == VK_NULL_HANDLE || device_ == VK_NULL_HANDLE) {
        return 0;
    }
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer;
    return vkGetBufferDeviceAddress(device_, &info);
}

} // namespace helios

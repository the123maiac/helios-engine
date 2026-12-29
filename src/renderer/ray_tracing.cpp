#include "renderer/ray_tracing.hpp"
#include "renderer/render_graph.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <cstring>

namespace helios {

namespace {

uint64_t alignUp(uint64_t value, uint64_t align) {
    return (align > 0) ? ((value + align - 1) & ~(align - 1)) : value;
}

void toVkTransform(const glm::mat4& m, VkTransformMatrixKHR& out) {
    // GLM is column-major; VkTransformMatrixKHR is 3x4 row-major
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            out.matrix[r][c] = m[c][r];
        }
    }
}

} // namespace

bool RayTracingContext::init(const VkContext& ctx) {
    supported_ = ctx.features().rayTracingSupported;
    if (!supported_) {
        HELIOS_INFO("RayTracing", "Hardware Ray Tracing unavailable; using software CSM + SSGI/SSR fallback.");
        return true;
    }
    scratchAlign_ = std::max<uint32_t>(ctx.features().asScratchAlignment, 128u);

    // Pre-allocate TLAS slots cleanly (4096 initial cap avoids mid-scene reallocation)
    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        tlasInstanceCap_[i] = 1024;
        prevTlasCount_[i] = UINT32_MAX;
        prevTlasTopologySig_[i] = 0;
        prevTlasTransformSig_[i] = 0;
        tlasBuilt_[i] = false;
        if (!tlasInstanceBuf_[i].create(
                ctx,
                static_cast<VkDeviceSize>(tlasInstanceCap_[i]) * sizeof(VkAccelerationStructureInstanceKHR),
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "TLAS_Instances")) {
            supported_ = false;
            return false;
        }
        ctx.immediateSubmit([&](VkCommandBuffer cmd) {
            buildTlas(cmd, ctx, i, {});
        });
    }

    HELIOS_INFO("RayTracing", "Hardware Ray Tracing ready (VK_KHR_ray_query + AS, scratchAlign={}B)", scratchAlign_);
    return true;
}

void RayTracingContext::shutdown(const VkContext& ctx) {
    if (ctx.device() == VK_NULL_HANDLE) return;

    for (auto& [k, entry] : staticBlas_) {
        destroyBlas(ctx, entry);
    }
    staticBlas_.clear();

    for (uint32_t i = 0; i < gpu::kMaxFramesInFlight; ++i) {
        for (auto& [k, entry] : dynamicBlas_[i]) {
            destroyBlas(ctx, entry);
        }
        dynamicBlas_[i].clear();
        dynScratch_[i].destroy(ctx);
        destroyBlas(ctx, tlas_[i]);
        tlasInstanceBuf_[i].destroy(ctx);
        tlasScratch_[i].destroy(ctx);
        tlasInstanceCap_[i] = 0;
    }
    supported_ = false;
}

void RayTracingContext::destroyBlas(const VkContext& ctx, BlasEntry& entry) {
    if (entry.handle != VK_NULL_HANDLE && vkDestroyAccelerationStructureKHR) {
        vkDestroyAccelerationStructureKHR(ctx.device(), entry.handle, nullptr);
        entry.handle = VK_NULL_HANDLE;
    }
    entry.buffer.destroy(ctx);
    entry.deviceAddress = 0;
}

void RayTracingContext::invalidateStaticBlas(const VkContext& ctx, uint32_t meshIdx) {
    auto it = staticBlas_.find(meshIdx);
    if (it != staticBlas_.end()) {
        destroyBlas(ctx, it->second);
        staticBlas_.erase(it);
    }
}

void RayTracingContext::invalidateAllStaticBlas(const VkContext& ctx) {
    for (auto& [k, entry] : staticBlas_) {
        destroyBlas(ctx, entry);
    }
    staticBlas_.clear();
}

bool RayTracingContext::ensureScratch(const VkContext& ctx, GpuBuffer& scratch, VkDeviceSize requiredBytes,
                                      uint64_t& outAlignedAddr) {
    const VkDeviceSize needed = requiredBytes + scratchAlign_;
    if (scratch.buffer == VK_NULL_HANDLE || scratch.size < needed) {
        const VkDeviceSize allocSize = std::max<VkDeviceSize>(needed, 1024ULL * 1024ULL);
        if (!scratch.create(ctx, allocSize,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "AS_Scratch")) {
            return false;
        }
    }
    const uint64_t baseAddr = ctx.getBufferDeviceAddress(scratch.buffer);
    outAlignedAddr = alignUp(baseAddr, scratchAlign_);
    return outAlignedAddr != 0;
}

uint64_t RayTracingContext::ensureStaticBlas(
    const VkContext& ctx,
    uint32_t meshIdx,
    uint64_t vbBaseAddr,
    uint64_t ibBaseAddr,
    uint32_t vertexCount,
    int32_t  vertexOffset,
    uint32_t indexCount,
    uint32_t firstIndex) {
    if (!supported_ || vertexCount == 0 || indexCount < 3 || vbBaseAddr == 0 || ibBaseAddr == 0) {
        return 0;
    }
    auto it = staticBlas_.find(meshIdx);
    if (it != staticBlas_.end() && it->second.deviceAddress != 0) {
        return it->second.deviceAddress;
    }

    const uint32_t primCount = indexCount / 3;
    VkAccelerationStructureGeometryTrianglesDataKHR tri{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
    tri.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tri.vertexData.deviceAddress = vbBaseAddr + static_cast<uint64_t>(vertexOffset) * sizeof(gpu::Vertex);
    tri.vertexStride = sizeof(gpu::Vertex);
    tri.maxVertex = vertexCount - 1;
    tri.indexType = VK_INDEX_TYPE_UINT32;
    tri.indexData.deviceAddress = ibBaseAddr + static_cast<uint64_t>(firstIndex) * sizeof(uint32_t);
    tri.transformData.deviceAddress = 0;

    VkAccelerationStructureGeometryKHR geom{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.geometry.triangles = tri;
    geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;

    VkAccelerationStructureBuildGeometryInfoKHR bgi{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bgi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bgi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bgi.geometryCount = 1;
    bgi.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizes{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(
        ctx.device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bgi, &primCount, &sizes);

    BlasEntry entry{};
    entry.primitiveCount = primCount;
    entry.vertexCount = vertexCount;
    entry.vertexOffset = vertexOffset;
    entry.firstIndex = firstIndex;

    if (!entry.buffer.create(ctx, sizes.accelerationStructureSize,
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "StaticBLAS")) {
        return 0;
    }

    VkAccelerationStructureCreateInfoKHR asci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    asci.buffer = entry.buffer.buffer;
    asci.size = sizes.accelerationStructureSize;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    if (vkCreateAccelerationStructureKHR(ctx.device(), &asci, nullptr, &entry.handle) != VK_SUCCESS) {
        entry.buffer.destroy(ctx);
        return 0;
    }

    GpuBuffer scratch;
    uint64_t scratchAddr = 0;
    if (!ensureScratch(ctx, scratch, sizes.buildScratchSize, scratchAddr)) {
        destroyBlas(ctx, entry);
        return 0;
    }

    bgi.dstAccelerationStructure = entry.handle;
    bgi.scratchData.deviceAddress = scratchAddr;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;

    ctx.immediateSubmit([&](VkCommandBuffer cmd) {
        vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bgi, &pRange);
        rg::memoryBarrier(cmd,
            VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
            VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    });

    scratch.destroy(ctx);

    VkAccelerationStructureDeviceAddressInfoKHR dai{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    dai.accelerationStructure = entry.handle;
    entry.deviceAddress = vkGetAccelerationStructureDeviceAddressKHR(ctx.device(), &dai);

    staticBlas_[meshIdx] = std::move(entry);
    return staticBlas_[meshIdx].deviceAddress;
}

uint64_t RayTracingContext::buildDynamicBlas(
    VkCommandBuffer cmd,
    const VkContext& ctx,
    uint32_t frameIdx,
    uint32_t dynamicKey,
    uint64_t vbBaseAddr,
    uint64_t ibBaseAddr,
    uint32_t vertexCount,
    int32_t  vertexOffset,
    uint32_t indexCount,
    uint32_t firstIndex) {
    if (!supported_ || frameIdx >= gpu::kMaxFramesInFlight || vertexCount == 0 || indexCount < 3) {
        return 0;
    }

    const uint32_t primCount = indexCount / 3;
    VkAccelerationStructureGeometryTrianglesDataKHR tri{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
    tri.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tri.vertexData.deviceAddress = vbBaseAddr + static_cast<uint64_t>(vertexOffset) * sizeof(gpu::Vertex);
    tri.vertexStride = sizeof(gpu::Vertex);
    tri.maxVertex = vertexCount - 1;
    tri.indexType = VK_INDEX_TYPE_UINT32;
    tri.indexData.deviceAddress = ibBaseAddr + static_cast<uint64_t>(firstIndex) * sizeof(uint32_t);

    VkAccelerationStructureGeometryKHR geom{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.geometry.triangles = tri;
    geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;

    VkAccelerationStructureBuildGeometryInfoKHR bgi{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bgi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bgi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    bgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bgi.geometryCount = 1;
    bgi.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizes{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(
        ctx.device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bgi, &primCount, &sizes);

    auto& entry = dynamicBlas_[frameIdx][dynamicKey];
    if (entry.handle == VK_NULL_HANDLE || entry.buffer.size < sizes.accelerationStructureSize ||
        entry.primitiveCount != primCount) {
        destroyBlas(ctx, entry);
        if (!entry.buffer.create(ctx, std::max<VkDeviceSize>(sizes.accelerationStructureSize, 256),
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "DynamicBLAS")) {
            return 0;
        }
        VkAccelerationStructureCreateInfoKHR asci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        asci.buffer = entry.buffer.buffer;
        asci.size = entry.buffer.size;
        asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        if (vkCreateAccelerationStructureKHR(ctx.device(), &asci, nullptr, &entry.handle) != VK_SUCCESS) {
            destroyBlas(ctx, entry);
            return 0;
        }
        VkAccelerationStructureDeviceAddressInfoKHR dai{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        dai.accelerationStructure = entry.handle;
        entry.deviceAddress = vkGetAccelerationStructureDeviceAddressKHR(ctx.device(), &dai);
        entry.primitiveCount = primCount;
        entry.vertexCount = vertexCount;
        entry.vertexOffset = vertexOffset;
        entry.firstIndex = firstIndex;
    }

    uint64_t scratchAddr = 0;
    if (!ensureScratch(ctx, dynScratch_[frameIdx], sizes.buildScratchSize, scratchAddr)) {
        return 0;
    }

    bgi.dstAccelerationStructure = entry.handle;
    bgi.scratchData.deviceAddress = scratchAddr;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bgi, &pRange);

    // Serialize dynamic scratch reuse cleanly if multiple skinned entities exist
    rg::memoryBarrier(cmd,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);

    return entry.deviceAddress;
}

void RayTracingContext::buildTlas(
    VkCommandBuffer cmd,
    const VkContext& ctx,
    uint32_t frameIdx,
    const std::vector<RtInstanceDesc>& instances) {
    if (!supported_ || frameIdx >= gpu::kMaxFramesInFlight) return;

    const uint32_t count = static_cast<uint32_t>(instances.size());
    lastTlasInstances_ = count;

    // Fast FNV-1a signatures: topology (BLAS addr + customIndex + mask) vs transforms
    uint64_t topoSig = 14695981039346656037ULL;
    uint64_t xformSig = 14695981039346656037ULL;
    auto mix = [](uint64_t& h, uint64_t v) { h = (h ^ v) * 1099511628211ULL; };
    mix(topoSig, count);
    for (uint32_t i = 0; i < count; ++i) {
        mix(topoSig, instances[i].blasAddress);
        mix(topoSig, (static_cast<uint64_t>(instances[i].instanceCustomIndex) << 8) | instances[i].mask);
        uint64_t raw[8];
        std::memcpy(raw, &instances[i].model[0][0], sizeof(raw));
        for (int k = 0; k < 8; ++k) mix(xformSig, raw[k]);
    }

    auto& tlasEntry = tlas_[frameIdx];
    const bool sameTopo = tlasBuilt_[frameIdx] && tlasEntry.handle != VK_NULL_HANDLE &&
                          prevTlasCount_[frameIdx] == count && prevTlasTopologySig_[frameIdx] == topoSig;
    if (sameTopo && prevTlasTransformSig_[frameIdx] == xformSig) {
        // Scene static for this frame slot — skip TLAS build completely!
        return;
    }

    if (count > tlasInstanceCap_[frameIdx]) {
        const uint32_t newCap = std::max(count * 2u, 1024u);
        if (!tlasInstanceBuf_[frameIdx].create(
                ctx,
                static_cast<VkDeviceSize>(newCap) * sizeof(VkAccelerationStructureInstanceKHR),
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                "TLAS_Instances")) {
            return;
        }
        tlasInstanceCap_[frameIdx] = newCap;
    }

    if (count > 0) {
        auto* dst = static_cast<VkAccelerationStructureInstanceKHR*>(tlasInstanceBuf_[frameIdx].mapped);
        for (uint32_t i = 0; i < count; ++i) {
            auto& out = dst[i];
            std::memset(&out, 0, sizeof(out));
            toVkTransform(instances[i].model, out.transform);
            out.instanceCustomIndex = instances[i].instanceCustomIndex & 0x00FFFFFFu;
            out.mask = instances[i].mask;
            out.instanceShaderBindingTableRecordOffset = 0;
            out.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            out.accelerationStructureReference = instances[i].blasAddress;
        }
        rg::bufferBarrier(cmd, tlasInstanceBuf_[frameIdx].buffer,
            VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT,
            VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT);
    }

    VkAccelerationStructureGeometryInstancesDataKHR instData{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
    instData.arrayOfPointers = VK_FALSE;
    instData.data.deviceAddress = ctx.getBufferDeviceAddress(tlasInstanceBuf_[frameIdx].buffer);

    VkAccelerationStructureGeometryKHR geom{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geom.geometry.instances = instData;

    const bool doUpdate = sameTopo && (count > 0);
    VkAccelerationStructureBuildGeometryInfoKHR bgi{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bgi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    bgi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    bgi.mode = doUpdate ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                        : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bgi.geometryCount = 1;
    bgi.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizes{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(
        ctx.device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bgi, &count, &sizes);

    bool recreated = false;
    if (tlasEntry.handle == VK_NULL_HANDLE || tlasEntry.buffer.size < sizes.accelerationStructureSize) {
        destroyBlas(ctx, tlasEntry);
        const VkDeviceSize allocSize = std::max<VkDeviceSize>(sizes.accelerationStructureSize, 65536);
        if (!tlasEntry.buffer.create(ctx, allocSize,
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0, "TLAS")) {
            return;
        }
        VkAccelerationStructureCreateInfoKHR asci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        asci.buffer = tlasEntry.buffer.buffer;
        asci.size = allocSize;
        asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        if (vkCreateAccelerationStructureKHR(ctx.device(), &asci, nullptr, &tlasEntry.handle) != VK_SUCCESS) {
            destroyBlas(ctx, tlasEntry);
            return;
        }
        VkAccelerationStructureDeviceAddressInfoKHR dai{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        dai.accelerationStructure = tlasEntry.handle;
        tlasEntry.deviceAddress = vkGetAccelerationStructureDeviceAddressKHR(ctx.device(), &dai);
        ++tlasGen_[frameIdx];
        recreated = true;
    }

    const VkDeviceSize reqScratch = doUpdate && !recreated ? sizes.updateScratchSize : sizes.buildScratchSize;
    uint64_t scratchAddr = 0;
    if (!ensureScratch(ctx, tlasScratch_[frameIdx], reqScratch, scratchAddr)) {
        return;
    }

    if (doUpdate && !recreated) {
        bgi.srcAccelerationStructure = tlasEntry.handle;
        bgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    } else {
        bgi.srcAccelerationStructure = VK_NULL_HANDLE;
        bgi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    }
    bgi.dstAccelerationStructure = tlasEntry.handle;
    bgi.scratchData.deviceAddress = scratchAddr;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = count;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bgi, &pRange);

    prevTlasCount_[frameIdx] = count;
    prevTlasTopologySig_[frameIdx] = topoSig;
    prevTlasTransformSig_[frameIdx] = xformSig;
    tlasBuilt_[frameIdx] = true;

    rg::memoryBarrier(cmd,
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
}

} // namespace helios

#pragma once

// Single source of truth for CPU <-> GPU ABI in Helios Engine 3.0.
// MUST match engine/src/shaders/common/common.glsl byte-for-byte.
// Convention: Right-handed Y-up world space, meters, Vulkan clip space:
//   - proj[1][1] *= -1.0f (top of screen is NDC y = -1, uv.y = 0)
//   - front-face winding stays VK_FRONT_FACE_COUNTER_CLOCKWISE
//   - depth range [0, 1] (near = 0, far = 1, clear = 1.0, compare = LESS_OR_EQUAL)

#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>

namespace helios::gpu {

constexpr uint32_t kMaxBindlessTextures = 4096;
constexpr uint32_t kMaxBindlessCubemaps = 16;
constexpr uint32_t kMaxCascades         = 4;
constexpr uint32_t kMaxInstances        = 16384;
constexpr uint32_t kMaxMaterials        = 2048;
constexpr uint32_t kMaxLights           = 512;
constexpr uint32_t kMaxMeshes           = 2048;
constexpr uint32_t kMaxMeshlets         = 65536;
constexpr uint32_t kMaxMeshletJobs      = 65536;
constexpr uint32_t kMaxFoliageInstances = 65536;
constexpr uint32_t kMaxSkinBones        = 128;
constexpr uint32_t kMaxSkinnedEntities  = 32;
constexpr uint32_t kMaxDrawLists        = 8; // 0=main, 1..4=CSM cascades 0..3, 5..7=reserved

// Clustered Many-Light 3D Froxel Grid (16x9x24 = 3456 clusters)
constexpr uint32_t kClusterX            = 16;
constexpr uint32_t kClusterY            = 9;
constexpr uint32_t kClusterZ            = 24;
constexpr uint32_t kTotalClusters       = kClusterX * kClusterY * kClusterZ;
constexpr uint32_t kMaxLightsPerCluster = 64;

constexpr uint32_t kMeshletMaxTris      = 128;
constexpr uint32_t kMeshletMaxIndices   = kMeshletMaxTris * 3;

constexpr uint32_t kShadowMapSize       = 4096;
constexpr uint32_t kSkyCubeSize         = 1024;
constexpr uint32_t kIrradianceSize      = 64;
constexpr uint32_t kPrefilterSize       = 256;
constexpr uint32_t kPrefilterMipLevels  = 5;
constexpr uint32_t kBrdfLutSize         = 512;
constexpr uint32_t kMaxFramesInFlight   = 2;

// Reserved default bindless texture indices (always populated at startup)
constexpr uint32_t kTexWhite   = 0; // (255,255,255,255) linear/sRGB white
constexpr uint32_t kTexNormal  = 1; // (128,128,255,255) flat tangent-space normal
constexpr uint32_t kTexORM     = 2; // (255,128,  0,255) AO=1, Roughness=0.5, Metallic=0
constexpr uint32_t kTexBlack   = 3; // (  0,  0,  0,255) black emissive

// FrameUBO.flags bitmask
constexpr uint32_t kFlagShadowsEnabled    = 1u << 0;
constexpr uint32_t kFlagIblEnabled        = 1u << 1;
constexpr uint32_t kFlagFogEnabled        = 1u << 2;
constexpr uint32_t kFlagTaaEnabled        = 1u << 3;
constexpr uint32_t kFlagAutoExposure      = 1u << 4;
constexpr uint32_t kFlagDebugBounds       = 1u << 5;
constexpr uint32_t kFlagCameraReset       = 1u << 6;
constexpr uint32_t kFlagSunShadowFlipY    = 1u << 7; // reserved
constexpr uint32_t kFlagRtEnabled         = 1u << 8;
constexpr uint32_t kFlagRtShadows         = 1u << 9;
constexpr uint32_t kFlagRtReflections     = 1u << 10;
constexpr uint32_t kFlagRtGi              = 1u << 11;
constexpr uint32_t kFlagClustered         = 1u << 12;
constexpr uint32_t kFlagMeshlets          = 1u << 13;
constexpr uint32_t kFlagFoliage           = 1u << 14;

// GpuInstance.flags bitmask
constexpr uint32_t kInstCastShadow        = 1u << 0;
constexpr uint32_t kInstIsWater           = 1u << 1;
constexpr uint32_t kInstNoCull            = 1u << 2;
constexpr uint32_t kInstVisible           = 1u << 3;
constexpr uint32_t kInstSkinned           = 1u << 4;
constexpr uint32_t kInstFoliage           = 1u << 5;

// GpuMaterial.flags bitmask
constexpr uint32_t kMatAlphaCutout        = 1u << 0;
constexpr uint32_t kMatDoubleSided        = 1u << 1;
constexpr uint32_t kMatIsWater            = 1u << 2;
constexpr uint32_t kMatHasNormalMap       = 1u << 3;
constexpr uint32_t kMatHasOrmMap          = 1u << 4;
constexpr uint32_t kMatHasEmissiveMap     = 1u << 5;
constexpr uint32_t kMatIsGrid             = 1u << 6; // procedural anti-aliased studio grid (EditorGrid)
constexpr uint32_t kMatIsFoliage          = 1u << 7; // wind sway + backlit SSS translucency
constexpr uint32_t kMatIsVoxelAtlas       = 1u << 8; // 16x16 voxel PBR atlas + baked AO/tint in tangent.rgb + tile in tangent.w

// Light types (GpuLight.positionType.w)
constexpr uint32_t kLightDirectional      = 0;
constexpr uint32_t kLightPoint            = 1;
constexpr uint32_t kLightSpot             = 2;

// -----------------------------------------------------------------------------
// Vertex Layout (48 bytes, location 0..3)
// -----------------------------------------------------------------------------
struct alignas(4) Vertex {
    glm::vec3 pos;      // location 0, R32G32B32_SFLOAT,    offset 0
    glm::vec3 normal;   // location 1, R32G32B32_SFLOAT,    offset 12
    glm::vec2 uv;       // location 2, R32G32_SFLOAT,       offset 24
    glm::vec4 tangent;  // location 3, R32G32B32A32_SFLOAT, offset 32 (xyz + handedness sign w)
};
static_assert(sizeof(Vertex) == 48, "Vertex must be 48 bytes");

// Raw std430 view of Vertex (3 vec4s = 48B, no scalarBlockLayout required)
struct alignas(16) GpuRestVertex {
    glm::vec4 v0; // px, py, pz, nx
    glm::vec4 v1; // ny, nz, u,  v
    glm::vec4 v2; // tx, ty, tz, tw
};
static_assert(sizeof(GpuRestVertex) == 48, "GpuRestVertex must be 48 bytes");

// Skinning attributes per vertex (32 bytes, std430)
struct alignas(16) GpuSkinVertex {
    glm::uvec4 joints;
    glm::vec4  weights;
};
static_assert(sizeof(GpuSkinVertex) == 32, "GpuSkinVertex must be 32 bytes");

// -----------------------------------------------------------------------------
// Set 0, Binding 0: Frame Global UBO (std140)
// -----------------------------------------------------------------------------
struct alignas(16) FrameUBO {
    glm::mat4 view;
    glm::mat4 proj;             // unjittered projection (Y-flipped for Vulkan)
    glm::mat4 projJittered;     // jittered projection (Y-flipped for Vulkan)
    glm::mat4 viewProj;         // projJittered * view
    glm::mat4 invView;
    glm::mat4 invProj;          // inverse(projJittered)
    glm::mat4 invViewProj;      // inverse(viewProj)
    glm::mat4 prevViewProj;     // previous frame UNJITTERED viewProj for motion vectors
    glm::mat4 unjitteredViewProj;
    glm::mat4 cascadeViewProj[kMaxCascades];

    glm::vec4 cascadeSplits;    // view-space far split distances (positive meters) x,y,z,w
    glm::vec4 cameraPos;        // xyz = world pos, w = nearPlane
    glm::vec4 cameraDir;        // xyz = forward dir, w = farPlane
    glm::vec4 renderSize;       // x = renderW, y = renderH, z = 1/renderW, w = 1/renderH
    glm::vec4 outputSize;       // x = outputW, y = outputH, z = 1/outputW, w = 1/outputH
    glm::vec4 jitter;           // xy = current jitter in UV space, zw = prev jitter in UV space
    glm::vec4 sunDir;           // xyz = normalized direction TOWARD the sun, w = sunIntensity
    glm::vec4 sunColor;         // rgb = linear sun color, w = timeOfDay (0..24)
    glm::vec4 skyTint;          // rgb = sky tint multiplier, w = waterLevel
    glm::vec4 fogParams;        // x = fogDensity, y = fogHeightFalloff, z = volumetricIntensity, w = time (seconds)
    glm::vec4 postParams;       // x = gtaoStrength, y = ssgiStrength, z = ssrStrength, w = bloomIntensity
    glm::vec4 exposureParams;   // x = exposureBias (stops), y = deltaTime, z = frameIndex (float), w = iblIntensity

    uint32_t lightCount;
    uint32_t materialCount;
    uint32_t instanceCount;
    uint32_t meshCount;

    uint32_t flags;             // kFlag* bitmask
    uint32_t tonemapMode;       // 0 = AgX, 1 = ACES
    uint32_t skyCubeSlot;       // reserved (0)
    uint32_t pad0;

    // v3 extensions (appended cleanly at end)
    glm::vec4 windParams;       // x = windDirX, y = windDirZ, z = windSpeed, w = foliageEnabled (0/1)
    glm::uvec4 clusterParams;   // x = 16, y = 9, z = 24, w = maxLightsPerCluster (64)
    uint32_t upscalerMode;      // 0 = Native/TAA, 1 = Helios TSR, 2 = CAS
    uint32_t meshletJobCount;
    uint32_t foliageCount;
    uint32_t rtFrameFlags;      // parity / reserved
};
static_assert(sizeof(FrameUBO) % 16 == 0, "FrameUBO must be 16-byte aligned");

// -----------------------------------------------------------------------------
// Set 2, Binding 0: GpuMaterial (std430, 80 bytes)
// -----------------------------------------------------------------------------
struct alignas(16) GpuMaterial {
    glm::vec4 baseColorFactor;  // rgba linear multiplier
    glm::vec4 emissiveFactor;   // rgb = linear emissive, w = emissiveStrength
    glm::vec4 pbrParams;        // x = roughness, y = metallic, z = alphaCutoff, w = normalScale
    uint32_t  albedoTex;        // bindless index into Set 1 binding 0
    uint32_t  normalTex;        // bindless index into Set 1 binding 0
    uint32_t  ormTex;           // bindless index into Set 1 binding 0 (R=AO, G=Roughness, B=Metallic)
    uint32_t  emissiveTex;      // bindless index into Set 1 binding 0
    uint32_t  flags;            // kMat* bitmask
    float     uvScaleX;
    float     uvScaleY;
    float     pad0;
};
static_assert(sizeof(GpuMaterial) == 80, "GpuMaterial must be 80 bytes");

// -----------------------------------------------------------------------------
// Set 2, Binding 1: GpuInstance (std430, 176 bytes)
// -----------------------------------------------------------------------------
struct alignas(16) GpuInstance {
    glm::mat4 model;
    glm::mat4 prevModel;
    glm::vec4 albedoTint;       // rgba multiplier over material baseColorFactor
    float     roughnessMul;
    float     metallicMul;
    float     emissiveMul;
    uint32_t  meshIndex;
    uint32_t  materialIndex;
    uint32_t  entityId;         // ECS EntityId written to G-Buffer RT4 (R32_UINT)
    uint32_t  flags;            // kInst* bitmask
    uint32_t  pad0;
};
static_assert(sizeof(GpuInstance) == 176, "GpuInstance must be 176 bytes");

// -----------------------------------------------------------------------------
// Set 2, Binding 2: GpuLight (std430, 64 bytes)
// -----------------------------------------------------------------------------
struct alignas(16) GpuLight {
    glm::vec4 positionType;     // xyz = world pos, w = float(type): 0=dir, 1=point, 2=spot
    glm::vec4 colorIntensity;   // rgb = linear color, w = intensity
    glm::vec4 directionRange;   // xyz = normalized direction (for spot/dir), w = range (meters)
    glm::vec4 spotAngles;       // x = cos(innerCone), y = cos(outerCone), z = castShadows (0/1), w = pad
};
static_assert(sizeof(GpuLight) == 64, "GpuLight must be 64 bytes");

// -----------------------------------------------------------------------------
// Set 2, Binding 3: GpuMeshInfo (std430, 80 bytes)
// -----------------------------------------------------------------------------
struct alignas(16) GpuMeshInfo {
    glm::vec4 sphereBounds;     // xyz = local center, w = radius
    glm::vec4 aabbMin;          // xyz = local min, w = pad
    glm::vec4 aabbMax;          // xyz = local max, w = pad
    uint32_t  indexCount;
    uint32_t  firstIndex;
    int32_t   vertexOffset;
    uint32_t  flags;
    uint32_t  firstMeshlet;
    uint32_t  meshletCount;
    uint32_t  vertexCount;
    uint32_t  pad0;
};
static_assert(sizeof(GpuMeshInfo) == 80, "GpuMeshInfo must be 80 bytes");

// -----------------------------------------------------------------------------
// Set 2, Binding 4: DrawIndexedIndirectCommand (20 bytes)
// -----------------------------------------------------------------------------
struct DrawIndexedIndirectCmd {
    uint32_t indexCount;
    uint32_t instanceCount;
    uint32_t firstIndex;
    int32_t  vertexOffset;
    uint32_t firstInstance;
};
static_assert(sizeof(DrawIndexedIndirectCmd) == 20, "DrawIndexedIndirectCmd must be 20 bytes");

// -----------------------------------------------------------------------------
// v3 Meshlet, Foliage & Cluster Structs (std430)
// -----------------------------------------------------------------------------
struct alignas(16) GpuMeshlet {
    glm::vec4 sphereBounds;     // xyz = local center, w = radius
    glm::vec4 coneAxisCutoff;   // xyz = normalized avg normal axis, w = cos(halfAngle + 90deg), 1.0 = no cone cull
    uint32_t  firstIndex;       // absolute index offset in MegaIndexBuffer
    uint32_t  indexCount;       // <= 384 (multiple of 3)
    int32_t   vertexOffset;     // base vertex in MegaVertexBuffer
    uint32_t  meshIndex;
};
static_assert(sizeof(GpuMeshlet) == 48, "GpuMeshlet must be 48 bytes");

struct GpuMeshletJob {
    uint32_t instanceIndex;
    uint32_t meshletIndex;
};
static_assert(sizeof(GpuMeshletJob) == 8, "GpuMeshletJob must be 8 bytes");

struct alignas(16) GpuFoliageInstance {
    glm::mat4 model;
    float     windStrength;
    uint32_t  materialIndex;
    uint32_t  entityId;
    uint32_t  flags;            // bit 0 = castShadows
};
static_assert(sizeof(GpuFoliageInstance) == 80, "GpuFoliageInstance must be 80 bytes");

// -----------------------------------------------------------------------------
// Push Constant Structs (all <= 128 bytes)
// -----------------------------------------------------------------------------
struct CullPushConstants {
    glm::mat4 viewProj;
    glm::vec2 hizSize;
    uint32_t  hizMipCount;
    uint32_t  hizValid;
    uint32_t  instanceCount;
    uint32_t  drawListIndex;
    uint32_t  cmdSliceOffset;
    uint32_t  cullMode;
};
static_assert(sizeof(CullPushConstants) <= 128, "CullPushConstants exceeds 128 bytes");

struct MeshletCullPushConstants {
    glm::mat4 viewProj;
    glm::vec3 cameraPos;
    uint32_t  jobCount;
    glm::vec2 hizSize;
    uint32_t  hizMipCount;
    uint32_t  hizValid;
    uint32_t  drawListIndex;
    uint32_t  cmdSliceOffset;
    uint32_t  pad0;
    uint32_t  pad1;
};
static_assert(sizeof(MeshletCullPushConstants) <= 128, "MeshletCullPushConstants exceeds 128 bytes");

struct ClusterCullPushConstants {
    glm::vec4 screenSize;       // x=renderW, y=renderH, z=1/renderW, w=1/renderH
    float     zNear;
    float     zFar;
    uint32_t  lightCount;
    uint32_t  maxLightsPerCluster;
    uint32_t  gridX;
    uint32_t  gridY;
    uint32_t  gridZ;
    uint32_t  pad0;
};
static_assert(sizeof(ClusterCullPushConstants) <= 128, "ClusterCullPushConstants exceeds 128 bytes");

struct SkinningPushConstants {
    uint32_t vertexCount;
    uint32_t restVertexOffset;
    uint32_t skinAttrOffset;
    uint32_t boneOffset;
    uint32_t dstVertexOffset;
    uint32_t boneCount;
    uint32_t pad0;
    uint32_t pad1;
};
static_assert(sizeof(SkinningPushConstants) <= 128, "SkinningPushConstants exceeds 128 bytes");

struct FoliagePushConstants {
    float    time;
    uint32_t foliageOffset;
    uint32_t passType;          // 0 = gbuffer, 1 = shadow
    uint32_t cascadeIndex;
};
static_assert(sizeof(FoliagePushConstants) <= 128, "FoliagePushConstants exceeds 128 bytes");

struct RtLightPushConstants {
    uint32_t rtShadows;
    uint32_t rtReflections;
    uint32_t rtGi;
    uint32_t frameIndex;
};
static_assert(sizeof(RtLightPushConstants) <= 128, "RtLightPushConstants exceeds 128 bytes");

struct RtDenoisePushConstants {
    glm::vec2 invSize;
    uint32_t  stepSize;
    uint32_t  applyToLit;
    uint32_t  rtGi;
    uint32_t  rtReflections;
    uint32_t  frameIndex;
    uint32_t  pad0;
};
static_assert(sizeof(RtDenoisePushConstants) <= 128, "RtDenoisePushConstants exceeds 128 bytes");

struct HiZPushConstants {
    glm::vec2 srcSize;
    glm::vec2 dstSize;
    uint32_t  srcMip;
    uint32_t  isFirstPass;
};

struct ShadowPushConstants {
    uint32_t cascadeIndex;
};

struct GtaoPushConstants {
    glm::vec2 invSize;
    uint32_t  passMode;
    uint32_t  frameIndex;
    float     radius;
    float     strength;
    float     pad0;
    float     pad1;
};

struct SsgiPushConstants {
    glm::vec2 invSize;
    uint32_t  frameIndex;
    uint32_t  hasPrevLit;
    float     strength;
    float     radius;
    float     pad0;
    float     pad1;
};

struct SsrPushConstants {
    glm::vec2 invSize;
    uint32_t  frameIndex;
    uint32_t  hasPrevLit;
    float     strength;
    float     maxRoughness;
    float     pad0;
    float     pad1;
};

struct VolumetricPushConstants {
    glm::vec2 invSize;
    uint32_t  frameIndex;
    uint32_t  steps;
    float     density;
    float     heightFalloff;
    float     intensity;
    float     maxDistance;
};

struct WaterPushConstants {
    glm::mat4 model;
    glm::vec2 screenInvSize;
    float     time;
    float     waterLevel;
    uint32_t  entityId;
    uint32_t  pad0;
};

struct DustPushConstants {
    glm::vec3 volumeCenter;
    float     time;
    glm::vec3 volumeHalfExtent;
    float     particleSize;
    uint32_t  particleCount;
    float     sunIntensity;
    float     pad0;
    float     pad1;
};

struct TaaPushConstants {
    glm::vec2 invSize;
    uint32_t  resetHistory;
    uint32_t  enabled;
    float     sharpness;
    float     blendFactor;
    float     pad0;
    float     pad1;
};

struct TsrPushConstants {
    glm::vec2 renderInvSize;
    glm::vec2 outputInvSize;
    uint32_t  resetHistory;
    uint32_t  upscalerMode;     // 0 = Native/TAA, 1 = Helios TSR, 2 = CAS
    float     sharpness;
    float     blendFactor;
};
static_assert(sizeof(TsrPushConstants) <= 128, "TsrPushConstants exceeds 128 bytes");

struct LuminancePushConstants {
    glm::vec2 invSize;
    uint32_t  width;
    uint32_t  height;
    float     minLogLum;
    float     maxLogLum;
    float     deltaTime;
    float     adaptSpeed;
    uint32_t  resetAdaptation;
    uint32_t  pad0;
};

struct BloomPushConstants {
    glm::vec2 srcInvSize;
    glm::vec2 dstInvSize;
    float     threshold;
    float     knee;
    float     filterRadius;
    uint32_t  isFirstPass;
};

struct CompositePushConstants {
    glm::vec2 invOutputSize;
    float     bloomIntensity;
    float     exposureBias;
    uint32_t  autoExposure;
    uint32_t  tonemapMode;
    float     vignetteStrength;
    uint32_t  fogEnabled;
};

struct IblPushConstants {
    glm::vec4 sunDir;
    glm::vec4 skyTint;
    uint32_t  size;
    uint32_t  mipLevel;
    uint32_t  sampleCount;
    float     timeOfDay;
};

} // namespace helios::gpu
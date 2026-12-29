#ifndef HELIOS_GLOBALS_GLSL
#define HELIOS_GLOBALS_GLSL

// -----------------------------------------------------------------------------
// Helios Engine - Global Pipeline Descriptor Sets (Sets 0, 1, 2)
// Included by main pipeline shaders (cull, shadow, gbuffer, lighting, water,
// volumetric_fog, dust, taa). NOT included by standalone ibl/hiz/bloom/composite.
// -----------------------------------------------------------------------------

#include "common/common.glsl"

// Set 0: Frame Globals (shared across VERT | FRAG | COMP)
layout(set = 0, binding = 0, std140) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    mat4 projJittered;
    mat4 viewProj;
    mat4 invView;
    mat4 invProj;
    mat4 invViewProj;
    mat4 prevViewProj;
    mat4 unjitteredViewProj;
    mat4 cascadeViewProj[4];

    vec4 cascadeSplits;
    vec4 cameraPos;      // xyz = world pos, w = nearPlane
    vec4 cameraDir;      // xyz = forward dir, w = farPlane
    vec4 renderSize;     // w, h, 1/w, 1/h
    vec4 outputSize;     // w, h, 1/w, 1/h
    vec4 jitter;         // xy = curr UV jitter, zw = prev UV jitter
    vec4 sunDir;         // xyz = normalized dir TOWARD sun, w = sunIntensity
    vec4 sunColor;       // rgb = linear sun color, w = timeOfDay (0..24)
    vec4 skyTint;        // rgb = sky tint multiplier, w = waterLevel
    vec4 fogParams;      // x = density, y = heightFalloff, z = volIntensity, w = time
    vec4 postParams;     // x = gtao, y = ssgi, z = ssr, w = bloom
    vec4 exposureParams; // x = biasStops, y = dt, z = frameIdx, w = iblIntensity

    uint lightCount;
    uint materialCount;
    uint instanceCount;
    uint meshCount;

    uint flags;
    uint tonemapMode;
    uint skyCubeSlot;
    uint pad0;

    // v3 extensions (match gpu_abi.hpp byte-for-byte)
    vec4 windParams;     // x = windDirX, y = windDirZ, z = windSpeed, w = foliageEnabled
    uvec4 clusterParams; // x = 16, y = 9, z = 24, w = maxLightsPerCluster (64)
    uint upscalerMode;   // 0 = Native/TAA, 1 = Helios TSR, 2 = CAS
    uint meshletJobCount;
    uint foliageCount;
    uint rtFrameFlags;
} uFrame;

layout(set = 0, binding = 1) uniform sampler2DArray uShadowMap;
layout(set = 0, binding = 2) uniform samplerCube    uSkyCube;
layout(set = 0, binding = 3) uniform samplerCube    uIrradianceCube;
layout(set = 0, binding = 4) uniform samplerCube    uPrefilterCube;
layout(set = 0, binding = 5) uniform sampler2D      uBrdfLut;

// Set 1: Bindless Textures (UPDATE_AFTER_BIND | PARTIALLY_BOUND)
layout(set = 1, binding = 0) uniform sampler2D   uTextures[4096];
layout(set = 1, binding = 1) uniform samplerCube uCubemaps[16];

// Set 2: Scene SSBOs (std430)
layout(set = 2, binding = 0, std430) readonly buffer MaterialBuffer {
    GpuMaterial uMaterials[];
};

layout(set = 2, binding = 1, std430) readonly buffer InstanceBuffer {
    GpuInstance uInstances[];
};

layout(set = 2, binding = 2, std430) readonly buffer LightBuffer {
    GpuLight uLights[];
};

layout(set = 2, binding = 3, std430) readonly buffer MeshInfoBuffer {
    GpuMeshInfo uMeshes[];
};

layout(set = 2, binding = 4, std430) buffer IndirectCmdBuffer {
    DrawIndexedIndirectCmd uIndirectCmds[];
};

layout(set = 2, binding = 5, std430) buffer DrawCountBuffer {
    uint uDrawCounts[];
};

#endif // HELIOS_GLOBALS_GLSL

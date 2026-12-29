#version 460

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - Cascaded Shadow Map Depth Pass (Vertex)
// Supports standard alpha-cutout AND 16x16 VoxelAtlasCutout leaf shadows.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;

layout(push_constant) uniform ShadowPush {
    uint cascadeIndex;
} pc;

layout(location = 0) out vec2 vUv;
layout(location = 1) flat out uint vMaterialIndex;
layout(location = 2) flat out float vTileIndex;

void main() {
    GpuInstance inst = uInstances[gl_InstanceIndex];
    GpuMaterial mat = uMaterials[inst.materialIndex];

    vec4 worldPos = inst.model * vec4(inPos, 1.0);
    uint cIdx = min(pc.cascadeIndex, 3u);
    gl_Position = uFrame.cascadeViewProj[cIdx] * worldPos;

    if ((mat.flags & HELIOS_MAT_IS_VOXEL_ATLAS) != 0u) {
        vUv = inUv;
        vTileIndex = inTangent.w;
    } else {
        vUv = inUv * vec2(mat.uvScaleX, mat.uvScaleY);
        vTileIndex = 0.0;
    }
    vMaterialIndex = inst.materialIndex;
}

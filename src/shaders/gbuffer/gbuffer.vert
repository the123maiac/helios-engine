#version 460

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - Deferred G-Buffer Pass (Vertex)
// Indirect instanced rendering via uInstances[gl_InstanceIndex].
// Supports standard PBR meshes AND VoxelAtlas greedy-meshed chunks (preserving
// baked AO/shade/tint in tangent.xyz and tileIndex in tangent.w unmodified!).
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;

layout(location = 0) out vec3 vWorldNormal;
layout(location = 1) out vec4 vWorldTangent;
layout(location = 2) out vec2 vUv;
layout(location = 3) out vec4 vCurrClipUnjittered;
layout(location = 4) out vec4 vPrevClip;
layout(location = 5) flat out uint vInstanceIndex;

void main() {
    uint instIdx = uint(gl_InstanceIndex);
    GpuInstance inst = uInstances[instIdx];
    GpuMaterial mat = uMaterials[inst.materialIndex];

    vec4 worldPos = inst.model * vec4(inPos, 1.0);
    vec4 prevWorldPos = inst.prevModel * vec4(inPos, 1.0);

    gl_Position = uFrame.viewProj * worldPos;
    vCurrClipUnjittered = uFrame.unjitteredViewProj * worldPos;
    vPrevClip = uFrame.prevViewProj * prevWorldPos;

    mat3 model3 = mat3(inst.model);
    float det = determinant(model3);
    mat3 normalMat = (abs(det) > 1e-8) ? transpose(inverse(model3)) : model3;

    vWorldNormal = safeNormalize(normalMat * inNormal, vec3(0.0, 1.0, 0.0));

    if ((mat.flags & HELIOS_MAT_IS_VOXEL_ATLAS) != 0u) {
        // Preserve baked color/AO/face-shade (rgb) and 16x16 atlas tile index (w)!
        vWorldTangent = inTangent;
        vUv = inUv;
    } else {
        vec3 wTan = safeNormalize(model3 * inTangent.xyz, vec3(1.0, 0.0, 0.0));
        vWorldTangent = vec4(wTan, inTangent.w);
        vUv = inUv * vec2(mat.uvScaleX, mat.uvScaleY);
    }

    vInstanceIndex = instIdx;
}

#version 460

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - GPU-Instanced Foliage CSM Depth Pass (Vertex, Round 1)
// Matches gbuffer/foliage.vert wind sway so dappled leaf shadows match canopies.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;

layout(set = 3, binding = 0, std430) readonly buffer FoliageBuffer {
    GpuFoliageInstance uFoliage[];
};

layout(push_constant) uniform FoliagePush {
    float time;
    uint foliageOffset;
    uint passType;
    uint cascadeIndex;
} pc;

layout(location = 0) out vec2 vUv;
layout(location = 1) flat out uint vMaterialIndex;

void main() {
    GpuFoliageInstance fi = uFoliage[pc.foliageOffset + uint(gl_InstanceIndex)];
    GpuMaterial mat = uMaterials[fi.materialIndex];

    vec4 wp = fi.model * vec4(inPos, 1.0);
    float localH = max(inPos.y, 0.0);
    vec2 wDir = safeNormalize(vec3(uFrame.windParams.x, 0.0, uFrame.windParams.y), vec3(0.8, 0.0, 0.6)).xz;
    float wSpeed = max(uFrame.windParams.z, 0.0) * fi.windStrength;
    if (wSpeed > 1e-4 && localH > 0.005) {
        vec3 instOrigin = fi.model[3].xyz;
        float phase = dot(instOrigin.xz, wDir) * 0.34 + pc.time * (1.45 + wSpeed * 0.55);
        float gust = sin(phase) * 0.52 + sin(phase * 2.17 + instOrigin.z * 0.62) * 0.28 + 0.20;
        float grassMask = 1.0 - smoothstep(1.2, 3.0, localH);
        float bend = mix(min(localH * 0.085, 0.45), square(clamp(localH * 0.72, 0.0, 1.35)), grassMask);
        float amp = mix(0.24, 0.17, grassMask);
        wp.xz += wDir * gust * bend * amp * wSpeed;
    }

    gl_Position = uFrame.cascadeViewProj[min(pc.cascadeIndex, 3u)] * wp;
    vUv = inUv * vec2(mat.uvScaleX, mat.uvScaleY);
    vMaterialIndex = fi.materialIndex;
}

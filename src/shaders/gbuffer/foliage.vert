#version 460

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - GPU-Instanced Foliage G-Buffer Pass (Vertex, Round 1)
// Dual-frequency meadow gust waves + subtle gentle tree crown sway (stem-rooted),
// volumetric canopy AO/crown height attributes, and per-instance variation seed.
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

layout(location = 0) out vec3 vWorldNormal;
layout(location = 1) out vec4 vWorldTangent;
layout(location = 2) out vec2 vUv;
layout(location = 3) out vec4 vCurrClipUnjittered;
layout(location = 4) out vec4 vPrevClip;
layout(location = 5) out vec3 vCanopyInfo; // x = heightT [0..1], y = radialAO [0..1], z = instHash [0..1]
layout(location = 6) flat out uint vMaterialIndex;
layout(location = 7) flat out uint vEntityId;

vec3 computeWindOffset(vec3 baseWorldPos, vec3 localPos, float strength, float t) {
    vec2 wDir = safeNormalize(vec3(uFrame.windParams.x, 0.0, uFrame.windParams.y), vec3(0.8, 0.0, 0.6)).xz;
    float wSpeed = max(uFrame.windParams.z, 0.0) * strength;
    float localH = max(localPos.y, 0.0);
    if (wSpeed <= 1e-4 || localH <= 0.005) {
        return vec3(0.0);
    }

    // Traveling meadow wave gusts + local branch/blade flutter
    float phase = dot(baseWorldPos.xz, wDir) * 0.34 + t * (1.45 + wSpeed * 0.55);
    float gust = sin(phase) * 0.52 + sin(phase * 2.17 + baseWorldPos.z * 0.62) * 0.28 + 0.20;
    float flutter = cos(t * 3.6 + baseWorldPos.x * 4.1 + localPos.z * 3.3 + localH * 2.2) * 0.16;

    // Grass bends expressively near tips; tall trees sway gently at outer crown
    float grassMask = 1.0 - smoothstep(1.2, 3.0, localH);
    float bend = mix(min(localH * 0.085, 0.45), square(clamp(localH * 0.72, 0.0, 1.35)), grassMask);
    float amp = mix(0.24, 0.17, grassMask);

    vec2 perp = vec2(-wDir.y, wDir.x);
    vec2 disp = (wDir * gust + perp * flutter) * bend * amp * wSpeed;
    // Outer leaf tips get micro-flutter without tearing card bases off limbs
    float tipDrop = -min(dot(disp, disp) * 0.32, 0.12);
    return vec3(disp.x, tipDrop, disp.y);
}

void main() {
    GpuFoliageInstance fi = uFoliage[pc.foliageOffset + uint(gl_InstanceIndex)];
    GpuMaterial mat = uMaterials[fi.materialIndex];

    vec3 instOrigin = fi.model[3].xyz;
    float instHash = hash12(instOrigin.xz * 1.37 + vec2(float(fi.entityId) * 0.31, 7.19));

    // Distance-aware fade/skip check isn't needed on static root; trim redundant work for very far canopy cards
    vec3 wDispCurr = computeWindOffset(instOrigin, inPos, fi.windStrength, pc.time);
    vec3 wDispPrev = computeWindOffset(instOrigin, inPos, fi.windStrength, pc.time - uFrame.exposureParams.y);

    vec4 wp = fi.model * vec4(inPos, 1.0);
    vec4 wpPrev = wp;
    wp.xyz += wDispCurr;
    wpPrev.xyz += wDispPrev;

    gl_Position = uFrame.viewProj * wp;
    vCurrClipUnjittered = uFrame.unjitteredViewProj * wp;
    vPrevClip = uFrame.prevViewProj * wpPrev;

    mat3 m3 = mat3(fi.model);
    float det = determinant(m3);
    mat3 nMat = (abs(det) > 1e-8) ? transpose(inverse(m3)) : m3;

    // Loft foliage normals gently outward/upward for soft lush sunlit volume instead of flat card planes
    vec3 localUpN = safeNormalize(vec3(inPos.x * 0.45, max(inPos.y, 0.35), inPos.z * 0.45), vec3(0.0, 1.0, 0.0));
    vec3 nrm = safeNormalize(nMat * inNormal, vec3(0.0, 1.0, 0.0));
    vec3 crownN = safeNormalize(m3 * localUpN, vec3(0.0, 1.0, 0.0));
    float blendUp = smoothstep(0.05, 1.2, max(inPos.y, 0.0)) * 0.42;
    vWorldNormal = safeNormalize(mix(nrm, crownN, blendUp), nrm);
    vWorldTangent = vec4(safeNormalize(m3 * inTangent.xyz, vec3(1.0, 0.0, 0.0)), inTangent.w);

    vUv = inUv * vec2(mat.uvScaleX, mat.uvScaleY);

    // Normalize height factor cleanly for both grass (~0.6m) and cypress/olive trees (~4..9m)
    float localH = max(inPos.y, 0.0);
    float hNorm = (localH > 1.35) ? clamp((localH - 0.6) / 6.2, 0.0, 1.0) : clamp(localH / 0.72, 0.0, 1.0);
    float radialDist = length(inPos.xz);
    float radialAO = mix(0.62, 1.0, smoothstep(0.08, 1.25, radialDist));
    vCanopyInfo = vec3(hNorm, radialAO, instHash);

    vMaterialIndex = fi.materialIndex;
    vEntityId = fi.entityId;
}

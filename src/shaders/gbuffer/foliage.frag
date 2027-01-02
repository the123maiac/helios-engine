#version 460
#extension GL_EXT_nonuniform_qualifier : require

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - GPU-Instanced Foliage G-Buffer Pass (Fragment, Round 1)
// Distance-compensated alpha cutout (keeps distant trees lush under mipmaps!),
// per-instance color/hue tint, volumetric crown AO gradient, and SSS flag.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"
#include "common/pbr.glsl"

layout(location = 0) in vec3 vWorldNormal;
layout(location = 1) in vec4 vWorldTangent;
layout(location = 2) in vec2 vUv;
layout(location = 3) in vec4 vCurrClipUnjittered;
layout(location = 4) in vec4 vPrevClip;
layout(location = 5) in vec3 vCanopyInfo; // x = heightT, y = radialAO, z = instHash
layout(location = 6) flat in uint vMaterialIndex;
layout(location = 7) flat in uint vEntityId;

layout(location = 0) out vec4 outAlbedoMetal;
layout(location = 1) out vec4 outNormalRough;
layout(location = 2) out vec4 outEmissiveAo;
layout(location = 3) out vec2 outMotion;
layout(location = 4) out uint outEntityId;

void main() {
    GpuMaterial mat = uMaterials[vMaterialIndex];
    vec4 albedoTex = texture(uTextures[nonuniformEXT(mat.albedoTex)], vUv);
    float alpha = albedoTex.a * mat.baseColorFactor.a;

    // Distance-compensated alpha cutout BEFORE any TBN/normal/tint/AO work to slash overdraw!
    if ((mat.flags & HELIOS_MAT_ALPHA_CUTOUT) != 0u) {
        if (alpha < 0.16) {
            discard;
        }
        vec2 duvX = dFdx(vUv);
        vec2 duvY = dFdy(vUv);
        float mipBoost = clamp(max(length(duvX), length(duvY)) * 16.0, 0.0, 0.20);
        float cutoff = max(mat.pbrParams.z > 0.01 ? mat.pbrParams.z : 0.38, 0.30);
        if (alpha + mipBoost < cutoff) {
            discard;
        }
    }

    float tipT = clamp(vCanopyInfo.x, 0.0, 1.0);
    float radialAO = clamp(vCanopyInfo.y, 0.45, 1.0);
    float instHash = vCanopyInfo.z;

    // Per-instance Mediterranean botanical color variation (breaks repetition!)
    vec3 coolDeep   = vec3(0.84, 0.96, 0.92);
    vec3 warmSunlit = vec3(1.16, 1.08, 0.78);
    vec3 instTint = mix(coolDeep, warmSunlit, instHash) * mix(0.88, 1.12, fract(instHash * 7.13));

    // Volumetric crown gradient: darker lush shaded interior/base -> warm sunlit outer crown/tips
    vec3 crownGrad = mix(vec3(0.62, 0.70, 0.62), vec3(1.16, 1.14, 0.90), tipT * 0.68 + radialAO * 0.32);
    vec3 albedo = max(albedoTex.rgb * mat.baseColorFactor.rgb * instTint * crownGrad, vec3(0.0));

    vec3 N = safeNormalize(vWorldNormal, vec3(0.0, 1.0, 0.0));
    if (!gl_FrontFacing) {
        N = -N;
    }
    // Skip expensive tangent-space normal/ORM fetches on distant foliage (zero-ALU view depth from vertex clip.w)
    float camDist = max(vCurrClipUnjittered.w, 0.0);
    if ((mat.flags & HELIOS_MAT_HAS_NORMAL) != 0u && camDist < 34.0) {
        mat3 TBN = buildTBN(N, vWorldTangent);
        vec3 tsN = unpackNormalMap(texture(uTextures[nonuniformEXT(mat.normalTex)], vUv).xyz, mat.pbrParams.w);
        N = safeNormalize(TBN * tsN, N);
    }

    float ao = clamp(mix(0.42, 1.0, tipT * 0.55 + radialAO * 0.45), 0.32, 1.0);
    float roughness = clamp(mat.pbrParams.x, 0.28, 0.96);
    float metallic = 0.0;
    if ((mat.flags & HELIOS_MAT_HAS_ORM) != 0u && camDist < 42.0) {
        vec3 orm = texture(uTextures[nonuniformEXT(mat.ormTex)], vUv).rgb;
        ao *= clamp(orm.r, 0.25, 1.0);
        roughness = clamp(roughness * orm.g, 0.28, 0.96);
        metallic = clamp(mat.pbrParams.y * orm.b, 0.0, 0.15);
    }

    vec2 currUv = (vCurrClipUnjittered.xy / max(abs(vCurrClipUnjittered.w), 1e-6)) * 0.5 + 0.5;
    vec2 prevUv = (vPrevClip.xy / max(abs(vPrevClip.w), 1e-6)) * 0.5 + 0.5;
    vec2 motion = ((uFrame.flags & HELIOS_FLAG_CAMERA_RESET) != 0u) ? vec2(0.0) : (currUv - prevUv);

    uint outFlags = mat.flags | HELIOS_MAT_IS_FOLIAGE;
    outAlbedoMetal = vec4(albedo, metallic);
    outNormalRough = vec4(octEncode(N), roughness, float(outFlags));
    outEmissiveAo  = vec4(0.0, 0.0, 0.0, ao);
    outMotion      = clamp(motion, vec2(-1.0), vec2(1.0));
    outEntityId    = vEntityId;
}

#version 460
#extension GL_EXT_nonuniform_qualifier : require

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - Deferred G-Buffer Pass (Fragment)
// MRTs:
//   RT0 (RGBA16F): albedo.rgb, metallic
//   RT1 (RGBA16F): octNormal.xy (-1..1), roughness, float(mat.flags)
//   RT2 (RGBA16F): emissive.rgb, ao
//   RT3 (RG16F):   motion vector (currUnjitteredUV - prevUV)
//   RT4 (R32_UINT): entityId
// Supports bindless standard PBR AND 16x16 VoxelAtlas greedy-meshed blocks with
// textureGrad inset clamping (zero mip-seam bleeding across merged quads!).
// -----------------------------------------------------------------------------

#include "common/globals.glsl"
#include "common/pbr.glsl"

layout(location = 0) in vec3 vWorldNormal;
layout(location = 1) in vec4 vWorldTangent;
layout(location = 2) in vec2 vUv;
layout(location = 3) in vec4 vCurrClipUnjittered;
layout(location = 4) in vec4 vPrevClip;
layout(location = 5) flat in uint vInstanceIndex;

layout(location = 0) out vec4 outAlbedoMetal;
layout(location = 1) out vec4 outNormalRough;
layout(location = 2) out vec4 outEmissiveAo;
layout(location = 3) out vec2 outMotion;
layout(location = 4) out uint outEntityId;

mat3 buildAxisAlignedTBN(vec3 N) {
    vec3 a = abs(N);
    vec3 T;
    vec3 B;
    if (a.y >= a.x && a.y >= a.z) {
        T = vec3(1.0, 0.0, 0.0);
        B = (N.y >= 0.0) ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 0.0, -1.0);
    } else if (a.x >= a.z) {
        T = (N.x >= 0.0) ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 0.0, 1.0);
        B = vec3(0.0, 1.0, 0.0);
    } else {
        T = (N.z >= 0.0) ? vec3(1.0, 0.0, 0.0) : vec3(-1.0, 0.0, 0.0);
        B = vec3(0.0, 1.0, 0.0);
    }
    return mat3(T, B, N);
}

void main() {
    GpuInstance inst = uInstances[vInstanceIndex];
    GpuMaterial mat = uMaterials[inst.materialIndex];

    bool isVoxelAtlas = (mat.flags & HELIOS_MAT_IS_VOXEL_ATLAS) != 0u;

    vec4 albedoTex;
    vec3 N = safeNormalize(vWorldNormal, vec3(0.0, 1.0, 0.0));
    if ((mat.flags & HELIOS_MAT_DOUBLE_SIDED) != 0u && !gl_FrontFacing) {
        N = -N;
    }

    float ao = 1.0;
    float roughness = mat.pbrParams.x;
    float metallic = mat.pbrParams.y;
    vec3 emissive = mat.emissiveFactor.rgb * mat.emissiveFactor.w * inst.emissiveMul;
    vec3 albedo;

    if (isVoxelAtlas) {
        uint tile = uint(clamp(round(vWorldTangent.w), 0.0, 255.0));
        uint tx = tile & 15u;
        uint ty = (tile >> 4u) & 15u;

        // Inset local tile UVs slightly [0.02..0.98] + explicit textureGrad -> zero mip bleeding!
        const float kInvAtlas = 1.0 / 16.0;
        vec2 gradX = dFdx(vUv) * kInvAtlas;
        vec2 gradY = dFdy(vUv) * kInvAtlas;
        vec2 localUv = mix(vec2(0.02), vec2(0.98), fract(vUv));
        vec2 atlasUv = (vec2(float(tx), float(ty)) + localUv) * kInvAtlas;

        albedoTex = textureGrad(uTextures[nonuniformEXT(mat.albedoTex)], atlasUv, gradX, gradY);
        float alpha = albedoTex.a * mat.baseColorFactor.a * inst.albedoTint.a;
        if ((mat.flags & HELIOS_MAT_ALPHA_CUTOUT) != 0u && alpha < mat.pbrParams.z) {
            discard;
        }

        // Baked voxel AO * directional face shade * biome tint carried in vWorldTangent.rgb
        vec3 bakedColor = clamp(vWorldTangent.rgb, vec3(0.0), vec3(1.5));
        albedo = max(albedoTex.rgb * mat.baseColorFactor.rgb * inst.albedoTint.rgb * bakedColor, vec3(0.0));

        if ((mat.flags & HELIOS_MAT_HAS_NORMAL) != 0u) {
            mat3 TBN = buildAxisAlignedTBN(N);
            vec3 mapN = textureGrad(uTextures[nonuniformEXT(mat.normalTex)], atlasUv, gradX, gradY).xyz;
            vec3 tsN = unpackNormalMap(mapN, mat.pbrParams.w);
            N = safeNormalize(TBN * tsN, N);
        }

        if ((mat.flags & HELIOS_MAT_HAS_ORM) != 0u) {
            vec3 orm = textureGrad(uTextures[nonuniformEXT(mat.ormTex)], atlasUv, gradX, gradY).rgb;
            ao = clamp(orm.r, 0.0, 1.0);
            roughness *= orm.g;
            metallic *= orm.b;
        }

        if ((mat.flags & HELIOS_MAT_HAS_EMISSIVE) != 0u) {
            vec3 emTex = textureGrad(uTextures[nonuniformEXT(mat.emissiveTex)], atlasUv, gradX, gradY).rgb;
            emissive = emTex * max(mat.emissiveFactor.w, 1.0) * inst.emissiveMul;
        }
    } else {
        // Base color + alpha cutout
        albedoTex = texture(uTextures[nonuniformEXT(mat.albedoTex)], vUv);
        float alpha = albedoTex.a * mat.baseColorFactor.a * inst.albedoTint.a;
        if ((mat.flags & HELIOS_MAT_ALPHA_CUTOUT) != 0u && alpha < mat.pbrParams.z) {
            discard;
        }

        albedo = max(albedoTex.rgb * mat.baseColorFactor.rgb * inst.albedoTint.rgb, vec3(0.0));

        if ((mat.flags & HELIOS_MAT_HAS_NORMAL) != 0u) {
            mat3 TBN = buildTBN(N, vWorldTangent);
            vec3 mapN = texture(uTextures[nonuniformEXT(mat.normalTex)], vUv).xyz;
            vec3 tsN = unpackNormalMap(mapN, mat.pbrParams.w);
            N = safeNormalize(TBN * tsN, N);
        }

        // ORM: R = AO, G = Roughness, B = Metallic
        if ((mat.flags & HELIOS_MAT_HAS_ORM) != 0u) {
            vec3 orm = texture(uTextures[nonuniformEXT(mat.ormTex)], vUv).rgb;
            ao = clamp(orm.r, 0.0, 1.0);
            roughness *= orm.g;
            metallic *= orm.b;
        }

        if ((mat.flags & HELIOS_MAT_HAS_EMISSIVE) != 0u) {
            vec3 emTex = texture(uTextures[nonuniformEXT(mat.emissiveTex)], vUv).rgb;
            emissive *= emTex;
        }
    }

    roughness = clamp(roughness * inst.roughnessMul, 0.045, 1.0);
    metallic  = clamp(metallic * inst.metallicMul, 0.0, 1.0);

    // Specular geometric anti-aliasing (Tokuyoshi/Kaplanyan variance filtering)
    vec3 dndu = dFdx(N);
    vec3 dndv = dFdy(N);
    float variance = clamp(0.18 * (dot(dndu, dndu) + dot(dndv, dndv)), 0.0, 0.16);
    roughness = sqrt(clamp(roughness * roughness + variance, 0.045 * 0.045, 1.0));

    emissive = sanitizeColor(emissive, 64.0);

    // Screen-space unjittered motion vector (currUnjitteredUV - prevUV)
    vec2 currUv = (vCurrClipUnjittered.xy / max(abs(vCurrClipUnjittered.w), 1e-6)) * 0.5 + 0.5;
    vec2 prevUv = (vPrevClip.xy / max(abs(vPrevClip.w), 1e-6)) * 0.5 + 0.5;
    vec2 motion = currUv - prevUv;
    if ((uFrame.flags & HELIOS_FLAG_CAMERA_RESET) != 0u) {
        motion = vec2(0.0);
    }

    outAlbedoMetal = vec4(albedo, metallic);
    outNormalRough = vec4(octEncode(N), roughness, float(mat.flags));
    outEmissiveAo  = vec4(emissive, ao);
    outMotion      = clamp(motion, vec2(-1.0), vec2(1.0));
    outEntityId    = inst.entityId;
}

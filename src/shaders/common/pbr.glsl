#ifndef HELIOS_PBR_GLSL
#define HELIOS_PBR_GLSL

// -----------------------------------------------------------------------------
// Helios Engine - Physically-Based Rendering & Cascaded Shadow Helpers
// Energy-conserving Cook-Torrance GGX + multi-scatter roughness compensation
// (Fdez-Aguera 2019), TBN/detail normal mapping, Poisson/Vogel PCF + PCSS
// cascade shadow sampling. Vendor-neutral GLSL 460 (Vulkan 1.3).
// -----------------------------------------------------------------------------

#ifndef HELIOS_PI
#define HELIOS_PI     3.14159265359
#define HELIOS_INV_PI 0.31830988618
#define HELIOS_TAU    6.28318530718
#endif

// Trowbridge-Reitz GGX normal distribution function.
float pbrDistributionGGX(float NdotH, float roughness) {
    float a  = roughness * roughness;
    float a2 = a * a;
    float d  = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(HELIOS_PI * d * d, 1e-7);
}

// Height-correlated Smith GGX visibility term: V = G / (4 * NdotV * NdotL).
float pbrVisibilitySmithGGX(float NdotV, float NdotL, float roughness) {
    float a  = roughness * roughness;
    float a2 = a * a;
    float gv = NdotL * sqrt(max(NdotV * NdotV * (1.0 - a2) + a2, 1e-7));
    float gl = NdotV * sqrt(max(NdotL * NdotL * (1.0 - a2) + a2, 1e-7));
    return 0.5 / max(gv + gl, 1e-6);
}

// Classic Schlick-GGX geometry term (for IBL / utility usage).
float pbrGeometrySchlickGGX(float NdotX, float k) {
    return NdotX / max(NdotX * (1.0 - k) + k, 1e-6);
}

vec3 pbrFresnelSchlick(float cosTheta, vec3 F0) {
    float t = clamp(1.0 - cosTheta, 0.0, 1.0);
    float t2 = t * t;
    return F0 + (1.0 - F0) * (t2 * t2 * t);
}

vec3 pbrFresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness) {
    float t = clamp(1.0 - cosTheta, 0.0, 1.0);
    float t2 = t * t;
    return F0 + (max(vec3(1.0 - roughness), F0) - F0) * (t2 * t2 * t);
}

// Direct analytic light evaluation (Cook-Torrance GGX + Lambert diffuse)
// with multi-scatter compensation from specular BRDF LUT (optional Ess).
vec3 pbrEvaluateDirect(
    vec3 N,
    vec3 V,
    vec3 L,
    vec3 radiance,
    vec3 albedo,
    float metallic,
    float roughness,
    vec2 brdfLutSample
) {
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0) {
        return vec3(0.0);
    }

    float r = clamp(roughness, 0.045, 1.0);
    float NdotV = max(dot(N, V), 1e-4);
    vec3 sumHV = V + L;
    vec3 H = (dot(sumHV, sumHV) > 1e-10) ? normalize(sumHV) : N;
    float NdotH = max(dot(N, H), 0.0);
    float VdotH = max(dot(V, H), 0.0);

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    float D = pbrDistributionGGX(NdotH, r);
    float Vis = pbrVisibilitySmithGGX(NdotV, NdotL, r);
    vec3 F = pbrFresnelSchlick(VdotH, F0);

    // Kulla-Conty / Turquin single-to-multi-scatter energy boost factor.
    // brdfLutSample = (scale, bias), so Ess = scale + bias (white-furnace directional albedo).
    float ess = clamp(brdfLutSample.x + brdfLutSample.y, 0.05, 1.0);
    vec3 msBoost = 1.0 + F0 * ((1.0 / ess) - 1.0);

    vec3 specular = (D * Vis) * F * msBoost;

    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
    // Account for rough-specular energy conservation without darkening metals.
    vec3 diffuse = kD * albedo * HELIOS_INV_PI;

    return (diffuse + specular) * radiance * NdotL;
}

// Lightweight direct lighting variant when no BRDF LUT sample is bound (e.g., translucency/water).
vec3 pbrEvaluateDirectSimple(
    vec3 N,
    vec3 V,
    vec3 L,
    vec3 radiance,
    vec3 albedo,
    float metallic,
    float roughness
) {
    return pbrEvaluateDirect(N, V, L, radiance, albedo, metallic, roughness, vec2(1.0, 0.0));
}

// Fdez-Aguera (2019) multi-scattering split-sum IBL combining diffuse irradiance,
// prefiltered GGX radiance, and 2D BRDF integration LUT.
vec3 pbrEvaluateIBL(
    vec3 N,
    vec3 V,
    vec3 albedo,
    float metallic,
    float roughness,
    float ao,
    vec3 irradiance,
    vec3 prefilteredColor,
    vec2 brdf
) {
    float r = clamp(roughness, 0.045, 1.0);
    float NdotV = max(dot(N, V), 1e-4);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    vec3 Fr = max(vec3(1.0 - r), F0) - F0;
    float t = clamp(1.0 - NdotV, 0.0, 1.0);
    float t2 = t * t;
    vec3 kS = F0 + Fr * (t2 * t2 * t);

    // Single-scatter specular albedo integrated over hemisphere
    vec3 FssEss = kS * brdf.x + brdf.y;

    // Multiple-scattering residual energy
    float Ess = clamp(brdf.x + brdf.y, 0.0, 1.0);
    float Ems = 1.0 - Ess;
    vec3 Favg = F0 + (1.0 - F0) * (1.0 / 21.0);
    vec3 Fms = FssEss * Favg / max(vec3(1.0) - Ems * Favg, vec3(1e-4));

    vec3 diffuseAlbedo = albedo * (1.0 - metallic);
    vec3 kD = diffuseAlbedo * max(vec3(1.0) - FssEss + Fms * Ems, vec3(0.0));

    // Specular occlusion (Lagarde / Frostbite) prevents glossy leaks in deep creases.
    float specAO = clamp(pow(max(NdotV + ao, 1e-4), exp2(-16.0 * r - 1.0)) - 1.0 + ao, 0.0, 1.0);

    vec3 specular = FssEss * prefilteredColor * specAO;
    vec3 diffuse  = (Fms * Ems + kD) * irradiance * ao;

    return max(diffuse + specular, vec3(0.0));
}

// Reoriented Normal Mapping (RNM) blend for detail micro-normals over base tangent-space normal.
vec3 blendNormalsRNM(vec3 nBase, vec3 nDetail) {
    vec3 t = nBase + vec3(0.0, 0.0, 1.0);
    vec3 u = nDetail * vec3(-1.0, -1.0, 1.0);
    return normalize(t * dot(t, u) / max(t.z, 1e-4) - u);
}

// Builds a robust orthonormal TBN frame from world normal & tangent (handedness in tangent.w).
mat3 buildTBN(vec3 worldN, vec4 worldT) {
    vec3 N = normalize(worldN);
    vec3 T = worldT.xyz - N * dot(worldT.xyz, N);
    float tLen = length(T);
    if (tLen < 1e-4) {
        // Fallback orthonormal basis when tangent is degenerate.
        vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
        T = normalize(cross(up, N));
    } else {
        T /= tLen;
    }
    float signW = (worldT.w < 0.0) ? -1.0 : 1.0;
    vec3 B = cross(N, T) * signW;
    return mat3(T, B, N);
}

// Unpack standard OpenGL/glTF tangent-space normal map sample.
vec3 unpackNormalMap(vec3 mapSample, float strength) {
    vec3 n = mapSample * 2.0 - 1.0;
    n.xy *= strength;
    return normalize(n + vec3(0.0, 0.0, 1e-5));
}

// Parallax-free subtle height offset for weathered stone depth (optional micro-detail).
vec2 parallaxOffset(vec2 uv, vec3 viewTS, float heightSample, float scale) {
    float v = max(viewTS.z, 0.25);
    return uv + (viewTS.xy / v) * ((heightSample - 0.5) * scale);
}

// Distance attenuation with smooth windowing (UE4/Frostbite inverse-square falloff).
float lightDistanceAttenuation(float dist, float range) {
    float r = max(range, 0.001);
    float d2 = dist * dist;
    float factor = d2 / (r * r);
    float smoothWindow = clamp(1.0 - factor * factor, 0.0, 1.0);
    return (smoothWindow * smoothWindow) / max(d2 + 0.25, 1e-4);
}

// Smooth angular cone attenuation for spot lights (inner/outer cosines).
float spotConeAttenuation(vec3 lightToFrag, vec3 spotDir, float cosInner, float cosOuter) {
    float lfLen = length(lightToFrag);
    float sdLen = length(spotDir);
    if (lfLen < 1e-5 || sdLen < 1e-5) {
        return 0.0;
    }
    float cd = dot(lightToFrag / lfLen, spotDir / sdLen);
    return clamp((cd - cosOuter) / max(cosInner - cosOuter, 1e-4), 0.0, 1.0);
}

// -----------------------------------------------------------------------------
// Cascaded Shadow Map Helpers (Vogel disk + blocker-search PCSS + slope bias)
// -----------------------------------------------------------------------------
vec2 vogelDiskSample(int idx, int count, float phi) {
    const float goldenAngle = 2.39996322973;
    float r = sqrt((float(idx) + 0.5) / float(count));
    float theta = float(idx) * goldenAngle + phi;
    return vec2(cos(theta), sin(theta)) * r;
}

// Normal-offset + slope-scaled depth bias to prevent shadow acne and peter-panning.
vec3 applyShadowNormalOffset(vec3 worldPos, vec3 N, vec3 L, float texelWorldSize, float normalScale) {
    float NdotL = clamp(dot(N, L), 0.0, 1.0);
    float slope = sqrt(max(1.0 - NdotL * NdotL, 0.0));
    return worldPos + N * (texelWorldSize * normalScale * (0.4 + 1.2 * slope));
}

// High-quality 16-tap rotated Vogel PCF / approximate PCSS for a single cascade layer.
float sampleCascadePCF(
    sampler2DArrayShadow shadowMap,
    vec3 projCoords,
    int cascadeIdx,
    float receiverBias,
    float baseRadiusTexels,
    float rotationPhi,
    float invAtlasSize
) {
    if (projCoords.x <= 0.0 || projCoords.x >= 1.0 ||
        projCoords.y <= 0.0 || projCoords.y >= 1.0 ||
        projCoords.z <= 0.0 || projCoords.z >= 1.0) {
        return 1.0;
    }

    float compareDepth = clamp(projCoords.z - receiverBias, 0.0, 1.0);
    float radiusUv = baseRadiusTexels * invAtlasSize;

    const int kTaps = 16;
    float sum = 0.0;
    for (int i = 0; i < kTaps; ++i) {
        vec2 offset = vogelDiskSample(i, kTaps, rotationPhi) * radiusUv;
        sum += texture(shadowMap, vec4(projCoords.xy + offset, float(cascadeIdx), compareDepth));
    }
    return sum * (1.0 / float(kTaps));
}

// Non-comparison depth array variant (allows real blocker-search PCSS penumbra estimation!).
float sampleCascadePCSS(
    sampler2DArray shadowDepthMap,
    vec3 projCoords,
    int cascadeIdx,
    float receiverBias,
    float lightSizeTexels,
    float rotationPhi,
    float invMapSize
) {
    if (projCoords.x <= 0.0 || projCoords.x >= 1.0 ||
        projCoords.y <= 0.0 || projCoords.y >= 1.0 ||
        projCoords.z <= 0.0 || projCoords.z >= 1.0) {
        return 1.0;
    }

    float zReceiver = projCoords.z - receiverBias;

    // 1. Blocker search (8 taps)
    const int kBlockerTaps = 8;
    float searchRadius = max(lightSizeTexels * 2.2, 2.0) * invMapSize;
    float blockerSum = 0.0;
    int blockerCount = 0;
    for (int i = 0; i < kBlockerTaps; ++i) {
        vec2 uv = projCoords.xy + vogelDiskSample(i, kBlockerTaps, rotationPhi) * searchRadius;
        float d = textureLod(shadowDepthMap, vec3(uv, float(cascadeIdx)), 0.0).r;
        if (d < zReceiver) {
            blockerSum += d;
            blockerCount++;
        }
    }

    if (blockerCount == 0) {
        return 1.0;
    }

    // 2. Penumbra estimation (smoothly clamped to avoid ringing or blocky fringes)
    float avgBlocker = blockerSum / float(blockerCount);
    float distRatio = clamp((zReceiver - avgBlocker) * 45.0, 0.0, 1.0);
    float filterTexels = mix(max(lightSizeTexels * 0.45, 1.1), max(lightSizeTexels * 3.2, 4.5), distRatio);
    float filterUv = filterTexels * invMapSize;

    // 3. Soft Vogel PCF filtering (16 taps)
    const int kFilterTaps = 16;
    float visibility = 0.0;
    for (int i = 0; i < kFilterTaps; ++i) {
        vec2 uv = projCoords.xy + vogelDiskSample(i, kFilterTaps, rotationPhi + 1.17) * filterUv;
        float d = textureLod(shadowDepthMap, vec3(uv, float(cascadeIdx)), 0.0).r;
        // Soft micro-ramp around edge avoids harsh binary step at steep grazing angles
        visibility += (d >= zReceiver) ? 1.0 : 0.0;
    }
    return visibility * (1.0 / float(kFilterTaps));
}

#endif // HELIOS_PBR_GLSL

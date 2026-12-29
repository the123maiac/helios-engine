#version 460

// -----------------------------------------------------------------------------
// Helios Engine - Temple Courtyard Reflective Water Pool (Fragment)
// Dual scrolling analytical ripples, underwater Voronoi caustics, Beer-Lambert
// turquoise-to-emerald absorption, depth-safe refraction, SSR + sky Fresnel
// reflection, GGX sun sparkle, and soft shoreline foam.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"
#include "common/pbr.glsl"

layout(set = 3, binding = 0) uniform sampler2D uSceneColor;
layout(set = 3, binding = 1) uniform sampler2D uSceneDepth;

layout(push_constant) uniform WaterPush {
    mat4 model;
    vec2 screenInvSize;
    float time;
    float waterLevel;
    uint entityId;
    uint pad0;
} pc;

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec2 vUv;
layout(location = 2) in vec4 vClipPos;

layout(location = 0) out vec4 outColor;

// Smooth dual-layer water ripple normal via analytical wave gradients
vec3 computeWaterNormal(vec2 xz, float time) {
    vec2 d = vec2(0.0);

    // Primary long swells
    vec2 k1 = vec2(1.45, 0.82);
    float p1 = dot(xz, k1) - time * 1.35;
    d += k1 * cos(p1) * 0.022;

    vec2 k2 = vec2(-1.12, 1.65);
    float p2 = dot(xz, k2) - time * 1.72;
    d += k2 * cos(p2) * 0.018;

    // Cross ripples
    vec2 k3 = vec2(3.10, -2.40);
    float p3 = dot(xz, k3) + time * 2.35;
    d += k3 * cos(p3) * 0.010;

    vec2 k4 = vec2(-2.75, -3.50);
    float p4 = dot(xz, k4) - time * 2.65;
    d += k4 * cos(p4) * 0.008;

    // Fine dual-octave shimmer noise gradient for sparkling Mediterranean ripples
    float eps = 0.07;
    float n0 = valueNoise2D(xz * 4.2 + vec2(time * 0.38, -time * 0.27));
    float nx = valueNoise2D((xz + vec2(eps, 0.0)) * 4.2 + vec2(time * 0.38, -time * 0.27));
    float nz = valueNoise2D((xz + vec2(0.0, eps)) * 4.2 + vec2(time * 0.38, -time * 0.27));
    float n1 = valueNoise2D(xz * 7.8 + vec2(-time * 0.56, time * 0.44));
    float nx1 = valueNoise2D((xz + vec2(eps, 0.0)) * 7.8 + vec2(-time * 0.56, time * 0.44));
    float nz1 = valueNoise2D((xz + vec2(0.0, eps)) * 7.8 + vec2(-time * 0.56, time * 0.44));

    d += vec2(nx - n0, nz - n0) * (0.052 / eps);
    d += vec2(nx1 - n1, nz1 - n1) * (0.028 / eps);

    return safeNormalize(vec3(-d.x, 1.0, -d.y), vec3(0.0, 1.0, 0.0));
}

// Fast animated Voronoi cellular caustics
float voronoiCaustics(vec2 p, float t) {
    vec2 g = floor(p);
    vec2 f = fract(p);
    float minDist = 1.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 o = vec2(float(x), float(y));
            vec2 rnd = hash22(g + o);
            vec2 pt = 0.5 + 0.45 * sin(t * 1.4 + HELIOS_TAU * rnd);
            vec2 diff = o + pt - f;
            minDist = min(minDist, dot(diff, diff));
        }
    }
    return pow(clamp(sqrt(minDist), 0.0, 1.0), 3.0);
}

// Higher-quality screen-space reflection raymarch for crisp columns & arches in the pool
vec4 traceWaterSSR(vec3 origin, vec3 R, float noise) {
    const int kSteps = 24;
    float travel = 0.22 + noise * 0.22;
    float stepSize = 0.28;
    for (int i = 0; i < kSteps; ++i) {
        vec3 p = origin + R * travel;
        vec4 clip = uFrame.unjitteredViewProj * vec4(p, 1.0);
        if (clip.w <= 0.05) {
            break;
        }
        vec3 ndc = clip.xyz / clip.w;
        vec2 suv = ndc.xy * 0.5 + 0.5;
        if (suv.x < 0.01 || suv.x > 0.99 || suv.y < 0.01 || suv.y > 0.99 || ndc.z < 0.0 || ndc.z > 1.0) {
            break;
        }
        float sd = textureLod(uSceneDepth, suv, 0.0).r;
        if (sd < 0.99995 && ndc.z > sd) {
            float sLin = linearizeDepth(sd, uFrame.cameraPos.w, uFrame.cameraDir.w);
            float rLin = linearizeDepth(ndc.z, uFrame.cameraPos.w, uFrame.cameraDir.w);
            if ((rLin - sLin) < max(0.55, travel * 0.14)) {
                vec2 edge = smoothstep(vec2(0.0), vec2(0.09), min(suv, vec2(1.0) - suv));
                float fade = edge.x * edge.y * (1.0 - smoothstep(22.0, 40.0, travel));
                return vec4(sanitizeColor(textureLod(uSceneColor, suv, 0.0).rgb, 24.0), fade);
            }
        }
        stepSize *= 1.12;
        travel += stepSize;
        if (travel > 40.0) {
            break;
        }
    }
    return vec4(0.0);
}

void main() {
    vec2 screenUv = gl_FragCoord.xy * pc.screenInvSize;
    float sceneDepthRaw = textureLod(uSceneDepth, screenUv, 0.0).r;
    float sceneLin = linearizeDepth(sceneDepthRaw, uFrame.cameraPos.w, uFrame.cameraDir.w);
    float waterLin = linearizeDepth(gl_FragCoord.z, uFrame.cameraPos.w, uFrame.cameraDir.w);
    float viewDepthDiff = max(sceneLin - waterLin, 0.0);

    vec3 floorWorld = worldPosFromDepth(screenUv, sceneDepthRaw, uFrame.invViewProj);
    float verticalDepth = (sceneDepthRaw >= 0.99995) ? 4.0 : max(vWorldPos.y - floorWorld.y, 0.0);
    // Blend ray-length depth and vertical depth for pleasing edges at grazing angles
    float waterDepth = mix(verticalDepth, min(viewDepthDiff, 4.0), 0.35);

    vec3 N = computeWaterNormal(vWorldPos.xz, pc.time);
    vec3 V = safeNormalize(uFrame.cameraPos.xyz - vWorldPos, vec3(0.0, 1.0, 0.0));
    float NdotV = max(dot(N, V), 1e-4);

    // Depth-safe screen-space refraction offset
    float distortAmt = 0.028 * clamp(waterDepth * 1.4, 0.0, 1.0);
    vec2 refrUv = clamp(screenUv + N.xz * distortAmt, vec2(0.002), vec2(0.998));
    float refrDepthRaw = textureLod(uSceneDepth, refrUv, 0.0).r;
    float refrLin = linearizeDepth(refrDepthRaw, uFrame.cameraPos.w, uFrame.cameraDir.w);
    if (refrLin < waterLin) {
        // Guard against sampling above-water foreground objects
        refrUv = screenUv;
        refrDepthRaw = sceneDepthRaw;
    }
    vec3 floorColor = sanitizeColor(textureLod(uSceneColor, refrUv, 0.0).rgb, 48.0);

    // Subtle chromatic underwater Voronoi caustics projected onto sunlit pool floor
    vec3 sunL = safeNormalize(uFrame.sunDir.xyz, vec3(0.4, 0.6, 0.6));
    float sunVis = smoothstep(-0.05, 0.12, sunL.y);
    vec3 refrWorld = worldPosFromDepth(refrUv, refrDepthRaw, uFrame.invViewProj);
    vec2 caustUv = refrWorld.xz * 1.25 - sunL.xz * (waterDepth * 0.45);
    vec2 caustShift = vec2(0.022, -0.015);
    float cR = voronoiCaustics(caustUv + caustShift, pc.time) + voronoiCaustics((caustUv + caustShift) * 1.41 + vec2(2.3, -1.7), -pc.time * 0.85);
    float cG = voronoiCaustics(caustUv, pc.time)              + voronoiCaustics(caustUv * 1.41 + vec2(2.3, -1.7), -pc.time * 0.85);
    float cB = voronoiCaustics(caustUv - caustShift, pc.time) + voronoiCaustics((caustUv - caustShift) * 1.41 + vec2(2.3, -1.7), -pc.time * 0.85);
    vec3 caust = vec3(cR, cG, cB) * 0.72;
    float caustShadow = 1.0;
    if ((uFrame.flags & HELIOS_FLAG_SHADOWS) != 0u && sunVis > 0.01) {
        vec4 lc = uFrame.cascadeViewProj[0] * vec4(refrWorld, 1.0);
        vec3 p = lc.xyz / max(lc.w, 1e-6);
        p.xy = p.xy * 0.5 + 0.5;
        if (p.x > 0.0 && p.x < 1.0 && p.y > 0.0 && p.y < 1.0 && p.z > 0.0 && p.z < 1.0) {
            float sd = textureLod(uShadowMap, vec3(p.xy, 0.0), 0.0).r;
            caustShadow = (sd >= p.z - 0.0014) ? 1.0 : 0.14;
        }
    }
    float caustMask = smoothstep(0.02, 0.22, waterDepth) * exp(-waterDepth * 0.48) * sunVis * caustShadow;
    floorColor += uFrame.sunColor.rgb * max(uFrame.sunDir.w, 0.0) * caust * caustMask * 0.28;

    // Deeper jewel-like Mediterranean turquoise-to-emerald Beer-Lambert absorption
    vec3 sigma = vec3(0.84, 0.22, 0.13);
    vec3 transmittance = exp(-sigma * clamp(waterDepth * 1.48, 0.0, 8.0));
    vec3 deepScatter = mix(vec3(0.008, 0.038, 0.048), vec3(0.016, 0.155, 0.175), sunVis);
    vec3 refracted = floorColor * transmittance + deepScatter * (1.0 - transmittance);

    // Reflection: crisp 256^2 sky prefilter blended with live screen-space temple reflection!
    vec3 R = reflect(-V, N);
    R.y = max(R.y, 0.02);
    vec3 skyRefl = textureLod(uPrefilterCube, R, 0.20).rgb * max(uFrame.exposureParams.w, 0.25);
    float noise = interleavedGradientNoise(gl_FragCoord.xy, uFrame.exposureParams.z);
    vec4 ssr = traceWaterSSR(vWorldPos + vec3(0.0, 0.03, 0.0), R, noise);
    vec3 reflection = mix(skyRefl, ssr.rgb, clamp(ssr.a * 0.90, 0.0, 0.92));

    // Schlick Fresnel (IOR 1.333 -> F0 = 0.02)
    float fresnel = 0.02 + 0.98 * pow(clamp(1.0 - NdotV, 0.0, 1.0), 5.0);
    fresnel = clamp(fresnel * 1.12, 0.04, 0.97);

    vec3 color = mix(refracted, reflection, fresnel);

    // Crisp sparkling GGX solar glints dancing across ripples
    if (dot(N, sunL) > 0.0 && sunVis > 0.01) {
        vec3 H = safeNormalize(V + sunL, N);
        float NdotH = max(dot(N, H), 0.0);
        float D = pbrDistributionGGX(NdotH, 0.038);
        float Vis = pbrVisibilitySmithGGX(NdotV, max(dot(N, sunL), 0.0), 0.038);
        vec3 F = pbrFresnelSchlick(max(dot(V, H), 0.0), vec3(0.02));
        vec3 sunRad = max(uFrame.sunColor.rgb, vec3(0.0)) * max(uFrame.sunDir.w, 0.0) * sunVis;
        color += min(D * Vis * F * sunRad * max(dot(N, sunL), 0.0), vec3(32.0));
    }

    // Soft shoreline contact foam right where water laps the carved stone basin
    float foamNoise = valueNoise2D(vWorldPos.xz * 7.5 + vec2(pc.time * 0.25, -pc.time * 0.20));
    float shoreBand = (1.0 - smoothstep(0.01, 0.19, waterDepth)) * smoothstep(0.0, 0.015, waterDepth);
    float foamMask = shoreBand * smoothstep(0.32, 0.72, foamNoise + 0.15) * 0.42;
    vec3 foamCol = mix(vec3(0.18, 0.22, 0.26), vec3(0.95, 0.94, 0.90), sunVis);
    color = mix(color, foamCol, clamp(foamMask, 0.0, 0.55));

    // Soft feather right at depth = 0 so edges never alias
    float edgeAlpha = smoothstep(0.0, 0.035, viewDepthDiff);
    color = mix(floorColor, color, edgeAlpha);

    outColor = vec4(sanitizeColor(color, 48.0), 1.0);
}

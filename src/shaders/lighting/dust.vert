#version 460

// -----------------------------------------------------------------------------
// Helios Engine - Sunlit Floating Dust Motes (Vertex)
// Procedural instanced camera-facing billboard quads drifting inside the temple.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(push_constant) uniform DustPush {
    vec3 volumeCenter;
    float time;
    vec3 volumeHalfExtent;
    float particleSize;
    uint particleCount;
    float sunIntensity;
    float pad0;
    float pad1;
} pc;

layout(location = 0) out vec2 vQuadUv;
layout(location = 1) out float vAlpha;
layout(location = 2) out vec3 vColor;
layout(location = 3) out float vViewDepth;

void main() {
    uint pid = uint(gl_InstanceIndex);
    if (pid >= pc.particleCount) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        vQuadUv = vec2(0.0);
        vAlpha = 0.0;
        vColor = vec3(0.0);
        vViewDepth = 1.0;
        return;
    }

    // Two triangles forming a billboard quad (gl_VertexIndex 0..5)
    vec2 corners[6] = vec2[6](
        vec2(-1.0, -1.0), vec2( 1.0, -1.0), vec2( 1.0,  1.0),
        vec2(-1.0, -1.0), vec2( 1.0,  1.0), vec2(-1.0,  1.0)
    );
    vec2 corner = corners[gl_VertexIndex % 6];

    float fi = float(pid);
    vec3 seed = vec3(
        hash12(vec2(fi * 0.713, 1.37)),
        hash12(vec2(fi * 1.197, 5.91)),
        hash12(vec2(fi * 2.031, 9.43))
    );
    vec3 seed2 = vec3(
        hash12(vec2(fi * 3.11, 2.17)),
        hash12(vec2(fi * 0.53, 8.71)),
        hash12(vec2(fi * 1.73, 4.29))
    );

    // Organic buoyant drift wrapping smoothly inside volume bounds
    float t = pc.time;
    vec3 basePos = (seed * 2.0 - 1.0);
    basePos.x += sin(t * (0.22 + seed2.x * 0.28) + fi * 1.7) * 0.09;
    basePos.y = fract(seed.y + t * (0.012 + seed2.y * 0.018)) * 2.0 - 1.0;
    basePos.z += cos(t * (0.19 + seed2.z * 0.26) + fi * 2.3) * 0.09;

    vec3 worldCenter = pc.volumeCenter + basePos * pc.volumeHalfExtent;

    // Camera-facing billboard vectors from inverse view matrix
    vec3 camRight = uFrame.invView[0].xyz;
    vec3 camUp    = uFrame.invView[1].xyz;
    float sizeScale = mix(0.65, 1.85, seed2.x);
    float sz = max(pc.particleSize, 0.006) * sizeScale;
    vec3 worldPos = worldCenter + (camRight * corner.x + camUp * corner.y) * sz;

    vec4 clip = uFrame.viewProj * vec4(worldPos, 1.0);
    gl_Position = clip;

    // Soft twinkle + edge volume fade; motes shimmer in golden sun shafts & fade gently at dusk
    float twinkle = 0.45 + 0.55 * sin(t * (1.4 + seed2.y * 2.1) + fi * 4.13);
    vec3 normAbs = abs(basePos);
    float boxFade = 1.0 - smoothstep(0.68, 1.0, max3(normAbs));
    float sunElev = smoothstep(-0.02, 0.16, uFrame.sunDir.y);

    // Warm golden-amber bokeh glint concentrated along sun forward-scattering shafts
    vec3 viewDir = safeNormalize(worldCenter - uFrame.cameraPos.xyz, vec3(0.0, 0.0, -1.0));
    float forwardScatter = 0.35 + 1.15 * pow(max(dot(viewDir, uFrame.sunDir.xyz), 0.0), 4.0);

    vQuadUv = corner;
    vAlpha = twinkle * boxFade * sunElev * 0.28;
    vColor = mix(vec3(1.0, 0.78, 0.44), max(uFrame.sunColor.rgb, vec3(0.65, 0.50, 0.30)), 0.45)
           * max(pc.sunIntensity * 0.30, 0.22) * forwardScatter;
    vViewDepth = max(-(uFrame.view * vec4(worldPos, 1.0)).z, 0.0);
}

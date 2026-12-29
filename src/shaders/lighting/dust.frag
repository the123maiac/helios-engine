#version 460

// -----------------------------------------------------------------------------
// Helios Engine - Sunlit Floating Dust Motes (Fragment)
// Soft radial sprite with depth-buffer soft fade so motes never hard-clip stone.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(set = 3, binding = 0) uniform sampler2D uSceneDepth;

layout(location = 0) in vec2 vQuadUv;
layout(location = 1) in float vAlpha;
layout(location = 2) in vec3 vColor;
layout(location = 3) in float vViewDepth;

layout(location = 0) out vec4 outColor;

void main() {
    float r2 = dot(vQuadUv, vQuadUv);
    if (r2 >= 1.0 || vAlpha <= 0.001) {
        discard;
    }

    vec2 screenUv = gl_FragCoord.xy * uFrame.renderSize.zw;
    float sceneDepth = textureLod(uSceneDepth, clamp(screenUv, vec2(0.0), vec2(1.0)), 0.0).r;
    float sceneLin = linearizeDepth(sceneDepth, uFrame.cameraPos.w, uFrame.cameraDir.w);
    float depthDiff = sceneLin - vViewDepth;
    if (depthDiff <= 0.0) {
        discard;
    }
    float softDepth = smoothstep(0.0, 0.35, depthDiff);

    // Soft bokeh falloff avoids crisp white pixel speckles against dark columns or dusk sky
    float softEdge = 1.0 - r2;
    float radial = softEdge * softEdge * exp(-r2 * 2.1);
    float a = clamp(radial * vAlpha * softDepth, 0.0, 0.42);
    outColor = vec4(sanitizeColor(vColor * a, 4.0), a);
}

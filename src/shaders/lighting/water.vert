#version 460

// -----------------------------------------------------------------------------
// Helios Engine - Temple Courtyard Reflective Water Pool (Vertex)
// Subtle animated multi-directional Gerstner ripples keeping perimeter anchored.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;

layout(push_constant) uniform WaterPush {
    mat4 model;
    vec2 screenInvSize;
    float time;
    float waterLevel;
    uint entityId;
    uint pad0;
} pc;

layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec2 vUv;
layout(location = 2) out vec4 vClipPos;

void main() {
    vec4 wp = pc.model * vec4(inPos, 1.0);

    // Gentle edge fade so pool edges sit cleanly inside stone basin walls
    float edgeMask = smoothstep(0.0, 0.12, min(min(inUv.x, 1.0 - inUv.x), min(inUv.y, 1.0 - inUv.y)));
    float t = pc.time;
    float wave = (sin(wp.x * 2.1 + t * 1.45) * cos(wp.z * 1.7 - t * 1.15) * 0.012
                + sin(wp.x * 4.3 - wp.z * 3.1 + t * 2.2) * 0.005) * edgeMask;
    wp.y += wave;

    vWorldPos = wp.xyz;
    vUv = inUv;
    vClipPos = uFrame.viewProj * wp;
    gl_Position = vClipPos;
}

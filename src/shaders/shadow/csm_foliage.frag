#version 460
#extension GL_EXT_nonuniform_qualifier : require

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - GPU-Instanced Foliage CSM Depth Pass (Fragment, Round 1)
// Distance-compensated alpha cutout yields natural dappled sunlight leaf shadows.
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 1) flat in uint vMaterialIndex;

void main() {
    GpuMaterial mat = uMaterials[vMaterialIndex];
    if ((mat.flags & HELIOS_MAT_ALPHA_CUTOUT) != 0u) {
        float alpha = texture(uTextures[nonuniformEXT(mat.albedoTex)], vUv).a * mat.baseColorFactor.a;
        float mipBoost = clamp(max(length(dFdx(vUv)), length(dFdy(vUv))) * 14.0, 0.0, 0.18);
        float cutoff = max(mat.pbrParams.z > 0.01 ? mat.pbrParams.z : 0.38, 0.30);
        if (alpha + mipBoost < cutoff) {
            discard;
        }
    }
}

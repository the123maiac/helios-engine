#version 460
#extension GL_EXT_nonuniform_qualifier : require

// -----------------------------------------------------------------------------
// Helios Engine - Cascaded Shadow Map Depth Pass (Fragment, Alpha-Cutout)
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 1) flat in uint vMaterialIndex;

void main() {
    GpuMaterial mat = uMaterials[vMaterialIndex];
    if ((mat.flags & HELIOS_MAT_ALPHA_CUTOUT) != 0u) {
        float alpha = texture(uTextures[nonuniformEXT(mat.albedoTex)], vUv).a * mat.baseColorFactor.a;
        if (alpha < mat.pbrParams.z) {
            discard;
        }
    }
}

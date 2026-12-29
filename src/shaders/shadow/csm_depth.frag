#version 460
#extension GL_EXT_nonuniform_qualifier : require

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - Cascaded Shadow Map Depth Pass (Fragment, Alpha-Cutout)
// -----------------------------------------------------------------------------

#include "common/globals.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 1) flat in uint vMaterialIndex;
layout(location = 2) flat in float vTileIndex;

void main() {
    GpuMaterial mat = uMaterials[vMaterialIndex];
    if ((mat.flags & HELIOS_MAT_ALPHA_CUTOUT) != 0u) {
        float alpha;
        if ((mat.flags & HELIOS_MAT_IS_VOXEL_ATLAS) != 0u) {
            uint tile = uint(clamp(round(vTileIndex), 0.0, 255.0));
            uint tx = tile & 15u;
            uint ty = (tile >> 4u) & 15u;
            const float kInvAtlas = 1.0 / 16.0;
            vec2 atlasUv = (vec2(float(tx), float(ty)) + mix(vec2(0.02), vec2(0.98), fract(vUv))) * kInvAtlas;
            alpha = textureGrad(uTextures[nonuniformEXT(mat.albedoTex)], atlasUv, dFdx(vUv) * kInvAtlas, dFdy(vUv) * kInvAtlas).a * mat.baseColorFactor.a;
        } else {
            alpha = texture(uTextures[nonuniformEXT(mat.albedoTex)], vUv).a * mat.baseColorFactor.a;
        }
        if (alpha < mat.pbrParams.z) {
            discard;
        }
    }
}

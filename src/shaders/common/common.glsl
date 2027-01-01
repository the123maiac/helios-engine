#ifndef HELIOS_COMMON_GLSL
#define HELIOS_COMMON_GLSL

// -----------------------------------------------------------------------------
// Helios Engine 3.0 - Shared GPU ABI Structs & Math Utilities
// MUST match engine/src/renderer/gpu_abi.hpp byte-for-byte.
// Conventions:
//   - Right-handed Y-up world space, meters
//   - Vulkan clip space: proj[1][1] *= -1 (NDC y=-1 is top, uv.y=0)
//   - Front face: CCW
//   - Standard depth [0, 1] (near=0, far=1, clear=1.0, compare LESS_OR_EQUAL)
// -----------------------------------------------------------------------------

#define HELIOS_PI     3.14159265359
#define HELIOS_INV_PI 0.31830988618
#define HELIOS_TAU    6.28318530718

// Capacity / layout constants
const uint HELIOS_MAX_CASCADES      = 4u;
const uint HELIOS_MAX_INSTANCES     = 16384u;
const uint HELIOS_MAX_LIGHTS        = 512u;
const uint HELIOS_SHADOW_MAP_SIZE   = 4096u;
const uint HELIOS_PREFILTER_MIPS    = 5u;

// Default bindless texture indices
const uint HELIOS_TEX_WHITE         = 0u;
const uint HELIOS_TEX_NORMAL        = 1u;
const uint HELIOS_TEX_ORM           = 2u;
const uint HELIOS_TEX_BLACK         = 3u;

// FrameUBO.flags bitmask
const uint HELIOS_FLAG_SHADOWS      = 1u << 0;
const uint HELIOS_FLAG_IBL          = 1u << 1;
const uint HELIOS_FLAG_FOG          = 1u << 2;
const uint HELIOS_FLAG_TAA          = 1u << 3;
const uint HELIOS_FLAG_AUTO_EXP     = 1u << 4;
const uint HELIOS_FLAG_DEBUG_BOUNDS = 1u << 5;
const uint HELIOS_FLAG_CAMERA_RESET = 1u << 6;
const uint HELIOS_FLAG_RT_ENABLED   = 1u << 8;
const uint HELIOS_FLAG_RT_SHADOWS   = 1u << 9;
const uint HELIOS_FLAG_RT_REFL      = 1u << 10;
const uint HELIOS_FLAG_RT_GI        = 1u << 11;
const uint HELIOS_FLAG_CLUSTERED    = 1u << 12;
const uint HELIOS_FLAG_MESHLETS     = 1u << 13;
const uint HELIOS_FLAG_FOLIAGE      = 1u << 14;

// GpuInstance.flags bitmask
const uint HELIOS_INST_CAST_SHADOW  = 1u << 0;
const uint HELIOS_INST_IS_WATER     = 1u << 1;
const uint HELIOS_INST_NO_CULL      = 1u << 2;
const uint HELIOS_INST_VISIBLE      = 1u << 3;
const uint HELIOS_INST_SKINNED      = 1u << 4;
const uint HELIOS_INST_FOLIAGE      = 1u << 5;

// GpuMaterial.flags bitmask
const uint HELIOS_MAT_ALPHA_CUTOUT  = 1u << 0;
const uint HELIOS_MAT_DOUBLE_SIDED  = 1u << 1;
const uint HELIOS_MAT_IS_WATER      = 1u << 2;
const uint HELIOS_MAT_HAS_NORMAL    = 1u << 3;
const uint HELIOS_MAT_HAS_ORM       = 1u << 4;
const uint HELIOS_MAT_HAS_EMISSIVE  = 1u << 5;
const uint HELIOS_MAT_IS_GRID       = 1u << 6; // procedural anti-aliased studio grid (EditorGrid)
const uint HELIOS_MAT_IS_FOLIAGE    = 1u << 7; // wind sway + backlit SSS translucency
const uint HELIOS_MAT_IS_VOXEL_ATLAS = 1u << 8; // 16x16 voxel block PBR atlas + baked AO in tangent.xyz + tileIdx in tangent.w

// Light types (GpuLight.positionType.w)
const int HELIOS_LIGHT_DIR   = 0;
const int HELIOS_LIGHT_POINT = 1;
const int HELIOS_LIGHT_SPOT  = 2;

// -----------------------------------------------------------------------------
// ABI Struct Definitions (match gpu_abi.hpp byte-for-byte)
// -----------------------------------------------------------------------------
struct GpuRestVertex {
    vec4 v0; // px, py, pz, nx
    vec4 v1; // ny, nz, u,  v
    vec4 v2; // tx, ty, tz, tw
}; // 48 bytes

struct GpuSkinVertex {
    uvec4 joints;
    vec4  weights;
}; // 32 bytes

struct GpuMaterial {
    vec4 baseColorFactor;  // rgba linear multiplier
    vec4 emissiveFactor;   // rgb = linear emissive, w = emissiveStrength
    vec4 pbrParams;        // x = roughness, y = metallic, z = alphaCutoff, w = normalScale
    uint albedoTex;        // Set 1 binding 0
    uint normalTex;        // Set 1 binding 0
    uint ormTex;           // Set 1 binding 0 (R=AO, G=Roughness, B=Metallic)
    uint emissiveTex;      // Set 1 binding 0
    uint flags;            // HELIOS_MAT_*
    float uvScaleX;
    float uvScaleY;
    float pad0;
}; // 80 bytes

struct GpuInstance {
    mat4 model;
    mat4 prevModel;
    vec4 albedoTint;
    float roughnessMul;
    float metallicMul;
    float emissiveMul;
    uint meshIndex;
    uint materialIndex;
    uint entityId;
    uint flags;            // HELIOS_INST_*
    uint pad0;
}; // 176 bytes

struct GpuLight {
    vec4 positionType;     // xyz = world pos, w = float(type): 0=dir, 1=point, 2=spot
    vec4 colorIntensity;   // rgb = linear color, w = intensity
    vec4 directionRange;   // xyz = normalized direction, w = range (meters)
    vec4 spotAngles;       // x = cos(inner), y = cos(outer), z = castShadows, w = pad
}; // 64 bytes

struct GpuMeshInfo {
    vec4 sphereBounds;     // xyz = local center, w = radius
    vec4 aabbMin;          // xyz = local min, w = pad
    vec4 aabbMax;          // xyz = local max, w = pad
    uint indexCount;
    uint firstIndex;
    int  vertexOffset;
    uint flags;
    uint firstMeshlet;
    uint meshletCount;
    uint vertexCount;
    uint pad0;
}; // 80 bytes

struct DrawIndexedIndirectCmd {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
}; // 20 bytes

struct GpuMeshlet {
    vec4 sphereBounds;     // xyz = local center, w = radius
    vec4 coneAxisCutoff;   // xyz = normalized avg normal axis, w = cos(halfAngle + 90deg), 1.0 = no cone cull
    uint firstIndex;
    uint indexCount;
    int  vertexOffset;
    uint meshIndex;
}; // 48 bytes

struct GpuMeshletJob {
    uint instanceIndex;
    uint meshletIndex;
}; // 8 bytes

struct GpuFoliageInstance {
    mat4 model;
    float windStrength;
    uint materialIndex;
    uint entityId;
    uint flags;
}; // 80 bytes

// -----------------------------------------------------------------------------
// Safe Math Helpers
// -----------------------------------------------------------------------------
vec3 safeNormalize(vec3 v, vec3 fallback) {
    float lenSq = dot(v, v);
    if (lenSq > 1e-10) {
        return v * inversesqrt(lenSq);
    }
    return fallback;
}

float saturate(float x) {
    return clamp(x, 0.0, 1.0);
}

vec3 saturate3(vec3 x) {
    return clamp(x, vec3(0.0), vec3(1.0));
}

float square(float x) {
    return x * x;
}

float max3(vec3 v) {
    return max(v.x, max(v.y, v.z));
}

vec3 sanitizeColor(vec3 c, float maxVal) {
    bvec3 bad = bvec3(isnan(c.x) || isinf(c.x), isnan(c.y) || isinf(c.y), isnan(c.z) || isinf(c.z));
    vec3 outC = mix(c, vec3(0.0), bad);
    return clamp(outC, vec3(0.0), vec3(maxVal));
}

// -----------------------------------------------------------------------------
// Depth, Position & Clustered Froxel Helpers (Vulkan [0, 1] depth, Y-flipped)
// -----------------------------------------------------------------------------
float linearizeDepth(float depth01, float nearPlane, float farPlane) {
    float z = clamp(depth01, 0.0, 1.0);
    return (nearPlane * farPlane) / max(farPlane - z * (farPlane - nearPlane), 1e-5);
}

vec3 viewPosFromDepth(vec2 uv, float depth01, mat4 invProj) {
    vec4 clip = vec4(uv * 2.0 - 1.0, depth01, 1.0);
    vec4 vp = invProj * clip;
    return vp.xyz / max(abs(vp.w), 1e-6) * sign(vp.w >= 0.0 ? 1.0 : -1.0);
}

vec3 worldPosFromDepth(vec2 uv, float depth01, mat4 invViewProj) {
    vec4 clip = vec4(uv * 2.0 - 1.0, depth01, 1.0);
    vec4 wp = invViewProj * clip;
    float w = abs(wp.w) > 1e-6 ? wp.w : 1e-6;
    return wp.xyz / w;
}

uint clusterIndexFromScreen(vec2 uv, float viewDepth, float zNear, float zFar, uvec3 grid) {
    uint cx = min(uint(clamp(uv.x, 0.0, 0.99999) * float(grid.x)), max(grid.x, 1u) - 1u);
    uint cy = min(uint(clamp(uv.y, 0.0, 0.99999) * float(grid.y)), max(grid.y, 1u) - 1u);
    float zn = max(zNear, 0.01);
    float zf = max(zFar, zn + 1.0);
    float zLog = log(max(viewDepth, zn) / zn) / max(log(zf / zn), 1e-5);
    uint cz = min(uint(clamp(zLog, 0.0, 0.99999) * float(grid.z)), max(grid.z, 1u) - 1u);
    return cx + cy * grid.x + cz * grid.x * grid.y;
}

// -----------------------------------------------------------------------------
// Octahedral Unit-Normal Encoding / Decoding (stored in [-1, 1] RG16F / RGBA16F)
// -----------------------------------------------------------------------------
vec2 octWrap(vec2 v) {
    vec2 s = vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return (1.0 - abs(v.yx)) * s;
}

vec2 octEncode(vec3 n) {
    n = safeNormalize(n, vec3(0.0, 1.0, 0.0));
    float l1 = max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    n /= l1;
    vec2 enc = (n.z >= 0.0) ? n.xy : octWrap(n.xy);
    return clamp(enc, vec2(-1.0), vec2(1.0));
}

vec3 octDecode(vec2 f) {
    vec3 n = vec3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = clamp(-n.z, 0.0, 1.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return safeNormalize(n, vec3(0.0, 1.0, 0.0));
}

// -----------------------------------------------------------------------------
// YCoCg Color Space (for TAA / TSR variance clipping)
// -----------------------------------------------------------------------------
vec3 rgbToYCoCg(vec3 c) {
    float Y  =  0.25 * c.r + 0.50 * c.g + 0.25 * c.b;
    float Co =  0.50 * c.r              - 0.50 * c.b;
    float Cg = -0.25 * c.r + 0.50 * c.g - 0.25 * c.b;
    return vec3(Y, Co, Cg);
}

vec3 ycocgToRgb(vec3 c) {
    float tmp = c.x - c.z;
    float r = tmp + c.y;
    float g = c.x + c.z;
    float b = tmp - c.y;
    return max(vec3(r, g, b), vec3(0.0));
}

// -----------------------------------------------------------------------------
// Halton Sequence, Interleaved Gradient Noise & Hash Utilities
// -----------------------------------------------------------------------------
float halton(uint index, uint base) {
    float f = 1.0;
    float r = 0.0;
    uint i = index;
    while (i > 0u) {
        f /= float(base);
        r += f * float(i % base);
        i /= base;
    }
    return r;
}

vec2 halton23(uint frameIndex) {
    uint i = (frameIndex % 16u) + 1u;
    return vec2(halton(i, 2u), halton(i, 3u)) - 0.5;
}

float interleavedGradientNoise(vec2 pixelPos, float frameIdx) {
    vec2 p = pixelPos + frameIdx * vec2(5.588238, 17.31917);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec2 hash22(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}

float hash13(vec3 p3) {
    p3 = fract(p3 * 0.1031);
    p3 += dot(p3, p3.zyx + 31.32);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 cubemapFaceDir(uint face, vec2 uv01) {
    vec2 p = uv01 * 2.0 - 1.0;
    float u = p.x;
    float v = p.y;
    vec3 dir;
    switch (face) {
        case 0u: dir = vec3( 1.0, -v, -u); break;
        case 1u: dir = vec3(-1.0, -v,  u); break;
        case 2u: dir = vec3( u,  1.0,  v); break;
        case 3u: dir = vec3( u, -1.0, -v); break;
        case 4u: dir = vec3( u, -v,  1.0); break;
        default: dir = vec3(-u, -v, -1.0); break;
    }
    return normalize(dir);
}

float valueNoise2D(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash12(i + vec2(0.0, 0.0));
    float b = hash12(i + vec2(1.0, 0.0));
    float c = hash12(i + vec2(0.0, 1.0));
    float d = hash12(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float fbm2D(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.80, -0.60, 0.60, 0.80);
    for (int i = 0; i < 4; ++i) {
        v += a * valueNoise2D(p);
        p = rot * p * 2.03 + vec2(17.1, 31.7);
        a *= 0.5;
    }
    return v;
}

#endif // HELIOS_COMMON_GLSL

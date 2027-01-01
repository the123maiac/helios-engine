#include "systems/procedural_assets.hpp"

#include "core/log.hpp"
#include "systems/animation.hpp"
#include "systems/terrain_foliage.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace helios {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

inline float saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float smoothstep(float e0, float e1, float x) {
    const float t = saturate((x - e0) / std::max(e1 - e0, 1e-6f));
    return t * t * (3.0f - 2.0f * t);
}

inline glm::vec3 lerpv(const glm::vec3& a, const glm::vec3& b, float t) {
    return a + (b - a) * t;
}

inline uint8_t toU8(float v) {
    return static_cast<uint8_t>(std::clamp(std::lround(saturate(v) * 255.0f), 0l, 255l));
}

// Fast deterministic integer hash for seamless periodic noise
inline uint32_t hash2i(int x, int y, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

inline float hash2f(int x, int y, uint32_t seed) {
    return static_cast<float>(hash2i(x, y, seed) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

inline uint32_t hash3i(int x, int y, int z, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(z) * 2147483647u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

inline float hash3f(int x, int y, int z, uint32_t seed) {
    return static_cast<float>(hash3i(x, y, z, seed) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

inline int wrapMod(int v, int p) {
    const int r = v % p;
    return r < 0 ? r + p : r;
}

float tileableValueNoise(float u, float v, int period, uint32_t seed) {
    const float x = u * static_cast<float>(period);
    const float y = v * static_cast<float>(period);
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);
    const float sx = fx * fx * (3.0f - 2.0f * fx);
    const float sy = fy * fy * (3.0f - 2.0f * fy);

    const int ix0 = wrapMod(x0, period);
    const int ix1 = wrapMod(x0 + 1, period);
    const int iy0 = wrapMod(y0, period);
    const int iy1 = wrapMod(y0 + 1, period);

    const float n00 = hash2f(ix0, iy0, seed);
    const float n10 = hash2f(ix1, iy0, seed);
    const float n01 = hash2f(ix0, iy1, seed);
    const float n11 = hash2f(ix1, iy1, seed);

    return lerpf(lerpf(n00, n10, sx), lerpf(n01, n11, sx), sy);
}

float tileableFbm(float u, float v, int basePeriod, int octaves, uint32_t seed) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    int period = basePeriod;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * tileableValueNoise(u, v, period, seed + static_cast<uint32_t>(i * 97));
        norm += amp;
        amp *= 0.5f;
        period *= 2;
    }
    return norm > 0.0f ? sum / norm : 0.0f;
}

// Seamless Worley (squared-distance inner loop, single sqrt pair at exit)
void tileableWorley(float u, float v, int cells, uint32_t seed, float& outF1, float& outEdge) {
    const float x = u * static_cast<float>(cells);
    const float y = v * static_cast<float>(cells);
    const int cx = static_cast<int>(std::floor(x));
    const int cy = static_cast<int>(std::floor(y));
    float d1Sq = 100.0f;
    float d2Sq = 100.0f;
    for (int dy = -1; dy <= 1; ++dy) {
        const int ny = wrapMod(cy + dy, cells);
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = wrapMod(cx + dx, cells);
            const float px = static_cast<float>(cx + dx) + 0.15f + 0.70f * hash2f(nx, ny, seed);
            const float py = static_cast<float>(cy + dy) + 0.15f + 0.70f * hash2f(nx, ny, seed + 53u);
            const float ddx = px - x;
            const float ddy = py - y;
            const float dSq = ddx * ddx + ddy * ddy;
            if (dSq < d1Sq) {
                d2Sq = d1Sq;
                d1Sq = dSq;
            } else if (dSq < d2Sq) {
                d2Sq = dSq;
            }
        }
    }
    const float d1 = std::sqrt(d1Sq);
    outF1 = d1;
    outEdge = std::sqrt(d2Sq) - d1;
}

float valueNoise3D(const glm::vec3& p, uint32_t seed) {
    const int x0 = static_cast<int>(std::floor(p.x));
    const int y0 = static_cast<int>(std::floor(p.y));
    const int z0 = static_cast<int>(std::floor(p.z));
    const float fx = p.x - static_cast<float>(x0);
    const float fy = p.y - static_cast<float>(y0);
    const float fz = p.z - static_cast<float>(z0);
    const float sx = fx * fx * (3.0f - 2.0f * fx);
    const float sy = fy * fy * (3.0f - 2.0f * fy);
    const float sz = fz * fz * (3.0f - 2.0f * fz);

    auto c = [&](int dx, int dy, int dz) { return hash3f(x0 + dx, y0 + dy, z0 + dz, seed); };
    const float x00 = lerpf(c(0, 0, 0), c(1, 0, 0), sx);
    const float x10 = lerpf(c(0, 1, 0), c(1, 1, 0), sx);
    const float x01 = lerpf(c(0, 0, 1), c(1, 0, 1), sx);
    const float x11 = lerpf(c(0, 1, 1), c(1, 1, 1), sx);
    return lerpf(lerpf(x00, x10, sy), lerpf(x01, x11, sy), sz);
}

float fbm3D(const glm::vec3& p, int octaves, uint32_t seed) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    glm::vec3 q = p;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * valueNoise3D(q, seed + static_cast<uint32_t>(i * 131));
        norm += amp;
        amp *= 0.5f;
        q *= 2.03f;
    }
    return norm > 0.0f ? sum / norm : 0.0f;
}

TextureData makeTextureRGBA8(const std::string& name, uint32_t w, uint32_t h, bool srgb) {
    TextureData tex;
    tex.name = name;
    tex.width = w;
    tex.height = h;
    tex.channels = 4;
    tex.srgb = srgb;
    tex.hdr = false;
    tex.pixels.resize(static_cast<size_t>(w) * h * 4u, 255);
    return tex;
}

void buildNormalFromHeight(const std::vector<float>& height, uint32_t w, uint32_t h, float strength, TextureData& outNormal) {
    auto sampleH = [&](int x, int y) -> float {
        return height[static_cast<size_t>(wrapMod(y, static_cast<int>(h))) * w + static_cast<size_t>(wrapMod(x, static_cast<int>(w)))];
    };
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const int ix = static_cast<int>(x);
            const int iy = static_cast<int>(y);
            // Sobel filter for crisp, low-aliasing tangent-space normal map
            const float tl = sampleH(ix - 1, iy - 1);
            const float t  = sampleH(ix,     iy - 1);
            const float tr = sampleH(ix + 1, iy - 1);
            const float l  = sampleH(ix - 1, iy);
            const float r  = sampleH(ix + 1, iy);
            const float bl = sampleH(ix - 1, iy + 1);
            const float b  = sampleH(ix,     iy + 1);
            const float br = sampleH(ix + 1, iy + 1);

            const float dX = (tr + 2.0f * r + br) - (tl + 2.0f * l + bl);
            const float dY = (bl + 2.0f * b + br) - (tl + 2.0f * t + tr);
            glm::vec3 n = glm::normalize(glm::vec3(-dX * strength, -dY * strength, 1.0f));
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outNormal.pixels[idx + 0] = toU8(n.x * 0.5f + 0.5f);
            outNormal.pixels[idx + 1] = toU8(n.y * 0.5f + 0.5f);
            outNormal.pixels[idx + 2] = toU8(n.z * 0.5f + 0.5f);
            outNormal.pixels[idx + 3] = 255;
        }
    }
}

// -----------------------------------------------------------------------------
// Procedural PBR Texture Set Generators (1024² hero sets, UE5-class roughness contrast)
// -----------------------------------------------------------------------------
void generateTravertineTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("Travertine_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("Travertine_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("Travertine_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    const int rows = 4;
    const int cols = 4;
    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        const float rowF = v * static_cast<float>(rows);
        const int row = static_cast<int>(std::floor(rowF)) % rows;
        const float rv = rowF - std::floor(rowF);
        const float stagger = (row % 2 == 1) ? 0.5f : 0.0f;

        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float colF = (u * static_cast<float>(cols)) + stagger;
            const int col = static_cast<int>(std::floor(colF)) % cols;
            const float cu = colF - std::floor(colF);

            const float tileSeed = hash2f(col, row, 101u);
            const float warp = tileableFbm(u, v, 8, 3, 211u) * 0.011f;
            const float edgeU = std::min(cu, 1.0f - cu) + warp;
            const float edgeV = std::min(rv, 1.0f - rv) + warp;
            const float edge = std::min(edgeU, edgeV);

            // Chiseled beveled stone slabs with crisp recessed mortar seams
            const float bevel = smoothstep(0.012f, 0.048f, edge);
            const float mortarMask = 1.0f - smoothstep(0.007f, 0.019f, edge);

            // Multi-scale travertine mineral strata + sharp micro-pitting pores
            const float strata = tileableFbm(u + 0.13f * tileSeed, v * 0.5f + tileSeed, 6, 4, 307u);
            const float pores = tileableValueNoise(u, v, 64, 409u);
            const float microGrit = tileableValueNoise(u, v, 128, 439u);
            const float finePits = smoothstep(0.71f, 0.89f, pores) * (1.0f - mortarMask);
            const float macroVar = tileableFbm(u, v, 4, 3, 503u);

            const float h = bevel * (0.72f + 0.18f * strata + 0.10f * macroVar - 0.18f * finePits + 0.04f * microGrit) - 0.12f * mortarMask;
            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = h;

            // Warm sun-baked ivory / honey-sand travertine palette with subtle block variation
            const glm::vec3 baseA(0.79f, 0.72f, 0.60f);
            const glm::vec3 baseB(0.65f, 0.57f, 0.46f);
            glm::vec3 tileTint = lerpv(baseA, baseB, tileSeed);
            tileTint *= 0.86f + 0.28f * strata + 0.04f * (microGrit - 0.5f);
            tileTint -= glm::vec3(0.09f, 0.08f, 0.07f) * finePits;
            const float wearEdge = (1.0f - smoothstep(0.03f, 0.10f, edge)) * (1.0f - mortarMask);
            tileTint = lerpv(tileTint, tileTint + glm::vec3(0.07f, 0.055f, 0.035f), wearEdge * 0.45f);

            const glm::vec3 mortarColor(0.26f, 0.23f, 0.19f);
            const glm::vec3 colOut = lerpv(tileTint, mortarColor, mortarMask);

            // Deep grounded AO in mortar joints and pitting pores
            const float ao = saturate(lerpf(0.28f, 1.0f, bevel) - 0.20f * finePits);
            // High UE5-style roughness contrast: satin foot-worn stone centers (0.26-0.44) vs dusty matte mortar (0.88-0.96)
            const float centerPolish = smoothstep(0.05f, 0.24f, edge);
            const float rough = saturate(lerpf(0.46f, 0.27f, centerPolish * macroVar) + 0.22f * finePits + 0.06f * (microGrit - 0.5f) + mortarMask * 0.52f);

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(colOut.r);
            albedo.pixels[idx + 1] = toU8(colOut.g);
            albedo.pixels[idx + 2] = toU8(colOut.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = 0; // Dielectric stone
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 3.2f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateMarbleTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("Marble_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("Marble_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("Marble_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float warp1 = tileableFbm(u, v, 4, 4, 701u);
            const float warp2 = tileableFbm(u + warp1 * 0.25f, v + warp1 * 0.18f, 6, 4, 787u);
            // Refined diagonal Pentelic / Carrara marble veining
            const float veinPhase = (u * 2.0f + v * 3.0f) * kTwoPi + warp2 * 8.2f;
            const float vmBase = 1.0f - std::abs(std::sin(veinPhase * 0.5f));
            const float vm2 = vmBase * vmBase;
            const float vm4 = vm2 * vm2;
            const float veinMain = vm4 * vm4 * vm2; // exact ^10
            const float vfBase = 1.0f - std::abs(std::sin(veinPhase * 1.5f + 1.4f));
            const float vf2 = vfBase * vfBase;
            const float vf4 = vf2 * vf2;
            const float vf8 = vf4 * vf4;
            const float veinFine = vf8 * vf8; // exact ^16
            const float micro = tileableValueNoise(u, v, 128, 829u);
            const float warmCloud = tileableFbm(u, v, 3, 4, 863u);

            glm::vec3 col = lerpv(glm::vec3(0.92f, 0.89f, 0.83f), glm::vec3(0.80f, 0.75f, 0.67f), warmCloud * 0.55f);
            col = lerpv(col, glm::vec3(0.50f, 0.47f, 0.42f), veinMain * 0.62f);
            col = lerpv(col, glm::vec3(0.72f, 0.60f, 0.41f), veinFine * 0.44f);
            col *= 0.95f + 0.08f * micro;

            const float h = 0.66f - 0.18f * veinMain - 0.07f * veinFine + 0.07f * micro + 0.06f * warmCloud;
            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = h;

            const float ao = saturate(0.93f - 0.20f * veinMain - 0.05f * veinFine + 0.05f * micro);
            // Gleaming polished veins & smooth planes (0.16-0.28) vs matte weathered patches (0.42-0.58)
            const float polishMask = smoothstep(0.32f, 0.68f, 1.0f - warmCloud * 0.75f);
            const float rough = saturate(lerpf(0.49f, 0.19f, polishMask) - 0.06f * veinFine + 0.14f * veinMain + 0.04f * (micro - 0.5f));

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 1.85f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateMossyStoneTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("MossyStone_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("MossyStone_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("MossyStone_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            float f1 = 0.0f, edge = 0.0f;
            tileableWorley(u, v, 8, 911u, f1, edge);
            const float nMacro = tileableFbm(u, v, 4, 4, 977u);
            const float nDetail = tileableFbm(u, v, 16, 4, 1021u);
            const float grit = tileableValueNoise(u, v, 128, 1051u);
            const float crack = 1.0f - smoothstep(0.015f, 0.075f, edge);

            const float h = saturate(0.55f + 0.24f * nMacro + 0.20f * nDetail + 0.06f * grit - 0.38f * crack);
            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = h;

            glm::vec3 limestone = lerpv(glm::vec3(0.42f, 0.39f, 0.34f), glm::vec3(0.66f, 0.60f, 0.51f), nMacro * 0.65f + nDetail * 0.35f);
            limestone *= 0.94f + 0.12f * grit;
            limestone *= 1.0f - 0.44f * crack;

            // Plush velvet-rough dark emerald Mediterranean moss in crevices
            const float mossSignal = tileableFbm(u + 0.21f, v + 0.09f, 4, 4, 1087u) + 0.40f * crack - 0.22f * nDetail;
            const float mossMask = smoothstep(0.54f, 0.72f, mossSignal);
            const glm::vec3 mossColor = lerpv(glm::vec3(0.14f, 0.22f, 0.09f), glm::vec3(0.28f, 0.36f, 0.14f), nDetail);
            const glm::vec3 col = lerpv(limestone, mossColor, mossMask * 0.88f);

            const float ao = saturate(lerpf(1.0f, 0.26f, crack) - 0.14f * mossMask);
            const float rough = saturate(lerpf(0.56f + 0.22f * nDetail, 0.95f, mossMask));

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 3.6f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateAgedBronzeTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("Bronze_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("Bronze_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("Bronze_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            // Rich hammered bronze dimples + fine brushed metallic grain
            float f1 = 0.0f, edge = 0.0f;
            tileableWorley(u, v, 18, 1201u, f1, edge);
            const float hammer = smoothstep(0.0f, 0.56f, f1);
            const float patinaNoise = tileableFbm(u, v, 5, 4, 1297u);
            const float scratch = tileableValueNoise(u * 4.0f, v * 0.5f, 32, 1361u);
            const float fineBrush = tileableValueNoise(u, v, 128, 1409u);

            const float patinaMask = smoothstep(0.64f, 0.79f, patinaNoise + (1.0f - hammer) * 0.18f);
            const float h = 0.55f + 0.22f * hammer - 0.10f * patinaMask + 0.06f * scratch + 0.02f * fineBrush;
            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = h;

            const glm::vec3 burnished(0.84f, 0.60f, 0.30f);
            const glm::vec3 darkBronze(0.42f, 0.27f, 0.12f);
            const glm::vec3 verdigris(0.22f, 0.50f, 0.44f);
            glm::vec3 col = lerpv(darkBronze, burnished, saturate(0.38f + 0.55f * hammer + 0.14f * scratch));
            col = lerpv(col, verdigris, patinaMask * 0.80f);

            const float ao = saturate(0.68f + 0.32f * hammer - 0.18f * patinaMask);
            const float rough = saturate(lerpf(0.15f + 0.18f * (1.0f - hammer) + 0.05f * scratch, 0.76f, patinaMask));
            const float metal = saturate(lerpf(0.96f, 0.14f, patinaMask));

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = toU8(metal);
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 2.6f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateCedarWoodTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("CedarWood_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("CedarWood_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("CedarWood_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    const int planks = 6;
    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        const float pF = v * static_cast<float>(planks);
        const int plankIdx = static_cast<int>(std::floor(pF)) % planks;
        const float pv = pF - std::floor(pF);
        const float plankEdge = std::min(pv, 1.0f - pv);
        const float bevel = smoothstep(0.014f, 0.055f, plankEdge);
        const float seed = hash2f(plankIdx, 7, 1511u);

        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float warp = tileableFbm(u + seed, v, 4, 3, 1559u) * 0.14f;
            const float grainWave = std::sin(((pv * 9.0f) + warp * 12.0f + seed * 5.0f) * kTwoPi);
            const float grain = 0.5f + 0.5f * grainWave;
            const float fibers = tileableValueNoise(u, v * 4.0f, 32, 1607u);
            const float finePores = tileableValueNoise(u, v * 2.0f, 128, 1657u);

            const float h = bevel * (0.60f + 0.24f * grain + 0.12f * fibers + 0.05f * finePores);
            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = h;

            const glm::vec3 lightCedar(0.58f, 0.37f, 0.20f);
            const glm::vec3 darkCedar(0.24f, 0.13f, 0.06f);
            glm::vec3 col = lerpv(darkCedar, lightCedar, saturate(0.22f + 0.58f * grain + 0.22f * (seed - 0.5f)));
            col *= 0.88f + 0.20f * fibers + 0.06f * (finePores - 0.5f);
            col *= lerpf(0.28f, 1.0f, bevel);

            const float ao = saturate(lerpf(0.24f, 1.0f, bevel) - 0.10f * (1.0f - grain));
            // Satin varnished plank crowns vs rough recessed plank seams
            const float rough = saturate(lerpf(0.56f, 0.36f, grain) + 0.06f * (1.0f - fibers) + (1.0f - bevel) * 0.38f);

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 2.8f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generatePoolMosaicTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("PoolMosaic_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("PoolMosaic_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("PoolMosaic_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    const int tiles = 16;
    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        const float tyF = v * static_cast<float>(tiles);
        const int ty = static_cast<int>(std::floor(tyF)) % tiles;
        const float tv = tyF - std::floor(tyF);

        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float txF = u * static_cast<float>(tiles);
            const int tx = static_cast<int>(std::floor(txF)) % tiles;
            const float tu = txF - std::floor(txF);

            const float edge = std::min(std::min(tu, 1.0f - tu), std::min(tv, 1.0f - tv));
            const float tileMask = smoothstep(0.045f, 0.125f, edge);
            const float rnd = hash2f(tx, ty, 1777u);
            const float glazeMicro = tileableValueNoise(u, v, 64, 1811u);
            const bool isGoldAccent = ((tx + ty) % 8 == 0);
            const bool isCobalt = ((tx + ty) % 3 == 0);
            const bool isSeafoam = ((tx * 3 + ty) % 5 == 0);

            glm::vec3 tileCol = isCobalt
                ? glm::vec3(0.06f, 0.28f, 0.44f)
                : (isSeafoam ? glm::vec3(0.14f, 0.56f, 0.56f) : glm::vec3(0.09f, 0.42f, 0.50f));
            tileCol = lerpv(tileCol * 0.88f, tileCol * 1.26f, rnd);
            tileCol *= 0.94f + 0.12f * glazeMicro;
            if (isGoldAccent) tileCol = glm::vec3(0.78f, 0.66f, 0.36f);
            const glm::vec3 grout(0.42f, 0.45f, 0.41f);
            const glm::vec3 col = lerpv(grout, tileCol, tileMask);

            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = 0.22f + 0.74f * tileMask + 0.04f * rnd + 0.02f * glazeMicro;

            const float ao = lerpf(0.42f, 1.0f, tileMask);
            const float rough = lerpf(0.90f, isGoldAccent ? 0.16f : (0.14f + 0.10f * rnd), tileMask);
            const float metal = isGoldAccent ? 0.88f * tileMask : 0.0f;

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = toU8(metal);
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 2.8f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateGlowingCoalsTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 256;
    constexpr uint32_t H = 256;
    auto albedo   = makeTextureRGBA8("Coals_Albedo", W, H, true);
    auto normal   = makeTextureRGBA8("Coals_Normal", W, H, false);
    auto orm      = makeTextureRGBA8("Coals_ORM", W, H, false);
    auto emissive = makeTextureRGBA8("Coals_Emissive", W, H, true);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            float f1 = 0.0f, edge = 0.0f;
            tileableWorley(u, v, 9, 1901u, f1, edge);
            const float n = tileableFbm(u, v, 6, 3, 1933u);
            const float ember = smoothstep(0.24f, 0.02f, edge) * (0.6f + 0.4f * n);
            const float h = smoothstep(0.02f, 0.25f, edge) * (0.65f + 0.35f * n);

            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = h;

            const glm::vec3 charCol(0.05f, 0.04f, 0.04f);
            const glm::vec3 hotCol = lerpv(glm::vec3(1.0f, 0.24f, 0.03f), glm::vec3(1.0f, 0.85f, 0.30f), ember);
            const glm::vec3 alb = lerpv(charCol, hotCol, ember * 0.85f);

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(alb.r);
            albedo.pixels[idx + 1] = toU8(alb.g);
            albedo.pixels[idx + 2] = toU8(alb.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(lerpf(0.95f, 0.6f, 1.0f - ember));
            orm.pixels[idx + 1] = toU8(0.88f);
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;

            emissive.pixels[idx + 0] = toU8(hotCol.r * ember);
            emissive.pixels[idx + 1] = toU8(hotCol.g * ember);
            emissive.pixels[idx + 2] = toU8(hotCol.b * ember);
            emissive.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 3.0f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
    out.push_back(std::move(emissive));
}

void generateMediterraneanTerrainTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("Terrain_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("Terrain_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("Terrain_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            // Multi-scale Mediterranean hillside: limestone outcrops, warm ochre soil, olive-cypress scrub (zero masonry cracks)
            const float warpX = tileableFbm(u, v, 3, 3, 2411u) * 0.16f;
            const float warpY = tileableFbm(u + 0.37f, v + 0.19f, 3, 3, 2477u) * 0.16f;
            const float macro = tileableFbm(u + warpX, v + warpY, 4, 5, 2503u);
            const float strata = tileableFbm((u + warpX * 0.6f) * 1.0f, v * 2.0f + warpY * 0.5f, 4, 4, 2551u);
            const float scrubNoise = tileableFbm(u + 0.53f, v + 0.11f, 6, 4, 2609u);
            const float grain = tileableFbm(u, v, 16, 4, 2671u);
            const float scree = tileableValueNoise(u, v, 128, 2713u);

            const float rockMask = smoothstep(0.56f, 0.78f, strata * 0.72f + macro * 0.36f);
            const float scrubMask = smoothstep(0.45f, 0.68f, scrubNoise) * (1.0f - rockMask * 0.70f);
            const float dryGrassMask = smoothstep(0.34f, 0.64f, macro) * (1.0f - rockMask * 0.5f);

            const glm::vec3 ochreSoil(0.52f, 0.41f, 0.28f);
            const glm::vec3 dryGrass(0.40f, 0.43f, 0.20f);
            const glm::vec3 oliveScrub(0.19f, 0.29f, 0.12f);
            const glm::vec3 paleLimestone(0.69f, 0.63f, 0.52f);

            glm::vec3 col = lerpv(ochreSoil, dryGrass, dryGrassMask * 0.72f);
            col = lerpv(col, oliveScrub, scrubMask * 0.85f);
            col = lerpv(col, paleLimestone, rockMask * 0.76f);
            col *= 0.82f + 0.28f * grain + 0.08f * (scree - 0.5f);

            const float h = saturate(0.35f + 0.26f * macro + 0.24f * rockMask + 0.12f * grain + 0.07f * scree - 0.08f * scrubMask);
            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = h;

            const float ao = saturate(0.72f + 0.28f * h - 0.10f * scrubMask);
            const float rough = saturate(lerpf(0.94f, 0.68f, rockMask) - 0.06f * grain + 0.05f * scrubMask);

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 2.5f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateEditorGridTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 512;
    constexpr uint32_t H = 512;
    auto albedo = makeTextureRGBA8("EditorGrid_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("EditorGrid_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("EditorGrid_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.5f);

    // Sleek matte-satin architectural slate fallback beneath procedural fwidth() grid shader
    constexpr int minorCells = 5;
    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        const float distMajorV = std::min(v, 1.0f - v) * static_cast<float>(H);
        const float mv = v * static_cast<float>(minorCells);
        const int cy = static_cast<int>(std::floor(mv)) % minorCells;
        const float fv = mv - std::floor(mv);
        const float distMinorV = std::min(fv, 1.0f - fv) * (static_cast<float>(H) / static_cast<float>(minorCells));

        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float distMajorU = std::min(u, 1.0f - u) * static_cast<float>(W);
            const float mu = u * static_cast<float>(minorCells);
            const int cx = static_cast<int>(std::floor(mu)) % minorCells;
            const float fu = mu - std::floor(mu);
            const float distMinorU = std::min(fu, 1.0f - fu) * (static_cast<float>(W) / static_cast<float>(minorCells));

            const float majorDist = std::min(distMajorU, distMajorV);
            const float minorDist = std::min(distMinorU, distMinorV);
            const float majorLine = 1.0f - smoothstep(1.2f, 2.8f, majorDist);
            const float minorLine = 1.0f - smoothstep(0.6f, 1.8f, minorDist);

            const float crossDist = std::max(distMajorU, distMajorV);
            const float cornerTick = 1.0f - smoothstep(5.0f, 8.0f, crossDist);

            const float micro = tileableValueNoise(u, v, 64, 5113u);
            const float macro = tileableFbm(u, v, 2, 2, 5209u);
            const bool altCell = ((cx + cy) & 1) != 0;

            glm::vec3 col = altCell
                ? glm::vec3(0.34f, 0.36f, 0.40f)
                : glm::vec3(0.31f, 0.33f, 0.37f);
            col *= 0.97f + 0.04f * macro + 0.025f * (micro - 0.5f);

            const glm::vec3 minorCol(0.45f, 0.48f, 0.52f);
            const glm::vec3 majorCol(0.58f, 0.61f, 0.67f);
            col = lerpv(col, minorCol, minorLine * 0.72f);
            col = lerpv(col, majorCol, saturate(majorLine * 0.92f + cornerTick * majorLine * 0.15f));

            const size_t pIdx = static_cast<size_t>(y) * W + x;
            const float groove = std::max(majorLine * 0.9f, minorLine * 0.45f);
            height[pIdx] = 0.52f - 0.14f * groove + 0.015f * micro;

            const float ao = saturate(1.0f - 0.06f * groove);
            const float rough = saturate(0.76f - 0.08f * majorLine - 0.03f * minorLine + 0.02f * (micro - 0.5f));

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 0.45f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateFoliageTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 512;
    constexpr uint32_t H = 512;
    auto albedo = makeTextureRGBA8("Foliage_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("Foliage_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("Foliage_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.5f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float leafMacro = tileableFbm(u, v, 6, 4, 6113u);
            const float vRaw = 0.5f + 0.5f * std::sin((u * 12.0f + leafMacro * 2.4f) * kTwoPi);
            const float v2 = vRaw * vRaw;
            const float vein = v2 * v2;
            const float micro = tileableValueNoise(u, v, 64, 6197u);

            // Gradient base-darker to tip-brighter for natural grass/canopy lighting
            const float tip = smoothstep(0.05f, 0.95f, v);
            const glm::vec3 baseCol(0.50f, 0.62f, 0.36f);
            const glm::vec3 tipCol(0.92f, 1.00f, 0.64f);
            glm::vec3 col = lerpv(baseCol, tipCol, tip * 0.72f + leafMacro * 0.28f);
            col *= 0.88f + 0.16f * vein + 0.10f * micro;

            const size_t pIdx = static_cast<size_t>(y) * W + x;
            height[pIdx] = saturate(0.45f + 0.28f * leafMacro + 0.18f * vein + 0.08f * micro);

            const float ao = saturate(0.60f + 0.40f * tip);
            const float rough = saturate(0.56f + 0.20f * (1.0f - vein) + 0.08f * (micro - 0.5f));

            const size_t idx = pIdx * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(rough);
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 1.8f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

// -----------------------------------------------------------------------------
// Mesh Builder Utility (consistent CCW winding + orthogonal tangents!)
// -----------------------------------------------------------------------------
void computeTangentsAndBounds(MeshData& mesh) {
    for (auto& v : mesh.vertices) {
        v.tangent = glm::vec4(0.0f);
    }
    std::vector<glm::vec3> tan1(mesh.vertices.size(), glm::vec3(0.0f));
    std::vector<glm::vec3> tan2(mesh.vertices.size(), glm::vec3(0.0f));

    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t i0 = mesh.indices[i];
        const uint32_t i1 = mesh.indices[i + 1];
        const uint32_t i2 = mesh.indices[i + 2];
        const auto& v0 = mesh.vertices[i0];
        const auto& v1 = mesh.vertices[i1];
        const auto& v2 = mesh.vertices[i2];

        const glm::vec3 e1 = v1.pos - v0.pos;
        const glm::vec3 e2 = v2.pos - v0.pos;
        const float du1 = v1.uv.x - v0.uv.x;
        const float dv1 = v1.uv.y - v0.uv.y;
        const float du2 = v2.uv.x - v0.uv.x;
        const float dv2 = v2.uv.y - v0.uv.y;
        const float det = du1 * dv2 - du2 * dv1;
        if (std::abs(det) < 1e-8f) continue;
        const float r = 1.0f / det;
        const glm::vec3 sdir = (e1 * dv2 - e2 * dv1) * r;
        const glm::vec3 tdir = (e2 * du1 - e1 * du2) * r;
        tan1[i0] += sdir; tan1[i1] += sdir; tan1[i2] += sdir;
        tan2[i0] += tdir; tan2[i1] += tdir; tan2[i2] += tdir;
    }

    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        auto& v = mesh.vertices[i];
        const glm::vec3 n = glm::length(v.normal) > 1e-6f ? glm::normalize(v.normal) : glm::vec3(0.0f, 1.0f, 0.0f);
        v.normal = n;
        glm::vec3 t = tan1[i] - n * glm::dot(n, tan1[i]);
        if (glm::length(t) < 1e-5f) {
            const glm::vec3 fallback = std::abs(n.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            t = glm::cross(fallback, n);
        }
        t = glm::normalize(t);
        const float w = (glm::dot(glm::cross(n, t), tan2[i]) < 0.0f) ? -1.0f : 1.0f;
        v.tangent = glm::vec4(t, w);
    }

    mesh.computeBounds();
}

void recomputeFlatOrSmoothNormals(MeshData& mesh, bool normalizeExistingOnly = false) {
    if (!normalizeExistingOnly) {
        for (auto& v : mesh.vertices) v.normal = glm::vec3(0.0f);
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            auto& v0 = mesh.vertices[mesh.indices[i]];
            auto& v1 = mesh.vertices[mesh.indices[i + 1]];
            auto& v2 = mesh.vertices[mesh.indices[i + 2]];
            const glm::vec3 fn = glm::cross(v1.pos - v0.pos, v2.pos - v0.pos);
            v0.normal += fn;
            v1.normal += fn;
            v2.normal += fn;
        }
    }
    for (auto& v : mesh.vertices) {
        const float len = glm::length(v.normal);
        v.normal = (len > 1e-6f) ? (v.normal / len) : glm::vec3(0.0f, 1.0f, 0.0f);
    }
}

void appendBox(MeshData& m, const glm::vec3& center, const glm::vec3& size, float uvPerMeter = 0.5f) {
    const glm::vec3 h = size * 0.5f;
    struct Face {
        glm::vec3 n, u, v;
        float w, hh, d;
    };
    const Face faces[6] = {
        {{ 0,  0,  1}, { 1,  0,  0}, {0, 1,  0}, h.x, h.y, h.z},
        {{ 0,  0, -1}, {-1,  0,  0}, {0, 1,  0}, h.x, h.y, h.z},
        {{ 1,  0,  0}, { 0,  0, -1}, {0, 1,  0}, h.z, h.y, h.x},
        {{-1,  0,  0}, { 0,  0,  1}, {0, 1,  0}, h.z, h.y, h.x},
        {{ 0,  1,  0}, { 1,  0,  0}, {0, 0, -1}, h.x, h.z, h.y},
        {{ 0, -1,  0}, { 1,  0,  0}, {0, 0,  1}, h.x, h.z, h.y},
    };
    for (const auto& f : faces) {
        const uint32_t base = static_cast<uint32_t>(m.vertices.size());
        const glm::vec3 fc = center + f.n * f.d;
        const float us = (f.w * 2.0f) * uvPerMeter;
        const float vs = (f.hh * 2.0f) * uvPerMeter;
        m.vertices.push_back({fc - f.u * f.w - f.v * f.hh, f.n, {0.0f, 0.0f}, {}});
        m.vertices.push_back({fc + f.u * f.w - f.v * f.hh, f.n, {us,   0.0f}, {}});
        m.vertices.push_back({fc + f.u * f.w + f.v * f.hh, f.n, {us,   vs},   {}});
        m.vertices.push_back({fc - f.u * f.w + f.v * f.hh, f.n, {0.0f, vs},   {}});
        m.indices.push_back(base + 0); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
        m.indices.push_back(base + 0); m.indices.push_back(base + 2); m.indices.push_back(base + 3);
    }
}

void appendChamferedBox(MeshData& m, const glm::vec3& center, const glm::vec3& size, float bevel, float uvPerMeter = 0.6f) {
    bevel = std::min({bevel, size.x * 0.22f, size.y * 0.22f, size.z * 0.22f});
    if (bevel <= 1e-4f) {
        appendBox(m, center, size, uvPerMeter);
        return;
    }
    // Layered crisp core + recessed rim bands (super clean architectural chamfer silhouette)
    const glm::vec3 innerX(size.x - bevel * 2.0f, size.y, size.z - bevel * 2.0f);
    const glm::vec3 innerY(size.x, size.y - bevel * 2.0f, size.z - bevel * 2.0f);
    const glm::vec3 innerZ(size.x - bevel * 2.0f, size.y - bevel * 2.0f, size.z);
    appendBox(m, center, innerX, uvPerMeter);
    appendBox(m, center, innerY, uvPerMeter);
    appendBox(m, center, innerZ, uvPerMeter);
    // Corner trim bands via stepped octo-box
    const glm::vec3 mid(size.x - bevel * 0.8f, size.y - bevel * 0.8f, size.z - bevel * 0.8f);
    appendBox(m, center, mid, uvPerMeter);
}

// Appends a closed revolution profile with outward CCW winding
void appendLathe(
    MeshData& m,
    const std::vector<glm::vec2>& profile, // (radius, y) bottom to top
    int radialSegs,
    float uvScaleU = 1.0f,
    float uvScaleV = 0.5f,
    bool smooth = true) {
    if (profile.size() < 2 || radialSegs < 3) return;
    const uint32_t base = static_cast<uint32_t>(m.vertices.size());
    const uint32_t stride = static_cast<uint32_t>(radialSegs + 1);

    float accumV = 0.0f;
    for (size_t iy = 0; iy < profile.size(); ++iy) {
        if (iy > 0) {
            accumV += glm::length(profile[iy] - profile[iy - 1]);
        }
        glm::vec2 tangent(0.0f, 1.0f);
        if (iy == 0) tangent = profile[1] - profile[0];
        else if (iy == profile.size() - 1) tangent = profile[iy] - profile[iy - 1];
        else tangent = profile[iy + 1] - profile[iy - 1];
        glm::vec2 nr(tangent.y, -tangent.x);
        if (glm::length(nr) > 1e-6f) nr = glm::normalize(nr);
        else nr = glm::vec2(1.0f, 0.0f);

        const float r = profile[iy].x;
        const float y = profile[iy].y;
        for (int ix = 0; ix <= radialSegs; ++ix) {
            const float u = static_cast<float>(ix) / static_cast<float>(radialSegs);
            const float ang = u * kTwoPi;
            const float ca = std::cos(ang);
            const float sa = std::sin(ang);
            const glm::vec3 pos(r * ca, y, -r * sa); // -sa ensures outward CCW when u increases
            const glm::vec3 norm = glm::normalize(glm::vec3(nr.x * ca, nr.y, -nr.x * sa));
            m.vertices.push_back({pos, norm, {u * uvScaleU, accumV * uvScaleV}, {}});
        }
    }

    for (size_t iy = 0; iy + 1 < profile.size(); ++iy) {
        for (int ix = 0; ix < radialSegs; ++ix) {
            const uint32_t i0 = base + static_cast<uint32_t>(iy) * stride + ix;
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + stride + 1;
            const uint32_t i3 = i0 + stride;
            m.indices.push_back(i0); m.indices.push_back(i1); m.indices.push_back(i2);
            m.indices.push_back(i0); m.indices.push_back(i2); m.indices.push_back(i3);
        }
    }
    if (!smooth) {
        recomputeFlatOrSmoothNormals(m);
    }
}

void appendCapDisc(MeshData& m, float y, float radius, int segs, bool faceUp, float uvScale = 0.5f) {
    const uint32_t centerIdx = static_cast<uint32_t>(m.vertices.size());
    const glm::vec3 n(0.0f, faceUp ? 1.0f : -1.0f, 0.0f);
    m.vertices.push_back({{0.0f, y, 0.0f}, n, {0.5f, 0.5f}, {}});
    for (int i = 0; i <= segs; ++i) {
        const float ang = static_cast<float>(i) / static_cast<float>(segs) * kTwoPi;
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        m.vertices.push_back({{radius * ca, y, -radius * sa}, n, {0.5f + ca * radius * uvScale, 0.5f + sa * radius * uvScale}, {}});
    }
    for (int i = 0; i < segs; ++i) {
        if (faceUp) {
            m.indices.push_back(centerIdx);
            m.indices.push_back(centerIdx + 1 + i);
            m.indices.push_back(centerIdx + 2 + i);
        } else {
            m.indices.push_back(centerIdx);
            m.indices.push_back(centerIdx + 2 + i);
            m.indices.push_back(centerIdx + 1 + i);
        }
    }
}

// -----------------------------------------------------------------------------
// High-Detail Procedural 3D Meshes
// -----------------------------------------------------------------------------
MeshData createFlutedColumnMesh() {
    MeshData m;
    m.name = "FlutedColumn";

    // Square molded plinth base (y = 0..0.34)
    appendBox(m, {0.0f, 0.14f, 0.0f}, {1.38f, 0.28f, 1.38f}, 0.55f);
    appendBox(m, {0.0f, 0.31f, 0.0f}, {1.26f, 0.08f, 1.26f}, 0.55f);

    // Attic base torus / scotia / torus molding (y = 0.35..0.82)
    std::vector<glm::vec2> baseProfile = {
        {0.58f, 0.34f}, {0.63f, 0.40f}, {0.62f, 0.48f}, {0.55f, 0.54f},
        {0.50f, 0.60f}, {0.56f, 0.67f}, {0.57f, 0.74f}, {0.52f, 0.80f},
        {0.50f, 0.84f}
    };
    appendLathe(m, baseProfile, 36, 2.0f, 0.6f);

    // 24-flute tapered shaft with classical entasis (y = 0.84..6.18)
    constexpr int flutes = 24;
    constexpr int radialPts = flutes * 3;
    constexpr int yRings = 12;
    const uint32_t shaftBase = static_cast<uint32_t>(m.vertices.size());
    const uint32_t stride = radialPts + 1;

    for (int iy = 0; iy <= yRings; ++iy) {
        const float ty = static_cast<float>(iy) / static_cast<float>(yRings);
        const float y = lerpf(0.84f, 6.18f, ty);
        // Subtle classical entasis bulge
        const float entasis = std::sin(ty * kPi) * 0.028f;
        const float rOuter = lerpf(0.50f, 0.41f, ty) + entasis;
        const float fluteMask = smoothstep(0.0f, 0.06f, ty) * (1.0f - smoothstep(0.94f, 1.0f, ty));
        const float fluteDepth = 0.036f * fluteMask;

        for (int ix = 0; ix <= radialPts; ++ix) {
            const float u = static_cast<float>(ix) / static_cast<float>(radialPts);
            const float ang = u * kTwoPi;
            const float fPhase = u * static_cast<float>(flutes);
            const float fLocal = fPhase - std::floor(fPhase);
            // Smooth concave semicircular flute with crisp flat arris ridge between flutes
            const float groove = std::sin(fLocal * kPi);
            const float r = rOuter - fluteDepth * (groove * groove);

            // Analytic radial derivative for sharp sunlit flute shading!
            const float drdAng = -fluteDepth * 2.0f * groove * std::cos(fLocal * kPi) * (static_cast<float>(flutes) * kPi / kTwoPi);
            const glm::vec3 pos(r * std::cos(ang), y, -r * std::sin(ang));
            const glm::vec3 tAng(-r * std::sin(ang) + drdAng * std::cos(ang), 0.0f, -r * std::cos(ang) - drdAng * std::sin(ang));
            const glm::vec3 tY(0.0f, 1.0f, 0.0f);
            glm::vec3 n = glm::normalize(glm::cross(tAng, tY));
            // Fallback guard ensure pointing outward
            if (glm::dot(glm::vec2(n.x, n.z), glm::vec2(pos.x, pos.z)) < 0.0f) n = -n;
            m.vertices.push_back({pos, n, {u * 2.0f, ty * 2.8f}, {}});
        }
    }
    for (int iy = 0; iy < yRings; ++iy) {
        for (int ix = 0; ix < radialPts; ++ix) {
            const uint32_t i0 = shaftBase + iy * stride + ix;
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + stride + 1;
            const uint32_t i3 = i0 + stride;
            m.indices.push_back(i0); m.indices.push_back(i1); m.indices.push_back(i2);
            m.indices.push_back(i0); m.indices.push_back(i2); m.indices.push_back(i3);
        }
    }

    // Capital necking, flared echinus bell, collar molding (y = 6.18..6.70)
    std::vector<glm::vec2> capProfile = {
        {0.41f, 6.18f}, {0.46f, 6.23f}, {0.43f, 6.28f}, {0.46f, 6.38f},
        {0.56f, 6.50f}, {0.65f, 6.60f}, {0.67f, 6.68f}, {0.62f, 6.72f}
    };
    appendLathe(m, capProfile, 36, 2.0f, 0.6f);

    // Molded square abacus cap (y = 6.70..7.00)
    appendBox(m, {0.0f, 6.80f, 0.0f}, {1.28f, 0.16f, 1.28f}, 0.55f);
    appendBox(m, {0.0f, 6.93f, 0.0f}, {1.40f, 0.14f, 1.40f}, 0.55f);

    computeTangentsAndBounds(m);
    return m;
}

MeshData createBrokenColumnDrumMesh() {
    MeshData m;
    m.name = "BrokenColumnDrum";
    constexpr int flutes = 24;
    constexpr int radialPts = flutes * 3;
    constexpr int yRings = 6;
    const float halfH = 0.56f;
    const uint32_t stride = radialPts + 1;

    for (int iy = 0; iy <= yRings; ++iy) {
        const float ty = static_cast<float>(iy) / static_cast<float>(yRings);
        for (int ix = 0; ix <= radialPts; ++ix) {
            const float u = static_cast<float>(ix) / static_cast<float>(radialPts);
            const float ang = u * kTwoPi;
            const float fLocal = (u * flutes) - std::floor(u * flutes);
            const float groove = std::sin(fLocal * kPi);
            const float r = 0.46f - 0.032f * (groove * groove);
            // Jagged chiseled fracture at top ring
            const float chip = (ty > 0.7f) ? (std::sin(ang * 3.0f + 0.5f) * 0.10f + std::cos(ang * 7.0f) * 0.05f) * smoothstep(0.7f, 1.0f, ty) : 0.0f;
            const float y = lerpf(-halfH, halfH, ty) + chip;
            const glm::vec3 pos(r * std::cos(ang), y, -r * std::sin(ang));
            const glm::vec3 n = glm::normalize(glm::vec3(std::cos(ang), 0.0f, -std::sin(ang)));
            m.vertices.push_back({pos, n, {u * 2.0f, ty * 0.8f}, {}});
        }
    }
    for (int iy = 0; iy < yRings; ++iy) {
        for (int ix = 0; ix < radialPts; ++ix) {
            const uint32_t i0 = iy * stride + ix;
            m.indices.push_back(i0); m.indices.push_back(i0 + 1); m.indices.push_back(i0 + stride + 1);
            m.indices.push_back(i0); m.indices.push_back(i0 + stride + 1); m.indices.push_back(i0 + stride);
        }
    }
    // Bottom flat cap
    appendCapDisc(m, -halfH, 0.46f, 24, false, 0.8f);
    // Top fractured cap matching ring vertices
    const uint32_t topCenterIdx = static_cast<uint32_t>(m.vertices.size());
    m.vertices.push_back({{0.0f, halfH + 0.03f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.5f, 0.5f}, {}});
    for (int ix = 0; ix <= radialPts; ++ix) {
        const auto& src = m.vertices[yRings * stride + ix];
        m.vertices.push_back({src.pos, {0.0f, 1.0f, 0.0f}, {0.5f + src.pos.x, 0.5f + src.pos.z}, {}});
    }
    for (int ix = 0; ix < radialPts; ++ix) {
        m.indices.push_back(topCenterIdx);
        m.indices.push_back(topCenterIdx + 1 + ix);
        m.indices.push_back(topCenterIdx + 2 + ix);
    }
    computeTangentsAndBounds(m);
    return m;
}

MeshData createEntablatureBeamMesh() {
    MeshData m;
    m.name = "EntablatureBeam";
    // Length 4.60m (X) uniform across all layers so adjacent colonnade bays join flush with zero Z-fighting!
    appendBox(m, {0.0f, 0.20f, 0.0f}, {4.60f, 0.40f, 1.16f}, 0.45f); // Architrave lower fascia
    appendBox(m, {0.0f, 0.44f, 0.0f}, {4.60f, 0.08f, 1.26f}, 0.45f); // Taenia fillet
    appendBox(m, {0.0f, 0.72f, 0.0f}, {4.60f, 0.48f, 1.12f}, 0.45f); // Frieze band
    appendBox(m, {0.0f, 1.01f, 0.0f}, {4.60f, 0.12f, 1.38f}, 0.45f); // Cornice bed
    appendBox(m, {0.0f, 1.12f, 0.0f}, {4.60f, 0.12f, 1.50f}, 0.45f); // Overhanging cornice crown
    // Subtle carved triglyph ribs along both sides of frieze
    for (int i = -2; i <= 2; ++i) {
        appendBox(m, {static_cast<float>(i) * 0.90f, 0.72f, 0.59f}, {0.26f, 0.46f, 0.07f}, 0.6f);
        appendBox(m, {static_cast<float>(i) * 0.90f, 0.72f, -0.59f}, {0.26f, 0.46f, 0.07f}, 0.6f);
    }
    computeTangentsAndBounds(m);
    return m;
}

MeshData createTemplePedimentMesh() {
    MeshData m;
    m.name = "TemplePediment";
    // Triangular classical pediment width 14.0m (X), height 2.55m (Y, base 0), depth 1.36m (Z)
    const float hw = 7.0f;
    const float h = 2.55f;
    const float hd = 0.62f;

    auto addTri = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec2 ua, glm::vec2 ub, glm::vec2 uc) {
        const glm::vec3 n = glm::normalize(glm::cross(b - a, c - a));
        const uint32_t base = static_cast<uint32_t>(m.vertices.size());
        m.vertices.push_back({a, n, ua, {}});
        m.vertices.push_back({b, n, ub, {}});
        m.vertices.push_back({c, n, uc, {}});
        m.indices.push_back(base + 0); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
    };
    auto addQuad = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d, float us, float vs) {
        const glm::vec3 n = glm::normalize(glm::cross(b - a, c - a));
        const uint32_t base = static_cast<uint32_t>(m.vertices.size());
        m.vertices.push_back({a, n, {0.0f, 0.0f}, {}});
        m.vertices.push_back({b, n, {us,   0.0f}, {}});
        m.vertices.push_back({c, n, {us,   vs},   {}});
        m.vertices.push_back({d, n, {0.0f, vs},   {}});
        m.indices.push_back(base + 0); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
        m.indices.push_back(base + 0); m.indices.push_back(base + 2); m.indices.push_back(base + 3);
    };

    // Tympanum core prism
    addTri({-hw, 0,  hd}, { hw, 0,  hd}, {0, h,  hd}, {0, 0}, {3.5f, 0}, {1.75f, 1.3f});
    addTri({ hw, 0, -hd}, {-hw, 0, -hd}, {0, h, -hd}, {0, 0}, {3.5f, 0}, {1.75f, 1.3f});
    // Underside
    addQuad({-hw, 0, -hd}, {hw, 0, -hd}, {hw, 0, hd}, {-hw, 0, hd}, 4.0f, 0.6f);
    // Raking cornice overhanging slopes
    const float hdR = 0.86f;
    const float hwR = 7.45f;
    const float hR = 2.86f;
    addQuad({-hwR, -0.05f,  hdR}, {0.0f, hR,  hdR}, {0.0f, hR, -hdR}, {-hwR, -0.05f, -hdR}, 3.5f, 0.8f);
    addQuad({ 0.0f, hR,  hdR}, {hwR, -0.05f,  hdR}, {hwR, -0.05f, -hdR}, {0.0f, hR, -hdR}, 3.5f, 0.8f);
    // Thick raking gable edges (front + back fascia strips)
    addQuad({-hwR, -0.05f,  hdR}, {-hw, 0.0f,  hdR}, {0.0f, h,  hdR}, {0.0f, hR,  hdR}, 3.5f, 0.2f);
    addQuad({ hw, 0.0f,  hdR}, {hwR, -0.05f,  hdR}, {0.0f, hR,  hdR}, {0.0f, h,  hdR}, 3.5f, 0.2f);
    addQuad({-hw, 0.0f, -hdR}, {-hwR, -0.05f, -hdR}, {0.0f, hR, -hdR}, {0.0f, h, -hdR}, 3.5f, 0.2f);
    addQuad({hwR, -0.05f, -hdR}, {hw, 0.0f, -hdR}, {0.0f, h, -hdR}, {0.0f, hR, -hdR}, 3.5f, 0.2f);
    // Base horizontal cornice shelf
    appendBox(m, {0.0f, 0.08f, 0.0f}, {14.5f, 0.22f, 1.62f}, 0.45f);
    // Sculpted apex acroterion plinth
    appendBox(m, {0.0f, hR + 0.14f, 0.0f}, {0.82f, 0.34f, 0.92f}, 0.7f);

    computeTangentsAndBounds(m);
    return m;
}

MeshData createStoneArchwayMesh() {
    MeshData m;
    m.name = "StoneArchway";
    // Opening width 3.6m (x in [-1.8, 1.8]), piers 1.0m wide, arch springing at y = 3.2m, keystone top ~5.6m
    appendBox(m, {-2.3f, 0.16f, 0.0f}, {1.26f, 0.32f, 1.32f}, 0.5f);
    appendBox(m, { 2.3f, 0.16f, 0.0f}, {1.26f, 0.32f, 1.32f}, 0.5f);
    appendBox(m, {-2.3f, 1.72f, 0.0f}, {1.00f, 2.84f, 1.08f}, 0.5f);
    appendBox(m, { 2.3f, 1.72f, 0.0f}, {1.00f, 2.84f, 1.08f}, 0.5f);
    appendBox(m, {-2.3f, 3.20f, 0.0f}, {1.22f, 0.18f, 1.28f}, 0.5f);
    appendBox(m, { 2.3f, 3.20f, 0.0f}, {1.22f, 0.18f, 1.28f}, 0.5f);

    // Voussoir arch ring segments (semicircle from angle 0 to Pi)
    constexpr int segs = 16;
    const float rIn = 1.80f;
    const float rOut = 2.65f;
    const float cy = 3.20f;
    const float hd = 0.54f;
    for (int i = 0; i < segs; ++i) {
        const float a0 = (static_cast<float>(i) / segs) * kPi;
        const float a1 = (static_cast<float>(i + 1) / segs) * kPi;
        const float am = 0.5f * (a0 + a1);
        const float extraOut = (i == segs / 2 - 1 || i == segs / 2) ? 0.14f : 0.0f; // raised keystone
        const float rO = rOut + extraOut;

        const glm::vec3 p0i(rIn * std::cos(a0), cy + rIn * std::sin(a0),  hd);
        const glm::vec3 p1i(rIn * std::cos(a1), cy + rIn * std::sin(a1),  hd);
        const glm::vec3 p1o(rO * std::cos(a1),  cy + rO * std::sin(a1),   hd);
        const glm::vec3 p0o(rO * std::cos(a0),  cy + rO * std::sin(a0),   hd);

        const glm::vec3 q0i(rIn * std::cos(a0), cy + rIn * std::sin(a0), -hd);
        const glm::vec3 q1i(rIn * std::cos(a1), cy + rIn * std::sin(a1), -hd);
        const glm::vec3 q1o(rO * std::cos(a1),  cy + rO * std::sin(a1),  -hd);
        const glm::vec3 q0o(rO * std::cos(a0),  cy + rO * std::sin(a0),  -hd);

        auto quad = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d) {
            const glm::vec3 n = glm::normalize(glm::cross(b - a, c - a));
            const uint32_t base = static_cast<uint32_t>(m.vertices.size());
            m.vertices.push_back({a, n, {0.0f, 0.0f}, {}});
            m.vertices.push_back({b, n, {0.5f, 0.0f}, {}});
            m.vertices.push_back({c, n, {0.5f, 0.5f}, {}});
            m.vertices.push_back({d, n, {0.0f, 0.5f}, {}});
            m.indices.push_back(base + 0); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
            m.indices.push_back(base + 0); m.indices.push_back(base + 2); m.indices.push_back(base + 3);
        };
        quad(p0i, p0o, p1o, p1i); // front
        quad(q1i, q1o, q0o, q0i); // back
        quad(q0i, p0i, p1i, q1i); // intrados inner curve
        quad(p0o, q0o, q1o, p1o); // extrados outer curve
        (void)am;
    }

    computeTangentsAndBounds(m);
    return m;
}

MeshData createBalustradeWallMesh() {
    MeshData m;
    m.name = "BalustradeWall";
    // Length 4.0m (X), height 1.05m (Y, base 0), depth 0.56m (Z)
    appendBox(m, {0.0f, 0.14f, 0.0f}, {4.0f, 0.28f, 0.62f}, 0.55f);
    appendBox(m, {0.0f, 0.56f, 0.0f}, {3.92f, 0.56f, 0.42f}, 0.55f);
    appendBox(m, {0.0f, 0.94f, 0.0f}, {4.04f, 0.22f, 0.66f}, 0.55f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createStonePillarPostMesh() {
    MeshData m;
    m.name = "StonePillarPost";
    appendBox(m, {0.0f, 0.16f, 0.0f}, {0.92f, 0.32f, 0.92f}, 0.6f);
    appendBox(m, {0.0f, 0.68f, 0.0f}, {0.72f, 0.72f, 0.72f}, 0.6f);
    appendBox(m, {0.0f, 1.14f, 0.0f}, {0.94f, 0.20f, 0.94f}, 0.6f);
    appendBox(m, {0.0f, 1.30f, 0.0f}, {0.66f, 0.12f, 0.66f}, 0.6f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createBronzeBrazierMesh() {
    MeshData m;
    m.name = "BronzeBrazier";
    // Circular stepped foot ring
    std::vector<glm::vec2> foot = {
        {0.46f, 0.0f}, {0.48f, 0.07f}, {0.38f, 0.12f}, {0.26f, 0.12f}, {0.24f, 0.0f}
    };
    appendLathe(m, foot, 24, 1.5f, 0.8f);

    // 3 curved tripod legs rising from foot ring to bowl collar
    for (int leg = 0; leg < 3; ++leg) {
        const float ang = static_cast<float>(leg) * (kTwoPi / 3.0f);
        const float ca = std::cos(ang), sa = std::sin(ang);
        const glm::vec3 radial(ca, 0.0f, sa);
        const glm::vec3 tangent(-sa, 0.0f, ca);
        constexpr int segs = 7;
        for (int s = 0; s < segs; ++s) {
            const float t0 = static_cast<float>(s) / segs;
            const float t1 = static_cast<float>(s + 1) / segs;
            const float r0 = lerpf(0.42f, 0.48f, t0) - 0.13f * std::sin(t0 * kPi);
            const float r1 = lerpf(0.42f, 0.48f, t1) - 0.13f * std::sin(t1 * kPi);
            const float y0 = lerpf(0.08f, 1.08f, t0);
            const float y1 = lerpf(0.08f, 1.08f, t1);
            const glm::vec3 p = radial * ((r0 + r1) * 0.5f) + glm::vec3(0.0f, (y0 + y1) * 0.5f, 0.0f);
            const float segH = (y1 - y0) + 0.03f;
            // Simple angled leg segment box
            appendBox(m, p, {0.09f, segH, 0.09f}, 1.0f);
            (void)tangent;
        }
    }

    // Center support ring + ornate lathed bronze bowl (y = 0.96..1.42)
    std::vector<glm::vec2> bowl = {
        {0.05f, 0.94f}, {0.22f, 0.98f}, {0.42f, 1.10f}, {0.52f, 1.24f},
        {0.58f, 1.38f}, {0.63f, 1.43f}, {0.54f, 1.44f}, {0.49f, 1.35f},
        {0.40f, 1.22f}, {0.05f, 1.18f}
    };
    appendLathe(m, bowl, 32, 2.0f, 0.9f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createBrazierCoalsMesh() {
    MeshData m;
    m.name = "BrazierCoals";
    // Sculpted glowing coal mound sitting inside brazier bowl
    std::vector<glm::vec2> mound = {
        {0.45f, 0.0f}, {0.39f, 0.09f}, {0.28f, 0.16f}, {0.14f, 0.21f}, {0.005f, 0.23f}
    };
    appendLathe(m, mound, 24, 1.5f, 1.5f);
    // Slight organic lump displacement
    for (auto& v : m.vertices) {
        if (v.pos.y > 0.02f) {
            v.pos.y += (fbm3D(v.pos * 7.5f, 3, 2111u) - 0.5f) * 0.08f;
        }
    }
    recomputeFlatOrSmoothNormals(m);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createAltarPedestalMesh() {
    MeshData m;
    m.name = "AltarPedestal";
    // Octagonal classical stepped marble pedestal (base at y = 0, top at y = 1.55)
    std::vector<glm::vec2> profile = {
        {1.32f, 0.00f}, {1.32f, 0.18f}, {1.12f, 0.22f}, {1.06f, 0.36f},
        {0.82f, 0.44f}, {0.72f, 0.52f}, {0.68f, 1.16f}, {0.78f, 1.24f},
        {0.98f, 1.36f}, {1.02f, 1.52f}, {0.92f, 1.55f}, {0.02f, 1.55f}
    };
    appendLathe(m, profile, 8, 2.0f, 0.6f, false);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createAstrolabeRingMesh() {
    MeshData m;
    m.name = "AstrolabeRing";
    // Unit-radius beveled bronze armillary ring with degree ticks (radius = 1.0, thickness = 0.07)
    constexpr int majSegs = 64;
    constexpr int minSegs = 12;
    const float R = 1.0f;
    const float r = 0.055f;
    const uint32_t stride = minSegs + 1;

    for (int i = 0; i <= majSegs; ++i) {
        const float u = static_cast<float>(i) / majSegs;
        const float phi = u * kTwoPi;
        const float cp = std::cos(phi), sp = std::sin(phi);
        const bool tick = (i % 8 == 0);
        const float localR = tick ? r * 1.35f : r;
        const glm::vec3 center(R * cp, 0.0f, -R * sp);
        for (int j = 0; j <= minSegs; ++j) {
            const float v = static_cast<float>(j) / minSegs;
            const float theta = v * kTwoPi;
            const float ct = std::cos(theta), st = std::sin(theta);
            // Flatten slightly radially for refined machined armillary band
            const float radialOff = localR * 0.72f * ct;
            const float vertOff = localR * 1.35f * st;
            const glm::vec3 pos = center + glm::vec3(radialOff * cp, vertOff, -radialOff * sp);
            const glm::vec3 n = glm::normalize(glm::vec3(ct * cp, st, -ct * sp));
            m.vertices.push_back({pos, n, {u * 4.0f, v}, {}});
        }
    }
    for (int i = 0; i < majSegs; ++i) {
        for (int j = 0; j < minSegs; ++j) {
            const uint32_t i0 = i * stride + j;
            m.indices.push_back(i0); m.indices.push_back(i0 + stride); m.indices.push_back(i0 + stride + 1);
            m.indices.push_back(i0); m.indices.push_back(i0 + stride + 1); m.indices.push_back(i0 + 1);
        }
    }
    computeTangentsAndBounds(m);
    return m;
}

MeshData createUVSphereMesh(const std::string& name, float radius, int slices, int stacks, float uvScale = 1.0f) {
    MeshData m;
    m.name = name;
    const uint32_t stride = slices + 1;
    for (int iy = 0; iy <= stacks; ++iy) {
        const float v = static_cast<float>(iy) / stacks;
        const float phi = v * kPi;
        const float sp = std::sin(phi), cp = std::cos(phi);
        for (int ix = 0; ix <= slices; ++ix) {
            const float u = static_cast<float>(ix) / slices;
            const float theta = u * kTwoPi;
            const float ct = std::cos(theta), st = std::sin(theta);
            const glm::vec3 n(sp * ct, cp, -sp * st);
            m.vertices.push_back({n * radius, n, {u * uvScale, v * uvScale}, {}});
        }
    }
    for (int iy = 0; iy < stacks; ++iy) {
        for (int ix = 0; ix < slices; ++ix) {
            const uint32_t i0 = iy * stride + ix;
            m.indices.push_back(i0); m.indices.push_back(i0 + stride); m.indices.push_back(i0 + stride + 1);
            m.indices.push_back(i0); m.indices.push_back(i0 + stride + 1); m.indices.push_back(i0 + 1);
        }
    }
    computeTangentsAndBounds(m);
    return m;
}

MeshData createSunRelicCoreMesh() {
    MeshData m = createUVSphereMesh("SunRelicCore", 0.34f, 32, 20, 1.0f);
    // Add 12 radiant tapered solar spike rays in the equatorial plane + 2 axial poles
    auto appendRay = [&](const glm::vec3& dir, float len, float baseW) {
        const glm::vec3 d = glm::normalize(dir);
        const glm::vec3 up = std::abs(d.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 s = glm::normalize(glm::cross(up, d)) * baseW;
        const glm::vec3 t = glm::normalize(glm::cross(d, s)) * (baseW * 0.65f);
        const glm::vec3 b0 = d * 0.24f;
        const glm::vec3 tip = d * len;
        const glm::vec3 ring[4] = {b0 + s, b0 + t, b0 - s, b0 - t};
        for (int i = 0; i < 4; ++i) {
            const glm::vec3 a = ring[i];
            const glm::vec3 b = ring[(i + 1) % 4];
            const glm::vec3 n = glm::normalize(glm::cross(b - a, tip - a));
            const uint32_t idx = static_cast<uint32_t>(m.vertices.size());
            m.vertices.push_back({a, n, {0.0f, 0.0f}, {}});
            m.vertices.push_back({b, n, {1.0f, 0.0f}, {}});
            m.vertices.push_back({tip, n, {0.5f, 1.0f}, {}});
            m.indices.push_back(idx + 0); m.indices.push_back(idx + 1); m.indices.push_back(idx + 2);
        }
    };
    for (int i = 0; i < 12; ++i) {
        const float ang = static_cast<float>(i) / 12.0f * kTwoPi;
        const float rayLen = (i % 2 == 0) ? 0.92f : 0.68f;
        const float w = (i % 2 == 0) ? 0.11f : 0.075f;
        appendRay({std::cos(ang), 0.0f, std::sin(ang)}, rayLen, w);
    }
    appendRay({0.0f, 1.0f, 0.0f}, 0.72f, 0.09f);
    appendRay({0.0f, -1.0f, 0.0f}, 0.72f, 0.09f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createWeatheredBoulderMesh() {
    MeshData m = createUVSphereMesh("WeatheredBoulder", 0.72f, 24, 16, 1.4f);
    for (auto& v : m.vertices) {
        const float n = fbm3D(v.pos * 1.9f + glm::vec3(3.1f, 1.7f, 5.2f), 4, 3001u);
        const float facet = fbm3D(v.pos * 4.2f, 2, 3079u);
        float scale = 0.72f + 0.56f * n + 0.14f * (facet - 0.5f);
        v.pos *= scale;
        // Flatten underside gently so boulder nests stably in ground
        if (v.pos.y < -0.22f) {
            v.pos.y = lerpf(v.pos.y, -0.22f, 0.68f);
        }
        v.pos.y *= 0.80f;
        v.pos.y += 0.24f; // Base sits near y = 0
    }
    recomputeFlatOrSmoothNormals(m);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createMarbleUrnMesh() {
    MeshData m;
    m.name = "MarbleUrn";
    std::vector<glm::vec2> profile = {
        {0.30f, 0.00f}, {0.32f, 0.06f}, {0.22f, 0.12f}, {0.14f, 0.22f},
        {0.18f, 0.34f}, {0.36f, 0.56f}, {0.42f, 0.78f}, {0.34f, 0.96f},
        {0.20f, 1.08f}, {0.24f, 1.22f}, {0.31f, 1.28f}, {0.25f, 1.31f},
        {0.16f, 1.22f}, {0.15f, 1.08f}
    };
    appendLathe(m, profile, 28, 2.0f, 0.9f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createWaterPlaneMesh() {
    MeshData m;
    m.name = "WaterPoolPlane";
    constexpr int segs = 32;
    const float sizeX = 8.8f;
    const float sizeZ = 9.8f;
    const uint32_t stride = segs + 1;
    for (int iz = 0; iz <= segs; ++iz) {
        const float v = static_cast<float>(iz) / segs;
        const float z = lerpf(-sizeZ * 0.5f, sizeZ * 0.5f, v);
        for (int ix = 0; ix <= segs; ++ix) {
            const float u = static_cast<float>(ix) / segs;
            const float x = lerpf(-sizeX * 0.5f, sizeX * 0.5f, u);
            m.vertices.push_back({{x, 0.0f, z}, {0.0f, 1.0f, 0.0f}, {u, v}, {1.0f, 0.0f, 0.0f, 1.0f}});
        }
    }
    for (int iz = 0; iz < segs; ++iz) {
        for (int ix = 0; ix < segs; ++ix) {
            const uint32_t i0 = iz * stride + ix;
            // CCW viewed from +Y looking down: (0,0)->(0,1)->(1,1)
            m.indices.push_back(i0); m.indices.push_back(i0 + stride); m.indices.push_back(i0 + stride + 1);
            m.indices.push_back(i0); m.indices.push_back(i0 + stride + 1); m.indices.push_back(i0 + 1);
        }
    }
    m.computeBounds();
    return m;
}

MeshData createCourtyardDeckMesh() {
    MeshData m;
    m.name = "CourtyardDeck";
    // Courtyard spans x in [-15, 15], z in [-14, 15], top at y = 0.0, thickness 0.85m
    // Recessed rectangular pool opening: x in [-4.4, 4.4], z in [-1.2, 8.6]
    const float yCenter = -0.425f;
    const float h = 0.85f;
    // North deck strip (z in [-14, -1.2])
    appendBox(m, {0.0f, yCenter, -7.6f}, {30.0f, h, 12.8f}, 0.28f);
    // South deck strip (z in [8.6, 15.0])
    appendBox(m, {0.0f, yCenter, 11.8f}, {30.0f, h, 6.4f}, 0.28f);
    // West deck strip alongside pool (x in [-15, -4.4], z in [-1.2, 8.6])
    appendBox(m, {-9.7f, yCenter, 3.7f}, {10.6f, h, 9.8f}, 0.28f);
    // East deck strip alongside pool (x in [4.4, 15], z in [-1.2, 8.6])
    appendBox(m, { 9.7f, yCenter, 3.7f}, {10.6f, h, 9.8f}, 0.28f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createPoolRimCurbMesh() {
    MeshData m;
    m.name = "PoolRimCurb";
    // Carved low marble coping curb ringing pool opening [-4.4,4.4] x [-1.2,8.6]
    appendBox(m, { 0.0f, 0.08f, -1.42f}, {9.76f, 0.16f, 0.44f}, 0.5f);
    appendBox(m, { 0.0f, 0.08f,  8.82f}, {9.76f, 0.16f, 0.44f}, 0.5f);
    appendBox(m, {-4.62f, 0.08f, 3.70f}, {0.44f, 0.16f, 9.80f}, 0.5f);
    appendBox(m, { 4.62f, 0.08f, 3.70f}, {0.44f, 0.16f, 9.80f}, 0.5f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createPoolBedMesh() {
    MeshData m;
    m.name = "PoolBed";
    // Sunken mosaic pool floor at y = -0.82 (pool water sits at y = -0.18 -> 0.64m clear turquoise depth!)
    appendBox(m, {0.0f, -0.92f, 3.70f}, {9.2f, 0.20f, 10.2f}, 0.35f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createOuterTerrainMesh() {
    MeshData m;
    m.name = "OuterTerrain";
    constexpr int grid = 64;
    const float extent = 95.0f;
    const uint32_t stride = grid + 1;
    for (int iz = 0; iz <= grid; ++iz) {
        const float v = static_cast<float>(iz) / grid;
        const float z = lerpf(-extent, extent, v);
        for (int ix = 0; ix <= grid; ++ix) {
            const float u = static_cast<float>(ix) / grid;
            const float x = lerpf(-extent, extent, u);
            const float dist = std::sqrt(x * x + z * z);
            // Flat sunken pad beneath courtyard (y = -0.95), softly rising Mediterranean sanctuary ridges outside radius 22m
            const float hillMask = smoothstep(20.0f, 68.0f, dist);
            const float noise = fbm3D({x * 0.032f, 0.0f, z * 0.032f}, 4, 4111u);
            const float ridge = std::pow(noise, 1.35f) * 22.0f;
            const float y = lerpf(-1.05f, ridge - 1.5f, hillMask);
            m.vertices.push_back({{x, y, z}, {0.0f, 1.0f, 0.0f}, {u * 10.5f, v * 10.5f}, {}});
        }
    }
    for (int iz = 0; iz < grid; ++iz) {
        for (int ix = 0; ix < grid; ++ix) {
            const uint32_t i0 = iz * stride + ix;
            m.indices.push_back(i0); m.indices.push_back(i0 + stride); m.indices.push_back(i0 + stride + 1);
            m.indices.push_back(i0); m.indices.push_back(i0 + stride + 1); m.indices.push_back(i0 + 1);
        }
    }
    recomputeFlatOrSmoothNormals(m);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createWoodenCrateMesh() {
    MeshData m;
    m.name = "WoodenCrate";
    // 0.90m x 0.90m x 0.90m framed plank crate centered at y = 0
    appendBox(m, {0.0f, 0.0f, 0.0f}, {0.82f, 0.82f, 0.82f}, 1.0f);
    // Corner and edge frame rails for sharp light-catching bevels
    const float o = 0.405f;
    const float r = 0.09f;
    // 4 vertical corner posts
    appendBox(m, { o, 0.0f,  o}, {r, 0.90f, r}, 1.0f);
    appendBox(m, {-o, 0.0f,  o}, {r, 0.90f, r}, 1.0f);
    appendBox(m, { o, 0.0f, -o}, {r, 0.90f, r}, 1.0f);
    appendBox(m, {-o, 0.0f, -o}, {r, 0.90f, r}, 1.0f);
    // Top & bottom X/Z rim rails
    for (float s : {-o, o}) {
        appendBox(m, {0.0f, s,  o}, {0.90f, r, r}, 1.0f);
        appendBox(m, {0.0f, s, -o}, {0.90f, r, r}, 1.0f);
        appendBox(m, { o, s, 0.0f}, {r, r, 0.90f}, 1.0f);
        appendBox(m, {-o, s, 0.0f}, {r, r, 0.90f}, 1.0f);
    }
    computeTangentsAndBounds(m);
    return m;
}

MeshData createCarvedStoneBlockMesh() {
    MeshData m;
    m.name = "CarvedStoneBlock";
    appendChamferedBox(m, {0.0f, 0.0f, 0.0f}, {1.0f, 0.65f, 0.65f}, 0.045f, 0.8f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createStylobateMesh(const std::string& name, const glm::vec3& size, float uvPerMeter = 0.38f) {
    MeshData m;
    m.name = name;
    appendBox(m, {0.0f, 0.0f, 0.0f}, size, uvPerMeter);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createCubeMesh() {
    MeshData m;
    m.name = "Cube";
    appendBox(m, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, 1.0f);
    computeTangentsAndBounds(m);
    return m;
}

MeshData createDustMoteQuadMesh() {
    MeshData m;
    m.name = "DustMoteQuad";
    m.vertices = {
        {{-0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
        {{ 0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
        {{ 0.5f,  0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
        {{-0.5f,  0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
    };
    m.indices = {0, 1, 2, 0, 2, 3};
    m.computeBounds();
    return m;
}

// Helper to spawn a mesh entity cleanly with handles + names resolved
EntityId spawnMesh(
    Registry& reg,
    const AssetLibrary& assets,
    const std::string& name,
    const std::string& meshName,
    const std::string& matName,
    const glm::vec3& pos,
    const glm::vec3& rotDeg = glm::vec3(0.0f),
    const glm::vec3& scale = glm::vec3(1.0f),
    bool castShadows = true,
    const glm::vec4& tint = glm::vec4(1.0f)) {
    const EntityId id = reg.createEntity(name);
    auto& t = reg.add<TransformComponent>(id);
    t.position = pos;
    t.setEulerDegrees(rotDeg);
    t.scale = scale;
    t.dirty = true;

    auto& mr = reg.add<MeshRendererComponent>(id);
    mr.meshName = meshName;
    if (const int32_t idx = assets.findMeshIndex(meshName); idx >= 0) {
        mr.meshHandle = static_cast<MeshHandle>(idx + 1);
    }
    mr.materialName = matName;
    if (const int32_t idx = assets.findMaterialIndex(matName); idx >= 0) {
        mr.materialHandle = static_cast<MaterialHandle>(idx + 1);
    }
    mr.castShadows = castShadows;
    mr.visible = true;
    mr.albedoTint = tint;
    return id;
}

void addStaticBoxCollider(Registry& reg, EntityId id, const glm::vec3& halfExtents, const glm::vec3& offset = glm::vec3(0.0f)) {
    auto& rb = reg.add<RigidBodyComponent>(id);
    rb.type = RigidBodyType::Static;
    rb.friction = 0.65f;
    rb.restitution = 0.1f;

    auto& col = reg.add<ColliderComponent>(id);
    col.type = ColliderType::Box;
    col.halfExtents = halfExtents;
    col.offset = offset;
}

void generateCaliforniaAsphaltTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo = makeTextureRGBA8("CaliforniaAsphalt_Albedo", W, H, true);
    auto normal = makeTextureRGBA8("CaliforniaAsphalt_Normal", W, H, false);
    auto orm    = makeTextureRGBA8("CaliforniaAsphalt_ORM", W, H, false);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float macro = tileableFbm(u, v, 4, 4, 7101u);
            const float med   = tileableFbm(u, v, 16, 3, 7213u);
            const float fine  = hash2f(static_cast<int>(x), static_cast<int>(y), 7331u);
            const float speck = hash2f(static_cast<int>(x / 2), static_cast<int>(y / 2), 7417u);

            const float t1 = std::exp(-std::pow((u - 0.27f) / 0.11f, 2.0f));
            const float t2 = std::exp(-std::pow((u - 0.73f) / 0.11f, 2.0f));
            const float track = saturate(t1 + t2) * (0.72f + 0.28f * macro);

            // Organic rain puddles for mirror-sharp Hardware RT neon/sunset reflections!
            const float puddle = smoothstep(0.57f, 0.69f, tileableFbm(u, v, 3, 4, 7907u)) * (1.0f - smoothstep(0.75f, 0.95f, track));
            const float dampRim = smoothstep(0.46f, 0.60f, tileableFbm(u, v, 3, 4, 7907u));

            float wf1 = 0.0f, wEdge = 0.0f;
            tileableWorley(u + (macro - 0.5f) * 0.08f, v + (med - 0.5f) * 0.08f, 6, 7507u, wf1, wEdge);
            const float crack = (1.0f - smoothstep(0.0f, 0.020f, wEdge)) * smoothstep(0.44f, 0.74f, macro);

            float base = 0.185f + (macro - 0.5f) * 0.044f + (med - 0.5f) * 0.028f;
            const float quartz = smoothstep(0.87f, 0.98f, fine) * 0.075f;
            const float basalt = smoothstep(0.83f, 0.97f, 1.0f - speck) * -0.040f;
            base += quartz + basalt;
            base *= (1.0f - track * 0.18f);
            base = lerpf(base, 0.048f, crack * 0.85f);

            const float dust = smoothstep(0.62f, 0.90f, tileableFbm(u, v, 6, 3, 7603u)) * (1.0f - track * 0.65f) * (1.0f - dampRim);
            glm::vec3 col = glm::vec3(base * 0.97f, base * 0.99f, base * 1.04f)
                          + glm::vec3(0.028f, 0.024f, 0.018f) * dust;
            col *= lerpf(1.0f, 0.68f, dampRim);
            col *= lerpf(1.0f, 0.44f, puddle);

            float h = 0.5f + (med - 0.5f) * 0.08f + (fine - 0.5f) * 0.04f - crack * 0.18f - track * 0.03f;
            h = lerpf(h, 0.5f, puddle * 0.96f);
            height[static_cast<size_t>(y) * W + x] = h;

            float rough = 0.82f - track * 0.24f - quartz * 0.8f + dust * 0.06f - dampRim * 0.26f;
            rough = lerpf(rough, 0.36f, crack * 0.8f);
            rough = lerpf(rough, 0.045f, puddle);
            const float ao = saturate(0.92f + (med - 0.5f) * 0.14f - crack * 0.38f + puddle * 0.08f);

            const size_t idx = (static_cast<size_t>(y) * W + x) * 4u;
            albedo.pixels[idx + 0] = toU8(col.r);
            albedo.pixels[idx + 1] = toU8(col.g);
            albedo.pixels[idx + 2] = toU8(col.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(std::clamp(rough, 0.04f, 0.86f));
            orm.pixels[idx + 2] = 0;
            orm.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 0.48f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
}

void generateGlassSkyscraperTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 1024;
    constexpr uint32_t H = 1024;
    auto albedo   = makeTextureRGBA8("GlassSkyscraper_Albedo", W, H, true);
    auto normal   = makeTextureRGBA8("GlassSkyscraper_Normal", W, H, false);
    auto orm      = makeTextureRGBA8("GlassSkyscraper_ORM", W, H, false);
    auto emissive = makeTextureRGBA8("GlassSkyscraper_Emissive", W, H, true);
    std::vector<float> height(static_cast<size_t>(W) * H, 0.0f);

    constexpr int cols = 6;
    constexpr int rows = 12;
    for (uint32_t y = 0; y < H; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(H);
        const float rf = v * static_cast<float>(rows);
        const int row = static_cast<int>(std::floor(rf)) % rows;
        const float rv = rf - std::floor(rf);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W);
            const float cf = u * static_cast<float>(cols);
            const int col = static_cast<int>(std::floor(cf)) % cols;
            const float cu = cf - std::floor(cf);

            const bool isMullionV = (cu < 0.048f || cu > 0.952f);
            const bool isSpandrel = (rv < 0.145f || rv > 0.945f);
            const bool isTransom  = (rv > 0.50f && rv < 0.532f);
            const bool isFrame = isMullionV || isSpandrel || isTransom;

            const float cellRnd = hash2f(col, row, 8819u);
            const float cellRnd2 = hash2f(col + 13, row + 7, 8893u);
            const float brush = tileableValueNoise(u * 4.0f, v * 0.5f, 16, 8923u);

            glm::vec3 colRgb(0.06f, 0.11f, 0.17f);
            glm::vec3 emRgb(0.0f);
            float rough = 0.05f;
            float met = 0.94f;
            float ao = 0.98f;
            float h = 0.25f;

            if (isFrame) {
                const float metalShade = 0.12f + brush * 0.05f + (isSpandrel ? -0.015f : 0.03f);
                colRgb = glm::vec3(metalShade * 0.92f, metalShade * 0.96f, metalShade * 1.05f);
                rough = isSpandrel ? 0.36f : 0.28f;
                met = 0.88f;
                ao = (isMullionV && isSpandrel) ? 0.82f : 0.94f;
                h = isSpandrel ? 0.84f : 0.96f;
            } else {
                const float blindLine = smoothstep(0.68f, 0.74f, rv) * ((cellRnd2 > 0.58f) ? 0.20f : 0.0f);
                const float skyGrad = 0.76f + 0.36f * rv;
                colRgb = glm::vec3(0.045f, 0.105f, 0.165f) * skyGrad + glm::vec3(0.032f, 0.052f, 0.078f) * cellRnd + glm::vec3(blindLine * 0.38f);
                rough = 0.042f + 0.032f * cellRnd2 + blindLine * 0.22f;
                met = 0.94f;
                const float edgeDist = std::min({cu - 0.048f, 0.952f - cu, rv - 0.145f, 0.945f - rv});
                ao = 0.76f + 0.24f * smoothstep(0.0f, 0.07f, edgeDist);
                h = 0.22f;

                // Luxury Miami sunset/evening lit interior penthouse & office suites
                if (cellRnd > 0.54f && blindLine < 0.05f) {
                    const float falloff = smoothstep(0.145f, 0.30f, rv) * (1.0f - smoothstep(0.84f, 0.945f, rv));
                    const float interiorBand = 0.74f + 0.26f * std::sin(rv * 20.0f + cellRnd2 * 6.0f);
                    const float lum = (0.36f + 0.64f * ((cellRnd - 0.54f) / 0.46f)) * falloff * interiorBand;
                    if (cellRnd2 > 0.80f) {
                        emRgb = glm::vec3(0.24f, 0.88f, 1.00f) * lum * 0.88f;
                    } else if (cellRnd2 > 0.58f) {
                        emRgb = glm::vec3(1.00f, 0.72f, 0.56f) * lum * 0.96f;
                    } else if (cellRnd2 > 0.26f) {
                        emRgb = glm::vec3(1.00f, 0.86f, 0.58f) * lum * 0.98f;
                    } else {
                        emRgb = glm::vec3(0.82f, 0.91f, 1.00f) * lum * 0.78f;
                    }
                }
            }

            height[static_cast<size_t>(y) * W + x] = h;
            const size_t idx = (static_cast<size_t>(y) * W + x) * 4u;
            albedo.pixels[idx + 0] = toU8(colRgb.r);
            albedo.pixels[idx + 1] = toU8(colRgb.g);
            albedo.pixels[idx + 2] = toU8(colRgb.b);
            albedo.pixels[idx + 3] = 255;

            orm.pixels[idx + 0] = toU8(ao);
            orm.pixels[idx + 1] = toU8(std::clamp(rough, 0.04f, 0.95f));
            orm.pixels[idx + 2] = toU8(met);
            orm.pixels[idx + 3] = 255;

            emissive.pixels[idx + 0] = toU8(emRgb.r);
            emissive.pixels[idx + 1] = toU8(emRgb.g);
            emissive.pixels[idx + 2] = toU8(emRgb.b);
            emissive.pixels[idx + 3] = 255;
        }
    }
    buildNormalFromHeight(height, W, H, 2.8f, normal);
    out.push_back(std::move(albedo));
    out.push_back(std::move(normal));
    out.push_back(std::move(orm));
    out.push_back(std::move(emissive));
}

void appendQuadOutward(MeshData& m, const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3,
                       const glm::vec3& hintOutward, float uvScale = 0.65f) {
    glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
    bool flip = false;
    if (glm::length(n) < 1e-6f) n = glm::cross(p2 - p0, p3 - p0);
    if (glm::length(n) > 1e-6f) {
        n = glm::normalize(n);
        if (glm::dot(n, hintOutward) < 0.0f) {
            n = -n;
            flip = true;
        }
    } else {
        n = glm::normalize(hintOutward);
    }
    const glm::vec3 q1 = flip ? p3 : p1;
    const glm::vec3 q3 = flip ? p1 : p3;
    const float uLen = glm::length(q1 - p0) * uvScale;
    const float vLen = glm::length(q3 - p0) * uvScale;
    const uint32_t base = static_cast<uint32_t>(m.vertices.size());
    m.vertices.push_back({p0, n, {0.0f, 0.0f}, {}});
    m.vertices.push_back({q1, n, {uLen, 0.0f}, {}});
    m.vertices.push_back({p2, n, {uLen, vLen}, {}});
    m.vertices.push_back({q3, n, {0.0f, vLen}, {}});
    m.indices.push_back(base + 0); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
    m.indices.push_back(base + 0); m.indices.push_back(base + 2); m.indices.push_back(base + 3);
}

void appendLoftedRings(MeshData& m, const std::vector<std::vector<glm::vec3>>& rings, bool capEnds, float uvScale = 0.5f) {
    if (rings.size() < 2 || rings[0].size() < 3) return;
    const size_t nPts = rings[0].size();
    for (size_t ir = 0; ir + 1 < rings.size(); ++ir) {
        const auto& r0 = rings[ir];
        const auto& r1 = rings[ir + 1];
        glm::vec3 c0(0.0f), c1(0.0f);
        for (size_t j = 0; j < nPts; ++j) { c0 += r0[j]; c1 += r1[j]; }
        c0 /= static_cast<float>(nPts);
        c1 /= static_cast<float>(nPts);
        const glm::vec3 cMid = 0.5f * (c0 + c1);
        for (size_t j = 0; j < nPts; ++j) {
            const size_t jn = (j + 1) % nPts;
            const glm::vec3 p0 = r0[j], p1 = r0[jn], p2 = r1[jn], p3 = r1[j];
            const glm::vec3 outHint = 0.25f * (p0 + p1 + p2 + p3) - cMid;
            appendQuadOutward(m, p0, p1, p2, p3, outHint, uvScale);
        }
    }
    if (capEnds) {
        glm::vec3 cFront(0.0f), cBack(0.0f);
        for (size_t j = 0; j < nPts; ++j) { cFront += rings.front()[j]; cBack += rings.back()[j]; }
        cFront /= static_cast<float>(nPts);
        cBack /= static_cast<float>(nPts);
        const glm::vec3 dirFront = glm::normalize(cFront - cBack);
        for (size_t j = 0; j < nPts; ++j) {
            const size_t jn = (j + 1) % nPts;
            const glm::vec3 a = rings.front()[j], b = rings.front()[jn];
            glm::vec3 n = glm::cross(a - cFront, b - cFront);
            const uint32_t base = static_cast<uint32_t>(m.vertices.size());
            const glm::vec3 fn = (glm::dot(n, dirFront) >= 0.0f) ? dirFront : -dirFront;
            m.vertices.push_back({cFront, fn, {0.5f, 0.5f}, {}});
            if (glm::dot(n, dirFront) >= 0.0f) {
                m.vertices.push_back({a, fn, {0.0f, 0.0f}, {}});
                m.vertices.push_back({b, fn, {1.0f, 0.0f}, {}});
            } else {
                m.vertices.push_back({b, fn, {0.0f, 0.0f}, {}});
                m.vertices.push_back({a, fn, {1.0f, 0.0f}, {}});
            }
            m.indices.push_back(base); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
        }
        for (size_t j = 0; j < nPts; ++j) {
            const size_t jn = (j + 1) % nPts;
            const glm::vec3 a = rings.back()[j], b = rings.back()[jn];
            glm::vec3 n = glm::cross(a - cBack, b - cBack);
            const uint32_t base = static_cast<uint32_t>(m.vertices.size());
            const glm::vec3 bn = -dirFront;
            m.vertices.push_back({cBack, bn, {0.5f, 0.5f}, {}});
            if (glm::dot(n, bn) >= 0.0f) {
                m.vertices.push_back({a, bn, {0.0f, 0.0f}, {}});
                m.vertices.push_back({b, bn, {1.0f, 0.0f}, {}});
            } else {
                m.vertices.push_back({b, bn, {0.0f, 0.0f}, {}});
                m.vertices.push_back({a, bn, {1.0f, 0.0f}, {}});
            }
            m.indices.push_back(base); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
        }
    }
}

// Sculpted exotic supercar lower body shell (length 4.60m, width 2.05m, facing -Z forward)
MeshData createSportsCarBodyMesh() {
    MeshData m;
    m.name = "SportsCarBody";

    struct Station {
        float z;
        float yBot;
        float yMid;
        float yBelt;
        float yCrown;
        float hwBot;
        float hwMid;
        float hwBelt;
    };
    const std::vector<Station> stations = {
        {-2.30f, 0.23f, 0.36f, 0.48f, 0.50f, 0.72f, 0.80f, 0.64f}, // nose splitter lip
        {-2.02f, 0.22f, 0.44f, 0.62f, 0.64f, 0.88f, 0.96f, 0.82f}, // front bumper corners
        {-1.42f, 0.22f, 0.52f, 0.76f, 0.73f, 0.95f, 1.04f, 0.94f}, // flared front fender arch
        {-0.78f, 0.20f, 0.50f, 0.79f, 0.74f, 0.92f, 0.98f, 0.90f}, // tucked door waist
        { 0.38f, 0.20f, 0.52f, 0.80f, 0.76f, 0.93f, 1.00f, 0.92f}, // rear intake flare start
        { 1.32f, 0.22f, 0.58f, 0.88f, 0.83f, 0.96f, 1.05f, 0.96f}, // muscular rear haunch
        { 1.98f, 0.24f, 0.56f, 0.84f, 0.82f, 0.92f, 0.98f, 0.88f}, // rear deck tail taper
        { 2.30f, 0.30f, 0.52f, 0.79f, 0.77f, 0.84f, 0.88f, 0.78f}, // crisp rear fascia
    };

    std::vector<std::vector<glm::vec3>> rings;
    rings.reserve(stations.size());
    for (const auto& s : stations) {
        const float xC = s.hwBelt * 0.48f;
        rings.push_back({
            {-s.hwBot,  s.yBot,   s.z},
            { s.hwBot,  s.yBot,   s.z},
            { s.hwMid,  s.yMid,   s.z},
            { s.hwBelt, s.yBelt,  s.z},
            { xC,       s.yCrown, s.z},
            {-xC,       s.yCrown, s.z},
            {-s.hwBelt, s.yBelt,  s.z},
            {-s.hwMid,  s.yMid,   s.z},
        });
    }
    appendLoftedRings(m, rings, true, 0.42f);

    // Sculpted aero accents: front splitter lip, side rocker skirts, hood extractor vent, rear diffuser fins
    appendBox(m, {0.0f, 0.19f, -2.18f}, {1.68f, 0.055f, 0.38f}, 0.5f);
    appendBox(m, {-0.96f, 0.21f, -0.10f}, {0.10f, 0.07f, 1.88f}, 0.5f);
    appendBox(m, { 0.96f, 0.21f, -0.10f}, {0.10f, 0.07f, 1.88f}, 0.5f);
    appendBox(m, {0.0f, 0.74f, -1.32f}, {0.68f, 0.045f, 0.56f}, 0.5f);
    for (float fx : {-0.54f, -0.18f, 0.18f, 0.54f}) {
        appendBox(m, {fx, 0.27f, 2.24f}, {0.045f, 0.18f, 0.26f}, 0.5f);
    }
    // Dual exhaust tailpipe bezels
    for (float ex : {-0.44f, 0.44f}) {
        appendBox(m, {ex, 0.34f, 2.28f}, {0.16f, 0.10f, 0.12f}, 0.8f);
    }
    computeTangentsAndBounds(m);
    return m;
}

// Inward-tapered tumblehome greenhouse canopy sitting flush on SportsCarBody (facing -Z)
MeshData createSportsCarCabinMesh() {
    MeshData m;
    m.name = "SportsCarCabin";

    struct CabStation {
        float z;
        float yBase;
        float yTop;
        float hwBase;
        float hwTop;
    };
    const std::vector<CabStation> st = {
        {-1.18f, 0.70f, 0.75f, 0.80f, 0.70f}, // cowl base of windshield
        {-0.40f, 0.72f, 1.21f, 0.86f, 0.63f}, // windshield header / A-pillar top
        { 0.48f, 0.74f, 1.23f, 0.85f, 0.62f}, // roof peak behind seats
        { 1.38f, 0.78f, 0.86f, 0.76f, 0.54f}, // fastback rear glass tail
    };
    std::vector<std::vector<glm::vec3>> rings;
    rings.reserve(st.size());
    for (const auto& s : st) {
        rings.push_back({
            {-s.hwBase, s.yBase, s.z},
            { s.hwBase, s.yBase, s.z},
            { s.hwTop,  s.yTop,  s.z},
            { 0.0f,     s.yTop + 0.03f, s.z},
            {-s.hwTop,  s.yTop,  s.z},
        });
    }
    appendLoftedRings(m, rings, true, 0.55f);
    computeTangentsAndBounds(m);
    return m;
}

// 24-segment deep-dish performance tire + concave alloy rim + twin 5-spoke center (axle along X)
MeshData createSportsCarWheelMesh() {
    MeshData temp;
    constexpr float R = 0.40f;
    constexpr float halfW = 0.17f;
    const std::vector<glm::vec2> profile = {
        {0.08f, -halfW * 0.72f},
        {0.26f, -halfW * 0.88f},
        {0.31f, -halfW * 0.96f},
        {0.37f, -halfW},
        {R,     -halfW * 0.86f},
        {R,      halfW * 0.86f},
        {0.37f,  halfW},
        {0.31f,  halfW * 0.96f},
        {0.26f,  halfW * 0.88f},
        {0.08f,  halfW * 0.72f},
    };
    appendLathe(temp, profile, 24, 1.0f, 1.0f, true);

    MeshData m;
    m.name = "SportsCarWheel";
    m.vertices.reserve(temp.vertices.size());
    m.indices = temp.indices;
    // Proper +90 deg Z rotation: (x, y, z) -> (y, -x, z), det = +1 (preserves CCW outward winding!)
    for (const auto& v : temp.vertices) {
        Vertex nv = v;
        nv.pos = {v.pos.y, -v.pos.x, v.pos.z};
        nv.normal = {v.normal.y, -v.normal.x, v.normal.z};
        m.vertices.push_back(nv);
    }
    // Raised center hub & 5 sculpted spokes on both faces for crisp rolling motion read
    for (float side : {-1.0f, 1.0f}) {
        const float sx = side * (halfW * 0.84f);
        appendBox(m, {sx, 0.0f, 0.0f}, {0.06f, 0.14f, 0.14f}, 1.0f);
        for (int i = 0; i < 5; ++i) {
            const float ang = static_cast<float>(i) * (kTwoPi / 5.0f);
            const float cy = std::cos(ang) * 0.17f;
            const float cz = std::sin(ang) * 0.17f;
            const glm::vec3 dir(0.0f, std::cos(ang), std::sin(ang));
            const glm::vec3 tan(0.0f, -std::sin(ang), std::cos(ang));
            const glm::vec3 baseP(sx, cy, cz);
            const glm::vec3 p0 = baseP - dir * 0.11f - tan * 0.025f + glm::vec3(side * 0.015f, 0, 0);
            const glm::vec3 p1 = baseP - dir * 0.11f + tan * 0.025f + glm::vec3(side * 0.015f, 0, 0);
            const glm::vec3 p2 = baseP + dir * 0.11f + tan * 0.018f + glm::vec3(side * 0.008f, 0, 0);
            const glm::vec3 p3 = baseP + dir * 0.11f - tan * 0.018f + glm::vec3(side * 0.008f, 0, 0);
            appendQuadOutward(m, p0, p1, p2, p3, glm::vec3(side, 0.0f, 0.0f), 1.0f);
        }
    }
    computeTangentsAndBounds(m);
    return m;
}

// Swept GT carbon rear spoiler with swan-neck struts & aero endplates (facing -Z)
MeshData createSportsCarWingMesh() {
    MeshData m;
    m.name = "SportsCarWing";
    // Cambered main airfoil blade spanning X in [-0.97, 0.97]
    std::vector<std::vector<glm::vec3>> rings;
    for (float x : {-0.96f, -0.45f, 0.0f, 0.45f, 0.96f}) {
        const float lift = std::abs(x) * 0.04f;
        const float sweep = std::abs(x) * 0.10f;
        rings.push_back({
            {x, 0.25f + lift, -0.16f + sweep},
            {x, 0.27f + lift,  0.00f + sweep},
            {x, 0.30f + lift,  0.18f + sweep},
            {x, 0.26f + lift,  0.18f + sweep},
            {x, 0.23f + lift, -0.02f + sweep},
        });
    }
    appendLoftedRings(m, rings, true, 0.7f);
    // Side aero endplates & swan-neck struts
    for (float side : {-1.0f, 1.0f}) {
        appendBox(m, {side * 0.98f, 0.28f, 0.11f}, {0.035f, 0.28f, 0.44f}, 0.8f);
        appendBox(m, {side * 0.44f, 0.12f, -0.02f}, {0.055f, 0.28f, 0.18f}, 0.8f);
    }
    computeTangentsAndBounds(m);
    return m;
}

// Beveled stunt launch ramp rising smoothly toward -Z (width 5.8m, length 10.5m, height 3.0m)
MeshData createStuntRampMesh() {
    MeshData m;
    m.name = "StuntRamp";
    const float hw = 2.9f;
    const float zStart = 5.25f;
    const float zEnd = -5.25f;
    const float maxH = 3.0f;
    constexpr int segs = 10;

    std::vector<std::vector<glm::vec3>> rings;
    rings.reserve(segs + 1);
    for (int i = 0; i <= segs; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segs);
        const float z = lerpf(zStart, zEnd, t);
        // Gentle concave transition into crisp kicker lip
        const float yTop = maxH * (0.62f * t + 0.38f * t * t);
        const float yBase = 0.0f;
        rings.push_back({
            {-hw,         yBase,        z},
            { hw,         yBase,        z},
            { hw,         yTop + 0.24f, z},
            { hw - 0.22f, yTop + 0.24f, z},
            { hw - 0.28f, yTop,         z},
            {-hw + 0.28f, yTop,         z},
            {-hw + 0.22f, yTop + 0.24f, z},
            {-hw,         yTop + 0.24f, z},
        });
    }
    appendLoftedRings(m, rings, true, 0.25f);
    computeTangentsAndBounds(m);
    return m;
}

// Multi-part tactical pulse rifle viewmodel facing -Z forward
MeshData createWeaponRifleMesh() {
    MeshData m;
    m.name = "WeaponRifle";
    // Upper/lower beveled receiver
    appendChamferedBox(m, {0.0f, 0.02f, -0.04f}, {0.072f, 0.105f, 0.36f}, 0.012f, 2.0f);
    // Ventilated forward handguard shroud
    appendChamferedBox(m, {0.0f, 0.028f, -0.34f}, {0.062f, 0.082f, 0.30f}, 0.010f, 2.0f);
    // Heavy fluted barrel & muzzle brake extending toward -Z
    appendBox(m, {0.0f, 0.032f, -0.58f}, {0.028f, 0.028f, 0.26f}, 3.0f);
    appendBox(m, {0.0f, 0.032f, -0.71f}, {0.042f, 0.042f, 0.065f}, 3.0f);
    // Under-barrel rail & angled tactical foregrip
    appendBox(m, {0.0f, -0.055f, -0.34f}, {0.032f, 0.095f, 0.048f}, 2.0f);
    // Curved ammo magazine
    appendBox(m, {0.0f, -0.105f, -0.10f}, {0.042f, 0.155f, 0.072f}, 2.0f);
    appendBox(m, {0.0f, -0.185f, -0.12f}, {0.042f, 0.055f, 0.072f}, 2.0f);
    // Pistol grip
    appendBox(m, {0.0f, -0.082f, 0.09f}, {0.040f, 0.125f, 0.052f}, 2.0f);
    // Buttstock + cheek riser
    appendBox(m, {0.0f, 0.012f, 0.23f}, {0.046f, 0.072f, 0.19f}, 2.0f);
    appendBox(m, {0.0f, -0.008f, 0.34f}, {0.052f, 0.125f, 0.045f}, 2.0f);
    // Top Picatinny rail + crisp holographic sight frame
    appendBox(m, {0.0f, 0.082f, -0.12f}, {0.034f, 0.022f, 0.42f}, 3.0f);
    appendBox(m, {0.0f, 0.106f, -0.04f}, {0.046f, 0.024f, 0.095f}, 3.0f);
    appendBox(m, {-0.022f, 0.132f, -0.04f}, {0.008f, 0.046f, 0.080f}, 3.0f);
    appendBox(m, { 0.022f, 0.132f, -0.04f}, {0.008f, 0.046f, 0.080f}, 3.0f);
    appendBox(m, { 0.0f,   0.156f, -0.04f}, {0.052f, 0.009f, 0.080f}, 3.0f);
    computeTangentsAndBounds(m);
    return m;
}

} // namespace

void generateProceduralAssets(AssetLibrary& assets) {
    const auto t0 = std::chrono::steady_clock::now();

    // 1. Procedural PBR Textures generated on a bounded worker pool (heaviest 1024² sets scheduled first!)
    std::array<std::vector<TextureData>, 18> texBuckets;
    {
        const std::array<std::function<void()>, 18> jobs = {{
            [&] { generateTravertineTextures(texBuckets[0]); },
            [&] { generateMarbleTextures(texBuckets[1]); },
            [&] { generateMossyStoneTextures(texBuckets[2]); },
            [&] { generateAgedBronzeTextures(texBuckets[3]); },
            [&] { generateCedarWoodTextures(texBuckets[4]); },
            [&] { generatePoolMosaicTextures(texBuckets[5]); },
            [&] { generateMediterraneanTerrainTextures(texBuckets[7]); },
            [&] { generateCypressLeafCardTextures(texBuckets[12]); },
            [&] { generateOliveLeafCardTextures(texBuckets[11]); },
            [&] { generateGrassTuftCardTextures(texBuckets[13]); },
            [&] { generateWildflowerCardTextures(texBuckets[14]); },
            [&] { generateFernCardTextures(texBuckets[15]); },
            [&] { generateBarkTextures(texBuckets[10]); },
            [&] { generateEditorGridTextures(texBuckets[8]); },
            [&] { generateFoliageTextures(texBuckets[9]); },
            [&] { generateGlowingCoalsTextures(texBuckets[6]); },
            [&] { generateCaliforniaAsphaltTextures(texBuckets[16]); },
            [&] { generateGlassSkyscraperTextures(texBuckets[17]); },
        }};
        const unsigned int hw = std::max(2u, std::min(12u, std::thread::hardware_concurrency()));
        const unsigned int workerCount = std::min<unsigned int>(hw, static_cast<unsigned int>(jobs.size()));
        std::atomic<size_t> nextJob{0};
        std::vector<std::thread> workers;
        workers.reserve(workerCount);
        for (unsigned int t = 0; t < workerCount; ++t) {
            workers.emplace_back([&] {
                for (;;) {
                    const size_t idx = nextJob.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= jobs.size()) break;
                    jobs[idx]();
                }
            });
        }
        for (auto& w : workers) w.join();
    }
    for (auto& bucket : texBuckets) {
        for (auto& tex : bucket) assets.addTexture(std::move(tex));
    }

    // 2. Materials
    {
        MaterialDesc m;
        m.name = "TravertineFlagstone";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 1.1f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "Travertine_Albedo";
        m.normalTexture = "Travertine_Normal";
        m.ormTexture = "Travertine_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "CarvedMarble";
        m.baseColor = {1.0f, 0.99f, 0.97f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 0.9f;
        m.aoStrength = 0.9f;
        m.albedoTexture = "Marble_Albedo";
        m.normalTexture = "Marble_Normal";
        m.ormTexture = "Marble_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "MossyStone";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 1.2f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "MossyStone_Albedo";
        m.normalTexture = "MossyStone_Normal";
        m.ormTexture = "MossyStone_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "CarvedLimestone";
        m.baseColor = {0.92f, 0.85f, 0.74f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 1.0f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "Travertine_Albedo";
        m.normalTexture = "Travertine_Normal";
        m.ormTexture = "Travertine_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "AgedBronze";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 1.0f;
        m.normalScale = 1.0f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "Bronze_Albedo";
        m.normalTexture = "Bronze_Normal";
        m.ormTexture = "Bronze_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "GildedBronze";
        m.baseColor = {1.0f, 0.83f, 0.44f, 1.0f};
        m.roughness = 0.22f;
        m.metallic = 0.96f;
        m.normalScale = 0.45f;
        m.aoStrength = 0.8f;
        m.normalTexture = "Bronze_Normal";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "CedarWood";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 1.0f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "CedarWood_Albedo";
        m.normalTexture = "CedarWood_Normal";
        m.ormTexture = "CedarWood_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "PoolMosaic";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.35f;
        m.normalScale = 0.9f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "PoolMosaic_Albedo";
        m.normalTexture = "PoolMosaic_Normal";
        m.ormTexture = "PoolMosaic_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "GlowingCoals";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 0.9f;
        m.metallic = 0.0f;
        m.emissiveColor = {1.0f, 0.52f, 0.12f};
        m.emissiveIntensity = 36.0f;
        m.albedoTexture = "Coals_Albedo";
        m.normalTexture = "Coals_Normal";
        m.ormTexture = "Coals_ORM";
        m.emissiveTexture = "Coals_Emissive";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "SunCoreEmissive";
        m.baseColor = {1.0f, 0.85f, 0.45f, 1.0f};
        m.roughness = 0.16f;
        m.metallic = 0.92f;
        m.emissiveColor = {1.0f, 0.72f, 0.28f};
        m.emissiveIntensity = 14.0f;
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "OrbEmissive";
        m.baseColor = {1.0f, 0.92f, 0.72f, 1.0f};
        m.roughness = 0.14f;
        m.metallic = 0.25f;
        m.emissiveColor = {1.0f, 0.76f, 0.36f};
        m.emissiveIntensity = 10.0f;
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "TempleWater";
        m.baseColor = {0.06f, 0.34f, 0.38f, 0.85f};
        m.roughness = 0.05f;
        m.metallic = 0.0f;
        m.isWater = true;
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "EditorGrid";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 0.65f;
        m.aoStrength = 1.0f;
        m.uvScale = 24.0f; // 120m floor / 24 repeats = exact 5m major / 1m minor grid
        m.albedoTexture = "EditorGrid_Albedo";
        m.normalTexture = "EditorGrid_Normal";
        m.ormTexture = "EditorGrid_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "MediterraneanTerrain";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 0.95f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "Terrain_Albedo";
        m.normalTexture = "Terrain_Normal";
        m.ormTexture = "Terrain_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "SanctuaryEarth";
        m.baseColor = {0.66f, 0.56f, 0.40f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 1.0f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "MossyStone_Albedo";
        m.normalTexture = "MossyStone_Normal";
        m.ormTexture = "MossyStone_ORM";
        assets.addMaterial(std::move(m));
    }
    // Helios 3.0 Round 1 botanical bark, alpha-cutout leaf cards & lantern materials
    {
        MaterialDesc m;
        m.name = "MediterraneanBark";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 1.15f;
        m.aoStrength = 1.0f;
        m.alphaCutout = false;
        m.doubleSided = false;
        m.albedoTexture = "Bark_Albedo";
        m.normalTexture = "Bark_Normal";
        m.ormTexture = "Bark_ORM";
        assets.addMaterial(std::move(m));
    }
    auto addLeafCardMat = [&](const std::string& name, const std::string& texPrefix, const glm::vec4& tint, float nScale) {
        MaterialDesc m;
        m.name = name;
        m.baseColor = tint;
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = nScale;
        m.aoStrength = 1.0f;
        m.alphaCutout = true;
        m.alphaCutoff = 0.38f;
        m.doubleSided = true;
        m.albedoTexture = texPrefix + "_Albedo";
        m.normalTexture = texPrefix + "_Normal";
        m.ormTexture = texPrefix + "_ORM";
        assets.addMaterial(std::move(m));
    };
    addLeafCardMat("OliveLeafCard",     "OliveLeafCard",   {1.0f, 1.0f, 1.0f, 1.0f}, 0.95f);
    addLeafCardMat("CypressLeafCard",   "CypressLeafCard", {1.0f, 1.0f, 1.0f, 1.0f}, 1.05f);
    addLeafCardMat("GrassTuftCard",     "GrassTuftCard",   {1.0f, 1.0f, 1.0f, 1.0f}, 0.85f);
    addLeafCardMat("WildflowerCard",    "WildflowerCard",  {1.0f, 1.0f, 1.0f, 1.0f}, 0.80f);
    addLeafCardMat("FernCard",          "FernCard",        {1.0f, 1.0f, 1.0f, 1.0f}, 0.95f);
    addLeafCardMat("FoliageGrass",      "GrassTuftCard",   {1.0f, 1.0f, 1.0f, 1.0f}, 0.85f);
    addLeafCardMat("WildflowerFoliage", "WildflowerCard",  {1.0f, 1.0f, 1.0f, 1.0f}, 0.80f);
    addLeafCardMat("CypressFoliage",    "CypressLeafCard", {1.0f, 1.0f, 1.0f, 1.0f}, 1.05f);
    addLeafCardMat("OliveFoliage",      "OliveLeafCard",   {1.0f, 1.0f, 1.0f, 1.0f}, 0.95f);
    {
        MaterialDesc m;
        m.name = "LanternEmissive";
        m.baseColor = {1.0f, 0.84f, 0.50f, 1.0f};
        m.roughness = 0.25f;
        m.metallic = 0.0f;
        m.emissiveColor = {1.0f, 0.62f, 0.22f};
        m.emissiveIntensity = 18.0f;
        assets.addMaterial(std::move(m));
    }
    // Helios v3.1 Apex City materials (appended to preserve existing material indices)
    {
        MaterialDesc m;
        m.name = "CaliforniaAsphalt";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 0.0f;
        m.normalScale = 0.32f;
        m.aoStrength = 1.0f;
        m.uvScale = 1.0f;
        m.albedoTexture = "CaliforniaAsphalt_Albedo";
        m.normalTexture = "CaliforniaAsphalt_Normal";
        m.ormTexture = "CaliforniaAsphalt_ORM";
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "GlassSkyscraper";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 1.0f;
        m.normalScale = 1.0f;
        m.aoStrength = 1.0f;
        m.emissiveColor = {1.0f, 1.0f, 1.0f};
        m.emissiveIntensity = 1.85f;
        m.albedoTexture = "GlassSkyscraper_Albedo";
        m.normalTexture = "GlassSkyscraper_Normal";
        m.ormTexture = "GlassSkyscraper_ORM";
        m.emissiveTexture = "GlassSkyscraper_Emissive";
        assets.addMaterial(std::move(m));
    }
    auto addSolidMat = [&](const std::string& name, const glm::vec4& col, float met, float rgh,
                           const glm::vec3& emCol = glm::vec3(0.0f), float emInt = 0.0f) {
        MaterialDesc m;
        m.name = name;
        m.baseColor = col;
        m.metallic = met;
        m.roughness = rgh;
        m.emissiveColor = emCol;
        m.emissiveIntensity = emInt;
        assets.addMaterial(std::move(m));
    };
    addSolidMat("CarPaintCrimson",  {0.82f, 0.08f, 0.13f, 1.0f}, 0.86f, 0.13f);
    addSolidMat("CarPaintCyan",     {0.06f, 0.84f, 0.94f, 1.0f}, 0.88f, 0.11f);
    addSolidMat("CarPaintGold",     {0.95f, 0.68f, 0.12f, 1.0f}, 0.90f, 0.13f);
    addSolidMat("CarPaintPolice",   {0.07f, 0.09f, 0.14f, 1.0f}, 0.78f, 0.17f);
    addSolidMat("CarGlass",         {0.04f, 0.08f, 0.15f, 1.0f}, 0.94f, 0.05f);
    addSolidMat("CarCarbon",        {0.09f, 0.10f, 0.12f, 1.0f}, 0.22f, 0.58f);
    addSolidMat("CarRubber",        {0.06f, 0.06f, 0.07f, 1.0f}, 0.00f, 0.90f);
    addSolidMat("HeadlightEmissive",{1.00f, 0.97f, 0.88f, 1.0f}, 0.10f, 0.12f, {1.00f, 0.95f, 0.82f}, 7.5f);
    addSolidMat("TailRedEmissive",  {1.00f, 0.10f, 0.08f, 1.0f}, 0.10f, 0.14f, {1.00f, 0.08f, 0.06f}, 6.5f);
    addSolidMat("NeonCyanEmissive", {0.10f, 0.95f, 1.00f, 1.0f}, 0.10f, 0.14f, {0.08f, 0.90f, 1.00f}, 6.0f);
    addSolidMat("RoadLineYellow",   {0.94f, 0.74f, 0.14f, 1.0f}, 0.00f, 0.78f);
    addSolidMat("RoadLineWhite",    {0.90f, 0.91f, 0.92f, 1.0f}, 0.00f, 0.76f);
    // GTA VI / Vice Bay sunset neon & luxury architectural materials
    addSolidMat("NeonPinkEmissive",    {1.00f, 0.18f, 0.58f, 1.0f}, 0.10f, 0.14f, {1.00f, 0.14f, 0.54f}, 6.5f);
    addSolidMat("NeonAmberEmissive",   {1.00f, 0.68f, 0.18f, 1.0f}, 0.10f, 0.14f, {1.00f, 0.58f, 0.12f}, 5.5f);
    addSolidMat("ViceStorefrontGlass", {0.96f, 0.88f, 0.74f, 1.0f}, 0.40f, 0.12f, {1.00f, 0.82f, 0.55f}, 2.8f);
    {
        MaterialDesc m;
        m.name = "SidewalkGranite";
        m.baseColor = {0.84f, 0.80f, 0.74f, 1.0f};
        m.roughness = 0.68f;
        m.metallic = 0.0f;
        m.normalScale = 0.45f;
        m.aoStrength = 1.0f;
        m.albedoTexture = "Travertine_Albedo";
        m.normalTexture = "Travertine_Normal";
        m.ormTexture = "Travertine_ORM";
        assets.addMaterial(std::move(m));
    }

    // 3. Procedural 3D Meshes
    assets.addMesh(createFlutedColumnMesh());
    assets.addMesh(createBrokenColumnDrumMesh());
    assets.addMesh(createEntablatureBeamMesh());
    assets.addMesh(createTemplePedimentMesh());
    assets.addMesh(createStoneArchwayMesh());
    assets.addMesh(createBalustradeWallMesh());
    assets.addMesh(createStonePillarPostMesh());
    assets.addMesh(createBronzeBrazierMesh());
    assets.addMesh(createBrazierCoalsMesh());
    assets.addMesh(createAltarPedestalMesh());
    assets.addMesh(createAstrolabeRingMesh());
    assets.addMesh(createSunRelicCoreMesh());
    assets.addMesh(createWeatheredBoulderMesh());
    assets.addMesh(createMarbleUrnMesh());
    assets.addMesh(createWaterPlaneMesh());
    assets.addMesh(createCourtyardDeckMesh());
    assets.addMesh(createPoolRimCurbMesh());
    assets.addMesh(createPoolBedMesh());
    assets.addMesh(createOuterTerrainMesh());
    assets.addMesh(createWoodenCrateMesh());
    assets.addMesh(createCarvedStoneBlockMesh());
    assets.addMesh(createStylobateMesh("StylobateTier1", {17.0f, 0.30f, 10.2f}, 0.32f));
    assets.addMesh(createStylobateMesh("StylobateTier2", {16.0f, 0.30f,  9.2f}, 0.34f));
    assets.addMesh(createStylobateMesh("StylobateTier3", {15.0f, 0.30f,  8.2f}, 0.36f));
    assets.addMesh(createStylobateMesh("FrontStep1", {5.6f, 0.30f, 0.90f}, 0.48f));
    assets.addMesh(createStylobateMesh("FrontStep2", {5.2f, 0.30f, 0.95f}, 0.48f));
    assets.addMesh(createStylobateMesh("FrontStep3", {4.8f, 0.30f, 0.90f}, 0.48f));
    assets.addMesh(createStylobateMesh("SanctuaryRoofBeam", {0.42f, 0.36f, 6.2f}, 0.45f));
    assets.addMesh(createCubeMesh());
    assets.addMesh(createUVSphereMesh("LaunchSphere", 0.5f, 40, 24, 1.5f));
    assets.addMesh(createUVSphereMesh("Sphere", 0.5f, 32, 20, 1.0f));
    assets.addMesh(createDustMoteQuadMesh());

    // Helios 3.0 Round 1 botanical, bark, lantern, stepping stone, and skeletal Sentinel assets
    assets.addMesh(createGrassTuftMesh());
    assets.addMesh(createWildflowerTuftMesh());
    assets.addMesh(createFernClumpMesh());
    assets.addMesh(createCypressTrunkMesh());
    assets.addMesh(createCypressLeavesMesh());
    assets.addMesh(createCypressTreeMesh());
    assets.addMesh(createOliveTrunkMesh());
    assets.addMesh(createOliveLeavesMesh());
    assets.addMesh(createOliveTreeMesh());
    assets.addMesh(createShrubMesh());
    assets.addMesh(createSteppingStoneMesh());
    assets.addMesh(createStoneLanternMesh());
    assets.addMesh(createLanternCoreMesh());
    {
        MeshData sentinelMesh;
        SkeletonComponent dummySkel;
        std::vector<AnimationClip> clips;
        buildSentinelRig(sentinelMesh, dummySkel, clips);
        assets.addMesh(std::move(sentinelMesh));
        for (auto& clip : clips) {
            assets.addAnimation(std::move(clip));
        }
    }
    // Helios v3.1 Apex City sculpted meshes (facing -Z forward, appended to preserve indices)
    assets.addMesh(createSportsCarBodyMesh());
    assets.addMesh(createSportsCarCabinMesh());
    assets.addMesh(createSportsCarWheelMesh());
    assets.addMesh(createSportsCarWingMesh());
    assets.addMesh(createStuntRampMesh());
    assets.addMesh(createWeaponRifleMesh());

    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    HELIOS_INFO("Assets", "Generated {} procedural meshes, {} materials, {} PBR textures, {} animations in {:.1f} ms.",
                assets.meshes.size(), assets.materials.size(), assets.textures.size(), assets.animations.size(), ms);
}

void buildTempleCourtyardScene(Registry& registry, AssetLibrary& assets, RenderSettings& settings) {
    registry.clear();
    if (assets.meshes.empty() || assets.materials.empty() || assets.textures.empty()) {
        assets.clear();
        generateProceduralAssets(assets);
    }

    // Golden morning sunlit temple courtyard defaults (high UE5 contrast, crisp air + god-rays)
    settings.timeOfDay = 8.2f;
    settings.sunAzimuth = 248.0f;
    settings.sunIntensity = 12.8f;
    settings.fogDensity = 0.0068f;
    settings.fogHeightFalloff = 0.18f;
    settings.volumetricIntensity = 0.78f;
    settings.gtaoStrength = 1.00f;
    settings.ssgiStrength = 0.68f;
    settings.ssrStrength = 0.88f;
    settings.bloomIntensity = 0.16f;
    settings.exposureBias = 0.0f;
    settings.autoExposure = true;
    settings.taaEnabled = true;
    settings.shadowsEnabled = true;
    settings.fogEnabled = true;
    settings.iblEnabled = true;
    settings.dustEnabled = true;
    settings.tonemapMode = 0; // AgX
    settings.waterLevel = -0.18f;
    settings.skyTint = {1.0f, 1.0f, 1.0f};

    // -------------------------------------------------------------------------
    // 1. Directional Sun Light & Optional Day/Night Cycle Controller
    // -------------------------------------------------------------------------
    {
        const EntityId sun = registry.createEntity("SunLight");
        auto& t = registry.add<TransformComponent>(sun);
        t.position = {0.0f, 20.0f, 0.0f};
        const glm::vec3 sunDir = computeSunDirection(settings.timeOfDay, settings.sunAzimuth);
        t.rotation = glm::quatLookAt(-sunDir, glm::vec3(0.0f, 1.0f, 0.0f));
        auto& l = registry.add<LightComponent>(sun);
        l.type = LightType::Directional;
        l.color = {1.0f, 0.90f, 0.72f};
        l.intensity = settings.sunIntensity;
        l.castShadows = true;
    }
    {
        const EntityId cycle = registry.createEntity("DayNightCycle");
        registry.add<TransformComponent>(cycle);
        auto& sc = registry.add<ScriptComponent>(cycle);
        sc.scriptPath = "assets/scripts/sun_cycle.luau";
        sc.enabled = false; // Toggle on in Inspector to watch shadows sweep live
    }

    // -------------------------------------------------------------------------
    // 2. Surrounding Hills, Courtyard Flagstone Deck & Recessed Turquoise Pool
    // -------------------------------------------------------------------------
    {
        spawnMesh(registry, assets, "OuterTerrain", "OuterTerrain", "MediterraneanTerrain", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
        const EntityId deck = spawnMesh(registry, assets, "CourtyardDeck", "CourtyardDeck", "TravertineFlagstone", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, true);
        // Accurate static deck collider (4 boxes around recessed pool opening)
        auto makeStaticBox = [&](const std::string& nm, const glm::vec3& pos, const glm::vec3& he) {
            const EntityId c = registry.createEntity(nm);
            auto& t = registry.add<TransformComponent>(c);
            t.position = pos;
            addStaticBoxCollider(registry, c, he);
            registry.setParent(c, deck);
        };
        makeStaticBox("DeckCol_North", {0.0f, -0.425f, -7.6f}, {15.0f, 0.425f, 6.4f});
        makeStaticBox("DeckCol_South", {0.0f, -0.425f, 11.8f}, {15.0f, 0.425f, 3.2f});
        makeStaticBox("DeckCol_West",  {-9.7f, -0.425f, 3.7f}, {5.3f, 0.425f, 4.9f});
        makeStaticBox("DeckCol_East",  { 9.7f, -0.425f, 3.7f}, {5.3f, 0.425f, 4.9f});

        spawnMesh(registry, assets, "PoolRimCurb", "PoolRimCurb", "CarvedMarble", {0.0f, 0.0f, 0.0f});
        const EntityId poolBed = spawnMesh(registry, assets, "PoolBed", "PoolBed", "PoolMosaic", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
        addStaticBoxCollider(registry, poolBed, {4.6f, 0.1f, 5.1f}, {0.0f, -0.92f, 3.7f});

        // Reflective turquoise water surface inside pool basin
        spawnMesh(registry, assets, "ReflectivePoolWater", "WaterPoolPlane", "TempleWater",
                  {0.0f, settings.waterLevel, 3.70f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
    }

    // -------------------------------------------------------------------------
    // 3. Stepped Sanctuary Stylobate Platform & Ceremonial Stairs
    // -------------------------------------------------------------------------
    const EntityId sanctuaryRoot = registry.createEntity("SanctuaryPlatform");
    registry.add<TransformComponent>(sanctuaryRoot);
    {
        auto addStep = [&](const std::string& name, const std::string& mesh, const glm::vec3& pos, const glm::vec3& he, const std::string& mat) {
            const EntityId id = spawnMesh(registry, assets, name, mesh, mat, pos);
            addStaticBoxCollider(registry, id, he);
            registry.setParent(id, sanctuaryRoot);
            return id;
        };
        addStep("Stylobate_Tier1", "StylobateTier1", {0.0f, 0.15f, -7.6f}, {8.5f, 0.15f, 5.1f}, "TravertineFlagstone");
        addStep("Stylobate_Tier2", "StylobateTier2", {0.0f, 0.45f, -7.6f}, {8.0f, 0.15f, 4.6f}, "CarvedLimestone");
        addStep("Stylobate_Tier3", "StylobateTier3", {0.0f, 0.75f, -7.6f}, {7.5f, 0.15f, 4.1f}, "CarvedMarble");
        // Ceremonial front approach steps meeting pool north edge cleanly (no overlap with coping curb)
        addStep("FrontStep_1", "FrontStep1", {0.0f, 0.15f, -2.10f}, {2.8f, 0.15f, 0.45f}, "CarvedMarble");
        addStep("FrontStep_2", "FrontStep2", {0.0f, 0.45f, -2.65f}, {2.6f, 0.15f, 0.475f}, "CarvedMarble");
        addStep("FrontStep_3", "FrontStep3", {0.0f, 0.75f, -3.20f}, {2.4f, 0.15f, 0.45f}, "CarvedMarble");
    }

    // -------------------------------------------------------------------------
    // 4. Soaring Sanctuary Portico Colonnade, Entablature, Pediments & Pergola Beams
    // -------------------------------------------------------------------------
    const EntityId porticoRoot = registry.createEntity("SanctuaryPortico");
    registry.add<TransformComponent>(porticoRoot);
    {
        auto placeColumn = [&](const std::string& name, const glm::vec3& basePos, EntityId parent) {
            const EntityId id = spawnMesh(registry, assets, name, "FlutedColumn", "CarvedMarble", basePos);
            addStaticBoxCollider(registry, id, {0.58f, 3.5f, 0.58f}, {0.0f, 3.5f, 0.0f});
            registry.setParent(id, parent);
            return id;
        };

        // Front portico row (y = 0.90 stylobate top)
        const float colXs[4] = {-6.0f, -2.2f, 2.2f, 6.0f};
        for (int i = 0; i < 4; ++i) {
            placeColumn("PorticoCol_Front_" + std::to_string(i), {colXs[i], 0.90f, -4.5f}, porticoRoot);
            placeColumn("PorticoCol_Rear_" + std::to_string(i),  {colXs[i], 0.90f, -10.3f}, porticoRoot);
        }
        placeColumn("PorticoCol_WestMid", {-6.0f, 0.90f, -7.4f}, porticoRoot);
        placeColumn("PorticoCol_EastMid", { 6.0f, 0.90f, -7.4f}, porticoRoot);

        // Front & Rear Entablature beams sitting directly on column abacus caps (y = 7.90), flush non-overlapping bays
        for (float zBeam : {-4.5f, -10.3f}) {
            const std::string tag = (zBeam > -6.0f) ? "Front" : "Rear";
            registry.setParent(spawnMesh(registry, assets, "Entablature_" + tag + "_W", "EntablatureBeam", "CarvedMarble", {-4.45f, 7.90f, zBeam}, {0.0f, 0.0f, 0.0f}, {4.49f / 4.60f, 1.0f, 1.0f}), porticoRoot);
            registry.setParent(spawnMesh(registry, assets, "Entablature_" + tag + "_C", "EntablatureBeam", "CarvedMarble", { 0.0f,  7.90f, zBeam}, {0.0f, 0.0f, 0.0f}, {4.38f / 4.60f, 1.0f, 1.0f}), porticoRoot);
            registry.setParent(spawnMesh(registry, assets, "Entablature_" + tag + "_E", "EntablatureBeam", "CarvedMarble", { 4.45f, 7.90f, zBeam}, {0.0f, 0.0f, 0.0f}, {4.49f / 4.60f, 1.0f, 1.0f}), porticoRoot);
        }
        // Side Entablature beams spanning z = -4.5 .. -10.3 (flush between front/rear cornice overhangs)
        for (float xBeam : {-6.0f, 6.0f}) {
            const std::string tag = (xBeam < 0.0f) ? "West" : "East";
            registry.setParent(spawnMesh(registry, assets, "Entablature_" + tag, "EntablatureBeam", "CarvedMarble", {xBeam, 7.90f, -7.4f}, {0.0f, 90.0f, 0.0f}, {4.29f / 4.60f, 1.0f, 1.0f}), porticoRoot);
        }

        // Classical Triangular Pediments crowning front & rear facades
        registry.setParent(spawnMesh(registry, assets, "TemplePediment_Front", "TemplePediment", "CarvedMarble", {0.0f, 9.05f, -4.5f}), porticoRoot);
        registry.setParent(spawnMesh(registry, assets, "TemplePediment_Rear",  "TemplePediment", "CarvedMarble", {0.0f, 9.05f, -10.3f}), porticoRoot);

        // Open coffered pergola stone rafters across sanctuary roof so golden sun shafts slice onto the altar!
        for (int i = -3; i <= 3; ++i) {
            const float rx = static_cast<float>(i) * 1.75f;
            registry.setParent(spawnMesh(registry, assets, "RoofBeam_" + std::to_string(i + 3), "SanctuaryRoofBeam", "CarvedLimestone",
                                         {rx, 9.15f, -7.4f}), porticoRoot);
        }
    }

    // -------------------------------------------------------------------------
    // 5. West Intact Colonnade (casts dramatic diagonal golden morning shafts!)
    //    & Partially Ruined East Colonnade (keeps SE hero camera sightline wide open!)
    // -------------------------------------------------------------------------
    const EntityId sideColRoot = registry.createEntity("CourtyardColonnades");
    registry.add<TransformComponent>(sideColRoot);
    {
        const float westZs[5] = {-1.5f, 2.0f, 5.5f, 9.0f, 12.5f};
        for (int i = 0; i < 5; ++i) {
            const EntityId c = spawnMesh(registry, assets, "WestCol_" + std::to_string(i), "FlutedColumn", "CarvedMarble", {-9.6f, 0.0f, westZs[i]});
            addStaticBoxCollider(registry, c, {0.58f, 3.5f, 0.58f}, {0.0f, 3.5f, 0.0f});
            registry.setParent(c, sideColRoot);
        }
        // Continuous west entablature beam bays (exact flush 3.49m spans between 3.5m column spacing)
        for (int i = 0; i < 4; ++i) {
            const float zMid = 0.5f * (westZs[i] + westZs[i + 1]);
            registry.setParent(spawnMesh(registry, assets, "WestBeam_" + std::to_string(i), "EntablatureBeam", "CarvedMarble",
                                         {-9.6f, 7.00f, zMid}, {0.0f, 90.0f, 0.0f}, {3.49f / 4.60f, 1.0f, 1.0f}), sideColRoot);
        }

        // East partial colonnade (stops at z = 5.5 so SE diagonal camera view is completely unobstructed!)
        const float eastZs[2] = {-1.5f, 2.0f};
        for (int i = 0; i < 2; ++i) {
            const EntityId c = spawnMesh(registry, assets, "EastCol_" + std::to_string(i), "FlutedColumn", "CarvedMarble", {9.6f, 0.0f, eastZs[i]});
            addStaticBoxCollider(registry, c, {0.58f, 3.5f, 0.58f}, {0.0f, 3.5f, 0.0f});
            registry.setParent(c, sideColRoot);
        }
        registry.setParent(spawnMesh(registry, assets, "EastBeam_0", "EntablatureBeam", "CarvedMarble",
                                     {9.6f, 7.00f, 0.25f}, {0.0f, 90.0f, 0.0f}, {4.90f / 4.60f, 1.0f, 1.0f}), sideColRoot);
        // Broken column stump at z = 5.5 on east side
        const EntityId stump1 = spawnMesh(registry, assets, "EastRuinedStump_1", "BrokenColumnDrum", "MossyStone", {9.6f, 0.56f, 5.5f});
        addStaticBoxCollider(registry, stump1, {0.48f, 0.56f, 0.48f});
        registry.setParent(stump1, sideColRoot);
        const EntityId stump2 = spawnMesh(registry, assets, "EastRuinedStump_2", "BrokenColumnDrum", "CarvedMarble", {9.6f, 1.66f, 5.5f}, {0.0f, 38.0f, 0.0f});
        addStaticBoxCollider(registry, stump2, {0.48f, 0.56f, 0.48f});
        registry.setParent(stump2, sideColRoot);

        // Grand flanking Stone Archway along west north courtyard wing
        const EntityId archW = spawnMesh(registry, assets, "WestSanctuaryArch", "StoneArchway", "TravertineFlagstone", {-11.4f, 0.0f, -6.2f}, {0.0f, 0.0f, 0.0f});
        addStaticBoxCollider(registry, archW, {0.55f, 2.0f, 0.55f}, {-2.3f, 2.0f, 0.0f});
        addStaticBoxCollider(registry, archW, {0.55f, 2.0f, 0.55f}, { 2.3f, 2.0f, 0.0f});
        registry.setParent(archW, sideColRoot);
    }

    // -------------------------------------------------------------------------
    // 6. Hero Focal Point: Central Altar & Levitating Golden Sun Astrolabe Relic
    // -------------------------------------------------------------------------
    {
        const glm::vec3 altarPos(0.0f, 0.90f, -7.2f);
        const EntityId altar = spawnMesh(registry, assets, "AltarPedestal", "AltarPedestal", "CarvedMarble", altarPos);
        addStaticBoxCollider(registry, altar, {0.95f, 0.78f, 0.95f}, {0.0f, 0.78f, 0.0f});

        // Subtle gilded bronze ring cap flush on altar top (y = 2.45)
        spawnMesh(registry, assets, "AltarBronzeRim", "AstrolabeRing", "AgedBronze",
                  {0.0f, 2.46f, -7.2f}, {0.0f, 0.0f, 0.0f}, {0.82f, 0.65f, 0.82f});

        const glm::vec3 relicCenter(0.0f, 4.18f, -7.2f);
        auto makeRelicPart = [&](const std::string& name, const std::string& mesh, const std::string& mat,
                                 const glm::vec3& rotDeg, const glm::vec3& scale) {
            const EntityId id = spawnMesh(registry, assets, name, mesh, mat, relicCenter, rotDeg, scale);
            auto& sc = registry.add<ScriptComponent>(id);
            sc.scriptPath = "assets/scripts/rotating_relic.luau";
            sc.enabled = true;
            return id;
        };

        makeRelicPart("Astrolabe_OuterRing",  "AstrolabeRing", "AgedBronze",      {0.0f,  0.0f, 14.0f}, {1.32f, 1.32f, 1.32f});
        makeRelicPart("Astrolabe_MiddleRing", "AstrolabeRing", "GildedBronze",    {28.0f, 35.0f, 0.0f}, {0.98f, 0.98f, 0.98f});
        makeRelicPart("Astrolabe_InnerRing",  "AstrolabeRing", "AgedBronze",      {-18.0f, 0.0f, 46.0f}, {0.66f, 0.66f, 0.66f});
        const EntityId core = makeRelicPart("SunRelic_Core", "SunRelicCore", "SunCoreEmissive", {0.0f, 20.0f, 0.0f}, {0.58f, 0.58f, 0.58f});
        auto& relicAudio = registry.add<AudioSourceComponent>(core);
        relicAudio.clipName = "relic_hum";
        relicAudio.volume = 0.22f;
        relicAudio.minDist = 1.5f;
        relicAudio.maxDist = 18.0f;
        relicAudio.loop = true;
        relicAudio.spatial = true;
        relicAudio.playing = true;

        const EntityId relicLight = registry.createEntity("SunRelic_Light");
        auto& rt = registry.add<TransformComponent>(relicLight);
        rt.position = relicCenter;
        auto& rl = registry.add<LightComponent>(relicLight);
        rl.type = LightType::Point;
        rl.color = {1.0f, 0.80f, 0.36f};
        rl.intensity = 14.0f;
        rl.range = 16.0f;
        auto& rsc = registry.add<ScriptComponent>(relicLight);
        rsc.scriptPath = "assets/scripts/rotating_relic.luau";
        rsc.enabled = true;

        // Flanking glowing accent orbs drifting gracefully beside the altar
        auto addOrb = [&](const std::string& nm, const glm::vec3& pos) {
            const EntityId o = spawnMesh(registry, assets, nm, "Sphere", "OrbEmissive", pos, {0.0f, 0.0f, 0.0f}, {0.26f, 0.26f, 0.26f}, false);
            auto& sc = registry.add<ScriptComponent>(o);
            sc.scriptPath = "assets/scripts/floating_orb.luau";
            sc.enabled = true;
        };
        addOrb("AccentOrb_West", {-2.6f, 3.65f, -5.8f});
        addOrb("AccentOrb_East", { 2.6f, 3.65f, -5.8f});
    }

    // -------------------------------------------------------------------------
    // 7. Four Glowing Bronze Tripod Braziers with Crackling Audio & Flicker Light
    // -------------------------------------------------------------------------
    {
        const std::array<std::pair<std::string, glm::vec3>, 4> braziers = {{
            {"Brazier_SanctuaryW", {-3.8f, 0.90f, -3.9f}},
            {"Brazier_SanctuaryE", { 3.8f, 0.90f, -3.9f}},
            {"Brazier_CourtyardW", {-5.6f, 0.00f,  8.6f}},
            {"Brazier_CourtyardE", { 5.6f, 0.00f,  8.6f}},
        }};
        for (const auto& [name, basePos] : braziers) {
            const EntityId b = spawnMesh(registry, assets, name, "BronzeBrazier", "AgedBronze", basePos);
            addStaticBoxCollider(registry, b, {0.48f, 0.72f, 0.48f}, {0.0f, 0.72f, 0.0f});

            const EntityId coals = spawnMesh(registry, assets, name + "_Coals", "BrazierCoals", "GlowingCoals",
                                             glm::vec3(0.0f, 1.30f, 0.0f), {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
            registry.setParent(coals, b);

            const EntityId light = registry.createEntity(name + "_Light");
            auto& lt = registry.add<TransformComponent>(light);
            lt.position = basePos + glm::vec3(0.0f, 1.72f, 0.0f);
            auto& lc = registry.add<LightComponent>(light);
            lc.type = LightType::Point;
            lc.color = {1.0f, 0.50f, 0.12f};
            lc.intensity = 44.0f;
            lc.range = 17.0f;
            auto& sc = registry.add<ScriptComponent>(light);
            sc.scriptPath = "assets/scripts/brazier_flicker.luau";
            sc.enabled = true;

            auto& audio = registry.add<AudioSourceComponent>(light);
            audio.clipName = "fire_brazier";
            audio.volume = 0.46f;
            audio.minDist = 1.2f;
            audio.maxDist = 16.0f;
            audio.loop = true;
            audio.spatial = true;
            audio.playing = true;
        }
    }

    // -------------------------------------------------------------------------
    // 8. Perimeter Balustrades, Corner Piers, Marble Urns & Scattered Ruins
    // -------------------------------------------------------------------------
    const EntityId wallRoot = registry.createEntity("CourtyardPerimeter");
    registry.add<TransformComponent>(wallRoot);
    {
        auto wall = [&](const std::string& nm, const glm::vec3& pos, float yawDeg) {
            const EntityId id = spawnMesh(registry, assets, nm, "BalustradeWall", "TravertineFlagstone", pos, {0.0f, yawDeg, 0.0f});
            addStaticBoxCollider(registry, id, {2.0f, 0.52f, 0.30f}, {0.0f, 0.52f, 0.0f});
            registry.setParent(id, wallRoot);
        };
        auto post = [&](const std::string& nm, const glm::vec3& pos) {
            const EntityId id = spawnMesh(registry, assets, nm, "StonePillarPost", "CarvedLimestone", pos);
            addStaticBoxCollider(registry, id, {0.44f, 0.65f, 0.44f}, {0.0f, 0.65f, 0.0f});
            registry.setParent(id, wallRoot);
        };

        // Low courtyard balustrade framing edges without obstructing the SE hero camera
        for (float x = -11.0f; x <= -4.5f; x += 4.2f) wall("Wall_SouthW_" + std::to_string(static_cast<int>(x)), {x, 0.0f, 14.3f}, 0.0f);
        for (float x =   4.5f; x <= 11.0f; x += 4.2f) wall("Wall_SouthE_" + std::to_string(static_cast<int>(x)), {x, 0.0f, 14.3f}, 0.0f);
        for (float z = -8.0f; z <= 12.0f; z += 4.4f) {
            wall("Wall_West_" + std::to_string(static_cast<int>(z)), {-14.2f, 0.0f, z}, 90.0f);
        }
        for (float z = -8.0f; z <= 4.0f; z += 4.4f) {
            wall("Wall_East_" + std::to_string(static_cast<int>(z)), { 14.2f, 0.0f, z}, 90.0f);
        }
        post("Post_SW", {-14.2f, 0.0f, 14.3f});
        post("Post_SE", { 14.2f, 0.0f, 14.3f});
        post("Post_NW", {-14.2f, 0.0f, -12.6f});
        post("Post_NE", { 14.2f, 0.0f, -12.6f});
        post("Post_GateW", {-3.0f, 0.0f, 14.3f});
        post("Post_GateE", { 3.0f, 0.0f, 14.3f});

        // Carved marble urns flanking front steps
        const EntityId urnW = spawnMesh(registry, assets, "MarbleUrn_West", "MarbleUrn", "CarvedMarble", {-3.55f, 0.0f, -1.6f});
        addStaticBoxCollider(registry, urnW, {0.38f, 0.65f, 0.38f}, {0.0f, 0.65f, 0.0f});
        const EntityId urnE = spawnMesh(registry, assets, "MarbleUrn_East", "MarbleUrn", "CarvedMarble", { 3.55f, 0.0f, -1.6f});
        addStaticBoxCollider(registry, urnE, {0.38f, 0.65f, 0.38f}, {0.0f, 0.65f, 0.0f});

        // Fallen ancient column drums & mossy boulders for authentic storytelling ruins
        auto addDrum = [&](const std::string& nm, const glm::vec3& pos, const glm::vec3& rot, bool dyn) {
            const EntityId d = spawnMesh(registry, assets, nm, "BrokenColumnDrum", "MossyStone", pos, rot);
            auto& rb = registry.add<RigidBodyComponent>(d);
            rb.type = dyn ? RigidBodyType::Dynamic : RigidBodyType::Static;
            rb.mass = 45.0f;
            rb.friction = 0.72f;
            rb.restitution = 0.08f;
            auto& col = registry.add<ColliderComponent>(d);
            col.type = ColliderType::Box;
            col.halfExtents = {0.44f, 0.56f, 0.44f};
        };
        addDrum("FallenDrum_East1", { 7.6f, 0.46f, 6.8f}, {90.0f, 22.0f, 0.0f}, true);
        addDrum("FallenDrum_East2", {10.9f, 0.56f, 7.6f}, {0.0f, 15.0f, 0.0f}, false);
        addDrum("FallenDrum_West1", {-11.6f, 0.46f, 10.2f}, {90.0f, -40.0f, 0.0f}, true);
        addDrum("FallenDrum_NW",    {-8.8f, 0.56f, -3.4f}, {0.0f, 70.0f, 0.0f}, false);

        const std::array<std::pair<glm::vec3, float>, 6> boulders = {{
            {{-13.0f, -0.05f,  1.2f}, 1.35f},
            {{-12.8f, -0.08f,  7.4f}, 1.60f},
            {{ 12.6f, -0.08f,  9.2f}, 1.45f},
            {{ 13.4f, -0.06f, -1.8f}, 1.85f},
            {{-12.4f, -0.04f, -11.0f}, 2.0f},
            {{ 12.2f, -0.06f, -10.4f}, 1.75f},
        }};
        for (size_t i = 0; i < boulders.size(); ++i) {
            spawnMesh(registry, assets, "MossyBoulder_" + std::to_string(i), "WeatheredBoulder", "MossyStone",
                      boulders[i].first, {0.0f, static_cast<float>(i * 63), 0.0f}, glm::vec3(boulders[i].second));
        }
    }

    // -------------------------------------------------------------------------
    // 9. Two Interactive Dynamic Physics Stacks (Blast them in Play Mode!)
    // -------------------------------------------------------------------------
    {
        // West Courtyard Wooden Crate Pyramid (3 - 2 - 1)
        const glm::vec3 westBase(-6.8f, 0.0f, 4.4f);
        const float cs = 0.90f;
        const float gap = 0.02f;
        int crateIdx = 0;
        for (int layer = 0; layer < 3; ++layer) {
            const int count = 3 - layer;
            const float y = (cs * 0.5f) + static_cast<float>(layer) * (cs + 0.004f);
            for (int i = 0; i < count; ++i) {
                const float zOff = (static_cast<float>(i) - static_cast<float>(count - 1) * 0.5f) * (cs + gap);
                const EntityId c = spawnMesh(registry, assets, "CrateStack_" + std::to_string(++crateIdx),
                                             "WoodenCrate", "CedarWood", westBase + glm::vec3(0.0f, y, zOff));
                auto& rb = registry.add<RigidBodyComponent>(c);
                rb.type = RigidBodyType::Dynamic;
                rb.mass = 11.0f;
                rb.friction = 0.62f;
                rb.restitution = 0.14f;
                auto& col = registry.add<ColliderComponent>(c);
                col.type = ColliderType::Box;
                col.halfExtents = glm::vec3(cs * 0.5f);
            }
        }

        // East Courtyard Carved Stone Block Tower (3 - 2 - 1)
        const glm::vec3 eastBase(6.8f, 0.0f, 2.2f);
        const float bw = 1.00f, bh = 0.65f, bd = 0.65f;
        int blockIdx = 0;
        for (int layer = 0; layer < 3; ++layer) {
            const int count = 3 - layer;
            const float y = (bh * 0.5f) + static_cast<float>(layer) * (bh + 0.004f);
            for (int i = 0; i < count; ++i) {
                const float zOff = (static_cast<float>(i) - static_cast<float>(count - 1) * 0.5f) * (bw + 0.02f);
                const EntityId b = spawnMesh(registry, assets, "StoneBlockStack_" + std::to_string(++blockIdx),
                                             "CarvedStoneBlock", "CarvedLimestone",
                                             eastBase + glm::vec3(0.0f, y, zOff), {0.0f, 90.0f, 0.0f});
                auto& rb = registry.add<RigidBodyComponent>(b);
                rb.type = RigidBodyType::Dynamic;
                rb.mass = 26.0f;
                rb.friction = 0.72f;
                rb.restitution = 0.08f;
                auto& col = registry.add<ColliderComponent>(b);
                col.type = ColliderType::Box;
                col.halfExtents = {bw * 0.5f, bh * 0.5f, bd * 0.5f};
            }
        }
    }

    // -------------------------------------------------------------------------
    // 10. Player Spawn (Play Mode FPS Controller) & Ambient Courtyard Wind Audio
    // -------------------------------------------------------------------------
    {
        const EntityId player = registry.createEntity("Player");
        auto& pt = registry.add<TransformComponent>(player);
        pt.position = {0.0f, 0.04f, 11.4f};
        pt.setEulerDegrees({0.0f, 0.0f, 0.0f}); // Faces -Z toward pool & sanctuary

        auto& pc = registry.add<PlayerControllerComponent>(player);
        pc.moveSpeed = 5.5f;
        pc.sprintMultiplier = 1.75f;
        pc.jumpSpeed = 5.8f;
        pc.height = 1.8f;
        pc.radius = 0.35f;
        pc.eyeHeight = 1.62f;

        auto& cam = registry.add<CameraComponent>(player);
        cam.fovDeg = 58.0f;
        cam.nearPlane = 0.1f;
        cam.farPlane = 450.0f;
        cam.primary = true;

        auto& wind = registry.add<AudioSourceComponent>(player);
        wind.clipName = "wind_ambience";
        wind.volume = 0.32f;
        wind.loop = true;
        wind.spatial = false;
        wind.playing = true;
    }

    registry.updateHierarchy();
    registry.snapshotPrevTransforms();

    HELIOS_INFO("Scene", "Built 'Sunlit Ancient Temple Courtyard' with {} entities.", registry.entityCount());
}

void buildBlankScene(Registry& registry, AssetLibrary& assets, RenderSettings& settings) {
    registry.clear();
    if (assets.meshes.empty() || assets.materials.empty() || assets.textures.empty()) {
        assets.clear();
        generateProceduralAssets(assets);
    }

    // Clean, bright sunlit studio canvas defaults (no water, no dust, crisp open horizon)
    settings.timeOfDay = 10.6f;
    settings.sunAzimuth = 215.0f;
    settings.sunIntensity = 9.5f;
    settings.fogDensity = 0.0012f;
    settings.fogHeightFalloff = 0.18f;
    settings.volumetricIntensity = 0.08f;
    settings.gtaoStrength = 0.90f;
    settings.ssgiStrength = 0.42f;
    settings.ssrStrength = 0.45f;
    settings.bloomIntensity = 0.10f;
    settings.exposureBias = 0.0f;
    settings.autoExposure = true;
    settings.taaEnabled = true;
    settings.shadowsEnabled = true;
    settings.fogEnabled = true;
    settings.iblEnabled = true;
    settings.dustEnabled = false;
    settings.tonemapMode = 0; // AgX
    settings.waterLevel = -100.0f;
    settings.skyTint = {1.0f, 1.0f, 1.0f};

    // 1. Directional SunLight
    {
        const EntityId sun = registry.createEntity("SunLight");
        auto& t = registry.add<TransformComponent>(sun);
        t.position = {0.0f, 20.0f, 0.0f};
        const glm::vec3 sunDir = computeSunDirection(settings.timeOfDay, settings.sunAzimuth);
        t.rotation = glm::quatLookAt(-sunDir, glm::vec3(0.0f, 1.0f, 0.0f));
        auto& l = registry.add<LightComponent>(sun);
        l.type = LightType::Directional;
        l.color = {1.0f, 0.96f, 0.90f};
        l.intensity = settings.sunIntensity;
        l.castShadows = true;
    }

    // 2. Flat architectural grid Ground slab flush at y = 0.0 with Static Box collider
    {
        const EntityId ground = spawnMesh(
            registry, assets, "Ground", "Cube", "EditorGrid",
            {0.0f, -0.1f, 0.0f}, {0.0f, 0.0f, 0.0f}, {120.0f, 0.2f, 120.0f}, false);
        addStaticBoxCollider(registry, ground, {0.5f, 0.5f, 0.5f});
    }

    registry.updateHierarchy();
    registry.snapshotPrevTransforms();

    HELIOS_INFO("Scene", "Built blank starter scene with {} entities.", registry.entityCount());
}

void buildOpenWorldValleyScene(Registry& registry, AssetLibrary& assets, RenderSettings& settings) {
    registry.clear();
    if (assets.meshes.empty() || assets.materials.empty() || assets.textures.empty() || assets.animations.empty()) {
        assets.clear();
        generateProceduralAssets(assets);
    }

    // Quality preset with Hardware RT + Helios TSR + Clustered Lighting + Foliage Wind
    applyQualityPreset(settings, 2);
    settings.timeOfDay = 8.8f;
    settings.sunAzimuth = 246.0f;
    settings.sunIntensity = 12.2f;
    settings.fogDensity = 0.0052f;
    settings.fogHeightFalloff = 0.16f;
    settings.volumetricIntensity = 0.70f;
    settings.waterLevel = -0.18f;
    settings.dustEnabled = true;
    settings.foliageEnabled = true;
    settings.windSpeed = 1.15f;
    settings.windDirectionDeg = 35.0f;
    settings.clusteredLighting = true;
    settings.meshletCulling = true;
    settings.upscalerMode = 1;
    settings.skyTint = {1.0f, 1.0f, 1.0f};

    // 1. SunLight
    {
        const EntityId sun = registry.createEntity("SunLight");
        auto& t = registry.add<TransformComponent>(sun);
        t.position = {0.0f, 25.0f, 0.0f};
        const glm::vec3 sunDir = computeSunDirection(settings.timeOfDay, settings.sunAzimuth);
        t.rotation = glm::quatLookAt(-sunDir, glm::vec3(0.0f, 1.0f, 0.0f));
        auto& l = registry.add<LightComponent>(sun);
        l.type = LightType::Directional;
        l.color = {1.0f, 0.92f, 0.78f};
        l.intensity = settings.sunIntensity;
        l.castShadows = true;
    }

    // 2. 128x128 Procedural Valley HeightField Terrain
    TerrainComponent valleyTerrain;
    valleyTerrain.resolution = 128;
    valleyTerrain.worldSize = 120.0f;
    valleyTerrain.maxHeight = 15.0f;
    valleyTerrain.seed = 77;
    valleyTerrain.uvTiling = 14.0f;
    valleyTerrain.castShadows = true;
    generateTerrainHeights(valleyTerrain);
    assets.addMesh(buildTerrainMesh(valleyTerrain, "ValleyTerrain"));

    const EntityId terrainEnt = spawnMesh(registry, assets, "ValleyTerrain", "ValleyTerrain", "MediterraneanTerrain", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, true);
    registry.add<TerrainComponent>(terrainEnt, valleyTerrain);

    // 3. Central Sanctuary Pavilion, Reflective Pool & Acoustic Reverb Zone
    spawnMesh(registry, assets, "PoolBed", "PoolBed", "PoolMosaic", {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
    spawnMesh(registry, assets, "PoolRimCurb", "PoolRimCurb", "CarvedMarble", {0.0f, 0.0f, 0.0f});
    spawnMesh(registry, assets, "ReflectivePoolWater", "WaterPoolPlane", "TempleWater", {0.0f, settings.waterLevel, 3.70f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);

    const EntityId pavRoot = registry.createEntity("SanctuaryPavilion");
    registry.add<TransformComponent>(pavRoot);
    auto& reverb = registry.add<AudioReverbZoneComponent>(pavRoot);
    reverb.halfExtents = {9.5f, 6.0f, 7.0f};
    reverb.decayTime = 2.4f;
    reverb.wetMix = 0.42f;
    reverb.occlusion = true;
    registry.get<TransformComponent>(pavRoot).position = {0.0f, 2.5f, -7.2f};

    auto addPavStep = [&](const std::string& nm, const std::string& mesh, const glm::vec3& pos, const glm::vec3& he, const std::string& mat) {
        const EntityId s = spawnMesh(registry, assets, nm, mesh, mat, pos);
        addStaticBoxCollider(registry, s, he);
    };
    addPavStep("Stylobate_Tier1", "StylobateTier1", {0.0f, 0.15f, -7.6f}, {8.5f, 0.15f, 5.1f}, "TravertineFlagstone");
    addPavStep("Stylobate_Tier2", "StylobateTier2", {0.0f, 0.45f, -7.6f}, {8.0f, 0.15f, 4.6f}, "CarvedLimestone");
    addPavStep("Stylobate_Tier3", "StylobateTier3", {0.0f, 0.75f, -7.6f}, {7.5f, 0.15f, 4.1f}, "CarvedMarble");
    addPavStep("FrontStep_1", "FrontStep1", {0.0f, 0.15f, -2.10f}, {2.8f, 0.15f, 0.45f}, "CarvedMarble");
    addPavStep("FrontStep_2", "FrontStep2", {0.0f, 0.45f, -2.65f}, {2.6f, 0.15f, 0.475f}, "CarvedMarble");
    addPavStep("FrontStep_3", "FrontStep3", {0.0f, 0.75f, -3.20f}, {2.4f, 0.15f, 0.45f}, "CarvedMarble");

    const float pXs[4] = {-6.0f, -2.2f, 2.2f, 6.0f};
    for (int i = 0; i < 4; ++i) {
        const EntityId cf = spawnMesh(registry, assets, "PavCol_F" + std::to_string(i), "FlutedColumn", "CarvedMarble", {pXs[i], 0.90f, -4.5f});
        addStaticBoxCollider(registry, cf, {0.58f, 3.5f, 0.58f}, {0.0f, 3.5f, 0.0f});
        const EntityId cr = spawnMesh(registry, assets, "PavCol_R" + std::to_string(i), "FlutedColumn", "CarvedMarble", {pXs[i], 0.90f, -10.3f});
        addStaticBoxCollider(registry, cr, {0.58f, 3.5f, 0.58f}, {0.0f, 3.5f, 0.0f});
    }
    for (float zb : {-4.5f, -10.3f}) {
        const std::string tag = (zb > -6.0f) ? "F" : "R";
        spawnMesh(registry, assets, "PavBeam_" + tag + "W", "EntablatureBeam", "CarvedMarble", {-4.45f, 7.90f, zb}, {0,0,0}, {4.49f/4.60f, 1, 1});
        spawnMesh(registry, assets, "PavBeam_" + tag + "C", "EntablatureBeam", "CarvedMarble", { 0.0f,  7.90f, zb}, {0,0,0}, {4.38f/4.60f, 1, 1});
        spawnMesh(registry, assets, "PavBeam_" + tag + "E", "EntablatureBeam", "CarvedMarble", { 4.45f, 7.90f, zb}, {0,0,0}, {4.49f/4.60f, 1, 1});
    }
    spawnMesh(registry, assets, "PavPediment_F", "TemplePediment", "CarvedMarble", {0.0f, 9.05f, -4.5f});
    spawnMesh(registry, assets, "PavPediment_R", "TemplePediment", "CarvedMarble", {0.0f, 9.05f, -10.3f});
    for (int i = -3; i <= 3; ++i) {
        spawnMesh(registry, assets, "PavRafter_" + std::to_string(i + 3), "SanctuaryRoofBeam", "CarvedLimestone", {static_cast<float>(i) * 1.75f, 9.15f, -7.4f});
    }

    // Altar & Levitating Golden Astrolabe Relic
    {
        const glm::vec3 altarPos(0.0f, 0.90f, -7.2f);
        const EntityId altar = spawnMesh(registry, assets, "AltarPedestal", "AltarPedestal", "CarvedMarble", altarPos);
        addStaticBoxCollider(registry, altar, {0.95f, 0.78f, 0.95f}, {0.0f, 0.78f, 0.0f});
        const glm::vec3 relicPos(0.0f, 4.18f, -7.2f);
        auto makeRelic = [&](const std::string& nm, const std::string& mesh, const std::string& mat, const glm::vec3& rot, const glm::vec3& sc) {
            const EntityId id = spawnMesh(registry, assets, nm, mesh, mat, relicPos, rot, sc);
            auto& s = registry.add<ScriptComponent>(id);
            s.scriptPath = "assets/scripts/rotating_relic.luau";
            return id;
        };
        makeRelic("Astrolabe_OuterRing", "AstrolabeRing", "AgedBronze", {0,0,14}, {1.32f,1.32f,1.32f});
        makeRelic("Astrolabe_MiddleRing", "AstrolabeRing", "GildedBronze", {28,35,0}, {0.98f,0.98f,0.98f});
        makeRelic("Astrolabe_InnerRing", "AstrolabeRing", "AgedBronze", {-18,0,46}, {0.66f,0.66f,0.66f});
        const EntityId core = makeRelic("SunRelic_Core", "SunRelicCore", "SunCoreEmissive", {0,20,0}, {0.58f,0.58f,0.58f});
        auto& ra = registry.add<AudioSourceComponent>(core);
        ra.clipName = "relic_hum"; ra.volume = 0.22f; ra.loop = true; ra.spatial = true; ra.playing = true;
    }

    // 4. GPU-Instanced Wind-Swaying Botanical Foliage Layers (10,000+ meadow blades + split bark/leaf trees!)
    auto addFoliageLayer = [&](const std::string& nm, const std::string& mesh, const std::string& mat,
                               float density, uint32_t maxInst, float radius, float minS, float maxS,
                               float wind, uint32_t seed, bool alignSlope, bool castShad) {
        const EntityId id = registry.createEntity(nm);
        registry.add<TransformComponent>(id);
        auto& fc = registry.add<FoliageComponent>(id);
        fc.meshName = mesh;
        fc.materialName = mat;
        fc.density = density;
        fc.maxInstances = maxInst;
        fc.radius = radius;
        fc.minScale = minS;
        fc.maxScale = maxS;
        fc.windStrength = wind;
        fc.seed = seed;
        fc.alignToSlope = alignSlope;
        fc.castShadows = castShad;
        scatterFoliage(fc, registry);
    };
    addFoliageLayer("ValleyGrass",         "GrassTuft",          "GrassTuftCard",     4.8f, 9500, 46.0f, 0.72f, 1.48f, 0.44f, 1337u, true,  false);
    addFoliageLayer("ValleyWildflowers",   "WildflowerTuft",     "WildflowerCard",    1.4f, 1800, 36.0f, 0.78f, 1.28f, 0.40f, 2027u, true,  false);
    addFoliageLayer("ValleyFerns",         "FernClump",          "FernCard",          1.0f,  580, 32.0f, 0.74f, 1.32f, 0.28f, 2609u, true,  false);
    addFoliageLayer("ValleyShrubs",        "MediterraneanShrub", "OliveLeafCard",     1.0f,  260, 42.0f, 0.72f, 1.24f, 0.20f, 3037u, true,  true);
    // Split trunks (MediterraneanBark, rigid) and feathery alpha-cutout crowns (leaf cards, swaying + dappled shadows)
    // Identical seed/density/radius/scale guarantees sub-millimeter trunk-to-crown alignment!
    addFoliageLayer("ValleyCypressTrunks", "CypressTreeTrunk",   "MediterraneanBark", 1.35f, 115, 52.0f, 0.85f, 1.32f, 0.02f, 4049u, false, true);
    addFoliageLayer("ValleyCypressLeaves", "CypressTreeLeaves",  "CypressLeafCard",   1.35f, 115, 52.0f, 0.85f, 1.32f, 0.14f, 4049u, false, true);
    addFoliageLayer("ValleyOliveTrunks",   "OliveTreeTrunk",     "MediterraneanBark", 0.95f,  85, 46.0f, 0.80f, 1.22f, 0.02f, 5059u, false, true);
    addFoliageLayer("ValleyOliveLeaves",   "OliveTreeLeaves",    "OliveLeafCard",     0.95f,  85, 46.0f, 0.80f, 1.22f, 0.20f, 5059u, false, true);

    // Handcrafted lush fern clusters tucked cleanly around the marble pool curb corners
    {
        const EntityId poolFerns = registry.createEntity("PoolEdgeFerns");
        registry.add<TransformComponent>(poolFerns);
        auto& fc = registry.add<FoliageComponent>(poolFerns);
        fc.meshName = "FernClump";
        fc.materialName = "FernCard";
        fc.windStrength = 0.24f;
        fc.castShadows = false;
        fc.dirty = false;
        const glm::vec3 fernSpots[] = {
            {-5.92f, 0.0f, -1.75f}, {-5.98f, 0.0f,  0.40f}, {-5.92f, 0.0f,  3.50f},
            {-5.96f, 0.0f,  6.70f}, {-5.88f, 0.0f,  9.35f}, { 5.92f, 0.0f, -1.75f},
            { 5.98f, 0.0f,  0.60f}, { 5.95f, 0.0f,  3.75f}, { 5.95f, 0.0f,  6.65f},
            { 5.88f, 0.0f,  9.35f}, {-3.35f, 0.0f,  9.95f}, { 3.35f, 0.0f,  9.95f},
        };
        for (size_t i = 0; i < sizeof(fernSpots) / sizeof(fernSpots[0]); ++i) {
            const float s = 0.56f + 0.16f * float(i % 3);
            const float yaw = float(i) * 1.17f;
            glm::mat4 mat = glm::translate(glm::mat4(1.0f), fernSpots[i])
                          * glm::rotate(glm::mat4(1.0f), yaw, glm::vec3(0, 1, 0))
                          * glm::scale(glm::mat4(1.0f), glm::vec3(s));
            fc.instances.push_back(mat);
        }
        ++fc.gpuVersion;
    }

    // Weathered travertine stepping stones guiding the viewer from the south avenue to the reflective pool
    const EntityId pathRoot = registry.createEntity("SteppingStonePath");
    registry.add<TransformComponent>(pathRoot);
    for (int i = 0; i < 10; ++i) {
        const float pz = 9.75f + static_cast<float>(i) * 1.68f;
        const float px = std::sin(static_cast<float>(i) * 0.65f) * 0.42f;
        const float py = sampleTerrainHeight(valleyTerrain, glm::vec3(0.0f), px, pz) - 0.01f;
        const float yawDeg = std::sin(static_cast<float>(i) * 1.3f) * 9.0f;
        const float sc = 0.92f + 0.14f * float(i % 2);
        const EntityId st = spawnMesh(registry, assets, "SteppingStone_" + std::to_string(i + 1),
                                      "SteppingStone", "TravertineFlagstone", {px, py, pz}, {0.0f, yawDeg, 0.0f}, {sc, 1.0f, sc}, false);
        registry.setParent(st, pathRoot);
    }

    // 5. 32 Warm Glowing Stone Lanterns (Clustered Many-Light 3D Froxel Showcase!)
    const EntityId lanternRoot = registry.createEntity("LanternNetwork");
    registry.add<TransformComponent>(lanternRoot);
    auto placeLantern = [&](int idx, float lx, float lz) {
        const float ly = sampleTerrainHeight(valleyTerrain, glm::vec3(0.0f), lx, lz);
        const EntityId post = spawnMesh(registry, assets, "StoneLantern_" + std::to_string(idx), "StoneLantern", "CarvedLimestone", {lx, ly, lz});
        addStaticBoxCollider(registry, post, {0.26f, 0.95f, 0.26f}, {0.0f, 0.95f, 0.0f});
        registry.setParent(post, lanternRoot);
        const EntityId core = spawnMesh(registry, assets, "LanternCore_" + std::to_string(idx), "LanternCore", "LanternEmissive", {0.0f, 1.42f, 0.0f}, {0,0,0}, {1,1,1}, false);
        registry.setParent(core, post);
        const EntityId lt = registry.createEntity("LanternLight_" + std::to_string(idx));
        auto& tf = registry.add<TransformComponent>(lt);
        tf.position = {0.0f, 1.48f, 0.0f};
        auto& lc = registry.add<LightComponent>(lt);
        lc.type = LightType::Point;
        lc.color = {1.0f, 0.62f, 0.24f};
        lc.intensity = 17.5f;
        lc.range = 10.5f;
        registry.setParent(lt, post);
    };
    int lIdx = 0;
    // 10 pairs along pool + south walkway (20 lanterns)
    for (int i = 0; i < 5; ++i) {
        const float z = -1.2f + static_cast<float>(i) * 3.1f;
        placeLantern(++lIdx, -5.6f, z);
        placeLantern(++lIdx,  5.6f, z);
    }
    for (int i = 0; i < 5; ++i) {
        const float z = 12.6f + static_cast<float>(i) * 3.4f;
        placeLantern(++lIdx, -3.4f, z);
        placeLantern(++lIdx,  3.4f, z);
    }
    // 12 outer valley meadow ring lanterns (32 total warm point lights!)
    for (int i = 0; i < 12; ++i) {
        const float ang = (static_cast<float>(i) / 12.0f) * kTwoPi + 0.26f;
        const float r = 19.5f;
        placeLantern(++lIdx, std::cos(ang) * r, std::sin(ang) * r);
    }

    // 6. Animated 13-Bone Skeletal Sentinel Guardian patrolling beside East Pool Plaza
    //    Reuses SentinelGuardian mesh/clips already registered in AssetLibrary (zero duplicate build/log!).
    {
        const EntityId npc = spawnMesh(registry, assets, "SentinelGuardian", "SentinelGuardian", "AgedBronze", {8.6f, 0.0f, 5.0f});
        registry.add<SkeletonComponent>(npc, buildSentinelSkeleton());
        auto& anim = registry.add<AnimatorComponent>(npc);
        anim.clipName = "Walk";
        anim.playing = true;
        anim.loop = true;
        auto& sc = registry.add<ScriptComponent>(npc);
        sc.scriptPath = "assets/scripts/sentinel_patrol.luau";
        sc.enabled = true;
    }

    // 7. Physics Showcase: West Crate Pyramid, Hinged Bronze Pendulum & Buoyant Pool Crate
    {
        const glm::vec3 westBase(-7.6f, 0.0f, 4.4f);
        const float cs = 0.90f;
        int cIdx = 0;
        for (int layer = 0; layer < 3; ++layer) {
            const int count = 3 - layer;
            const float y = cs * 0.5f + static_cast<float>(layer) * (cs + 0.004f);
            for (int i = 0; i < count; ++i) {
                const float zOff = (static_cast<float>(i) - static_cast<float>(count - 1) * 0.5f) * (cs + 0.02f);
                const EntityId c = spawnMesh(registry, assets, "ValleyCrate_" + std::to_string(++cIdx), "WoodenCrate", "CedarWood", westBase + glm::vec3(0.0f, y, zOff));
                auto& rb = registry.add<RigidBodyComponent>(c);
                rb.type = RigidBodyType::Dynamic; rb.mass = 11.0f; rb.friction = 0.62f; rb.restitution = 0.14f;
                auto& col = registry.add<ColliderComponent>(c);
                col.type = ColliderType::Box; col.halfExtents = glm::vec3(cs * 0.5f);
            }
        }

        // Hinged swinging bronze pendulum anchored overhead beside the east ruin arch
        const EntityId pend = spawnMesh(registry, assets, "SwingingPendulum", "LaunchSphere", "GildedBronze", {-7.4f, 1.9f, -1.6f}, {0,0,0}, {0.72f, 0.72f, 0.72f});
        auto& prb = registry.add<RigidBodyComponent>(pend);
        prb.type = RigidBodyType::Dynamic; prb.mass = 24.0f; prb.friction = 0.4f; prb.restitution = 0.4f; prb.linearVelocity = {3.2f, 0.0f, 0.0f};
        auto& pcol = registry.add<ColliderComponent>(pend);
        pcol.type = ColliderType::Sphere; pcol.radius = 0.5f;
        auto& pj = registry.add<JointComponent>(pend);
        pj.type = JointType::Hinge; pj.anchorLocal = {0.0f, 2.2f, 0.0f}; pj.axisLocal = {0.0f, 0.0f, 1.0f};
        pj.minAngleDeg = -75.0f; pj.maxAngleDeg = 75.0f;

        // Buoyant floating crate dropped into the turquoise reflective pool
        const EntityId floatCrate = spawnMesh(registry, assets, "BuoyantPoolCrate", "WoodenCrate", "CedarWood", {-1.6f, 0.2f, 4.2f}, {0, 24, 0}, {0.68f, 0.68f, 0.68f});
        auto& frb = registry.add<RigidBodyComponent>(floatCrate);
        frb.type = RigidBodyType::Dynamic; frb.mass = 7.5f; frb.friction = 0.5f; frb.restitution = 0.12f;
        auto& fcol = registry.add<ColliderComponent>(floatCrate);
        fcol.type = ColliderType::Box; fcol.halfExtents = glm::vec3(0.45f);
    }

    // 8. Runtime HUD Controller Script & Player Spawn
    {
        const EntityId hud = registry.createEntity("HudController");
        registry.add<TransformComponent>(hud);
        auto& sc = registry.add<ScriptComponent>(hud);
        sc.scriptPath = "assets/scripts/hud_demo.luau";
        sc.enabled = true;

        const EntityId player = registry.createEntity("Player");
        auto& pt = registry.add<TransformComponent>(player);
        pt.position = {0.0f, 0.05f, 11.8f};
        auto& pc = registry.add<PlayerControllerComponent>(player);
        pc.moveSpeed = 6.0f; pc.sprintMultiplier = 1.85f; pc.jumpSpeed = 6.2f;
        auto& cam = registry.add<CameraComponent>(player);
        cam.fovDeg = 60.0f; cam.nearPlane = 0.1f; cam.farPlane = 500.0f; cam.primary = true;
        auto& wind = registry.add<AudioSourceComponent>(player);
        wind.clipName = "wind_ambience"; wind.volume = 0.30f; wind.loop = true; wind.spatial = false; wind.playing = true;
    }

    updateAnimations(registry, assets, 0.0f);
    registry.updateHierarchy();
    registry.snapshotPrevTransforms();

    HELIOS_INFO("Scene", "Built 'Sunlit Valley' open-world showcase with {} entities.", registry.entityCount());
}

} // namespace helios

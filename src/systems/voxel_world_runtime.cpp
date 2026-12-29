#include "systems/voxel_world_runtime.hpp"

#include "core/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace helios {

namespace {

using json = nlohmann::json;

constexpr uint32_t kAtlasGrid = 16;
constexpr uint32_t kTileSize = 64;
constexpr uint32_t kAtlasSize = kAtlasGrid * kTileSize; // 1024x1024
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr size_t kMaxEmissiveBlockLights = 32;

inline float saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline glm::vec3 lerpv(const glm::vec3& a, const glm::vec3& b, float t) { return a + (b - a) * t; }
inline float smoothstep(float e0, float e1, float x) {
    const float t = saturate((x - e0) / std::max(e1 - e0, 1e-6f));
    return t * t * (3.0f - 2.0f * t);
}
inline uint8_t toU8(float v) {
    return static_cast<uint8_t>(std::clamp(std::lround(saturate(v) * 255.0f), 0l, 255l));
}
inline int wrapMod(int v, int p) {
    const int r = v % p;
    return r < 0 ? r + p : r;
}

inline uint32_t hash2i(int x, int y, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}
inline float hash2f(int x, int y, uint32_t seed) {
    return static_cast<float>(hash2i(x, y, seed) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

float tileableNoise(float u, float v, int period, uint32_t seed) {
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
    return lerpf(
        lerpf(hash2f(ix0, iy0, seed), hash2f(ix1, iy0, seed), sx),
        lerpf(hash2f(ix0, iy1, seed), hash2f(ix1, iy1, seed), sx),
        sy);
}

float tileableFbm(float u, float v, int basePeriod, int octaves, uint32_t seed) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    int period = basePeriod;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * tileableNoise(u, v, period, seed + static_cast<uint32_t>(i * 97));
        norm += amp;
        amp *= 0.5f;
        period *= 2;
    }
    return norm > 0.0f ? sum / norm : 0.5f;
}

void tileableWorley(float u, float v, int cells, uint32_t seed, float& outF1, float& outEdge, int& outCellId) {
    const float x = u * static_cast<float>(cells);
    const float y = v * static_cast<float>(cells);
    const int cx = static_cast<int>(std::floor(x));
    const int cy = static_cast<int>(std::floor(y));
    float d1Sq = 100.0f;
    float d2Sq = 100.0f;
    int bestId = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        const int ny = wrapMod(cy + dy, cells);
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = wrapMod(cx + dx, cells);
            const float px = static_cast<float>(cx + dx) + 0.14f + 0.72f * hash2f(nx, ny, seed);
            const float py = static_cast<float>(cy + dy) + 0.14f + 0.72f * hash2f(nx, ny, seed + 53u);
            const float ddx = px - x;
            const float ddy = py - y;
            const float dSq = ddx * ddx + ddy * ddy;
            if (dSq < d1Sq) {
                d2Sq = d1Sq;
                d1Sq = dSq;
                bestId = static_cast<int>(hash2i(nx, ny, seed + 91u) & 0xFFFF);
            } else if (dSq < d2Sq) {
                d2Sq = dSq;
            }
        }
    }
    outF1 = std::sqrt(d1Sq);
    outEdge = std::sqrt(d2Sq) - outF1;
    outCellId = bestId;
}

struct TileBuffers {
    std::array<glm::vec4, kTileSize * kTileSize> albedo{};   // sRGB RGBA 0..1
    std::array<float, kTileSize * kTileSize> height{};       // 0..1
    std::array<float, kTileSize * kTileSize> roughness{};    // 0..1
    std::array<float, kTileSize * kTileSize> metallic{};     // 0..1
    std::array<float, kTileSize * kTileSize> ao{};           // 0..1
    std::array<glm::vec3, kTileSize * kTileSize> emissive{}; // sRGB RGB 0..1
    bool isCutout = false;
    float normalStrength = 2.6f;

    void clear() {
        albedo.fill(glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
        height.fill(0.5f);
        roughness.fill(0.85f);
        metallic.fill(0.0f);
        ao.fill(1.0f);
        emissive.fill(glm::vec3(0.0f));
        isCutout = false;
        normalStrength = 2.6f;
    }
};

// BFS frontier RGB dilation into alpha=0 cutout pixels so GPU mipmaps never bleed black halos
void dilateTileRGB(TileBuffers& tile) {
    constexpr int W = static_cast<int>(kTileSize);
    std::array<uint8_t, kTileSize * kTileSize> filled{};
    std::deque<int> q;
    for (int i = 0; i < W * W; ++i) {
        if (tile.albedo[i].a > 0.35f) {
            filled[i] = 1;
            q.push_back(i);
        }
    }
    if (q.empty()) return;

    std::array<glm::vec3, kTileSize * kTileSize> rgb;
    for (int i = 0; i < W * W; ++i) rgb[i] = glm::vec3(tile.albedo[i]);

    while (!q.empty()) {
        const int idx = q.front();
        q.pop_front();
        const int x = idx % W;
        const int y = idx / W;
        const glm::vec3 c = rgb[idx];
        for (int dy = -1; dy <= 1; ++dy) {
            const int ny = y + dy;
            if (ny < 0 || ny >= W) continue;
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int nx = x + dx;
                if (nx < 0 || nx >= W) continue;
                const int nIdx = ny * W + nx;
                if (!filled[nIdx]) {
                    filled[nIdx] = 1;
                    rgb[nIdx] = c;
                    q.push_back(nIdx);
                }
            }
        }
    }
    for (int i = 0; i < W * W; ++i) {
        tile.albedo[i].r = rgb[i].r;
        tile.albedo[i].g = rgb[i].g;
        tile.albedo[i].b = rgb[i].b;
    }
}

void writeTileToAtlas(
    uint32_t tileIdx,
    const TileBuffers& src,
    TextureData& atlasAlbedo,
    TextureData& atlasNormal,
    TextureData& atlasOrm,
    TextureData& atlasEmissive) {
    TileBuffers tile = src;
    if (tile.isCutout) {
        dilateTileRGB(tile);
    }

    const uint32_t tx = tileIdx % kAtlasGrid;
    const uint32_t ty = tileIdx / kAtlasGrid;
    const uint32_t baseX = tx * kTileSize;
    const uint32_t baseY = ty * kTileSize;
    constexpr int TS = static_cast<int>(kTileSize);

    auto sampleH = [&](int lx, int ly) {
        return tile.height[wrapMod(ly, TS) * TS + wrapMod(lx, TS)];
    };

    for (int ly = 0; ly < TS; ++ly) {
        for (int lx = 0; lx < TS; ++lx) {
            const size_t li = static_cast<size_t>(ly) * TS + lx;
            const uint32_t ax = baseX + static_cast<uint32_t>(lx);
            const uint32_t ay = baseY + static_cast<uint32_t>(ly);
            const size_t ai = (static_cast<size_t>(ay) * kAtlasSize + ax) * 4;

            const glm::vec4& c = tile.albedo[li];
            atlasAlbedo.pixels[ai + 0] = toU8(c.r);
            atlasAlbedo.pixels[ai + 1] = toU8(c.g);
            atlasAlbedo.pixels[ai + 2] = toU8(c.b);
            atlasAlbedo.pixels[ai + 3] = toU8(c.a);

            // Sobel tangent-space normal (+X right, +Y up matching buildAxisAlignedTBN B = +Y on side faces)
            const float hL = sampleH(lx - 1, ly);
            const float hR = sampleH(lx + 1, ly);
            const float hU = sampleH(lx, ly - 1);
            const float hD = sampleH(lx, ly + 1);
            const float dx = (hL - hR) * tile.normalStrength;
            const float dy = (hU - hD) * tile.normalStrength;
            const glm::vec3 n = glm::normalize(glm::vec3(dx, dy, 1.0f));
            atlasNormal.pixels[ai + 0] = toU8(n.x * 0.5f + 0.5f);
            atlasNormal.pixels[ai + 1] = toU8(n.y * 0.5f + 0.5f);
            atlasNormal.pixels[ai + 2] = toU8(n.z * 0.5f + 0.5f);
            atlasNormal.pixels[ai + 3] = 255;

            atlasOrm.pixels[ai + 0] = toU8(tile.ao[li]);
            atlasOrm.pixels[ai + 1] = toU8(tile.roughness[li]);
            atlasOrm.pixels[ai + 2] = toU8(tile.metallic[li]);
            atlasOrm.pixels[ai + 3] = 255;

            const glm::vec3& em = tile.emissive[li];
            atlasEmissive.pixels[ai + 0] = toU8(em.r);
            atlasEmissive.pixels[ai + 1] = toU8(em.g);
            atlasEmissive.pixels[ai + 2] = toU8(em.b);
            atlasEmissive.pixels[ai + 3] = 255;
        }
    }
}

void paintGrassTop(TileBuffers& t) {
    t.clear();
    t.normalStrength = 1.8f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float macro = tileableFbm(u, v, 4, 3, 101u);
            const float blades = tileableFbm(u, v, 16, 2, 202u);
            const float micro = hash2f(static_cast<int>(x), static_cast<int>(y), 303u);
            const glm::vec3 deep(0.20f, 0.44f, 0.12f);
            const glm::vec3 mid(0.32f, 0.62f, 0.18f);
            const glm::vec3 sunlit(0.48f, 0.72f, 0.24f);
            glm::vec3 col = lerpv(deep, mid, smoothstep(0.22f, 0.72f, macro));
            col = lerpv(col, sunlit, smoothstep(0.50f, 0.88f, blades) * 0.72f);
            if (micro > 0.95f) col = lerpv(col, glm::vec3(0.58f, 0.78f, 0.30f), 0.48f);
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = 0.28f + 0.46f * blades + 0.16f * micro;
            t.roughness[i] = lerpf(0.90f, 0.72f, blades);
            t.ao[i] = lerpf(0.84f, 1.0f, blades);
        }
    }
}

void paintDirt(TileBuffers& t) {
    t.clear();
    t.normalStrength = 2.2f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float clod = tileableFbm(u, v, 6, 3, 404u);
            const float grit = tileableFbm(u, v, 16, 2, 505u);
            const float peb = hash2f(static_cast<int>(x), static_cast<int>(y), 606u);
            glm::vec3 col = lerpv(glm::vec3(0.32f, 0.22f, 0.13f), glm::vec3(0.52f, 0.36f, 0.23f), clod);
            col = lerpv(col, glm::vec3(0.58f, 0.42f, 0.28f), smoothstep(0.58f, 0.90f, grit) * 0.45f);
            float h = 0.32f + 0.44f * clod + 0.14f * grit;
            if (peb > 0.955f) {
                col = lerpv(col, glm::vec3(0.60f, 0.56f, 0.50f), 0.65f);
                h += 0.16f;
            }
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate(h);
            t.roughness[i] = lerpf(0.94f, 0.78f, grit);
            t.ao[i] = lerpf(0.80f, 1.0f, clod);
        }
    }
}

void paintGrassSide(TileBuffers& t) {
    paintDirt(t);
    t.normalStrength = 2.2f;
    for (uint32_t x = 0; x < kTileSize; ++x) {
        const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
        const float hang = 0.20f + 0.12f * tileableFbm(u, 0.1f, 8, 2, 707u)
                         + 0.045f * std::sin(u * kTwoPi * 7.0f + hash2f(static_cast<int>(x), 0, 708u) * 2.0f);
        for (uint32_t y = 0; y < kTileSize; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            if (v <= hang) {
                const float blades = tileableFbm(u, v, 16, 2, 202u);
                const float rimFade = smoothstep(hang, std::max(0.0f, hang - 0.05f), v);
                glm::vec3 col = lerpv(glm::vec3(0.24f, 0.48f, 0.14f), glm::vec3(0.46f, 0.70f, 0.22f), 0.45f * blades + 0.55f * (1.0f - v / std::max(hang, 0.05f)));
                col = lerpv(col * 0.84f, col, rimFade);
                t.albedo[i] = glm::vec4(col, 1.0f);
                t.height[i] = saturate(0.72f + 0.22f * blades);
                t.roughness[i] = lerpf(0.88f, 0.72f, blades);
                t.ao[i] = lerpf(0.88f, 1.0f, rimFade);
            } else if (v <= hang + 0.06f) {
                const float shadow = smoothstep(hang, hang + 0.06f, v);
                t.albedo[i] = glm::vec4(glm::vec3(t.albedo[i]) * lerpf(0.72f, 1.0f, shadow), 1.0f);
                t.ao[i] *= lerpf(0.70f, 1.0f, shadow);
            }
        }
    }
}

void paintStone(TileBuffers& t, uint32_t seed = 808u, float brightness = 1.0f) {
    t.clear();
    t.normalStrength = 1.6f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            // Clean stratified limestone/andesite without busy dark polygonal Voronoi cracks
            const float warp = tileableFbm(u, v, 4, 2, seed + 5u) * 0.08f;
            const float strata = 0.5f + 0.5f * std::sin((v * 3.0f + warp) * kTwoPi);
            const float broad = tileableFbm(u * 0.8f, v * 1.4f, 4, 3, seed);
            const float grain = tileableFbm(u, v, 16, 2, seed + 17u);
            const float micro = hash2f(static_cast<int>(x), static_cast<int>(y), seed + 29u);
            // Soft subtle bedding crevice along rare strata bands
            const float seam = smoothstep(0.0f, 0.22f, std::abs(strata - 0.5f));
            const float shade = lerpf(0.50f, 0.67f, 0.48f * broad + 0.32f * grain + 0.20f * strata)
                              * lerpf(0.92f, 1.0f, seam) * brightness;
            const glm::vec3 coolWarm(shade * 1.01f, shade * 1.00f, shade * 0.98f);
            t.albedo[i] = glm::vec4(coolWarm, 1.0f);
            t.height[i] = saturate(0.38f + 0.30f * broad + 0.20f * grain + 0.08f * strata + 0.04f * micro);
            t.roughness[i] = lerpf(0.88f, 0.66f, 0.55f * grain + 0.45f * strata);
            t.ao[i] = lerpf(0.86f, 1.0f, seam * (0.65f + 0.35f * broad));
        }
    }
}

void paintSand(TileBuffers& t) {
    t.clear();
    t.normalStrength = 2.0f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float warp = tileableFbm(u, v, 4, 2, 909u);
            const float ripple = 0.5f + 0.5f * std::sin((v * 5.0f + u * 2.0f + warp * 0.55f) * kTwoPi);
            const float grain = hash2f(static_cast<int>(x), static_cast<int>(y), 910u);
            glm::vec3 col = lerpv(glm::vec3(0.70f, 0.61f, 0.40f), glm::vec3(0.86f, 0.77f, 0.54f), 0.65f * ripple + 0.35f * warp);
            col += glm::vec3((grain - 0.5f) * 0.055f);
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate(0.28f + 0.48f * ripple + 0.14f * grain);
            t.roughness[i] = grain > 0.94f ? 0.38f : lerpf(0.88f, 0.70f, ripple);
            t.ao[i] = lerpf(0.88f, 1.0f, ripple);
        }
    }
}

void paintWoodRings(TileBuffers& t) {
    t.clear();
    t.normalStrength = 2.6f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float dx = u - 0.5f;
            const float dy = v - 0.5f;
            const float cheb = std::max(std::abs(dx), std::abs(dy));
            const float rad = std::sqrt(dx * dx + dy * dy);
            const float warp = tileableFbm(u, v, 6, 2, 1101u) * 0.04f;
            const bool barkRim = cheb > 0.415f;
            if (barkRim) {
                const float n = tileableFbm(u, v, 12, 2, 1102u);
                t.albedo[i] = glm::vec4(lerpv(glm::vec3(0.18f, 0.12f, 0.07f), glm::vec3(0.32f, 0.22f, 0.13f), n), 1.0f);
                t.height[i] = 0.25f + 0.45f * n;
                t.roughness[i] = 0.92f;
                t.ao[i] = 0.78f;
            } else {
                const float ring = 0.5f + 0.5f * std::sin((rad + warp) * kTwoPi * 10.0f);
                glm::vec3 col = lerpv(glm::vec3(0.46f, 0.32f, 0.18f), glm::vec3(0.68f, 0.51f, 0.30f), ring);
                if (rad < 0.08f) col *= 0.80f;
                t.albedo[i] = glm::vec4(col, 1.0f);
                t.height[i] = 0.45f + 0.30f * ring;
                t.roughness[i] = lerpf(0.84f, 0.66f, ring);
                t.ao[i] = lerpf(0.82f, 1.0f, ring);
            }
        }
    }
}

void paintWoodBark(TileBuffers& t) {
    t.clear();
    t.normalStrength = 4.0f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float furrow = tileableFbm(u * 2.5f, v * 0.45f, 8, 3, 1201u);
            const float grain = tileableFbm(u * 4.0f, v * 0.8f, 8, 2, 1202u);
            const float ridge = smoothstep(0.28f, 0.76f, furrow);
            glm::vec3 col = lerpv(glm::vec3(0.16f, 0.10f, 0.06f), glm::vec3(0.36f, 0.25f, 0.15f), ridge);
            col = lerpv(col, glm::vec3(0.42f, 0.31f, 0.19f), grain * 0.28f * ridge);
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate(0.15f + 0.72f * ridge + 0.13f * grain);
            t.roughness[i] = lerpf(0.96f, 0.78f, ridge);
            t.ao[i] = lerpf(0.55f, 1.0f, ridge);
        }
    }
}

void paintPlanks(TileBuffers& t) {
    t.clear();
    t.normalStrength = 3.0f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        const int plank = static_cast<int>(y / 16);
        const float localY = static_cast<float>(y % 16) / 16.0f;
        const float seamY = (localY < 0.07f || localY > 0.93f) ? 0.0f : 1.0f;
        const float jointX = (plank % 2 == 0) ? 0.5f : 0.25f;
        const float shadeVar = 0.90f + 0.18f * hash2f(plank, 3, 1301u);
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float distJ = std::min(std::abs(u - jointX), 1.0f - std::abs(u - jointX));
            const float seamX = smoothstep(0.0f, 0.025f, distJ);
            const float seam = std::min(seamY, seamX);
            const float grain = tileableFbm(u * 0.8f + plank * 0.37f, v * 4.5f, 6, 3, 1302u);
            glm::vec3 col = lerpv(glm::vec3(0.46f, 0.31f, 0.17f), glm::vec3(0.70f, 0.50f, 0.29f), grain) * shadeVar;
            col *= lerpf(0.35f, 1.0f, seam);
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate((0.40f + 0.38f * grain) * lerpf(0.25f, 1.0f, seam));
            t.roughness[i] = lerpf(0.86f, 0.58f, grain * seam);
            t.ao[i] = lerpf(0.45f, 1.0f, seam);
        }
    }
}

void paintLeaves(TileBuffers& t) {
    t.clear();
    t.isCutout = true;
    t.normalStrength = 3.2f;
    t.albedo.fill(glm::vec4(0.16f, 0.34f, 0.10f, 0.0f));
    t.height.fill(0.1f);
    t.roughness.fill(0.72f);
    t.ao.fill(0.60f);

    // Stamp 28 overlapping diamond/oval oak leaf clusters leaving ~26% dappled sky holes
    for (int k = 0; k < 28; ++k) {
        const float cx = hash2f(k, 1, 1401u) * kTileSize;
        const float cy = hash2f(k, 2, 1402u) * kTileSize;
        const float ang = hash2f(k, 3, 1403u) * kTwoPi;
        const float rx = 6.2f + 4.8f * hash2f(k, 4, 1404u);
        const float ry = 4.5f + 3.4f * hash2f(k, 5, 1405u);
        const float ca = std::cos(ang), sa = std::sin(ang);
        const float tint = hash2f(k, 6, 1406u);
        const glm::vec3 leafBase = lerpv(glm::vec3(0.14f, 0.34f, 0.09f), glm::vec3(0.32f, 0.58f, 0.15f), tint);
        const float zLayer = 0.25f + 0.72f * (static_cast<float>(k) / 28.0f);

        for (int dy = -12; dy <= 12; ++dy) {
            for (int dx = -12; dx <= 12; ++dx) {
                const float lx = dx * ca + dy * sa;
                const float ly = -dx * sa + dy * ca;
                const float d = (lx * lx) / (rx * rx) + (ly * ly) / (ry * ry);
                if (d > 1.0f) continue;
                const int px = wrapMod(static_cast<int>(std::floor(cx)) + dx, static_cast<int>(kTileSize));
                const int py = wrapMod(static_cast<int>(std::floor(cy)) + dy, static_cast<int>(kTileSize));
                const size_t i = static_cast<size_t>(py) * kTileSize + px;
                const float vein = 1.0f - smoothstep(0.0f, 0.18f, std::abs(ly / ry));
                const glm::vec3 c = lerpv(leafBase * 0.78f, leafBase * 1.18f, (1.0f - d) * 0.65f + vein * 0.35f);
                if (zLayer >= t.height[i] || t.albedo[i].a < 0.5f) {
                    t.albedo[i] = glm::vec4(c, 1.0f);
                    t.height[i] = saturate(zLayer * (0.75f + 0.25f * (1.0f - d)));
                    t.roughness[i] = lerpf(0.76f, 0.48f, (1.0f - d) * 0.7f);
                    t.ao[i] = lerpf(0.62f, 1.0f, zLayer);
                }
            }
        }
    }
}

void paintGlass(TileBuffers& t) {
    t.clear();
    t.isCutout = true;
    t.normalStrength = 2.0f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const size_t i = y * kTileSize + x;
            const int border = static_cast<int>(std::min({x, y, kTileSize - 1 - x, kTileSize - 1 - y}));
            const bool frame = border < 5;
            const bool streak1 = (x + y > 22 && x + y < 27 && x > 10 && x < 24);
            const bool streak2 = (x + y > 82 && x + y < 86 && x > 38 && x < 52);
            if (frame) {
                const float bevel = border == 2 ? 1.0f : (border < 2 ? 0.72f : 0.85f);
                t.albedo[i] = glm::vec4(glm::vec3(0.70f, 0.88f, 0.96f) * bevel, 1.0f);
                t.height[i] = border == 2 ? 0.9f : 0.7f;
                t.roughness[i] = 0.14f;
                t.metallic[i] = 0.18f;
            } else if (streak1 || streak2) {
                t.albedo[i] = glm::vec4(0.88f, 0.96f, 1.0f, 1.0f);
                t.height[i] = 0.55f;
                t.roughness[i] = 0.05f;
            } else {
                t.albedo[i] = glm::vec4(0.76f, 0.91f, 0.98f, 0.0f);
                t.height[i] = 0.5f;
                t.roughness[i] = 0.06f;
            }
        }
    }
}

void paintBedrock(TileBuffers& t) {
    paintStone(t, 1601u, 0.42f);
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float dark = tileableFbm(u, v, 8, 3, 1602u);
            const glm::vec3 base = glm::vec3(t.albedo[i]);
            t.albedo[i] = glm::vec4(base * lerpf(0.45f, 1.35f, smoothstep(0.32f, 0.74f, dark)), 1.0f);
            t.roughness[i] = lerpf(0.95f, 0.62f, dark);
        }
    }
}

void paintSnow(TileBuffers& t) {
    t.clear();
    t.normalStrength = 1.6f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float drift = tileableFbm(u, v, 4, 3, 1701u);
            const float sparkle = hash2f(static_cast<int>(x), static_cast<int>(y), 1702u);
            glm::vec3 col = lerpv(glm::vec3(0.82f, 0.88f, 0.96f), glm::vec3(0.98f, 0.99f, 1.00f), drift);
            if (sparkle > 0.965f) {
                col = glm::vec3(1.0f);
                t.roughness[i] = 0.22f;
            } else {
                t.roughness[i] = lerpf(0.82f, 0.56f, drift);
            }
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate(0.35f + 0.50f * drift);
            t.ao[i] = lerpf(0.90f, 1.0f, drift);
        }
    }
}

void paintOre(TileBuffers& t, const glm::vec3& oreColor, float oreRoughness, float oreMetal, uint32_t seed) {
    paintStone(t, 808u, 1.0f);
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            float f1 = 0.0f, edge = 0.0f;
            int cid = 0;
            tileableWorley(u, v, 5, seed, f1, edge, cid);
            if ((cid % 3) == 0 && f1 < 0.28f) {
                const float fac = smoothstep(0.28f, 0.14f, f1);
                t.albedo[i] = glm::vec4(lerpv(glm::vec3(t.albedo[i]), oreColor, fac), 1.0f);
                t.height[i] = lerpf(t.height[i], 0.88f, fac);
                t.roughness[i] = lerpf(t.roughness[i], oreRoughness, fac);
                t.metallic[i] = lerpf(0.0f, oreMetal, fac);
                t.ao[i] = lerpf(t.ao[i], 0.96f, fac);
            }
        }
    }
}

void paintGravel(TileBuffers& t) {
    t.clear();
    t.normalStrength = 4.2f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            float f1 = 0.0f, edge = 0.0f;
            int cid = 0;
            tileableWorley(u, v, 7, 1901u, f1, edge, cid);
            const float dome = smoothstep(0.0f, 0.11f, edge);
            const float tone = static_cast<float>(cid & 255) / 255.0f;
            glm::vec3 col = lerpv(glm::vec3(0.32f, 0.30f, 0.29f), glm::vec3(0.64f, 0.59f, 0.53f), tone);
            col *= lerpf(0.50f, 1.05f, dome);
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate(dome * (0.65f + 0.30f * (1.0f - f1)));
            t.roughness[i] = lerpf(0.95f, 0.72f, dome);
            t.ao[i] = lerpf(0.45f, 1.0f, dome);
        }
    }
}

void paintWaterFallback(TileBuffers& t) {
    t.clear();
    t.normalStrength = 2.0f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            const float w = tileableFbm(u, v, 6, 3, 2001u);
            t.albedo[i] = glm::vec4(lerpv(glm::vec3(0.08f, 0.36f, 0.56f), glm::vec3(0.22f, 0.62f, 0.76f), w), 0.78f);
            t.height[i] = w;
            t.roughness[i] = 0.06f;
        }
    }
}

void paintGlowstone(TileBuffers& t) {
    t.clear();
    t.normalStrength = 3.2f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            float f1 = 0.0f, edge = 0.0f;
            int cid = 0;
            tileableWorley(u, v, 5, 2101u, f1, edge, cid);
            const float cell = smoothstep(0.02f, 0.14f, edge);
            const float core = smoothstep(0.55f, 0.04f, f1);
            const glm::vec3 bronzeFrame(0.36f, 0.24f, 0.11f);
            const glm::vec3 amber(1.00f, 0.72f, 0.26f);
            const glm::vec3 brightCore(1.00f, 0.94f, 0.68f);
            glm::vec3 col = lerpv(bronzeFrame, lerpv(amber, brightCore, core), cell);
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate(lerpf(0.25f, 0.85f, cell) + core * 0.15f);
            t.roughness[i] = lerpf(0.75f, 0.25f, cell);
            t.emissive[i] = lerpv(glm::vec3(0.0f), lerpv(glm::vec3(1.0f, 0.64f, 0.18f), glm::vec3(1.0f, 0.92f, 0.64f), core), cell);
            t.ao[i] = lerpf(0.60f, 1.0f, cell);
        }
    }
}

void paintCobblestone(TileBuffers& t, bool mossy) {
    t.clear();
    t.normalStrength = 4.0f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / kTileSize;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const size_t i = y * kTileSize + x;
            float f1 = 0.0f, edge = 0.0f;
            int cid = 0;
            tileableWorley(u, v, 4, 2201u, f1, edge, cid);
            const float mortar = smoothstep(0.0f, 0.08f, edge);
            const float tone = 0.42f + 0.20f * (static_cast<float>(cid & 255) / 255.0f);
            glm::vec3 col = glm::vec3(tone * 1.01f, tone, tone * 0.97f) * lerpf(0.45f, 1.0f, mortar);
            if (mossy) {
                const float mNoise = tileableFbm(u, v, 6, 2, 2202u);
                const float mossMask = saturate((1.0f - mortar) * 0.85f + smoothstep(0.55f, 0.80f, mNoise) * 0.65f);
                col = lerpv(col, glm::vec3(0.22f, 0.40f, 0.15f), mossMask * 0.72f);
            }
            t.albedo[i] = glm::vec4(col, 1.0f);
            t.height[i] = saturate(mortar * 0.85f + 0.10f);
            t.roughness[i] = lerpf(0.95f, 0.70f, mortar);
            t.ao[i] = lerpf(0.42f, 1.0f, mortar);
        }
    }
}

void paintBrick(TileBuffers& t) {
    t.clear();
    t.normalStrength = 3.5f;
    for (uint32_t y = 0; y < kTileSize; ++y) {
        const int row = static_cast<int>(y / 16);
        const float ly = static_cast<float>(y % 16) / 16.0f;
        const float shift = (row % 2 == 0) ? 0.0f : 0.5f;
        for (uint32_t x = 0; x < kTileSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kTileSize;
            const float bx = std::fmod(u * 2.0f + shift, 1.0f);
            const size_t i = y * kTileSize + x;
            const bool mortar = (ly < 0.12f || ly > 0.88f || bx < 0.06f || bx > 0.94f);
            if (mortar) {
                t.albedo[i] = glm::vec4(0.66f, 0.63f, 0.58f, 1.0f);
                t.height[i] = 0.25f;
                t.roughness[i] = 0.94f;
                t.ao[i] = 0.55f;
            } else {
                const float g = tileableFbm(u, static_cast<float>(y) / kTileSize, 8, 2, 2301u);
                const float vVar = 0.85f + 0.28f * hash2f(static_cast<int>(u * 2.0f + shift), row, 2302u);
                glm::vec3 col = lerpv(glm::vec3(0.48f, 0.21f, 0.15f), glm::vec3(0.66f, 0.30f, 0.21f), g) * vVar;
                t.albedo[i] = glm::vec4(col, 1.0f);
                t.height[i] = 0.72f + 0.18f * g;
                t.roughness[i] = lerpf(0.88f, 0.68f, g);
                t.ao[i] = 0.96f;
            }
        }
    }
}

void addBoxColliderForMesh(MeshData& colliderMesh, const openworld::VoxelMesh& src,
                           const glm::vec3& worldOffset, const openworld::MeshGroup& grp) {
    for (uint32_t ii = 0; ii + 2 < grp.indexCount; ii += 3) {
        const uint32_t i0 = src.indices[grp.indexOffset + ii + 0];
        const uint32_t i1 = src.indices[grp.indexOffset + ii + 1];
        const uint32_t i2 = src.indices[grp.indexOffset + ii + 2];
        if (i0 >= src.positions.size() || i1 >= src.positions.size() || i2 >= src.positions.size()) continue;
        const uint32_t base = static_cast<uint32_t>(colliderMesh.vertices.size());
        for (uint32_t idx : {i0, i1, i2}) {
            Vertex v{};
            v.pos = glm::vec3(src.positions[idx][0], src.positions[idx][1], src.positions[idx][2]) + worldOffset;
            colliderMesh.vertices.push_back(v);
        }
        colliderMesh.indices.push_back(base + 0);
        colliderMesh.indices.push_back(base + 1);
        colliderMesh.indices.push_back(base + 2);
    }
}

std::string resolveWorldConfigPath(const std::string& requested) {
    const std::string fallback = "assets/world/default_open_world.json";
    std::vector<std::string> candidates;
    if (!requested.empty()) candidates.push_back(requested);
    candidates.push_back(fallback);
    candidates.push_back("../" + fallback);
    for (const auto& p : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) return p;
    }
    return requested.empty() ? fallback : requested;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

// Reconstruct face-local repeating block UVs (0..W, 0..H) so greedy quads tile
// seamlessly with zero padding shrinkage and zero grass_side edge rounding!
void appendVoxelQuad(
    MeshData& out,
    const openworld::VoxelMesh& src,
    const openworld::BlockRegistry& registry,
    uint32_t faceIdx,
    uint32_t i0, uint32_t i1, uint32_t i2, uint32_t i3,
    float invBlockSize,
    bool isWater) {
    const uint32_t verts[4] = {i0, i1, i2, i3};
    glm::vec3 pos[4];
    glm::vec3 nrm(0.0f, 1.0f, 0.0f);
    for (int k = 0; k < 4; ++k) {
        const auto& p = src.positions[verts[k]];
        pos[k] = glm::vec3(p[0], p[1], p[2]);
    }
    if (!src.normals.empty()) {
        const auto& n = src.normals[i0];
        nrm = glm::vec3(n[0], n[1], n[2]);
    }

    // Face tangent axes aligned with gbuffer.frag's buildAxisAlignedTBN & top-down texture V
    glm::vec3 uAxis(1.0f, 0.0f, 0.0f);
    glm::vec3 vAxis(0.0f, 0.0f, 1.0f);
    if (std::abs(nrm.y) > 0.5f) {
        uAxis = glm::vec3(1.0f, 0.0f, 0.0f);
        vAxis = (nrm.y > 0.0f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 0.0f, -1.0f);
    } else if (std::abs(nrm.x) > 0.5f) {
        uAxis = (nrm.x > 0.0f) ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
        vAxis = glm::vec3(0.0f, -1.0f, 0.0f); // v=0 at top (+Y) so grass_side cap sits cleanly at top edge!
    } else {
        uAxis = (nrm.z > 0.0f) ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(-1.0f, 0.0f, 0.0f);
        vAxis = glm::vec3(0.0f, -1.0f, 0.0f);
    }

    float uMin = std::numeric_limits<float>::max();
    float uMax = std::numeric_limits<float>::lowest();
    float vMin = std::numeric_limits<float>::max();
    float vMax = std::numeric_limits<float>::lowest();
    float uc[4], vc[4];
    for (int k = 0; k < 4; ++k) {
        uc[k] = glm::dot(pos[k], uAxis) * invBlockSize;
        vc[k] = glm::dot(pos[k], vAxis) * invBlockSize;
        uMin = std::min(uMin, uc[k]);
        uMax = std::max(uMax, uc[k]);
        vMin = std::min(vMin, vc[k]);
        vMax = std::max(vMax, vc[k]);
    }
    const float spanU = uMax - uMin;
    const float spanV = vMax - vMin;

    const openworld::BlockId bid = (faceIdx < src.faceBlocks.size()) ? src.faceBlocks[faceIdx] : openworld::kAirBlock;
    const openworld::BlockDefinition* def = registry.find(bid);
    const bool builtInAtlasPbr = (def != nullptr && def->id <= 14);
    const bool emissiveBlock = (def != nullptr && def->lightEmission > 0);

    // Strip fallback tint on built-in full-color PBR atlas tiles so grass_side dirt isn't tinted green
    // and dirt/stone/wood are never double-darkened!
    float invMaxTint = 1.0f;
    int bestChan = 0;
    if (builtInAtlasPbr) {
        float bestVal = def->color[0];
        if (def->color[1] > bestVal) { bestVal = def->color[1]; bestChan = 1; }
        if (def->color[2] > bestVal) { bestVal = def->color[2]; bestChan = 2; }
        invMaxTint = (bestVal > 0.05f) ? (1.0f / bestVal) : 1.0f;
    }

    const uint32_t base = static_cast<uint32_t>(out.vertices.size());
    for (int k = 0; k < 4; ++k) {
        Vertex v{};
        v.pos = pos[k];
        v.normal = nrm;
        if (isWater) {
            v.uv = glm::vec2(pos[k].x * 0.12f, pos[k].z * 0.12f);
            v.tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        } else {
            float uu = uc[k] - uMin;
            float vv = vc[k] - vMin;
            if (spanU <= 1.02f) uu = std::clamp(uu, 0.002f, 0.998f);
            if (spanV <= 1.02f) vv = std::clamp(vv, 0.002f, 0.998f);
            v.uv = glm::vec2(uu, vv);

            const auto& col = src.colors[verts[k]];
            const float tileIdx = static_cast<float>(src.tiles[verts[k]]);
            if (emissiveBlock) {
                v.tangent = glm::vec4(1.0f, 1.0f, 1.0f, tileIdx);
            } else if (builtInAtlasPbr) {
                const float light = std::clamp(col[bestChan] * invMaxTint, 0.25f, 1.15f);
                v.tangent = glm::vec4(light, light, light, tileIdx);
            } else {
                v.tangent = glm::vec4(col[0], col[1], col[2], tileIdx);
            }
        }
        out.vertices.push_back(v);
    }

    // Preserve AO-diagonal orientation from open_world::buildChunkMesh (quad indices follow emitted corner order)
    out.indices.push_back(base + 0);
    out.indices.push_back(base + 1);
    out.indices.push_back(base + 2);
    out.indices.push_back(base + 0);
    out.indices.push_back(base + 2);
    out.indices.push_back(base + 3);
}

void appendGroupQuads(
    MeshData& out,
    const openworld::VoxelMesh& src,
    const openworld::BlockRegistry& registry,
    const openworld::MeshGroup& grp,
    float invBlockSize,
    bool isWater) {
    // Each quad in VoxelMesh emits 6 indices referencing a contiguous 4-vertex block
    for (uint32_t f = 0; f < grp.faceCount; ++f) {
        const uint32_t faceIdx = grp.faceOffset + f;
        const uint32_t idxBase = grp.indexOffset + f * 6;
        if (idxBase + 5 >= src.indices.size()) break;

        // Reconstruct original 4 quad indices in winding order from the two triangles
        const uint32_t a0 = src.indices[idxBase + 0];
        const uint32_t a1 = src.indices[idxBase + 1];
        const uint32_t a2 = src.indices[idxBase + 2];
        const uint32_t b2 = src.indices[idxBase + 5];
        uint32_t a3 = b2;
        if (a3 == a0 || a3 == a1 || a3 == a2) {
            a3 = src.indices[idxBase + 4];
        }
        if (a3 == a0 || a3 == a1 || a3 == a2) {
            a3 = src.indices[idxBase + 3];
        }
        if (std::max({a0, a1, a2, a3}) >= src.positions.size()) continue;
        appendVoxelQuad(out, src, registry, faceIdx, a0, a1, a2, a3, invBlockSize, isWater);
    }
}

void assignMeshAndMaterial(
    MeshRendererComponent& mr,
    const AssetLibrary& assets,
    const std::string& meshName,
    const std::string& matName,
    bool castShadows) {
    mr.meshName = meshName;
    if (const int32_t mIdx = assets.findMeshIndex(meshName); mIdx >= 0) {
        mr.meshHandle = static_cast<MeshHandle>(mIdx + 1);
    }
    mr.materialName = matName;
    if (const int32_t matIdx = assets.findMaterialIndex(matName); matIdx >= 0) {
        mr.materialHandle = static_cast<MaterialHandle>(matIdx + 1);
    }
    mr.castShadows = castShadows;
    mr.visible = true;
}

} // namespace

// ---------------------------------------------------------------------------
// 1024x1024 (16x16 grid of 64x64) Procedural PBR Voxel Atlas
// ---------------------------------------------------------------------------
void VoxelWorldRuntime::ensureVoxelAtlasAssets(AssetLibrary& assets) {
    if (assets.findTexture("VoxelAtlas_Albedo") &&
        assets.findMaterial("VoxelAtlasOpaque") &&
        assets.findMaterial("VoxelAtlasCutout")) {
        return;
    }

    auto makeAtlasTex = [](const std::string& name, bool srgb) {
        TextureData td;
        td.name = name;
        td.width = kAtlasSize;
        td.height = kAtlasSize;
        td.channels = 4;
        td.srgb = srgb;
        td.hdr = false;
        td.pixels.assign(static_cast<size_t>(kAtlasSize) * kAtlasSize * 4, srgb ? 0 : 255);
        return td;
    };

    TextureData atlasAlbedo = makeAtlasTex("VoxelAtlas_Albedo", true);
    TextureData atlasNormal = makeAtlasTex("VoxelAtlas_Normal", false);
    TextureData atlasOrm = makeAtlasTex("VoxelAtlas_ORM", false);
    TextureData atlasEmissive = makeAtlasTex("VoxelAtlas_Emissive", true);

    // Clear normal map default to flat (128,128,255), emissive to pure black (0,0,0)
    for (size_t i = 0; i < static_cast<size_t>(kAtlasSize) * kAtlasSize; ++i) {
        atlasAlbedo.pixels[i * 4 + 3] = 255;
        atlasNormal.pixels[i * 4 + 0] = 128;
        atlasNormal.pixels[i * 4 + 1] = 128;
        atlasNormal.pixels[i * 4 + 2] = 255;
        atlasNormal.pixels[i * 4 + 3] = 255;
        atlasOrm.pixels[i * 4 + 0] = 255;
        atlasOrm.pixels[i * 4 + 1] = 220;
        atlasOrm.pixels[i * 4 + 2] = 0;
        atlasOrm.pixels[i * 4 + 3] = 255;
        atlasEmissive.pixels[i * 4 + 0] = 0;
        atlasEmissive.pixels[i * 4 + 1] = 0;
        atlasEmissive.pixels[i * 4 + 2] = 0;
        atlasEmissive.pixels[i * 4 + 3] = 255;
    }

    TileBuffers tile;
    paintGrassTop(tile);          writeTileToAtlas(0,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintGrassSide(tile);         writeTileToAtlas(1,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintDirt(tile);              writeTileToAtlas(2,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintStone(tile);             writeTileToAtlas(3,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintSand(tile);              writeTileToAtlas(4,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintWoodRings(tile);         writeTileToAtlas(5,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintWoodBark(tile);          writeTileToAtlas(6,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintPlanks(tile);            writeTileToAtlas(7,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintLeaves(tile);            writeTileToAtlas(8,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintGlass(tile);             writeTileToAtlas(9,  tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintBedrock(tile);           writeTileToAtlas(10, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintSnow(tile);              writeTileToAtlas(11, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintOre(tile, {0.10f, 0.10f, 0.12f}, 0.34f, 0.05f, 1801u); writeTileToAtlas(12, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintGravel(tile);            writeTileToAtlas(13, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintWaterFallback(tile);     writeTileToAtlas(14, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintGlowstone(tile);         writeTileToAtlas(15, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);

    // Bonus row 1 tiles for custom worlds / prefabs
    paintCobblestone(tile, false); writeTileToAtlas(16, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintCobblestone(tile, true);  writeTileToAtlas(17, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintOre(tile, {0.72f, 0.56f, 0.44f}, 0.32f, 0.85f, 1802u); writeTileToAtlas(18, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintOre(tile, {0.94f, 0.76f, 0.24f}, 0.24f, 0.96f, 1803u); writeTileToAtlas(19, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);
    paintBrick(tile);              writeTileToAtlas(20, tile, atlasAlbedo, atlasNormal, atlasOrm, atlasEmissive);

    assets.addTexture(std::move(atlasAlbedo));
    assets.addTexture(std::move(atlasNormal));
    assets.addTexture(std::move(atlasOrm));
    assets.addTexture(std::move(atlasEmissive));

    {
        MaterialDesc m;
        m.name = "VoxelAtlasOpaque";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 1.0f;
        m.normalScale = 1.0f;
        m.aoStrength = 1.0f;
        m.emissiveColor = {1.0f, 1.0f, 1.0f};
        m.emissiveIntensity = 12.0f; // Multiplies VoxelAtlas_Emissive (pure black on tiles 0..14!)
        m.albedoTexture = "VoxelAtlas_Albedo";
        m.normalTexture = "VoxelAtlas_Normal";
        m.ormTexture = "VoxelAtlas_ORM";
        m.emissiveTexture = "VoxelAtlas_Emissive";
        m.alphaCutout = false;
        m.doubleSided = false;
        assets.addMaterial(std::move(m));
    }
    {
        MaterialDesc m;
        m.name = "VoxelAtlasCutout";
        m.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
        m.roughness = 1.0f;
        m.metallic = 1.0f;
        m.normalScale = 0.95f;
        m.aoStrength = 1.0f;
        m.emissiveColor = {1.0f, 1.0f, 1.0f};
        m.emissiveIntensity = 12.0f;
        m.albedoTexture = "VoxelAtlas_Albedo";
        m.normalTexture = "VoxelAtlas_Normal";
        m.ormTexture = "VoxelAtlas_ORM";
        m.emissiveTexture = "VoxelAtlas_Emissive";
        m.alphaCutout = true;
        m.alphaCutoff = 0.38f;
        m.doubleSided = true;
        assets.addMaterial(std::move(m));
    }
    // Guarantee TempleWater exists even if called without generateProceduralAssets()
    if (!assets.findMaterial("TempleWater")) {
        MaterialDesc w;
        w.name = "TempleWater";
        w.baseColor = {0.06f, 0.34f, 0.38f, 0.85f};
        w.roughness = 0.05f;
        w.metallic = 0.0f;
        w.isWater = true;
        assets.addMaterial(std::move(w));
    }

    HELIOS_INFO("VoxelWorld", "Generated 1024x1024 (16x16 PBR) VoxelAtlas + VoxelAtlasOpaque/Cutout materials.");
}

// ---------------------------------------------------------------------------
// Config JSON Loading
// ---------------------------------------------------------------------------
void VoxelWorldRuntime::loadWorldConfigFromFile(
    const std::string& configPath,
    openworld::WorldConfig& cfg,
    openworld::BlockRegistry& blockRegistry) const {
    cfg = openworld::WorldConfig{};
    blockRegistry = openworld::BlockRegistry{};

    const std::string resolved = resolveWorldConfigPath(configPath);
    std::ifstream in(resolved);
    if (!in.is_open()) {
        HELIOS_WARN("VoxelWorld", "Could not open '{}'; using built-in open-world defaults.", resolved);
        cfg = openworld::sanitizedWorldConfig(std::move(cfg));
        return;
    }

    json doc;
    try {
        in >> doc;
    } catch (const std::exception& e) {
        HELIOS_WARN("VoxelWorld", "Failed parsing '{}': {}; using defaults.", resolved, e.what());
        cfg = openworld::sanitizedWorldConfig(std::move(cfg));
        return;
    }

    if (doc.contains("seed") && doc["seed"].is_number()) cfg.seed = doc["seed"].get<uint32_t>();

    if (doc.contains("chunk") && doc["chunk"].is_object()) {
        const auto& c = doc["chunk"];
        cfg.chunkWidth = c.value("width", cfg.chunkWidth);
        cfg.chunkDepth = c.value("depth", cfg.chunkDepth);
        cfg.chunkHeight = c.value("height", cfg.chunkHeight);
        cfg.blockSizeMeters = c.value("blockSizeMeters", cfg.blockSizeMeters);
    }

    if (doc.contains("atlas") && doc["atlas"].is_object()) {
        const auto& a = doc["atlas"];
        cfg.atlasColumns = a.value("columns", cfg.atlasColumns);
        cfg.atlasRows = a.value("rows", cfg.atlasRows);
    }

    if (doc.contains("streaming") && doc["streaming"].is_object()) {
        const auto& s = doc["streaming"];
        cfg.renderDistanceChunks = s.value("renderDistanceChunks", cfg.renderDistanceChunks);
        cfg.simulationDistanceChunks = s.value("simulationDistanceChunks", cfg.simulationDistanceChunks);
        cfg.unloadHysteresisChunks = s.value("unloadHysteresisChunks", cfg.unloadHysteresisChunks);
        cfg.lodHysteresisChunks = s.value("lodHysteresisChunks", cfg.lodHysteresisChunks);
        cfg.maxChunksLoadedPerFrame = s.value("maxChunksLoadedPerFrame", cfg.maxChunksLoadedPerFrame);
        cfg.maxChunksMeshedPerFrame = s.value("maxChunksMeshedPerFrame", cfg.maxChunksMeshedPerFrame);
        if (s.contains("lodRings") && s["lodRings"].is_array() && !s["lodRings"].empty()) {
            cfg.lodRings.clear();
            for (const auto& r : s["lodRings"]) {
                openworld::LodRing ring;
                ring.maxDistanceChunks = r.value("maxDistanceChunks", 2);
                ring.lod = r.value("lod", 0u);
                ring.meshStride = r.value("meshStride", 1u);
                ring.generateFeatures = r.value("generateFeatures", true);
                ring.simulate = r.value("simulate", false);
                cfg.lodRings.push_back(ring);
            }
        }
    }

    if (doc.contains("climate") && doc["climate"].is_object()) {
        const auto& cl = doc["climate"];
        cfg.biomeFrequency = cl.value("biomeFrequency", cfg.biomeFrequency);
        cfg.moistureFrequency = cl.value("moistureFrequency", cfg.moistureFrequency);
        cfg.temperatureFrequency = cl.value("temperatureFrequency", cfg.temperatureFrequency);
    }

    if (doc.contains("generation") && doc["generation"].is_object()) {
        const auto& g = doc["generation"];
        cfg.seaLevel = g.value("seaLevel", cfg.seaLevel);
        cfg.baseHeight = g.value("baseHeight", cfg.baseHeight);
        cfg.heightAmplitude = g.value("heightAmplitude", cfg.heightAmplitude);
        cfg.terrainFrequency = g.value("terrainFrequency", cfg.terrainFrequency);
        cfg.terrainOctaves = g.value("terrainOctaves", cfg.terrainOctaves);
        cfg.terrainPersistence = g.value("terrainPersistence", cfg.terrainPersistence);
        cfg.terrainLacunarity = g.value("terrainLacunarity", cfg.terrainLacunarity);
        cfg.mountainAmplitude = g.value("mountainAmplitude", cfg.mountainAmplitude);
        cfg.mountainFrequency = g.value("mountainFrequency", cfg.mountainFrequency);
        cfg.subsurfaceDepth = g.value("subsurfaceDepth", cfg.subsurfaceDepth);
        cfg.bedrockDepth = g.value("bedrockDepth", cfg.bedrockDepth);
        cfg.beachHeightAboveSea = g.value("beachHeightAboveSea", cfg.beachHeightAboveSea);
        cfg.snowHeightAboveSea = g.value("snowHeightAboveSea", cfg.snowHeightAboveSea);
        cfg.caveThreshold = g.value("caveThreshold", cfg.caveThreshold);
        cfg.caveFrequency = g.value("caveFrequency", cfg.caveFrequency);
        cfg.caveMinDepthBelowSurface = g.value("caveMinDepthBelowSurface", cfg.caveMinDepthBelowSurface);
        cfg.oreDensity = g.value("oreDensity", cfg.oreDensity);
        cfg.treeDensityMultiplier = g.value("treeDensityMultiplier", cfg.treeDensityMultiplier);
        if (g.contains("blocks") && g["blocks"].is_object()) {
            const auto& gb = g["blocks"];
            cfg.bedrockBlock = gb.value("bedrock", cfg.bedrockBlock);
            cfg.stoneBlock = gb.value("stone", cfg.stoneBlock);
            cfg.sandBlock = gb.value("sand", cfg.sandBlock);
            cfg.snowBlock = gb.value("snow", cfg.snowBlock);
            cfg.waterBlock = gb.value("water", cfg.waterBlock);
            cfg.trunkBlock = gb.value("trunk", cfg.trunkBlock);
            cfg.leavesBlock = gb.value("leaves", cfg.leavesBlock);
            cfg.oreBlock = gb.value("ore", cfg.oreBlock);
        }
    }

    if (doc.contains("rendering") && doc["rendering"].is_object()) {
        const auto& rc = doc["rendering"];
        cfg.rendering.ambientOcclusion = rc.value("ambientOcclusion", cfg.rendering.ambientOcclusion);
        cfg.rendering.aoStrength = rc.value("aoStrength", cfg.rendering.aoStrength);
        cfg.rendering.bottomShade = rc.value("bottomShade", cfg.rendering.bottomShade);
        cfg.rendering.cullBottomFaces = rc.value("cullBottomFaces", cfg.rendering.cullBottomFaces);
        cfg.rendering.faceShading = rc.value("faceShading", cfg.rendering.faceShading);
        cfg.rendering.frustumCulling = rc.value("frustumCulling", cfg.rendering.frustumCulling);
        cfg.rendering.maxCachedChunkMeshes = rc.value("maxCachedChunkMeshes", cfg.rendering.maxCachedChunkMeshes);
        cfg.rendering.separateTransparentPass = rc.value("separateTransparentPass", cfg.rendering.separateTransparentPass);
        cfg.rendering.topShade = rc.value("topShade", cfg.rendering.topShade);
        cfg.rendering.treatUnloadedAsAir = rc.value("treatUnloadedAsAir", cfg.rendering.treatUnloadedAsAir);
        cfg.rendering.uvPadding = rc.value("uvPadding", cfg.rendering.uvPadding);
        cfg.rendering.xShade = rc.value("xShade", cfg.rendering.xShade);
        cfg.rendering.zShade = rc.value("zShade", cfg.rendering.zShade);
        const std::string mode = rc.value("meshing", std::string("greedy"));
        cfg.rendering.meshing = (mode == "naive") ? openworld::MeshingMode::Naive : openworld::MeshingMode::Greedy;
    }

    if (doc.contains("blocks") && doc["blocks"].is_array()) {
        for (const auto& b : doc["blocks"]) {
            openworld::BlockDefinition def;
            def.id = static_cast<openworld::BlockId>(b.value("id", 0u));
            def.name = b.value("name", "");
            if (def.name.empty()) continue;
            def.displayName = b.value("displayName", def.name);
            def.materialName = b.value("materialName", "");
            def.solid = b.value("solid", true);
            def.opaque = b.value("opaque", true);
            def.collidable = b.value("collidable", true);
            def.liquid = b.value("liquid", false);
            def.hardness = b.value("hardness", 1.0f);
            def.friction = b.value("friction", 0.6f);
            def.lightEmission = static_cast<uint8_t>(std::clamp(b.value("lightEmission", 0), 0, 15));
            if (const auto* existing = blockRegistry.find(def.id)) {
                def.color = existing->color;
            }
            if (b.contains("color") && b["color"].is_array() && b["color"].size() >= 3) {
                def.color[0] = b["color"][0].get<float>();
                def.color[1] = b["color"][1].get<float>();
                def.color[2] = b["color"][2].get<float>();
                def.color[3] = (b["color"].size() >= 4) ? b["color"][3].get<float>() : 1.0f;
            }
            if (b.contains("tiles") && b["tiles"].is_object()) {
                const auto& tiles = b["tiles"];
                def.topTile = static_cast<uint16_t>(tiles.value("top", 0u));
                def.sideTile = static_cast<uint16_t>(tiles.value("side", def.topTile));
                def.bottomTile = static_cast<uint16_t>(tiles.value("bottom", def.sideTile));
            }
            blockRegistry.registerBlock(std::move(def), true);
        }
    }

    if (doc.contains("biomes") && doc["biomes"].is_array() && !doc["biomes"].empty()) {
        cfg.biomes.clear();
        for (const auto& bj : doc["biomes"]) {
            openworld::BiomeDefinition b;
            b.id = bj.value("id", "");
            b.displayName = bj.value("displayName", b.id);
            if (bj.contains("elevation") && bj["elevation"].is_array() && bj["elevation"].size() == 2) {
                b.elevationMin = bj["elevation"][0].get<float>();
                b.elevationMax = bj["elevation"][1].get<float>();
            }
            if (bj.contains("moisture") && bj["moisture"].is_array() && bj["moisture"].size() == 2) {
                b.moistureMin = bj["moisture"][0].get<float>();
                b.moistureMax = bj["moisture"][1].get<float>();
            }
            if (bj.contains("temperature") && bj["temperature"].is_array() && bj["temperature"].size() == 2) {
                b.temperatureMin = bj["temperature"][0].get<float>();
                b.temperatureMax = bj["temperature"][1].get<float>();
            }
            b.heightOffset = bj.value("heightOffset", 0.0f);
            b.heightScale = bj.value("heightScale", 1.0f);
            b.surfaceBlock = bj.value("surfaceBlock", "grass");
            b.subsurfaceBlock = bj.value("subsurfaceBlock", "dirt");
            b.underwaterBlock = bj.value("underwaterBlock", "sand");
            b.treeDensity = bj.value("treeDensity", 0.01f);
            b.foliageDensity = bj.value("foliageDensity", 0.25f);
            cfg.biomes.push_back(std::move(b));
        }
    }

    // Clamp streaming distance safely for 60–150+ FPS RT smoothness & responsive initial load
    cfg.renderDistanceChunks = std::clamp(cfg.renderDistanceChunks, 2, 8);
    cfg.simulationDistanceChunks = std::clamp(cfg.simulationDistanceChunks, 1, std::min(4, cfg.renderDistanceChunks));
    if (cfg.maxChunksLoadedPerFrame < 6) cfg.maxChunksLoadedPerFrame = 6;
    if (cfg.maxChunksMeshedPerFrame < 4) cfg.maxChunksMeshedPerFrame = 4;

    cfg = openworld::sanitizedWorldConfig(std::move(cfg));
    const auto errs = openworld::validateWorldConfig(cfg, blockRegistry);
    for (const auto& e : errs) {
        HELIOS_WARN("VoxelWorld", "Config validation: {}", e);
    }
    HELIOS_INFO("VoxelWorld", "Loaded world config '{}' (seed={}, renderDist={}, sea={}, blocks={}, biomes={}).",
                resolved, cfg.seed, cfg.renderDistanceChunks, cfg.seaLevel,
                blockRegistry.blocks().size(), cfg.biomes.size());
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
void VoxelWorldRuntime::setupAtmosphereAndSun(Registry& registry, RenderSettings& settings) {
    registry.clear();

    settings.timeOfDay = 9.0f;
    settings.sunAzimuth = 232.0f;
    settings.sunIntensity = 12.2f;
    settings.fogDensity = 0.0044f;
    settings.fogHeightFalloff = 0.14f;
    settings.volumetricIntensity = 0.52f;
    settings.gtaoStrength = 0.96f;
    settings.ssgiStrength = 0.62f;
    settings.ssrStrength = 0.86f;
    settings.bloomIntensity = 0.18f;
    settings.exposureBias = 0.0f;
    settings.autoExposure = true;
    settings.taaEnabled = true;
    settings.shadowsEnabled = true;
    settings.fogEnabled = true;
    settings.iblEnabled = true;
    settings.dustEnabled = false;
    settings.tonemapMode = 0; // AgX
    settings.waterLevel = static_cast<float>(config_.seaLevel + 1) * config_.blockSizeMeters;
    settings.skyTint = {1.0f, 1.0f, 1.0f};
    settings.rayTracingEnabled = true;
    settings.rtShadows = true;
    settings.rtReflections = true;

    sunEntity_ = registry.createEntity("SunLight");
    auto& st = registry.add<TransformComponent>(sunEntity_);
    st.position = {0.0f, 60.0f, 0.0f};
    const glm::vec3 sunDir = computeSunDirection(settings.timeOfDay, settings.sunAzimuth);
    st.rotation = glm::quatLookAt(-sunDir, glm::vec3(0.0f, 1.0f, 0.0f));
    auto& sl = registry.add<LightComponent>(sunEntity_);
    sl.type = LightType::Directional;
    sl.color = {1.0f, 0.92f, 0.78f};
    sl.intensity = settings.sunIntensity;
    sl.castShadows = true;

    rootEntity_ = registry.createEntity("VoxelOpenWorld");
    registry.add<TransformComponent>(rootEntity_);
}

void VoxelWorldRuntime::computeSafeSpawnPoint() {
    if (!world_) return;
    const float bs = config_.blockSizeMeters;
    int32_t bestX = 0;
    int32_t bestZ = 0;
    int32_t bestY = world_->sampleSurfaceHeight(0, 0);
    float bestScore = -1e9f;

    // Search a wide ring around origin to pick a scenic sunlit meadow/forest vista
    // overlooking water, green trees, and gentle rolling hills rather than bare rock.
    for (int32_t r = 0; r <= 224; r += 8) {
        const int32_t zStart = -r;
        const int32_t zEnd = r;
        for (int32_t dz = zStart; dz <= zEnd; dz += (r == 0 ? 1 : 8)) {
            for (int32_t dx = -r; dx <= r; dx += (r == 0 ? 1 : 8)) {
                if (r > 0 && std::abs(dx) != r && std::abs(dz) != r) continue;
                const auto cl = world_->sampleClimate(dx, dz);
                const auto& biome = world_->selectBiome(cl);
                const int32_t hy = world_->sampleSurfaceHeight(dx, dz);
                if (hy < config_.seaLevel + 2 || hy >= static_cast<int32_t>(config_.chunkHeight) - 10) continue;

                float score = -static_cast<float>(r) * 0.08f; // gently prefer closer spots on ties
                if (biome.id == "forest") score += 110.0f;
                else if (biome.id == "plains") score += 95.0f;
                else if (biome.id == "swamp") score += 25.0f;
                else if (biome.id == "desert") score += 15.0f;
                else score -= 40.0f;

                // Ideal elevation band: scenic knoll slightly above sea level
                const int32_t relH = hy - config_.seaLevel;
                if (relH >= 2 && relH <= 12) score += 30.0f;
                else if (relH > 16) score -= 25.0f;

                // Bonus if water shoreline AND lush forest are visible within view distance
                bool seesWater = false;
                bool seesForest = false;
                int32_t minN = hy, maxN = hy;
                for (int32_t oz = -32; oz <= 32; oz += 16) {
                    for (int32_t ox = -32; ox <= 32; ox += 16) {
                        if (ox == 0 && oz == 0) continue;
                        const int32_t nh = world_->sampleSurfaceHeight(dx + ox, dz + oz);
                        minN = std::min(minN, nh);
                        maxN = std::max(maxN, nh);
                        if (nh <= config_.seaLevel) seesWater = true;
                        const auto& nb = world_->selectBiome(world_->sampleClimate(dx + ox, dz + oz));
                        if (nb.id == "forest") seesForest = true;
                    }
                }
                if (seesWater) score += 45.0f;
                if (seesForest) score += 30.0f;
                if (maxN - minN >= 5 && maxN - minN <= 22) score += 18.0f;

                if (score > bestScore) {
                    bestScore = score;
                    bestX = dx;
                    bestZ = dz;
                    bestY = hy;
                }
            }
        }
        // Early out once we lock onto an ideal grassy forest/plains overlook with water!
        if (bestScore >= 165.0f) break;
    }

    spawnPoint_ = glm::vec3(
        (static_cast<float>(bestX) + 0.5f) * bs,
        static_cast<float>(bestY + 1) * bs + 0.15f,
        (static_cast<float>(bestZ) + 0.5f) * bs);
    lastBiomeName_ = world_->selectBiome(world_->sampleClimate(bestX, bestZ)).displayName;
}

bool VoxelWorldRuntime::init(
    const std::string& configPath,
    Registry& registry,
    AssetLibrary& assets,
    RenderSettings& settings) {
    shutdown(registry, nullptr);
    ensureVoxelAtlasAssets(assets);

    configPath_ = resolveWorldConfigPath(configPath);
    loadWorldConfigFromFile(configPath_, config_, baseRegistry_);

    world_ = std::make_unique<openworld::VoxelWorld>(config_, baseRegistry_);
    meshCache_.clear();
    chunkEntities_.clear();
    emissiveLights_.clear();

    hotbarIds_.clear();
    // Order matches default_open_world.json BlockIds 1..8 so raw BlockId & hotbar slot agree identically,
    // with slot 9 mapped to emissive glowstone for instant lantern building!
    const char* preferredHotbar[] = {
        "grass", "dirt", "stone", "sand", "wood", "planks", "leaves", "glass", "glowstone"
    };
    for (const char* nm : preferredHotbar) {
        const auto id = baseRegistry_.idOf(nm, openworld::kAirBlock);
        if (id != openworld::kAirBlock) hotbarIds_.push_back(id);
    }

    setupAtmosphereAndSun(registry, settings);
    computeSafeSpawnPoint();

    // Pre-load and mesh immediate r <= 3 ring synchronously so Frame 1 is a complete landscape!
    const openworld::ChunkCoord center = openworld::chunkCoordForBlock(
        config_,
        static_cast<int32_t>(std::floor(spawnPoint_.x / config_.blockSizeMeters)),
        static_cast<int32_t>(std::floor(spawnPoint_.z / config_.blockSizeMeters)));
    constexpr int32_t kPreloadRadius = 3;
    std::vector<openworld::ChunkRequest> initial;
    for (int32_t dz = -kPreloadRadius; dz <= kPreloadRadius; ++dz) {
        for (int32_t dx = -kPreloadRadius; dx <= kPreloadRadius; ++dx) {
            const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist > static_cast<float>(kPreloadRadius) + 0.1f) continue;
            const auto& ring = openworld::lodRingForDistance(config_, dist);
            openworld::ChunkRequest req;
            req.coord = {center.x + dx, center.z + dz};
            req.distanceChunks = dist;
            req.lod = ring.lod;
            req.meshStride = ring.meshStride;
            req.generateFeatures = ring.generateFeatures;
            req.simulate = dist <= static_cast<float>(config_.simulationDistanceChunks);
            initial.push_back(req);
        }
    }
    // Generate voxel data for all preload chunks BEFORE meshing so neighbor borders cull cleanly!
    for (const auto& req : initial) {
        world_->generateChunk(req.coord, req.generateFeatures);
    }
    for (const auto& req : initial) {
        buildAndUploadChunkEntities(req.coord, req.lod, req.meshStride, req.simulate, registry, assets, nullptr);
    }

    // Place a small welcoming stone lantern beacon right beside spawn so Play mode looks inviting immediately!
    const int32_t sx = static_cast<int32_t>(std::floor(spawnPoint_.x / config_.blockSizeMeters));
    const int32_t sz = static_cast<int32_t>(std::floor(spawnPoint_.z / config_.blockSizeMeters));
    const int32_t sy = world_->sampleSurfaceHeight(sx + 3, sz - 4);
    if (sy > config_.seaLevel) {
        const auto woodId = baseRegistry_.idOf("wood");
        const auto glowId = baseRegistry_.idOf("glowstone");
        if (woodId != openworld::kAirBlock && glowId != openworld::kAirBlock) {
            world_->setBlock({sx + 3, sy + 1, sz - 4}, woodId);
            world_->setBlock({sx + 3, sy + 2, sz - 4}, glowId);
            syncEmissiveBlockLight({sx + 3, sy + 2, sz - 4}, glowId, registry);
            remeshDirtyChunksAround({sx + 3, sy + 2, sz - 4}, registry, assets, nullptr);
        }
    }

    recomputeGreedyStats();
    registry.updateHierarchy();
    active_ = true;

    HELIOS_INFO("VoxelWorld", "Initialized live Voxel Open World: {} preload chunks, {:.1f}% greedy savings, spawn=({:.1f},{:.1f},{:.1f}) in {}.",
                chunkEntities_.size(), greedyReductionPct_, spawnPoint_.x, spawnPoint_.y, spawnPoint_.z, lastBiomeName_);
    return true;
}

std::string VoxelWorldRuntime::acquireMeshSlot(
    std::vector<std::string>& freePool,
    uint32_t& nextIdx,
    const char* prefix) {
    if (!freePool.empty()) {
        std::string name = std::move(freePool.back());
        freePool.pop_back();
        return name;
    }
    return std::string(prefix) + std::to_string(nextIdx++);
}

void VoxelWorldRuntime::recycleMeshSlot(
    std::string& slotName,
    std::vector<std::string>& freePool,
    AssetLibrary* assets) {
    if (slotName.empty()) return;
    if (assets) {
        if (const int32_t idx = assets->findMeshIndex(slotName); idx >= 0) {
            MeshData& existing = assets->meshes[static_cast<size_t>(idx)];
            if (!existing.vertices.empty() || !existing.indices.empty()) {
                existing.vertices.clear();
                existing.indices.clear();
                existing.bounds = AABB{};
                existing.sphere = BoundingSphere{};
                ++assets->version;
            }
        }
    }
    freePool.push_back(std::move(slotName));
    slotName.clear();
}

void VoxelWorldRuntime::destroyAllChunkEntities(Registry& registry, AssetLibrary* assets, IPhysicsSystem* physics) {
    for (auto& [coord, ce] : chunkEntities_) {
        if (physics && ce.hasCollider && ce.opaqueEntity != kInvalidEntity) {
            physics->removeChunkCollider(ce.opaqueEntity);
        }
        if (ce.opaqueEntity != kInvalidEntity && registry.isAlive(ce.opaqueEntity)) registry.destroyEntity(ce.opaqueEntity);
        if (ce.cutoutEntity != kInvalidEntity && registry.isAlive(ce.cutoutEntity)) registry.destroyEntity(ce.cutoutEntity);
        if (ce.liquidEntity != kInvalidEntity && registry.isAlive(ce.liquidEntity)) registry.destroyEntity(ce.liquidEntity);
        recycleMeshSlot(ce.opaqueMeshName, freeOpaqueSlots_, assets);
        recycleMeshSlot(ce.cutoutMeshName, freeCutoutSlots_, assets);
        recycleMeshSlot(ce.liquidMeshName, freeLiquidSlots_, assets);
    }
    chunkEntities_.clear();

    for (const auto& [pos, id] : emissiveLights_) {
        if (id != kInvalidEntity && registry.isAlive(id)) registry.destroyEntity(id);
    }
    emissiveLights_.clear();
}

void VoxelWorldRuntime::shutdown(Registry& registry, IPhysicsSystem* physics) {
    destroyAllChunkEntities(registry, nullptr, physics);
    if (rootEntity_ != kInvalidEntity && registry.isAlive(rootEntity_)) {
        registry.destroyEntity(rootEntity_);
    }
    rootEntity_ = kInvalidEntity;
    sunEntity_ = kInvalidEntity;
    world_.reset();
    meshCache_.clear();
    freeOpaqueSlots_.clear();
    freeCutoutSlots_.clear();
    freeLiquidSlots_.clear();
    nextOpaqueSlot_ = 0;
    nextCutoutSlot_ = 0;
    nextLiquidSlot_ = 0;
    totalSourceFaces_ = 0;
    totalEmittedFaces_ = 0;
    greedyReductionPct_ = 0.0;
    lastLoadedChunks_ = 0;
    lastCachedMeshes_ = 0;
    active_ = false;
}

void VoxelWorldRuntime::buildAndUploadChunkEntities(
    const openworld::ChunkCoord& coord,
    uint32_t lod,
    uint32_t meshStride,
    bool simulated,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics) {
    if (!world_) return;
    const auto voxelMesh = meshCache_.getOrBuild(*world_, coord, meshStride);
    if (!voxelMesh) return;

    const float bs = config_.blockSizeMeters;
    const float invBs = 1.0f / std::max(bs, 1e-4f);
    const glm::vec3 worldOrigin(
        static_cast<float>(coord.x * static_cast<int32_t>(config_.chunkWidth)) * bs,
        0.0f,
        static_cast<float>(coord.z * static_cast<int32_t>(config_.chunkDepth)) * bs);

    const std::string tag = "VoxelChunk_" + std::to_string(coord.x) + "_" + std::to_string(coord.z);

    MeshData opaqueMesh;
    MeshData cutoutMesh;
    MeshData liquidMesh;
    MeshData colliderMesh;

    for (const auto& grp : voxelMesh->groups) {
        if (grp.faceCount == 0 || grp.indexCount == 0) continue;
        if (grp.pass == openworld::RenderPass::Opaque) {
            appendGroupQuads(opaqueMesh, *voxelMesh, world_->registry(), grp, invBs, false);
            if (simulated) addBoxColliderForMesh(colliderMesh, *voxelMesh, worldOrigin, grp);
        } else if (grp.pass == openworld::RenderPass::Transparent) {
            appendGroupQuads(cutoutMesh, *voxelMesh, world_->registry(), grp, invBs, false);
            if (simulated) addBoxColliderForMesh(colliderMesh, *voxelMesh, worldOrigin, grp);
        } else {
            appendGroupQuads(liquidMesh, *voxelMesh, world_->registry(), grp, invBs, true);
        }
    }

    auto& ce = chunkEntities_[coord];
    ce.lod = lod;
    ce.meshStride = meshStride;
    ce.simulated = simulated;
    ce.sourceFaces = voxelMesh->sourceFaceCount;
    ce.emittedFaces = voxelMesh->faceCount();

    auto syncGroupEntity = [&](EntityId& slot, std::string& meshSlotName,
                               std::vector<std::string>& freePool, uint32_t& nextIdx, const char* poolPrefix,
                               MeshData& md, const std::string& matName, const std::string& suffix,
                               bool castShadows, bool isPrimaryColliderHost) {
        if (md.indices.empty()) {
            if (isPrimaryColliderHost && physics && ce.hasCollider && slot != kInvalidEntity) {
                physics->removeChunkCollider(slot);
                ce.hasCollider = false;
            }
            if (slot != kInvalidEntity && registry.isAlive(slot)) {
                registry.destroyEntity(slot);
            }
            slot = kInvalidEntity;
            recycleMeshSlot(meshSlotName, freePool, &assets);
            return;
        }
        if (meshSlotName.empty()) {
            meshSlotName = acquireMeshSlot(freePool, nextIdx, poolPrefix);
        }
        md.name = meshSlotName;
        md.materialName = matName;
        md.computeBounds();
        assets.addMesh(std::move(md));

        if (slot == kInvalidEntity || !registry.isAlive(slot)) {
            slot = registry.createEntity(tag + suffix);
            auto& tf = registry.add<TransformComponent>(slot);
            tf.position = worldOrigin;
            tf.dirty = true;
            if (rootEntity_ != kInvalidEntity && registry.isAlive(rootEntity_)) {
                registry.setParent(slot, rootEntity_);
            }
        }
        auto* mr = registry.tryGet<MeshRendererComponent>(slot);
        if (!mr) mr = &registry.add<MeshRendererComponent>(slot);
        assignMeshAndMaterial(*mr, assets, meshSlotName, matName, castShadows);

        if (isPrimaryColliderHost) {
            if (simulated) {
                auto* rb = registry.tryGet<RigidBodyComponent>(slot);
                if (!rb) rb = &registry.add<RigidBodyComponent>(slot);
                rb->type = RigidBodyType::Static;
                rb->friction = 0.72f;
                rb->restitution = 0.05f;
                rb->enabled = true;
                auto* col = registry.tryGet<ColliderComponent>(slot);
                if (!col) col = &registry.add<ColliderComponent>(slot);
                col->type = ColliderType::Mesh;
            } else {
                if (registry.has<RigidBodyComponent>(slot)) registry.remove<RigidBodyComponent>(slot);
                if (registry.has<ColliderComponent>(slot)) registry.remove<ColliderComponent>(slot);
            }
        }
    };

    syncGroupEntity(ce.opaqueEntity, ce.opaqueMeshName, freeOpaqueSlots_, nextOpaqueSlot_, "VoxelPool_Opaque_",
                    opaqueMesh, "VoxelAtlasOpaque", "_Opaque", true, true);
    syncGroupEntity(ce.cutoutEntity, ce.cutoutMeshName, freeCutoutSlots_, nextCutoutSlot_, "VoxelPool_Cutout_",
                    cutoutMesh, "VoxelAtlasCutout", "_Cutout", true, false);
    syncGroupEntity(ce.liquidEntity, ce.liquidMeshName, freeLiquidSlots_, nextLiquidSlot_, "VoxelPool_Liquid_",
                    liquidMesh, "TempleWater",      "_Liquid", false, false);

    if (physics && ce.opaqueEntity != kInvalidEntity) {
        if (simulated && !colliderMesh.indices.empty()) {
            physics->updateChunkCollider(ce.opaqueEntity, colliderMesh);
            ce.hasCollider = true;
        } else if (ce.hasCollider) {
            physics->removeChunkCollider(ce.opaqueEntity);
            ce.hasCollider = false;
        }
    }
}

void VoxelWorldRuntime::destroyChunkEntities(
    const openworld::ChunkCoord& coord,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics) {
    removeEmissiveLightsInChunk(coord, registry);
    auto it = chunkEntities_.find(coord);
    if (it == chunkEntities_.end()) return;
    ChunkEntities& ce = it->second;
    if (physics && ce.hasCollider && ce.opaqueEntity != kInvalidEntity) {
        physics->removeChunkCollider(ce.opaqueEntity);
    }
    if (ce.opaqueEntity != kInvalidEntity && registry.isAlive(ce.opaqueEntity)) registry.destroyEntity(ce.opaqueEntity);
    if (ce.cutoutEntity != kInvalidEntity && registry.isAlive(ce.cutoutEntity)) registry.destroyEntity(ce.cutoutEntity);
    if (ce.liquidEntity != kInvalidEntity && registry.isAlive(ce.liquidEntity)) registry.destroyEntity(ce.liquidEntity);
    recycleMeshSlot(ce.opaqueMeshName, freeOpaqueSlots_, &assets);
    recycleMeshSlot(ce.cutoutMeshName, freeCutoutSlots_, &assets);
    recycleMeshSlot(ce.liquidMeshName, freeLiquidSlots_, &assets);
    chunkEntities_.erase(it);
}

void VoxelWorldRuntime::remeshDirtyChunksAround(
    openworld::Vec3i worldBlock,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics) {
    if (!world_) return;
    const openworld::ChunkCoord center = openworld::chunkCoordForBlock(config_, worldBlock.x, worldBlock.z);
    // Check center + 4 cardinal + 4 diagonal neighbors (handles negative borders & corner AO cleanly)
    const openworld::ChunkCoord candidates[9] = {
        center,
        {center.x - 1, center.z},
        {center.x + 1, center.z},
        {center.x, center.z - 1},
        {center.x, center.z + 1},
        {center.x - 1, center.z - 1},
        {center.x + 1, center.z - 1},
        {center.x - 1, center.z + 1},
        {center.x + 1, center.z + 1}
    };
    for (const auto& c : candidates) {
        const auto* ch = world_->chunk(c);
        if (!ch || !ch->dirty) continue;
        auto it = chunkEntities_.find(c);
        const uint32_t lod = (it != chunkEntities_.end()) ? it->second.lod : 0u;
        const uint32_t stride = (it != chunkEntities_.end()) ? it->second.meshStride : 1u;
        const bool sim = (it != chunkEntities_.end()) ? it->second.simulated : true;
        buildAndUploadChunkEntities(c, lod, stride, sim, registry, assets, physics);
    }
    recomputeGreedyStats();
}

void VoxelWorldRuntime::syncEmissiveBlockLight(
    openworld::Vec3i worldBlock,
    openworld::BlockId newId,
    Registry& registry) {
    auto it = emissiveLights_.find(worldBlock);
    const auto* def = world_ ? world_->registry().find(newId) : nullptr;
    const bool wantsLight = (def != nullptr && def->lightEmission > 0);

    if (!wantsLight) {
        if (it != emissiveLights_.end()) {
            if (it->second != kInvalidEntity && registry.isAlive(it->second)) {
                registry.destroyEntity(it->second);
            }
            emissiveLights_.erase(it);
        }
        return;
    }

    if (it != emissiveLights_.end() && registry.isAlive(it->second)) return;
    if (emissiveLights_.size() >= kMaxEmissiveBlockLights) return;

    const float bs = config_.blockSizeMeters;
    const EntityId lid = registry.createEntity(
        "VoxelLight_" + std::to_string(worldBlock.x) + "_" + std::to_string(worldBlock.y) + "_" + std::to_string(worldBlock.z));
    auto& tf = registry.add<TransformComponent>(lid);
    tf.position = glm::vec3(
        (static_cast<float>(worldBlock.x) + 0.5f) * bs,
        (static_cast<float>(worldBlock.y) + 0.5f) * bs,
        (static_cast<float>(worldBlock.z) + 0.5f) * bs);
    auto& l = registry.add<LightComponent>(lid);
    l.type = LightType::Point;
    l.color = {1.0f, 0.78f, 0.40f};
    l.intensity = 22.0f * (static_cast<float>(def->lightEmission) / 15.0f);
    l.range = 15.0f;
    if (rootEntity_ != kInvalidEntity && registry.isAlive(rootEntity_)) {
        registry.setParent(lid, rootEntity_);
    }
    emissiveLights_[worldBlock] = lid;
}

void VoxelWorldRuntime::removeEmissiveLightsInChunk(const openworld::ChunkCoord& coord, Registry& registry) {
    for (auto it = emissiveLights_.begin(); it != emissiveLights_.end();) {
        if (openworld::chunkCoordForBlock(config_, it->first.x, it->first.z) == coord) {
            if (it->second != kInvalidEntity && registry.isAlive(it->second)) {
                registry.destroyEntity(it->second);
            }
            it = emissiveLights_.erase(it);
        } else {
            ++it;
        }
    }
}

void VoxelWorldRuntime::scanChunkEmissiveLights(const openworld::ChunkCoord&, Registry&) {
    // Emissive lights are spawned dynamically on placement / setBlock / spawn beacon to stay well within cluster budgets.
}

void VoxelWorldRuntime::recomputeGreedyStats() {
    size_t src = 0;
    size_t emitted = 0;
    for (const auto& [_, ce] : chunkEntities_) {
        src += ce.sourceFaces;
        emitted += ce.emittedFaces;
    }
    totalSourceFaces_ = src;
    totalEmittedFaces_ = emitted;
    greedyReductionPct_ = (src > 0 && emitted <= src)
        ? 100.0 * (1.0 - static_cast<double>(emitted) / static_cast<double>(src))
        : 0.0;
    lastLoadedChunks_ = world_ ? world_->loadedChunkCount() : 0;
    lastCachedMeshes_ = meshCache_.stats().entries;
}

void VoxelWorldRuntime::syncEditorState(const glm::vec3& cameraPos, EditorState& editor) const {
    editor.voxelWorldActive = active_;
    editor.voxelLoadedChunks = static_cast<int>(lastLoadedChunks_);
    editor.voxelCachedMeshes = static_cast<int>(lastCachedMeshes_);
    editor.voxelGreedyReductionPct = static_cast<float>(greedyReductionPct_);
    if (world_) {
        const float bs = config_.blockSizeMeters;
        const int32_t bx = static_cast<int32_t>(std::floor(cameraPos.x / bs));
        const int32_t bz = static_cast<int32_t>(std::floor(cameraPos.z / bs));
        editor.voxelBiomeName = world_->selectBiome(world_->sampleClimate(bx, bz)).displayName;
    }
}

void VoxelWorldRuntime::update(
    const glm::vec3& cameraPos,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics,
    EditorState& editor) {
    if (!active_ || !world_) {
        editor.voxelWorldActive = false;
        return;
    }

    if (editor.requestVoxelRegenerate) {
        editor.requestVoxelRegenerate = false;
        regenerate(editor.voxelSeed, editor.voxelRenderDistance, editor.voxelGreedyMeshing, editor.voxelAoStrength, registry, assets, physics);
    }

    const float bs = config_.blockSizeMeters;
    const openworld::ChunkCoord center = openworld::chunkCoordForBlock(
        config_,
        static_cast<int32_t>(std::floor(cameraPos.x / bs)),
        static_cast<int32_t>(std::floor(cameraPos.z / bs)));

    std::unordered_map<openworld::ChunkCoord, uint32_t, openworld::ChunkCoordHash> loadedLod;
    loadedLod.reserve(chunkEntities_.size());
    for (const auto& [coord, ce] : chunkEntities_) {
        loadedLod[coord] = ce.lod;
    }

    const auto plan = openworld::planStreaming(config_, center, loadedLod);
    bool changed = false;

    for (const auto& coord : plan.toUnload) {
        destroyChunkEntities(coord, registry, assets, physics);
        world_->unloadChunk(coord);
        meshCache_.invalidate(coord);
        changed = true;
    }

    for (const auto& req : plan.toLoad) {
        world_->generateChunk(req.coord, req.generateFeatures);
        buildAndUploadChunkEntities(req.coord, req.lod, req.meshStride, req.simulate, registry, assets, physics);
        changed = true;
    }

    for (const auto& req : plan.toUpdateLod) {
        buildAndUploadChunkEntities(req.coord, req.lod, req.meshStride, req.simulate, registry, assets, physics);
        changed = true;
    }

    if (changed) {
        recomputeGreedyStats();
        registry.updateHierarchy();
    }

    syncEditorState(cameraPos, editor);
}

// ---------------------------------------------------------------------------
// 3D Amanatides-Woo DDA Voxel Raycast + Block Editing
// ---------------------------------------------------------------------------
VoxelWorldRuntime::DdaHit VoxelWorldRuntime::raycastVoxel(const glm::vec3& origin, const glm::vec3& dir, float maxDist) const {
    DdaHit out;
    if (!world_) return out;
    const float len = glm::length(dir);
    if (!std::isfinite(len) || len < 1e-5f || !std::isfinite(maxDist) || maxDist <= 0.0f) return out;
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z)) return out;
    const glm::vec3 d = dir / len;
    const float bs = config_.blockSizeMeters;
    const glm::vec3 o = origin / bs;
    const float maxStepsDist = maxDist / bs;

    int32_t x = static_cast<int32_t>(std::floor(o.x));
    int32_t y = static_cast<int32_t>(std::floor(o.y));
    int32_t z = static_cast<int32_t>(std::floor(o.z));

    const int32_t stepX = (d.x > 0.0f) ? 1 : (d.x < 0.0f ? -1 : 0);
    const int32_t stepY = (d.y > 0.0f) ? 1 : (d.y < 0.0f ? -1 : 0);
    const int32_t stepZ = (d.z > 0.0f) ? 1 : (d.z < 0.0f ? -1 : 0);

    const float inf = std::numeric_limits<float>::infinity();
    const float tDeltaX = (stepX != 0) ? std::abs(1.0f / d.x) : inf;
    const float tDeltaY = (stepY != 0) ? std::abs(1.0f / d.y) : inf;
    const float tDeltaZ = (stepZ != 0) ? std::abs(1.0f / d.z) : inf;

    float tMaxX = (stepX > 0) ? (static_cast<float>(x + 1) - o.x) * tDeltaX
                : (stepX < 0) ? (o.x - static_cast<float>(x)) * tDeltaX : inf;
    float tMaxY = (stepY > 0) ? (static_cast<float>(y + 1) - o.y) * tDeltaY
                : (stepY < 0) ? (o.y - static_cast<float>(y)) * tDeltaY : inf;
    float tMaxZ = (stepZ > 0) ? (static_cast<float>(z + 1) - o.z) * tDeltaZ
                : (stepZ < 0) ? (o.z - static_cast<float>(z)) * tDeltaZ : inf;

    openworld::Vec3i hitNormal{0, 1, 0};
    float t = 0.0f;

    for (int iter = 0; iter < 128 && t <= maxStepsDist; ++iter) {
        if (iter > 0) {
            const auto bid = world_->getBlock({x, y, z});
            if (bid != openworld::kAirBlock) {
                const auto* def = world_->registry().find(bid);
                if (def && !def->liquid) {
                    out.hit = true;
                    out.block = {x, y, z};
                    out.normal = hitNormal;
                    out.distance = t * bs;
                    out.position = origin + d * out.distance;
                    return out;
                }
            }
        }
        if (tMaxX < tMaxY) {
            if (tMaxX < tMaxZ) {
                x += stepX;
                t = tMaxX;
                tMaxX += tDeltaX;
                hitNormal = {-stepX, 0, 0};
            } else {
                z += stepZ;
                t = tMaxZ;
                tMaxZ += tDeltaZ;
                hitNormal = {0, 0, -stepZ};
            }
        } else {
            if (tMaxY < tMaxZ) {
                y += stepY;
                t = tMaxY;
                tMaxY += tDeltaY;
                hitNormal = {0, -stepY, 0};
            } else {
                z += stepZ;
                t = tMaxZ;
                tMaxZ += tDeltaZ;
                hitNormal = {0, 0, -stepZ};
            }
        }
    }
    return out;
}

bool VoxelWorldRuntime::breakBlock(
    const glm::vec3& rayOrigin,
    const glm::vec3& rayDir,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics,
    IAudioSystem* audio) {
    if (!active_ || !world_) return false;
    const DdaHit hit = raycastVoxel(rayOrigin, rayDir, 9.0f);
    if (!hit.hit) return false;

    const auto oldId = world_->getBlock(hit.block);
    const auto* def = world_->registry().find(oldId);
    if (!def || def->hardness < 0.0f) return false; // Unbreakable (e.g. bedrock)

    if (!world_->setBlock(hit.block, openworld::kAirBlock)) return false;
    syncEmissiveBlockLight(hit.block, openworld::kAirBlock, registry);
    remeshDirtyChunksAround(hit.block, registry, assets, physics);
    registry.updateHierarchy();

    if (audio) {
        const bool woody = (def->name == "wood" || def->name == "planks" || def->name == "leaves");
        audio->playSpatialOneShot(woody ? "impact_wood" : "impact_stone", hit.position, 0.72f, 0.94f);
    }
    return true;
}

bool VoxelWorldRuntime::placeBlock(
    const glm::vec3& rayOrigin,
    const glm::vec3& rayDir,
    uint32_t blockId,
    const glm::vec3& playerPos,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics,
    IAudioSystem* audio) {
    if (!active_ || !world_) return false;
    const DdaHit hit = raycastVoxel(rayOrigin, rayDir, 9.0f);
    if (!hit.hit) return false;

    // Support both 1-based hotbar slot (1..9 from Application) and direct BlockId (e.g. 14 = glowstone)
    openworld::BlockId resolvedId = static_cast<openworld::BlockId>(blockId);
    if (blockId >= 1 && blockId <= hotbarIds_.size()) {
        resolvedId = hotbarIds_[blockId - 1];
    }
    const auto* def = world_->registry().find(resolvedId);
    if (!def || def->id == openworld::kAirBlock || def->liquid) return false;

    const openworld::Vec3i target{
        hit.block.x + hit.normal.x,
        hit.block.y + hit.normal.y,
        hit.block.z + hit.normal.z
    };
    if (target.y < 0 || target.y >= static_cast<int32_t>(config_.chunkHeight)) return false;

    // Prevent trapping the player capsule inside a freshly placed solid block
    const float bs = config_.blockSizeMeters;
    const glm::vec3 bMin(target.x * bs, target.y * bs, target.z * bs);
    const glm::vec3 bMax = bMin + glm::vec3(bs);
    const glm::vec3 pMin(playerPos.x - 0.34f, playerPos.y + 0.05f, playerPos.z - 0.34f);
    const glm::vec3 pMax(playerPos.x + 0.34f, playerPos.y + 1.78f, playerPos.z + 0.34f);
    const bool overlapsPlayer =
        def->collidable &&
        pMin.x < bMax.x && pMax.x > bMin.x &&
        pMin.y < bMax.y && pMax.y > bMin.y &&
        pMin.z < bMax.z && pMax.z > bMin.z;
    if (overlapsPlayer) return false;

    if (!world_->setBlock(target, def->id)) return false;
    syncEmissiveBlockLight(target, def->id, registry);
    remeshDirtyChunksAround(target, registry, assets, physics);
    registry.updateHierarchy();

    if (audio) {
        const bool woody = (def->name == "wood" || def->name == "planks" || def->name == "leaves");
        const glm::vec3 center = (bMin + bMax) * 0.5f;
        audio->playSpatialOneShot(woody ? "impact_wood" : "impact_stone", center, 0.65f, 1.12f);
    }
    return true;
}

bool VoxelWorldRuntime::setBlock(
    int32_t x,
    int32_t y,
    int32_t z,
    const std::string& blockName,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics) {
    if (!active_ || !world_) return false;
    const auto* def = world_->registry().findByName(blockName);
    if (!def) {
        HELIOS_WARN("VoxelWorld", "Unknown block name '{}' in setBlock.", blockName);
        return false;
    }
    if (y < 0 || y >= static_cast<int32_t>(config_.chunkHeight)) return false;

    const openworld::ChunkCoord coord = openworld::chunkCoordForBlock(config_, x, z);
    if (!world_->chunk(coord)) {
        world_->generateChunk(coord, true);
    }
    const openworld::Vec3i wb{x, y, z};
    if (!world_->setBlock(wb, def->id)) return false;
    syncEmissiveBlockLight(wb, def->id, registry);
    remeshDirtyChunksAround(wb, registry, assets, physics);
    registry.updateHierarchy();
    return true;
}

std::string VoxelWorldRuntime::getBlockName(int32_t x, int32_t y, int32_t z) const {
    if (!world_) return "air";
    const auto bid = world_->getBlock({x, y, z});
    const auto* def = world_->registry().find(bid);
    return def ? def->name : "air";
}

bool VoxelWorldRuntime::regenerate(
    uint32_t seed,
    int renderDist,
    bool greedy,
    float aoStrength,
    Registry& registry,
    AssetLibrary& assets,
    IPhysicsSystem* physics) {
    if (!active_) return false;

    destroyAllChunkEntities(registry, &assets, physics);
    if (rootEntity_ == kInvalidEntity || !registry.isAlive(rootEntity_)) {
        rootEntity_ = registry.createEntity("VoxelOpenWorld");
        registry.add<TransformComponent>(rootEntity_);
    }

    config_.seed = seed;
    config_.renderDistanceChunks = std::clamp(renderDist, 2, 10);
    config_.simulationDistanceChunks = std::clamp(config_.simulationDistanceChunks, 1, std::min(4, config_.renderDistanceChunks));
    config_.rendering.meshing = greedy ? openworld::MeshingMode::Greedy : openworld::MeshingMode::Naive;
    config_.rendering.aoStrength = std::clamp(aoStrength, 0.0f, 1.0f);
    config_ = openworld::sanitizedWorldConfig(std::move(config_));

    world_ = std::make_unique<openworld::VoxelWorld>(config_, baseRegistry_);
    meshCache_.clear();
    computeSafeSpawnPoint();

    const openworld::ChunkCoord center = openworld::chunkCoordForBlock(
        config_,
        static_cast<int32_t>(std::floor(spawnPoint_.x / config_.blockSizeMeters)),
        static_cast<int32_t>(std::floor(spawnPoint_.z / config_.blockSizeMeters)));
    const int32_t preloadR = std::min(3, config_.renderDistanceChunks);
    std::vector<openworld::ChunkRequest> initial;
    for (int32_t dz = -preloadR; dz <= preloadR; ++dz) {
        for (int32_t dx = -preloadR; dx <= preloadR; ++dx) {
            const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist > static_cast<float>(preloadR) + 0.1f) continue;
            const auto& ring = openworld::lodRingForDistance(config_, dist);
            initial.push_back({{center.x + dx, center.z + dz}, dist, ring.lod, ring.meshStride, ring.generateFeatures,
                               dist <= static_cast<float>(config_.simulationDistanceChunks)});
        }
    }
    for (const auto& req : initial) world_->generateChunk(req.coord, req.generateFeatures);
    for (const auto& req : initial) {
        buildAndUploadChunkEntities(req.coord, req.lod, req.meshStride, req.simulate, registry, assets, physics);
    }

    recomputeGreedyStats();
    registry.updateHierarchy();
    HELIOS_INFO("VoxelWorld", "Regenerated world (seed={}, renderDist={}, greedy={}, ao={:.2f}, {:.1f}% greedy savings).",
                config_.seed, config_.renderDistanceChunks, greedy, config_.rendering.aoStrength, greedyReductionPct_);
    return true;
}

std::vector<std::string> VoxelWorldRuntime::getHotbarNames() const {
    std::vector<std::string> out;
    out.reserve(hotbarIds_.size());
    for (const auto id : hotbarIds_) {
        if (const auto* def = baseRegistry_.find(id)) {
            out.push_back(def->displayName.empty() ? def->name : def->displayName);
        }
    }
    return out;
}

std::string VoxelWorldRuntime::getStatsJson() const {
    const auto cs = meshCache_.stats();
    std::ostringstream os;
    os << "{\"active\":" << (active_ ? "true" : "false")
       << ",\"seed\":" << config_.seed
       << ",\"renderDistance\":" << config_.renderDistanceChunks
       << ",\"greedyMeshing\":" << (config_.rendering.meshing == openworld::MeshingMode::Greedy ? "true" : "false")
       << ",\"aoStrength\":" << config_.rendering.aoStrength
       << ",\"loadedChunks\":" << (world_ ? world_->loadedChunkCount() : 0)
       << ",\"cachedMeshes\":" << cs.entries
       << ",\"cacheHits\":" << cs.hits
       << ",\"cacheMisses\":" << cs.misses
       << ",\"cacheBytes\":" << cs.bytes
       << ",\"sourceFaces\":" << totalSourceFaces_
       << ",\"emittedFaces\":" << totalEmittedFaces_
       << ",\"greedyReductionPct\":" << greedyReductionPct_
       << ",\"emissiveLights\":" << emissiveLights_.size()
       << ",\"biome\":\"" << jsonEscape(lastBiomeName_) << "\""
       << ",\"spawn\":[" << spawnPoint_.x << "," << spawnPoint_.y << "," << spawnPoint_.z << "]"
       << ",\"configPath\":\"" << jsonEscape(configPath_) << "\"}";
    return os.str();
}

} // namespace helios

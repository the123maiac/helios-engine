#include "systems/terrain_foliage.hpp"

#include "core/log.hpp"

#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace helios {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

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

inline uint32_t pcgHash(uint32_t v) {
    uint32_t state = v * 747796405u + 2891336453u;
    uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

inline float hash01(uint32_t seed) {
    return static_cast<float>(pcgHash(seed) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

inline float hash2(int x, int z, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(z) * 668265263u + seed * 1442695041u;
    return hash01(h);
}

float valueNoise2D(float x, float z, uint32_t seed) {
    const int x0 = static_cast<int>(std::floor(x));
    const int z0 = static_cast<int>(std::floor(z));
    const float fx = x - static_cast<float>(x0);
    const float fz = z - static_cast<float>(z0);
    const float sx = fx * fx * (3.0f - 2.0f * fx);
    const float sz = fz * fz * (3.0f - 2.0f * fz);
    return lerpf(
        lerpf(hash2(x0, z0, seed), hash2(x0 + 1, z0, seed), sx),
        lerpf(hash2(x0, z0 + 1, seed), hash2(x0 + 1, z0 + 1, seed), sx),
        sz);
}

float fbm2D(float x, float z, int octaves, uint32_t seed) {
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    float fx = x, fz = z;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * valueNoise2D(fx, fz, seed + static_cast<uint32_t>(i * 197));
        norm += amp;
        amp *= 0.5f;
        fx *= 2.03f;
        fz *= 2.03f;
    }
    return norm > 0.0f ? sum / norm : 0.0f;
}

float ridgedFbm2D(float x, float z, int octaves, uint32_t seed) {
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    float fx = x, fz = z;
    for (int i = 0; i < octaves; ++i) {
        const float n = valueNoise2D(fx, fz, seed + static_cast<uint32_t>(i * 251));
        const float r = 1.0f - std::abs(n * 2.0f - 1.0f);
        sum += amp * (r * r);
        norm += amp;
        amp *= 0.48f;
        fx *= 2.08f;
        fz *= 2.08f;
    }
    return norm > 0.0f ? sum / norm : 0.0f;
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
    const int ix0 = wrapMod(x0, period), ix1 = wrapMod(x0 + 1, period);
    const int iy0 = wrapMod(y0, period), iy1 = wrapMod(y0 + 1, period);
    return lerpf(
        lerpf(hash2(ix0, iy0, seed), hash2(ix1, iy0, seed), sx),
        lerpf(hash2(ix0, iy1, seed), hash2(ix1, iy1, seed), sx),
        sy);
}

float tileableFbm(float u, float v, int basePeriod, int octaves, uint32_t seed) {
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    int period = basePeriod;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * tileableValueNoise(u, v, period, seed + static_cast<uint32_t>(i * 97));
        norm += amp;
        amp *= 0.5f;
        period *= 2;
    }
    return norm > 0.0f ? sum / norm : 0.0f;
}

// -----------------------------------------------------------------------------
// Software Botanical Card Rasterizer Helpers (RGB bleed = zero black mip halos!)
// -----------------------------------------------------------------------------
struct CardCanvas {
    uint32_t W = 512;
    uint32_t H = 512;
    std::vector<float> r, g, b, a, h, rough;

    CardCanvas(uint32_t w, uint32_t hh)
        : W(w), H(hh),
          r(size_t(w) * hh, 0.0f), g(size_t(w) * hh, 0.0f), b(size_t(w) * hh, 0.0f),
          a(size_t(w) * hh, 0.0f), h(size_t(w) * hh, 0.5f), rough(size_t(w) * hh, 0.65f) {}

    void blendPixel(int x, int y, float cr, float cg, float cb, float alpha, float height, float rgh) {
        if (x < 0 || y < 0 || x >= int(W) || y >= int(H) || alpha <= 0.002f) return;
        const size_t idx = size_t(y) * W + size_t(x);
        const float srcA = saturate(alpha);
        const float outA = srcA + a[idx] * (1.0f - srcA);
        if (outA > 1e-4f) {
            // Painter's over blend with front-wins bias for crisp overlapping leaves
            const float w = (srcA >= 0.45f) ? saturate(srcA) : (srcA / outA);
            r[idx] = lerpf(r[idx], cr, w);
            g[idx] = lerpf(g[idx], cg, w);
            b[idx] = lerpf(b[idx], cb, w);
            h[idx] = lerpf(h[idx], height, w);
            rough[idx] = lerpf(rough[idx], rgh, w);
            a[idx] = std::max(a[idx], srcA);
        }
    }

    // Distance-to-segment helper for twigs & stems
    void drawSegment(
        glm::vec2 p0, glm::vec2 p1, float w0, float w1,
        const glm::vec3& col0, const glm::vec3& col1, float rgh = 0.86f, float hBase = 0.58f) {
        const float pad = std::max(w0, w1) + 2.0f;
        const int xMin = std::max(0, int(std::floor(std::min(p0.x, p1.x) - pad)));
        const int xMax = std::min(int(W) - 1, int(std::ceil(std::max(p0.x, p1.x) + pad)));
        const int yMin = std::max(0, int(std::floor(std::min(p0.y, p1.y) - pad)));
        const int yMax = std::min(int(H) - 1, int(std::ceil(std::max(p0.y, p1.y) + pad)));
        const glm::vec2 seg = p1 - p0;
        const float lenSq = std::max(glm::dot(seg, seg), 1e-5f);
        for (int y = yMin; y <= yMax; ++y) {
            for (int x = xMin; x <= xMax; ++x) {
                const glm::vec2 p(float(x) + 0.5f, float(y) + 0.5f);
                const float t = saturate(glm::dot(p - p0, seg) / lenSq);
                const glm::vec2 proj = p0 + seg * t;
                const float d = glm::length(p - proj);
                const float rad = lerpf(w0, w1, t);
                const float alpha = 1.0f - smoothstep(rad - 0.8f, rad + 0.9f, d);
                if (alpha <= 0.004f) continue;
                const float cyl = std::sqrt(saturate(1.0f - (d * d) / std::max(rad * rad, 1e-4f)));
                const glm::vec3 c = lerpv(col0, col1, t) * (0.72f + 0.34f * cyl);
                blendPixel(x, y, c.r, c.g, c.b, alpha, hBase + cyl * 0.16f, rgh);
            }
        }
    }

    // Lance-shaped / almond leaf with crisp midrib vein and shaded base
    void drawLeaf(
        glm::vec2 basePos, float angleRad, float length, float halfWidth,
        const glm::vec3& baseCol, const glm::vec3& tipCol, float rgh = 0.54f, float hOff = 0.62f, float arch = 0.08f) {
        const glm::vec2 dir(std::cos(angleRad), std::sin(angleRad));
        const glm::vec2 side(-dir.y, dir.x);
        const float bound = length + halfWidth + 4.0f;
        const int xMin = std::max(0, int(std::floor(basePos.x - bound)));
        const int xMax = std::min(int(W) - 1, int(std::ceil(basePos.x + bound)));
        const int yMin = std::max(0, int(std::floor(basePos.y - bound)));
        const int yMax = std::min(int(H) - 1, int(std::ceil(basePos.y + bound)));

        for (int y = yMin; y <= yMax; ++y) {
            for (int x = xMin; x <= xMax; ++x) {
                const glm::vec2 rel(float(x) + 0.5f - basePos.x, float(y) + 0.5f - basePos.y);
                const float u = glm::dot(rel, dir) / std::max(length, 1e-3f);
                if (u < -0.02f || u > 1.02f) continue;
                const float uc = saturate(u);
                const float centerShift = arch * length * std::sin(uc * kPi);
                const float v = glm::dot(rel, side) - centerShift;
                // Tapered olive / willow lance profile
                const float widthProfile = std::pow(std::sin(uc * kPi), 0.78f) * (1.0f - 0.14f * uc);
                const float wHere = std::max(0.4f, halfWidth * widthProfile);
                const float av = std::abs(v);
                const float alpha = 1.0f - smoothstep(wHere - 0.85f, wHere + 0.85f, av);
                if (alpha <= 0.004f) continue;

                const float across = saturate(av / std::max(wHere, 1e-3f));
                const float midrib = 1.0f - smoothstep(0.0f, 0.14f, across);
                const float cup = 1.0f - across * across;
                const float veinWave = 0.5f + 0.5f * std::sin((uc * 14.0f - across * 4.5f) * kPi);
                glm::vec3 c = lerpv(baseCol, tipCol, uc * 0.85f + 0.15f * (1.0f - across));
                c = lerpv(c, c * 1.18f + glm::vec3(0.04f, 0.05f, 0.02f), midrib * 0.55f);
                c *= 0.86f + 0.14f * cup + 0.06f * veinWave;
                const float height = hOff + 0.14f * cup + 0.06f * midrib - 0.04f * (1.0f - uc);
                blendPixel(x, y, c.r, c.g, c.b, alpha, height, rgh + 0.08f * across);
            }
        }
    }

    // Curved tapered grass blade from base p0 rising upward along a quadratic Bezier
    void drawCurvedBlade(
        glm::vec2 p0, glm::vec2 p1, glm::vec2 p2, float baseHalfW,
        const glm::vec3& rootCol, const glm::vec3& midCol, const glm::vec3& tipCol, float rgh = 0.60f) {
        const float pad = baseHalfW + 3.0f;
        const int xMin = std::max(0, int(std::floor(std::min({p0.x, p1.x, p2.x}) - pad)));
        const int xMax = std::min(int(W) - 1, int(std::ceil(std::max({p0.x, p1.x, p2.x}) + pad)));
        const int yMin = std::max(0, int(std::floor(std::min({p0.y, p1.y, p2.y}) - pad)));
        const int yMax = std::min(int(H) - 1, int(std::ceil(std::max({p0.y, p1.y, p2.y}) + pad)));

        constexpr int steps = 20;
        glm::vec2 prev = p0;
        for (int s = 1; s <= steps; ++s) {
            const float t0 = float(s - 1) / steps;
            const float t1 = float(s) / steps;
            const float omt = 1.0f - t1;
            const glm::vec2 curr = omt * omt * p0 + 2.0f * omt * t1 * p1 + t1 * t1 * p2;
            const float w0 = std::max(0.55f, baseHalfW * std::pow(1.0f - t0, 0.85f));
            const float w1 = std::max(0.45f, baseHalfW * std::pow(1.0f - t1, 0.85f));
            const glm::vec3 c0 = (t0 < 0.55f) ? lerpv(rootCol, midCol, t0 / 0.55f) : lerpv(midCol, tipCol, (t0 - 0.55f) / 0.45f);
            const glm::vec3 c1 = (t1 < 0.55f) ? lerpv(rootCol, midCol, t1 / 0.55f) : lerpv(midCol, tipCol, (t1 - 0.55f) / 0.45f);
            drawSegment(prev, curr, w0, w1, c0, c1, rgh, 0.50f + t0 * 0.25f);
            prev = curr;
        }
        (void)xMin; (void)xMax; (void)yMin; (void)yMax;
    }

    // Fast BFS frontier RGB dilation into alpha==0 pixels (prevents dark mip/bilinear fringes)
    void dilateRGB(int passes = 8) {
        const size_t total = size_t(W) * H;
        std::vector<uint8_t> valid(total, 0);
        std::vector<uint8_t> queued(total, 0);
        std::vector<uint32_t> frontier;
        frontier.reserve(total / 8);

        for (int y = 0; y < int(H); ++y) {
            for (int x = 0; x < int(W); ++x) {
                const size_t idx = size_t(y) * W + size_t(x);
                if (a[idx] > 0.12f) valid[idx] = 1;
            }
        }
        // Seed frontier strictly with empty pixels bordering at least one valid pixel
        for (int y = 0; y < int(H); ++y) {
            for (int x = 0; x < int(W); ++x) {
                const size_t idx = size_t(y) * W + size_t(x);
                if (valid[idx]) continue;
                bool touches = false;
                for (int dy = -1; dy <= 1 && !touches; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= int(H)) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        if (nx >= 0 && nx < int(W) && valid[size_t(ny) * W + size_t(nx)]) {
                            touches = true;
                            break;
                        }
                    }
                }
                if (touches) {
                    frontier.push_back(uint32_t(idx));
                    queued[idx] = 1;
                }
            }
        }

        std::vector<uint32_t> nextFrontier;
        nextFrontier.reserve(frontier.size());
        std::vector<uint32_t> written;
        for (int pass = 0; pass < passes && !frontier.empty(); ++pass) {
            written.clear();
            nextFrontier.clear();
            for (uint32_t uIdx : frontier) {
                const int x = int(uIdx % W);
                const int y = int(uIdx / W);
                float sr = 0, sg = 0, sb = 0, sh = 0, srg = 0, cnt = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= int(H)) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        if (nx < 0 || nx >= int(W)) continue;
                        const size_t nIdx = size_t(ny) * W + size_t(nx);
                        if (valid[nIdx]) {
                            sr += r[nIdx]; sg += g[nIdx]; sb += b[nIdx];
                            sh += h[nIdx]; srg += rough[nIdx];
                            cnt += 1.0f;
                        } else if (!queued[nIdx]) {
                            queued[nIdx] = 1;
                            nextFrontier.push_back(uint32_t(nIdx));
                        }
                    }
                }
                if (cnt > 0.0f) {
                    r[uIdx] = sr / cnt; g[uIdx] = sg / cnt; b[uIdx] = sb / cnt;
                    h[uIdx] = sh / cnt; rough[uIdx] = srg / cnt;
                    written.push_back(uIdx);
                }
            }
            for (uint32_t uIdx : written) valid[uIdx] = 1;
            frontier.swap(nextFrontier);
        }
    }

    void emitTextures(const std::string& prefix, float normalStrength, std::vector<TextureData>& out, bool preserveAlpha) {
        if (preserveAlpha) dilateRGB(10);
        TextureData alb, nrm, orm;
        alb.name = prefix + "_Albedo"; alb.width = W; alb.height = H; alb.channels = 4; alb.srgb = true;
        nrm.name = prefix + "_Normal"; nrm.width = W; nrm.height = H; nrm.channels = 4; nrm.srgb = false;
        orm.name = prefix + "_ORM";    orm.width = W; orm.height = H; orm.channels = 4; orm.srgb = false;
        alb.pixels.resize(size_t(W) * H * 4u, 255);
        nrm.pixels.resize(size_t(W) * H * 4u, 255);
        orm.pixels.resize(size_t(W) * H * 4u, 255);

        for (size_t i = 0; i < size_t(W) * H; ++i) {
            alb.pixels[i * 4 + 0] = toU8(r[i]);
            alb.pixels[i * 4 + 1] = toU8(g[i]);
            alb.pixels[i * 4 + 2] = toU8(b[i]);
            alb.pixels[i * 4 + 3] = preserveAlpha ? toU8(a[i]) : 255;

            const float ao = saturate(0.55f + 0.50f * h[i]);
            orm.pixels[i * 4 + 0] = toU8(ao);
            orm.pixels[i * 4 + 1] = toU8(rough[i]);
            orm.pixels[i * 4 + 2] = 0;
            orm.pixels[i * 4 + 3] = 255;
        }
        auto sH = [&](int x, int y) {
            return h[size_t(std::clamp(y, 0, int(H) - 1)) * W + size_t(std::clamp(x, 0, int(W) - 1))];
        };
        for (int y = 0; y < int(H); ++y) {
            for (int x = 0; x < int(W); ++x) {
                const float dX = (sH(x + 1, y - 1) + 2 * sH(x + 1, y) + sH(x + 1, y + 1)) -
                                 (sH(x - 1, y - 1) + 2 * sH(x - 1, y) + sH(x - 1, y + 1));
                const float dY = (sH(x - 1, y + 1) + 2 * sH(x, y + 1) + sH(x + 1, y + 1)) -
                                 (sH(x - 1, y - 1) + 2 * sH(x, y - 1) + sH(x + 1, y - 1));
                const glm::vec3 n = glm::normalize(glm::vec3(-dX * normalStrength, -dY * normalStrength, 1.0f));
                const size_t i = (size_t(y) * W + size_t(x)) * 4u;
                nrm.pixels[i + 0] = toU8(n.x * 0.5f + 0.5f);
                nrm.pixels[i + 1] = toU8(n.y * 0.5f + 0.5f);
                nrm.pixels[i + 2] = toU8(n.z * 0.5f + 0.5f);
                nrm.pixels[i + 3] = 255;
            }
        }
        out.push_back(std::move(alb));
        out.push_back(std::move(nrm));
        out.push_back(std::move(orm));
    }
};

// -----------------------------------------------------------------------------
// Geometry Helpers
// -----------------------------------------------------------------------------
void computeMeshTangentsAndBounds(MeshData& mesh) {
    for (auto& v : mesh.vertices) v.tangent = glm::vec4(0.0f);
    std::vector<glm::vec3> tan1(mesh.vertices.size(), glm::vec3(0.0f));
    std::vector<glm::vec3> tan2(mesh.vertices.size(), glm::vec3(0.0f));
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t i0 = mesh.indices[i], i1 = mesh.indices[i + 1], i2 = mesh.indices[i + 2];
        const auto& v0 = mesh.vertices[i0];
        const auto& v1 = mesh.vertices[i1];
        const auto& v2 = mesh.vertices[i2];
        const glm::vec3 e1 = v1.pos - v0.pos;
        const glm::vec3 e2 = v2.pos - v0.pos;
        const float du1 = v1.uv.x - v0.uv.x, dv1 = v1.uv.y - v0.uv.y;
        const float du2 = v2.uv.x - v0.uv.x, dv2 = v2.uv.y - v0.uv.y;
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
            const glm::vec3 fb = std::abs(n.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            t = glm::cross(fb, n);
        }
        t = glm::normalize(t);
        const float w = glm::dot(glm::cross(n, t), tan2[i]) < 0.0f ? -1.0f : 1.0f;
        v.tangent = glm::vec4(t, w);
    }
    mesh.computeBounds();
}

void appendBoxSimple(MeshData& m, const glm::vec3& center, const glm::vec3& size, float uvPerMeter = 0.7f) {
    const glm::vec3 h = size * 0.5f;
    struct Face { glm::vec3 n, u, v; float w, hh, d; };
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
        const float us = f.w * 2.0f * uvPerMeter;
        const float vs = f.hh * 2.0f * uvPerMeter;
        m.vertices.push_back({fc - f.u * f.w - f.v * f.hh, f.n, {0.0f, 0.0f}, {}});
        m.vertices.push_back({fc + f.u * f.w - f.v * f.hh, f.n, {us,   0.0f}, {}});
        m.vertices.push_back({fc + f.u * f.w + f.v * f.hh, f.n, {us,   vs},   {}});
        m.vertices.push_back({fc - f.u * f.w + f.v * f.hh, f.n, {0.0f, vs},   {}});
        m.indices.push_back(base + 0); m.indices.push_back(base + 1); m.indices.push_back(base + 2);
        m.indices.push_back(base + 0); m.indices.push_back(base + 2); m.indices.push_back(base + 3);
    }
}

// Curved tapered woody branch/trunk tube along a polyline of centers + radii
void appendBranchTube(
    MeshData& m,
    const std::vector<glm::vec3>& pts,
    const std::vector<float>& radii,
    int radialSegs,
    float uvScaleU,
    float uvScaleV,
    uint32_t seed) {
    if (pts.size() < 2 || pts.size() != radii.size()) return;
    const uint32_t base = static_cast<uint32_t>(m.vertices.size());
    const uint32_t stride = static_cast<uint32_t>(radialSegs + 1);
    float accumV = 0.0f;

    for (size_t i = 0; i < pts.size(); ++i) {
        if (i > 0) accumV += glm::length(pts[i] - pts[i - 1]);
        glm::vec3 tang;
        if (i == 0) tang = pts[1] - pts[0];
        else if (i + 1 == pts.size()) tang = pts[i] - pts[i - 1];
        else tang = pts[i + 1] - pts[i - 1];
        tang = glm::length(tang) > 1e-5f ? glm::normalize(tang) : glm::vec3(0, 1, 0);
        const glm::vec3 ref = std::abs(tang.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
        const glm::vec3 bU = glm::normalize(glm::cross(ref, tang));
        const glm::vec3 bV = glm::normalize(glm::cross(tang, bU));
        const float flare = (i == 0) ? 1.32f : 1.0f;

        for (int ix = 0; ix <= radialSegs; ++ix) {
            const float u = float(ix) / float(radialSegs);
            const float ang = u * kTwoPi;
            const float rootLobe = (i == 0) ? (1.0f + 0.16f * std::sin(ang * 5.0f + float(seed))) : 1.0f;
            const float gnarl = 1.0f + 0.06f * std::sin(ang * 3.0f + accumV * 2.4f + float(seed));
            const float r = radii[i] * flare * rootLobe * gnarl;
            const glm::vec3 n = glm::normalize(bU * std::cos(ang) + bV * std::sin(ang));
            m.vertices.push_back({pts[i] + n * r, n, {u * uvScaleU, accumV * uvScaleV}, {}});
        }
    }
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        for (int ix = 0; ix < radialSegs; ++ix) {
            const uint32_t i0 = base + uint32_t(i) * stride + uint32_t(ix);
            m.indices.push_back(i0); m.indices.push_back(i0 + 1); m.indices.push_back(i0 + stride + 1);
            m.indices.push_back(i0); m.indices.push_back(i0 + stride + 1); m.indices.push_back(i0 + stride);
        }
    }
}

// Curved 2-segment leaf/sprig card anchored at basePos (uv.y=0 at stem -> 1 at outer tip!)
void appendFoliageCard(
    MeshData& m,
    const glm::vec3& basePos,
    const glm::vec3& dir,
    const glm::vec3& upHint,
    float width,
    float length,
    float archDrop,
    float cupFold,
    const glm::vec3& crownCenter) {
    const glm::vec3 fwd = glm::length(dir) > 1e-5f ? glm::normalize(dir) : glm::vec3(0, 1, 0);
    glm::vec3 right = glm::cross(fwd, upHint);
    if (glm::length(right) < 1e-4f) right = glm::cross(fwd, glm::vec3(1, 0, 0));
    if (glm::length(right) < 1e-4f) right = glm::vec3(1, 0, 0);
    right = glm::normalize(right);
    const glm::vec3 bendUp = glm::normalize(glm::cross(right, fwd));

    const uint32_t base = static_cast<uint32_t>(m.vertices.size());
    const float hw = width * 0.5f;
    // 3x3 bent leaf-spray card (cupped sideways + arching lengthwise) so no flat plane silhouettes!
    for (int iy = 0; iy < 3; ++iy) {
        const float v = float(iy) * 0.5f;
        const float drop = archDrop * v * v * length;
        const glm::vec3 spine = basePos + fwd * (v * length) - bendUp * drop;
        for (int ix = 0; ix < 3; ++ix) {
            const float u = float(ix) * 0.5f;
            const float sx = (u - 0.5f) * 2.0f;
            const float fold = std::abs(sx) * cupFold * hw;
            const glm::vec3 p = spine + right * (sx * hw) + bendUp * fold;
            // Blend outward crown normal for lush volumetric canopy shading!
            glm::vec3 n = p - crownCenter;
            n = glm::length(n) > 1e-4f ? glm::normalize(n) : bendUp;
            n = glm::normalize(glm::mix(n, glm::vec3(0.0f, 1.0f, 0.0f), 0.30f));
            m.vertices.push_back({p, n, {u, v}, {}});
        }
    }
    for (int iy = 0; iy < 2; ++iy) {
        for (int ix = 0; ix < 2; ++ix) {
            const uint32_t i0 = base + uint32_t(iy * 3 + ix);
            m.indices.push_back(i0 + 0); m.indices.push_back(i0 + 1); m.indices.push_back(i0 + 4);
            m.indices.push_back(i0 + 0); m.indices.push_back(i0 + 4); m.indices.push_back(i0 + 3);
        }
    }
}

} // namespace

// -----------------------------------------------------------------------------
// Terrain Height Generation & Sampling
// -----------------------------------------------------------------------------
void generateTerrainHeights(TerrainComponent& terrain) {
    terrain.resolution = std::clamp(terrain.resolution, 16u, 256u);
    terrain.worldSize = std::max(terrain.worldSize, 16.0f);
    terrain.maxHeight = std::max(terrain.maxHeight, 0.5f);

    const uint32_t res = terrain.resolution;
    terrain.heights.assign(static_cast<size_t>(res) * res, 0.0f);

    if (!terrain.heightmapPath.empty() && std::filesystem::exists(terrain.heightmapPath)) {
        int w = 0, h = 0, ch = 0;
        if (stbi_uc* pixels = stbi_load(terrain.heightmapPath.c_str(), &w, &h, &ch, 1)) {
            for (uint32_t iz = 0; iz < res; ++iz) {
                const float v = static_cast<float>(iz) / static_cast<float>(res - 1);
                const int py = std::clamp(static_cast<int>(v * (h - 1)), 0, h - 1);
                for (uint32_t ix = 0; ix < res; ++ix) {
                    const float u = static_cast<float>(ix) / static_cast<float>(res - 1);
                    const int px = std::clamp(static_cast<int>(u * (w - 1)), 0, w - 1);
                    terrain.heights[static_cast<size_t>(iz) * res + ix] = (static_cast<float>(pixels[py * w + px]) / 255.0f) * terrain.maxHeight;
                }
            }
            stbi_image_free(pixels);
            terrain.dirty = false;
            HELIOS_INFO("Terrain", "Loaded heightmap '{}' ({}x{}).", terrain.heightmapPath, res, res);
            return;
        }
    }

    const float halfSize = terrain.worldSize * 0.5f;
    const float apronRadius = std::min(15.5f, terrain.worldSize * 0.16f);
    const float ridgeStart = apronRadius + 8.0f;
    const float ridgeEnd = halfSize * 0.94f;

    for (uint32_t iz = 0; iz < res; ++iz) {
        const float v = static_cast<float>(iz) / static_cast<float>(res - 1);
        const float wz = lerpf(-halfSize, halfSize, v);
        for (uint32_t ix = 0; ix < res; ++ix) {
            const float u = static_cast<float>(ix) / static_cast<float>(res - 1);
            const float wx = lerpf(-halfSize, halfSize, u);

            const float dist = std::sqrt(wx * wx + wz * wz);
            const float meadowMask = smoothstep(apronRadius, ridgeStart, dist);
            const float ridgeMask = smoothstep(ridgeStart * 0.95f, ridgeEnd, dist);

            const float rolling = (fbm2D(wx * 0.030f, wz * 0.030f, 4, terrain.seed) - 0.35f) * 3.2f;
            const float ridges = ridgedFbm2D(wx * 0.021f + 3.7f, wz * 0.021f - 2.1f, 4, terrain.seed + 77u);
            const float micro = (fbm2D(wx * 0.11f, wz * 0.11f, 2, terrain.seed + 313u) - 0.5f) * 0.45f;

            const float seOpen = smoothstep(0.45f, 0.96f, (wx * 0.45f + wz * 0.89f) / std::max(dist, 1.0f));
            const float ridgeAtten = 1.0f - 0.55f * seOpen * (1.0f - smoothstep(ridgeEnd * 0.82f, ridgeEnd, dist));

            float h = meadowMask * (std::max(-0.35f, rolling) + micro)
                    + ridgeMask * (ridges * terrain.maxHeight * ridgeAtten);

            const float dxPool = std::max(0.0f, std::abs(wx) - 4.0f);
            const float dzPool = std::max(0.0f, std::abs(wz - 3.7f) - 4.4f);
            const float poolDist = std::sqrt(dxPool * dxPool + dzPool * dzPool);
            const float poolCarve = 1.0f - smoothstep(0.0f, 1.35f, poolDist);
            h = lerpf(h, -0.82f, poolCarve);

            terrain.heights[static_cast<size_t>(iz) * res + ix] = h;
        }
    }
    terrain.dirty = false;
}

float sampleTerrainHeight(const TerrainComponent& terrain, const glm::vec3& worldOrigin, float wx, float wz) {
    const uint32_t res = terrain.resolution;
    if (res < 2 || terrain.heights.size() < static_cast<size_t>(res) * res) return worldOrigin.y;
    const float halfSize = terrain.worldSize * 0.5f;
    const float u = saturate((wx - worldOrigin.x + halfSize) / terrain.worldSize);
    const float v = saturate((wz - worldOrigin.z + halfSize) / terrain.worldSize);
    const float fx = u * static_cast<float>(res - 1);
    const float fz = v * static_cast<float>(res - 1);
    const uint32_t x0 = std::min(static_cast<uint32_t>(fx), res - 2);
    const uint32_t z0 = std::min(static_cast<uint32_t>(fz), res - 2);
    const float tx = fx - static_cast<float>(x0);
    const float tz = fz - static_cast<float>(z0);
    const float h00 = terrain.heights[static_cast<size_t>(z0) * res + x0];
    const float h10 = terrain.heights[static_cast<size_t>(z0) * res + (x0 + 1)];
    const float h01 = terrain.heights[static_cast<size_t>(z0 + 1) * res + x0];
    const float h11 = terrain.heights[static_cast<size_t>(z0 + 1) * res + (x0 + 1)];
    return worldOrigin.y + lerpf(lerpf(h00, h10, tx), lerpf(h01, h11, tx), tz);
}

glm::vec3 sampleTerrainNormal(const TerrainComponent& terrain, const glm::vec3& worldOrigin, float wx, float wz) {
    const float eps = std::max(0.25f, terrain.worldSize / static_cast<float>(std::max(terrain.resolution, 2u)));
    const float hL = sampleTerrainHeight(terrain, worldOrigin, wx - eps, wz);
    const float hR = sampleTerrainHeight(terrain, worldOrigin, wx + eps, wz);
    const float hD = sampleTerrainHeight(terrain, worldOrigin, wx, wz - eps);
    const float hU = sampleTerrainHeight(terrain, worldOrigin, wx, wz + eps);
    return glm::normalize(glm::vec3(hL - hR, 2.0f * eps, hD - hU));
}

MeshData buildTerrainMesh(const TerrainComponent& terrain, const std::string& meshName) {
    TerrainComponent local = terrain;
    if (local.heights.size() < static_cast<size_t>(local.resolution) * local.resolution || local.dirty) {
        generateTerrainHeights(local);
    }
    MeshData m;
    m.name = meshName;
    const uint32_t res = local.resolution;
    const float halfSize = local.worldSize * 0.5f;
    m.vertices.reserve(static_cast<size_t>(res) * res);
    m.indices.reserve(static_cast<size_t>(res - 1) * (res - 1) * 6u);
    for (uint32_t iz = 0; iz < res; ++iz) {
        const float v = static_cast<float>(iz) / static_cast<float>(res - 1);
        const float wz = lerpf(-halfSize, halfSize, v);
        for (uint32_t ix = 0; ix < res; ++ix) {
            const float u = static_cast<float>(ix) / static_cast<float>(res - 1);
            const float wx = lerpf(-halfSize, halfSize, u);
            const float wy = local.heights[static_cast<size_t>(iz) * res + ix];
            const glm::vec3 n = sampleTerrainNormal(local, glm::vec3(0.0f), wx, wz);
            m.vertices.push_back({{wx, wy, wz}, n, {u * local.uvTiling, v * local.uvTiling}, {}});
        }
    }
    for (uint32_t iz = 0; iz + 1 < res; ++iz) {
        for (uint32_t ix = 0; ix + 1 < res; ++ix) {
            const uint32_t i0 = iz * res + ix;
            m.indices.push_back(i0); m.indices.push_back(i0 + res); m.indices.push_back(i0 + res + 1);
            m.indices.push_back(i0); m.indices.push_back(i0 + res + 1); m.indices.push_back(i0 + 1);
        }
    }
    computeMeshTangentsAndBounds(m);
    return m;
}

void scatterFoliage(FoliageComponent& foliage, const Registry& registry) {
    foliage.instances.clear();
    foliage.radius = std::max(foliage.radius, 2.0f);
    foliage.maxInstances = std::clamp(foliage.maxInstances, 1u, 16384u);
    foliage.minScale = std::max(0.05f, foliage.minScale);
    foliage.maxScale = std::max(foliage.minScale, foliage.maxScale);

    const TerrainComponent* terrain = nullptr;
    glm::vec3 terrainOrigin(0.0f);
    registry.each<TerrainComponent>([&](EntityId entity, const TerrainComponent& tc) {
        if (!terrain) {
            terrain = &tc;
            if (const auto* tf = registry.tryGet<TransformComponent>(entity)) terrainOrigin = tf->position;
        }
    });

    const bool isTree = (foliage.meshName.find("Tree") != std::string::npos ||
                         foliage.meshName.find("Cypress") != std::string::npos ||
                         foliage.meshName.find("Olive") != std::string::npos);

    const float spacing = isTree
        ? std::clamp(6.8f / std::max(foliage.density, 0.1f), 4.2f, 16.0f)
        : std::clamp(1.25f / std::sqrt(std::max(foliage.density, 0.05f)), 0.56f, 4.5f);

    const int cells = static_cast<int>(std::ceil(foliage.radius * 2.0f / spacing));
    const float start = -foliage.radius;
    foliage.instances.reserve(std::min<size_t>(foliage.maxInstances, static_cast<size_t>(cells) * cells));

    for (int gz = 0; gz < cells && foliage.instances.size() < foliage.maxInstances; ++gz) {
        for (int gx = 0; gx < cells && foliage.instances.size() < foliage.maxInstances; ++gx) {
            const uint32_t s = foliage.seed ^ pcgHash(static_cast<uint32_t>(gx * 73856093 ^ gz * 19349663));
            const float wx = start + (static_cast<float>(gx) + hash01(s + 11u)) * spacing;
            const float wz = start + (static_cast<float>(gz) + hash01(s + 29u)) * spacing;
            const float dist = std::sqrt(wx * wx + wz * wz);
            if (dist > foliage.radius) continue;

            const bool inPool = (wx > -5.55f && wx < 5.55f && wz > -2.25f && wz < 9.55f);
            const bool inSanctuary = (wx > -8.6f && wx < 8.6f && wz > -13.5f && wz < -1.8f);
            const bool inSouthPath = (std::abs(wx) < 2.15f && wz >= 8.5f && wz < 26.0f);
            const bool inCrateStack = (!isTree && wx > -8.55f && wx < -6.65f && wz > 2.65f && wz < 6.15f);
            if (inPool || inSanctuary || inSouthPath || inCrateStack) continue;

            if (isTree) {
                if (dist < 12.8f) continue;
                // Keep hero diagonal sightline clean (southeast entrance view)
                if (wx > -3.5f && wx < 10.5f && wz > 9.5f && wz < 29.0f) continue;
            }

            float wy = 0.0f;
            glm::vec3 normal(0.0f, 1.0f, 0.0f);
            if (terrain && !terrain->heights.empty()) {
                wy = sampleTerrainHeight(*terrain, terrainOrigin, wx, wz);
                normal = sampleTerrainNormal(*terrain, terrainOrigin, wx, wz);
            }
            if (wy < -0.04f) continue;
            if (isTree) {
                if (normal.y < 0.84f || hash01(s + 53u) > 0.72f) continue;
            } else {
                if (normal.y < 0.68f) continue;
                const float clump = fbm2D(wx * 0.085f, wz * 0.085f, 3, foliage.seed + 911u);
                if (hash01(s + 53u) > smoothstep(0.14f, 0.62f, clump)) continue;
            }

            const float uniformS = lerpf(foliage.minScale, foliage.maxScale, hash01(s + 71u));
            const float yaw = hash01(s + 97u) * kTwoPi;

            glm::vec3 upVec(0.0f, 1.0f, 0.0f);
            if (foliage.alignToSlope) {
                upVec = glm::normalize(glm::mix(glm::vec3(0.0f, 1.0f, 0.0f), normal, isTree ? 0.14f : 0.72f));
            }
            const glm::vec3 refFwd(std::sin(yaw), 0.0f, std::cos(yaw));
            glm::vec3 right = glm::cross(upVec, refFwd);
            if (glm::length(right) < 1e-4f) right = glm::vec3(1.0f, 0.0f, 0.0f);
            right = glm::normalize(right);
            const glm::vec3 fwd = glm::normalize(glm::cross(right, upVec));

            glm::mat4 mat(1.0f);
            mat[0] = glm::vec4(right * uniformS, 0.0f);
            mat[1] = glm::vec4(upVec * (uniformS * lerpf(0.92f, 1.12f, hash01(s + 131u))), 0.0f);
            mat[2] = glm::vec4(fwd * uniformS, 0.0f);
            mat[3] = glm::vec4(wx, wy - 0.025f, wz, 1.0f);
            foliage.instances.push_back(mat);
        }
    }

    foliage.dirty = false;
    ++foliage.gpuVersion;
}

// -----------------------------------------------------------------------------
// High-Detail Botanical Procedural PBR Textures (512^2)
// -----------------------------------------------------------------------------
void generateBarkTextures(std::vector<TextureData>& out) {
    constexpr uint32_t W = 512, H = 512;
    TextureData alb, nrm, orm;
    alb.name = "Bark_Albedo"; alb.width = W; alb.height = H; alb.channels = 4; alb.srgb = true;
    nrm.name = "Bark_Normal"; nrm.width = W; nrm.height = H; nrm.channels = 4; nrm.srgb = false;
    orm.name = "Bark_ORM";    orm.width = W; orm.height = H; orm.channels = 4; orm.srgb = false;
    alb.pixels.resize(size_t(W) * H * 4u, 255);
    nrm.pixels.resize(size_t(W) * H * 4u, 255);
    orm.pixels.resize(size_t(W) * H * 4u, 255);
    std::vector<float> height(size_t(W) * H, 0.5f);

    for (uint32_t y = 0; y < H; ++y) {
        const float v = float(y) / float(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float u = float(x) / float(W);
            const float warp = tileableFbm(u, v, 4, 3, 7103u) * 0.14f;
            const float furrowA = 0.5f + 0.5f * std::sin((u * 14.0f + warp * 8.0f) * kTwoPi);
            const float furrowB = tileableFbm(u * 2.0f + warp * 0.4f, v * 0.5f, 8, 4, 7193u);
            const float crossCrack = smoothstep(0.68f, 0.88f, tileableFbm(u, v * 3.0f, 6, 3, 7247u));
            const float micro = tileableValueNoise(u, v, 64, 7307u);
            const float lichen = smoothstep(0.68f, 0.84f, tileableFbm(u + 0.31f, v + 0.17f, 5, 4, 7393u)) * smoothstep(0.35f, 0.7f, furrowA);

            const float h = saturate(0.22f + 0.44f * std::pow(furrowA, 0.7f) + 0.28f * furrowB - 0.26f * crossCrack + 0.08f * micro);
            height[size_t(y) * W + x] = h;

            // Authentic weathered silver-gray / warm umber Mediterranean olive & cypress bark
            const glm::vec3 deepCrevice(0.11f, 0.08f, 0.06f);
            const glm::vec3 warmBark(0.28f, 0.22f, 0.17f);
            const glm::vec3 silverRidge(0.42f, 0.38f, 0.32f);
            glm::vec3 col = lerpv(deepCrevice, warmBark, smoothstep(0.15f, 0.65f, h));
            col = lerpv(col, silverRidge, smoothstep(0.60f, 0.92f, h) * 0.55f);
            col = lerpv(col, glm::vec3(0.42f, 0.45f, 0.33f), lichen * 0.55f);
            col *= 0.90f + 0.18f * micro;

            const float ao = saturate(lerpf(0.24f, 1.0f, h));
            const float rough = saturate(0.88f + 0.08f * (1.0f - h) + 0.04f * lichen);
            const size_t i = (size_t(y) * W + x) * 4u;
            alb.pixels[i + 0] = toU8(col.r); alb.pixels[i + 1] = toU8(col.g); alb.pixels[i + 2] = toU8(col.b);
            orm.pixels[i + 0] = toU8(ao);    orm.pixels[i + 1] = toU8(rough); orm.pixels[i + 2] = 0;
        }
    }
    auto sH = [&](int x, int y) { return height[size_t(wrapMod(y, int(H))) * W + size_t(wrapMod(x, int(W)))]; };
    for (int y = 0; y < int(H); ++y) {
        for (int x = 0; x < int(W); ++x) {
            const float dX = (sH(x + 1, y - 1) + 2 * sH(x + 1, y) + sH(x + 1, y + 1)) -
                             (sH(x - 1, y - 1) + 2 * sH(x - 1, y) + sH(x - 1, y + 1));
            const float dY = (sH(x - 1, y + 1) + 2 * sH(x, y + 1) + sH(x + 1, y + 1)) -
                             (sH(x - 1, y - 1) + 2 * sH(x, y - 1) + sH(x + 1, y - 1));
            const glm::vec3 n = glm::normalize(glm::vec3(-dX * 4.0f, -dY * 4.0f, 1.0f));
            const size_t i = (size_t(y) * W + size_t(x)) * 4u;
            nrm.pixels[i + 0] = toU8(n.x * 0.5f + 0.5f);
            nrm.pixels[i + 1] = toU8(n.y * 0.5f + 0.5f);
            nrm.pixels[i + 2] = toU8(n.z * 0.5f + 0.5f);
        }
    }
    out.push_back(std::move(alb));
    out.push_back(std::move(nrm));
    out.push_back(std::move(orm));
}

void generateOliveLeafCardTextures(std::vector<TextureData>& out) {
    CardCanvas c(512, 512);
    const glm::vec3 twigDark(0.24f, 0.20f, 0.15f);
    const glm::vec3 twigLight(0.36f, 0.31f, 0.24f);

    // Main curved olive shoot from bottom center (v=0.04) branching into 4 airy sprays
    struct Branch { glm::vec2 a, b; float w0, w1; uint32_t s; };
    const std::vector<Branch> branches = {
        {{256, 18},  {254, 210}, 5.5f, 3.5f, 11u},
        {{254, 150}, {112, 310}, 3.6f, 1.8f, 23u},
        {{254, 165}, {398, 300}, 3.6f, 1.8f, 37u},
        {{254, 210}, {178, 425}, 3.0f, 1.5f, 53u},
        {{254, 210}, {336, 438}, 3.0f, 1.5f, 71u},
        {{254, 200}, {256, 468}, 2.8f, 1.3f, 89u},
    };
    for (const auto& br : branches) {
        c.drawSegment(br.a, br.b, br.w0, br.w1, twigDark, twigLight, 0.85f, 0.45f);
    }

    // Opposite-paired lance-shaped dusty sage & silvery olive leaves along every branchlet
    for (const auto& br : branches) {
        const glm::vec2 delta = br.b - br.a;
        const float bAng = std::atan2(delta.y, delta.x);
        const int pairs = (br.s == 11u) ? 4 : 5;
        for (int i = 1; i <= pairs; ++i) {
            const float t = float(i) / float(pairs + 0.35f);
            const glm::vec2 anchor(lerpf(br.a.x, br.b.x, t), lerpf(br.a.y, br.b.y, t));
            for (float side : {-1.0f, 1.0f}) {
                const uint32_t rs = pcgHash(br.s * 101u + uint32_t(i * 19) + (side > 0 ? 7u : 3u));
                const float lAng = bAng + side * lerpf(0.55f, 1.08f, hash01(rs));
                const float lLen = lerpf(58.0f, 92.0f, hash01(rs + 13u)) * (1.0f - 0.18f * t);
                const float lWid = lerpf(11.5f, 16.5f, hash01(rs + 29u));
                const bool silvery = (hash01(rs + 47u) > 0.56f);
                const glm::vec3 baseCol = silvery ? glm::vec3(0.32f, 0.39f, 0.25f) : glm::vec3(0.22f, 0.30f, 0.14f);
                const glm::vec3 tipCol  = silvery ? glm::vec3(0.50f, 0.57f, 0.41f) : glm::vec3(0.38f, 0.47f, 0.24f);
                c.drawLeaf(anchor, lAng, lLen, lWid, baseCol, tipCol, silvery ? 0.62f : 0.48f, 0.56f + 0.12f * t, side * 0.08f);
            }
        }
        // Terminal leaf crowning tip
        const float tipLen = (br.s == 11u) ? 55.0f : 72.0f;
        c.drawLeaf(br.b, bAng, tipLen, 13.0f, {0.25f, 0.34f, 0.16f}, {0.44f, 0.52f, 0.28f}, 0.50f, 0.72f, 0.05f);
    }

    c.emitTextures("OliveLeafCard", 2.2f, out, true);
}

void generateCypressLeafCardTextures(std::vector<TextureData>& out) {
    CardCanvas c(512, 512);
    const glm::vec3 stemDark(0.16f, 0.12f, 0.08f);
    const glm::vec3 stemTip(0.24f, 0.22f, 0.12f);

    // Central woody plume spine + dense upward-sweeping feathered cypress needle sprigs
    c.drawSegment({256, 16}, {256, 468}, 6.0f, 1.5f, stemDark, stemTip, 0.88f, 0.40f);
    constexpr int tiers = 16;
    for (int i = 0; i < tiers; ++i) {
        const float t = float(i) / float(tiers - 1);
        const float y = lerpf(42.0f, 442.0f, t);
        const float envelope = std::sin(saturate(t * 0.92f + 0.08f) * kPi) * (1.0f - 0.36f * t) + 0.16f;
        for (float side : {-1.0f, 1.0f}) {
            const uint32_t rs = pcgHash(311u + uint32_t(i * 41) + (side > 0 ? 11u : 5u));
            const float outLen = lerpf(72.0f, 165.0f, envelope) * lerpf(0.82f, 1.12f, hash01(rs));
            const float ang = kPi * 0.5f - side * lerpf(0.26f, 0.62f, 1.0f - t * 0.65f);
            const glm::vec2 endPt(256.0f + std::cos(ang) * outLen, y + std::sin(ang) * outLen);
            c.drawSegment({256.0f, y}, endPt, 2.8f, 1.0f, stemDark, {0.14f, 0.24f, 0.10f}, 0.86f, 0.46f);

            // Feathered scale-leaf spray clusters along each lateral sprig
            const int subLeaves = 6;
            for (int k = 1; k <= subLeaves; ++k) {
                const float kt = float(k) / float(subLeaves);
                const glm::vec2 lp(lerpf(256.0f, endPt.x, kt), lerpf(y, endPt.y, kt));
                for (float ss : {-1.0f, 1.0f}) {
                    const uint32_t ks = pcgHash(rs + uint32_t(k * 23) + (ss > 0 ? 2u : 9u));
                    const float sAng = ang + ss * lerpf(0.28f, 0.68f, hash01(ks));
                    const float sLen = lerpf(28.0f, 52.0f, hash01(ks + 7u)) * (1.0f - 0.25f * kt);
                    const float sWid = lerpf(6.5f, 11.0f, hash01(ks + 13u));
                    const float shade = 0.55f + 0.45f * saturate(t * 0.6f + kt * 0.5f);
                    const glm::vec3 bCol = glm::vec3(0.08f, 0.17f, 0.06f) * shade;
                    const glm::vec3 tCol = glm::vec3(0.20f, 0.34f, 0.12f) * (shade + 0.14f);
                    c.drawLeaf(lp, sAng, sLen, sWid, bCol, tCol, 0.66f, 0.50f + kt * 0.22f, ss * 0.06f);
                }
            }
        }
    }
    // Feathered upward tip tuft
    c.drawLeaf({256, 448}, kPi * 0.5f, 52.0f, 11.0f, {0.10f, 0.22f, 0.07f}, {0.26f, 0.42f, 0.14f}, 0.64f, 0.78f, 0.02f);
    c.emitTextures("CypressLeafCard", 2.6f, out, true);
}

void generateGrassTuftCardTextures(std::vector<TextureData>& out) {
    CardCanvas c(512, 512);
    // 24 overlapping slender arched grass blades fanning naturally from root center (y=0..490)
    constexpr int blades = 24;
    for (int i = 0; i < blades; ++i) {
        const uint32_t s = pcgHash(809u + uint32_t(i * 61));
        const float startX = 256.0f + lerpf(-135.0f, 135.0f, hash01(s));
        const float lean = lerpf(-125.0f, 125.0f, hash01(s + 13u)) + (startX - 256.0f) * 0.42f;
        const float h = lerpf(210.0f, 475.0f, hash01(s + 29u));
        const float midX = startX + lean * 0.38f;
        const float tipX = std::clamp(startX + lean, 16.0f, 496.0f);
        const float baseW = lerpf(4.8f, 8.8f, hash01(s + 47u));
        const bool dryOat = (hash01(s + 71u) > 0.70f);
        const glm::vec3 rootC(0.15f, 0.21f, 0.07f);
        const glm::vec3 midC  = dryOat ? glm::vec3(0.45f, 0.46f, 0.19f) : glm::vec3(0.28f, 0.44f, 0.14f);
        const glm::vec3 tipC  = dryOat ? glm::vec3(0.75f, 0.64f, 0.27f) : glm::vec3(0.52f, 0.62f, 0.22f);
        c.drawCurvedBlade({startX, 2.0f}, {midX, h * 0.56f}, {tipX, h}, baseW, rootC, midC, tipC, 0.56f);
    }
    c.emitTextures("GrassTuftCard", 2.0f, out, true);
}

void generateWildflowerCardTextures(std::vector<TextureData>& out) {
    CardCanvas c(512, 512);
    // Slender supporting grass blades
    for (int i = 0; i < 14; ++i) {
        const uint32_t s = pcgHash(1409u + uint32_t(i * 53));
        const float startX = 256.0f + lerpf(-115.0f, 115.0f, hash01(s));
        const float lean = lerpf(-95.0f, 95.0f, hash01(s + 17u));
        const float h = lerpf(190.0f, 360.0f, hash01(s + 31u));
        c.drawCurvedBlade({startX, 2.0f}, {startX + lean * 0.4f, h * 0.55f}, {std::clamp(startX + lean, 20.0f, 492.0f), h},
                          5.4f, {0.14f, 0.22f, 0.07f}, {0.26f, 0.42f, 0.13f}, {0.42f, 0.54f, 0.20f}, 0.58f);
    }
    // 6 tall wildflower stalks crowned with delicate Mediterranean chamomile/gold/lavender petals
    for (int f = 0; f < 6; ++f) {
        const uint32_t s = pcgHash(1801u + uint32_t(f * 73));
        const float sx = 256.0f + lerpf(-130.0f, 130.0f, float(f) / 5.0f) + lerpf(-16.0f, 16.0f, hash01(s));
        const float tx = std::clamp(sx + lerpf(-45.0f, 45.0f, hash01(s + 11u)), 56.0f, 456.0f);
        const float ty = lerpf(320.0f, 456.0f, hash01(s + 23u));
        c.drawCurvedBlade({sx, 2.0f}, {lerpf(sx, tx, 0.45f), ty * 0.55f}, {tx, ty}, 3.6f,
                          {0.16f, 0.24f, 0.08f}, {0.24f, 0.38f, 0.13f}, {0.32f, 0.46f, 0.16f}, 0.62f);
        const int kind = f % 3;
        const glm::vec3 pBase = (kind == 0) ? glm::vec3(0.95f, 0.92f, 0.80f)
                              : (kind == 1) ? glm::vec3(0.98f, 0.78f, 0.20f)
                                            : glm::vec3(0.72f, 0.58f, 0.88f);
        const glm::vec3 pTip  = (kind == 0) ? glm::vec3(1.00f, 0.98f, 0.92f)
                              : (kind == 1) ? glm::vec3(1.00f, 0.88f, 0.38f)
                                            : glm::vec3(0.84f, 0.72f, 0.96f);
        for (int p = 0; p < 7; ++p) {
            const float pa = float(p) / 7.0f * kTwoPi + hash01(s + uint32_t(p * 13)) * 0.25f;
            c.drawLeaf({tx, ty}, pa, 24.0f, 7.8f, pBase, pTip, 0.46f, 0.80f, 0.0f);
        }
        c.drawLeaf({tx - 5.0f, ty}, 0.0f, 11.0f, 7.0f, {0.88f, 0.58f, 0.08f}, {0.98f, 0.76f, 0.18f}, 0.55f, 0.88f, 0.0f);
    }
    c.emitTextures("WildflowerCard", 2.0f, out, true);
}

void generateFernCardTextures(std::vector<TextureData>& out) {
    CardCanvas c(512, 512);
    // Curved central rachis + 16 pairs of tapered pinnae leaflets
    c.drawSegment({256, 12}, {256, 488}, 4.5f, 1.0f, {0.16f, 0.26f, 0.08f}, {0.28f, 0.44f, 0.14f}, 0.65f, 0.45f);
    constexpr int pairs = 15;
    for (int i = 0; i < pairs; ++i) {
        const float t = float(i) / float(pairs - 1);
        const float y = lerpf(58.0f, 466.0f, t);
        const float env = std::pow(std::sin(saturate(t * 0.88f + 0.12f) * kPi), 0.72f) * (1.0f - 0.30f * t);
        const float pLen = lerpf(36.0f, 185.0f, env);
        for (float side : {-1.0f, 1.0f}) {
            const float ang = kPi * 0.5f - side * lerpf(1.22f, 0.68f, t);
            const glm::vec3 baseC = glm::vec3(0.14f, 0.28f, 0.09f) * (0.85f + 0.25f * t);
            const glm::vec3 tipC  = glm::vec3(0.32f, 0.50f, 0.16f) * (0.90f + 0.22f * t);
            c.drawLeaf({256.0f, y}, ang, pLen, lerpf(8.5f, 17.5f, env), baseC, tipC, 0.52f, 0.56f + 0.16f * t, side * 0.06f);
        }
    }
    c.emitTextures("FernCard", 2.4f, out, true);
}

// -----------------------------------------------------------------------------
// True Botanical 3D Card-Cluster & Branched-Bark Meshes
// -----------------------------------------------------------------------------
MeshData createGrassTuftMesh() {
    MeshData m;
    m.name = "GrassTuft";
    // 3 crossed gently arched grass cards (exact [0..1] UV per card -> zero rectangular edges!)
    for (int i = 0; i < 3; ++i) {
        const float yaw = float(i) * (kPi / 3.0f) + 0.18f;
        const float ca = std::cos(yaw), sa = std::sin(yaw);
        const glm::vec3 right(ca, 0.0f, -sa);
        const glm::vec3 leanDir(sa, 0.0f, ca);
        const float w = 0.88f + 0.14f * float(i % 2);
        const float h = 0.72f + 0.16f * float(i == 1);
        const uint32_t base = uint32_t(m.vertices.size());
        for (int iy = 0; iy < 3; ++iy) {
            const float v = float(iy) * 0.5f;
            const float y = v * h;
            const float bend = v * v * 0.16f;
            const glm::vec3 n = glm::normalize(glm::vec3(sa * 0.22f, 0.94f, ca * 0.22f));
            m.vertices.push_back({-right * (w * 0.5f) + leanDir * bend + glm::vec3(0, y, 0), n, {0.0f, v}, {}});
            m.vertices.push_back({ right * (w * 0.5f) + leanDir * bend + glm::vec3(0, y, 0), n, {1.0f, v}, {}});
        }
        m.indices.push_back(base + 0); m.indices.push_back(base + 1); m.indices.push_back(base + 3);
        m.indices.push_back(base + 0); m.indices.push_back(base + 3); m.indices.push_back(base + 2);
        m.indices.push_back(base + 2); m.indices.push_back(base + 3); m.indices.push_back(base + 5);
        m.indices.push_back(base + 2); m.indices.push_back(base + 5); m.indices.push_back(base + 4);
    }
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createWildflowerTuftMesh() {
    MeshData m = createGrassTuftMesh();
    m.name = "WildflowerTuft";
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createFernClumpMesh() {
    MeshData m;
    m.name = "FernClump";
    const glm::vec3 center(0.0f, 0.35f, 0.0f);
    constexpr int fronds = 7;
    for (int i = 0; i < fronds; ++i) {
        const float yaw = (float(i) / fronds) * kTwoPi + hash01(uint32_t(i * 47 + 9)) * 0.35f;
        const float elev = lerpf(0.32f, 0.72f, hash01(uint32_t(i * 29 + 3)));
        const glm::vec3 dir(std::cos(yaw) * std::cos(elev), std::sin(elev), -std::sin(yaw) * std::cos(elev));
        appendFoliageCard(m, {0.0f, 0.02f, 0.0f}, dir, {0, 1, 0},
                          lerpf(0.46f, 0.62f, hash01(i * 19u)),
                          lerpf(0.78f, 1.12f, hash01(i * 31u)),
                          0.52f, 0.14f, center);
    }
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createCypressTrunkMesh() {
    MeshData m;
    m.name = "CypressTreeTrunk";
    // Flared furrowed Mediterranean bark trunk tapering inside the feathery flame crown
    std::vector<glm::vec3> pts = {
        { 0.00f, 0.00f,  0.00f},
        { 0.02f, 0.90f,  0.01f},
        {-0.02f, 2.20f,  0.02f},
        { 0.01f, 3.80f, -0.01f},
        { 0.00f, 5.40f,  0.00f},
        { 0.00f, 6.60f,  0.00f}
    };
    std::vector<float> rad = {0.26f, 0.18f, 0.15f, 0.11f, 0.07f, 0.025f};
    appendBranchTube(m, pts, rad, 10, 1.2f, 0.45f, 17u);
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createCypressLeavesMesh() {
    MeshData m;
    m.name = "CypressTreeLeaves";
    // 56 overlapping tightly-tucked feathery sprig cards in a classic slender flame-tip Tuscan cypress!
    const glm::vec3 crownCenter(0.0f, 3.6f, 0.0f);
    constexpr int count = 56;
    for (int i = 0; i < count; ++i) {
        const uint32_t s = pcgHash(401u + uint32_t(i * 59));
        const float t = float(i) / float(count - 1);
        const float y = lerpf(0.95f, 6.85f, t);
        // Classic slender flame silhouette: full around t=0.18..0.40, sharply tapering above t=0.50
        const float belly = smoothstep(0.0f, 0.24f, t);
        const float spire = std::pow(std::max(0.0f, 1.0f - t), 1.32f);
        const float env = saturate(belly * spire * 1.95f);
        const float topTaper = lerpf(1.0f, 0.36f, smoothstep(0.52f, 1.0f, t));
        const float ang = float(i) * 2.3999632f + hash01(s) * 0.22f;
        const float rBase = lerpf(0.03f, 0.34f, env) * lerpf(0.78f, 1.12f, hash01(s + 13u));
        const glm::vec3 basePos(std::cos(ang) * rBase, y, -std::sin(ang) * rBase);

        // Steeply upward-hugging sprig pitch (55 deg lower -> 85 deg upper spire) prevents brush/vase flare
        const float pitch = lerpf(0.96f, 1.48f, t) + lerpf(-0.08f, 0.08f, hash01(s + 29u));
        const glm::vec3 dir(std::cos(ang) * std::cos(pitch), std::sin(pitch), -std::sin(ang) * std::cos(pitch));
        const float w = lerpf(0.42f, 1.08f, env) * topTaper * lerpf(0.88f, 1.14f, hash01(s + 43u));
        const float len = lerpf(0.72f, 1.62f, env) * lerpf(0.88f, 1.12f, hash01(s + 61u));
        appendFoliageCard(m, basePos, dir, {0, 1, 0}, w, len, 0.05f, 0.20f, crownCenter);
    }
    // Slender pointed flame-tip apex fronds
    for (int a = 0; a < 3; ++a) {
        const float yaw = float(a) * (kTwoPi / 3.0f);
        appendFoliageCard(m, {0.0f, 6.55f, 0.0f}, {std::cos(yaw) * 0.05f, 0.998f, std::sin(yaw) * 0.05f},
                          {std::sin(yaw), 0.0f, -std::cos(yaw)}, 0.36f, 1.38f, 0.02f, 0.14f, crownCenter);
    }
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createCypressTreeMesh() {
    MeshData m = createCypressLeavesMesh();
    m.name = "CypressTree";
    return m;
}

MeshData createOliveTrunkMesh() {
    MeshData m;
    m.name = "OliveTreeTrunk";
    // Gnarled ancient Mediterranean olive trunk splitting into 5 splayed curved secondary boughs
    std::vector<glm::vec3> trunk = {
        { 0.00f, 0.00f,  0.00f},
        { 0.10f, 0.62f, -0.04f},
        {-0.06f, 1.28f,  0.08f},
        { 0.04f, 1.95f,  0.02f},
        { 0.00f, 2.45f, -0.02f}
    };
    std::vector<float> trunkR = {0.38f, 0.28f, 0.25f, 0.22f, 0.17f};
    appendBranchTube(m, trunk, trunkR, 12, 1.4f, 0.5f, 43u);

    const std::vector<std::vector<glm::vec3>> limbs = {
        {{ 0.02f, 1.85f,  0.02f}, {-0.62f, 2.52f,  0.42f}, {-1.38f, 3.12f,  0.65f}},
        {{ 0.02f, 1.92f,  0.02f}, { 0.70f, 2.60f,  0.35f}, { 1.42f, 3.22f,  0.52f}},
        {{ 0.00f, 2.02f, -0.02f}, {-0.50f, 2.82f, -0.62f}, {-1.05f, 3.48f, -1.12f}},
        {{ 0.00f, 2.08f, -0.02f}, { 0.58f, 2.88f, -0.58f}, { 1.18f, 3.56f, -1.04f}},
        {{ 0.00f, 2.38f, -0.02f}, { 0.08f, 3.25f,  0.12f}, {-0.08f, 3.98f,  0.06f}},
    };
    const std::vector<float> limbR = {0.15f, 0.10f, 0.048f};
    for (size_t i = 0; i < limbs.size(); ++i) {
        appendBranchTube(m, limbs[i], limbR, 7, 1.0f, 0.55f, 70u + uint32_t(i * 19));
    }
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createOliveLeavesMesh() {
    MeshData m;
    m.name = "OliveTreeLeaves";
    // 60 overlapping radiating curved olive leaf-spray cards clustered around the 5 bough tips
    // Leaves genuine airy gaps so golden sunlight filters through into dappled shadows!
    const glm::vec3 crownCenter(0.0f, 3.55f, 0.0f);
    const glm::vec3 clusters[5] = {
        {-1.38f, 3.12f,  0.65f},
        { 1.42f, 3.22f,  0.52f},
        {-1.05f, 3.48f, -1.12f},
        { 1.18f, 3.56f, -1.04f},
        {-0.04f, 4.02f,  0.06f},
    };
    for (int ci = 0; ci < 5; ++ci) {
        const glm::vec3 c = clusters[ci];
        constexpr int cardsPerCluster = 12;
        for (int k = 0; k < cardsPerCluster; ++k) {
            const uint32_t s = pcgHash(907u + uint32_t(ci * 131 + k * 37));
            const float ang = float(k) * 2.3999632f + hash01(s) * 0.4f;
            const float elev = lerpf(0.05f, 0.85f, hash01(s + 17u));
            const glm::vec3 dir(std::cos(ang) * std::cos(elev), std::sin(elev), -std::sin(ang) * std::cos(elev));
            const glm::vec3 basePos = c + dir * lerpf(0.04f, 0.42f, hash01(s + 31u)) - glm::vec3(0, 0.14f, 0);
            const float w = lerpf(1.05f, 1.58f, hash01(s + 43u));
            const float len = lerpf(1.10f, 1.72f, hash01(s + 59u));
            appendFoliageCard(m, basePos, dir, {0, 1, 0}, w, len, 0.24f, 0.20f, crownCenter);
        }
    }
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createOliveTreeMesh() {
    MeshData m = createOliveLeavesMesh();
    m.name = "OliveTree";
    return m;
}

MeshData createShrubMesh() {
    MeshData m;
    m.name = "MediterraneanShrub";
    const glm::vec3 center(0.0f, 0.36f, 0.0f);
    constexpr int cards = 22;
    for (int i = 0; i < cards; ++i) {
        const uint32_t s = pcgHash(1213u + uint32_t(i * 47));
        const float ang = float(i) * 2.3999632f + hash01(s) * 0.3f;
        const float elev = lerpf(0.18f, 1.05f, hash01(s + 13u));
        const glm::vec3 dir(std::cos(ang) * std::cos(elev), std::sin(elev), -std::sin(ang) * std::cos(elev));
        const glm::vec3 base(dir.x * 0.12f, 0.05f, dir.z * 0.12f);
        appendFoliageCard(m, base, dir, {0, 1, 0},
                          lerpf(0.55f, 0.92f, hash01(s + 29u)),
                          lerpf(0.58f, 1.02f, hash01(s + 41u)),
                          0.26f, 0.18f, center);
    }
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createSteppingStoneMesh() {
    MeshData m;
    m.name = "SteppingStone";
    // Slightly irregular beveled travertine flagstone slab (y = 0..0.09)
    appendBoxSimple(m, {0.0f, 0.04f, 0.0f}, {1.22f, 0.08f, 0.84f}, 0.7f);
    appendBoxSimple(m, {0.0f, 0.08f, 0.0f}, {1.10f, 0.03f, 0.72f}, 0.7f);
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createStoneLanternMesh() {
    MeshData m;
    m.name = "StoneLantern";
    appendBoxSimple(m, {0.0f, 0.08f, 0.0f}, {0.58f, 0.16f, 0.58f});
    appendBoxSimple(m, {0.0f, 0.62f, 0.0f}, {0.26f, 0.92f, 0.26f});
    appendBoxSimple(m, {0.0f, 1.14f, 0.0f}, {0.52f, 0.12f, 0.52f});
    for (float sx : {-0.17f, 0.17f}) {
        for (float sz : {-0.17f, 0.17f}) {
            appendBoxSimple(m, {sx, 1.42f, sz}, {0.06f, 0.44f, 0.06f});
        }
    }
    appendBoxSimple(m, {0.0f, 1.70f, 0.0f}, {0.72f, 0.12f, 0.72f});
    appendBoxSimple(m, {0.0f, 1.84f, 0.0f}, {0.46f, 0.16f, 0.46f});
    appendBoxSimple(m, {0.0f, 1.98f, 0.0f}, {0.16f, 0.14f, 0.16f});
    computeMeshTangentsAndBounds(m);
    return m;
}

MeshData createLanternCoreMesh() {
    MeshData m;
    m.name = "LanternCore";
    appendBoxSimple(m, {0.0f, 0.0f, 0.0f}, {0.26f, 0.36f, 0.26f}, 1.0f);
    computeMeshTangentsAndBounds(m);
    return m;
}

} // namespace helios

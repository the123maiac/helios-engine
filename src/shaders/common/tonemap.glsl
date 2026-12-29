#ifndef HELIOS_TONEMAP_GLSL
#define HELIOS_TONEMAP_GLSL

// -----------------------------------------------------------------------------
// Helios Engine - Tonemapping, Color Space & Post Color Utilities
// Vendor-neutral GLSL 460 (Intel Arc B580 / Vulkan 1.3 safe).
// -----------------------------------------------------------------------------

#define HELIOS_TONEMAP_AGX  0
#define HELIOS_TONEMAP_ACES 1

float heliosLuminance(vec3 linearRgb) {
    return dot(max(linearRgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
}

// Guarded pow for non-negative color channels (prevents NaN on negative/zero inputs).
vec3 heliosSafePow3(vec3 x, float e) {
    return pow(max(x, vec3(1e-7)), vec3(e));
}

// Exact IEC 61966-2-1 linear -> sRGB transfer.
vec3 linearToSRGB(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(max(c, vec3(1e-7)), vec3(1.0 / 2.4)) - 0.055;
    return mix(lo, hi, greaterThan(c, vec3(0.0031308)));
}

// Exact IEC 61966-2-1 sRGB -> linear transfer.
vec3 srgbToLinear(vec3 c) {
    c = max(c, vec3(0.0));
    vec3 lo = c / 12.92;
    vec3 hi = pow(max((c + 0.055) / 1.055, vec3(1e-7)), vec3(2.4));
    return mix(lo, hi, greaterThan(c, vec3(0.04045)));
}

// -----------------------------------------------------------------------------
// AgX (Troy Sobotka / Blender 4.0) with exact inset/outset matrices,
// 6th-order sigmoid contrast approximation, and Punchy look transform.
// Reference matrices are transposed into GLSL column-major constructors.
// -----------------------------------------------------------------------------
vec3 agxDefaultContrastApprox(vec3 x) {
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           -  6.868   * x2 * x
           +  0.4298  * x2
           +  0.1191  * x
           -  0.00232;
}

vec3 agxLook(vec3 val, vec3 slope, vec3 power, vec3 satOffset, float sat) {
    vec3 lw = vec3(0.2126, 0.7152, 0.0722);
    float luma = dot(val, lw);
    vec3 c = max(val * slope + satOffset, vec3(0.0));
    c = vec3(
        pow(max(c.r, 1e-7), power.r),
        pow(max(c.g, 1e-7), power.g),
        pow(max(c.b, 1e-7), power.b)
    );
    return max(luma + sat * (c - luma), vec3(0.0));
}

// Full AgX tone mapping returning display-referred linear RGB (apply linearToSRGB once if target is UNORM).
// Note: AgX's sigmoid outputs encoded ~2.2-gamma space; converting back via pow(2.2) keeps
// downstream color handling consistent with linear-to-sRGB swapchain/viewport targets.
vec3 tonemapAgX(vec3 color, bool punchy) {
    // AgX inset matrix (Linear Rec.709 -> AgX log gamut), column-major
    const mat3 agxMat = mat3(
        vec3(0.842479062253094,  0.0423282422610123, 0.0423756549057051),
        vec3(0.0784335999999992, 0.878468636469772,  0.0784336),
        vec3(0.0792237451477643, 0.0791661274605434, 0.879142973793104)
    );

    // AgX outset matrix (AgX -> Linear Rec.709), column-major
    const mat3 agxMatInv = mat3(
        vec3( 1.19687900512017,  -0.0528968517574562, -0.0529716355144438),
        vec3(-0.0980208811401368, 1.15190312990417,   -0.0980434501171241),
        vec3(-0.0990297440797205,-0.0989611768448433,  1.15107367264116)
    );

    const float minEv = -12.47393;
    const float maxEv =   4.026069;

    vec3 c = max(color, vec3(0.0));
    c = agxMat * c;
    c = clamp(log2(max(c, vec3(1e-10))), minEv, maxEv);
    c = (c - minEv) / (maxEv - minEv);

    // Base sigmoid contrast
    c = agxDefaultContrastApprox(c);

    // Outset back to Rec.709 (still ~2.2 encoded)
    c = max(agxMatInv * c, vec3(0.0));

    // Apply Blender 4.0-calibrated AgX Punchy look in AgX display space.
    // Stronger power + saturation restore cinematic midtone/shadow contrast that
    // AgX's wide-latitude log curve intentionally compresses.
    if (punchy) {
        c = agxLook(c, vec3(1.0), vec3(1.28), vec3(0.0), 1.30);
    }

    // Decode from AgX display gamma (~2.2) back to linear [0,1]
    c = pow(clamp(c, 0.0, 1.0), vec3(2.2));

    // Subtle filmic split tone (cool slate-blue shadows vs luminous ivory-gold highlights)
    float luma = heliosLuminance(c);
    float shadowMask = 1.0 - smoothstep(0.0, 0.32, luma);
    float hiMask = smoothstep(0.45, 1.0, luma);
    c *= mix(vec3(1.0), vec3(0.96, 0.988, 1.030), shadowMask * 0.55);
    c *= mix(vec3(1.0), vec3(1.028, 1.006, 0.968), hiMask * 0.55);

    // Gentle shadow toe preserves wood grain & carved masonry detail inside deep shadows
    c = clamp(c, 0.0, 1.0);
    vec3 toe = mix(c, c * c * 1.45, 0.45);
    c = mix(toe, c, smoothstep(0.0, 0.24, luma));
    return clamp(c, 0.0, 1.0);
}

// -----------------------------------------------------------------------------
// ACES Fitted (Stephen Hill / BakingLab) - higher highlight contrast than AgX.
// -----------------------------------------------------------------------------
vec3 rrtAndOdtFit(vec3 v) {
    vec3 a = v * (v + 0.0245786) - 0.000090537;
    vec3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    return a / max(b, vec3(1e-6));
}

vec3 tonemapACESFitted(vec3 color) {
    const mat3 acesInputMat = mat3(
        vec3(0.59719, 0.07600, 0.02840),
        vec3(0.35458, 0.90834, 0.13383),
        vec3(0.04823, 0.01566, 0.83777)
    );
    const mat3 acesOutputMat = mat3(
        vec3( 1.60475, -0.10208, -0.00327),
        vec3(-0.53108,  1.10813, -0.07276),
        vec3(-0.07367, -0.00605,  1.07602)
    );

    vec3 c = max(color, vec3(0.0));
    c = acesInputMat * c;
    c = rrtAndOdtFit(c);
    c = acesOutputMat * c;
    return clamp(c, 0.0, 1.0);
}

// Fast Krzysztof Narkowicz ACES approximation (optional helper).
vec3 tonemapACESNarkowicz(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    vec3 v = max(x, vec3(0.0));
    return clamp((v * (a * v + b)) / max(v * (c * v + d) + e, vec3(1e-6)), 0.0, 1.0);
}

vec3 applyTonemap(vec3 linearHdr, int mode) {
    if (mode == HELIOS_TONEMAP_ACES) {
        return tonemapACESFitted(linearHdr);
    }
    return tonemapAgX(linearHdr, true);
}

// Subtle cinematic vignette preserving courtyard brightness at center.
vec3 applyVignette(vec3 color, vec2 uv, float strength) {
    vec2 p = uv * 2.0 - 1.0;
    float r2 = dot(p, p);
    float vig = 1.0 - smoothstep(0.45, 1.85, r2) * strength;
    return color * vig;
}

// Triangular-PDF-like dither from interleaved gradient noise to eliminate 8-bit banding.
vec3 applyOutputDither(vec3 srgbColor, vec2 pixelPos, float frameSeed) {
    vec2 p = pixelPos + frameSeed * vec2(5.588238, 17.31917);
    float n1 = fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
    float n2 = fract(52.9829189 * fract(dot(p + vec2(47.0, 17.0), vec2(0.06711056, 0.00583715))));
    float tpdf = (n1 + n2 - 1.0) * (1.0 / 255.0);
    return clamp(srgbColor + vec3(tpdf), 0.0, 1.0);
}

#endif // HELIOS_TONEMAP_GLSL

#include "systems/audio.hpp"

#include "core/log.hpp"

#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <unordered_set>
#include <vector>

namespace helios {

namespace {

constexpr ma_uint32 kSampleRate = 48000;
constexpr float kTwoPi = 6.283185307179586f;

struct OnePoleLP {
    float z = 0.0f;
    float process(float x, float cutoffHz) {
        const float rc = 1.0f / (kTwoPi * std::max(cutoffHz, 5.0f));
        const float dt = 1.0f / static_cast<float>(kSampleRate);
        const float alpha = dt / (rc + dt);
        z += alpha * (x - z);
        return z;
    }
};

struct OnePoleHP {
    float prevX = 0.0f;
    float prevY = 0.0f;
    float process(float x, float cutoffHz) {
        const float rc = 1.0f / (kTwoPi * std::max(cutoffHz, 5.0f));
        const float dt = 1.0f / static_cast<float>(kSampleRate);
        const float alpha = rc / (rc + dt);
        const float y = alpha * (prevY + x - prevX);
        prevX = x;
        prevY = y;
        return y;
    }
};

struct PinkFilter {
    float b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;
    float process(float white) {
        b0 = 0.99886f * b0 + white * 0.0555179f;
        b1 = 0.99332f * b1 + white * 0.0750759f;
        b2 = 0.96900f * b2 + white * 0.1538520f;
        b3 = 0.86650f * b3 + white * 0.3104856f;
        b4 = 0.55000f * b4 + white * 0.5329522f;
        b5 = -0.7616f * b5 - white * 0.0168980f;
        const float pink = b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362f;
        b6 = white * 0.115926f;
        return pink * 0.11f;
    }
};

void crossfadeLoopEdges(std::vector<float>& buf, size_t fadeSamples) {
    fadeSamples = std::min(fadeSamples, buf.size() / 4);
    for (size_t i = 0; i < fadeSamples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(fadeSamples);
        const float tail = buf[buf.size() - fadeSamples + i];
        buf[i] = buf[i] * t + tail * (1.0f - t);
    }
}

void normalizePeak(std::vector<float>& buf, float targetPeak) {
    float peak = 0.0f;
    for (float s : buf) peak = std::max(peak, std::abs(s));
    if (peak > 1e-5f) {
        const float g = targetPeak / peak;
        for (float& s : buf) s *= g;
    }
}

// -----------------------------------------------------------------------------
// Stereo Schroeder Reverb Tank (4 damped parallel combs + 2 series allpasses)
// -----------------------------------------------------------------------------
struct CombLine {
    std::vector<float> buf;
    size_t idx = 0;
    float damp = 0.0f;

    void init(size_t delaySamples) {
        buf.assign(std::max<size_t>(delaySamples, 16), 0.0f);
        idx = 0;
        damp = 0.0f;
    }
    float process(float in, float feedback) {
        const float out = buf[idx];
        damp = out * 0.72f + damp * 0.28f;
        buf[idx] = in + damp * feedback;
        if (++idx >= buf.size()) idx = 0;
        return out;
    }
};

struct AllpassLine {
    std::vector<float> buf;
    size_t idx = 0;
    void init(size_t delaySamples) {
        buf.assign(std::max<size_t>(delaySamples, 8), 0.0f);
        idx = 0;
    }
    float process(float in) {
        const float delayed = buf[idx];
        constexpr float g = 0.5f;
        const float out = -in + delayed;
        buf[idx] = in + delayed * g;
        if (++idx >= buf.size()) idx = 0;
        return out;
    }
};

struct SchroederReverbNode {
    ma_node_base base{};
    bool initialized = false;
    std::atomic<float> targetWet{0.0f};
    std::atomic<float> targetFeedback{0.78f};
    float currentWet = 0.0f;

    std::array<CombLine, 4> combL;
    std::array<CombLine, 4> combR;
    std::array<AllpassLine, 2> apL;
    std::array<AllpassLine, 2> apR;

    void initTanks() {
        constexpr size_t dL[4] = {1557, 1617, 1491, 1422};
        constexpr size_t dR[4] = {1580, 1640, 1514, 1445};
        for (int i = 0; i < 4; ++i) {
            combL[i].init(dL[i]);
            combR[i].init(dR[i]);
        }
        apL[0].init(225); apL[1].init(556);
        apR[0].init(248); apR[1].init(579);
    }

    static void onProcess(
        ma_node* pNode,
        const float** ppFramesIn,
        ma_uint32* pFrameCountIn,
        float** ppFramesOut,
        ma_uint32* pFrameCountOut) {
        if (!pNode || !pFrameCountIn || !pFrameCountOut || !ppFramesOut || !ppFramesOut[0]) return;
        auto* self = reinterpret_cast<SchroederReverbNode*>(pNode);
        const float* in = (ppFramesIn && ppFramesIn[0]) ? ppFramesIn[0] : nullptr;
        float* out = ppFramesOut[0];
        const ma_uint32 frames = std::min(*pFrameCountIn, *pFrameCountOut);
        const float wetTarget = std::clamp(self->targetWet.load(std::memory_order_relaxed), 0.0f, 0.85f);
        const float fb = std::clamp(self->targetFeedback.load(std::memory_order_relaxed), 0.0f, 0.90f);

        for (ma_uint32 i = 0; i < frames; ++i) {
            self->currentWet += (wetTarget - self->currentWet) * 0.002f;
            float inL = in ? in[i * 2 + 0] : 0.0f;
            float inR = in ? in[i * 2 + 1] : 0.0f;
            if (!std::isfinite(inL)) inL = 0.0f;
            if (!std::isfinite(inR)) inR = 0.0f;

            if (self->currentWet < 0.0005f) {
                out[i * 2 + 0] = inL;
                out[i * 2 + 1] = inR;
                continue;
            }

            const float mono = (inL + inR) * 0.16f;
            float wL = 0.0f, wR = 0.0f;
            for (int c = 0; c < 4; ++c) {
                wL += self->combL[c].process(mono, fb);
                wR += self->combR[c].process(mono, fb);
            }
            wL = self->apL[1].process(self->apL[0].process(wL));
            wR = self->apR[1].process(self->apR[0].process(wR));
            if (!std::isfinite(wL)) wL = 0.0f;
            if (!std::isfinite(wR)) wR = 0.0f;

            const float w = self->currentWet;
            out[i * 2 + 0] = std::clamp(inL * (1.0f - w * 0.25f) + wL * w, -2.0f, 2.0f);
            out[i * 2 + 1] = std::clamp(inR * (1.0f - w * 0.25f) + wR * w, -2.0f, 2.0f);
        }
        *pFrameCountIn = frames;
        *pFrameCountOut = frames;
    }
};

ma_node_vtable g_reverbVtable = {
    SchroederReverbNode::onProcess,
    nullptr,
    1,
    1,
    0
};

struct ActiveVoice {
    ma_audio_buffer buffer{};
    ma_sound sound{};
    ma_lpf_node lpf{};
    bool bufferInit = false;
    bool lpfInit = false;
    bool soundInit = false;
    float currentOcclusion = 0.0f; // 0 = clear, 1 = occluded

    ~ActiveVoice() {
        if (soundInit) ma_sound_uninit(&sound);
        if (lpfInit) ma_lpf_node_uninit(&lpf, nullptr);
        if (bufferInit) ma_audio_buffer_uninit(&buffer);
    }
};

struct EntityVoice {
    std::string clipName;
    std::unique_ptr<ActiveVoice> voice;
};

} // namespace

struct AudioSystem::Impl {
    ma_engine engine{};
    bool engineInit = false;
    SchroederReverbNode reverb{};
    std::vector<std::unique_ptr<ActiveVoice>> oneShots;
    std::unordered_map<EntityId, EntityVoice> entityVoices;
    float occlusionTimer = 0.0f;
};

AudioSystem::AudioSystem() : impl_(std::make_unique<Impl>()) {}

AudioSystem::~AudioSystem() {
    shutdown();
}

void AudioSystem::generateProceduralClips() {
    std::mt19937 rng(0x48454C49u);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);

    // 1. Soft sunlit courtyard wind ambience (6.0s seamless loop)
    {
        const size_t n = kSampleRate * 6;
        std::vector<float> buf(n, 0.0f);
        PinkFilter pinkA, pinkB;
        OnePoleLP lpA, lpB;
        OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float lfo = 0.55f + 0.30f * std::sin(kTwoPi * (1.0f / 6.0f) * t) + 0.15f * std::sin(kTwoPi * (2.0f / 6.0f) * t + 1.1f);
            const float gustCutoff = 260.0f + 290.0f * lfo;
            float s = lpA.process(pinkA.process(dist(rng)), gustCutoff) * 0.72f;
            s += lpB.process(pinkB.process(dist(rng)), 110.0f) * 0.45f;
            s = hp.process(s, 36.0f);
            buf[i] = s * (0.65f + 0.35f * lfo);
        }
        crossfadeLoopEdges(buf, kSampleRate / 2);
        normalizePeak(buf, 0.32f);
        clips_["wind_ambience"] = std::move(buf);
    }

    // 2. Warm crackling fire brazier (4.0s seamless loop)
    {
        const size_t n = kSampleRate * 4;
        std::vector<float> buf(n, 0.0f);
        PinkFilter pink;
        OnePoleLP rumbleLP;
        OnePoleHP crackleHP;
        float popEnv = 0.0f, popFreq = 1800.0f, popPhase = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float white = dist(rng);
            float flame = rumbleLP.process(pink.process(white), 145.0f + 55.0f * std::sin(kTwoPi * 0.75f * t));
            flame *= 0.85f + 0.15f * std::sin(kTwoPi * 2.25f * t);

            if (uni(rng) < 0.00042f) {
                popEnv = 0.35f + 0.65f * uni(rng);
                popFreq = 1400.0f + 2200.0f * uni(rng);
                popPhase = 0.0f;
            }
            float pop = 0.0f;
            if (popEnv > 0.002f) {
                popPhase += kTwoPi * popFreq / static_cast<float>(kSampleRate);
                pop = (std::sin(popPhase) * 0.5f + crackleHP.process(white, 1600.0f) * 0.8f) * popEnv;
                popEnv *= 0.992f;
            }
            buf[i] = flame * 0.85f + pop * 0.55f;
        }
        crossfadeLoopEdges(buf, kSampleRate / 3);
        normalizePeak(buf, 0.58f);
        clips_["fire_brazier"] = std::move(buf);
    }

    // 3. Stone footstep foley (0.18s)
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.18f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP gritLP;
        OnePoleHP gritHP;
        float phase = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float envThud = std::exp(-t * 42.0f);
            const float freq = 58.0f + 68.0f * std::exp(-t * 55.0f);
            phase += kTwoPi * freq / static_cast<float>(kSampleRate);
            const float thud = std::sin(phase) * envThud;
            const float envGrit = std::exp(-t * 28.0f) * (1.0f - std::exp(-t * 320.0f));
            const float grit = gritLP.process(gritHP.process(dist(rng), 650.0f), 2800.0f) * envGrit;
            const float heelTap = std::exp(-std::pow((t - 0.028f) * 140.0f, 2.0f)) * gritLP.process(dist(rng), 1600.0f) * 0.35f;
            buf[i] = thud * 0.65f + grit * 0.55f + heelTap;
        }
        normalizePeak(buf, 0.72f);
        clips_["footstep_stone"] = std::move(buf);
    }

    // 4. Stone / marble impact clack (0.36s)
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.36f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP crackLP;
        OnePoleHP crackHP;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float env = std::exp(-t * 22.0f);
            const float fastEnv = std::exp(-t * 68.0f);
            const float modal =
                0.55f * std::sin(kTwoPi * 218.0f * t) * std::exp(-t * 20.0f) +
                0.32f * std::sin(kTwoPi * 587.0f * t + 0.6f) * std::exp(-t * 32.0f) +
                0.18f * std::sin(kTwoPi * 1210.0f * t + 1.2f) * std::exp(-t * 50.0f);
            const float crack = crackLP.process(crackHP.process(dist(rng), 420.0f), 4200.0f) * fastEnv;
            const float sub = std::sin(kTwoPi * (78.0f + 50.0f * std::exp(-t * 45.0f)) * t) * env;
            buf[i] = modal * 0.55f + crack * 0.65f + sub * 0.5f;
        }
        normalizePeak(buf, 0.85f);
        clips_["impact_stone"] = std::move(buf);
    }

    // 5. Wood crate impact thud (0.28s)
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.28f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float body =
                0.65f * std::sin(kTwoPi * (112.0f + 42.0f * std::exp(-t * 40.0f)) * t) * std::exp(-t * 18.0f) +
                0.30f * std::sin(kTwoPi * 315.0f * t) * std::exp(-t * 26.0f);
            const float knock = lp.process(dist(rng), 1200.0f) * std::exp(-t * 52.0f);
            buf[i] = body * 0.72f + knock * 0.45f;
        }
        normalizePeak(buf, 0.80f);
        clips_["impact_wood"] = std::move(buf);
    }

    // 6. Sphere launch whoosh (0.34s)
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.34f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp;
        OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.34f;
            const float env = std::sin(u * 3.14159265f) * std::exp(-u * 1.4f);
            const float sweep = 1800.0f * (1.0f - 0.72f * u) + 220.0f;
            const float whoosh = lp.process(hp.process(dist(rng), 160.0f), sweep) * env;
            const float bronze = std::sin(kTwoPi * 392.0f * t) * std::exp(-t * 12.0f) * 0.14f;
            buf[i] = whoosh * 0.92f + bronze;
        }
        normalizePeak(buf, 0.78f);
        clips_["launch_whoosh"] = std::move(buf);
    }

    // 7. Subtle warm harmonic relic hum (4.0s seamless loop)
    {
        const size_t n = kSampleRate * 4;
        std::vector<float> buf(n, 0.0f);
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float shimmer = 0.75f + 0.25f * std::sin(kTwoPi * 0.5f * t);
            buf[i] =
                0.55f * std::sin(kTwoPi * 110.0f * t) +
                0.28f * std::sin(kTwoPi * 165.0f * t) * shimmer +
                0.14f * std::sin(kTwoPi * 220.0f * t + 0.8f) * shimmer;
        }
        crossfadeLoopEdges(buf, kSampleRate / 2);
        normalizePeak(buf, 0.18f);
        clips_["relic_hum"] = std::move(buf);
    }

    // 8. Gunshots, explosion, hitmarker, cash chime, horn & nitro SFX (v3.1)
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.22f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp; OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float crack = lp.process(hp.process(dist(rng), 480.0f), 6800.0f) * std::exp(-t * 48.0f);
            const float thump = std::sin(kTwoPi * (145.0f * std::exp(-t * 28.0f) + 52.0f) * t) * std::exp(-t * 26.0f);
            buf[i] = crack * 0.72f + thump * 0.65f;
        }
        normalizePeak(buf, 0.88f);
        clips_["gun_pistol"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.16f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp; OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float crack = lp.process(hp.process(dist(rng), 620.0f), 8200.0f) * std::exp(-t * 58.0f);
            const float punch = std::sin(kTwoPi * (185.0f * std::exp(-t * 36.0f) + 64.0f) * t) * std::exp(-t * 34.0f);
            buf[i] = crack * 0.78f + punch * 0.58f;
        }
        normalizePeak(buf, 0.86f);
        clips_["gun_rifle"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.42f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float blast = lp.process(dist(rng), 2800.0f * std::exp(-t * 5.0f) + 320.0f) * std::exp(-t * 14.0f);
            const float boom = std::sin(kTwoPi * (92.0f * std::exp(-t * 18.0f) + 38.0f) * t) * std::exp(-t * 12.0f);
            buf[i] = blast * 0.85f + boom * 0.80f;
        }
        normalizePeak(buf, 0.94f);
        clips_["gun_shotgun"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.55f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp; OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float thump = std::sin(kTwoPi * (110.0f * std::exp(-t * 12.0f) + 42.0f) * t) * std::exp(-t * 14.0f);
            const float hiss = lp.process(hp.process(dist(rng), 240.0f), 2600.0f) * std::exp(-t * 4.5f);
            buf[i] = thump * 0.82f + hiss * 0.65f;
        }
        normalizePeak(buf, 0.90f);
        clips_["gun_rpg"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 1.15f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float rumble = lp.process(dist(rng), 950.0f * std::exp(-t * 3.0f) + 120.0f) * std::exp(-t * 3.2f);
            const float sub = std::sin(kTwoPi * (68.0f * std::exp(-t * 6.0f) + 28.0f) * t) * std::exp(-t * 3.8f);
            buf[i] = rumble * 0.90f + sub * 0.78f;
        }
        normalizePeak(buf, 0.96f);
        clips_["explosion"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.07f);
        std::vector<float> buf(n, 0.0f);
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            buf[i] = (std::sin(kTwoPi * 2400.0f * t) + 0.5f * std::sin(kTwoPi * 3600.0f * t)) * std::exp(-t * 65.0f);
        }
        normalizePeak(buf, 0.62f);
        clips_["hitmarker"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.45f);
        std::vector<float> buf(n, 0.0f);
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float f = (t < 0.09f) ? 987.77f : 1318.51f;
            const float env = (t < 0.09f) ? std::exp(-t * 14.0f) : std::exp(-(t - 0.09f) * 9.0f);
            buf[i] = (std::sin(kTwoPi * f * t) + 0.25f * std::sin(kTwoPi * f * 2.0f * t)) * env;
        }
        normalizePeak(buf, 0.58f);
        clips_["cash_chime"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.35f);
        std::vector<float> buf(n, 0.0f);
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.35f;
            const float env = std::min(1.0f, u * 18.0f) * std::min(1.0f, (1.0f - u) * 10.0f);
            const float tone = std::sin(kTwoPi * 392.0f * t) + 0.9f * std::sin(kTwoPi * 493.88f * t) + 0.25f * std::sin(kTwoPi * 784.0f * t);
            buf[i] = std::tanh(tone * 0.7f) * env;
        }
        normalizePeak(buf, 0.65f);
        clips_["car_horn"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.45f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp; OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.45f;
            const float env = std::sin(u * 3.14159265f);
            const float sweep = 420.0f + 2200.0f * u;
            buf[i] = lp.process(hp.process(dist(rng), 220.0f), sweep) * env;
        }
        normalizePeak(buf, 0.72f);
        clips_["nitro_whoosh"] = std::move(buf);
    }

    // 9. Sky Sanctuary Parkour / Builder SFX (v3.2)
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.22f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp;
        float phase = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.22f;
            const float env = std::sin(std::min(1.0f, u * 4.0f) * 1.5707963f) * std::exp(-u * 3.8f);
            phase += kTwoPi * (320.0f + 560.0f * u) / static_cast<float>(kSampleRate);
            const float air = lp.process(dist(rng), 650.0f + 2200.0f * u) * 0.65f;
            buf[i] = (air + std::sin(phase) * 0.35f) * env;
        }
        normalizePeak(buf, 0.62f);
        clips_["jump_double"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.12f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp; OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float click = std::sin(kTwoPi * (260.0f - t * 900.0f) * t) * std::exp(-t * 48.0f);
            const float rustle = lp.process(hp.process(dist(rng), 800.0f), 3200.0f) * std::exp(-t * 28.0f);
            buf[i] = click * 0.55f + rustle * 0.45f;
        }
        normalizePeak(buf, 0.52f);
        clips_["wallrun_step"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.38f);
        std::vector<float> buf(n, 0.0f);
        OnePoleLP lp; OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.38f;
            const float env = std::sin(u * 3.14159265f);
            buf[i] = lp.process(hp.process(dist(rng), 350.0f), 1900.0f - 950.0f * u) * env;
        }
        normalizePeak(buf, 0.56f);
        clips_["slide_whoosh"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.26f);
        std::vector<float> buf(n, 0.0f);
        float phase = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.26f;
            const float latch = std::sin(kTwoPi * 1640.0f * t) * std::exp(-t * 55.0f) * 0.7f;
            phase += kTwoPi * (480.0f + 1320.0f * u * u) / static_cast<float>(kSampleRate);
            const float zip = std::sin(phase) * std::exp(-u * 2.6f) * 0.55f;
            buf[i] = latch + zip + dist(rng) * std::exp(-t * 40.0f) * 0.25f;
        }
        normalizePeak(buf, 0.66f);
        clips_["grapple_fire"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.18f);
        std::vector<float> buf(n, 0.0f);
        float phase = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.18f;
            phase += kTwoPi * (980.0f - 620.0f * u) / static_cast<float>(kSampleRate);
            buf[i] = (std::sin(phase) * 0.65f + dist(rng) * 0.35f) * std::exp(-u * 8.0f);
        }
        normalizePeak(buf, 0.56f);
        clips_["grapple_release"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.42f);
        std::vector<float> buf(n, 0.0f);
        float phase = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float u = t / 0.42f;
            phase += kTwoPi * (220.0f + 540.0f * u) / static_cast<float>(kSampleRate);
            const float env = std::min(1.0f, u * 16.0f) * std::exp(-u * 3.2f);
            const float chord = 0.45f * std::sin(kTwoPi * 329.63f * t) + 0.35f * std::sin(kTwoPi * 493.88f * t);
            buf[i] = (std::sin(phase) * 0.55f + chord * 0.55f) * env;
        }
        normalizePeak(buf, 0.70f);
        clips_["jump_pad"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.55f);
        std::vector<float> buf(n, 0.0f);
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float f1 = std::sin(kTwoPi * 523.25f * t) * std::exp(-t * 5.0f);
            const float f2 = (t > 0.07f) ? std::sin(kTwoPi * 659.25f * (t - 0.07f)) * std::exp(-(t - 0.07f) * 4.8f) : 0.0f;
            const float f3 = (t > 0.14f) ? std::sin(kTwoPi * 783.99f * (t - 0.14f)) * std::exp(-(t - 0.14f) * 4.0f) : 0.0f;
            buf[i] = f1 * 0.55f + f2 * 0.65f + f3 * 0.80f;
        }
        normalizePeak(buf, 0.66f);
        clips_["checkpoint_chime"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.14f);
        std::vector<float> buf(n, 0.0f);
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            buf[i] = (std::sin(kTwoPi * (190.0f - t * 650.0f) * t) * 0.75f + dist(rng) * 0.25f) * std::exp(-t * 32.0f);
        }
        normalizePeak(buf, 0.58f);
        clips_["block_place"] = std::move(buf);
    }
    {
        const size_t n = static_cast<size_t>(kSampleRate * 0.16f);
        std::vector<float> buf(n, 0.0f);
        OnePoleHP hp;
        for (size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
            const float crack = hp.process(dist(rng), 1200.0f) * std::exp(-t * 34.0f);
            const float thud = std::sin(kTwoPi * 310.0f * t) * std::exp(-t * 42.0f);
            buf[i] = crack * 0.65f + thud * 0.35f;
        }
        normalizePeak(buf, 0.56f);
        clips_["block_break"] = std::move(buf);
    }

    aliases_["wind"] = "wind_ambience";
    aliases_["ambience"] = "wind_ambience";
    aliases_["fire"] = "fire_brazier";
    aliases_["brazier"] = "fire_brazier";
    aliases_["footstep"] = "footstep_stone";
    aliases_["step"] = "footstep_stone";
    aliases_["stone_impact"] = "impact_stone";
    aliases_["impact"] = "impact_stone";
    aliases_["wood_impact"] = "impact_wood";
    aliases_["whoosh"] = "launch_whoosh";
    aliases_["launch"] = "launch_whoosh";
    aliases_["relic"] = "relic_hum";
}

const std::vector<float>* AudioSystem::findClip(const std::string& name) const {
    auto it = clips_.find(name);
    if (it != clips_.end()) return &it->second;
    auto aliasIt = aliases_.find(name);
    if (aliasIt != aliases_.end()) {
        auto it2 = clips_.find(aliasIt->second);
        if (it2 != clips_.end()) return &it2->second;
    }
    return nullptr;
}

bool AudioSystem::init() {
    if (initialized_) return true;

    generateProceduralClips();

    ma_engine_config config = ma_engine_config_init();
    config.listenerCount = 1;
    config.sampleRate = kSampleRate;
    config.channels = 2;

    const ma_result res = ma_engine_init(&config, &impl_->engine);
    if (res != MA_SUCCESS) {
        deviceAvailable_ = false;
        initialized_ = true;
        HELIOS_WARN("Audio", "miniaudio output device unavailable (code {}). Running in silent fallback mode.", static_cast<int>(res));
        return true;
    }

    impl_->engineInit = true;
    deviceAvailable_ = true;
    ma_engine_set_volume(&impl_->engine, masterVolume_);

    // Attach stereo Schroeder reverb tank between voices and engine endpoint
    impl_->reverb.initTanks();
    ma_uint32 ch = 2;
    ma_node_config nodeCfg = ma_node_config_init();
    nodeCfg.vtable = &g_reverbVtable;
    nodeCfg.pInputChannels = &ch;
    nodeCfg.pOutputChannels = &ch;
    if (ma_node_init(ma_engine_get_node_graph(&impl_->engine), &nodeCfg, nullptr, &impl_->reverb.base) == MA_SUCCESS) {
        ma_node_attach_output_bus(&impl_->reverb.base, 0, ma_engine_get_endpoint(&impl_->engine), 0);
        impl_->reverb.initialized = true;
    }

    initialized_ = true;
    HELIOS_INFO("Audio", "miniaudio 0.11.21 initialized ({} procedural clips @ {} Hz, stereo reverb + occlusion).", clips_.size(), kSampleRate);
    return true;
}

void AudioSystem::shutdown() {
    if (!initialized_) return;

    impl_->oneShots.clear();
    impl_->entityVoices.clear();

    if (impl_->reverb.initialized) {
        ma_node_uninit(&impl_->reverb.base, nullptr);
        impl_->reverb.initialized = false;
    }

    if (impl_->engineInit) {
        ma_engine_uninit(&impl_->engine);
        impl_->engineInit = false;
    }

    clips_.clear();
    aliases_.clear();
    deviceAvailable_ = false;
    initialized_ = false;
}

void AudioSystem::setMasterVolume(float volume) {
    masterVolume_ = std::clamp(volume, 0.0f, 2.0f);
    if (deviceAvailable_ && impl_->engineInit) {
        ma_engine_set_volume(&impl_->engine, masterVolume_);
    }
}

void AudioSystem::update(
    Registry& registry,
    const glm::vec3& listenerPos,
    const glm::vec3& listenerForward,
    const glm::vec3& listenerUp,
    float dt) {
    if (!initialized_ || !deviceAvailable_) return;

    ma_engine_listener_set_position(&impl_->engine, 0, listenerPos.x, listenerPos.y, listenerPos.z);
    ma_engine_listener_set_direction(&impl_->engine, 0, listenerForward.x, listenerForward.y, listenerForward.z);
    ma_engine_listener_set_world_up(&impl_->engine, 0, listenerUp.x, listenerUp.y, listenerUp.z);

    // Evaluate active AudioReverbZoneComponent volume containing listener
    float activeWet = 0.0f;
    float activeDecay = 1.4f;
    bool allowOcclusion = true;
    registry.each<AudioReverbZoneComponent>([&](EntityId entity, const AudioReverbZoneComponent& z) {
        glm::vec3 zPos(0.0f);
        if (const auto* tf = registry.tryGet<TransformComponent>(entity)) {
            zPos = tf->worldPosition();
        }
        const glm::vec3 d = glm::abs(listenerPos - zPos);
        if (d.x <= z.halfExtents.x && d.y <= z.halfExtents.y && d.z <= z.halfExtents.z) {
            if (z.wetMix > activeWet) {
                activeWet = std::clamp(z.wetMix, 0.0f, 0.85f);
                activeDecay = std::clamp(z.decayTime, 0.2f, 5.0f);
                allowOcclusion = z.occlusion;
            }
        }
    });
    if (impl_->reverb.initialized) {
        const float fb = std::clamp(0.45f + activeDecay * 0.14f, 0.45f, 0.90f);
        impl_->reverb.targetWet.store(activeWet, std::memory_order_relaxed);
        impl_->reverb.targetFeedback.store(fb, std::memory_order_relaxed);
    }

    // Reap finished one-shot voices
    impl_->oneShots.erase(
        std::remove_if(impl_->oneShots.begin(), impl_->oneShots.end(), [](const std::unique_ptr<ActiveVoice>& v) {
            return !v || !v->soundInit || ma_sound_at_end(&v->sound) == MA_TRUE;
        }),
        impl_->oneShots.end());

    impl_->occlusionTimer += dt;
    const bool updateOcclusion = (impl_->occlusionTimer >= 0.12f);
    if (updateOcclusion) impl_->occlusionTimer = 0.0f;

    ma_node* outputBus = impl_->reverb.initialized ? &impl_->reverb.base : ma_engine_get_endpoint(&impl_->engine);

    std::unordered_set<EntityId> seenEntities;
    registry.each<AudioSourceComponent>([&](EntityId entity, AudioSourceComponent& src) {
        seenEntities.insert(entity);

        if (!src.playing || src.clipName.empty()) {
            impl_->entityVoices.erase(entity);
            return;
        }
        const std::vector<float>* pcm = findClip(src.clipName);
        if (!pcm) {
            impl_->entityVoices.erase(entity);
            return;
        }

        auto it = impl_->entityVoices.find(entity);
        if (it == impl_->entityVoices.end() || it->second.clipName != src.clipName) {
            auto voice = std::make_unique<ActiveVoice>();
            ma_audio_buffer_config bufCfg = ma_audio_buffer_config_init(
                ma_format_f32, 1, static_cast<ma_uint64>(pcm->size()), pcm->data(), nullptr);
            bufCfg.sampleRate = kSampleRate;
            if (ma_audio_buffer_init(&bufCfg, &voice->buffer) != MA_SUCCESS) return;
            voice->bufferInit = true;

            if (ma_sound_init_from_data_source(&impl_->engine, &voice->buffer, 0, nullptr, &voice->sound) != MA_SUCCESS) {
                return;
            }
            voice->soundInit = true;

            // Attach per-voice LPF node for wall-occlusion muffling
            ma_lpf_node_config lpfCfg = ma_lpf_node_config_init(2, kSampleRate, 18000.0, 2);
            if (ma_lpf_node_init(ma_engine_get_node_graph(&impl_->engine), &lpfCfg, nullptr, &voice->lpf) == MA_SUCCESS) {
                voice->lpfInit = true;
                ma_node_attach_output_bus(&voice->sound, 0, &voice->lpf, 0);
                ma_node_attach_output_bus(&voice->lpf, 0, outputBus, 0);
            } else {
                ma_node_attach_output_bus(&voice->sound, 0, outputBus, 0);
            }

            ma_sound_set_looping(&voice->sound, src.loop ? MA_TRUE : MA_FALSE);
            ma_sound_set_spatialization_enabled(&voice->sound, src.spatial ? MA_TRUE : MA_FALSE);
            ma_sound_set_attenuation_model(&voice->sound, ma_attenuation_model_inverse);
            ma_sound_set_min_distance(&voice->sound, std::max(0.1f, src.minDist));
            ma_sound_set_max_distance(&voice->sound, std::max(src.minDist + 0.5f, src.maxDist));
            ma_sound_set_volume(&voice->sound, std::clamp(src.volume, 0.0f, 2.0f));

            if (auto* t = registry.tryGet<TransformComponent>(entity)) {
                const glm::vec3 wp = t->worldPosition();
                ma_sound_set_position(&voice->sound, wp.x, wp.y, wp.z);
            }
            ma_sound_start(&voice->sound);
            impl_->entityVoices[entity] = EntityVoice{src.clipName, std::move(voice)};
        } else {
            ActiveVoice* voice = it->second.voice.get();
            ma_sound_set_looping(&voice->sound, src.loop ? MA_TRUE : MA_FALSE);
            ma_sound_set_spatialization_enabled(&voice->sound, src.spatial ? MA_TRUE : MA_FALSE);
            ma_sound_set_min_distance(&voice->sound, std::max(0.1f, src.minDist));
            ma_sound_set_max_distance(&voice->sound, std::max(src.minDist + 0.5f, src.maxDist));

            glm::vec3 wp(0.0f);
            if (auto* t = registry.tryGet<TransformComponent>(entity)) {
                wp = t->worldPosition();
                ma_sound_set_position(&voice->sound, wp.x, wp.y, wp.z);
            }

            // Raycast wall-occlusion check (smooth LPF cutoff + volume dip; avoid redundant live node reinit)
            if (updateOcclusion && src.spatial && allowOcclusion && occlusionCb_) {
                const float targetOcc = occlusionCb_(listenerPos, wp) ? 1.0f : 0.0f;
                const float prevOcc = voice->currentOcclusion;
                voice->currentOcclusion += (targetOcc - voice->currentOcclusion) * 0.45f;
                if (voice->lpfInit && std::abs(voice->currentOcclusion - prevOcc) > 0.02f) {
                    const double cutoff = std::clamp(18000.0 - static_cast<double>(voice->currentOcclusion) * 16800.0, 400.0, 18000.0);
                    ma_lpf_config cfg = ma_lpf_config_init(ma_format_f32, 2, kSampleRate, cutoff, 2);
                    ma_lpf_node_reinit(&cfg, &voice->lpf);
                }
            }
            const float occGain = 1.0f - 0.52f * voice->currentOcclusion;
            ma_sound_set_volume(&voice->sound, std::clamp(src.volume * occGain, 0.0f, 2.0f));

            if (!src.loop && ma_sound_at_end(&voice->sound) == MA_TRUE) {
                src.playing = false;
            }
        }
    });

    for (auto it = impl_->entityVoices.begin(); it != impl_->entityVoices.end();) {
        if (seenEntities.find(it->first) == seenEntities.end()) {
            it = impl_->entityVoices.erase(it);
        } else {
            ++it;
        }
    }
}

void AudioSystem::playOneShot(const std::string& clipName, float volume, float pitch) {
    if (!initialized_ || !deviceAvailable_) return;
    const std::vector<float>* pcm = findClip(clipName);
    if (!pcm || pcm->empty()) return;

    if (impl_->oneShots.size() >= 24) impl_->oneShots.erase(impl_->oneShots.begin());

    auto voice = std::make_unique<ActiveVoice>();
    ma_audio_buffer_config bufCfg = ma_audio_buffer_config_init(
        ma_format_f32, 1, static_cast<ma_uint64>(pcm->size()), pcm->data(), nullptr);
    bufCfg.sampleRate = kSampleRate;
    if (ma_audio_buffer_init(&bufCfg, &voice->buffer) != MA_SUCCESS) return;
    voice->bufferInit = true;

    if (ma_sound_init_from_data_source(&impl_->engine, &voice->buffer, 0, nullptr, &voice->sound) != MA_SUCCESS) return;
    voice->soundInit = true;

    ma_node* outputBus = impl_->reverb.initialized ? &impl_->reverb.base : ma_engine_get_endpoint(&impl_->engine);
    ma_node_attach_output_bus(&voice->sound, 0, outputBus, 0);

    ma_sound_set_spatialization_enabled(&voice->sound, MA_FALSE);
    ma_sound_set_volume(&voice->sound, std::clamp(volume, 0.0f, 2.0f));
    ma_sound_set_pitch(&voice->sound, std::clamp(pitch, 0.4f, 2.2f));
    ma_sound_start(&voice->sound);
    impl_->oneShots.push_back(std::move(voice));
}

void AudioSystem::playSpatialOneShot(const std::string& clipName, const glm::vec3& position, float volume, float pitch) {
    if (!initialized_ || !deviceAvailable_) return;
    const std::vector<float>* pcm = findClip(clipName);
    if (!pcm || pcm->empty()) return;

    if (impl_->oneShots.size() >= 24) impl_->oneShots.erase(impl_->oneShots.begin());

    auto voice = std::make_unique<ActiveVoice>();
    ma_audio_buffer_config bufCfg = ma_audio_buffer_config_init(
        ma_format_f32, 1, static_cast<ma_uint64>(pcm->size()), pcm->data(), nullptr);
    bufCfg.sampleRate = kSampleRate;
    if (ma_audio_buffer_init(&bufCfg, &voice->buffer) != MA_SUCCESS) return;
    voice->bufferInit = true;

    if (ma_sound_init_from_data_source(&impl_->engine, &voice->buffer, 0, nullptr, &voice->sound) != MA_SUCCESS) return;
    voice->soundInit = true;

    ma_node* outputBus = impl_->reverb.initialized ? &impl_->reverb.base : ma_engine_get_endpoint(&impl_->engine);
    ma_node_attach_output_bus(&voice->sound, 0, outputBus, 0);

    ma_sound_set_spatialization_enabled(&voice->sound, MA_TRUE);
    ma_sound_set_attenuation_model(&voice->sound, ma_attenuation_model_inverse);
    ma_sound_set_min_distance(&voice->sound, 1.5f);
    ma_sound_set_max_distance(&voice->sound, 32.0f);
    ma_sound_set_position(&voice->sound, position.x, position.y, position.z);
    ma_sound_set_volume(&voice->sound, std::clamp(volume, 0.0f, 2.0f));
    ma_sound_set_pitch(&voice->sound, std::clamp(pitch, 0.4f, 2.2f));
    ma_sound_start(&voice->sound);
    impl_->oneShots.push_back(std::move(voice));
}

} // namespace helios

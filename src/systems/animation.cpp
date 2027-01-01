#include "systems/animation.hpp"

#include "core/log.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace helios {

namespace {

bool equalsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

const AnimationClip* findClipCaseInsensitive(const AssetLibrary& assets, const std::string& name) {
    if (name.empty()) return nullptr;
    if (const auto* exact = assets.findAnimation(name)) return exact;
    for (const auto& c : assets.animations) {
        if (equalsIgnoreCase(c.name, name)) return &c;
    }
    return nullptr;
}

glm::vec3 sampleVec3Track(const std::vector<KeyframeVec3>& keys, float t, const glm::vec3& fallback) {
    if (keys.empty()) return fallback;
    if (keys.size() == 1 || t <= keys.front().time) return keys.front().value;
    if (t >= keys.back().time) return keys.back().value;
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (t >= keys[i].time && t <= keys[i + 1].time) {
            const float span = std::max(keys[i + 1].time - keys[i].time, 1e-6f);
            const float alpha = std::clamp((t - keys[i].time) / span, 0.0f, 1.0f);
            return glm::mix(keys[i].value, keys[i + 1].value, alpha);
        }
    }
    return keys.back().value;
}

glm::quat sampleQuatTrack(const std::vector<KeyframeQuat>& keys, float t, const glm::quat& fallback) {
    if (keys.empty()) return fallback;
    if (keys.size() == 1 || t <= keys.front().time) return glm::normalize(keys.front().value);
    if (t >= keys.back().time) return glm::normalize(keys.back().value);
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (t >= keys[i].time && t <= keys[i + 1].time) {
            const float span = std::max(keys[i + 1].time - keys[i].time, 1e-6f);
            const float alpha = std::clamp((t - keys[i].time) / span, 0.0f, 1.0f);
            return glm::normalize(glm::slerp(glm::normalize(keys[i].value), glm::normalize(keys[i + 1].value), alpha));
        }
    }
    return glm::normalize(keys.back().value);
}

void evaluateClipPose(
    const SkeletonComponent& skel,
    const AnimationClip* clip,
    float time,
    std::vector<glm::vec3>& outPos,
    std::vector<glm::quat>& outRot,
    std::vector<glm::vec3>& outScale) {
    const uint32_t n = skel.jointCount;
    outPos = skel.restLocalPos;
    outRot = skel.restLocalRot;
    outScale = skel.restLocalScale;
    if (!clip) return;

    for (const auto& track : clip->tracks) {
        if (track.jointIndex >= n) continue;
        if (!track.positions.empty()) outPos[track.jointIndex] = sampleVec3Track(track.positions, time, outPos[track.jointIndex]);
        if (!track.rotations.empty()) outRot[track.jointIndex] = sampleQuatTrack(track.rotations, time, outRot[track.jointIndex]);
        if (!track.scales.empty())    outScale[track.jointIndex] = sampleVec3Track(track.scales, time, outScale[track.jointIndex]);
    }
}

void appendSkinnedBox(
    MeshData& mesh,
    const glm::vec3& center,
    const glm::vec3& size,
    uint32_t boneA,
    uint32_t boneB = 0,
    float weightB = 0.0f) {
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
    const float wB = std::clamp(weightB, 0.0f, 1.0f);
    const float wA = 1.0f - wB;
    for (const auto& f : faces) {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        const glm::vec3 fc = center + f.n * f.d;
        const glm::vec3 p[4] = {
            fc - f.u * f.w - f.v * f.hh,
            fc + f.u * f.w - f.v * f.hh,
            fc + f.u * f.w + f.v * f.hh,
            fc - f.u * f.w + f.v * f.hh
        };
        const glm::vec2 uv[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
        for (int k = 0; k < 4; ++k) {
            Vertex v;
            v.pos = p[k];
            v.normal = f.n;
            v.uv = uv[k];
            v.tangent = glm::vec4(f.u, 1.0f);
            mesh.vertices.push_back(v);

            SkinVertex sv;
            sv.joints = glm::uvec4(boneA, boneB, 0u, 0u);
            sv.weights = glm::vec4(wA, wB, 0.0f, 0.0f);
            mesh.skinVertices.push_back(sv);
        }
        mesh.indices.push_back(base + 0); mesh.indices.push_back(base + 1); mesh.indices.push_back(base + 2);
        mesh.indices.push_back(base + 0); mesh.indices.push_back(base + 2); mesh.indices.push_back(base + 3);
    }
}

glm::quat rotDeg(float rx, float ry, float rz) {
    return glm::normalize(glm::quat(glm::radians(glm::vec3(rx, ry, rz))));
}

} // namespace

void updateAnimations(Registry& registry, const AssetLibrary& assets, float dt) {
    registry.each<SkeletonComponent>([&](EntityId entity, SkeletonComponent& skel) {
        if (skel.jointCount == 0 || skel.restLocalPos.size() < skel.jointCount) return;

        auto* anim = registry.tryGet<AnimatorComponent>(entity);
        std::vector<glm::vec3> posA, posB;
        std::vector<glm::quat> rotA, rotB;
        std::vector<glm::vec3> scaleA, scaleB;

        if (anim) {
            const AnimationClip* activeClip = findClipCaseInsensitive(assets, anim->clipName);
            if (activeClip && anim->playing) {
                anim->time += dt * anim->speed;
                const float dur = std::max(activeClip->duration, 1e-4f);
                if (anim->loop) {
                    anim->time = std::fmod(anim->time, dur);
                    if (anim->time < 0.0f) anim->time += dur;
                } else {
                    anim->time = std::clamp(anim->time, 0.0f, dur);
                }
            }

            evaluateClipPose(skel, activeClip, anim->time, posA, rotA, scaleA);

            // Smooth crossfade blend from previous clip
            if (anim->blendAlpha < 1.0f && !anim->blendFromClip.empty()) {
                const float dur = std::max(anim->blendDuration, 0.05f);
                anim->blendAlpha = std::min(1.0f, anim->blendAlpha + dt / dur);
                if (const AnimationClip* prevClip = findClipCaseInsensitive(assets, anim->blendFromClip)) {
                    anim->blendFromTime += dt * anim->speed;
                    if (prevClip->duration > 1e-4f) {
                        anim->blendFromTime = std::fmod(anim->blendFromTime, prevClip->duration);
                        if (anim->blendFromTime < 0.0f) anim->blendFromTime += prevClip->duration;
                    }
                    evaluateClipPose(skel, prevClip, anim->blendFromTime, posB, rotB, scaleB);
                    for (uint32_t j = 0; j < skel.jointCount; ++j) {
                        posA[j] = glm::mix(posB[j], posA[j], anim->blendAlpha);
                        rotA[j] = glm::normalize(glm::slerp(rotB[j], rotA[j], anim->blendAlpha));
                        scaleA[j] = glm::mix(scaleB[j], scaleA[j], anim->blendAlpha);
                    }
                } else {
                    anim->blendAlpha = 1.0f;
                }
            }
        } else {
            posA = skel.restLocalPos;
            rotA = skel.restLocalRot;
            scaleA = skel.restLocalScale;
        }

        // Top-down hierarchical global pose & final skinning matrix build
        std::vector<glm::mat4> globalPose(skel.jointCount, glm::mat4(1.0f));
        skel.finalSkinMatrices.resize(skel.jointCount, glm::mat4(1.0f));
        for (uint32_t j = 0; j < skel.jointCount; ++j) {
            const glm::mat4 local =
                glm::translate(glm::mat4(1.0f), posA[j]) *
                glm::mat4_cast(glm::normalize(rotA[j])) *
                glm::scale(glm::mat4(1.0f), scaleA[j]);
            const int32_t p = (j < skel.parentIndices.size()) ? skel.parentIndices[j] : -1;
            globalPose[j] = (p >= 0 && static_cast<uint32_t>(p) < j) ? (globalPose[p] * local) : local;
            const glm::mat4 invBind = (j < skel.inverseBindMatrices.size()) ? skel.inverseBindMatrices[j] : glm::mat4(1.0f);
            skel.finalSkinMatrices[j] = globalPose[j] * invBind;
        }
    });
}

void triggerAnimationBlend(AnimatorComponent& anim, const std::string& clipName, float blendSec, bool loop) {
    if (equalsIgnoreCase(anim.clipName, clipName) && anim.playing) return;
    anim.blendFromClip = anim.clipName;
    anim.blendFromTime = anim.time;
    anim.blendDuration = std::max(0.05f, blendSec);
    anim.blendAlpha = anim.blendFromClip.empty() ? 1.0f : 0.0f;
    anim.clipName = clipName;
    anim.time = 0.0f;
    anim.loop = loop;
    anim.playing = true;
}

SkeletonComponent buildSentinelSkeleton() {
    // 13-bone articulated Mediterranean bronze Sentinel Guardian (~2.25m tall, feet at y=0)
    enum Bone {
        B_Root = 0,
        B_Pelvis,
        B_Spine,
        B_Chest,
        B_Head,
        B_UpperArmL,
        B_ForearmL,
        B_UpperArmR,
        B_ForearmR,
        B_ThighL,
        B_ShinL,
        B_ThighR,
        B_ShinR,
        B_Count
    };

    SkeletonComponent outSkel;
    outSkel.jointCount = B_Count;
    outSkel.boneNames = {
        "Root", "Pelvis", "Spine", "Chest", "Head",
        "UpperArmL", "ForearmL", "UpperArmR", "ForearmR",
        "ThighL", "ShinL", "ThighR", "ShinR"
    };
    outSkel.parentIndices = {
        -1,           // Root
        B_Root,       // Pelvis
        B_Pelvis,     // Spine
        B_Spine,      // Chest
        B_Chest,      // Head
        B_Chest,      // UpperArmL
        B_UpperArmL,  // ForearmL
        B_Chest,      // UpperArmR
        B_UpperArmR,  // ForearmR
        B_Pelvis,     // ThighL
        B_ThighL,     // ShinL
        B_Pelvis,     // ThighR
        B_ThighR      // ShinR
    };
    outSkel.restLocalPos = {
        { 0.00f,  0.00f, 0.00f}, // Root
        { 0.00f,  1.02f, 0.00f}, // Pelvis
        { 0.00f,  0.22f, 0.00f}, // Spine
        { 0.00f,  0.28f, 0.00f}, // Chest
        { 0.00f,  0.34f, 0.00f}, // Head
        {-0.33f,  0.14f, 0.00f}, // UpperArmL
        { 0.00f, -0.34f, 0.00f}, // ForearmL
        { 0.33f,  0.14f, 0.00f}, // UpperArmR
        { 0.00f, -0.34f, 0.00f}, // ForearmR
        {-0.14f, -0.06f, 0.00f}, // ThighL
        { 0.00f, -0.46f, 0.00f}, // ShinL
        { 0.14f, -0.06f, 0.00f}, // ThighR
        { 0.00f, -0.46f, 0.00f}, // ShinR
    };
    outSkel.restLocalRot.assign(B_Count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    outSkel.restLocalScale.assign(B_Count, glm::vec3(1.0f));

    std::vector<glm::mat4> bindGlobal(B_Count, glm::mat4(1.0f));
    outSkel.inverseBindMatrices.resize(B_Count, glm::mat4(1.0f));
    outSkel.finalSkinMatrices.assign(B_Count, glm::mat4(1.0f));
    for (uint32_t j = 0; j < B_Count; ++j) {
        const glm::mat4 local = glm::translate(glm::mat4(1.0f), outSkel.restLocalPos[j]);
        const int32_t p = outSkel.parentIndices[j];
        bindGlobal[j] = (p >= 0) ? (bindGlobal[p] * local) : local;
        outSkel.inverseBindMatrices[j] = glm::inverse(bindGlobal[j]);
    }
    return outSkel;
}

void buildSentinelRig(
    MeshData& outMesh,
    SkeletonComponent& outSkel,
    std::vector<AnimationClip>& outClips) {
    enum Bone {
        B_Root = 0,
        B_Pelvis,
        B_Spine,
        B_Chest,
        B_Head,
        B_UpperArmL,
        B_ForearmL,
        B_UpperArmR,
        B_ForearmR,
        B_ThighL,
        B_ShinL,
        B_ThighR,
        B_ShinR,
        B_Count
    };

    outSkel = buildSentinelSkeleton();
    std::vector<glm::mat4> bindGlobal(B_Count, glm::mat4(1.0f));
    for (uint32_t j = 0; j < B_Count; ++j) {
        const glm::mat4 local = glm::translate(glm::mat4(1.0f), outSkel.restLocalPos[j]);
        const int32_t p = outSkel.parentIndices[j];
        bindGlobal[j] = (p >= 0) ? (bindGlobal[p] * local) : local;
    }

    auto boneOrigin = [&](uint32_t j) { return glm::vec3(bindGlobal[j][3]); };

    // Build sculpted bronze-armored Sentinel Guardian geometry in bind pose
    outMesh = MeshData{};
    outMesh.name = "SentinelGuardian";
    outMesh.materialName = "AgedBronze";

    // Pelvis armored belt & tassets
    appendSkinnedBox(outMesh, boneOrigin(B_Pelvis) + glm::vec3(0.0f, 0.02f, 0.0f), {0.38f, 0.22f, 0.26f}, B_Pelvis);
    appendSkinnedBox(outMesh, boneOrigin(B_Pelvis) + glm::vec3(0.0f, -0.09f, 0.13f), {0.16f, 0.22f, 0.06f}, B_Pelvis);
    // Waist / abdominal lamellar plates (blended Pelvis/Spine)
    appendSkinnedBox(outMesh, boneOrigin(B_Spine) + glm::vec3(0.0f, 0.08f, 0.0f), {0.34f, 0.24f, 0.24f}, B_Spine, B_Pelvis, 0.22f);
    // Sculpted bronze cuirass chest & collar + dorsal cape crest
    appendSkinnedBox(outMesh, boneOrigin(B_Chest) + glm::vec3(0.0f, 0.06f, 0.0f), {0.48f, 0.36f, 0.30f}, B_Chest, B_Spine, 0.18f);
    appendSkinnedBox(outMesh, boneOrigin(B_Chest) + glm::vec3(0.0f, 0.24f, -0.02f), {0.36f, 0.08f, 0.24f}, B_Chest);
    appendSkinnedBox(outMesh, boneOrigin(B_Chest) + glm::vec3(0.0f, -0.14f, -0.19f), {0.38f, 0.62f, 0.05f}, B_Chest, B_Spine, 0.30f);
    // Classical Corinthian crested helm
    appendSkinnedBox(outMesh, boneOrigin(B_Head) + glm::vec3(0.0f, 0.13f, 0.0f), {0.24f, 0.28f, 0.26f}, B_Head);
    appendSkinnedBox(outMesh, boneOrigin(B_Head) + glm::vec3(0.0f, 0.31f, -0.02f), {0.07f, 0.16f, 0.34f}, B_Head); // Plume crest
    appendSkinnedBox(outMesh, boneOrigin(B_Head) + glm::vec3(0.0f, 0.11f, 0.135f), {0.18f, 0.05f, 0.04f}, B_Head); // Visor brow
    // Left arm (pauldron + upper arm + vambrace gauntlet)
    appendSkinnedBox(outMesh, boneOrigin(B_UpperArmL) + glm::vec3(-0.04f, 0.07f, 0.0f), {0.22f, 0.16f, 0.24f}, B_UpperArmL, B_Chest, 0.25f);
    appendSkinnedBox(outMesh, boneOrigin(B_UpperArmL) + glm::vec3(0.0f, -0.16f, 0.0f), {0.13f, 0.32f, 0.13f}, B_UpperArmL);
    appendSkinnedBox(outMesh, boneOrigin(B_ForearmL) + glm::vec3(0.0f, -0.18f, 0.0f), {0.11f, 0.36f, 0.11f}, B_ForearmL, B_UpperArmL, 0.15f);
    // Right arm (pauldron + upper arm + vambrace + bronze spear/staff hint)
    appendSkinnedBox(outMesh, boneOrigin(B_UpperArmR) + glm::vec3(0.04f, 0.07f, 0.0f), {0.22f, 0.16f, 0.24f}, B_UpperArmR, B_Chest, 0.25f);
    appendSkinnedBox(outMesh, boneOrigin(B_UpperArmR) + glm::vec3(0.0f, -0.16f, 0.0f), {0.13f, 0.32f, 0.13f}, B_UpperArmR);
    appendSkinnedBox(outMesh, boneOrigin(B_ForearmR) + glm::vec3(0.0f, -0.18f, 0.0f), {0.11f, 0.36f, 0.11f}, B_ForearmR, B_UpperArmR, 0.15f);
    // Legs (cuisses + greaves + armored sandals anchored at y=0)
    appendSkinnedBox(outMesh, boneOrigin(B_ThighL) + glm::vec3(0.0f, -0.22f, 0.0f), {0.16f, 0.44f, 0.16f}, B_ThighL, B_Pelvis, 0.15f);
    appendSkinnedBox(outMesh, boneOrigin(B_ShinL) + glm::vec3(0.0f, -0.22f, 0.0f), {0.13f, 0.44f, 0.14f}, B_ShinL, B_ThighL, 0.12f);
    appendSkinnedBox(outMesh, boneOrigin(B_ShinL) + glm::vec3(0.0f, -0.46f, 0.06f), {0.14f, 0.08f, 0.26f}, B_ShinL);
    appendSkinnedBox(outMesh, boneOrigin(B_ThighR) + glm::vec3(0.0f, -0.22f, 0.0f), {0.16f, 0.44f, 0.16f}, B_ThighR, B_Pelvis, 0.15f);
    appendSkinnedBox(outMesh, boneOrigin(B_ShinR) + glm::vec3(0.0f, -0.22f, 0.0f), {0.13f, 0.44f, 0.14f}, B_ShinR, B_ThighR, 0.12f);
    appendSkinnedBox(outMesh, boneOrigin(B_ShinR) + glm::vec3(0.0f, -0.46f, 0.06f), {0.14f, 0.08f, 0.26f}, B_ShinR);

    outMesh.computeBounds();

    // -------------------------------------------------------------------------
    // Procedural Keyframe Animation Clips ("Idle", "Walk", "Wave")
    // -------------------------------------------------------------------------
    outClips.clear();

    // 1. Idle (2.4s loop)
    {
        AnimationClip c;
        c.name = "Idle";
        c.duration = 2.4f;
        c.looping = true;

        BoneTrack pelvisPos; pelvisPos.jointIndex = B_Pelvis;
        pelvisPos.positions = {
            {0.0f, {0, 1.02f, 0}}, {1.2f, {0, 1.05f, 0}}, {2.4f, {0, 1.02f, 0}}
        };
        BoneTrack chest; chest.jointIndex = B_Chest;
        chest.rotations = {
            {0.0f, rotDeg(-2, -3, 0)}, {1.2f, rotDeg(3, 3, 0)}, {2.4f, rotDeg(-2, -3, 0)}
        };
        BoneTrack head; head.jointIndex = B_Head;
        head.rotations = {
            {0.0f, rotDeg(0, 8, 0)}, {1.2f, rotDeg(-4, -10, 0)}, {2.4f, rotDeg(0, 8, 0)}
        };
        BoneTrack armL; armL.jointIndex = B_UpperArmL;
        armL.rotations = {
            {0.0f, rotDeg(4, 0, -6)}, {1.2f, rotDeg(-4, 0, -10)}, {2.4f, rotDeg(4, 0, -6)}
        };
        BoneTrack armR; armR.jointIndex = B_UpperArmR;
        armR.rotations = {
            {0.0f, rotDeg(-4, 0, 6)}, {1.2f, rotDeg(4, 0, 10)}, {2.4f, rotDeg(-4, 0, 6)}
        };
        c.tracks = {pelvisPos, chest, head, armL, armR};
        outClips.push_back(std::move(c));
    }

    // 2. Walk (1.2s loop)
    {
        AnimationClip c;
        c.name = "Walk";
        c.duration = 1.2f;
        c.looping = true;

        BoneTrack pelvis; pelvis.jointIndex = B_Pelvis;
        pelvis.positions = {
            {0.0f, {0, 1.00f, 0}}, {0.3f, {0, 1.06f, 0}}, {0.6f, {0, 1.00f, 0}},
            {0.9f, {0, 1.06f, 0}}, {1.2f, {0, 1.00f, 0}}
        };
        pelvis.rotations = {
            {0.0f, rotDeg(0, -6, 2)}, {0.6f, rotDeg(0, 6, -2)}, {1.2f, rotDeg(0, -6, 2)}
        };
        BoneTrack chest; chest.jointIndex = B_Chest;
        chest.rotations = {
            {0.0f, rotDeg(5, 8, -2)}, {0.6f, rotDeg(5, -8, 2)}, {1.2f, rotDeg(5, 8, -2)}
        };
        BoneTrack thighL; thighL.jointIndex = B_ThighL;
        thighL.rotations = {
            {0.0f, rotDeg(30, 0, 0)}, {0.3f, rotDeg(0, 0, 0)}, {0.6f, rotDeg(-26, 0, 0)},
            {0.9f, rotDeg(0, 0, 0)}, {1.2f, rotDeg(30, 0, 0)}
        };
        BoneTrack shinL; shinL.jointIndex = B_ShinL;
        shinL.rotations = {
            {0.0f, rotDeg(-6, 0, 0)}, {0.3f, rotDeg(-38, 0, 0)}, {0.6f, rotDeg(-12, 0, 0)},
            {0.9f, rotDeg(-4, 0, 0)}, {1.2f, rotDeg(-6, 0, 0)}
        };
        BoneTrack thighR; thighR.jointIndex = B_ThighR;
        thighR.rotations = {
            {0.0f, rotDeg(-26, 0, 0)}, {0.3f, rotDeg(0, 0, 0)}, {0.6f, rotDeg(30, 0, 0)},
            {0.9f, rotDeg(0, 0, 0)}, {1.2f, rotDeg(-26, 0, 0)}
        };
        BoneTrack shinR; shinR.jointIndex = B_ShinR;
        shinR.rotations = {
            {0.0f, rotDeg(-12, 0, 0)}, {0.3f, rotDeg(-4, 0, 0)}, {0.6f, rotDeg(-6, 0, 0)},
            {0.9f, rotDeg(-38, 0, 0)}, {1.2f, rotDeg(-12, 0, 0)}
        };
        BoneTrack armL; armL.jointIndex = B_UpperArmL;
        armL.rotations = {
            {0.0f, rotDeg(-28, 0, -5)}, {0.6f, rotDeg(24, 0, -5)}, {1.2f, rotDeg(-28, 0, -5)}
        };
        BoneTrack foreL; foreL.jointIndex = B_ForearmL;
        foreL.rotations = {
            {0.0f, rotDeg(28, 0, 0)}, {0.6f, rotDeg(12, 0, 0)}, {1.2f, rotDeg(28, 0, 0)}
        };
        BoneTrack armR; armR.jointIndex = B_UpperArmR;
        armR.rotations = {
            {0.0f, rotDeg(24, 0, 5)}, {0.6f, rotDeg(-28, 0, 5)}, {1.2f, rotDeg(24, 0, 5)}
        };
        BoneTrack foreR; foreR.jointIndex = B_ForearmR;
        foreR.rotations = {
            {0.0f, rotDeg(12, 0, 0)}, {0.6f, rotDeg(28, 0, 0)}, {1.2f, rotDeg(12, 0, 0)}
        };
        c.tracks = {pelvis, chest, thighL, shinL, thighR, shinR, armL, foreL, armR, foreR};
        outClips.push_back(std::move(c));
    }

    // 3. Wave (2.0s loop)
    {
        AnimationClip c;
        c.name = "Wave";
        c.duration = 2.0f;
        c.looping = true;

        BoneTrack chest; chest.jointIndex = B_Chest;
        chest.rotations = {
            {0.0f, rotDeg(-3, 8, -4)}, {1.0f, rotDeg(-3, 12, -6)}, {2.0f, rotDeg(-3, 8, -4)}
        };
        BoneTrack head; head.jointIndex = B_Head;
        head.rotations = {
            {0.0f, rotDeg(-4, -10, 4)}, {1.0f, rotDeg(-6, -14, -4)}, {2.0f, rotDeg(-4, -10, 4)}
        };
        BoneTrack armR; armR.jointIndex = B_UpperArmR;
        armR.rotations = {
            {0.0f, rotDeg(-20, 0, 128)}, {0.5f, rotDeg(-20, 0, 146)},
            {1.0f, rotDeg(-20, 0, 118)}, {1.5f, rotDeg(-20, 0, 146)},
            {2.0f, rotDeg(-20, 0, 128)}
        };
        BoneTrack foreR; foreR.jointIndex = B_ForearmR;
        foreR.rotations = {
            {0.0f, rotDeg(0, 0, 28)}, {0.5f, rotDeg(0, 0, -24)},
            {1.0f, rotDeg(0, 0, 28)}, {1.5f, rotDeg(0, 0, -24)},
            {2.0f, rotDeg(0, 0, 28)}
        };
        c.tracks = {chest, head, armR, foreR};
        outClips.push_back(std::move(c));
    }

    HELIOS_INFO("Animation", "Built SentinelGuardian rig ({} bones, {} vertices, {} clips).",
                outSkel.jointCount, outMesh.vertices.size(), outClips.size());
}

} // namespace helios

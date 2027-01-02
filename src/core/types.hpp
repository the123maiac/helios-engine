#pragma once

#ifndef GLM_FORCE_RADIANS
#define GLM_FORCE_RADIANS
#endif
#ifndef GLM_FORCE_DEPTH_ZERO_TO_ONE
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#endif
#ifndef GLM_ENABLE_EXPERIMENTAL
#define GLM_ENABLE_EXPERIMENTAL
#endif

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace helios {

// Right-handed, Y-up, meters, radians internally (degrees in UI and JSON).
using EntityId = uint32_t;
inline constexpr EntityId kInvalidEntity = 0;

using AssetHandle = uint32_t;
inline constexpr AssetHandle kInvalidHandle = 0;

using MeshHandle = AssetHandle;
using MaterialHandle = AssetHandle;
using TextureHandle = AssetHandle;

// -----------------------------------------------------------------------------
// Bounds
// -----------------------------------------------------------------------------
struct AABB {
    glm::vec3 min{std::numeric_limits<float>::max()};
    glm::vec3 max{std::numeric_limits<float>::lowest()};

    [[nodiscard]] bool valid() const {
        return min.x <= max.x && min.y <= max.y && min.z <= max.z;
    }

    void expand(const glm::vec3& p) {
        min = glm::min(min, p);
        max = glm::max(max, p);
    }

    void expand(const AABB& other) {
        if (!other.valid()) return;
        min = glm::min(min, other.min);
        max = glm::max(max, other.max);
    }

    [[nodiscard]] glm::vec3 center() const {
        return valid() ? (min + max) * 0.5f : glm::vec3(0.0f);
    }

    [[nodiscard]] glm::vec3 extents() const {
        return valid() ? (max - min) * 0.5f : glm::vec3(0.0f);
    }
};

struct BoundingSphere {
    glm::vec3 center{0.0f};
    float radius = 0.0f;
};

// -----------------------------------------------------------------------------
// ECS Components
// -----------------------------------------------------------------------------
struct NameComponent {
    std::string name{"Entity"};
};

struct TagComponent {
    std::string tag{};
    std::string prefabSource{};
};

struct HierarchyComponent {
    EntityId parent = kInvalidEntity;
    std::vector<EntityId> children{};
};

struct TransformComponent {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f}; // identity (w, x, y, z)
    glm::vec3 scale{1.0f};
    glm::mat4 world{1.0f};
    glm::mat4 prevWorld{1.0f};
    bool dirty = true;

    [[nodiscard]] glm::mat4 localMatrix() const {
        const glm::mat4 t = glm::translate(glm::mat4(1.0f), position);
        const glm::mat4 r = glm::mat4_cast(glm::normalize(rotation));
        const glm::mat4 s = glm::scale(glm::mat4(1.0f), scale);
        return t * r * s;
    }

    [[nodiscard]] glm::vec3 worldPosition() const {
        return glm::vec3(world[3]);
    }

    [[nodiscard]] glm::vec3 forward() const {
        return glm::normalize(rotation * glm::vec3(0.0f, 0.0f, -1.0f));
    }

    [[nodiscard]] glm::vec3 right() const {
        return glm::normalize(rotation * glm::vec3(1.0f, 0.0f, 0.0f));
    }

    [[nodiscard]] glm::vec3 up() const {
        return glm::normalize(rotation * glm::vec3(0.0f, 1.0f, 0.0f));
    }

    [[nodiscard]] glm::vec3 eulerDegrees() const {
        return glm::degrees(glm::eulerAngles(glm::normalize(rotation)));
    }

    void setEulerDegrees(const glm::vec3& deg) {
        rotation = glm::normalize(glm::quat(glm::radians(deg)));
        dirty = true;
    }
};

struct MeshRendererComponent {
    MeshHandle meshHandle = kInvalidHandle;
    std::string meshName{};
    MaterialHandle materialHandle = kInvalidHandle;
    std::string materialName{};
    bool castShadows = true;
    bool visible = true;
    glm::vec4 albedoTint{1.0f};
    float roughnessMul = 1.0f;
    float metallicMul = 1.0f;
    float emissiveMul = 1.0f;
};

enum class LightType : uint32_t {
    Directional = 0,
    Point = 1,
    Spot = 2
};

struct LightComponent {
    LightType type = LightType::Point;
    glm::vec3 color{1.0f, 0.95f, 0.85f};
    float intensity = 10.0f;
    float range = 14.0f;
    float innerCone = glm::radians(20.0f); // radians internally
    float outerCone = glm::radians(35.0f); // radians internally
    bool castShadows = false;
};

enum class RigidBodyType : uint32_t {
    Static = 0,
    Dynamic = 1,
    Kinematic = 2
};

struct RigidBodyComponent {
    RigidBodyType type = RigidBodyType::Static;
    float mass = 1.0f;
    float friction = 0.6f;
    float restitution = 0.15f;
    glm::vec3 linearVelocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
    bool enabled = true;
};

enum class ColliderType : uint32_t {
    Box = 0,
    Sphere = 1,
    Capsule = 2,
    Mesh = 3
};

struct ColliderComponent {
    ColliderType type = ColliderType::Box;
    glm::vec3 halfExtents{0.5f};
    float radius = 0.5f;
    float height = 1.8f;
    glm::vec3 offset{0.0f};
};

struct AudioSourceComponent {
    std::string clipName{};
    float volume = 1.0f;
    float minDist = 1.5f;
    float maxDist = 28.0f;
    bool loop = false;
    bool spatial = true;
    bool playing = false;
};

struct ScriptComponent {
    std::string scriptPath{};
    bool enabled = true;
    bool errorState = false;
    std::string lastError{};
};

struct CameraComponent {
    float fovDeg = 58.0f;
    float nearPlane = 0.1f;
    float farPlane = 450.0f;
    bool primary = false;
};

struct PlayerControllerComponent {
    float moveSpeed = 5.5f;
    float sprintMultiplier = 1.75f;
    float jumpSpeed = 5.8f;
    float height = 1.8f;
    float radius = 0.35f;
    float eyeHeight = 1.62f;
};

struct TerrainComponent {
    uint32_t resolution = 128;
    float worldSize = 120.0f;
    float maxHeight = 14.0f;
    uint32_t seed = 42;
    std::string heightmapPath{};
    float uvTiling = 14.0f;
    bool castShadows = true;
    std::vector<float> heights{}; // Cached row-major resolution * resolution (meters)
    bool dirty = true;
};

struct FoliageComponent {
    std::string meshName{};
    std::string materialName{};
    float density = 0.8f;
    uint32_t maxInstances = 4096;
    float radius = 48.0f;
    float minScale = 0.75f;
    float maxScale = 1.35f;
    float windStrength = 0.35f;
    uint32_t seed = 1337;
    bool alignToSlope = true;
    bool castShadows = false;
    std::vector<glm::mat4> instances{}; // Cached instance transforms (local/world)
    bool dirty = true;
    uint64_t gpuVersion = 1;
};

struct SkeletonComponent {
    uint32_t jointCount = 0;
    std::vector<glm::mat4> inverseBindMatrices{};
    std::vector<int32_t> parentIndices{};
    std::vector<glm::vec3> restLocalPos{};
    std::vector<glm::quat> restLocalRot{};
    std::vector<glm::vec3> restLocalScale{};
    std::vector<std::string> boneNames{};
    std::vector<glm::mat4> finalSkinMatrices{};
};

struct AnimatorComponent {
    std::string clipName{};
    float time = 0.0f;
    float speed = 1.0f;
    bool playing = true;
    bool loop = true;
    std::string blendFromClip{};
    float blendFromTime = 0.0f;
    float blendAlpha = 1.0f;
    float blendDuration = 0.25f;
};

struct AudioReverbZoneComponent {
    glm::vec3 halfExtents{8.0f, 5.0f, 8.0f};
    float decayTime = 1.8f;
    float wetMix = 0.32f;
    bool occlusion = true;
};

enum class JointType : uint32_t {
    Fixed = 0,
    Hinge = 1,
    Distance = 2
};

struct VehicleComponent {
    bool enabled = true;
    float chassisMass = 1250.0f;
    glm::vec3 chassisHalfExtents{1.02f, 0.48f, 2.02f};
    float wheelRadius = 0.44f;
    float wheelWidth = 0.34f;
    float suspensionMinLen = 0.25f;
    float suspensionMaxLen = 0.55f;
    float halfTrack = 0.92f;
    float frontAxleZ = -1.32f; // -Z forward (matches frontier_buggy.glb)
    float rearAxleZ = 1.32f;
    float wheelMountY = 0.48f;
    float maxEngineTorque = 720.0f;
    float maxSteerDeg = 32.0f;
    float throttle = 0.0f;     // -1..1
    float steer = 0.0f;        // -1..1 (+1 = right)
    float brake = 0.0f;        // 0..1
    float handbrake = 0.0f;    // 0..1
    float speedKmh = 0.0f;
    float engineRpm = 0.0f;
};

struct JointComponent {
    JointType type = JointType::Hinge;
    EntityId connectedEntity = kInvalidEntity;
    glm::vec3 anchorLocal{0.0f};
    glm::vec3 axisLocal{0.0f, 0.0f, 1.0f};
    float minAngleDeg = -85.0f;
    float maxAngleDeg = 85.0f;
    float minDistance = 0.5f;
    float maxDistance = 3.0f;
};

// -----------------------------------------------------------------------------
// HUD & Camera Shake (used by Luau scripting, Editor Play mode, and Runtime)
// -----------------------------------------------------------------------------
struct HudItem {
    bool isText = false;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.1f;
    float h = 0.04f;
    glm::vec4 color{1.0f};
    std::string text{};
    float scale = 1.0f;
    bool normalized = true;
};

struct CameraShakeState {
    float intensity = 0.0f;
    float duration = 0.0f;
    float elapsed = 0.0f;
    float frequency = 22.0f;
};

// -----------------------------------------------------------------------------
// Asset Data (CPU side)
// -----------------------------------------------------------------------------
struct Vertex {
    glm::vec3 pos{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    glm::vec2 uv{0.0f};
    glm::vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f}; // w = handedness
};
static_assert(sizeof(Vertex) == 48, "Vertex must be tightly packed to 48 bytes");

struct SkinVertex {
    glm::uvec4 joints{0};
    glm::vec4 weights{1.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(SkinVertex) == 32, "SkinVertex must be tightly packed to 32 bytes");

struct KeyframeVec3 {
    float time = 0.0f;
    glm::vec3 value{0.0f};
};

struct KeyframeQuat {
    float time = 0.0f;
    glm::quat value{1.0f, 0.0f, 0.0f, 0.0f};
};

struct BoneTrack {
    uint32_t jointIndex = 0;
    std::vector<KeyframeVec3> positions{};
    std::vector<KeyframeQuat> rotations{};
    std::vector<KeyframeVec3> scales{};
};

struct AnimationClip {
    std::string name{};
    float duration = 1.0f;
    bool looping = true;
    std::vector<BoneTrack> tracks{};
};

struct MeshData {
    std::string name{};
    std::vector<Vertex> vertices{};
    std::vector<uint32_t> indices{};
    std::vector<SkinVertex> skinVertices{}; // Optional: populated only for skeletal meshes
    AABB bounds{};
    BoundingSphere sphere{};
    uint32_t materialIndex = 0;
    std::string materialName{};

    void computeBounds() {
        bounds = AABB{};
        if (vertices.empty()) {
            sphere = BoundingSphere{};
            return;
        }
        for (const auto& v : vertices) {
            bounds.expand(v.pos);
        }
        sphere.center = bounds.center();
        float maxDistSq = 0.0f;
        for (const auto& v : vertices) {
            const glm::vec3 d = v.pos - sphere.center;
            maxDistSq = std::max(maxDistSq, glm::dot(d, d));
        }
        sphere.radius = std::sqrt(maxDistSq);
    }
};

struct TextureData {
    std::string name{};
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t channels = 4;
    bool srgb = true;
    bool hdr = false;
    std::vector<uint8_t> pixels{};
    std::vector<float> hdrPixels{};
};

struct MaterialDesc {
    std::string name{};
    glm::vec4 baseColor{1.0f};
    float roughness = 0.5f;
    float metallic = 0.0f;
    glm::vec3 emissiveColor{0.0f};
    float emissiveIntensity = 0.0f;
    float normalScale = 1.0f;
    float aoStrength = 1.0f;
    float uvScale = 1.0f;
    std::string albedoTexture{};
    std::string normalTexture{};
    std::string ormTexture{}; // R=AO, G=Roughness, B=Metallic
    std::string emissiveTexture{};
    bool alphaCutout = false;
    float alphaCutoff = 0.5f;
    bool doubleSided = false;
    bool isWater = false;
};

struct AssetLibrary {
    std::vector<MeshData> meshes;
    std::vector<MaterialDesc> materials;
    std::vector<TextureData> textures;
    std::vector<AnimationClip> animations;
    std::unordered_map<std::string, uint32_t> meshIndex;
    std::unordered_map<std::string, uint32_t> materialIndex;
    std::unordered_map<std::string, uint32_t> textureIndex;
    std::unordered_map<std::string, uint32_t> animationIndex;
    uint64_t version = 1; // Increment whenever assets are appended/modified

    uint32_t addMesh(MeshData mesh) {
        auto it = meshIndex.find(mesh.name);
        if (it != meshIndex.end()) {
            meshes[it->second] = std::move(mesh);
            ++version;
            return it->second;
        }
        if (!mesh.bounds.valid() && !mesh.vertices.empty()) {
            mesh.computeBounds();
        }
        const uint32_t idx = static_cast<uint32_t>(meshes.size());
        meshIndex[mesh.name] = idx;
        meshes.push_back(std::move(mesh));
        ++version;
        return idx;
    }

    uint32_t addMaterial(MaterialDesc mat) {
        auto it = materialIndex.find(mat.name);
        if (it != materialIndex.end()) {
            materials[it->second] = std::move(mat);
            ++version;
            return it->second;
        }
        const uint32_t idx = static_cast<uint32_t>(materials.size());
        materialIndex[mat.name] = idx;
        materials.push_back(std::move(mat));
        ++version;
        return idx;
    }

    uint32_t addTexture(TextureData tex) {
        auto it = textureIndex.find(tex.name);
        if (it != textureIndex.end()) {
            textures[it->second] = std::move(tex);
            ++version;
            return it->second;
        }
        const uint32_t idx = static_cast<uint32_t>(textures.size());
        textureIndex[tex.name] = idx;
        textures.push_back(std::move(tex));
        ++version;
        return idx;
    }

    [[nodiscard]] const MeshData* findMesh(const std::string& name) const {
        auto it = meshIndex.find(name);
        return (it != meshIndex.end()) ? &meshes[it->second] : nullptr;
    }

    [[nodiscard]] const MaterialDesc* findMaterial(const std::string& name) const {
        auto it = materialIndex.find(name);
        return (it != materialIndex.end()) ? &materials[it->second] : nullptr;
    }

    [[nodiscard]] const TextureData* findTexture(const std::string& name) const {
        auto it = textureIndex.find(name);
        return (it != textureIndex.end()) ? &textures[it->second] : nullptr;
    }

    [[nodiscard]] int32_t findMeshIndex(const std::string& name) const {
        auto it = meshIndex.find(name);
        return (it != meshIndex.end()) ? static_cast<int32_t>(it->second) : -1;
    }

    [[nodiscard]] int32_t findMaterialIndex(const std::string& name) const {
        auto it = materialIndex.find(name);
        return (it != materialIndex.end()) ? static_cast<int32_t>(it->second) : -1;
    }

    [[nodiscard]] int32_t findTextureIndex(const std::string& name) const {
        auto it = textureIndex.find(name);
        return (it != textureIndex.end()) ? static_cast<int32_t>(it->second) : -1;
    }

    uint32_t addAnimation(AnimationClip clip) {
        auto it = animationIndex.find(clip.name);
        if (it != animationIndex.end()) {
            animations[it->second] = std::move(clip);
            ++version;
            return it->second;
        }
        const uint32_t idx = static_cast<uint32_t>(animations.size());
        animationIndex[clip.name] = idx;
        animations.push_back(std::move(clip));
        ++version;
        return idx;
    }

    [[nodiscard]] const AnimationClip* findAnimation(const std::string& name) const {
        auto it = animationIndex.find(name);
        return (it != animationIndex.end()) ? &animations[it->second] : nullptr;
    }

    [[nodiscard]] int32_t findAnimationIndex(const std::string& name) const {
        auto it = animationIndex.find(name);
        return (it != animationIndex.end()) ? static_cast<int32_t>(it->second) : -1;
    }

    void clear() {
        meshes.clear();
        materials.clear();
        textures.clear();
        animations.clear();
        meshIndex.clear();
        materialIndex.clear();
        textureIndex.clear();
        animationIndex.clear();
        ++version;
    }
};

// -----------------------------------------------------------------------------
// Camera State passed to Renderer
// -----------------------------------------------------------------------------
struct CameraState {
    glm::vec3 position{0.0f, 3.2f, 18.0f};
    glm::vec3 forward{0.0f, -0.1f, -1.0f};
    glm::vec3 up{0.0f, 1.0f, 0.0f};
    float yaw = 0.0f;       // radians, 0 faces -Z
    float pitch = -0.10f;   // radians
    float fovDeg = 55.0f;
    float nearPlane = 0.1f;
    float farPlane = 450.0f;
    bool teleported = false;
};

// -----------------------------------------------------------------------------
// Render Settings (live editable & serialized in scene JSON)
// -----------------------------------------------------------------------------
struct RenderSettings {
    float timeOfDay = 8.3f;           // 0..24 hours (golden morning default)
    float sunAzimuth = 225.0f;        // degrees
    float sunIntensity = 8.5f;
    float fogDensity = 0.011f;
    float fogHeightFalloff = 0.14f;
    float volumetricIntensity = 0.72f;
    float gtaoStrength = 0.90f;
    float ssgiStrength = 0.55f;
    float ssrStrength = 0.75f;
    float bloomIntensity = 0.18f;
    float exposureBias = 0.0f;
    bool autoExposure = true;
    bool taaEnabled = true;
    bool shadowsEnabled = true;
    bool fogEnabled = true;
    bool iblEnabled = true;
    bool dustEnabled = true;
    int tonemapMode = 0;              // 0 = AgX, 1 = ACES
    float renderScale = 1.0f;         // 0.5 .. 1.0
    bool dynamicRes = false;
    float targetFps = 60.0f;
    bool vsync = false;
    bool wireframe = false;
    bool showDebugBounds = false;
    float waterLevel = -0.18f;
    glm::vec3 skyTint{1.0f, 1.0f, 1.0f};

    // Helios Engine 3.0 graphics & world features
    bool rayTracingEnabled = true;
    bool rtShadows = true;
    bool rtReflections = true;
    bool rtGi = true;
    int upscalerMode = 1;             // 0=Native, 1=Helios TSR, 2=CAS
    int qualityPreset = 2;            // 0=Perf, 1=Balanced, 2=Quality, 3=Ultra RT
    bool clusteredLighting = true;
    bool meshletCulling = true;
    bool foliageEnabled = true;
    float windSpeed = 1.0f;
    float windDirectionDeg = 35.0f;
};

inline void applyQualityPreset(RenderSettings& s, int preset) {
    s.qualityPreset = std::clamp(preset, 0, 3);
    switch (s.qualityPreset) {
        case 0: // Performance
            s.renderScale = 0.67f;
            s.upscalerMode = 1;
            s.rayTracingEnabled = false;
            s.rtShadows = false;
            s.rtReflections = false;
            s.rtGi = false;
            s.gtaoStrength = 0.6f;
            s.ssgiStrength = 0.0f;
            s.ssrStrength = 0.4f;
            s.volumetricIntensity = 0.35f;
            break;
        case 1: // Balanced
            s.renderScale = 0.77f;
            s.upscalerMode = 1;
            s.rayTracingEnabled = true;
            s.rtShadows = true;
            s.rtReflections = false;
            s.rtGi = false;
            s.gtaoStrength = 0.85f;
            s.ssgiStrength = 0.45f;
            s.ssrStrength = 0.7f;
            s.volumetricIntensity = 0.55f;
            break;
        case 2: // Quality
            s.renderScale = 0.85f;
            s.upscalerMode = 1;
            s.rayTracingEnabled = true;
            s.rtShadows = true;
            s.rtReflections = true;
            s.rtGi = false;
            s.gtaoStrength = 1.0f;
            s.ssgiStrength = 0.65f;
            s.ssrStrength = 0.88f;
            s.volumetricIntensity = 0.78f;
            break;
        case 3: // Ultra RT
            s.renderScale = 1.0f;
            s.upscalerMode = 1;
            s.rayTracingEnabled = true;
            s.rtShadows = true;
            s.rtReflections = true;
            s.rtGi = true;
            s.gtaoStrength = 1.0f;
            s.ssgiStrength = 0.72f;
            s.ssrStrength = 0.92f;
            s.volumetricIntensity = 0.85f;
            break;
    }
}

// Computes normalized direction TO the sun in right-handed Y-up space.
inline glm::vec3 computeSunDirection(float timeOfDay, float sunAzimuthDeg) {
    // 6:00 sunrise (elev 0), 12:00 zenith-ish, 18:00 sunset (elev 0), 0:00 nadir
    const float hourAngle = ((timeOfDay - 6.0f) / 12.0f) * 3.14159265f;
    const float elev = std::sin(hourAngle) * glm::radians(68.0f);
    const float azim = glm::radians(sunAzimuthDeg) + std::cos(hourAngle) * glm::radians(38.0f);
    const float cosElev = std::cos(elev);
    return glm::normalize(glm::vec3(
        cosElev * std::sin(azim),
        std::sin(elev),
        cosElev * std::cos(azim)
    ));
}

// -----------------------------------------------------------------------------
// Frame Telemetry
// -----------------------------------------------------------------------------
struct FrameStats {
    float fps = 0.0f;
    float frameTimeMs = 0.0f;
    float cpuTimeMs = 0.0f;
    float gpuTimeMs = 0.0f;
    uint32_t drawCalls = 0;
    uint32_t culledDrawCalls = 0;
    uint64_t triangleCount = 0;
    uint32_t entityCount = 0;
    float vramUsedMB = 0.0f;
    uint32_t renderWidth = 0;
    uint32_t renderHeight = 0;
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    std::vector<std::pair<std::string, float>> passTimingsMs{};

    // Helios Engine 3.0 telemetry
    bool rtSupported = false;
    bool rtEnabled = false;
    uint32_t blasCount = 0;
    uint32_t tlasInstances = 0;
    uint32_t clusterCount = 0;
    uint32_t culledClusters = 0;
    uint32_t foliageInstances = 0;
    uint32_t skinnedEntities = 0;
    uint32_t lodDowngrades = 0;
};

// -----------------------------------------------------------------------------
// Script Debugger State (shared between ScriptingSystem and Editor UI)
// -----------------------------------------------------------------------------
struct ScriptBreakpoint {
    std::string script{};
    int line = 1;
    bool enabled = true;
    bool verified = false;

    bool operator==(const ScriptBreakpoint&) const = default;
};

struct ScriptDebugValue {
    std::string name{};
    std::string type{};
    std::string value{};
    bool isArgument = false;
};

struct ScriptDebugFrame {
    int level = 0;
    std::string script{};
    std::string function{};
    int line = 0;
    bool isNative = false;
    std::vector<ScriptDebugValue> locals{};
    std::vector<ScriptDebugValue> upvalues{};
};

struct ScriptDebugError {
    std::string script{};
    std::string function{};
    EntityId entity = kInvalidEntity;
    int line = 0;
    std::string message{};
};

struct ScriptDebuggerState {
    // Runtime state populated by ScriptingSystem each frame.
    bool active = false;
    bool paused = false;
    EntityId pausedEntity = kInvalidEntity;
    std::string pausedScript{};
    std::string pausedFunction{};
    int pausedLine = 0;
    uint32_t breakpointHits = 0;
    std::string statusText{};
    std::vector<ScriptDebugFrame> callStack{};
    std::vector<ScriptDebugError> errors{};
    std::vector<std::string> loadedScripts{};

    // Breakpoints are edited in the UI and synced into the scripting system.
    std::vector<ScriptBreakpoint> breakpoints{};

    // UI requests consumed by Application each frame.
    bool requestPause = false;
    bool requestContinue = false;
    bool requestStepInto = false;
    bool requestStepOver = false;
    bool requestStepOut = false;
    bool requestAbort = false;
    bool requestClearErrors = false;
};

// -----------------------------------------------------------------------------
// Editor State (shared between Core Application, Renderer, and Editor UI)
// -----------------------------------------------------------------------------
struct EditorState {
    bool isPlaying = false;
    bool isPaused = false;
    EntityId selectedEntity = kInvalidEntity;
    std::vector<EntityId> selectedEntities{};
    bool requestRecoverAutosave = false;
    int gizmoMode = 0;                // 0=Select, 1=Translate, 2=Rotate, 3=Scale
    bool gizmoWorld = true;
    bool snapEnabled = false;
    float snapValue = 0.5f;
    bool viewportHovered = false;
    bool viewportFocused = false;
    glm::vec2 viewportSize{1280.0f, 720.0f};
    glm::vec2 viewportScreenPos{0.0f, 0.0f};
    uint64_t viewportTextureId = 0;   // VkDescriptorSet cast to uint64_t
    std::string activeScenePath{};
    bool requestPlay = false;
    bool requestStop = false;
    bool requestPause = false;
    bool requestSaveScene = false;
    bool requestLoadScene = false;
    bool requestNewEmptyScene = false;
    bool requestResetScene = false;
    bool requestOpenValley = false;
    bool requestOpenArena = false;
    bool requestOpenVoxel = false;
    bool requestImportGltf = false;
    std::string pendingGltfPath{};
    bool voxelWorldActive = false;
    std::string voxelConfigPath{"assets/world/default_open_world.json"};
    uint32_t voxelSeed = 1337u;
    int voxelRenderDistance = 6;
    bool voxelGreedyMeshing = true;
    float voxelAoStrength = 0.65f;
    uint32_t voxelSelectedBlock = 1u;
    std::string voxelBiomeName{};
    uint32_t voxelLoadedChunks = 0;
    uint32_t voxelCachedMeshes = 0;
    float voxelGreedyReductionPct = 0.0f;
    bool requestVoxelRegenerate = false;
    bool requestUndo = false;
    bool requestRedo = false;
    bool requestExportGame = false;
    std::string exportGameDir{"dist/HeliosGame"};
    std::string exportGameTitle{"Helios Game"};
    bool requestSavePrefab = false;
    std::string pendingPrefabPath{};
    EntityId pendingPrefabEntity = kInvalidEntity;
    size_t undoCount = 0;
    size_t redoCount = 0;
    std::string undoLabel{};
    std::string redoLabel{};
    bool requestBeginUndoEdit = false;
    bool requestCommitUndoEdit = false;
    std::string pendingUndoLabel{};
    std::vector<HudItem> hudItems{};
    EntityId reScatterEntity = kInvalidEntity;
    bool requestScatterAllFoliage = false;
    bool runtimeMode = false;
    bool requestQuit = false;
    bool requestReloadShaders = false;
    bool requestReloadScripts = false;
    bool requestDuplicateSelected = false;
    bool requestDeleteSelected = false;
    std::string pendingScenePath{};   // Used with requestLoadScene / requestSaveScene
    glm::vec3 editorCamPos{0.0f, 3.2f, 9.5f};
    float editorCamYaw = 0.0f;        // radians, clean view over blank grid canvas
    float editorCamPitch = -0.22f;    // radians
    float editorCamSpeed = 7.5f;
    bool requestCaptureScreenshot = false;
    std::string screenshotPath{};
    std::vector<std::string> droppedFiles{};
    bool enableValidation = false;
    bool cursorLocked = false;
    bool showEditorUI = true;         // Can hide for pure Play fullscreen screenshots
    glm::mat4 activeView{1.0f};
    glm::mat4 activeProj{1.0f};
    glm::vec3 activeCamPos{0.0f};
    float activeCamNear = 0.1f;
    float activeCamFar = 450.0f;
    std::string statusMessage{};
    std::string gpuName{};
    bool viewportPickRequested = false;
    glm::vec2 viewportPickCoords{0.0f}; // Local to viewport image rect
    ScriptDebuggerState scriptDebugger{};

    // In-editor AI Assistant bridge queues (no heavy objects in types.hpp)
    bool showAssistantPanel = true;
    std::vector<std::string> assistantPendingActionJsons{};
    std::string assistantPendingUndoLabel{};
    std::vector<std::string> assistantLastActionResults{};
};

} // namespace helios

#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace helios {

class Window;

struct RaycastHit {
    bool hit = false;
    EntityId entity = kInvalidEntity;
    glm::vec3 position{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    float distance = 0.0f;
};

using CollisionCallback = std::function<void(EntityId a, EntityId b, const glm::vec3& contactPos, float impactSpeed)>;
using KeyQueryCallback = std::function<bool(const std::string& keyName)>;
using ImGuiDrawCallback = std::function<void()>;

// -----------------------------------------------------------------------------
// Renderer Interface (implemented in src/renderer/renderer.hpp/.cpp)
// -----------------------------------------------------------------------------
// Renderer owns the Vulkan 1.3 device, swapchain, bindless textures, mesh
// mega-buffer, full deferred UE5-class render graph, AND the Dear ImGui Vulkan
// backend lifecycle so src/editor remains completely decoupled from Vulkan.
class IRenderer {
public:
    virtual ~IRenderer() = default;

    virtual bool init(Window& window, bool enableValidation) = 0;
    virtual void shutdown() = 0;
    virtual void waitIdle() = 0;
    virtual void onResize(uint32_t width, uint32_t height) = 0;

    virtual void uploadAssets(const AssetLibrary& assets) = 0;
    virtual MeshHandle uploadMesh(const MeshData& mesh) = 0;
    virtual TextureHandle uploadTexture(const TextureData& tex) = 0;
    virtual MaterialHandle registerMaterial(const MaterialDesc& mat) = 0;
    virtual bool loadGltf(const std::string& path, Registry& registry, AssetLibrary& assets, EntityId parent = kInvalidEntity) = 0;

    // imguiDrawFn is invoked inside an active ImGui frame (between NewFrame and Render).
    virtual void renderFrame(
        Registry& registry,
        const AssetLibrary& assets,
        const CameraState& camera,
        RenderSettings& settings,
        EditorState& editor,
        FrameStats& stats,
        float dt,
        float totalTime,
        const ImGuiDrawCallback& imguiDrawFn = nullptr) = 0;

    virtual uint64_t getViewportTextureId() const = 0;
    virtual EntityId pickEntity(int viewportX, int viewportY, const Registry& registry, const CameraState& camera, const EditorState& editor) = 0;

    virtual void captureNextFrame(const std::string& outputPath) = 0;
    virtual bool isScreenshotPending() const = 0;

    virtual void reloadShaders() = 0;
    virtual void resetTemporalHistory() = 0;
    virtual void rebuildIBL() = 0;
    virtual std::string getDeviceName() const = 0;
    virtual bool isRayTracingSupported() const { return false; }
    virtual void setHudItems(const std::vector<HudItem>& /*items*/) {}
};

// -----------------------------------------------------------------------------
// Physics System Interface (implemented in src/systems/physics.hpp/.cpp)
// -----------------------------------------------------------------------------
class IPhysicsSystem {
public:
    virtual ~IPhysicsSystem() = default;

    virtual bool init() = 0;
    virtual void shutdown() = 0;

    virtual void beginPlay(Registry& registry, const AssetLibrary& assets) = 0;
    virtual void endPlay() = 0;
    virtual void step(Registry& registry, float dt) = 0;

    virtual void updatePlayer(
        Registry& registry,
        EntityId playerEntity,
        const glm::vec3& wishDirWorld,
        bool jump,
        bool sprint,
        float dt) = 0;
    virtual bool isPlayerGrounded() const = 0;

    virtual EntityId launchSphere(
        Registry& registry,
        AssetLibrary& assets,
        const glm::vec3& origin,
        const glm::vec3& direction,
        float speed,
        float radius) = 0;

    virtual RaycastHit raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDist) const = 0;
    virtual void setCollisionCallback(CollisionCallback cb) = 0;
    virtual void applyImpulse(EntityId /*entity*/, const glm::vec3& /*impulse*/) {}
    virtual void setLinearVelocity(EntityId /*entity*/, const glm::vec3& /*velocity*/) {}
    virtual glm::vec3 getLinearVelocity(EntityId /*entity*/) const { return glm::vec3(0.0f); }
    virtual void setWaterLevel(float /*waterLevel*/) {}
    virtual void setGravity(const glm::vec3& /*gravity*/) {}
    virtual void updateChunkCollider(EntityId /*entity*/, const MeshData& /*mesh*/) {}
    virtual void removeChunkCollider(EntityId /*entity*/) {}
    virtual void addStaticBoxCollider(EntityId /*entity*/, const glm::vec3& /*pos*/, const glm::vec3& /*halfExtents*/) {}
    virtual void addDynamicBoxCollider(EntityId /*entity*/, const glm::vec3& /*pos*/, const glm::vec3& /*halfExtents*/, float /*mass*/ = 5.0f) {}
    virtual void setVehicleInput(EntityId /*entity*/, float /*throttle*/, float /*steer*/, float /*brake*/, float /*handbrake*/) {}
    virtual float getVehicleSpeed(EntityId /*entity*/) const { return 0.0f; }
    virtual float getVehicleRpm(EntityId /*entity*/) const { return 0.0f; }
    virtual void shiftOrigin(const glm::vec3& /*delta*/) {}
};

// -----------------------------------------------------------------------------
// Audio System Interface (implemented in src/systems/audio.hpp/.cpp)
// -----------------------------------------------------------------------------
class IAudioSystem {
public:
    virtual ~IAudioSystem() = default;

    virtual bool init() = 0;
    virtual void shutdown() = 0;
    virtual void update(
        Registry& registry,
        const glm::vec3& listenerPos,
        const glm::vec3& listenerForward,
        const glm::vec3& listenerUp,
        float dt) = 0;
    virtual void playOneShot(const std::string& clipName, float volume = 1.0f, float pitch = 1.0f) = 0;
    virtual void playSpatialOneShot(const std::string& clipName, const glm::vec3& position, float volume = 1.0f, float pitch = 1.0f) = 0;
    virtual void setMasterVolume(float volume) = 0;
    virtual void setOcclusionCallback(std::function<bool(const glm::vec3& from, const glm::vec3& to)> /*cb*/) {}
};

// -----------------------------------------------------------------------------
// Scripting System Interface (implemented in src/systems/scripting.hpp/.cpp)
// -----------------------------------------------------------------------------
struct ScriptBridgeCallbacks {
    std::function<RaycastHit(const glm::vec3& origin, const glm::vec3& dir, float maxDist)> raycast;
    std::function<EntityId(const std::string& name, const std::string& meshName, const std::string& matName, const glm::vec3& pos)> spawnEntity;
    std::function<EntityId(const std::string& prefabPath, const glm::vec3& pos)> spawnPrefab;
    std::function<void(EntityId id)> destroyEntity;
    std::function<void(EntityId id, const glm::vec3& impulse)> applyImpulse;
    std::function<void(EntityId id, const glm::vec3& velocity)> setVelocity;
    std::function<glm::vec3(EntityId id)> getVelocity;
    std::function<void(float intensity, float duration)> cameraShake;
    std::function<void(const HudItem& item)> pushHudItem;
    std::function<void(EntityId id, const std::string& clipName, float blendSec)> playAnimation;
    // v3.1 Apex City / FPS / Vehicle callbacks
    std::function<bool(const std::string& keyName)> wasKeyPressed;
    std::function<bool(int button)> isMouseDown;
    std::function<bool(int button)> wasMousePressed;
    std::function<glm::vec3()> getCameraPos;
    std::function<glm::vec3()> getCameraForward;
    std::function<glm::vec2()> getCameraYawPitch;
    std::function<void(bool enabled)> setPlayerControlEnabled;
    std::function<void(bool suppress)> suppressDefaultLmb;
    std::function<void(bool enabled, const glm::vec3& pos, float yawRad, float pitchRad, float fovDeg, float rollRad)> setCameraOverride;
    std::function<void(EntityId id, const glm::vec4& tint)> setEntityTint;
    std::function<void(EntityId id, bool visible)> setEntityVisible;
    std::function<float(float x, float z)> getTerrainHeight;
    // v3.2 Sky Sanctuary Parkour / Builder / Save / UDP Multiplayer callbacks
    std::function<EntityId(const std::string& name, const std::string& meshName, const std::string& matName, const glm::vec3& pos, const glm::vec3& scale, bool addBoxCollider)> spawnColliderEntity;
    std::function<std::string(const std::string& relName)> readGameFile;
    std::function<bool(const std::string& relName, const std::string& content)> writeGameFile;
    std::function<bool(int port)> netHost;
    std::function<bool(const std::string& host, int port)> netJoin;
    std::function<void()> netClose;
    std::function<bool(const std::string& msg)> netSend;
    std::function<bool(int peerId, const std::string& msg)> netSendTo;
    std::function<std::vector<std::pair<std::string, std::string>>()> netPoll;
    // v3.3 Multi-peer UDP + Physics polish callbacks
    struct NetPacketInfo {
        std::string data{};
        std::string from{};
        int peerId = 0;
    };
    struct NetStatsInfo {
        bool hosting = false;
        bool connected = false;
        int peerCount = 0;
        float pingMs = 0.0f;
        uint64_t txPackets = 0;
        uint64_t rxPackets = 0;
        uint64_t txBytes = 0;
        uint64_t rxBytes = 0;
    };
    struct NetPeerInfo {
        int id = 0;
        std::string addr{};
        double ageSec = 0.0;
    };
    std::function<std::vector<NetPacketInfo>()> netPollEx;
    std::function<NetStatsInfo()> netGetStats;
    std::function<std::vector<NetPeerInfo>()> netGetPeers;
    std::function<bool()> isPlayerGrounded;
    std::function<void(const glm::vec3& gravity)> setGravity;
    std::function<EntityId(const std::string& name, const std::string& meshName, const std::string& matName, const glm::vec3& pos, const glm::vec3& scale, float mass)> spawnDynamicBox;
    std::function<void(EntityId id, float throttle, float steer, float brake, float handbrake)> setVehicleInput;
    std::function<float(EntityId id)> getVehicleSpeed;
    std::function<float(EntityId id)> getVehicleRpm;
    std::function<glm::vec3()> getWorldOriginOffset;
    std::function<void(int preset)> setQualityPreset;
};

class IScriptingSystem {
public:
    virtual ~IScriptingSystem() = default;

    virtual bool init() = 0;
    virtual void shutdown() = 0;
    virtual void update(
        Registry& registry,
        RenderSettings& settings,
        IAudioSystem* audio,
        float dt,
        float totalTime) = 0;
    virtual void reloadScript(const std::string& path) = 0;
    virtual void reloadAll() = 0;
    virtual void setKeyQueryCallback(KeyQueryCallback cb) = 0;
    virtual void setBridgeCallbacks(const ScriptBridgeCallbacks& /*cb*/) {}
    virtual void notifyCollision(EntityId /*a*/, EntityId /*b*/, const glm::vec3& /*contactPos*/, float /*impactSpeed*/) {}

    // Script debugger controls (Luau breakpoints + stepping).
    virtual void debugSyncBreakpoints(const std::vector<ScriptBreakpoint>& /*breakpoints*/) {}
    virtual void debugPause() {}
    virtual void debugContinue() {}
    virtual void debugStepInto() {}
    virtual void debugStepOver() {}
    virtual void debugStepOut() {}
    virtual void debugAbort() {}
    virtual void debugClearErrors() {}
    virtual bool debugIsPaused() const { return false; }
    virtual void debugCopyState(ScriptDebuggerState& /*io*/) const {}
};

// -----------------------------------------------------------------------------
// Editor UI Interface (implemented in src/editor/editor.hpp/.cpp)
// -----------------------------------------------------------------------------
class IEditorUI {
public:
    virtual ~IEditorUI() = default;

    virtual void init(EditorState& state) = 0;
    virtual void shutdown() = 0;
    virtual void draw(
        Registry& registry,
        AssetLibrary& assets,
        RenderSettings& settings,
        EditorState& editor,
        const FrameStats& stats) = 0;
};

// -----------------------------------------------------------------------------
// Voxel Open World Runtime Interface (src/systems/voxel_world_runtime.hpp/.cpp)
// -----------------------------------------------------------------------------
class IVoxelWorldRuntime {
public:
    virtual ~IVoxelWorldRuntime() = default;

    virtual bool init(
        const std::string& configPath,
        Registry& registry,
        AssetLibrary& assets,
        RenderSettings& settings) = 0;
    virtual void shutdown(Registry& registry, IPhysicsSystem* physics = nullptr) = 0;
    virtual void update(
        const glm::vec3& cameraPos,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics,
        EditorState& editor) = 0;

    virtual bool breakBlock(
        const glm::vec3& rayOrigin,
        const glm::vec3& rayDir,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics,
        IAudioSystem* audio) = 0;
    virtual bool placeBlock(
        const glm::vec3& rayOrigin,
        const glm::vec3& rayDir,
        uint32_t blockId,
        const glm::vec3& playerPos,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics,
        IAudioSystem* audio) = 0;
    virtual bool setBlock(
        int32_t x,
        int32_t y,
        int32_t z,
        const std::string& blockName,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics) = 0;
    virtual std::string getBlockName(int32_t x, int32_t y, int32_t z) const = 0;
    virtual bool regenerate(
        uint32_t seed,
        int renderDist,
        bool greedy,
        float aoStrength,
        Registry& registry,
        AssetLibrary& assets,
        IPhysicsSystem* physics) = 0;

    virtual bool isActive() const = 0;
    virtual glm::vec3 getSpawnPoint() const = 0;
    virtual std::vector<std::string> getHotbarNames() const = 0;
    virtual std::string getStatsJson() const = 0;
};

} // namespace helios

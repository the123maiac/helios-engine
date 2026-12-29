#pragma once

#include "core/interfaces.hpp"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

struct lua_State;

namespace helios {

class ScriptingSystem final : public IScriptingSystem {
public:
    ScriptingSystem();
    ~ScriptingSystem() override;

    ScriptingSystem(const ScriptingSystem&) = delete;
    ScriptingSystem& operator=(const ScriptingSystem&) = delete;

    bool init() override;
    void shutdown() override;
    void update(
        Registry& registry,
        RenderSettings& settings,
        IAudioSystem* audio,
        float dt,
        float totalTime) override;
    void reloadScript(const std::string& path) override;
    void reloadAll() override;
    void setKeyQueryCallback(KeyQueryCallback cb) override { keyQuery_ = std::move(cb); }
    void setBridgeCallbacks(const ScriptBridgeCallbacks& cb) override { bridge_ = cb; }
    void notifyCollision(EntityId a, EntityId b, const glm::vec3& contactPos, float impactSpeed) override;

private:
    struct ScriptInstance {
        std::string scriptPath;
        std::string resolvedPath;
        std::filesystem::file_time_type lastWriteTime{};
        int threadRef = -1;
        lua_State* thread = nullptr;
        bool started = false;
        bool failed = false;
    };

    struct PendingTimer {
        float remaining = 0.0f;
        int funcRef = -1;
        lua_State* thread = nullptr;
        EntityId entity = kInvalidEntity;
    };

    struct PendingCollision {
        EntityId a = kInvalidEntity;
        EntityId b = kInvalidEntity;
        glm::vec3 pos{0.0f};
        float impactSpeed = 0.0f;
    };

    struct Context {
        Registry* registry = nullptr;
        RenderSettings* settings = nullptr;
        IAudioSystem* audio = nullptr;
        KeyQueryCallback* keyQuery = nullptr;
        ScriptBridgeCallbacks* bridge = nullptr;
        std::vector<PendingTimer>* timers = nullptr;
        EntityId currentEntity = kInvalidEntity;
        float dt = 0.0f;
        float totalTime = 0.0f;
    };

    std::string resolveScriptPath(const std::string& path) const;
    bool compileAndLoad(EntityId entity, ScriptComponent& sc, ScriptInstance& inst);
    void releaseInstance(ScriptInstance& inst);
    void registerBindings();

    lua_State* L_ = nullptr;
    bool initialized_ = false;
    Context ctx_{};
    KeyQueryCallback keyQuery_{};
    ScriptBridgeCallbacks bridge_{};
    float hotReloadTimer_ = 0.0f;
    std::unordered_map<EntityId, ScriptInstance> instances_;
    std::vector<PendingTimer> timers_;
    std::vector<PendingCollision> collisions_;
};

} // namespace helios

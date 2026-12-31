#pragma once

#include "core/interfaces.hpp"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

struct lua_State;
struct lua_Debug;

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

    void debugSyncBreakpoints(const std::vector<ScriptBreakpoint>& breakpoints) override;
    void debugPause() override;
    void debugContinue() override;
    void debugStepInto() override;
    void debugStepOver() override;
    void debugStepOut() override;
    void debugAbort() override;
    void debugClearErrors() override;
    bool debugIsPaused() const override { return debugPaused_; }
    void debugCopyState(ScriptDebuggerState& io) const override;

private:
    struct ScriptInstance {
        std::string scriptPath;
        std::string resolvedPath;
        std::filesystem::file_time_type lastWriteTime{};
        int threadRef = -1;
        lua_State* thread = nullptr;
        int chunkRef = -1;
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

    struct CollisionCall {
        EntityId self = kInvalidEntity;
        EntityId other = kInvalidEntity;
        PendingCollision collision{};
    };

    enum class CallKind : uint8_t {
        None = 0,
        Chunk,
        OnStart,
        OnUpdate,
        OnCollision,
        Timer
    };

    struct PendingCall {
        bool active = false;
        CallKind kind = CallKind::None;
        EntityId entity = kInvalidEntity;
        std::string function{};
    };

    enum class StepMode : uint8_t {
        None = 0,
        Into,
        Over,
        Out
    };

    enum class BreakKind : uint8_t {
        None = 0,
        Breakpoint,
        Step,
        Pause
    };

    enum class DebugAction : uint8_t {
        None = 0,
        Continue,
        StepInto,
        StepOver,
        StepOut
    };

    enum class FramePhase : uint8_t {
        Idle = 0,
        Scripts,
        Collisions,
        Timers,
        Cleanup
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

    // --- Luau execution helpers (lua_resume based so breakpoints can suspend) ---
    bool runCall(lua_State* T, int nargs, const PendingCall& call);
    int handleResumeResult(lua_State* T, int status);
    void onCallFinished(const PendingCall& call);
    void recordCallError(const PendingCall& call, const std::string& rawError, bool markComponentFailed);
    void recordCompileError(EntityId entity, ScriptComponent* sc, const std::string& scriptPath,
        const std::string& function, const std::string& rawError);
    void prepareResumeAction(lua_State* T, DebugAction action);
    void resetFrameWork();

    // --- Debugger internals ---
    static void onDebugBreak(lua_State* L, lua_Debug* ar);
    static void onDebugStep(lua_State* L, lua_Debug* ar);
    static void onInterrupt(lua_State* L, int gc);
    void handleDebugBreak(lua_State* L, lua_Debug* ar);
    void handleDebugStep(lua_State* L, lua_Debug* ar);
    void handleInterrupt(lua_State* L);
    void snapshotPausedState(lua_State* T);
    void clearPausedSnapshot();
    void syncBreakpointsInternal(const std::vector<ScriptBreakpoint>& desired);
    int applyBreakpointToInstance(const ScriptInstance& inst, int line, bool enabled);
    bool breakpointMatches(const std::string& bpScript, const std::string& scriptPath, const std::string& resolvedPath) const;
    bool breakpointEnabledAt(const std::string& script, const std::string& resolvedPath, int line) const;
    std::string sourceToScriptPath(const std::string& source) const;
    void abortDebugPause();
    void clearContext();

    lua_State* L_ = nullptr;
    bool initialized_ = false;
    Context ctx_{};
    KeyQueryCallback keyQuery_{};
    ScriptBridgeCallbacks bridge_{};
    float hotReloadTimer_ = 0.0f;
    std::unordered_map<EntityId, ScriptInstance> instances_;
    std::vector<PendingTimer> timers_;
    std::vector<PendingCollision> collisions_;

    // Frame work state (allows suspending/resuming mid-frame on debug breaks).
    FramePhase phase_ = FramePhase::Idle;
    std::vector<EntityId> activeEntities_;
    size_t entityIndex_ = 0;
    int entityStep_ = 0;
    size_t collisionIndex_ = 0;
    size_t timerIndex_ = 0;
    float frameDt_ = 0.0f;
    float frameTotalTime_ = 0.0f;
    bool frameCheckHotReload_ = false;

    // Execution / debugger state.
    PendingCall pendingCall_{};
    std::vector<PendingTimer> dueTimers_;
    std::vector<CollisionCall> collisionCalls_;
    std::vector<ScriptBreakpoint> breakpoints_;
    std::vector<ScriptDebugError> errors_;
    ScriptDebuggerState pausedState_{};
    bool debugPaused_ = false;
    lua_State* debugThread_ = nullptr;
    lua_State* executingThread_ = nullptr;
    bool pauseRequested_ = false;
    bool suppressBreakOnce_ = false;
    bool suppressStepOnce_ = false;
    bool breakOnNextStep_ = false;
    uint32_t breakpointHits_ = 0;
    StepMode stepMode_ = StepMode::None;
    int stepDepth_ = 0;
    int stepLine_ = 0;
    BreakKind lastBreakKind_ = BreakKind::None;
    DebugAction requestedAction_ = DebugAction::None;
};

} // namespace helios

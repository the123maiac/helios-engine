#pragma once

#include "core/ecs.hpp"
#include "core/interfaces.hpp"
#include "core/types.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace helios {

struct BatchCommandResult {
    int index = 0;
    std::string cmd{};
    bool ok = false;
    std::string message{};
    std::string dataJson{"null"};
};

struct AgentCallbacks {
    std::function<void()> enterPlay;
    std::function<void()> exitPlay;
    std::function<void(bool hasValue, bool value)> togglePause;
    std::function<void()> newBlankScene;
    std::function<void()> loadDemoScene;
    std::function<void()> loadValleyScene;
    std::function<bool(const std::string& path)> loadScene;
    std::function<bool(const std::string& path, const glm::vec3& pos, float uniformScale)> importGltf;
    std::function<bool(const std::string& path)> saveScene;
    std::function<bool()> undo;
    std::function<bool()> redo;
    std::function<void(const std::string& label)> recordUndo;
    std::function<bool(const std::string& path, EntityId entity)> savePrefab;
    std::function<EntityId(const std::string& path, const glm::vec3& pos, EntityId parent)> spawnPrefab;
    std::function<bool(EntityId entity)> scatterFoliage;
    std::function<bool(EntityId entity)> regenerateTerrain;
    std::function<std::string()> playtestAuditJson;
    std::function<bool(const std::string& configPath, bool hasSeed, uint32_t seed, bool hasDist, int renderDist)> loadVoxel;
    std::function<bool(int32_t x, int32_t y, int32_t z, const std::string& blockName)> voxelSetBlock;
    std::function<std::string(int32_t x, int32_t y, int32_t z)> voxelGetBlock;
    std::function<std::string()> voxelStatsJson;
    std::function<void(const std::string& path)> requestScreenshot;
    std::function<bool()> isScreenshotPending;
    std::function<void()> reloadShaders;
    std::function<void()> reloadScripts;
    std::function<void()> markCameraTeleported;
    std::function<void()> rebuildIBL;
    std::function<void()> resetTemporal;
    std::function<void()> requestQuit;
    std::function<EntityId(float speed, float radius, bool hasOrigin, glm::vec3 origin, bool hasDir, glm::vec3 dir)> launchSphere;
    std::function<CameraState()> getCamera;
    std::function<void(const glm::vec3& pos, float yawRad, float pitchRad)> setCamera;
};

struct AgentContext {
    Registry* registry = nullptr;
    AssetLibrary* assets = nullptr;
    RenderSettings* settings = nullptr;
    EditorState* editor = nullptr;
    const FrameStats* stats = nullptr;
    std::string mode{"blank"};
    int frameCount = 0;
    float totalTime = 0.0f;
    AgentCallbacks cb{};
};

// Headless helpers (zero window / Vulkan init required).
bool runListAssetsHeadless(const std::string& outputPath);
int runValidateSceneHeadless(const std::string& scenePath, const std::string& jsonReportPath);
bool runExportSceneHeadless(const std::string& outputPath, int sceneKind, const std::string& jsonReportPath); // 0=blank, 1=demo, 2=valley

// JSON serialization helpers for reports/logs.
std::string renderSettingsToJsonString(const RenderSettings& settings);
bool writeRunJsonReport(
    const std::string& outputPath,
    const std::string& mode,
    const std::string& scenePath,
    const std::string& screenshotPath,
    int framesRendered,
    const std::vector<float>& frameTimesMs,
    const FrameStats& stats,
    const CameraState& camera,
    const RenderSettings& settings,
    const std::string& gpuName,
    const std::vector<BatchCommandResult>& batchResults);

class AgentBridge {
public:
    AgentBridge() = default;
    ~AgentBridge();

    bool enableIpc(const std::string& dirPath);
    void disableIpc();
    bool isIpcEnabled() const { return ipcEnabled_; }
    const std::string& ipcDir() const { return ipcDir_; }

    bool loadBatchCommands(const std::string& path);
    bool hasBatchCommands() const { return batchLoaded_; }
    bool isBatchFinished() const { return !batchLoaded_ || (batchCursor_ >= batchCommandsJson_.size() && waitFramesRemaining_ <= 0 && !waitingForScreenshot_); }

    // Called once per frame after hierarchy update (or before render).
    void tick(AgentContext& ctx, float dt);

    // Writes current state.json immediately (throttled inside tick).
    void publishState(const AgentContext& ctx, bool running = true);

    // Executes a single AgentBridge JSON command synchronously on the main thread (used by in-editor AI Assistant).
    BatchCommandResult executeActionJson(const std::string& cmdJsonStr, AgentContext& ctx);

    const std::vector<BatchCommandResult>& batchResults() const { return batchResults_; }

private:
    struct PendingIpcResult {
        bool active = false;
        std::string reqId{};
        std::string cmd{};
        std::string message{};
        std::string dataJson{"null"};
        std::string screenshotPath{};
        int waitFrames = 0;
        int maxFramesLeft = 30;
    };

    BatchCommandResult executeJsonCommand(const std::string& cmdJsonStr, int index, AgentContext& ctx, int& outWaitFrames, bool& outWaitScreenshot);
    void pollIpc(AgentContext& ctx);
    void flushPendingIpc(AgentContext& ctx);
    static bool writeFileAtomic(const std::string& targetPath, const std::string& contents);

    bool ipcEnabled_ = false;
    std::string ipcDir_{};
    float statePublishTimer_ = 1.0f;
    PendingIpcResult pendingIpc_{};

    bool batchLoaded_ = false;
    std::vector<std::string> batchCommandsJson_{};
    size_t batchCursor_ = 0;
    int waitFramesRemaining_ = 0;
    bool waitingForScreenshot_ = false;
    std::vector<BatchCommandResult> batchResults_{};
};

} // namespace helios

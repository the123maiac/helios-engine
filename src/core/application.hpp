#pragma once

#include "core/agent_bridge.hpp"
#include "core/ecs.hpp"
#include "core/interfaces.hpp"
#include "core/types.hpp"
#include "core/undo.hpp"
#include "core/window.hpp"
#include "systems/world_streaming.hpp"

#include <memory>
#include <string>
#include <vector>

namespace helios {

struct LaunchOptions {
    std::string scenePath{};
    std::string screenshotPath{};
    int targetFrames = 0;
    uint32_t width = 1600;
    uint32_t height = 900;
    bool exactSize = false;
    bool startPlay = false;
    bool startDemo = false;
    bool startValley = false;
    bool startVoxel = false;
    std::string worldConfigPath{"assets/world/default_open_world.json"};
    bool runtimeMode = false;
    bool showEditorUI = true;
    bool hasTimeOfDay = false;
    float timeOfDay = 8.3f;
    bool hasCamera = false;
    glm::vec3 camPos{0.0f};
    float camYawDeg = 0.0f;
    float camPitchDeg = 0.0f;
    bool enableValidation = false;
    bool noRt = false;
    int qualityPresetOverride = -1; // -1 unset, 0..3 low/medium/high/ultra
    bool headless = false;

    // Agent & automation flags
    std::string jsonReportPath{};
    bool hasListAssets = false;
    std::string listAssetsPath{};
    std::string validateScenePath{};
    std::string exportDemoPath{};
    std::string exportBlankPath{};
    std::string exportValleyPath{};
    std::string exportGameDir{};
    std::string exportGameTitle{"Helios Game"};
    std::string batchCommandsPath{};
    bool hasAgentIpcFlag = false;
    std::string agentIpcDir{};
    bool disableIpc = false;
};

class Application {
public:
    Application();
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    bool init(const LaunchOptions& options);
    int run();
    void shutdown();

private:
    void loadDefaultOrRequestedScene();
    void newEmptyScene();
    void loadValleyScene();
    bool loadVoxelWorld(const std::string& configPath, bool hasSeed = false, uint32_t seed = 1337u, bool hasDist = false, int renderDist = 6);
    void pushVoxelHud(const CameraState& cam);
    void enterPlayMode();
    void exitPlayMode();
    void resetScene();
    void saveScene(const std::string& path);
    void loadScene(const std::string& path);
    void undo();
    void redo();
    void syncUndoEditorState();
    bool regenerateTerrainEntity(EntityId id);
    bool scatterFoliageEntity(EntityId id);
    void scatterAllDirtyFoliage();
    std::string runPlaytestAuditJson();
    bool triggerExportGame(const std::string& outDir, const std::string& title);
    void handleShortcuts();
    void handleDroppedFiles();
    void updateCameraAndControls(float dt);
    void logBenchmarkSummary() const;
    AgentContext makeAgentContext();
    std::string activeModeName() const;
    CameraState buildActiveCameraState() const;
    EntityId ensurePlayerEntity();
    std::string resolveAssetPath(const std::string& path) const;

    LaunchOptions options_{};
    Window window_{};
    Registry registry_{};
    AssetLibrary assets_{};
    RenderSettings settings_{};
    EditorState editor_{};
    FrameStats stats_{};

    std::unique_ptr<IRenderer> renderer_;
    std::unique_ptr<IPhysicsSystem> physics_;
    std::unique_ptr<IAudioSystem> audio_;
    std::unique_ptr<IScriptingSystem> scripting_;
    std::unique_ptr<IVoxelWorldRuntime> voxelWorld_;
    std::unique_ptr<IEditorUI> editorUI_;
    WorldStreamer worldStreamer_{};
    float autosaveTimer_ = 0.0f;
    AgentBridge agentBridge_{};
    UndoStack undoStack_{};
    CameraShakeState cameraShake_{};
    std::vector<HudItem> frameHudItems_{};

    std::string playSnapshotJson_{};
    EntityId activePlayer_ = kInvalidEntity;
    float playerYaw_ = 0.0f;
    float playerPitch_ = 0.0f;
    float footstepTimer_ = 0.0f;
    bool scriptPlayerControlEnabled_ = true;
    bool scriptSuppressDefaultLmb_ = false;
    bool scriptCamOverride_ = false;
    glm::vec3 scriptCamPos_{0.0f};
    float scriptCamYaw_ = 0.0f;
    float scriptCamPitch_ = 0.0f;
    float scriptCamFov_ = 65.0f;
    float scriptCamRoll_ = 0.0f;
    bool cameraTeleported_ = true;
    uint64_t uploadedAssetVersion_ = 0;

    float totalTime_ = 0.0f;
    float lastSunTimeOfDay_ = 8.3f;
    float lastSunAzimuth_ = 225.0f;
    int frameCount_ = 0;
    bool captureRequested_ = false;
    bool captureCompleted_ = false;
    bool initialized_ = false;
    bool shuttingDown_ = false;
    bool wasDebugPaused_ = false;

    std::vector<float> frameTimesMs_;
};

LaunchOptions parseLaunchOptions(int argc, char** argv);

} // namespace helios

#pragma once

#include "core/interfaces.hpp"
#include "editor/editor_assistant.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace helios {

class EditorUI final : public IEditorUI {
public:
    EditorUI() = default;
    ~EditorUI() override = default;

    void init(EditorState& state) override;
    void shutdown() override;

    void draw(
        Registry& registry,
        AssetLibrary& assets,
        RenderSettings& settings,
        EditorState& editor,
        const FrameStats& stats) override;

    void applyTheme();
    void requestResetLayout() { resetLayoutRequested_ = true; }

private:
    enum class ContentAssetKind : uint8_t {
        SceneJson = 0,
        PrefabJson = 1,
        GltfModel = 2,
        LuauScript = 3,
        ImageTexture = 4,
        HdrTexture = 5,
        Other = 6
    };

    struct ContentEntry {
        std::string name{};
        std::string relativePath{};
        std::string fullPath{};
        std::string extension{};
        ContentAssetKind kind = ContentAssetKind::Other;
        uintmax_t fileSizeBytes = 0;
    };

    struct SunKeyframe {
        float time = 0.0f;
        float timeOfDay = 10.0f;
    };

    struct TransformKeyframe {
        float time = 0.0f;
        glm::vec3 position{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 scale{1.0f};
    };

    void ensureThemeApplied();
    void handleShortcuts(Registry& registry, EditorState& editor);
    void buildDefaultLayout(unsigned int dockspaceId, float width, float height);
    void drawMainMenuBar(Registry& registry, AssetLibrary& assets, RenderSettings& settings, EditorState& editor);
    void drawToolbar(Registry& registry, RenderSettings& settings, EditorState& editor, const FrameStats& stats);
    void drawStatusBar(const EditorState& editor, const FrameStats& stats);
    void drawViewport(Registry& registry, AssetLibrary& assets, RenderSettings& settings, EditorState& editor, const FrameStats& stats);
    void drawFullscreenPlayOverlay(EditorState& editor, const FrameStats& stats);
    void drawSceneOutliner(Registry& registry, AssetLibrary& assets, EditorState& editor);
    void drawOutlinerNode(EntityId entity, Registry& registry, EditorState& editor, int depth, std::vector<uint8_t>& visited);
    void drawDetailsInspector(Registry& registry, AssetLibrary& assets, EditorState& editor);
    void drawContentBrowser(Registry& registry, AssetLibrary& assets, EditorState& editor);
    void drawEnvironmentPanel(RenderSettings& settings, EditorState& editor);
    void drawMaterialEditorPanel(AssetLibrary& assets, EditorState& editor);
    void drawSequencerPanel(Registry& registry, RenderSettings& settings, EditorState& editor);
    void drawProfilerPanel(const FrameStats& stats, const Registry& registry);
    void drawConsolePanel();
    void drawDebuggerPanel(EditorState& editor);
    void drawAssistantPanel(Registry& registry, AssetLibrary& assets, RenderSettings& settings, EditorState& editor);
    void drawPopupsAndModals(Registry& registry, EditorState& editor);
    void evaluateSequencer(Registry& registry, RenderSettings& settings);

    EntityId spawnPresetEntity(const std::string& preset, Registry& registry, AssetLibrary& assets, EditorState& editor);
    void focusCameraOnEntity(EntityId entity, const Registry& registry, EditorState& editor);
    void refreshContentEntries(bool force = false);
    void recordProfilerSample(const FrameStats& stats);
    void sanitizeSelection(const Registry& registry, EditorState& editor);
    static std::string resolveAssetsRoot();

    bool themeApplied_ = false;
    bool layoutBuilt_ = false;
    bool resetLayoutRequested_ = false;

    // Panel visibility toggles
    bool showOutliner_ = true;
    bool showInspector_ = true;
    bool showContentBrowser_ = true;
    bool showEnvironment_ = true;
    bool showMaterialEditor_ = true;
    bool showSequencer_ = true;
    bool showProfiler_ = true;
    bool showConsole_ = true;
    bool showDebugger_ = true;
    bool showAssistant_ = true;
    EditorAssistant assistant_{};

    // Popups / modals
    bool openSceneModal_ = false;
    bool saveSceneAsModal_ = false;
    bool screenshotModal_ = false;
    bool exportGameModal_ = false;
    bool savePrefabModal_ = false;
    bool aboutModal_ = false;
    bool shortcutsModal_ = false;
    bool renameModal_ = false;
    EntityId renameTarget_ = kInvalidEntity;
    EntityId prefabTarget_ = kInvalidEntity;
    std::array<char, 128> renameBuf_{};
    std::array<char, 260> scenePathBuf_{};
    std::array<char, 260> screenshotPathBuf_{};
    std::array<char, 260> prefabPathBuf_{};
    std::array<char, 260> exportDirBuf_{};
    std::array<char, 128> exportTitleBuf_{};

    // Outliner state
    std::array<char, 128> outlinerSearch_{};

    // Inspector gimbal-safe Euler cache
    EntityId cachedRotEntity_ = kInvalidEntity;
    glm::quat cachedRotQuat_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 cachedRotEulerDeg_{0.0f};
    EntityId lastSelectedForRename_ = kInvalidEntity;
    std::array<char, 128> inspectorNameBuf_{};
    std::array<char, 128> inspectorTagBuf_{};
    std::array<char, 128> inspectorAudioClipBuf_{};
    std::array<char, 260> inspectorScriptPathBuf_{};
    std::array<char, 260> inspectorHeightmapBuf_{};

    // Material Editor state
    int selectedMaterialIndex_ = 0;
    std::array<char, 128> materialSearch_{};

    // Sequencer / Timeline state
    bool seqPlaying_ = false;
    bool seqLoop_ = true;
    float seqTime_ = 0.0f;
    float seqDuration_ = 20.0f;
    float seqSpeed_ = 1.0f;
    std::vector<SunKeyframe> sunKeys_{};
    EntityId seqEntity_ = kInvalidEntity;
    std::vector<TransformKeyframe> entityKeys_{};

    // Content Browser cache
    std::string assetsRoot_{};
    std::vector<ContentEntry> contentEntries_{};
    std::vector<std::string> discoveredScripts_{};
    std::vector<std::string> discoveredScenes_{};
    std::vector<std::string> discoveredPrefabs_{};
    std::array<char, 128> contentSearch_{};
    int contentCategoryFilter_ = 0; // 0=All, 1=Scenes, 2=Prefabs, 3=Models, 4=Scripts, 5=Textures, 6=Built-in
    double lastContentScanTime_ = -100.0;

    // Profiler ring buffers
    static constexpr size_t kProfilerHistory = 180;
    std::array<float, kProfilerHistory> frameTimeHistory_{};
    std::array<float, kProfilerHistory> gpuTimeHistory_{};
    std::array<float, kProfilerHistory> cpuTimeHistory_{};
    size_t profilerCursor_ = 0;
    size_t profilerCount_ = 0;
    float profilerPeakMs_ = 16.67f;

    // Console Log state
    std::array<char, 128> logSearch_{};
    bool logShowTrace_ = false;
    bool logShowInfo_ = true;
    bool logShowWarn_ = true;
    bool logShowError_ = true;
    bool logAutoScroll_ = true;
    size_t lastLogCount_ = 0;

    // Script Debugger panel state
    std::array<char, 260> debugBreakpointScriptBuf_{};
    int debugBreakpointLine_ = 1;
    int debugSelectedFrame_ = 0;

    // Viewport transient state
    bool gizmoActiveThisFrame_ = false;
    bool gizmoWasUsing_ = false;
    bool dropOverlayActive_ = false;
    float dropFlashTimer_ = 0.0f;
};

} // namespace helios

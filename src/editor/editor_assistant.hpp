#pragma once

#include "core/types.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace helios {

class Registry;
struct AssetLibrary;

enum class AssistantProviderKind : int {
    NvidiaNim = 0,
    HuggingFace = 1,
    OfflineRecipes = 2
};

enum class AssistantMode : int {
    Builder = 0,
    LuauCoder = 1,
    LookDev = 2,
    Debugger = 3
};

struct AssistantProposalItem {
    std::string actionJson{};
    std::string summary{};
    bool enabled = true;
};

struct AssistantMessage {
    bool isUser = false;
    bool isError = false;
    std::string providerLabel{};
    std::string modelLabel{};
    std::string text{};
    std::string reasoning{};
    bool showReasoning = false;
    std::vector<AssistantProposalItem> proposals{};
    bool proposalsHandled = false;
    bool proposalsApplied = false;
    std::vector<std::string> applyResults{};
};

class EditorAssistant {
public:
    EditorAssistant() = default;
    ~EditorAssistant();

    EditorAssistant(const EditorAssistant&) = delete;
    EditorAssistant& operator=(const EditorAssistant&) = delete;

    void init();
    void shutdown();

    // Polls background HTTP thread for completed responses and syncs execution results.
    void tick(EditorState& editor);

    void sendPrompt(
        const std::string& userPrompt,
        const Registry& registry,
        const AssetLibrary& assets,
        const RenderSettings& settings,
        const EditorState& editor);

    void retryLastPrompt(
        const Registry& registry,
        const AssetLibrary& assets,
        const RenderSettings& settings,
        const EditorState& editor);

    void cancelRequest();
    void clearConversation();

    void fetchLiveModels();
    void testConnection();
    bool isFetchingModels() const { return fetchingModels_.load(); }
    const std::vector<std::string>& activeLiveModels() const;

    void applyProposal(size_t messageIndex, EditorState& editor);
    void discardProposal(size_t messageIndex);

    bool saveConfig();
    void clearSavedKeys();

    bool isBusy() const { return busy_.load(); }
    bool hasAnyKey() const { return nimKeyBuf_[0] != '\0' || hfKeyBuf_[0] != '\0'; }
    bool hasActiveKey() const;
    std::string activeProviderLabel() const;
    const char* activeModeLabel() const;
    std::string activeModelId() const;
    double activeRequestElapsedSec() const;

    // UI-bound state
    AssistantProviderKind provider = AssistantProviderKind::NvidiaNim;
    AssistantMode mode = AssistantMode::Builder;
    bool streamTokens = true;
    std::string lastUserPrompt{};
    std::string connectionStatus{};
    std::string selectedNimModel = "moonshotai/kimi-k3.1-pro";
    std::string selectedHfModel = "moonshotai/Kimi-K3.1-Pro";
    std::vector<std::string> liveNimModels{};
    std::vector<std::string> liveHfModels{};
    std::array<char, 96> modelFilterBuf_{};
    std::string liveModelsStatus{};
    bool useCustomModel = false;
    bool autoApply = false;
    bool showKeys = false;
    bool settingsExpanded = false;
    bool configDirty = false;
    bool autoFetchedNim_ = false;
    bool autoFetchedHf_ = false;
    std::string configStatus{};

    std::array<char, 192> customModelBuf_{};
    std::array<char, 256> nimKeyBuf_{};
    std::array<char, 256> hfKeyBuf_{};
    std::array<char, 1024> inputBuf_{};

    std::vector<AssistantMessage> messages{};

    static const char* const* nvidiaModels(int& outCount);
    static const char* const* huggingFaceModels(int& outCount);

private:
    struct PendingResult {
        bool ready = false;
        bool ok = false;
        std::string providerLabel{};
        std::string modelLabel{};
        std::string text{};
        std::string reasoning{};
        std::string errorMsg{};
        std::vector<AssistantProposalItem> proposals{};
    };

    struct PendingModelsResult {
        bool ready = false;
        bool ok = false;
        AssistantProviderKind provider = AssistantProviderKind::NvidiaNim;
        std::vector<std::string> models{};
        std::string status{};
    };

    void loadConfigAndEnv();
    void joinWorker();
    void joinModelWorker();
    static std::string configFilePath();
    static std::string buildSystemPrompt(AssistantMode mode);
    static std::string buildContextSummary(
        const Registry& registry,
        const AssetLibrary& assets,
        const RenderSettings& settings,
        const EditorState& editor);
    static void parseAssistantContent(
        const std::string& raw,
        std::string& outText,
        std::string& outReasoning,
        std::vector<AssistantProposalItem>& outProposals);
    static std::string summarizeActionJson(const std::string& actionJson);

    AssistantMessage buildOfflineReply(
        const std::string& prompt,
        const Registry& registry,
        const RenderSettings& settings,
        const EditorState& editor);

    using StreamCallback = std::function<void(const std::string& contentDelta, const std::string& reasoningDelta)>;

    static bool postChatCompletionsStreamingHttps(
        const std::string& url,
        const std::string& bearerToken,
        const std::string& bodyJson,
        bool expectSse,
        const StreamCallback& onDelta,
        std::string& outFullContent,
        std::string& outFullReasoning,
        std::string& outError,
        const std::atomic<bool>& cancelFlag);

    static bool httpGetJsonHttps(
        const std::string& url,
        const std::string& bearerToken,
        std::string& outResponseBody,
        std::string& outError,
        const std::atomic<bool>& cancelFlag);

    std::atomic<bool> busy_{false};
    std::atomic<bool> fetchingModels_{false};
    std::atomic<bool> cancelRequested_{false};
    std::thread worker_{};
    std::thread modelWorker_{};
    std::mutex resultMutex_{};
    std::mutex modelResultMutex_{};
    std::mutex streamMutex_{};
    std::string streamLiveContent_{};
    std::string streamLiveReasoning_{};
    bool streamActive_ = false;
    size_t streamMsgIdx_ = static_cast<size_t>(-1);
    std::chrono::steady_clock::time_point requestStartTime_{};
    bool testingConnection_ = false;
    std::chrono::steady_clock::time_point testStartTime_{};
    PendingResult pendingResult_{};
    PendingModelsResult pendingModels_{};
    size_t lastAppliedMsgIdx_ = static_cast<size_t>(-1);
    bool initialized_ = false;
};

} // namespace helios

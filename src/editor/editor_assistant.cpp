#include "editor/editor_assistant.hpp"

#include "core/ecs.hpp"
#include "core/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace helios {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

constexpr const char* kNimEndpoint       = "https://integrate.api.nvidia.com/v1/chat/completions";
constexpr const char* kHfEndpoint        = "https://router.huggingface.co/v1/chat/completions";
constexpr const char* kNimModelsEndpoint = "https://integrate.api.nvidia.com/v1/models";
constexpr const char* kHfModelsEndpoint  = "https://router.huggingface.co/v1/models";

constexpr const char* kNimModels[] = {
    "moonshotai/kimi-k3.1-pro",
    "mistralai/mistral-large-4-1t-a52b",
    "nvidia/nemotron-3-ultra-550b-a55b",
    "nvidia/nemotron-3.5-super-vl-120b-a12b",
    "nvidia/nemotron-3.5-lightning-30b-a3b",
    "qwen/qwen4-35b-a3b",
    "z-ai/glm-5.3-flash",
    "minimaxai/minimax-m3.1-flash",
    "stepfun-ai/step-5-preview",
    "deepseek-ai/deepseek-v3.1",
    "deepseek-ai/deepseek-r1",
    "meta/llama-3.3-70b-instruct",
};

constexpr const char* kHfModels[] = {
    "moonshotai/Kimi-K3.1-Pro",
    "mistralai/Mistral-Large-4-1T-A52B",
    "deepseek-ai/DeepSeek-V4-Pro",
    "deepseek-ai/DeepSeek-V4.1-Flash",
    "moonshotai/Kimi-K2.7-Code",
    "nvidia/NVIDIA-Nemotron-3.5-Lightning-30B-A3B-BF16",
    "MiniMaxAI/MiniMax-M3.1-Flash",
    "deepseek-ai/DeepSeek-R1-0528",
    "meta-llama/Llama-3.3-70B-Instruct",
};

void copyBuf(char* dst, size_t dstSize, const std::string& src) {
    if (!dst || dstSize == 0) return;
    const size_t n = std::min(src.size(), dstSize - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string toLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trimCopy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string readEnvFirst(std::initializer_list<const char*> names) {
    for (const char* name : names) {
        const char* val = std::getenv(name);
        if (val && val[0] != '\0') return std::string(val);
    }
    return {};
}

std::string redactKey(const std::string& text, const std::string& key) {
    if (key.size() < 8) return text;
    std::string out = text;
    size_t pos = 0;
    while ((pos = out.find(key, pos)) != std::string::npos) {
        out.replace(pos, key.size(), "[REDACTED]");
        pos += 10;
    }
    return out;
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
#endif

glm::vec3 cameraForwardVec(float yawRad, float pitchRad) {
    return glm::normalize(glm::vec3(
        -std::sin(yawRad) * std::cos(pitchRad),
        std::sin(pitchRad),
        -std::cos(yawRad) * std::cos(pitchRad)));
}

std::string resolveReadableScriptPath(const std::string& scriptPath) {
    if (scriptPath.empty()) return {};
    std::error_code ec;
    const fs::path p(scriptPath);
    if (fs::exists(p, ec) && fs::is_regular_file(p, ec)) return p.string();
    const fs::path alt1 = fs::path("assets") / "scripts" / p.filename();
    if (fs::exists(alt1, ec) && fs::is_regular_file(alt1, ec)) return alt1.string();
    const fs::path alt2 = fs::path("assets") / p;
    if (fs::exists(alt2, ec) && fs::is_regular_file(alt2, ec)) return alt2.string();
    return {};
}

std::string readFileLimited(const std::string& path, size_t maxBytes) {
    const std::string resolved = resolveReadableScriptPath(path);
    if (resolved.empty()) return {};
    std::ifstream ifs(resolved, std::ios::binary);
    if (!ifs.is_open()) return {};
    std::string data(maxBytes, '\0');
    ifs.read(data.data(), static_cast<std::streamsize>(maxBytes));
    data.resize(static_cast<size_t>(ifs.gcount()));
    if (!ifs.eof() && ifs.good()) data += "\n-- [truncated]";
    return data;
}

std::string readNumberedLineWindow(const std::string& path, int centerLine, int radius = 12) {
    const std::string resolved = resolveReadableScriptPath(path);
    if (resolved.empty()) return {};
    std::ifstream ifs(resolved, std::ios::binary);
    if (!ifs.is_open()) return {};
    const int startLine = std::max(1, centerLine - radius);
    const int endLine = std::min(startLine + 24, centerLine + radius);
    std::ostringstream oss;
    std::string line;
    int lineNo = 0;
    while (std::getline(ifs, line)) {
        ++lineNo;
        if (lineNo < startLine) continue;
        if (lineNo > endLine) break;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        oss << (lineNo == centerLine ? ">> " : "   ") << lineNo << " | " << line << "\n";
    }
    return oss.str();
}

std::string jsonFloat3Str(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return std::string(buf);
}

} // namespace

const char* const* EditorAssistant::nvidiaModels(int& outCount) {
    outCount = static_cast<int>(sizeof(kNimModels) / sizeof(kNimModels[0]));
    return kNimModels;
}

const char* const* EditorAssistant::huggingFaceModels(int& outCount) {
    outCount = static_cast<int>(sizeof(kHfModels) / sizeof(kHfModels[0]));
    return kHfModels;
}

EditorAssistant::~EditorAssistant() {
    shutdown();
}

std::string EditorAssistant::configFilePath() {
    return (fs::path(".helios") / "assistant_config.json").generic_string();
}

void EditorAssistant::init() {
    if (initialized_) return;
    initialized_ = true;
    loadConfigAndEnv();
    settingsExpanded = !hasAnyKey();

    if (messages.empty()) {
        AssistantMessage welcome;
        welcome.isUser = false;
        welcome.providerLabel = activeProviderLabel();
        welcome.modelLabel = hasActiveKey() ? activeModelId() : "ready";
        welcome.text = hasAnyKey()
            ? "Helios AI Assistant is ready (Kimi K3.1 Pro, Mistral Large 4, Nemotron 3 Ultra, DeepSeek V4, plus live /v1/models catalog fetch). Ask about your scene, Luau scripts, lighting, or errors. Mutations appear as undoable Proposal Cards."
            : "Add your NVIDIA NIM (nvapi-...) or Hugging Face (hf_...) API key below to use frontier open-source models like Kimi K3.1 Pro, Mistral Large 4, Nemotron 3 Ultra, and DeepSeek V4 — click Fetch Live for the full /v1/models catalog, or switch to Offline Recipes anytime. Keys are stored only in gitignored .helios/assistant_config.json.";
        messages.push_back(std::move(welcome));
    }
}

void EditorAssistant::shutdown() {
    cancelRequested_.store(true);
    joinWorker();
    joinModelWorker();
    initialized_ = false;
}

void EditorAssistant::joinWorker() {
    if (worker_.joinable()) {
        worker_.join();
    }
    busy_.store(false);
}

void EditorAssistant::joinModelWorker() {
    if (modelWorker_.joinable()) {
        modelWorker_.join();
    }
    fetchingModels_.store(false);
}

const std::vector<std::string>& EditorAssistant::activeLiveModels() const {
    return (provider == AssistantProviderKind::HuggingFace) ? liveHfModels : liveNimModels;
}

bool EditorAssistant::hasActiveKey() const {
    if (provider == AssistantProviderKind::NvidiaNim) return nimKeyBuf_[0] != '\0';
    if (provider == AssistantProviderKind::HuggingFace) return hfKeyBuf_[0] != '\0';
    return true; // OfflineRecipes needs no key
}

std::string EditorAssistant::activeProviderLabel() const {
    switch (provider) {
        case AssistantProviderKind::NvidiaNim:      return "NVIDIA NIM";
        case AssistantProviderKind::HuggingFace:    return "Hugging Face";
        case AssistantProviderKind::OfflineRecipes: return "Offline";
    }
    return "Offline";
}

const char* EditorAssistant::activeModeLabel() const {
    switch (mode) {
        case AssistantMode::Builder:   return "Builder";
        case AssistantMode::LuauCoder: return "Luau";
        case AssistantMode::LookDev:   return "LookDev";
        case AssistantMode::Debugger:  return "Debug";
    }
    return "Builder";
}

double EditorAssistant::activeRequestElapsedSec() const {
    if (!busy_.load()) return 0.0;
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(now - requestStartTime_).count();
}

std::string EditorAssistant::activeModelId() const {
    if (provider == AssistantProviderKind::OfflineRecipes) return "offline-recipes";
    if (useCustomModel && customModelBuf_[0] != '\0') return trimCopy(customModelBuf_.data());
    if (provider == AssistantProviderKind::NvidiaNim) {
        return !selectedNimModel.empty() ? selectedNimModel : std::string(kNimModels[0]);
    }
    return !selectedHfModel.empty() ? selectedHfModel : std::string(kHfModels[0]);
}

void EditorAssistant::loadConfigAndEnv() {
    const std::string envNim = readEnvFirst({"NVIDIA_API_KEY", "NVAPI_KEY"});
    const std::string envHf  = readEnvFirst({"HF_TOKEN", "HUGGINGFACE_HUB_TOKEN", "HUGGINGFACE_API_KEY"});
    if (!envNim.empty()) copyBuf(nimKeyBuf_.data(), nimKeyBuf_.size(), envNim);
    if (!envHf.empty())  copyBuf(hfKeyBuf_.data(), hfKeyBuf_.size(), envHf);

    std::error_code ec;
    const std::string cfgPath = configFilePath();
    if (!fs::exists(cfgPath, ec)) {
        if (nimKeyBuf_[0] == '\0' && hfKeyBuf_[0] != '\0') {
            provider = AssistantProviderKind::HuggingFace;
        }
        return;
    }

    try {
        std::ifstream ifs(cfgPath, std::ios::binary);
        if (!ifs.is_open()) return;
        json j;
        ifs >> j;
        if (!j.is_object()) return;

        const int prov = j.value("provider", static_cast<int>(provider));
        provider = static_cast<AssistantProviderKind>(std::clamp(prov, 0, 2));
        mode = static_cast<AssistantMode>(std::clamp(j.value("mode", 0), 0, 3));
        streamTokens = j.value("streamTokens", true);

        const int nimCount = static_cast<int>(sizeof(kNimModels) / sizeof(kNimModels[0]));
        const int hfCount  = static_cast<int>(sizeof(kHfModels) / sizeof(kHfModels[0]));
        const std::string savedNimModel = trimCopy(j.value("selectedNimModel", std::string{}));
        const std::string savedHfModel  = trimCopy(j.value("selectedHfModel", std::string{}));
        if (!savedNimModel.empty()) {
            selectedNimModel = savedNimModel;
        } else if (j.contains("nimModelIndex") && j["nimModelIndex"].is_number_integer()) {
            selectedNimModel = kNimModels[std::clamp(j.value("nimModelIndex", 0), 0, nimCount - 1)];
        } else {
            selectedNimModel = kNimModels[0];
        }
        if (!savedHfModel.empty()) {
            selectedHfModel = savedHfModel;
        } else if (j.contains("hfModelIndex") && j["hfModelIndex"].is_number_integer()) {
            selectedHfModel = kHfModels[std::clamp(j.value("hfModelIndex", 0), 0, hfCount - 1)];
        } else {
            selectedHfModel = kHfModels[0];
        }

        useCustomModel = j.value("useCustomModel", false);
        autoApply = j.value("autoApply", false);
        copyBuf(customModelBuf_.data(), customModelBuf_.size(), j.value("customModel", std::string{}));

        const std::string savedNim = j.value("nvidiaApiKey", std::string{});
        const std::string savedHf  = j.value("huggingFaceApiKey", std::string{});
        if (!savedNim.empty()) copyBuf(nimKeyBuf_.data(), nimKeyBuf_.size(), savedNim);
        if (!savedHf.empty())  copyBuf(hfKeyBuf_.data(), hfKeyBuf_.size(), savedHf);
        configStatus = "Loaded config from .helios/assistant_config.json";
    } catch (...) {
        configStatus = "Failed to parse .helios/assistant_config.json";
    }
}

bool EditorAssistant::saveConfig() {
    try {
        const fs::path p = configFilePath();
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        json j{
            {"provider", static_cast<int>(provider)},
            {"mode", static_cast<int>(mode)},
            {"streamTokens", streamTokens},
            {"selectedNimModel", trimCopy(selectedNimModel)},
            {"selectedHfModel", trimCopy(selectedHfModel)},
            {"useCustomModel", useCustomModel},
            {"customModel", trimCopy(customModelBuf_.data())},
            {"autoApply", autoApply},
            {"nvidiaApiKey", trimCopy(nimKeyBuf_.data())},
            {"huggingFaceApiKey", trimCopy(hfKeyBuf_.data())},
        };
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            configStatus = "Could not write .helios/assistant_config.json";
            return false;
        }
        ofs << j.dump(2) << "\n";
        configDirty = false;
        configStatus = "Saved to .helios/assistant_config.json (gitignored)";
        return true;
    } catch (...) {
        configStatus = "Error saving assistant config";
        return false;
    }
}

void EditorAssistant::clearSavedKeys() {
    nimKeyBuf_.fill('\0');
    hfKeyBuf_.fill('\0');
    saveConfig();
    configStatus = "Cleared saved API keys";
}

void EditorAssistant::clearConversation() {
    messages.clear();
    lastAppliedMsgIdx_ = static_cast<size_t>(-1);
}

void EditorAssistant::cancelRequest() {
    cancelRequested_.store(true);
}

void EditorAssistant::applyProposal(size_t messageIndex, EditorState& editor) {
    if (messageIndex >= messages.size()) return;
    auto& msg = messages[messageIndex];
    if (msg.proposalsHandled || msg.proposals.empty()) return;
    if (!editor.assistantPendingActionJsons.empty()) return;

    editor.assistantPendingActionJsons.clear();
    for (const auto& item : msg.proposals) {
        if (item.enabled) {
            editor.assistantPendingActionJsons.push_back(item.actionJson);
        }
    }
    if (editor.assistantPendingActionJsons.empty()) return;
    editor.assistantPendingUndoLabel = "AI Assistant (" + msg.providerLabel + ")";
    editor.assistantLastActionResults.clear();
    msg.proposalsHandled = true;
    msg.proposalsApplied = true;
    lastAppliedMsgIdx_ = messageIndex;
}

void EditorAssistant::discardProposal(size_t messageIndex) {
    if (messageIndex >= messages.size()) return;
    messages[messageIndex].proposalsHandled = true;
    messages[messageIndex].proposalsApplied = false;
}

void EditorAssistant::tick(EditorState& editor) {
    // Sync results from previously applied proposal
    if (lastAppliedMsgIdx_ < messages.size() &&
        editor.assistantPendingActionJsons.empty() &&
        !editor.assistantLastActionResults.empty()) {
        messages[lastAppliedMsgIdx_].applyResults = editor.assistantLastActionResults;
        editor.assistantLastActionResults.clear();
        lastAppliedMsgIdx_ = static_cast<size_t>(-1);
    }

    // Mirror live streaming tokens into the active placeholder message every frame
    if (busy_.load() && streamActive_ && streamMsgIdx_ < messages.size()) {
        std::lock_guard<std::mutex> lock(streamMutex_);
        if (!streamLiveContent_.empty()) {
            messages[streamMsgIdx_].text = streamLiveContent_;
        }
        if (!streamLiveReasoning_.empty()) {
            messages[streamMsgIdx_].reasoning = streamLiveReasoning_;
        }
    }

    // Collect async HTTP response
    PendingResult done;
    bool hasDone = false;
    {
        std::lock_guard<std::mutex> lock(resultMutex_);
        if (pendingResult_.ready) {
            done = std::move(pendingResult_);
            pendingResult_ = PendingResult{};
            hasDone = true;
        }
    }
    if (hasDone) {
        joinWorker();
        AssistantMessage reply;
        reply.isUser = false;
        reply.isError = !done.ok;
        reply.providerLabel = done.providerLabel;
        reply.modelLabel = done.modelLabel;
        reply.text = done.ok ? done.text : done.errorMsg;
        reply.reasoning = done.reasoning;
        reply.proposals = std::move(done.proposals);

        size_t finalIdx = 0;
        if (streamActive_ && streamMsgIdx_ < messages.size()) {
            messages[streamMsgIdx_] = std::move(reply);
            finalIdx = streamMsgIdx_;
        } else {
            messages.push_back(std::move(reply));
            finalIdx = messages.size() - 1;
        }
        {
            std::lock_guard<std::mutex> lock(streamMutex_);
            streamLiveContent_.clear();
            streamLiveReasoning_.clear();
        }
        streamActive_ = false;
        streamMsgIdx_ = static_cast<size_t>(-1);

        if (done.ok && autoApply && !messages[finalIdx].proposals.empty()) {
            applyProposal(finalIdx, editor);
        }
    }

    // Collect async live /v1/models catalog fetch
    PendingModelsResult modelsDone;
    bool hasModelsDone = false;
    {
        std::lock_guard<std::mutex> lock(modelResultMutex_);
        if (pendingModels_.ready) {
            modelsDone = std::move(pendingModels_);
            pendingModels_ = PendingModelsResult{};
            hasModelsDone = true;
        }
    }
    if (hasModelsDone) {
        joinModelWorker();
        const size_t count = modelsDone.models.size();
        if (modelsDone.ok) {
            if (modelsDone.provider == AssistantProviderKind::HuggingFace) {
                liveHfModels = std::move(modelsDone.models);
            } else {
                liveNimModels = std::move(modelsDone.models);
            }
        }
        if (testingConnection_) {
            testingConnection_ = false;
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - testStartTime_).count();
            const char* provName = (modelsDone.provider == AssistantProviderKind::HuggingFace) ? "Hugging Face" : "NVIDIA NIM";
            if (modelsDone.ok) {
                connectionStatus = "Connected to " + std::string(provName) + " in " + std::to_string(ms) +
                    " ms (" + std::to_string(count) + " live models)";
                liveModelsStatus = connectionStatus;
            } else {
                connectionStatus = "Connection test failed (" + std::to_string(ms) + " ms): " + modelsDone.status;
                liveModelsStatus = connectionStatus;
            }
        } else {
            liveModelsStatus = std::move(modelsDone.status);
        }
    }
}

std::string EditorAssistant::summarizeActionJson(const std::string& actionJson) {
    try {
        const json j = json::parse(actionJson);
        const std::string cmd = j.value("cmd", "unknown");
        if (cmd == "set_setting") {
            return "set_setting: " + j.value("key", "?") + " = " + j["value"].dump();
        }
        if (cmd == "create_material") {
            return "create_material: '" + j.value("name", "Material") + "'" +
                   (j.contains("emissiveIntensity") ? " (emissive " + j["emissiveIntensity"].dump() + ")" : "");
        }
        if (cmd == "spawn_entity") {
            const std::string mesh = j.value("meshName", j.value("mesh", "Cube"));
            const std::string mat = j.value("materialName", j.value("material", ""));
            return "spawn_entity: '" + j.value("name", "Entity") + "' (" + mesh + (mat.empty() ? "" : " / " + mat) + ")";
        }
        if (cmd == "duplicate_entity") {
            const std::string src = j.value("name", j.value("entity", "?"));
            const std::string dst = j.value("newName", "");
            return "duplicate_entity: '" + src + "'" + (dst.empty() ? "" : " -> '" + dst + "'");
        }
        if (cmd == "modify_entity") {
            return "modify_entity: '" + j.value("name", j.value("entity", "?")) + "'";
        }
        if (cmd == "focus_entity") {
            return "focus_entity: '" + j.value("name", j.value("entity", "?")) + "'";
        }
        if (cmd == "delete_entity") {
            return "delete_entity: '" + j.value("name", j.value("entity", "?")) + "'";
        }
        if (cmd == "create_script") {
            return "create_script: assets/scripts/" + fs::path(j.value("name", "script.luau")).filename().string();
        }
        if (cmd == "set_camera") {
            return "set_camera: move editor camera";
        }
        return cmd + ": " + actionJson.substr(0, std::min<size_t>(actionJson.size(), 90));
    } catch (...) {
        return actionJson.substr(0, std::min<size_t>(actionJson.size(), 90));
    }
}

void EditorAssistant::parseAssistantContent(
    const std::string& raw,
    std::string& outText,
    std::string& outReasoning,
    std::vector<AssistantProposalItem>& outProposals) {
    std::string work = raw;
    outReasoning.clear();
    outProposals.clear();

    // Extract DeepSeek-R1 / Qwen3 <think>...</think> blocks
    const size_t tStart = work.find("<think>");
    if (tStart != std::string::npos) {
        const size_t tEnd = work.find("</think>", tStart + 7);
        if (tEnd != std::string::npos) {
            outReasoning = trimCopy(work.substr(tStart + 7, tEnd - (tStart + 7)));
            work.erase(tStart, (tEnd + 8) - tStart);
        }
    }

    // Extract fenced ```helios-actions or ```json action arrays
    std::string cleaned;
    size_t cursor = 0;
    while (cursor < work.size()) {
        const size_t fence = work.find("```", cursor);
        if (fence == std::string::npos) {
            cleaned += work.substr(cursor);
            break;
        }
        cleaned += work.substr(cursor, fence - cursor);
        const size_t nl = work.find('\n', fence + 3);
        if (nl == std::string::npos) {
            cleaned += work.substr(fence);
            break;
        }
        const std::string lang = toLowerCopy(trimCopy(work.substr(fence + 3, nl - (fence + 3))));
        const size_t closeFence = work.find("```", nl + 1);
        if (closeFence == std::string::npos) {
            cleaned += work.substr(fence);
            break;
        }
        const std::string body = trimCopy(work.substr(nl + 1, closeFence - (nl + 1)));
        bool consumedAsProposal = false;
        if (lang == "helios-actions" || lang == "json" || lang.empty()) {
            try {
                const json parsed = json::parse(body);
                if (parsed.is_array() && !parsed.empty() &&
                    parsed[0].is_object() && parsed[0].contains("cmd")) {
                    for (const auto& item : parsed) {
                        if (item.is_object() && item.contains("cmd") && item["cmd"].is_string()) {
                            const std::string itemStr = item.dump();
                            outProposals.push_back({itemStr, summarizeActionJson(itemStr)});
                        }
                    }
                    consumedAsProposal = !outProposals.empty();
                } else if (parsed.is_object() && parsed.contains("cmd") && parsed["cmd"].is_string()) {
                    const std::string itemStr = parsed.dump();
                    outProposals.push_back({itemStr, summarizeActionJson(itemStr)});
                    consumedAsProposal = true;
                }
            } catch (...) {
            }
        }
        if (!consumedAsProposal) {
            cleaned += work.substr(fence, (closeFence + 3) - fence);
        }
        cursor = closeFence + 3;
    }

    outText = trimCopy(cleaned);
    if (outText.empty() && !outProposals.empty()) {
        outText = "Prepared " + std::to_string(outProposals.size()) + " proposed editor action(s). Review and click Apply below.";
    }
}

std::string EditorAssistant::buildSystemPrompt(AssistantMode mode) {
    std::string modeNote;
    switch (mode) {
        case AssistantMode::Builder:
            modeNote = "ACTIVE MODE: Scene Builder. Compose clean 3D architecture/props in front of `editorCamera.inFrontOfCamera`, add physics (`rigidBody` + `collider`) when useful, create custom PBR/emissive materials with `create_material`, and offer `focus_entity` if spawning a hero landmark.\n";
            break;
        case AssistantMode::LuauCoder:
            modeNote = "ACTIVE MODE: Luau Coder. Write idiomatic, defensive Luau scripts (`onStart(id)`, `onUpdate(id, dt)`), guard `engine.findEntity()` results for nil, and output `create_script` proposals attached to the relevant entity.\n";
            break;
        case AssistantMode::LookDev:
            modeNote = "ACTIVE MODE: LookDev & Lighting. Craft cinematic mood using `set_setting` (timeOfDay, sunIntensity, fogDensity, bloomIntensity, exposureBias, rtShadows/rtReflections/rtGi), custom materials (`create_material`), and atmospheric point/spot lights.\n";
            break;
        case AssistantMode::Debugger:
            modeNote = "ACTIVE MODE: Debugger. Diagnose errors using `debugger` stack/source context and `recentConsoleErrors`. Pinpoint root cause succinctly and propose patched `create_script` files or `debug_*` commands.\n";
            break;
    }

    return
        "You are Helios AI, the built-in copilot inside Helios Engine (C++20, Vulkan 1.3 HW RT, Jolt Physics, Luau scripting).\n" +
        modeNote +
        "Give concise, practical answers. Whenever the user asks to modify the scene, materials, lighting, camera, scripts, or debugger, "
        "append a SINGLE fenced ```helios-actions block containing a JSON array of validated AgentBridge commands:\n"
        "  - {\"cmd\":\"set_setting\",\"key\":\"timeOfDay|sunIntensity|fogDensity|fogHeightFalloff|volumetricIntensity|bloomIntensity|exposureBias|rayTracingEnabled|rtShadows|rtReflections|rtGi|qualityPreset\",\"value\":...}\n"
        "  - {\"cmd\":\"create_material\",\"name\":\"AI_NeonCyan\",\"baseColor\":[0.1,0.9,1.0,1.0],\"roughness\":0.2,\"metallic\":0.0,\"emissiveColor\":[0.1,0.95,1.0],\"emissiveIntensity\":8.0}\n"
        "  - {\"cmd\":\"spawn_entity\",\"name\":\"Lantern_1\",\"meshName\":\"StoneLantern\",\"materialName\":\"CarvedLimestone\",\"position\":[0,0,-4],\"rotationDeg\":[0,0,0],\"scale\":[1,1,1],\"light\":{\"type\":\"Point\",\"color\":[1,0.75,0.4],\"intensity\":18,\"range\":12},\"rigidBody\":{\"type\":\"Dynamic\",\"mass\":5},\"collider\":{\"type\":\"Box\",\"halfExtents\":[0.5,0.5,0.5]}}\n"
        "  - {\"cmd\":\"modify_entity\",\"entity\":\"Name\",\"position\":[x,y,z],\"rotationDeg\":[rx,ry,rz],\"scale\":[sx,sy,sz],\"materialName\":\"...\"}\n"
        "  - {\"cmd\":\"duplicate_entity\",\"entity\":\"Name\",\"newName\":\"Name_Copy\",\"offset\":[2,0,0]}\n"
        "  - {\"cmd\":\"delete_entity\",\"entity\":\"Name\"}\n"
        "  - {\"cmd\":\"focus_entity\",\"entity\":\"Name\",\"distance\":8}\n"
        "  - {\"cmd\":\"set_camera\",\"pos\":[x,y,z],\"lookAt\":[tx,ty,tz]}\n"
        "  - {\"cmd\":\"load_valley\"} | {\"cmd\":\"load_demo\"} | {\"cmd\":\"load_voxel\"} | {\"cmd\":\"new_blank\"}\n"
        "  - {\"cmd\":\"play\"} | {\"cmd\":\"stop\"} | {\"cmd\":\"undo\"} | {\"cmd\":\"redo\"}\n"
        "  - {\"cmd\":\"create_script\",\"name\":\"spin_prop.luau\",\"entity\":\"OptionalTarget\",\"content\":\"function onUpdate(id, dt)\\n...\\nend\"}\n"
        "  - {\"cmd\":\"debug_add_breakpoint\",\"script\":\"assets/scripts/foo.luau\",\"line\":10}\n"
        "  - {\"cmd\":\"debug_pause\"} | {\"cmd\":\"debug_continue\"} | {\"cmd\":\"debug_step\",\"mode\":\"into|over|out\"}\n"
        "Check `availableMeshes` and `availableMaterials` in LIVE_EDITOR_CONTEXT (or define new materials via `create_material`).\n"
        "Luau API (`engine.*`): getEntityPos/setEntityPos, getEntityRot/setEntityRot, getEntityScale/setEntityScale, setLightIntensity/setLightColor, getTime, getDeltaTime, getTimeOfDay/setTimeOfDay, isKeyDown/wasKeyPressed, isMouseDown/wasMousePressed, raycast, spawnEntity, spawnBlock, destroyEntity, applyImpulse, setVelocity, cameraShake, drawHudRect/drawHudText, playSound, playAnimation, after, getTerrainHeight, findEntity, log.\n"
        "Never invent commands outside this list.";
}

std::string EditorAssistant::buildContextSummary(
    const Registry& registry,
    const AssetLibrary& assets,
    const RenderSettings& settings,
    const EditorState& editor) {
    json ctx;
    ctx["mode"] = editor.isPlaying ? (editor.isPaused ? "play_paused" : "playing") : "editing";
    ctx["activeScene"] = editor.activeScenePath;
    ctx["entityCount"] = registry.entityCount();
    ctx["voxelWorldActive"] = editor.voxelWorldActive;

    const glm::vec3 camFwd = cameraForwardVec(editor.editorCamYaw, editor.editorCamPitch);
    const glm::vec3 spawnPoint = editor.editorCamPos + camFwd * 6.0f;
    ctx["editorCamera"] = {
        {"pos", {editor.editorCamPos.x, editor.editorCamPos.y, editor.editorCamPos.z}},
        {"yawDeg", glm::degrees(editor.editorCamYaw)},
        {"pitchDeg", glm::degrees(editor.editorCamPitch)},
        {"forward", {camFwd.x, camFwd.y, camFwd.z}},
        {"inFrontOfCamera", {spawnPoint.x, spawnPoint.y, spawnPoint.z}},
    };

    if (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
        json sel;
        sel["id"] = editor.selectedEntity;
        sel["name"] = registry.getName(editor.selectedEntity);
        if (const auto* tf = registry.tryGet<TransformComponent>(editor.selectedEntity)) {
            sel["transform"] = {
                {"position", {tf->position.x, tf->position.y, tf->position.z}},
                {"rotationDeg", {tf->eulerDegrees().x, tf->eulerDegrees().y, tf->eulerDegrees().z}},
                {"scale", {tf->scale.x, tf->scale.y, tf->scale.z}},
            };
        }
        if (const auto* mr = registry.tryGet<MeshRendererComponent>(editor.selectedEntity)) {
            sel["meshRenderer"] = {
                {"meshName", mr->meshName},
                {"materialName", mr->materialName},
                {"visible", mr->visible},
                {"castShadows", mr->castShadows},
            };
        }
        if (const auto* lc = registry.tryGet<LightComponent>(editor.selectedEntity)) {
            sel["light"] = {
                {"type", lc->type == LightType::Directional ? "Directional" : (lc->type == LightType::Spot ? "Spot" : "Point")},
                {"color", {lc->color.x, lc->color.y, lc->color.z}},
                {"intensity", lc->intensity},
                {"range", lc->range},
            };
        }
        if (const auto* rb = registry.tryGet<RigidBodyComponent>(editor.selectedEntity)) {
            sel["rigidBody"] = {
                {"type", rb->type == RigidBodyType::Dynamic ? "Dynamic" : (rb->type == RigidBodyType::Kinematic ? "Kinematic" : "Static")},
                {"mass", rb->mass},
                {"friction", rb->friction},
                {"restitution", rb->restitution},
            };
        }
        if (const auto* col = registry.tryGet<ColliderComponent>(editor.selectedEntity)) {
            sel["collider"] = {
                {"type", static_cast<int>(col->type)},
                {"halfExtents", {col->halfExtents.x, col->halfExtents.y, col->halfExtents.z}},
                {"radius", col->radius},
                {"height", col->height},
            };
        }
        if (const auto* sc = registry.tryGet<ScriptComponent>(editor.selectedEntity)) {
            sel["script"] = sc->scriptPath;
            if (!sc->lastError.empty()) sel["scriptError"] = sc->lastError;
            const std::string src = readFileLimited(sc->scriptPath, 2500);
            if (!src.empty()) sel["scriptSource"] = src;
        }
        ctx["selected"] = sel;
    }

    ctx["renderSettings"] = {
        {"timeOfDay", settings.timeOfDay},
        {"sunIntensity", settings.sunIntensity},
        {"fogDensity", settings.fogDensity},
        {"bloomIntensity", settings.bloomIntensity},
        {"exposureBias", settings.exposureBias},
        {"rayTracingEnabled", settings.rayTracingEnabled},
        {"rtShadows", settings.rtShadows},
        {"rtReflections", settings.rtReflections},
        {"rtGi", settings.rtGi},
        {"qualityPreset", settings.qualityPreset},
    };

    json meshNames = json::array();
    for (size_t i = 0; i < std::min<size_t>(assets.meshes.size(), 64); ++i) {
        meshNames.push_back(assets.meshes[i].name);
    }
    ctx["availableMeshes"] = meshNames;

    json matNames = json::array();
    for (size_t i = 0; i < std::min<size_t>(assets.materials.size(), 64); ++i) {
        matNames.push_back(assets.materials[i].name);
    }
    ctx["availableMaterials"] = matNames;

    json names = json::array();
    size_t count = 0;
    registry.each<TransformComponent>([&](EntityId id, const TransformComponent&) {
        if (count++ < 32) names.push_back(registry.getName(id));
    });
    ctx["entitiesSample"] = names;

    const auto& dbg = editor.scriptDebugger;
    if (dbg.paused || !dbg.errors.empty()) {
        json d;
        d["paused"] = dbg.paused;
        d["pausedScript"] = dbg.pausedScript;
        d["pausedLine"] = dbg.pausedLine;
        json errs = json::array();
        for (size_t i = 0; i < std::min<size_t>(dbg.errors.size(), 5); ++i) {
            errs.push_back(dbg.errors[i].script + ":" + std::to_string(dbg.errors[i].line) + " " + dbg.errors[i].message);
        }
        d["errors"] = errs;
        std::string snippetScript;
        int snippetLine = 1;
        if (dbg.paused && !dbg.pausedScript.empty() && dbg.pausedLine > 0) {
            snippetScript = dbg.pausedScript;
            snippetLine = dbg.pausedLine;
        } else if (!dbg.errors.empty()) {
            snippetScript = dbg.errors.back().script;
            snippetLine = std::max(1, dbg.errors.back().line);
        }
        if (!snippetScript.empty()) {
            const std::string window = readNumberedLineWindow(snippetScript, snippetLine, 12);
            if (!window.empty()) d["sourceWindow"] = window;
        }
        ctx["debugger"] = d;
    }

    const auto allLogs = Log::snapshot();
    json recentErrs = json::array();
    for (auto it = allLogs.rbegin(); it != allLogs.rend() && recentErrs.size() < 6; ++it) {
        if (it->level == LogLevel::Error || it->level == LogLevel::Warn) {
            recentErrs.push_back(std::string(it->level == LogLevel::Error ? "[ERR] " : "[WARN] ") +
                                 "[" + it->category + "] " + it->message);
        }
    }
    if (!recentErrs.empty()) {
        std::reverse(recentErrs.begin(), recentErrs.end());
        ctx["recentConsoleErrors"] = recentErrs;
    }
    return ctx.dump(2);
}

AssistantMessage EditorAssistant::buildOfflineReply(
    const std::string& prompt,
    const Registry& registry,
    const RenderSettings& settings,
    const EditorState& editor) {
    AssistantMessage msg;
    msg.isUser = false;
    msg.providerLabel = "Offline";
    msg.modelLabel = "offline-recipes";
    const std::string low = toLowerCopy(prompt);

    const glm::vec3 camFwd = cameraForwardVec(editor.editorCamYaw, editor.editorCamPitch);
    const glm::vec3 flatFwd = glm::length(glm::vec2(camFwd.x, camFwd.z)) > 1e-3f
        ? glm::normalize(glm::vec3(camFwd.x, 0.0f, camFwd.z))
        : glm::vec3(0.0f, 0.0f, -1.0f);
    const glm::vec3 flatRight = glm::normalize(glm::cross(flatFwd, glm::vec3(0.0f, 1.0f, 0.0f)));
    const glm::vec3 frontBase = editor.editorCamPos + flatFwd * 7.0f;
    const float baseY = std::max(0.0f, frontBase.y - 1.5f);

    if (low.find("sunset") != std::string::npos || low.find("golden") != std::string::npos) {
        msg.text = "Offline Recipe: Golden-hour sunset preset with richer volumetric haze and warm exposure.";
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"timeOfDay","value":17.55})", "set_setting: timeOfDay = 17.55"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"sunIntensity","value":11.8})", "set_setting: sunIntensity = 11.8"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"fogDensity","value":0.0024})", "set_setting: fogDensity = 0.0024"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"bloomIntensity","value":0.16})", "set_setting: bloomIntensity = 0.16"});
        return msg;
    }
    if (low.find("neon") != std::string::npos || low.find("night") != std::string::npos || low.find("twilight") != std::string::npos) {
        msg.text = "Offline Recipe: Blue-hour twilight with custom AI_NeonCyan & AI_NeonMagenta emissive pylons and colored point lights.";
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"timeOfDay","value":20.8})", "set_setting: timeOfDay = 20.8"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"bloomIntensity","value":0.24})", "set_setting: bloomIntensity = 0.24"});
        msg.proposals.push_back({R"({"cmd":"create_material","name":"AI_NeonCyan","baseColor":[0.08,0.85,1.0,1.0],"roughness":0.18,"metallic":0.1,"emissiveColor":[0.1,0.95,1.0],"emissiveIntensity":9.0})", "create_material: 'AI_NeonCyan' (emissive 9.0)"});
        msg.proposals.push_back({R"({"cmd":"create_material","name":"AI_NeonMagenta","baseColor":[1.0,0.12,0.68,1.0],"roughness":0.18,"metallic":0.1,"emissiveColor":[1.0,0.15,0.72],"emissiveIntensity":9.0})", "create_material: 'AI_NeonMagenta' (emissive 9.0)"});
        const glm::vec3 pL = frontBase - flatRight * 3.0f;
        const glm::vec3 pR = frontBase + flatRight * 3.0f;
        json pylonL{{"cmd", "spawn_entity"}, {"name", "AI_NeonPylon_L"}, {"meshName", "FlutedColumn"}, {"materialName", "AI_NeonCyan"},
                    {"position", {pL.x, baseY, pL.z}}, {"scale", {0.45f, 1.35f, 0.45f}},
                    {"light", {{"type", "Point"}, {"color", {0.1f, 0.9f, 1.0f}}, {"intensity", 24.0f}, {"range", 14.0f}}}};
        json pylonR{{"cmd", "spawn_entity"}, {"name", "AI_NeonPylon_R"}, {"meshName", "FlutedColumn"}, {"materialName", "AI_NeonMagenta"},
                    {"position", {pR.x, baseY, pR.z}}, {"scale", {0.45f, 1.35f, 0.45f}},
                    {"light", {{"type", "Point"}, {"color", {1.0f, 0.2f, 0.72f}}, {"intensity", 24.0f}, {"range", 14.0f}}}};
        msg.proposals.push_back({pylonL.dump(), summarizeActionJson(pylonL.dump())});
        msg.proposals.push_back({pylonR.dump(), summarizeActionJson(pylonR.dump())});
        return msg;
    }
    if (low.find("shrine") != std::string::npos || low.find("altar") != std::string::npos || low.find("sanctuary") != std::string::npos) {
        msg.text = "Offline Recipe: Build a glowing Solar Shrine 7m in front of the editor camera and focus on it.";
        msg.proposals.push_back({R"({"cmd":"create_material","name":"AI_SolarGold","baseColor":[1.0,0.78,0.28,1.0],"roughness":0.16,"metallic":0.85,"emissiveColor":[1.0,0.68,0.18],"emissiveIntensity":6.5})", "create_material: 'AI_SolarGold' (emissive 6.5)"});
        json ped{{"cmd", "spawn_entity"}, {"name", "AI_Shrine_Pedestal"}, {"meshName", "AltarPedestal"}, {"materialName", "CarvedMarble"},
                 {"position", {frontBase.x, baseY, frontBase.z}}};
        json core{{"cmd", "spawn_entity"}, {"name", "AI_Shrine_Core"}, {"meshName", "SunRelicCore"}, {"materialName", "AI_SolarGold"},
                  {"position", {frontBase.x, baseY + 1.8f, frontBase.z}}, {"scale", {0.75f, 0.75f, 0.75f}},
                  {"light", {{"type", "Point"}, {"color", {1.0f, 0.76f, 0.35f}}, {"intensity", 32.0f}, {"range", 18.0f}}}};
        json ring{{"cmd", "spawn_entity"}, {"name", "AI_Shrine_Ring"}, {"meshName", "AstrolabeRing"}, {"materialName", "GildedBronze"},
                  {"position", {frontBase.x, baseY + 1.8f, frontBase.z}}, {"scale", {0.9f, 0.9f, 0.9f}}};
        const glm::vec3 cL = frontBase - flatRight * 2.6f;
        const glm::vec3 cR = frontBase + flatRight * 2.6f;
        json colL{{"cmd", "spawn_entity"}, {"name", "AI_Shrine_ColL"}, {"meshName", "FlutedColumn"}, {"materialName", "CarvedLimestone"},
                  {"position", {cL.x, baseY, cL.z}}};
        json colR{{"cmd", "spawn_entity"}, {"name", "AI_Shrine_ColR"}, {"meshName", "FlutedColumn"}, {"materialName", "CarvedLimestone"},
                  {"position", {cR.x, baseY, cR.z}}};
        json foc{{"cmd", "focus_entity"}, {"entity", "AI_Shrine_Core"}, {"distance", 8.5f}};
        msg.proposals.push_back({ped.dump(), summarizeActionJson(ped.dump())});
        msg.proposals.push_back({core.dump(), summarizeActionJson(core.dump())});
        msg.proposals.push_back({ring.dump(), summarizeActionJson(ring.dump())});
        msg.proposals.push_back({colL.dump(), summarizeActionJson(colL.dump())});
        msg.proposals.push_back({colR.dump(), summarizeActionJson(colR.dump())});
        msg.proposals.push_back({foc.dump(), summarizeActionJson(foc.dump())});
        return msg;
    }
    if (low.find("tower") != std::string::npos || low.find("physics") != std::string::npos || low.find("crate") != std::string::npos) {
        msg.text = "Offline Recipe: Spawn a 4-high dynamic physics WoodenCrate tower in front of the camera (press F5 & LMB to smash it!).";
        for (int i = 0; i < 4; ++i) {
            const float y = baseY + 0.55f + static_cast<float>(i) * 1.04f;
            json crate{{"cmd", "spawn_entity"}, {"name", "AI_PhysicsCrate_" + std::to_string(i + 1)},
                       {"meshName", "WoodenCrate"}, {"materialName", "CedarWood"},
                       {"position", {frontBase.x, y, frontBase.z}},
                       {"rigidBody", {{"type", "Dynamic"}, {"mass", 8.0f}, {"friction", 0.6f}, {"restitution", 0.15f}}},
                       {"collider", {{"type", "Box"}, {"halfExtents", {0.5f, 0.5f, 0.5f}}}}};
            msg.proposals.push_back({crate.dump(), summarizeActionJson(crate.dump())});
        }
        return msg;
    }
    if (low.find("lantern") != std::string::npos) {
        msg.text = "Offline Recipe: Spawn 4 warm-lit stone lanterns flanking the walkway.";
        const float pts[4][2] = {{-4.0f, -4.0f}, {4.0f, -4.0f}, {-4.0f, -8.5f}, {4.0f, -8.5f}};
        const char* names[4] = {"AI_Lantern_W1", "AI_Lantern_E1", "AI_Lantern_W2", "AI_Lantern_E2"};
        for (int i = 0; i < 4; ++i) {
            json l{{"cmd", "spawn_entity"}, {"name", names[i]}, {"meshName", "StoneLantern"}, {"materialName", "CarvedLimestone"},
                   {"position", {pts[i][0], 0.0f, pts[i][1]}},
                   {"light", {{"type", "Point"}, {"color", {1.0f, 0.78f, 0.42f}}, {"intensity", 16.0f}, {"range", 10.0f}}}};
            msg.proposals.push_back({l.dump(), summarizeActionJson(l.dump())});
        }
        return msg;
    }
    if (low.find("valley") != std::string::npos) {
        msg.text = "Offline Recipe: Load the open-world Sunlit Valley showcase scene.";
        msg.proposals.push_back({R"({"cmd":"load_valley"})", "load_valley"});
        return msg;
    }
    if (low.find("temple") != std::string::npos || low.find("demo") != std::string::npos) {
        msg.text = "Offline Recipe: Load the Temple Courtyard RT showcase.";
        msg.proposals.push_back({R"({"cmd":"load_demo"})", "load_demo"});
        return msg;
    }
    if (low.find("spin") != std::string::npos || low.find("script") != std::string::npos) {
        json act{
            {"cmd", "create_script"},
            {"name", "ai_spin.luau"},
            {"content", "-- Generated by Helios AI Assistant\nfunction onUpdate(id, dt)\n    local rx, ry, rz = engine.getEntityRot(id)\n    engine.setEntityRot(id, rx, ry + dt * 1.4, rz)\nend\n"}
        };
        msg.text = "Offline Recipe: Create a clean hot-reloading spin Luau script and attach it to the currently selected entity.";
        msg.proposals.push_back({act.dump(), "create_script: assets/scripts/ai_spin.luau"});
        return msg;
    }
    if (low.find("error") != std::string::npos || low.find("fix") != std::string::npos || low.find("debug") != std::string::npos) {
        std::ostringstream oss;
        bool found = false;
        if (!editor.scriptDebugger.errors.empty()) {
            const auto& e = editor.scriptDebugger.errors.back();
            oss << "Latest Script Debugger error:\n"
                << e.script << ":" << e.line << " (" << e.function << ")\n"
                << e.message << "\n";
            found = true;
        }
        const auto logs = Log::snapshot();
        size_t errLogs = 0;
        for (auto it = logs.rbegin(); it != logs.rend() && errLogs < 4; ++it) {
            if (it->level == LogLevel::Error || it->level == LogLevel::Warn) {
                if (!found) oss << "Recent Console issues:\n";
                oss << (it->level == LogLevel::Error ? "  [ERR] " : "  [WARN] ")
                    << "[" << it->category << "] " << it->message << "\n";
                found = true;
                ++errLogs;
            }
        }
        if (found) {
            oss << "\nTip: Switch to Debugger mode with an NVIDIA NIM or Hugging Face key for automatic patched Luau output.";
            msg.text = oss.str();
        } else {
            msg.text = "No Script Debugger errors or Console errors/warnings right now. Everything looks clean!";
        }
        return msg;
    }
    if (low.find("focus") != std::string::npos || low.find("select") != std::string::npos || low.find("explain") != std::string::npos) {
        if (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
            const std::string ename = registry.getName(editor.selectedEntity);
            std::ostringstream ss;
            ss << "Selected Entity #" << editor.selectedEntity << " '" << ename << "':\n";
            if (const auto* tf = registry.tryGet<TransformComponent>(editor.selectedEntity)) {
                ss << "  Pos: (" << jsonFloat3Str(tf->position.x) << ", " << jsonFloat3Str(tf->position.y) << ", " << jsonFloat3Str(tf->position.z) << ")\n";
            }
            if (const auto* mr = registry.tryGet<MeshRendererComponent>(editor.selectedEntity)) {
                ss << "  Mesh: " << mr->meshName << " | Mat: " << mr->materialName << "\n";
            }
            if (const auto* sc = registry.tryGet<ScriptComponent>(editor.selectedEntity)) {
                ss << "  Script: " << sc->scriptPath << (sc->lastError.empty() ? " (OK)" : " (ERR: " + sc->lastError + ")") << "\n";
            }
            msg.text = ss.str();
            json foc{{"cmd", "focus_entity"}, {"entity", ename}};
            msg.proposals.push_back({foc.dump(), summarizeActionJson(foc.dump())});
            return msg;
        }
        msg.text = "Nothing selected. Pick an entity first, or try: 'sunset', 'neon night', 'build shrine', 'physics tower', 'lantern row', or 'spin script'.";
        return msg;
    }

    std::ostringstream summary;
    summary << "Scene summary: " << registry.entityCount() << " entities | ToD " << jsonFloat3Str(settings.timeOfDay)
            << " | RT " << (settings.rayTracingEnabled ? "ON" : "OFF") << ".\n"
            << "Offline recipes: 'sunset', 'neon night', 'build shrine', 'physics tower', 'lantern row', 'spin script', 'explain selection', 'fix error', 'load valley', 'load temple'.\n"
            << "Connect NVIDIA NIM or Hugging Face above for streaming Kimi K3.1 Pro, Mistral Large 4, Nemotron 3 Ultra & DeepSeek V4!";
    msg.text = summary.str();
    return msg;
}

bool EditorAssistant::postChatCompletionsStreamingHttps(
    const std::string& url,
    const std::string& bearerToken,
    const std::string& bodyJson,
    bool expectSse,
    const StreamCallback& onDelta,
    std::string& outFullContent,
    std::string& outFullReasoning,
    std::string& outError,
    const std::atomic<bool>& cancelFlag) {
#ifdef _WIN32
    const std::wstring wUrl = utf8ToWide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
        outError = "Invalid API endpoint URL";
        return false;
    }

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    const bool isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    const INTERNET_PORT port = uc.nPort ? uc.nPort : (isHttps ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT);

    HINTERNET hSession = WinHttpOpen(L"HeliosEngine-Assistant/2.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        outError = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(hSession, 15000, 15000, 120000, 120000);

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        outError = "WinHttpConnect failed";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, isHttps ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        outError = "WinHttpOpenRequest failed";
        return false;
    }

    const std::string acceptHdr = expectSse ? "Accept: text/event-stream, application/json\r\n" : "Accept: application/json\r\n";
    const std::wstring headers = utf8ToWide(
        "Content-Type: application/json\r\nAuthorization: Bearer " + bearerToken + "\r\n" + acceptHdr);
    WinHttpAddRequestHeaders(hRequest, headers.c_str(), static_cast<DWORD>(headers.size()), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    BOOL sent = WinHttpSendRequest(
        hRequest,
        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        const_cast<char*>(bodyJson.data()),
        static_cast<DWORD>(bodyJson.size()),
        static_cast<DWORD>(bodyJson.size()),
        0);
    if (!sent || !WinHttpReceiveResponse(hRequest, nullptr)) {
        const DWORD errCode = GetLastError();
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        outError = "HTTP request failed (WinHTTP error " + std::to_string(errCode) + ")";
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

    outFullContent.clear();
    outFullReasoning.clear();
    std::string rawAccum;
    std::string lineBuf;
    bool detectedSse = false;
    bool sawDone = false;

    auto processSseLine = [&](const std::string& rawLine) {
        std::string line = rawLine;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("data:", 0) != 0) return;
        detectedSse = true;
        std::string payload = trimCopy(line.substr(5));
        if (payload.empty()) return;
        if (payload == "[DONE]") {
            sawDone = true;
            return;
        }
        try {
            const json chunk = json::parse(payload);
            if (!chunk.contains("choices") || !chunk["choices"].is_array() || chunk["choices"].empty()) return;
            const auto& c0 = chunk["choices"][0];
            if (!c0.contains("delta") || !c0["delta"].is_object()) return;
            const auto& delta = c0["delta"];
            std::string cd, rd;
            if (delta.contains("content") && delta["content"].is_string()) {
                cd = delta["content"].get<std::string>();
                outFullContent += cd;
            }
            if (delta.contains("reasoning_content") && delta["reasoning_content"].is_string()) {
                rd = delta["reasoning_content"].get<std::string>();
                outFullReasoning += rd;
            }
            if ((!cd.empty() || !rd.empty()) && onDelta) {
                onDelta(cd, rd);
            }
        } catch (...) {
        }
    };

    DWORD avail = 0;
    while (!cancelFlag.load() && !sawDone && WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), avail, &readBytes)) break;
        chunk.resize(readBytes);
        if (statusCode < 200 || statusCode >= 300) {
            rawAccum += chunk;
            if (rawAccum.size() > 4096) break;
            continue;
        }
        if (expectSse && !rawAccum.empty() && rawAccum[0] == '{') {
            rawAccum += chunk;
            if (rawAccum.size() > 4 * 1024 * 1024) break;
            continue;
        }
        if (expectSse) {
            lineBuf += chunk;
            if (rawAccum.size() < 4096) rawAccum += chunk;
            size_t nl = 0;
            while ((nl = lineBuf.find('\n')) != std::string::npos) {
                processSseLine(lineBuf.substr(0, nl));
                lineBuf.erase(0, nl + 1);
            }
        } else {
            rawAccum += chunk;
            if (rawAccum.size() > 4 * 1024 * 1024) break;
        }
    }

    if (expectSse && !lineBuf.empty() && !cancelFlag.load() && !sawDone && statusCode >= 200 && statusCode < 300) {
        processSseLine(lineBuf);
        lineBuf.clear();
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (cancelFlag.load()) {
        if (detectedSse && !outFullContent.empty()) {
            outFullContent += "\n\n[Stopped]";
            return true;
        }
        outError = "Request cancelled";
        return false;
    }
    if (statusCode < 200 || statusCode >= 300) {
        std::string snippet = rawAccum.substr(0, std::min<size_t>(rawAccum.size(), 300));
        outError = "HTTP " + std::to_string(statusCode) + (snippet.empty() ? "" : (": " + snippet));
        return false;
    }

    if (detectedSse) {
        return true;
    }

    // Fallback: parse standard non-streaming OpenAI chat completion JSON
    try {
        const json r = json::parse(rawAccum);
        if (r.contains("choices") && r["choices"].is_array() && !r["choices"].empty()) {
            const auto& m = r["choices"][0]["message"];
            if (m.contains("content") && m["content"].is_string()) {
                outFullContent = m["content"].get<std::string>();
            }
            if (m.contains("reasoning_content") && m["reasoning_content"].is_string()) {
                outFullReasoning = m["reasoning_content"].get<std::string>();
            }
        }
        return true;
    } catch (const std::exception& ex) {
        outError = std::string("JSON parse error: ") + ex.what();
        return false;
    }
#else
    (void)url; (void)bearerToken; (void)bodyJson; (void)expectSse; (void)onDelta;
    (void)outFullContent; (void)outFullReasoning; (void)cancelFlag;
    outError = "Built-in HTTP client is currently Windows-only; use Offline Recipes on this platform.";
    return false;
#endif
}

bool EditorAssistant::httpGetJsonHttps(
    const std::string& url,
    const std::string& bearerToken,
    std::string& outResponseBody,
    std::string& outError,
    const std::atomic<bool>& cancelFlag) {
#ifdef _WIN32
    const std::wstring wUrl = utf8ToWide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
        outError = "Invalid catalog URL";
        return false;
    }

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    const bool isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    const INTERNET_PORT port = uc.nPort ? uc.nPort : (isHttps ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT);

    HINTERNET hSession = WinHttpOpen(L"HeliosEngine-Assistant/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        outError = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 30000);

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        outError = "WinHttpConnect failed";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, isHttps ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        outError = "WinHttpOpenRequest failed";
        return false;
    }

    std::string headerStr = "Accept: application/json\r\n";
    if (!bearerToken.empty()) {
        headerStr += "Authorization: Bearer " + bearerToken + "\r\n";
    }
    const std::wstring headers = utf8ToWide(headerStr);
    WinHttpAddRequestHeaders(hRequest, headers.c_str(), static_cast<DWORD>(headers.size()), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    BOOL sent = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!sent || !WinHttpReceiveResponse(hRequest, nullptr)) {
        const DWORD errCode = GetLastError();
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        outError = "HTTP GET failed (WinHTTP error " + std::to_string(errCode) + ")";
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

    outResponseBody.clear();
    DWORD avail = 0;
    while (!cancelFlag.load() && WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), avail, &readBytes)) break;
        chunk.resize(readBytes);
        outResponseBody += chunk;
        if (outResponseBody.size() > 4 * 1024 * 1024) break;
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (cancelFlag.load()) {
        outError = "Request cancelled";
        return false;
    }
    if (statusCode < 200 || statusCode >= 300) {
        std::string snippet = outResponseBody.substr(0, std::min<size_t>(outResponseBody.size(), 240));
        outError = "HTTP " + std::to_string(statusCode) + (snippet.empty() ? "" : (": " + snippet));
        return false;
    }
    return true;
#else
    (void)url; (void)bearerToken; (void)outResponseBody; (void)cancelFlag;
    outError = "Live model fetch is currently Windows-only.";
    return false;
#endif
}

void EditorAssistant::fetchLiveModels() {
    if (provider == AssistantProviderKind::OfflineRecipes || fetchingModels_.load()) return;

    const AssistantProviderKind targetProvider = provider;
    const std::string provLabel = activeProviderLabel();
    const std::string endpoint = (targetProvider == AssistantProviderKind::NvidiaNim) ? kNimModelsEndpoint : kHfModelsEndpoint;
    const std::string key = trimCopy(targetProvider == AssistantProviderKind::NvidiaNim ? nimKeyBuf_.data() : hfKeyBuf_.data());

    joinModelWorker();
    cancelRequested_.store(false);
    fetchingModels_.store(true);
    liveModelsStatus = "Fetching live " + provLabel + " catalog...";

    modelWorker_ = std::thread([this, targetProvider, provLabel, endpoint, key]() {
        PendingModelsResult res;
        res.provider = targetProvider;
        std::string respBody;
        std::string err;
        if (!httpGetJsonHttps(endpoint, key, respBody, err, cancelRequested_)) {
            res.ok = false;
            res.status = "Catalog fetch failed: " + redactKey(err, key);
        } else {
            try {
                const json r = json::parse(respBody);
                if (r.contains("data") && r["data"].is_array()) {
                    for (const auto& item : r["data"]) {
                        if (item.is_object() && item.contains("id") && item["id"].is_string()) {
                            const std::string id = trimCopy(item["id"].get<std::string>());
                            if (!id.empty()) res.models.push_back(id);
                        }
                    }
                }
                std::sort(res.models.begin(), res.models.end(), [](const std::string& a, const std::string& b) {
                    return toLowerCopy(a) < toLowerCopy(b);
                });
                res.models.erase(std::unique(res.models.begin(), res.models.end()), res.models.end());
                res.ok = !res.models.empty();
                if (res.ok) {
                    res.status = "Loaded " + std::to_string(res.models.size()) + " live " + provLabel + " models";
                } else {
                    res.status = "Catalog returned 0 models for " + provLabel;
                }
            } catch (const std::exception& ex) {
                res.ok = false;
                res.status = "Catalog parse error: " + redactKey(ex.what(), key);
            }
        }
        res.ready = true;
        {
            std::lock_guard<std::mutex> lock(modelResultMutex_);
            pendingModels_ = std::move(res);
        }
        fetchingModels_.store(false);
    });
}

void EditorAssistant::testConnection() {
    if (provider == AssistantProviderKind::OfflineRecipes || fetchingModels_.load()) return;
    testingConnection_ = true;
    testStartTime_ = std::chrono::steady_clock::now();
    connectionStatus = "Testing " + activeProviderLabel() + "...";
    fetchLiveModels();
}

void EditorAssistant::retryLastPrompt(
    const Registry& registry,
    const AssetLibrary& assets,
    const RenderSettings& settings,
    const EditorState& editor) {
    if (lastUserPrompt.empty() || busy_.load()) return;
    sendPrompt(lastUserPrompt, registry, assets, settings, editor);
}

void EditorAssistant::sendPrompt(
    const std::string& rawPrompt,
    const Registry& registry,
    const AssetLibrary& assets,
    const RenderSettings& settings,
    const EditorState& editor) {
    const std::string prompt = trimCopy(rawPrompt);
    if (prompt.empty() || busy_.load()) return;
    lastUserPrompt = prompt;

    AssistantMessage userMsg;
    userMsg.isUser = true;
    userMsg.text = prompt;
    messages.push_back(std::move(userMsg));

    if (provider == AssistantProviderKind::OfflineRecipes) {
        AssistantMessage reply = buildOfflineReply(prompt, registry, settings, editor);
        messages.push_back(std::move(reply));
        return;
    }

    const std::string key = trimCopy(provider == AssistantProviderKind::NvidiaNim ? nimKeyBuf_.data() : hfKeyBuf_.data());
    if (key.empty()) {
        settingsExpanded = true;
        AssistantMessage reply = buildOfflineReply(prompt, registry, settings, editor);
        reply.text = "No " + activeProviderLabel() + " API key set yet (showing Offline Recipe fallback). Paste your key in 'API Keys & Model' above!\n\n" + reply.text;
        messages.push_back(std::move(reply));
        return;
    }

    const std::string provLabel = activeProviderLabel();
    const std::string modelId = activeModelId();
    const std::string endpoint = (provider == AssistantProviderKind::NvidiaNim) ? kNimEndpoint : kHfEndpoint;
    const std::string sysPrompt = buildSystemPrompt(mode);
    const std::string ctxJson = buildContextSummary(registry, assets, settings, editor);

    double temp = 0.45;
    if (mode == AssistantMode::LuauCoder) temp = 0.20;
    else if (mode == AssistantMode::LookDev) temp = 0.40;
    else if (mode == AssistantMode::Debugger) temp = 0.15;

    json chatMsgs = json::array();
    chatMsgs.push_back({{"role", "system"}, {"content", sysPrompt}});
    // Include compact recent history (last 6 messages)
    const size_t histStart = messages.size() > 7 ? messages.size() - 7 : 0;
    for (size_t i = histStart; i + 1 < messages.size(); ++i) {
        if (!messages[i].isError && !messages[i].text.empty()) {
            chatMsgs.push_back({
                {"role", messages[i].isUser ? "user" : "assistant"},
                {"content", messages[i].text.substr(0, std::min<size_t>(messages[i].text.size(), 1800))}
            });
        }
    }
    chatMsgs.push_back({{"role", "user"}, {"content", "LIVE_EDITOR_CONTEXT:\n" + ctxJson + "\n\nUSER_REQUEST:\n" + prompt}});

    const bool doStream = streamTokens;
    json payload{
        {"model", modelId},
        {"messages", std::move(chatMsgs)},
        {"temperature", temp},
        {"max_tokens", 2048},
        {"stream", doStream}
    };
    const std::string bodyStr = payload.dump();

    // Insert placeholder message so live SSE tokens render in place
    AssistantMessage placeholder;
    placeholder.isUser = false;
    placeholder.providerLabel = provLabel;
    placeholder.modelLabel = modelId;
    placeholder.text = doStream ? "" : "Waiting for response...";
    messages.push_back(std::move(placeholder));
    streamMsgIdx_ = messages.size() - 1;
    streamActive_ = true;
    {
        std::lock_guard<std::mutex> lock(streamMutex_);
        streamLiveContent_.clear();
        streamLiveReasoning_.clear();
    }

    joinWorker();
    cancelRequested_.store(false);
    requestStartTime_ = std::chrono::steady_clock::now();
    busy_.store(true);

    worker_ = std::thread([this, endpoint, key, bodyStr, provLabel, modelId, doStream]() {
        PendingResult res;
        res.providerLabel = provLabel;
        res.modelLabel = modelId;

        std::string fullContent;
        std::string fullReasoning;
        std::string err;

        auto onDelta = [this](const std::string& cd, const std::string& rd) {
            std::lock_guard<std::mutex> lock(streamMutex_);
            if (!cd.empty()) streamLiveContent_ += cd;
            if (!rd.empty()) streamLiveReasoning_ += rd;
        };

        if (!postChatCompletionsStreamingHttps(
                endpoint, key, bodyStr, doStream, onDelta,
                fullContent, fullReasoning, err, cancelRequested_)) {
            res.ok = false;
            res.errorMsg = redactKey(err, key);
        } else if (fullContent.empty()) {
            res.ok = false;
            res.errorMsg = "Empty response from " + provLabel + " (" + modelId + ")";
        } else {
            std::string extraReason;
            parseAssistantContent(fullContent, res.text, extraReason, res.proposals);
            res.reasoning = !extraReason.empty() ? extraReason : fullReasoning;
            res.ok = true;
        }
        res.ready = true;
        {
            std::lock_guard<std::mutex> lock(resultMutex_);
            pendingResult_ = std::move(res);
        }
        busy_.store(false);
    });
}

} // namespace helios

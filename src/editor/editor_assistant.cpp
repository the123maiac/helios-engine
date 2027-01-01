#include "editor/editor_assistant.hpp"

#include "core/ecs.hpp"
#include "core/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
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
        editor.assistantPendingActionJsons.push_back(item.actionJson);
    }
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
        messages.push_back(std::move(reply));

        if (done.ok && autoApply && !messages.back().proposals.empty()) {
            applyProposal(messages.size() - 1, editor);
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
        if (modelsDone.ok) {
            if (modelsDone.provider == AssistantProviderKind::HuggingFace) {
                liveHfModels = std::move(modelsDone.models);
            } else {
                liveNimModels = std::move(modelsDone.models);
            }
        }
        liveModelsStatus = std::move(modelsDone.status);
    }
}

std::string EditorAssistant::summarizeActionJson(const std::string& actionJson) {
    try {
        const json j = json::parse(actionJson);
        const std::string cmd = j.value("cmd", "unknown");
        if (cmd == "set_setting") {
            return "set_setting: " + j.value("key", "?") + " = " + j["value"].dump();
        }
        if (cmd == "spawn_entity") {
            return "spawn_entity: '" + j.value("name", "Entity") + "' (" + j.value("mesh", "Cube") + " / " + j.value("material", "") + ")";
        }
        if (cmd == "modify_entity") {
            return "modify_entity: '" + j.value("entity", "?") + "'";
        }
        if (cmd == "delete_entity") {
            return "delete_entity: '" + j.value("entity", "?") + "'";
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

std::string EditorAssistant::buildSystemPrompt() {
    return
        "You are Helios AI, the built-in copilot inside Helios Engine (C++20, Vulkan 1.3 HW RT, Jolt Physics, Luau scripting).\n"
        "Give concise, practical answers. Whenever the user asks to modify the scene, lighting, camera, prefabs, scripts, or debugger, "
        "append a SINGLE fenced ```helios-actions block containing a JSON array of validated AgentBridge commands:\n"
        "  - {\"cmd\":\"set_setting\",\"key\":\"timeOfDay|sunIntensity|fogDensity|bloomIntensity|exposureBias|rayTracingEnabled|rtShadows|rtReflections|rtGi|qualityPreset\",\"value\":...}\n"
        "  - {\"cmd\":\"spawn_entity\",\"name\":\"Lantern_1\",\"mesh\":\"StoneLantern\",\"material\":\"CarvedLimestone\",\"position\":[0,0,-4],\"scale\":[1,1,1]}\n"
        "  - {\"cmd\":\"modify_entity\",\"entity\":\"Name\",\"position\":[x,y,z],\"rotationDeg\":[rx,ry,rz],\"scale\":[sx,sy,sz]}\n"
        "  - {\"cmd\":\"delete_entity\",\"entity\":\"Name\"}\n"
        "  - {\"cmd\":\"set_camera\",\"pos\":[x,y,z],\"yawDeg\":0,\"pitchDeg\":-10}\n"
        "  - {\"cmd\":\"load_valley\"} | {\"cmd\":\"load_demo\"} | {\"cmd\":\"load_voxel\"} | {\"cmd\":\"new_blank\"}\n"
        "  - {\"cmd\":\"play\"} | {\"cmd\":\"stop\"} | {\"cmd\":\"undo\"} | {\"cmd\":\"redo\"}\n"
        "  - {\"cmd\":\"create_script\",\"name\":\"spin_prop.luau\",\"entity\":\"OptionalTarget\",\"content\":\"function onUpdate(id, dt)\\n...\\nend\"}\n"
        "  - {\"cmd\":\"debug_add_breakpoint\",\"script\":\"assets/scripts/foo.luau\",\"line\":10}\n"
        "  - {\"cmd\":\"debug_pause\"} | {\"cmd\":\"debug_continue\"} | {\"cmd\":\"debug_step\",\"mode\":\"into|over|out\"}\n"
        "Built-in meshes: Cube, FlutedColumn, StoneLantern, BronzeBrazier, AltarPedestal, AstrolabeRing, SunRelicCore, StoneArchway, BalustradeWall, MarbleUrn, WoodenCrate, CarvedStoneBlock, LaunchSphere, SportsCarBody, SportsCarCabin, StuntRamp, WeaponRifle.\n"
        "Built-in materials: CarvedMarble, TravertineFlagstone, CarvedLimestone, MossyStone, AgedBronze, GildedBronze, CedarWood, PoolMosaic, TempleWater, LanternEmissive, SunCoreEmissive, GlowingCoals, CaliforniaAsphalt, GlassSkyscraper, CarPaintCrimson, CarPaintCyan, CarPaintGold, NeonCyanEmissive, NeonPinkEmissive, NeonAmberEmissive.\n"
        "Luau API (`engine.*`): getEntityPos/setEntityPos, getEntityRot/setEntityRot, getEntityScale/setEntityScale, setLightIntensity/setLightColor, getTime, getDeltaTime, getTimeOfDay/setTimeOfDay, isKeyDown/wasKeyPressed, isMouseDown/wasMousePressed, raycast, spawnEntity, spawnBlock, destroyEntity, applyImpulse, setVelocity, cameraShake, drawHudRect/drawHudText, playSound, playAnimation, after, getTerrainHeight, findEntity, log.\n"
        "Never invent commands outside this list.";
}

std::string EditorAssistant::buildContextSummary(
    const Registry& registry,
    const AssetLibrary& /*assets*/,
    const RenderSettings& settings,
    const EditorState& editor) {
    json ctx;
    ctx["mode"] = editor.isPlaying ? (editor.isPaused ? "play_paused" : "playing") : "editing";
    ctx["activeScene"] = editor.activeScenePath;
    ctx["entityCount"] = registry.entityCount();
    ctx["voxelWorldActive"] = editor.voxelWorldActive;

    if (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
        json sel;
        sel["id"] = editor.selectedEntity;
        sel["name"] = registry.getName(editor.selectedEntity);
        if (const auto* tf = registry.tryGet<TransformComponent>(editor.selectedEntity)) {
            sel["pos"] = {tf->position.x, tf->position.y, tf->position.z};
            const glm::vec3 deg = tf->eulerDegrees();
            sel["rotDeg"] = {deg.x, deg.y, deg.z};
            sel["scale"] = {tf->scale.x, tf->scale.y, tf->scale.z};
        }
        if (const auto* mr = registry.tryGet<MeshRendererComponent>(editor.selectedEntity)) {
            sel["mesh"] = mr->meshName;
            sel["material"] = mr->materialName;
        }
        if (const auto* sc = registry.tryGet<ScriptComponent>(editor.selectedEntity)) {
            sel["script"] = sc->scriptPath;
            if (!sc->lastError.empty()) sel["scriptError"] = sc->lastError;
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
        {"qualityPreset", settings.qualityPreset},
    };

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
        ctx["debugger"] = d;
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

    if (low.find("sunset") != std::string::npos || low.find("golden") != std::string::npos) {
        msg.text = "Offline Recipe: Golden-hour sunset preset with richer volumetric haze and warm exposure.";
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"timeOfDay","value":17.55})", "set_setting: timeOfDay = 17.55"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"sunIntensity","value":11.8})", "set_setting: sunIntensity = 11.8"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"fogDensity","value":0.0024})", "set_setting: fogDensity = 0.0024"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"bloomIntensity","value":0.16})", "set_setting: bloomIntensity = 0.16"});
        return msg;
    }
    if (low.find("night") != std::string::npos || low.find("twilight") != std::string::npos) {
        msg.text = "Offline Recipe: Blue-hour twilight lighting so lanterns and neon materials pop.";
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"timeOfDay","value":20.6})", "set_setting: timeOfDay = 20.6"});
        msg.proposals.push_back({R"({"cmd":"set_setting","key":"bloomIntensity","value":0.22})", "set_setting: bloomIntensity = 0.22"});
        return msg;
    }
    if (low.find("lantern") != std::string::npos) {
        msg.text = "Offline Recipe: Spawn a symmetrical pair of carved stone lanterns flanking the origin walkway.";
        msg.proposals.push_back({R"({"cmd":"spawn_entity","name":"AI_Lantern_W1","mesh":"StoneLantern","material":"CarvedLimestone","position":[-4.0,0.0,-4.0]})", "spawn_entity: 'AI_Lantern_W1' (StoneLantern)"});
        msg.proposals.push_back({R"({"cmd":"spawn_entity","name":"AI_Lantern_E1","mesh":"StoneLantern","material":"CarvedLimestone","position":[4.0,0.0,-4.0]})", "spawn_entity: 'AI_Lantern_E1' (StoneLantern)"});
        msg.proposals.push_back({R"({"cmd":"spawn_entity","name":"AI_Lantern_W2","mesh":"StoneLantern","material":"CarvedLimestone","position":[-4.0,0.0,-8.5]})", "spawn_entity: 'AI_Lantern_W2' (StoneLantern)"});
        msg.proposals.push_back({R"({"cmd":"spawn_entity","name":"AI_Lantern_E2","mesh":"StoneLantern","material":"CarvedLimestone","position":[4.0,0.0,-8.5]})", "spawn_entity: 'AI_Lantern_E2' (StoneLantern)"});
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
        const auto& dbg = editor.scriptDebugger;
        if (!dbg.errors.empty()) {
            const auto& e = dbg.errors.back();
            msg.text = "Latest Script Debugger error:\n" + e.script + ":" + std::to_string(e.line) + " (" + e.function + ")\n" + e.message +
                       "\n\nTip: Check for nil entity IDs from engine.findEntity() or wrong argument counts. Add a breakpoint or connect NVIDIA NIM / Hugging Face for automatic patch generation.";
            return msg;
        }
        msg.text = "No active Script Debugger errors captured right now. Press F5 to play, or connect an NVIDIA NIM / Hugging Face key for deep code review.";
        return msg;
    }
    if (low.find("select") != std::string::npos || low.find("explain") != std::string::npos) {
        if (editor.selectedEntity != kInvalidEntity && registry.isAlive(editor.selectedEntity)) {
            std::ostringstream ss;
            ss << "Selected Entity #" << editor.selectedEntity << " '" << registry.getName(editor.selectedEntity) << "':\n";
            if (const auto* tf = registry.tryGet<TransformComponent>(editor.selectedEntity)) {
                ss << "  Position: (" << tf->position.x << ", " << tf->position.y << ", " << tf->position.z << ")\n";
            }
            if (const auto* mr = registry.tryGet<MeshRendererComponent>(editor.selectedEntity)) {
                ss << "  Mesh: " << mr->meshName << " | Material: " << mr->materialName << "\n";
            }
            if (const auto* sc = registry.tryGet<ScriptComponent>(editor.selectedEntity)) {
                ss << "  Script: " << sc->scriptPath << (sc->lastError.empty() ? " (OK)" : " (ERR: " + sc->lastError + ")") << "\n";
            }
            msg.text = ss.str();
            return msg;
        }
        msg.text = "Nothing selected. Click an entity in the Scene Outliner or Viewport first, or ask: 'golden sunset', 'lantern row', 'spin script', or 'load valley'.";
        return msg;
    }

    std::ostringstream summary;
    summary << "Scene summary: " << registry.entityCount() << " entities | ToD " << settings.timeOfDay
            << " | RT " << (settings.rayTracingEnabled ? "ON" : "OFF") << ".\n"
            << "Offline recipes understand: 'golden sunset', 'twilight', 'lantern row', 'spin script', 'explain selection', 'fix error', 'load valley', 'load temple'.\n"
            << "Add an NVIDIA NIM or Hugging Face key in 'API Keys & Model' above for full open-source LLM reasoning!";
    msg.text = summary.str();
    return msg;
}

bool EditorAssistant::postChatCompletionsHttps(
    const std::string& url,
    const std::string& bearerToken,
    const std::string& bodyJson,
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
        outError = "Invalid API endpoint URL";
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

    const std::wstring headers = utf8ToWide(
        "Content-Type: application/json\r\nAuthorization: Bearer " + bearerToken + "\r\nAccept: application/json\r\n");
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

    outResponseBody.clear();
    DWORD avail = 0;
    while (!cancelFlag.load() && WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), avail, &readBytes)) break;
        chunk.resize(readBytes);
        outResponseBody += chunk;
        if (outResponseBody.size() > 2 * 1024 * 1024) break;
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (cancelFlag.load()) {
        outError = "Request cancelled";
        return false;
    }
    if (statusCode < 200 || statusCode >= 300) {
        std::string snippet = outResponseBody.substr(0, std::min<size_t>(outResponseBody.size(), 300));
        outError = "HTTP " + std::to_string(statusCode) + (snippet.empty() ? "" : (": " + snippet));
        return false;
    }
    return true;
#else
    (void)url; (void)bearerToken; (void)bodyJson; (void)outResponseBody; (void)cancelFlag;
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

void EditorAssistant::sendPrompt(
    const std::string& rawPrompt,
    const Registry& registry,
    const AssetLibrary& assets,
    const RenderSettings& settings,
    const EditorState& editor) {
    const std::string prompt = trimCopy(rawPrompt);
    if (prompt.empty() || busy_.load()) return;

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
    const std::string sysPrompt = buildSystemPrompt();
    const std::string ctxJson = buildContextSummary(registry, assets, settings, editor);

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

    json payload{
        {"model", modelId},
        {"messages", std::move(chatMsgs)},
        {"temperature", 0.35},
        {"max_tokens", 2048},
        {"stream", false}
    };
    const std::string bodyStr = payload.dump();

    joinWorker();
    cancelRequested_.store(false);
    busy_.store(true);

    worker_ = std::thread([this, endpoint, key, bodyStr, provLabel, modelId]() {
        PendingResult res;
        res.providerLabel = provLabel;
        res.modelLabel = modelId;

        std::string respBody;
        std::string err;
        if (!postChatCompletionsHttps(endpoint, key, bodyStr, respBody, err, cancelRequested_)) {
            res.ok = false;
            res.errorMsg = redactKey(err, key);
        } else {
            try {
                const json r = json::parse(respBody);
                std::string rawText;
                if (r.contains("choices") && r["choices"].is_array() && !r["choices"].empty()) {
                    const auto& m = r["choices"][0]["message"];
                    if (m.contains("content") && m["content"].is_string()) {
                        rawText = m["content"].get<std::string>();
                    }
                    if (m.contains("reasoning_content") && m["reasoning_content"].is_string()) {
                        res.reasoning = m["reasoning_content"].get<std::string>();
                    }
                }
                if (rawText.empty()) {
                    res.ok = false;
                    res.errorMsg = "Empty response from " + provLabel + " (" + modelId + ")";
                } else {
                    std::string extraReason;
                    parseAssistantContent(rawText, res.text, extraReason, res.proposals);
                    if (!extraReason.empty()) res.reasoning = extraReason;
                    res.ok = true;
                }
            } catch (const std::exception& ex) {
                res.ok = false;
                res.errorMsg = redactKey(std::string("JSON parse error: ") + ex.what(), key);
            }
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

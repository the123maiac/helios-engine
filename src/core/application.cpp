#include "core/application.hpp"
#include "core/log.hpp"
#include "core/prefab.hpp"
#include "core/scene.hpp"

#ifndef HELIOS_RUNTIME_ONLY
#include "editor/editor.hpp"
#endif
#include "renderer/mesh_manager.hpp"
#include "renderer/renderer.hpp"
#include "systems/animation.hpp"
#include "systems/audio.hpp"
#include "systems/physics.hpp"
#include "systems/procedural_assets.hpp"
#include "systems/scripting.hpp"
#include "systems/terrain_foliage.hpp"
#include "systems/voxel_world_runtime.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <numeric>
#include <sstream>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

namespace helios {
namespace {

#ifdef _WIN32
struct UdpNetState {
    struct NetPeer {
        int id = 0;
        sockaddr_in addr{};
        std::string addrStr{};
        double lastSeenSec = 0.0;
    };

    bool wsaInit = false;
    bool hosting = false;
    SOCKET sock = INVALID_SOCKET;
    bool hasServer = false;
    sockaddr_in serverAddr{};
    std::string serverAddrStr{};
    std::vector<NetPeer> peers;
    int nextPeerId = 1;
    uint64_t txPackets = 0;
    uint64_t rxPackets = 0;
    uint64_t txBytes = 0;
    uint64_t rxBytes = 0;
    double lastPingSentSec = 0.0;
    float pingMs = 0.0f;

    static double nowSec() {
        using clock = std::chrono::steady_clock;
        static const auto t0 = clock::now();
        return std::chrono::duration<double>(clock::now() - t0).count();
    }

    static std::string formatAddr(const sockaddr_in& a) {
        char ipBuf[64]{};
        inet_ntop(AF_INET, &a.sin_addr, ipBuf, sizeof(ipBuf));
        return std::string(ipBuf) + ":" + std::to_string(ntohs(a.sin_port));
    }

    bool ensureWsa() {
        if (wsaInit) return true;
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        wsaInit = true;
        return true;
    }

    void close() {
        if (sock != INVALID_SOCKET) {
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
        hosting = false;
        hasServer = false;
        serverAddrStr.clear();
        peers.clear();
        nextPeerId = 1;
        txPackets = 0;
        rxPackets = 0;
        txBytes = 0;
        rxBytes = 0;
        lastPingSentSec = 0.0;
        pingMs = 0.0f;
    }

    static bool sameAddr(const sockaddr_in& a, const sockaddr_in& b) {
        return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
    }

    void pruneStalePeers(double now) {
        peers.erase(std::remove_if(peers.begin(), peers.end(), [now](const NetPeer& p) {
            return (now - p.lastSeenSec) > 10.0;
        }), peers.end());
    }

    int touchPeer(const sockaddr_in& from, double now) {
        for (auto& p : peers) {
            if (sameAddr(p.addr, from)) {
                p.lastSeenSec = now;
                return p.id;
            }
        }
        if (peers.size() >= 16) return 0;
        NetPeer np;
        np.id = nextPeerId++;
        np.addr = from;
        np.addrStr = formatAddr(from);
        np.lastSeenSec = now;
        peers.push_back(np);
        HELIOS_INFO("Net", "Peer #{} connected ({})", np.id, np.addrStr);
        return np.id;
    }

    bool host(int port) {
        close();
        if (!ensureWsa()) return false;
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return false;
        u_long mode = 1;
        ioctlsocket(s, FIONBIO, &mode);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(static_cast<u_short>(std::clamp(port, 1024, 65535)));
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            closesocket(s);
            return false;
        }
        sock = s;
        hosting = true;
        HELIOS_INFO("Net", "UDP host listening on port {}", port);
        return true;
    }

    bool join(const std::string& hostStr, int port) {
        close();
        if (!ensureWsa()) return false;
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return false;
        u_long mode = 1;
        ioctlsocket(s, FIONBIO, &mode);
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = INADDR_ANY;
        local.sin_port = 0;
        if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
            closesocket(s);
            return false;
        }
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(static_cast<u_short>(std::clamp(port, 1024, 65535)));
        if (inet_pton(AF_INET, hostStr.c_str(), &dst.sin_addr) != 1) {
            addrinfo hints{};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_DGRAM;
            addrinfo* res = nullptr;
            const std::string portStr = std::to_string(std::clamp(port, 1024, 65535));
            if (getaddrinfo(hostStr.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
                closesocket(s);
                return false;
            }
            dst = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
            freeaddrinfo(res);
        }
        sock = s;
        serverAddr = dst;
        serverAddrStr = formatAddr(dst);
        hasServer = true;
        lastPingSentSec = 0.0;
        HELIOS_INFO("Net", "UDP client targeting {}:{}", hostStr, port);
        return true;
    }

    bool sendRaw(const sockaddr_in& dst, const std::string& msg) {
        if (sock == INVALID_SOCKET || msg.empty() || msg.size() > 1400) return false;
        const int r = sendto(sock, msg.data(), static_cast<int>(msg.size()), 0,
                             reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
        if (r != SOCKET_ERROR) {
            ++txPackets;
            txBytes += static_cast<uint64_t>(r);
            return true;
        }
        return false;
    }

    bool send(const std::string& msg) {
        if (sock == INVALID_SOCKET || msg.empty() || msg.size() > 1400) return false;
        if (hosting) {
            bool any = false;
            for (const auto& p : peers) {
                if (sendRaw(p.addr, msg)) any = true;
            }
            return any || peers.empty();
        }
        if (hasServer) {
            return sendRaw(serverAddr, msg);
        }
        return false;
    }

    bool sendTo(int peerId, const std::string& msg) {
        if (sock == INVALID_SOCKET || msg.empty() || msg.size() > 1400) return false;
        if (hosting) {
            for (const auto& p : peers) {
                if (p.id == peerId) return sendRaw(p.addr, msg);
            }
            return false;
        }
        if (hasServer && (peerId == 0 || peerId == 1)) {
            return sendRaw(serverAddr, msg);
        }
        return false;
    }

    std::vector<ScriptBridgeCallbacks::NetPacketInfo> pollEx() {
        std::vector<ScriptBridgeCallbacks::NetPacketInfo> out;
        if (sock == INVALID_SOCKET) return out;
        const double now = nowSec();
        if (hosting) {
            pruneStalePeers(now);
        } else if (hasServer && (now - lastPingSentSec) >= 1.0) {
            lastPingSentSec = now;
            char pingBuf[64];
            std::snprintf(pingBuf, sizeof(pingBuf), "__H_PING:%.4f", now);
            sendto(sock, pingBuf, static_cast<int>(std::strlen(pingBuf)), 0,
                   reinterpret_cast<const sockaddr*>(&serverAddr), sizeof(serverAddr));
        }

        char buf[1408];
        for (int i = 0; i < 64; ++i) {
            sockaddr_in from{};
            int fromLen = sizeof(from);
            const int n = recvfrom(sock, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n <= 0) break;
            ++rxPackets;
            rxBytes += static_cast<uint64_t>(n);
            const std::string data(buf, static_cast<size_t>(n));
            int peerId = hosting ? touchPeer(from, now) : 1;

            // Internal RTT heartbeat handling (filtered from gameplay packets)
            if (data.rfind("__H_PING:", 0) == 0) {
                const std::string pong = "__H_PONG:" + data.substr(9);
                sendto(sock, pong.data(), static_cast<int>(pong.size()), 0,
                       reinterpret_cast<const sockaddr*>(&from), sizeof(from));
                continue;
            }
            if (data.rfind("__H_PONG:", 0) == 0) {
                try {
                    const double sentT = std::stod(data.substr(9));
                    const float rtt = static_cast<float>((now - sentT) * 1000.0);
                    if (rtt >= 0.0f && rtt < 10000.0f) {
                        pingMs = (pingMs <= 0.01f) ? rtt : (pingMs * 0.7f + rtt * 0.3f);
                    }
                } catch (...) {}
                continue;
            }

            ScriptBridgeCallbacks::NetPacketInfo pkt;
            pkt.data = data;
            pkt.from = formatAddr(from);
            pkt.peerId = peerId;
            out.push_back(std::move(pkt));
        }
        return out;
    }

    std::vector<std::pair<std::string, std::string>> poll() {
        auto ex = pollEx();
        std::vector<std::pair<std::string, std::string>> out;
        out.reserve(ex.size());
        for (auto& p : ex) out.emplace_back(std::move(p.data), std::move(p.from));
        return out;
    }

    ScriptBridgeCallbacks::NetStatsInfo getStats() const {
        ScriptBridgeCallbacks::NetStatsInfo st;
        st.hosting = hosting;
        st.connected = (sock != INVALID_SOCKET) && (hosting ? !peers.empty() : hasServer);
        st.peerCount = hosting ? static_cast<int>(peers.size()) : (hasServer ? 1 : 0);
        st.pingMs = pingMs;
        st.txPackets = txPackets;
        st.rxPackets = rxPackets;
        st.txBytes = txBytes;
        st.rxBytes = rxBytes;
        return st;
    }

    std::vector<ScriptBridgeCallbacks::NetPeerInfo> getPeers() const {
        const double now = nowSec();
        std::vector<ScriptBridgeCallbacks::NetPeerInfo> out;
        if (hosting) {
            for (const auto& p : peers) {
                out.push_back({p.id, p.addrStr, std::max(0.0, now - p.lastSeenSec)});
            }
        } else if (hasServer) {
            out.push_back({1, serverAddrStr, 0.0});
        }
        return out;
    }
};
#else
struct UdpNetState {
    void close() {}
    bool host(int) { return false; }
    bool join(const std::string&, int) { return false; }
    bool send(const std::string&) { return false; }
    bool sendTo(int, const std::string&) { return false; }
    std::vector<ScriptBridgeCallbacks::NetPacketInfo> pollEx() { return {}; }
    std::vector<std::pair<std::string, std::string>> poll() { return {}; }
    ScriptBridgeCallbacks::NetStatsInfo getStats() const { return {}; }
    std::vector<ScriptBridgeCallbacks::NetPeerInfo> getPeers() const { return {}; }
};
#endif

UdpNetState gUdpNet;

std::string sanitizeSaveFileName(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.') {
            out.push_back(c);
        }
    }
    while (out.find("..") != std::string::npos) {
        out.erase(out.find(".."), 2);
    }
    if (out.empty() || out == ".") return "";
    return out;
}

std::filesystem::path getGameSavesDir() {
    namespace fs = std::filesystem;
#ifdef _WIN32
    char exeBuf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameA(nullptr, exeBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        return fs::path(exeBuf).parent_path() / "saves";
    }
#endif
    return fs::current_path() / "saves";
}

glm::vec3 forwardFromYawPitch(float yawRad, float pitchRad) {
    const float cp = std::cos(pitchRad);
    return glm::normalize(glm::vec3(
        -std::sin(yawRad) * cp,
        std::sin(pitchRad),
        -std::cos(yawRad) * cp
    ));
}

bool parseResolution(const std::string& str, uint32_t& outW, uint32_t& outH) {
    const size_t x = str.find_first_of("xX");
    if (x == std::string::npos) return false;
    const int w = std::atoi(str.substr(0, x).c_str());
    const int h = std::atoi(str.substr(x + 1).c_str());
    if (w < 64 || h < 64 || w > 7680 || h > 4320) return false;
    outW = static_cast<uint32_t>(w);
    outH = static_cast<uint32_t>(h);
    return true;
}

bool parseCameraArg(const std::string& str, glm::vec3& pos, float& yawDeg, float& pitchDeg) {
    std::stringstream ss(str);
    std::string tok;
    std::vector<float> vals;
    while (std::getline(ss, tok, ',')) {
        try {
            vals.push_back(std::stof(tok));
        } catch (...) {
            return false;
        }
    }
    if (vals.size() < 5) return false;
    pos = glm::vec3(vals[0], vals[1], vals[2]);
    yawDeg = vals[3];
    pitchDeg = vals[4];
    return true;
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

} // namespace

LaunchOptions parseLaunchOptions(int argc, char** argv) {
    LaunchOptions opt;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto nextVal = [&]() -> std::string {
            return (i + 1 < argc) ? std::string(argv[++i]) : std::string{};
        };

        if (arg == "--scene") {
            opt.scenePath = nextVal();
        } else if (arg == "--screenshot") {
            opt.screenshotPath = nextVal();
            if (opt.targetFrames <= 0) opt.targetFrames = 60;
        } else if (arg == "--frames") {
            opt.targetFrames = std::max(1, std::atoi(nextVal().c_str()));
        } else if (arg == "--res") {
            uint32_t w = 0, h = 0;
            if (parseResolution(nextVal(), w, h)) {
                opt.width = w;
                opt.height = h;
                opt.exactSize = true;
            }
        } else if (arg == "--time-of-day") {
            opt.timeOfDay = std::clamp(static_cast<float>(std::atof(nextVal().c_str())), 0.0f, 24.0f);
            opt.hasTimeOfDay = true;
        } else if (arg == "--camera") {
            if (parseCameraArg(nextVal(), opt.camPos, opt.camYawDeg, opt.camPitchDeg)) {
                opt.hasCamera = true;
            }
        } else if (arg == "--play") {
            opt.startPlay = true;
        } else if (arg == "--demo" || arg == "--temple") {
            opt.startDemo = true;
        } else if (arg == "--valley") {
            opt.startValley = true;
        } else if (arg == "--voxel") {
            opt.startVoxel = true;
        } else if (arg == "--world-config") {
            opt.worldConfigPath = nextVal();
            opt.startVoxel = true;
        } else if (arg == "--no-ui") {
            opt.showEditorUI = false;
        } else if (arg == "--validation") {
            opt.enableValidation = true;
        } else if (arg == "--no-rt") {
            opt.noRt = true;
        } else if (arg == "--quality") {
            const std::string q = toLower(nextVal());
            if (q == "low" || q == "perf" || q == "performance" || q == "0") opt.qualityPresetOverride = 0;
            else if (q == "medium" || q == "balanced" || q == "1") opt.qualityPresetOverride = 1;
            else if (q == "high" || q == "quality" || q == "2") opt.qualityPresetOverride = 2;
            else if (q == "ultra" || q == "ultrart" || q == "3") opt.qualityPresetOverride = 3;
        } else if (arg == "--headless" || arg == "--offscreen") {
            opt.headless = true;
        } else if (arg == "--json-report") {
            opt.jsonReportPath = nextVal();
        } else if (arg == "--list-assets") {
            opt.hasListAssets = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                opt.listAssetsPath = argv[++i];
            } else if (i + 1 < argc && std::string(argv[i + 1]) == "-") {
                opt.listAssetsPath = argv[++i];
            } else {
                opt.listAssetsPath = "-";
            }
        } else if (arg == "--validate-scene") {
            opt.validateScenePath = nextVal();
        } else if (arg == "--export-demo") {
            opt.exportDemoPath = nextVal();
        } else if (arg == "--export-blank") {
            opt.exportBlankPath = nextVal();
        } else if (arg == "--export-valley") {
            opt.exportValleyPath = nextVal();
        } else if (arg == "--export-game") {
            opt.exportGameDir = nextVal();
        } else if (arg == "--title") {
            opt.exportGameTitle = nextVal();
        } else if (arg == "--batch-commands") {
            opt.batchCommandsPath = nextVal();
        } else if (arg == "--agent-ipc") {
            opt.hasAgentIpcFlag = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                opt.agentIpcDir = argv[++i];
            } else {
                opt.agentIpcDir = ".helios/ipc";
            }
        } else if (arg == "--no-ipc") {
            opt.disableIpc = true;
        } else if (arg == "--help" || arg == "-h") {
            Log::info("CLI",
                "Helios Engine flags: --scene <path> --demo --valley --voxel --world-config <path> "
                "--screenshot <path> --frames <N> "
                "--res <WxH> --time-of-day <0..24> --camera <x,y,z,yawDeg,pitchDeg> "
                "--play --no-ui --validation --no-rt --headless "
                "--json-report <path> --list-assets [path|-] --validate-scene <path> "
                "--export-demo <path> --export-blank <path> --export-valley <path> "
                "--export-game <outDir> --title <Name> --batch-commands <path> "
                "--agent-ipc [dir] --no-ipc");
        }
    }
    return opt;
}

Application::Application() = default;

Application::~Application() {
    shutdown();
}

std::string Application::resolveAssetPath(const std::string& path) const {
    namespace fs = std::filesystem;
    if (path.empty()) return path;
    if (fs::exists(path)) return path;
    fs::path exeDir;
#ifdef _WIN32
    char exeBuf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameA(nullptr, exeBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) exeDir = fs::path(exeBuf).parent_path();
#endif
    const std::string candidates[] = {
        exeDir.empty() ? path : (exeDir / path).string(),
        exeDir.empty() ? path : (exeDir / "assets" / path).string(),
        "assets/" + path,
        "../assets/" + path,
        "../../assets/" + path
    };
    for (const auto& c : candidates) {
        if (fs::exists(c)) return c;
    }
    return path;
}

bool Application::init(const LaunchOptions& options) {
    options_ = options;
    editor_.enableValidation = options_.enableValidation;
    editor_.showEditorUI = options_.runtimeMode ? false : options_.showEditorUI;
    editor_.runtimeMode = options_.runtimeMode;

    const std::string title = options_.runtimeMode ? options_.exportGameTitle : "Helios Engine";
    HELIOS_INFO("App", "Starting {} (Vulkan 1.3 + C++20)", title);

    if (!window_.init(title, options_.width, options_.height, options_.exactSize)) {
        return false;
    }

    renderer_  = std::make_unique<Renderer>();
    physics_   = std::make_unique<PhysicsSystem>();
    audio_      = std::make_unique<AudioSystem>();
    scripting_  = std::make_unique<ScriptingSystem>();
    voxelWorld_ = std::make_unique<VoxelWorldRuntime>();
#ifndef HELIOS_RUNTIME_ONLY
    if (!options_.runtimeMode) {
        editorUI_ = std::make_unique<EditorUI>();
    }
#endif

    if (!renderer_->init(window_, options_.enableValidation)) {
        HELIOS_ERROR("App", "Renderer initialization failed");
        shutdown();
        return false;
    }
    editor_.gpuName = renderer_->getDeviceName();

    if (!physics_->init()) {
        HELIOS_WARN("App", "Physics initialization failed; continuing without physics");
    }
    if (!audio_->init()) {
        HELIOS_WARN("App", "Audio initialization failed; continuing silently");
    }
    if (!scripting_->init()) {
        HELIOS_WARN("App", "Scripting initialization failed; continuing without Luau");
    }

    physics_->setCollisionCallback([this](EntityId a, EntityId b, const glm::vec3& pos, float impactSpeed) {
        if (audio_ && impactSpeed > 1.2f) {
            const float vol = std::clamp((impactSpeed - 1.0f) / 14.0f, 0.08f, 0.9f);
            const float pitch = 0.85f + 0.3f * std::clamp(impactSpeed / 16.0f, 0.0f, 1.0f);
            audio_->playSpatialOneShot("impact", pos, vol, pitch);
        }
        if (scripting_) {
            scripting_->notifyCollision(a, b, pos, impactSpeed);
        }
    });

    audio_->setOcclusionCallback([this](const glm::vec3& from, const glm::vec3& to) {
        if (!physics_ || !editor_.isPlaying) return false;
        const glm::vec3 d = to - from;
        const float dist = glm::length(d);
        if (dist < 0.25f) return false;
        const RaycastHit hit = physics_->raycast(from, d / dist, dist - 0.2f);
        return hit.hit;
    });

    scripting_->setKeyQueryCallback([this](const std::string& keyName) {
        return window_.isKeyNameDown(keyName);
    });

    ScriptBridgeCallbacks sbc;
    sbc.raycast = [this](const glm::vec3& origin, const glm::vec3& dir, float maxDist) {
        return physics_ ? physics_->raycast(origin, dir, maxDist) : RaycastHit{};
    };
    sbc.spawnEntity = [this](const std::string& name, const std::string& meshName, const std::string& matName, const glm::vec3& pos) {
        const EntityId id = registry_.createEntity(name.empty() ? "ScriptEntity" : name);
        auto& tf = registry_.get<TransformComponent>(id);
        tf.position = pos;
        tf.dirty = true;
        if (!meshName.empty()) {
            auto& mr = registry_.add<MeshRendererComponent>(id);
            mr.meshName = meshName;
            mr.materialName = matName;
            const int32_t mIdx = assets_.findMeshIndex(meshName);
            const int32_t mtIdx = assets_.findMaterialIndex(matName);
            if (mIdx >= 0) mr.meshHandle = static_cast<uint32_t>(mIdx + 1);
            if (mtIdx >= 0) mr.materialHandle = static_cast<uint32_t>(mtIdx + 1);
        }
        registry_.updateHierarchy();
        return id;
    };
    sbc.spawnPrefab = [this](const std::string& prefabPath, const glm::vec3& pos) {
        return PrefabSystem::instantiatePrefab(prefabPath, registry_, assets_, pos);
    };
    sbc.destroyEntity = [this](EntityId id) {
        if (physics_) physics_->removeChunkCollider(id);
        if (registry_.isAlive(id)) registry_.destroyEntity(id);
    };
    sbc.applyImpulse = [this](EntityId id, const glm::vec3& imp) {
        if (physics_) physics_->applyImpulse(id, imp);
    };
    sbc.setVelocity = [this](EntityId id, const glm::vec3& vel) {
        if (physics_) physics_->setLinearVelocity(id, vel);
    };
    sbc.getVelocity = [this](EntityId id) {
        return physics_ ? physics_->getLinearVelocity(id) : glm::vec3(0.0f);
    };
    sbc.cameraShake = [this](float intensity, float duration) {
        cameraShake_.intensity = std::max(cameraShake_.intensity, intensity);
        cameraShake_.duration = std::max(duration, 0.05f);
        cameraShake_.elapsed = 0.0f;
    };
    sbc.pushHudItem = [this](const HudItem& item) {
        frameHudItems_.push_back(item);
    };
    sbc.playAnimation = [this](EntityId id, const std::string& clipName, float blendSec) {
        if (auto* anim = registry_.tryGet<AnimatorComponent>(id)) {
            triggerAnimationBlend(*anim, clipName, blendSec, true);
        }
    };
    sbc.wasKeyPressed = [this](const std::string& keyName) {
        return window_.wasKeyNamePressed(keyName);
    };
    sbc.isMouseDown = [this](int button) {
        return window_.isMouseButtonDown(button);
    };
    sbc.wasMousePressed = [this](int button) {
        return window_.wasMouseButtonPressed(button);
    };
    sbc.getCameraPos = [this]() {
        return buildActiveCameraState().position;
    };
    sbc.getCameraForward = [this]() {
        return buildActiveCameraState().forward;
    };
    sbc.getCameraYawPitch = [this]() {
        if (editor_.isPlaying) return glm::vec2(playerYaw_, playerPitch_);
        return glm::vec2(editor_.editorCamYaw, editor_.editorCamPitch);
    };
    sbc.setPlayerControlEnabled = [this](bool enabled) {
        scriptPlayerControlEnabled_ = enabled;
    };
    sbc.suppressDefaultLmb = [this](bool suppress) {
        scriptSuppressDefaultLmb_ = suppress;
    };
    sbc.setCameraOverride = [this](bool enabled, const glm::vec3& pos, float yawRad, float pitchRad, float fovDeg, float rollRad) {
        scriptCamOverride_ = enabled;
        scriptCamPos_ = pos;
        scriptCamYaw_ = yawRad;
        scriptCamPitch_ = pitchRad;
        scriptCamFov_ = std::clamp(fovDeg, 30.0f, 110.0f);
        scriptCamRoll_ = std::clamp(rollRad, -0.6f, 0.6f);
    };
    sbc.setEntityTint = [this](EntityId id, const glm::vec4& tint) {
        if (auto* mr = registry_.tryGet<MeshRendererComponent>(id)) {
            mr->albedoTint = tint;
        }
    };
    sbc.setEntityVisible = [this](EntityId id, bool visible) {
        if (auto* mr = registry_.tryGet<MeshRendererComponent>(id)) {
            mr->visible = visible;
        }
    };
    sbc.getTerrainHeight = [this](float x, float z) {
        float h = 0.0f;
        bool found = false;
        registry_.each<TerrainComponent>([&](EntityId id, const TerrainComponent& ter) {
            if (!found && !ter.heights.empty()) {
                glm::vec3 origin(0.0f);
                if (const auto* tf = registry_.tryGet<TransformComponent>(id)) origin = tf->position;
                h = sampleTerrainHeight(ter, origin, x, z);
                found = true;
            }
        });
        return h;
    };
    sbc.spawnColliderEntity = [this](const std::string& name, const std::string& meshName, const std::string& matName,
                                     const glm::vec3& pos, const glm::vec3& scale, bool addBoxCollider) {
        const EntityId id = registry_.createEntity(name.empty() ? "CustomBlock" : name);
        auto& tf = registry_.get<TransformComponent>(id);
        tf.position = pos;
        tf.scale = scale;
        tf.dirty = true;
        if (!meshName.empty()) {
            auto& mr = registry_.add<MeshRendererComponent>(id);
            mr.meshName = meshName;
            std::string resolvedMat = matName;
            const int32_t mIdx = assets_.findMeshIndex(meshName);
            if (mIdx >= 0) {
                mr.meshHandle = static_cast<uint32_t>(mIdx + 1);
                if (resolvedMat.empty() || resolvedMat == "__gltf__") {
                    resolvedMat = assets_.meshes[static_cast<size_t>(mIdx)].materialName;
                }
            }
            mr.materialName = resolvedMat;
            const int32_t mtIdx = assets_.findMaterialIndex(resolvedMat);
            if (mtIdx >= 0) mr.materialHandle = static_cast<uint32_t>(mtIdx + 1);
        }
        registry_.updateHierarchy();
        if (addBoxCollider && physics_) {
            physics_->addStaticBoxCollider(id, pos, glm::abs(scale) * 0.5f);
        }
        return id;
    };
    sbc.readGameFile = [](const std::string& relName) -> std::string {
        const std::string safe = sanitizeSaveFileName(relName);
        if (safe.empty()) return {};
        const auto full = getGameSavesDir() / safe;
        std::ifstream ifs(full, std::ios::binary);
        if (!ifs.is_open()) return {};
        std::ostringstream oss;
        oss << ifs.rdbuf();
        return oss.str();
    };
    sbc.writeGameFile = [](const std::string& relName, const std::string& content) -> bool {
        const std::string safe = sanitizeSaveFileName(relName);
        if (safe.empty()) return false;
        const auto dir = getGameSavesDir();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::ofstream ofs(dir / safe, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        return ofs.good();
    };
    sbc.netHost = [](int port) { return gUdpNet.host(port); };
    sbc.netJoin = [](const std::string& host, int port) { return gUdpNet.join(host, port); };
    sbc.netClose = []() { gUdpNet.close(); };
    sbc.netSend = [](const std::string& msg) { return gUdpNet.send(msg); };
    sbc.netSendTo = [](int peerId, const std::string& msg) { return gUdpNet.sendTo(peerId, msg); };
    sbc.netPoll = []() { return gUdpNet.poll(); };
    sbc.netPollEx = []() { return gUdpNet.pollEx(); };
    sbc.netGetStats = []() { return gUdpNet.getStats(); };
    sbc.netGetPeers = []() { return gUdpNet.getPeers(); };
    sbc.isPlayerGrounded = [this]() { return physics_ ? physics_->isPlayerGrounded() : false; };
    sbc.setGravity = [this](const glm::vec3& g) { if (physics_) physics_->setGravity(g); };
    sbc.spawnDynamicBox = [this](const std::string& name, const std::string& meshName, const std::string& matName,
                                 const glm::vec3& pos, const glm::vec3& scale, float mass) {
        const EntityId id = registry_.createEntity(name.empty() ? "DynBox" : name);
        auto& tf = registry_.get<TransformComponent>(id);
        tf.position = pos;
        tf.scale = scale;
        tf.dirty = true;
        if (!meshName.empty()) {
            auto& mr = registry_.add<MeshRendererComponent>(id);
            mr.meshName = meshName;
            mr.materialName = matName;
            const int32_t mIdx = assets_.findMeshIndex(meshName);
            const int32_t mtIdx = assets_.findMaterialIndex(matName);
            if (mIdx >= 0) mr.meshHandle = static_cast<uint32_t>(mIdx + 1);
            if (mtIdx >= 0) mr.materialHandle = static_cast<uint32_t>(mtIdx + 1);
        }
        auto& rb = registry_.add<RigidBodyComponent>(id);
        rb.type = RigidBodyType::Dynamic;
        rb.mass = std::max(mass, 0.2f);
        rb.enabled = true;
        auto& col = registry_.add<ColliderComponent>(id);
        col.type = ColliderType::Box;
        col.halfExtents = glm::vec3(0.5f);
        registry_.updateHierarchy();
        if (physics_) physics_->addDynamicBoxCollider(id, pos, glm::abs(scale) * 0.5f, rb.mass);
        return id;
    };
    sbc.setVehicleInput = [this](EntityId id, float throttle, float steer, float brake, float handbrake) {
        if (auto* vc = registry_.tryGet<VehicleComponent>(id)) {
            vc->throttle = std::clamp(throttle, -1.0f, 1.0f);
            vc->steer = std::clamp(steer, -1.0f, 1.0f);
            vc->brake = std::clamp(brake, 0.0f, 1.0f);
            vc->handbrake = std::clamp(handbrake, 0.0f, 1.0f);
        }
        if (physics_) physics_->setVehicleInput(id, throttle, steer, brake, handbrake);
    };
    sbc.getVehicleSpeed = [this](EntityId id) {
        return physics_ ? physics_->getVehicleSpeed(id) : 0.0f;
    };
    sbc.getVehicleRpm = [this](EntityId id) {
        return physics_ ? physics_->getVehicleRpm(id) : 0.0f;
    };
    sbc.getWorldOriginOffset = [this]() {
        const glm::dvec3 o = worldStreamer_.worldOriginOffset();
        return glm::vec3(static_cast<float>(o.x), static_cast<float>(o.y), static_cast<float>(o.z));
    };
    sbc.setQualityPreset = [this](int preset) {
        applyQualityPreset(settings_, preset);
    };
    scripting_->setBridgeCallbacks(sbc);

    loadDefaultOrRequestedScene();

    if (options_.qualityPresetOverride >= 0) {
        applyQualityPreset(settings_, options_.qualityPresetOverride);
    }

    if (options_.hasTimeOfDay) {
        settings_.timeOfDay = options_.timeOfDay;
    }
    if (options_.hasCamera) {
        editor_.editorCamPos = options_.camPos;
        editor_.editorCamYaw = glm::radians(options_.camYawDeg);
        editor_.editorCamPitch = glm::radians(std::clamp(options_.camPitchDeg, -88.0f, 88.0f));
    }

    physics_->setWaterLevel(settings_.waterLevel);
    renderer_->uploadAssets(assets_);
    uploadedAssetVersion_ = assets_.version;
    lastSunTimeOfDay_ = settings_.timeOfDay;
    lastSunAzimuth_ = settings_.sunAzimuth;
    renderer_->rebuildIBL();

    if (editorUI_) {
        editorUI_->init(editor_);
    }

    if (options_.startPlay) {
        enterPlayMode();
    }

    if (!options_.batchCommandsPath.empty()) {
        agentBridge_.loadBatchCommands(options_.batchCommandsPath);
    }

    const bool automatedRun = !options_.screenshotPath.empty() ||
                              options_.targetFrames > 0 ||
                              !options_.batchCommandsPath.empty();
    if (!options_.disableIpc && !options_.runtimeMode) {
        if (options_.hasAgentIpcFlag) {
            agentBridge_.enableIpc(options_.agentIpcDir.empty() ? ".helios/ipc" : options_.agentIpcDir);
        } else if (!automatedRun) {
            agentBridge_.enableIpc(".helios/ipc");
        }
    } else if (options_.hasAgentIpcFlag && !options_.disableIpc) {
        agentBridge_.enableIpc(options_.agentIpcDir.empty() ? ".helios/ipc" : options_.agentIpcDir);
    }

    syncUndoEditorState();
    initialized_ = true;
    cameraTeleported_ = true;
    if (agentBridge_.isIpcEnabled()) {
        AgentContext ctx = makeAgentContext();
        agentBridge_.publishState(ctx, true);
    }
    HELIOS_INFO("App", "Initialized successfully on '{}' (RT={}: {} entities, {} meshes, {} materials, {} textures, {} anims)",
        editor_.gpuName, renderer_->isRayTracingSupported() ? "supported" : "fallback",
        registry_.entityCount(),
        assets_.meshes.size(), assets_.materials.size(), assets_.textures.size(), assets_.animations.size());
    return true;
}

void Application::loadDefaultOrRequestedScene() {
    if (renderer_) {
        renderer_->waitIdle();
    }
    if (voxelWorld_ && voxelWorld_->isActive()) {
        voxelWorld_->shutdown(registry_, physics_.get());
    }
    editor_.voxelWorldActive = false;
    activePlayer_ = kInvalidEntity;
    scriptPlayerControlEnabled_ = true;
    scriptSuppressDefaultLmb_ = false;
    scriptCamOverride_ = false;
    scriptCamRoll_ = 0.0f;
    cameraShake_ = CameraShakeState{};
    frameHudItems_.clear();
    assets_.clear();
    registry_.clear();

    constexpr glm::vec3 kBlankCamPos{0.0f, 3.2f, 9.5f};
    constexpr float kBlankCamYaw = 0.0f;
    constexpr float kBlankCamPitch = -0.22f;

    constexpr glm::vec3 kDemoCamPos{2.7f, 3.25f, 16.8f};
    constexpr float kDemoCamYaw = 0.13f;
    constexpr float kDemoCamPitch = -0.04f;

    constexpr glm::vec3 kValleyCamPos{0.0f, 8.5f, 28.0f};
    constexpr float kValleyCamYaw = 0.0f;
    constexpr float kValleyCamPitch = -0.14f;

    if (options_.startVoxel) {
        generateProceduralAssets(assets_);
        const std::string resolvedCfg = resolveAssetPath(options_.worldConfigPath);
        if (voxelWorld_ && voxelWorld_->init(resolvedCfg, registry_, assets_, settings_)) {
            editor_.voxelWorldActive = true;
            editor_.voxelConfigPath = resolvedCfg;
            editor_.activeScenePath = resolvedCfg;
            const glm::vec3 sp = voxelWorld_->getSpawnPoint();
            if (!options_.hasCamera) {
                // Frame an elevated sweeping vista across the voxel terrain & river/trees.
                editor_.editorCamPos = sp + glm::vec3(14.0f, 12.0f, 22.0f);
                editor_.editorCamYaw = 0.56f;
                editor_.editorCamPitch = -0.26f;
            }
            voxelWorld_->update(editor_.editorCamPos, registry_, assets_, physics_.get(), editor_);
        } else {
            HELIOS_WARN("App", "Failed to initialize Voxel Open World; falling back to blank scene");
            buildBlankScene(registry_, assets_, settings_);
            editor_.activeScenePath.clear();
            if (!options_.hasCamera) {
                editor_.editorCamPos = kBlankCamPos;
                editor_.editorCamYaw = kBlankCamYaw;
                editor_.editorCamPitch = kBlankCamPitch;
            }
        }
    } else if (!options_.scenePath.empty()) {
        generateProceduralAssets(assets_);
        const std::string resolved = resolveAssetPath(options_.scenePath);
        namespace fs = std::filesystem;
        const fs::path modelsDir = fs::path(resolved).parent_path().parent_path() / "models";
        if (fs::exists(modelsDir) && fs::is_directory(modelsDir)) {
            for (const auto& entry : fs::directory_iterator(modelsDir)) {
                if (!entry.is_regular_file()) continue;
                const std::string ext = toLower(entry.path().extension().string());
                if (ext == ".glb" || ext == ".gltf") {
                    loadGltfIntoAssetLibrary(entry.path().string(), assets_);
                }
            }
        }
        RenderSettings loadedSettings = settings_;
        Registry loadedRegistry;
        if (SceneSerializer::loadFromFile(resolved, loadedRegistry, loadedSettings)) {
            registry_ = std::move(loadedRegistry);
            settings_ = loadedSettings;
            editor_.activeScenePath = resolved;
            registry_.each<MeshRendererComponent>([&](EntityId, MeshRendererComponent& mr) {
                if (mr.materialName.empty() || mr.materialName == "__gltf__") {
                    if (const MeshData* md = assets_.findMesh(mr.meshName); md && !md->materialName.empty()) {
                        mr.materialName = md->materialName;
                    }
                }
            });
        } else {
            HELIOS_WARN("App", "Falling back to blank scene");
            buildBlankScene(registry_, assets_, settings_);
            editor_.activeScenePath.clear();
            if (!options_.hasCamera) {
                editor_.editorCamPos = kBlankCamPos;
                editor_.editorCamYaw = kBlankCamYaw;
                editor_.editorCamPitch = kBlankCamPitch;
            }
        }
    } else if (options_.startValley) {
        buildOpenWorldValleyScene(registry_, assets_, settings_);
        editor_.activeScenePath = "assets/scenes/sunlit_valley.json";
        if (!options_.hasCamera) {
            editor_.editorCamPos = kValleyCamPos;
            editor_.editorCamYaw = kValleyCamYaw;
            editor_.editorCamPitch = kValleyCamPitch;
        }
    } else if (options_.startDemo) {
        buildTempleCourtyardScene(registry_, assets_, settings_);
        editor_.activeScenePath = "assets/scenes/temple_courtyard.json";
        if (!options_.hasCamera) {
            editor_.editorCamPos = kDemoCamPos;
            editor_.editorCamYaw = kDemoCamYaw;
            editor_.editorCamPitch = kDemoCamPitch;
        }
    } else {
        buildBlankScene(registry_, assets_, settings_);
        editor_.activeScenePath.clear();
        if (!options_.hasCamera) {
            editor_.editorCamPos = kBlankCamPos;
            editor_.editorCamYaw = kBlankCamYaw;
            editor_.editorCamPitch = kBlankCamPitch;
        }
    }

    // Regenerate any dirty terrain meshes & foliage scatter caches loaded from JSON.
    registry_.each<TerrainComponent>([this](EntityId id, TerrainComponent& ter) {
        if (ter.dirty || ter.heights.empty()) regenerateTerrainEntity(id);
    });
    scatterAllDirtyFoliage();
    undoStack_.clear();

    // Set a cinematic hero framing only from a dedicated non-player scene camera.
    // Player entities store their transform at their feet (plus eyeHeight offset in Play).
    registry_.each<CameraComponent>([this](EntityId id, const CameraComponent& cam) {
        if (!cam.primary) return;
        if (registry_.has<PlayerControllerComponent>(id)) return;
        if (const auto* tf = registry_.tryGet<TransformComponent>(id)) {
            if (!options_.hasCamera) {
                editor_.editorCamPos = tf->position;
                const glm::vec3 fwd = tf->forward();
                editor_.editorCamPitch = std::asin(std::clamp(fwd.y, -0.99f, 0.99f));
                editor_.editorCamYaw = std::atan2(-fwd.x, -fwd.z);
            }
        }
    });

    registry_.updateHierarchy();
    registry_.snapshotPrevTransforms();
    if (options_.noRt) {
        settings_.rayTracingEnabled = false;
        settings_.rtShadows = false;
        settings_.rtReflections = false;
        settings_.rtGi = false;
    }
}

EntityId Application::ensurePlayerEntity() {
    EntityId found = kInvalidEntity;
    registry_.each<PlayerControllerComponent>([&found](EntityId id, const PlayerControllerComponent&) {
        if (found == kInvalidEntity) found = id;
    });

    if (found != kInvalidEntity) return found;

    found = registry_.createEntity("Player");
    auto& tf = registry_.get<TransformComponent>(found);
    if (voxelWorld_ && voxelWorld_->isActive()) {
        tf.position = voxelWorld_->getSpawnPoint();
        tf.rotation = glm::angleAxis(0.25f, glm::vec3(0.0f, 1.0f, 0.0f));
    } else {
        tf.position = editor_.editorCamPos - glm::vec3(0.0f, 1.62f, 0.0f);
        tf.position.y = std::max(tf.position.y, 0.2f);
        tf.rotation = glm::angleAxis(editor_.editorCamYaw, glm::vec3(0.0f, 1.0f, 0.0f));
    }
    tf.dirty = true;
    registry_.add<PlayerControllerComponent>(found);
    auto& cam = registry_.add<CameraComponent>(found);
    cam.fovDeg = 62.0f;
    cam.primary = true;
    return found;
}

void Application::enterPlayMode() {
    if (editor_.isPlaying) return;
    playSnapshotJson_ = SceneSerializer::serializeToString(registry_, settings_);
    activePlayer_ = ensurePlayerEntity();
    if (const auto* tf = registry_.tryGet<TransformComponent>(activePlayer_)) {
        const glm::vec3 fwd = tf->forward();
        playerYaw_ = std::atan2(-fwd.x, -fwd.z);
        playerPitch_ = std::asin(std::clamp(fwd.y, -0.99f, 0.99f));
    }
    if (physics_) {
        physics_->beginPlay(registry_, assets_);
    }
    editor_.isPlaying = true;
    editor_.isPaused = false;
    editor_.requestPlay = false;
    cameraTeleported_ = true;

    const bool autoScreenshot = !options_.screenshotPath.empty();
    if (!autoScreenshot) {
        window_.setCursorLocked(true);
        editor_.cursorLocked = true;
    }
    editor_.statusMessage = "Play mode active (Esc to release cursor, LMB to launch sphere)";
    HELIOS_INFO("App", "Entered Play mode");
}

void Application::exitPlayMode() {
    if (!editor_.isPlaying) return;
    if (physics_) {
        physics_->endPlay();
    }
    if (scripting_) {
        scripting_->debugAbort();
        scripting_->debugCopyState(editor_.scriptDebugger);
    }
    wasDebugPaused_ = false;
    window_.setCursorLocked(false);
    editor_.cursorLocked = false;
    editor_.isPlaying = false;
    editor_.isPaused = false;
    editor_.requestStop = false;

    if (!playSnapshotJson_.empty() && (!voxelWorld_ || !voxelWorld_->isActive())) {
        SceneSerializer::deserializeFromString(playSnapshotJson_, registry_, settings_);
        playSnapshotJson_.clear();
    } else {
        playSnapshotJson_.clear();
    }
    if (editor_.selectedEntity != kInvalidEntity && !registry_.isAlive(editor_.selectedEntity)) {
        editor_.selectedEntity = kInvalidEntity;
    }
    if (renderer_) {
        renderer_->resetTemporalHistory();
    }
    activePlayer_ = kInvalidEntity;
    cameraTeleported_ = true;
    editor_.statusMessage = "Stopped - scene restored";
    HELIOS_INFO("App", "Exited Play mode and restored snapshot");
}

void Application::newEmptyScene() {
    if (editor_.isPlaying) exitPlayMode();
    if (renderer_) renderer_->waitIdle();
    if (voxelWorld_ && voxelWorld_->isActive()) voxelWorld_->shutdown(registry_, physics_.get());
    editor_.voxelWorldActive = false;
    activePlayer_ = kInvalidEntity;
    scriptPlayerControlEnabled_ = true;
    scriptSuppressDefaultLmb_ = false;
    scriptCamOverride_ = false;
    scriptCamRoll_ = 0.0f;
    cameraShake_ = CameraShakeState{};
    frameHudItems_.clear();
    undoStack_.clear();
    syncUndoEditorState();
    options_.scenePath.clear();
    options_.startDemo = false;
    options_.startValley = false;
    options_.startVoxel = false;
    options_.hasCamera = false;
    options_.hasTimeOfDay = false;

    registry_.clear();
    buildBlankScene(registry_, assets_, settings_);
    registry_.updateHierarchy();
    registry_.snapshotPrevTransforms();

    editor_.activeScenePath.clear();
    editor_.selectedEntity = kInvalidEntity;
    editor_.editorCamPos = {0.0f, 3.2f, 9.5f};
    editor_.editorCamYaw = 0.0f;
    editor_.editorCamPitch = -0.22f;
    editor_.requestNewEmptyScene = false;
    editor_.statusMessage = "New blank scene ready";

    if (renderer_) {
        if (assets_.version != uploadedAssetVersion_) {
            renderer_->uploadAssets(assets_);
            uploadedAssetVersion_ = assets_.version;
        }
        lastSunTimeOfDay_ = settings_.timeOfDay;
        lastSunAzimuth_ = settings_.sunAzimuth;
        renderer_->rebuildIBL();
        renderer_->resetTemporalHistory();
    }
    cameraTeleported_ = true;
}

void Application::resetScene() {
    if (editor_.isPlaying) exitPlayMode();
    options_.scenePath.clear();
    options_.startDemo = true;
    options_.startValley = false;
    options_.startVoxel = false;
    options_.hasCamera = false;
    options_.hasTimeOfDay = false;
    loadDefaultOrRequestedScene();
    if (renderer_) {
        renderer_->uploadAssets(assets_);
        uploadedAssetVersion_ = assets_.version;
        lastSunTimeOfDay_ = settings_.timeOfDay;
        lastSunAzimuth_ = settings_.sunAzimuth;
        renderer_->rebuildIBL();
        renderer_->resetTemporalHistory();
    }
    if (physics_) physics_->setWaterLevel(settings_.waterLevel);
    editor_.selectedEntity = kInvalidEntity;
    editor_.requestResetScene = false;
    editor_.statusMessage = "Loaded Temple Courtyard demo";
    cameraTeleported_ = true;
}

void Application::loadValleyScene() {
    if (editor_.isPlaying) exitPlayMode();
    options_.scenePath.clear();
    options_.startDemo = false;
    options_.startValley = true;
    options_.startVoxel = false;
    options_.hasCamera = false;
    options_.hasTimeOfDay = false;
    loadDefaultOrRequestedScene();
    if (renderer_) {
        renderer_->uploadAssets(assets_);
        uploadedAssetVersion_ = assets_.version;
        lastSunTimeOfDay_ = settings_.timeOfDay;
        lastSunAzimuth_ = settings_.sunAzimuth;
        renderer_->rebuildIBL();
        renderer_->resetTemporalHistory();
    }
    if (physics_) physics_->setWaterLevel(settings_.waterLevel);
    editor_.selectedEntity = kInvalidEntity;
    editor_.requestOpenValley = false;
    editor_.statusMessage = "Loaded Sunlit Valley demo";
    cameraTeleported_ = true;
}

bool Application::loadVoxelWorld(const std::string& configPath, bool hasSeed, uint32_t seed, bool hasDist, int renderDist) {
    if (editor_.isPlaying) exitPlayMode();
    options_.scenePath.clear();
    options_.startDemo = false;
    options_.startValley = false;
    options_.startVoxel = true;
    if (!configPath.empty()) options_.worldConfigPath = configPath;
    options_.hasCamera = false;
    options_.hasTimeOfDay = false;
    loadDefaultOrRequestedScene();
    if (!voxelWorld_ || !voxelWorld_->isActive()) {
        editor_.requestOpenVoxel = false;
        editor_.statusMessage = "Failed to load Voxel Open World";
        return false;
    }
    if (hasSeed || hasDist) {
        const uint32_t useSeed = hasSeed ? seed : editor_.voxelSeed;
        const int useDist = hasDist ? renderDist : editor_.voxelRenderDistance;
        voxelWorld_->regenerate(useSeed, useDist, editor_.voxelGreedyMeshing, editor_.voxelAoStrength, registry_, assets_, physics_.get());
    }
    if (renderer_) {
        renderer_->uploadAssets(assets_);
        uploadedAssetVersion_ = assets_.version;
        lastSunTimeOfDay_ = settings_.timeOfDay;
        lastSunAzimuth_ = settings_.sunAzimuth;
        renderer_->rebuildIBL();
        renderer_->resetTemporalHistory();
    }
    if (physics_) physics_->setWaterLevel(settings_.waterLevel);
    editor_.selectedEntity = kInvalidEntity;
    editor_.requestOpenVoxel = false;
    editor_.statusMessage = "Loaded Voxel Open World";
    cameraTeleported_ = true;
    return true;
}

void Application::pushVoxelHud(const CameraState& cam) {
    if (!voxelWorld_ || !voxelWorld_->isActive()) return;
    const float topY = editor_.runtimeMode ? 0.018f : 0.095f;
    // Compact top-left biome/coords badge (positioned clear of Editor viewport badge)
    {
        HudItem bg;
        bg.isText = false;
        bg.x = 0.015f; bg.y = topY; bg.w = 0.39f; bg.h = 0.072f;
        bg.color = glm::vec4(0.06f, 0.07f, 0.09f, 0.72f);
        frameHudItems_.push_back(std::move(bg));

        HudItem title;
        title.isText = true;
        title.x = 0.025f; title.y = topY + 0.010f;
        title.color = glm::vec4(0.95f, 0.72f, 0.25f, 1.0f);
        title.scale = 1.0f;
        title.text = "VOXEL WORLD  |  " + (editor_.voxelBiomeName.empty() ? std::string("Meadow") : editor_.voxelBiomeName);
        frameHudItems_.push_back(std::move(title));

        HudItem info;
        info.isText = true;
        info.x = 0.025f; info.y = topY + 0.039f;
        info.color = glm::vec4(0.86f, 0.89f, 0.94f, 0.95f);
        info.scale = 0.88f;
        info.text = std::format("XYZ {:.1f} {:.1f} {:.1f}  |  Chunks {}  |  Greedy {:.0f}%",
            cam.position.x, cam.position.y, cam.position.z,
            editor_.voxelLoadedChunks, editor_.voxelGreedyReductionPct);
        frameHudItems_.push_back(std::move(info));
    }

    // Bottom hotbar (1-9) positioned cleanly above the Editor Play hint pill
    const auto hotbar = voxelWorld_->getHotbarNames();
    const size_t slotCount = std::min<size_t>(hotbar.size(), 9);
    if (slotCount == 0) return;
    constexpr float kSlotW = 0.088f;
    constexpr float kGap = 0.006f;
    const float totalW = slotCount * kSlotW + (slotCount - 1) * kGap;
    const float startX = 0.5f - totalW * 0.5f;
    const float y = editor_.runtimeMode ? 0.895f : 0.810f;
    const float h = 0.070f;
    auto friendlySlot = [](const std::string& raw) -> std::string {
        const std::string low = toLower(raw);
        if (low.find("grass") != std::string::npos) return "Grass";
        if (low.find("dirt") != std::string::npos) return "Dirt";
        if (low.find("cobble") != std::string::npos) return "Cobble";
        if (low.find("stone") != std::string::npos && low.find("glow") == std::string::npos) return "Stone";
        if (low.find("sand") != std::string::npos) return "Sand";
        if (low.find("plank") != std::string::npos) return "Plank";
        if (low.find("log") != std::string::npos || low.find("wood") != std::string::npos) return "Log";
        if (low.find("leaf") != std::string::npos || low.find("leaves") != std::string::npos) return "Leaf";
        if (low.find("glass") != std::string::npos) return "Glass";
        if (low.find("glow") != std::string::npos || low.find("lantern") != std::string::npos) return "Glow";
        std::string s = raw;
        if (s.size() > 6) s = s.substr(0, 6);
        if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
        return s;
    };
    for (size_t i = 0; i < slotCount; ++i) {
        const bool selected = (static_cast<uint32_t>(i + 1) == editor_.voxelSelectedBlock);
        HudItem box;
        box.isText = false;
        box.x = startX + static_cast<float>(i) * (kSlotW + kGap);
        box.y = y;
        box.w = kSlotW;
        box.h = h;
        box.color = selected ? glm::vec4(0.90f, 0.66f, 0.23f, 0.90f) : glm::vec4(0.08f, 0.09f, 0.11f, 0.74f);
        frameHudItems_.push_back(box);

        HudItem lbl;
        lbl.isText = true;
        lbl.x = box.x + 0.008f;
        lbl.y = box.y + 0.020f;
        lbl.color = selected ? glm::vec4(0.08f, 0.06f, 0.03f, 1.0f) : glm::vec4(0.92f, 0.94f, 0.96f, 0.95f);
        lbl.scale = 0.85f;
        lbl.text = std::to_string(i + 1) + " " + friendlySlot(hotbar[i]);
        frameHudItems_.push_back(std::move(lbl));
    }
}

void Application::syncUndoEditorState() {
    editor_.undoCount = undoStack_.undoCount();
    editor_.redoCount = undoStack_.redoCount();
    editor_.undoLabel = undoStack_.undoLabel();
    editor_.redoLabel = undoStack_.redoLabel();
}

void Application::undo() {
    if (voxelWorld_ && voxelWorld_->isActive()) {
        editor_.statusMessage = "Undo/Redo is disabled during live voxel streaming";
        return;
    }
    if (editor_.isPlaying) exitPlayMode();
    if (undoStack_.undo(registry_, settings_)) {
        registry_.each<TerrainComponent>([this](EntityId id, TerrainComponent& ter) {
            if (ter.dirty || ter.heights.empty()) regenerateTerrainEntity(id);
        });
        scatterAllDirtyFoliage();
        if (editor_.selectedEntity != kInvalidEntity && !registry_.isAlive(editor_.selectedEntity)) {
            editor_.selectedEntity = kInvalidEntity;
        }
        if (renderer_) {
            renderer_->rebuildIBL();
            renderer_->resetTemporalHistory();
        }
        editor_.statusMessage = "Undo applied";
    }
    syncUndoEditorState();
}

void Application::redo() {
    if (voxelWorld_ && voxelWorld_->isActive()) {
        editor_.statusMessage = "Undo/Redo is disabled during live voxel streaming";
        return;
    }
    if (editor_.isPlaying) exitPlayMode();
    if (undoStack_.redo(registry_, settings_)) {
        registry_.each<TerrainComponent>([this](EntityId id, TerrainComponent& ter) {
            if (ter.dirty || ter.heights.empty()) regenerateTerrainEntity(id);
        });
        scatterAllDirtyFoliage();
        if (editor_.selectedEntity != kInvalidEntity && !registry_.isAlive(editor_.selectedEntity)) {
            editor_.selectedEntity = kInvalidEntity;
        }
        if (renderer_) {
            renderer_->rebuildIBL();
            renderer_->resetTemporalHistory();
        }
        editor_.statusMessage = "Redo applied";
    }
    syncUndoEditorState();
}

bool Application::regenerateTerrainEntity(EntityId id) {
    auto* ter = registry_.tryGet<TerrainComponent>(id);
    if (!ter) return false;
    generateTerrainHeights(*ter);
    std::string meshName = "Terrain_" + std::to_string(id);
    if (auto* mr = registry_.tryGet<MeshRendererComponent>(id)) {
        if (!mr->meshName.empty()) meshName = mr->meshName;
        else mr->meshName = meshName;
    } else {
        auto& addedMr = registry_.add<MeshRendererComponent>(id);
        addedMr.meshName = meshName;
        addedMr.materialName = "MediterraneanTerrain";
        addedMr.castShadows = ter->castShadows;
        addedMr.visible = true;
    }
    MeshData mesh = buildTerrainMesh(*ter, meshName);
    const uint32_t mIdx = assets_.addMesh(std::move(mesh));
    if (auto* mr = registry_.tryGet<MeshRendererComponent>(id)) {
        mr->meshHandle = mIdx + 1;
        const int32_t mtIdx = assets_.findMaterialIndex(mr->materialName);
        if (mtIdx >= 0) mr->materialHandle = static_cast<uint32_t>(mtIdx + 1);
    }
    ter->dirty = false;
    return true;
}

bool Application::scatterFoliageEntity(EntityId id) {
    auto* fol = registry_.tryGet<FoliageComponent>(id);
    if (!fol) return false;
    scatterFoliage(*fol, registry_);
    fol->dirty = false;
    ++fol->gpuVersion;
    return true;
}

void Application::scatterAllDirtyFoliage() {
    registry_.each<FoliageComponent>([this](EntityId id, FoliageComponent& fol) {
        if (fol.dirty || fol.instances.empty()) {
            scatterFoliageEntity(id);
        }
    });
}

bool Application::triggerExportGame(const std::string& outDir, const std::string& title) {
    namespace fs = std::filesystem;
    const std::string safeOut = outDir.empty() ? "dist/HeliosGame" : outDir;
    const std::string safeTitle = title.empty() ? "Helios Game" : title;
    const std::string tempScene = (fs::path(safeOut) / "_export_scene.json").string();
    if (!SceneSerializer::saveToFile(tempScene, registry_, settings_)) {
        editor_.statusMessage = "Export failed: could not save scene";
        return false;
    }
    std::string scriptPath;
    for (const std::string& cand : {"scripts/export_game.ps1", "../scripts/export_game.ps1", "../../scripts/export_game.ps1"}) {
        if (fs::exists(cand)) { scriptPath = cand; break; }
    }
    if (scriptPath.empty()) {
        editor_.statusMessage = "Export failed: scripts/export_game.ps1 not found";
        return false;
    }
    const std::string cmd = "powershell -NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath +
        "\" -Scene \"" + tempScene + "\" -OutDir \"" + safeOut + "\" -Title \"" + safeTitle + "\" -SkipBuild -Json";
    const int rc = std::system(cmd.c_str());
    std::error_code ec;
    fs::remove(tempScene, ec);
    editor_.statusMessage = (rc == 0) ? ("Exported standalone game to " + safeOut) : ("Game export failed (code " + std::to_string(rc) + ")");
    return rc == 0;
}

std::string Application::runPlaytestAuditJson() {
    using json = nlohmann::json;
    json issues = json::array();
    json warnings = json::array();

    // Locate optional terrain for ground height sanity checks.
    const TerrainComponent* terrain = nullptr;
    glm::vec3 terrainOrigin(0.0f);
    registry_.each<TerrainComponent>([&](EntityId id, const TerrainComponent& t) {
        if (!terrain && !t.heights.empty()) {
            terrain = &t;
            if (const auto* tf = registry_.tryGet<TransformComponent>(id)) terrainOrigin = tf->worldPosition();
        }
    });

    for (EntityId id : registry_.entities()) {
        const std::string name = registry_.getName(id);
        if (const auto* tf = registry_.tryGet<TransformComponent>(id)) {
            const glm::vec3 p = tf->position;
            const glm::vec3 s = tf->scale;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                !std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z) ||
                s.x <= 0.0f || s.y <= 0.0f || s.z <= 0.0f) {
                issues.push_back(name + ": invalid/NaN transform or non-positive scale");
            }
        }
        if (const auto* mr = registry_.tryGet<MeshRendererComponent>(id)) {
            if (!mr->meshName.empty() && assets_.findMeshIndex(mr->meshName) < 0) {
                issues.push_back(name + ": missing mesh '" + mr->meshName + "'");
            }
            if (!mr->materialName.empty() && assets_.findMaterialIndex(mr->materialName) < 0) {
                issues.push_back(name + ": missing material '" + mr->materialName + "'");
            }
        }
        if (const auto* sc = registry_.tryGet<ScriptComponent>(id)) {
            if (!sc->scriptPath.empty() && !std::filesystem::exists(resolveAssetPath(sc->scriptPath))) {
                issues.push_back(name + ": missing script '" + sc->scriptPath + "'");
            }
            if (sc->errorState) {
                issues.push_back(name + ": Luau script runtime error: " + sc->lastError);
            }
        }
        if (const auto* rb = registry_.tryGet<RigidBodyComponent>(id)) {
            if (rb->type == RigidBodyType::Dynamic) {
                if (const auto* tf = registry_.tryGet<TransformComponent>(id)) {
                    const glm::vec3 wp = tf->worldPosition();
                    float gap = 0.0f;
                    bool hasFloor = false;
                    if (physics_ && editor_.isPlaying) {
                        const RaycastHit hit = physics_->raycast(wp, glm::vec3(0.0f, -1.0f, 0.0f), 25.0f);
                        if (hit.hit) { gap = hit.distance; hasFloor = true; }
                    } else if (terrain) {
                        gap = wp.y - sampleTerrainHeight(*terrain, terrainOrigin, wp.x, wp.z);
                        hasFloor = true;
                    }
                    if (!hasFloor) warnings.push_back(name + ": dynamic prop has no floor detected below");
                    else if (gap > 6.0f) warnings.push_back(name + ": dynamic prop floating " + std::to_string(gap) + "m above ground");
                    else if (gap < -1.0f) issues.push_back(name + ": dynamic prop sunken below ground");
                }
            }
        }
    }

    const CameraState cam = buildActiveCameraState();
    if (terrain) {
        const float ty = sampleTerrainHeight(*terrain, terrainOrigin, cam.position.x, cam.position.z);
        if (cam.position.y < ty + 0.05f) {
            issues.push_back("Active camera is below terrain surface");
        }
    }
    if (stats_.vramUsedMB > 8192.0f) {
        warnings.push_back("VRAM usage high (> 8 GB)");
    }

    const bool passed = issues.empty();
    json report{
        {"passed", passed},
        {"issues", issues},
        {"warnings", warnings},
        {"entityCount", registry_.entityCount()},
        {"fps", stats_.fps},
        {"gpuMs", stats_.gpuTimeMs},
        {"vramUsedMB", stats_.vramUsedMB},
        {"rtEnabled", stats_.rtEnabled},
        {"foliageInstances", stats_.foliageInstances},
        {"skinnedEntities", stats_.skinnedEntities}
    };
    return report.dump();
}

void Application::saveScene(const std::string& path) {
    const std::string target = path.empty() ? "assets/scenes/untitled.json" : path;
    if (SceneSerializer::saveToFile(target, registry_, settings_)) {
        editor_.activeScenePath = target;
        editor_.statusMessage = "Saved " + target;
    } else {
        editor_.statusMessage = "Failed to save " + target;
    }
    editor_.requestSaveScene = false;
}

void Application::loadScene(const std::string& path) {
    if (path.empty()) {
        editor_.requestLoadScene = false;
        return;
    }
    if (editor_.isPlaying) exitPlayMode();
    if (renderer_) renderer_->waitIdle();
    if (voxelWorld_ && voxelWorld_->isActive()) voxelWorld_->shutdown(registry_, physics_.get());
    editor_.voxelWorldActive = false;
    activePlayer_ = kInvalidEntity;
    scriptPlayerControlEnabled_ = true;
    scriptSuppressDefaultLmb_ = false;
    scriptCamOverride_ = false;
    scriptCamRoll_ = 0.0f;
    cameraShake_ = CameraShakeState{};
    frameHudItems_.clear();
    const std::string resolved = resolveAssetPath(path);
    {
        namespace fs = std::filesystem;
        const fs::path modelsDir = fs::path(resolved).parent_path().parent_path() / "models";
        if (fs::exists(modelsDir) && fs::is_directory(modelsDir)) {
            for (const auto& entry : fs::directory_iterator(modelsDir)) {
                if (!entry.is_regular_file()) continue;
                const std::string ext = toLower(entry.path().extension().string());
                if (ext == ".glb" || ext == ".gltf") {
                    loadGltfIntoAssetLibrary(entry.path().string(), assets_);
                }
            }
        }
    }
    if (SceneSerializer::loadFromFile(resolved, registry_, settings_)) {
        registry_.each<MeshRendererComponent>([&](EntityId, MeshRendererComponent& mr) {
            if (mr.materialName.empty() || mr.materialName == "__gltf__") {
                if (const MeshData* md = assets_.findMesh(mr.meshName); md && !md->materialName.empty()) {
                    mr.materialName = md->materialName;
                }
            }
        });
        options_.startDemo = false;
        options_.startValley = false;
        options_.startVoxel = false;
        options_.scenePath = resolved;
        undoStack_.clear();
        syncUndoEditorState();
        editor_.activeScenePath = resolved;
        editor_.selectedEntity = kInvalidEntity;
        editor_.statusMessage = "Loaded " + resolved;
        registry_.each<TerrainComponent>([this](EntityId id, TerrainComponent& ter) {
            if (ter.dirty || ter.heights.empty()) regenerateTerrainEntity(id);
        });
        scatterAllDirtyFoliage();
        if (renderer_) {
            renderer_->uploadAssets(assets_);
            uploadedAssetVersion_ = assets_.version;
            renderer_->rebuildIBL();
            renderer_->resetTemporalHistory();
        }
        if (physics_) physics_->setWaterLevel(settings_.waterLevel);
        cameraTeleported_ = true;
    } else {
        editor_.statusMessage = "Failed to load " + resolved;
    }
    editor_.requestLoadScene = false;
}

void Application::handleShortcuts() {
    if (window_.wasKeyPressed(GLFW_KEY_F11)) {
        window_.toggleFullscreen();
    }
    if (window_.wasKeyPressed(GLFW_KEY_F5)) {
        if (editor_.isPlaying) exitPlayMode();
        else enterPlayMode();
    }

    const bool ctrl = window_.isKeyDown(GLFW_KEY_LEFT_CONTROL) || window_.isKeyDown(GLFW_KEY_RIGHT_CONTROL);
    const bool shift = window_.isKeyDown(GLFW_KEY_LEFT_SHIFT) || window_.isKeyDown(GLFW_KEY_RIGHT_SHIFT);
    const bool wantTextInput = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
    auto& dbg = editor_.scriptDebugger;

    // Script debugger shortcuts: F6 pause/resume, F7 step into, F8 step over,
    // Shift+F8 step out, F9 toggle breakpoint at the paused line.
    if (scripting_ && !wantTextInput && !editor_.runtimeMode) {
        if (window_.wasKeyPressed(GLFW_KEY_F6) && (editor_.isPlaying || scripting_->debugIsPaused())) {
            if (scripting_->debugIsPaused()) dbg.requestContinue = true;
            else dbg.requestPause = true;
        }
        if (window_.wasKeyPressed(GLFW_KEY_F7) && scripting_->debugIsPaused()) {
            dbg.requestStepInto = true;
        }
        if (window_.wasKeyPressed(GLFW_KEY_F8) && scripting_->debugIsPaused()) {
            if (shift) dbg.requestStepOut = true;
            else dbg.requestStepOver = true;
        }
        if (window_.wasKeyPressed(GLFW_KEY_F9) && scripting_->debugIsPaused() && !dbg.pausedScript.empty() && dbg.pausedLine > 0) {
            bool removed = false;
            for (auto it = dbg.breakpoints.begin(); it != dbg.breakpoints.end(); ++it) {
                if (it->script == dbg.pausedScript && it->line == dbg.pausedLine) {
                    dbg.breakpoints.erase(it);
                    removed = true;
                    break;
                }
            }
            if (!removed) {
                dbg.breakpoints.push_back(ScriptBreakpoint{dbg.pausedScript, dbg.pausedLine, true, false});
            }
            editor_.statusMessage = removed
                ? ("Breakpoint removed at " + dbg.pausedScript + ":" + std::to_string(dbg.pausedLine))
                : ("Breakpoint added at " + dbg.pausedScript + ":" + std::to_string(dbg.pausedLine));
        }
    }

    // Consume script debugger UI requests.
    {
        const bool reqAbort = dbg.requestAbort;
        const bool reqPause = dbg.requestPause;
        const bool reqContinue = dbg.requestContinue;
        const bool reqStepInto = dbg.requestStepInto;
        const bool reqStepOver = dbg.requestStepOver;
        const bool reqStepOut = dbg.requestStepOut;
        const bool reqClearErrors = dbg.requestClearErrors;
        dbg.requestAbort = false;
        dbg.requestPause = false;
        dbg.requestContinue = false;
        dbg.requestStepInto = false;
        dbg.requestStepOver = false;
        dbg.requestStepOut = false;
        dbg.requestClearErrors = false;

        if (scripting_) {
            scripting_->debugSyncBreakpoints(dbg.breakpoints);
            if (reqAbort) {
                scripting_->debugAbort();
                editor_.statusMessage = "Script debugger reset";
            } else {
                if (reqClearErrors) scripting_->debugClearErrors();
                if (reqContinue) {
                    scripting_->debugContinue();
                } else if (reqStepInto) {
                    scripting_->debugStepInto();
                } else if (reqStepOver) {
                    scripting_->debugStepOver();
                } else if (reqStepOut) {
                    scripting_->debugStepOut();
                } else if (reqPause) {
                    scripting_->debugPause();
                }
            }
        }
    }
    if (ctrl && window_.wasKeyPressed(GLFW_KEY_S) && !editor_.isPlaying) {
        saveScene(editor_.activeScenePath);
    }
    if (ctrl && !wantTextInput && !editor_.isPlaying && window_.wasKeyPressed(GLFW_KEY_Z)) {
        if (shift) redo();
        else undo();
    }
    if (ctrl && !wantTextInput && !editor_.isPlaying && window_.wasKeyPressed(GLFW_KEY_Y)) {
        redo();
    }

    if (window_.wasKeyPressed(GLFW_KEY_ESCAPE)) {
        if (editor_.isPlaying && editor_.cursorLocked) {
            window_.setCursorLocked(false);
            editor_.cursorLocked = false;
        }
    }

    // Consume editor requests.
    if (editor_.requestPlay) enterPlayMode();
    if (editor_.requestStop) exitPlayMode();
    if (editor_.requestPause) {
        editor_.isPaused = !editor_.isPaused;
        editor_.requestPause = false;
    }
    if (editor_.requestSaveScene) saveScene(editor_.pendingScenePath.empty() ? editor_.activeScenePath : editor_.pendingScenePath);
    if (editor_.requestLoadScene) loadScene(editor_.pendingScenePath);
    if (editor_.requestNewEmptyScene) newEmptyScene();
    if (editor_.requestResetScene) resetScene();
    if (editor_.requestOpenValley) loadValleyScene();
    if (editor_.requestOpenArena) {
        editor_.requestOpenArena = false;
        loadScene(resolveAssetPath("assets/scenes/arena_starter.json"));
    }
    if (editor_.requestRecoverAutosave) {
        editor_.requestRecoverAutosave = false;
        loadScene(".helios/autosave/autosave_scene.json");
        editor_.statusMessage = "Recovered scene from autosave";
    }
    if (editor_.requestImportGltf) {
        editor_.requestImportGltf = false;
        const std::string path = resolveAssetPath(editor_.pendingGltfPath);
        editor_.pendingGltfPath.clear();
        if (!path.empty() && renderer_) {
            const size_t beforeCount = registry_.entityCount();
            undoStack_.pushSnapshot("Import glTF", registry_, settings_, totalTime_);
            if (renderer_->loadGltf(path, registry_, assets_, kInvalidEntity)) {
                const auto& ents = registry_.entities();
                if (ents.size() > beforeCount) {
                    const EntityId rootId = ents[beforeCount];
                    if (auto* tf = registry_.tryGet<TransformComponent>(rootId)) {
                        tf->position = editor_.editorCamPos + forwardFromYawPitch(editor_.editorCamYaw, editor_.editorCamPitch) * 6.0f;
                        tf->dirty = true;
                    }
                    editor_.selectedEntity = rootId;
                }
                registry_.updateHierarchy();
                uploadedAssetVersion_ = assets_.version;
                syncUndoEditorState();
                editor_.statusMessage = "Imported glTF: " + std::filesystem::path(path).filename().string();
            } else {
                editor_.statusMessage = "Failed to import glTF: " + path;
            }
        }
    }
    if (editor_.requestOpenVoxel) {
        loadVoxelWorld(editor_.voxelConfigPath, false, 0, false, 0);
    }
    if (editor_.requestVoxelRegenerate && voxelWorld_ && voxelWorld_->isActive()) {
        editor_.requestVoxelRegenerate = false;
        if (editor_.isPlaying) exitPlayMode();
        if (renderer_) renderer_->waitIdle();
        voxelWorld_->regenerate(editor_.voxelSeed, editor_.voxelRenderDistance, editor_.voxelGreedyMeshing, editor_.voxelAoStrength, registry_, assets_, physics_.get());
        if (renderer_) {
            renderer_->uploadAssets(assets_);
            uploadedAssetVersion_ = assets_.version;
            renderer_->resetTemporalHistory();
        }
        cameraTeleported_ = true;
        editor_.statusMessage = "Regenerated Voxel Open World";
    }
    if (editor_.requestUndo) { editor_.requestUndo = false; undo(); }
    if (editor_.requestRedo) { editor_.requestRedo = false; redo(); }
    if (editor_.requestBeginUndoEdit) {
        editor_.requestBeginUndoEdit = false;
        undoStack_.beginEdit(editor_.pendingUndoLabel, registry_, settings_);
    }
    if (editor_.requestCommitUndoEdit) {
        editor_.requestCommitUndoEdit = false;
        undoStack_.commitEdit(registry_, settings_);
        syncUndoEditorState();
    }
    if (editor_.requestSavePrefab) {
        editor_.requestSavePrefab = false;
        if (editor_.pendingPrefabEntity != kInvalidEntity && !editor_.pendingPrefabPath.empty()) {
            const bool ok = PrefabSystem::savePrefab(editor_.pendingPrefabPath, registry_, editor_.pendingPrefabEntity);
            editor_.statusMessage = ok ? ("Saved prefab " + editor_.pendingPrefabPath) : "Failed to save prefab";
        }
    }
    if (editor_.requestExportGame) {
        editor_.requestExportGame = false;
        triggerExportGame(editor_.exportGameDir, editor_.exportGameTitle);
    }
    if (editor_.reScatterEntity != kInvalidEntity) {
        const EntityId tid = editor_.reScatterEntity;
        editor_.reScatterEntity = kInvalidEntity;
        scatterFoliageEntity(tid);
    }
    if (editor_.requestScatterAllFoliage) {
        editor_.requestScatterAllFoliage = false;
        scatterAllDirtyFoliage();
    }
    if (editor_.requestReloadShaders && renderer_) {
        renderer_->reloadShaders();
        editor_.requestReloadShaders = false;
        editor_.statusMessage = "Shaders reloaded";
    }
    if (editor_.requestReloadScripts && scripting_) {
        scripting_->reloadAll();
        editor_.requestReloadScripts = false;
        editor_.statusMessage = "Scripts reloaded";
    }
    if (editor_.requestDuplicateSelected && editor_.selectedEntity != kInvalidEntity) {
        undoStack_.pushSnapshot("Duplicate " + registry_.getName(editor_.selectedEntity), registry_, settings_, totalTime_);
        editor_.selectedEntity = registry_.duplicateEntity(editor_.selectedEntity);
        editor_.requestDuplicateSelected = false;
        syncUndoEditorState();
    }
    if (editor_.requestDeleteSelected && editor_.selectedEntity != kInvalidEntity) {
        undoStack_.pushSnapshot("Delete " + registry_.getName(editor_.selectedEntity), registry_, settings_, totalTime_);
        registry_.destroyEntity(editor_.selectedEntity);
        editor_.selectedEntity = kInvalidEntity;
        editor_.requestDeleteSelected = false;
        syncUndoEditorState();
    }
    if (editor_.requestCaptureScreenshot && !editor_.screenshotPath.empty() && renderer_) {
        renderer_->captureNextFrame(editor_.screenshotPath);
        editor_.requestCaptureScreenshot = false;
        editor_.statusMessage = "Capturing screenshot to " + editor_.screenshotPath;
    }
    if (editor_.requestQuit) {
        window_.requestClose();
        editor_.requestQuit = false;
    }
}

void Application::handleDroppedFiles() {
    std::vector<std::string> files = window_.consumeDroppedFiles();
    if (!editor_.droppedFiles.empty()) {
        files.insert(files.end(), editor_.droppedFiles.begin(), editor_.droppedFiles.end());
        editor_.droppedFiles.clear();
    }
    if (files.empty()) return;

    namespace fs = std::filesystem;
    for (const std::string& rawPath : files) {
        const std::string path = resolveAssetPath(rawPath);
        const std::string ext = toLower(fs::path(path).extension().string());

        if (ext == ".json") {
            const std::string lowPath = toLower(path);
            if (lowPath.find(".prefab.json") != std::string::npos) {
                undoStack_.pushSnapshot("Spawn Prefab", registry_, settings_, totalTime_);
                const EntityId spawned = PrefabSystem::instantiatePrefab(path, registry_, assets_, editor_.editorCamPos + forwardFromYawPitch(editor_.editorCamYaw, editor_.editorCamPitch) * 6.0f);
                if (spawned != kInvalidEntity) {
                    editor_.selectedEntity = spawned;
                    editor_.statusMessage = "Spawned prefab: " + fs::path(path).filename().string();
                }
                syncUndoEditorState();
            } else {
                loadScene(path);
            }
        } else if (ext == ".gltf" || ext == ".glb") {
            if (renderer_ && renderer_->loadGltf(path, registry_, assets_, kInvalidEntity)) {
                uploadedAssetVersion_ = assets_.version;
                editor_.statusMessage = "Imported glTF: " + fs::path(path).filename().string();
                HELIOS_INFO("App", "Imported glTF asset: {}", path);
            } else {
                editor_.statusMessage = "Failed to import glTF: " + path;
            }
        } else if (ext == ".luau") {
            EntityId target = editor_.selectedEntity;
            if (target == kInvalidEntity || !registry_.isAlive(target)) {
                target = registry_.createEntity(fs::path(path).stem().string());
                editor_.selectedEntity = target;
            }
            auto& sc = registry_.has<ScriptComponent>(target)
                ? registry_.get<ScriptComponent>(target)
                : registry_.add<ScriptComponent>(target);
            sc.scriptPath = path;
            sc.enabled = true;
            sc.errorState = false;
            if (scripting_) scripting_->reloadScript(path);
            editor_.statusMessage = "Attached script: " + fs::path(path).filename().string();
        } else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".hdr") {
            TextureData tex;
            tex.name = fs::path(path).stem().string();
            int w = 0, h = 0, ch = 0;
            if (ext == ".hdr") {
                float* data = stbi_loadf(path.c_str(), &w, &h, &ch, 4);
                if (data) {
                    tex.width = static_cast<uint32_t>(w);
                    tex.height = static_cast<uint32_t>(h);
                    tex.channels = 4;
                    tex.hdr = true;
                    tex.srgb = false;
                    tex.hdrPixels.assign(data, data + static_cast<size_t>(w) * h * 4);
                    stbi_image_free(data);
                }
            } else {
                stbi_uc* data = stbi_load(path.c_str(), &w, &h, &ch, 4);
                if (data) {
                    tex.width = static_cast<uint32_t>(w);
                    tex.height = static_cast<uint32_t>(h);
                    tex.channels = 4;
                    tex.hdr = false;
                    tex.srgb = true;
                    tex.pixels.assign(data, data + static_cast<size_t>(w) * h * 4);
                    stbi_image_free(data);
                }
            }
            if (tex.width > 0 && tex.height > 0) {
                assets_.addTexture(tex);
                if (renderer_) {
                    renderer_->uploadTexture(tex);
                }
                uploadedAssetVersion_ = assets_.version;
                editor_.statusMessage = "Imported texture: " + fs::path(path).filename().string();
                HELIOS_INFO("App", "Imported texture {} ({}x{})", path, tex.width, tex.height);
            }
        }
    }
}

void Application::updateCameraAndControls(float dt) {
    const glm::vec2 mouseDelta = window_.consumeMouseDelta();
    const float scrollDelta = window_.consumeScrollDelta();

    const bool wantTextInput = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
    const bool rmbDown = window_.isMouseButtonDown(GLFW_MOUSE_BUTTON_RIGHT);

    if (editor_.isPlaying) {
        if (!editor_.cursorLocked && options_.screenshotPath.empty() &&
            editor_.viewportHovered && window_.wasMouseButtonPressed(GLFW_MOUSE_BUTTON_LEFT)) {
            window_.setCursorLocked(true);
            editor_.cursorLocked = true;
        }

        if (editor_.cursorLocked) {
            constexpr float kSensitivity = 0.0022f;
            playerYaw_ -= mouseDelta.x * kSensitivity;
            playerPitch_ = std::clamp(playerPitch_ - mouseDelta.y * kSensitivity, glm::radians(-85.0f), glm::radians(85.0f));
        }

        if (!editor_.isPaused && activePlayer_ != kInvalidEntity && registry_.isAlive(activePlayer_)) {
            glm::vec3 moveInput(0.0f);
            if (!wantTextInput) {
                if (window_.isKeyDown(GLFW_KEY_W)) moveInput.z += 1.0f;
                if (window_.isKeyDown(GLFW_KEY_S)) moveInput.z -= 1.0f;
                if (window_.isKeyDown(GLFW_KEY_D)) moveInput.x += 1.0f;
                if (window_.isKeyDown(GLFW_KEY_A)) moveInput.x -= 1.0f;
            }
            const glm::vec3 flatFwd = glm::normalize(glm::vec3(-std::sin(playerYaw_), 0.0f, -std::cos(playerYaw_)));
            const glm::vec3 flatRight = glm::normalize(glm::cross(flatFwd, glm::vec3(0.0f, 1.0f, 0.0f)));
            glm::vec3 wishDir = flatFwd * moveInput.z + flatRight * moveInput.x;
            if (glm::length(wishDir) > 0.001f) wishDir = glm::normalize(wishDir);

            const bool jump = !wantTextInput && window_.wasKeyPressed(GLFW_KEY_SPACE);
            const bool sprint = !wantTextInput && window_.isKeyDown(GLFW_KEY_LEFT_SHIFT);

            if (physics_ && scriptPlayerControlEnabled_) {
                physics_->updatePlayer(registry_, activePlayer_, wishDir, jump, sprint, dt);
                if (physics_->isPlayerGrounded() && glm::length(wishDir) > 0.1f) {
                    footstepTimer_ -= dt * (sprint ? 1.5f : 1.0f);
                    if (footstepTimer_ <= 0.0f) {
                        footstepTimer_ = 0.44f;
                        if (audio_) audio_->playOneShot("footstep", 0.35f, 0.92f + 0.16f * (static_cast<float>(std::rand()) / RAND_MAX));
                    }
                }
            }

            if (auto* tf = registry_.tryGet<TransformComponent>(activePlayer_)) {
                const glm::quat yawQ = glm::angleAxis(playerYaw_, glm::vec3(0.0f, 1.0f, 0.0f));
                const glm::quat pitchQ = glm::angleAxis(playerPitch_, glm::vec3(1.0f, 0.0f, 0.0f));
                tf->rotation = glm::normalize(yawQ * pitchQ);
                tf->dirty = true;
            }

            // Voxel Open World interactive controls in Play mode: 1-9 hotbar, LMB break, RMB place, G/MMB launch sphere
            const bool voxelActive = voxelWorld_ && voxelWorld_->isActive();
            if (voxelActive && !wantTextInput) {
                for (int k = 0; k < 9; ++k) {
                    if (window_.wasKeyPressed(GLFW_KEY_1 + k)) {
                        editor_.voxelSelectedBlock = static_cast<uint32_t>(k + 1);
                    }
                }
            }

            if (editor_.cursorLocked && voxelActive) {
                const CameraState cam = buildActiveCameraState();
                if (window_.wasMouseButtonPressed(GLFW_MOUSE_BUTTON_LEFT)) {
                    if (voxelWorld_->breakBlock(cam.position, cam.forward, registry_, assets_, physics_.get(), audio_.get())) {
                        if (audio_) audio_->playOneShot("impact_stone", 0.45f, 1.15f);
                    }
                }
                if (window_.wasMouseButtonPressed(GLFW_MOUSE_BUTTON_RIGHT)) {
                    if (auto* ptf = registry_.tryGet<TransformComponent>(activePlayer_)) {
                        if (voxelWorld_->placeBlock(cam.position, cam.forward, editor_.voxelSelectedBlock, ptf->position, registry_, assets_, physics_.get(), audio_.get())) {
                            if (audio_) audio_->playOneShot("impact_wood", 0.42f, 0.96f);
                        }
                    }
                }
                if ((window_.wasMouseButtonPressed(GLFW_MOUSE_BUTTON_MIDDLE) || (!wantTextInput && window_.wasKeyPressed(GLFW_KEY_G))) && physics_) {
                    const glm::vec3 spawnPos = cam.position + cam.forward * 1.1f;
                    physics_->launchSphere(registry_, assets_, spawnPos, cam.forward, 22.0f, 0.32f);
                    if (audio_) audio_->playSpatialOneShot("whoosh", spawnPos, 0.7f, 1.0f);
                }
            } else if (!scriptSuppressDefaultLmb_ && editor_.cursorLocked && window_.wasMouseButtonPressed(GLFW_MOUSE_BUTTON_LEFT) && physics_) {
                // Non-voxel scenes: Left-click launches a physical stone/bronze sphere from camera!
                const CameraState cam = buildActiveCameraState();
                const glm::vec3 spawnPos = cam.position + cam.forward * 1.1f;
                physics_->launchSphere(registry_, assets_, spawnPos, cam.forward, 22.0f, 0.32f);
                if (audio_) {
                    audio_->playSpatialOneShot("whoosh", spawnPos, 0.7f, 1.0f);
                }
            }
        }
        return;
    }

    // Editor free-fly camera: Hold RMB over viewport (or anywhere outside UI text input)
    if (rmbDown && (editor_.viewportHovered || editor_.cursorLocked)) {
        if (!editor_.cursorLocked) {
            window_.setCursorLocked(true);
            editor_.cursorLocked = true;
        }
        constexpr float kSensitivity = 0.0024f;
        editor_.editorCamYaw -= mouseDelta.x * kSensitivity;
        editor_.editorCamPitch = std::clamp(
            editor_.editorCamPitch - mouseDelta.y * kSensitivity,
            glm::radians(-88.0f), glm::radians(88.0f));

        if (std::abs(scrollDelta) > 0.01f) {
            editor_.editorCamSpeed = std::clamp(editor_.editorCamSpeed * (scrollDelta > 0 ? 1.15f : 0.87f), 1.0f, 60.0f);
        }

        const glm::vec3 fwd = forwardFromYawPitch(editor_.editorCamYaw, editor_.editorCamPitch);
        const glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0.0f, 1.0f, 0.0f)));
        const glm::vec3 up(0.0f, 1.0f, 0.0f);

        float speed = editor_.editorCamSpeed;
        if (window_.isKeyDown(GLFW_KEY_LEFT_SHIFT)) speed *= 2.5f;

        if (window_.isKeyDown(GLFW_KEY_W)) editor_.editorCamPos += fwd * speed * dt;
        if (window_.isKeyDown(GLFW_KEY_S)) editor_.editorCamPos -= fwd * speed * dt;
        if (window_.isKeyDown(GLFW_KEY_D)) editor_.editorCamPos += right * speed * dt;
        if (window_.isKeyDown(GLFW_KEY_A)) editor_.editorCamPos -= right * speed * dt;
        if (window_.isKeyDown(GLFW_KEY_E) || window_.isKeyDown(GLFW_KEY_SPACE)) editor_.editorCamPos += up * speed * dt;
        if (window_.isKeyDown(GLFW_KEY_Q) || window_.isKeyDown(GLFW_KEY_LEFT_CONTROL)) editor_.editorCamPos -= up * speed * dt;
    } else if (!rmbDown && editor_.cursorLocked) {
        window_.setCursorLocked(false);
        editor_.cursorLocked = false;
    }

    // Viewport picking request from Editor UI
    if (editor_.viewportPickRequested && renderer_) {
        editor_.viewportPickRequested = false;
        const CameraState cam = buildActiveCameraState();
        const EntityId picked = renderer_->pickEntity(
            static_cast<int>(editor_.viewportPickCoords.x),
            static_cast<int>(editor_.viewportPickCoords.y),
            registry_, cam, editor_);
        editor_.selectedEntity = picked;
    }
}

CameraState Application::buildActiveCameraState() const {
    CameraState cam;
    if (options_.hasCamera) {
        cam.position = options_.camPos;
        cam.yaw = glm::radians(options_.camYawDeg);
        cam.pitch = glm::radians(options_.camPitchDeg);
        cam.forward = forwardFromYawPitch(cam.yaw, cam.pitch);
        cam.fovDeg = 58.0f;
        cam.nearPlane = 0.1f;
        cam.farPlane = 500.0f;
    } else if (editor_.isPlaying && scriptCamOverride_) {
        cam.position = scriptCamPos_;
        cam.yaw = scriptCamYaw_;
        cam.pitch = scriptCamPitch_;
        cam.forward = forwardFromYawPitch(scriptCamYaw_, scriptCamPitch_);
        cam.fovDeg = scriptCamFov_;
        cam.nearPlane = 0.1f;
        cam.farPlane = 500.0f;
    } else if (editor_.isPlaying && activePlayer_ != kInvalidEntity && registry_.isAlive(activePlayer_)) {
        if (const auto* tf = registry_.tryGet<TransformComponent>(activePlayer_)) {
            const auto* pc = registry_.tryGet<PlayerControllerComponent>(activePlayer_);
            const float eye = pc ? pc->eyeHeight : 1.62f;
            cam.position = tf->position + glm::vec3(0.0f, eye, 0.0f);
            cam.yaw = playerYaw_;
            cam.pitch = playerPitch_;
            cam.forward = forwardFromYawPitch(playerYaw_, playerPitch_);
        }
        if (const auto* cc = registry_.tryGet<CameraComponent>(activePlayer_)) {
            cam.fovDeg = cc->fovDeg;
            cam.nearPlane = cc->nearPlane;
            cam.farPlane = cc->farPlane;
        }
    } else {
        cam.position = editor_.editorCamPos;
        cam.yaw = editor_.editorCamYaw;
        cam.pitch = editor_.editorCamPitch;
        cam.forward = forwardFromYawPitch(editor_.editorCamYaw, editor_.editorCamPitch);
        cam.fovDeg = 55.0f;
        cam.nearPlane = 0.1f;
        cam.farPlane = 450.0f;
    }
    cam.up = glm::vec3(0.0f, 1.0f, 0.0f);
    if (editor_.isPlaying && scriptCamOverride_ && !options_.hasCamera && std::abs(scriptCamRoll_) > 1e-4f) {
        cam.up = glm::normalize(glm::vec3(
            glm::rotate(glm::mat4(1.0f), scriptCamRoll_, cam.forward) * glm::vec4(0.0f, 1.0f, 0.0f, 0.0f)));
    }
    if (cameraShake_.elapsed < cameraShake_.duration && cameraShake_.intensity > 1e-4f) {
        const float remain = 1.0f - (cameraShake_.elapsed / std::max(cameraShake_.duration, 0.001f));
        const float amp = cameraShake_.intensity * remain * remain;
        const float t = cameraShake_.elapsed * cameraShake_.frequency;
        cam.position.x += std::sin(t * 1.13f) * amp * 0.08f;
        cam.position.y += std::cos(t * 1.47f) * amp * 0.08f;
        cam.yaw += std::sin(t * 0.91f) * amp * 0.006f;
        cam.pitch += std::cos(t * 1.29f) * amp * 0.006f;
        cam.forward = forwardFromYawPitch(cam.yaw, cam.pitch);
    }
    cam.teleported = cameraTeleported_;
    return cam;
}

void Application::logBenchmarkSummary() const {
    if (frameTimesMs_.empty()) return;
    std::vector<float> sorted = frameTimesMs_;
    std::sort(sorted.begin(), sorted.end());
    const double sum = std::accumulate(sorted.begin(), sorted.end(), 0.0);
    const float avgMs = static_cast<float>(sum / static_cast<double>(sorted.size()));
    const float avgFps = (avgMs > 0.001f) ? 1000.0f / avgMs : 0.0f;
    const size_t p99Idx = std::min(sorted.size() - 1, static_cast<size_t>(sorted.size() * 0.99));
    const float p99Ms = sorted[p99Idx];
    const float minMs = sorted.front();
    const float maxMs = sorted.back();

    // Steady-state window skips first 30 frames of recorded data (or 25 warmup frames past the initial 5).
    float steadyAvgMs = avgMs;
    float steadyP99Ms = p99Ms;
    const size_t steadyStart = (frameTimesMs_.size() > 60) ? 25 : 0;
    if (steadyStart > 0) {
        std::vector<float> steady(frameTimesMs_.begin() + steadyStart, frameTimesMs_.end());
        std::sort(steady.begin(), steady.end());
        const double sSum = std::accumulate(steady.begin(), steady.end(), 0.0);
        steadyAvgMs = static_cast<float>(sSum / static_cast<double>(steady.size()));
        steadyP99Ms = steady[std::min(steady.size() - 1, static_cast<size_t>(steady.size() * 0.99))];
    }
    const float steadyAvgFps = (steadyAvgMs > 0.001f) ? 1000.0f / steadyAvgMs : 0.0f;

    HELIOS_INFO("Benchmark", "========================================================");
    HELIOS_INFO("Benchmark", "GPU: {}", editor_.gpuName);
    HELIOS_INFO("Benchmark", "Frames: {} | Output: {}x{} | Render: {}x{}",
        frameCount_, stats_.outputWidth, stats_.outputHeight, stats_.renderWidth, stats_.renderHeight);
    HELIOS_INFO("Benchmark", "Avg FPS: {:.2f} | Avg Frame: {:.2f} ms | Min: {:.2f} ms | P99: {:.2f} ms | Max: {:.2f} ms",
        avgFps, avgMs, minMs, p99Ms, maxMs);
    HELIOS_INFO("Benchmark", "Steady FPS: {:.2f} | Steady Avg: {:.2f} ms | Steady P99: {:.2f} ms",
        steadyAvgFps, steadyAvgMs, steadyP99Ms);
    HELIOS_INFO("Benchmark", "Last Frame CPU: {:.2f} ms | GPU: {:.2f} ms | DrawCalls: {} (Culled: {}) | Tris: {} | Entities: {} | VRAM: {:.1f} MB",
        stats_.cpuTimeMs, stats_.gpuTimeMs, stats_.drawCalls, stats_.culledDrawCalls,
        stats_.triangleCount, stats_.entityCount, stats_.vramUsedMB);
    for (const auto& [passName, ms] : stats_.passTimingsMs) {
        HELIOS_INFO("Benchmark", "  Pass {:<24}: {:.3f} ms", passName, ms);
    }
    HELIOS_INFO("Benchmark", "========================================================");
}

std::string Application::activeModeName() const {
    if (editor_.runtimeMode) return "runtime";
    if (voxelWorld_ && voxelWorld_->isActive()) return editor_.isPlaying ? "voxel_play" : "voxel";
    if (editor_.isPlaying) return "play";
    if (!options_.scenePath.empty()) return "scene";
    if (options_.startValley) return "valley";
    if (options_.startDemo) return "demo";
    return "blank";
}

AgentContext Application::makeAgentContext() {
    AgentContext ctx;
    ctx.registry = &registry_;
    ctx.assets = &assets_;
    ctx.settings = &settings_;
    ctx.editor = &editor_;
    ctx.stats = &stats_;
    ctx.mode = activeModeName();
    ctx.frameCount = frameCount_;
    ctx.totalTime = totalTime_;

    ctx.cb.enterPlay = [this]() { enterPlayMode(); };
    ctx.cb.exitPlay = [this]() { exitPlayMode(); };
    ctx.cb.togglePause = [this](bool hasValue, bool value) {
        editor_.isPaused = hasValue ? value : !editor_.isPaused;
    };
    ctx.cb.newBlankScene = [this]() { newEmptyScene(); };
    ctx.cb.loadDemoScene = [this]() { resetScene(); };
    ctx.cb.loadValleyScene = [this]() { loadValleyScene(); };
    ctx.cb.loadScene = [this](const std::string& path) {
        loadScene(path);
        return editor_.statusMessage.rfind("Loaded ", 0) == 0;
    };
    ctx.cb.importGltf = [this](const std::string& path, const glm::vec3& pos, float uniformScale) {
        if (!renderer_) return false;
        const std::string resolved = resolveAssetPath(path);
        const size_t beforeCount = registry_.entityCount();
        undoStack_.pushSnapshot("Import glTF", registry_, settings_, totalTime_, false);
        if (!renderer_->loadGltf(resolved, registry_, assets_, kInvalidEntity)) return false;
        const auto& ents = registry_.entities();
        if (ents.size() > beforeCount) {
            const EntityId rootId = ents[beforeCount];
            if (auto* tf = registry_.tryGet<TransformComponent>(rootId)) {
                tf->position = pos;
                tf->scale = glm::vec3(uniformScale);
                tf->dirty = true;
            }
            editor_.selectedEntity = rootId;
        }
        registry_.updateHierarchy();
        uploadedAssetVersion_ = assets_.version;
        syncUndoEditorState();
        return true;
    };
    ctx.cb.saveScene = [this](const std::string& path) {
        const std::string target = path.empty() ? editor_.activeScenePath : path;
        saveScene(target);
        return editor_.statusMessage.rfind("Saved ", 0) == 0;
    };
    ctx.cb.undo = [this]() {
        if (!undoStack_.canUndo()) return false;
        undo();
        return true;
    };
    ctx.cb.redo = [this]() {
        if (!undoStack_.canRedo()) return false;
        redo();
        return true;
    };
    ctx.cb.recordUndo = [this](const std::string& label) {
        undoStack_.pushSnapshot(label, registry_, settings_, totalTime_, false);
        syncUndoEditorState();
    };
    ctx.cb.savePrefab = [this](const std::string& path, EntityId id) {
        return PrefabSystem::savePrefab(path, registry_, id);
    };
    ctx.cb.spawnPrefab = [this](const std::string& path, const glm::vec3& pos, EntityId parent) {
        undoStack_.pushSnapshot("Spawn Prefab", registry_, settings_, totalTime_);
        const EntityId spawned = PrefabSystem::instantiatePrefab(path, registry_, assets_, pos, parent);
        syncUndoEditorState();
        return spawned;
    };
    ctx.cb.scatterFoliage = [this](EntityId id) {
        return scatterFoliageEntity(id);
    };
    ctx.cb.regenerateTerrain = [this](EntityId id) {
        return regenerateTerrainEntity(id);
    };
    ctx.cb.playtestAuditJson = [this]() {
        return runPlaytestAuditJson();
    };
    ctx.cb.loadVoxel = [this](const std::string& cfg, bool hasSeed, uint32_t seed, bool hasDist, int dist) {
        return loadVoxelWorld(cfg, hasSeed, seed, hasDist, dist);
    };
    ctx.cb.voxelSetBlock = [this](int32_t x, int32_t y, int32_t z, const std::string& blockName) {
        if (!voxelWorld_ || !voxelWorld_->isActive()) return false;
        const bool ok = voxelWorld_->setBlock(x, y, z, blockName, registry_, assets_, physics_.get());
        return ok;
    };
    ctx.cb.voxelGetBlock = [this](int32_t x, int32_t y, int32_t z) -> std::string {
        if (!voxelWorld_ || !voxelWorld_->isActive()) return "inactive";
        return voxelWorld_->getBlockName(x, y, z);
    };
    ctx.cb.voxelStatsJson = [this]() -> std::string {
        if (!voxelWorld_ || !voxelWorld_->isActive()) return "{\"active\":false}";
        return voxelWorld_->getStatsJson();
    };
    ctx.cb.requestScreenshot = [this](const std::string& path) {
        if (renderer_) {
            renderer_->captureNextFrame(path);
            options_.screenshotPath = path;
            captureRequested_ = true;
            captureCompleted_ = false;
        }
    };
    ctx.cb.isScreenshotPending = [this]() {
        return renderer_ ? renderer_->isScreenshotPending() : false;
    };
    ctx.cb.reloadShaders = [this]() { if (renderer_) renderer_->reloadShaders(); };
    ctx.cb.reloadScripts = [this]() { if (scripting_) scripting_->reloadAll(); };
    ctx.cb.markCameraTeleported = [this]() { cameraTeleported_ = true; };
    ctx.cb.rebuildIBL = [this]() {
        if (renderer_) {
            lastSunTimeOfDay_ = settings_.timeOfDay;
            lastSunAzimuth_ = settings_.sunAzimuth;
            renderer_->rebuildIBL();
        }
    };
    ctx.cb.resetTemporal = [this]() { if (renderer_) renderer_->resetTemporalHistory(); };
    ctx.cb.requestQuit = [this]() { window_.requestClose(); };
    ctx.cb.launchSphere = [this](float speed, float radius, bool hasOrigin, glm::vec3 origin, bool hasDir, glm::vec3 dir) -> EntityId {
        if (!physics_ || !editor_.isPlaying) return kInvalidEntity;
        const CameraState cam = buildActiveCameraState();
        const glm::vec3 useDir = hasDir ? glm::normalize(dir) : cam.forward;
        const glm::vec3 useOrigin = hasOrigin ? origin : (cam.position + useDir * 1.1f);
        const EntityId spawned = physics_->launchSphere(registry_, assets_, useOrigin, useDir, speed, radius);
        if (audio_ && spawned != kInvalidEntity) {
            audio_->playSpatialOneShot("whoosh", useOrigin, 0.7f, 1.0f);
        }
        return spawned;
    };
    ctx.cb.getCamera = [this]() { return buildActiveCameraState(); };
    ctx.cb.setCamera = [this](const glm::vec3& pos, float yawRad, float pitchRad) {
        if (editor_.isPlaying && activePlayer_ != kInvalidEntity && registry_.isAlive(activePlayer_)) {
            if (auto* tf = registry_.tryGet<TransformComponent>(activePlayer_)) {
                const auto* pc = registry_.tryGet<PlayerControllerComponent>(activePlayer_);
                const float eye = pc ? pc->eyeHeight : 1.62f;
                tf->position = pos - glm::vec3(0.0f, eye, 0.0f);
                tf->dirty = true;
            }
            playerYaw_ = yawRad;
            playerPitch_ = pitchRad;
        } else {
            editor_.editorCamPos = pos;
            editor_.editorCamYaw = yawRad;
            editor_.editorCamPitch = pitchRad;
        }
        cameraTeleported_ = true;
    };
    return ctx;
}

int Application::run() {
    if (!initialized_) return 1;

    if (!options_.exportGameDir.empty() && !options_.runtimeMode) {
        const bool ok = triggerExportGame(options_.exportGameDir, options_.exportGameTitle);
        shutdown();
        return ok ? 0 : 1;
    }

    using clock = std::chrono::steady_clock;
    auto prevTime = clock::now();
    const bool automatedRun = !options_.screenshotPath.empty() ||
                              options_.targetFrames > 0 ||
                              agentBridge_.hasBatchCommands();
    const int targetFrames = (options_.targetFrames > 0) ? options_.targetFrames : 0;

    while (!window_.shouldClose()) {
        const auto frameStart = clock::now();
        float dt = std::chrono::duration<float>(frameStart - prevTime).count();
        prevTime = frameStart;
        dt = std::clamp(dt, 0.0001f, 0.1f);
        totalTime_ += dt;

        window_.pollEvents();
        if (window_.shouldClose()) break;

        if (window_.isMinimized()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }
        if (window_.wasResized()) {
            window_.clearResized();
            if (window_.width() > 0 && window_.height() > 0) {
                renderer_->onResize(window_.width(), window_.height());
            }
        }

        handleShortcuts();
        handleDroppedFiles();

        registry_.snapshotPrevTransforms();
        updateCameraAndControls(dt);

        if (agentBridge_.isIpcEnabled() || agentBridge_.hasBatchCommands()) {
            AgentContext ctx = makeAgentContext();
            agentBridge_.tick(ctx, dt);
        }

        if (cameraShake_.elapsed < cameraShake_.duration) {
            cameraShake_.elapsed += dt;
        }

        frameHudItems_.clear();
        if (scripting_ && (!editor_.isPlaying || !editor_.isPaused)) {
            scripting_->update(registry_, settings_, audio_.get(), dt, totalTime_);
            scripting_->debugCopyState(editor_.scriptDebugger);
        }
        const bool debugPaused = scripting_ && scripting_->debugIsPaused();
        if (debugPaused && !wasDebugPaused_) {
            if (!editor_.scriptDebugger.pausedScript.empty()) {
                editor_.statusMessage = "Script debugger paused at " + editor_.scriptDebugger.pausedScript +
                    (editor_.scriptDebugger.pausedLine > 0 ? ":" + std::to_string(editor_.scriptDebugger.pausedLine) : "");
            } else {
                editor_.statusMessage = "Script debugger paused";
            }
        } else if (!debugPaused && wasDebugPaused_) {
            editor_.statusMessage = "Script debugger resumed";
        }
        wasDebugPaused_ = debugPaused;

        if (voxelWorld_ && voxelWorld_->isActive()) {
            const CameraState vcam = buildActiveCameraState();
            voxelWorld_->update(vcam.position, registry_, assets_, physics_.get(), editor_);
            if (editor_.isPlaying || editor_.runtimeMode) {
                pushVoxelHud(vcam);
            }
        }

        editor_.hudItems = frameHudItems_;
        if (renderer_) {
            renderer_->setHudItems(frameHudItems_);
        }

        if ((!editor_.isPlaying || !editor_.isPaused) && !debugPaused) {
            updateAnimations(registry_, assets_, dt);
        }

        if (physics_ && editor_.isPlaying && !editor_.isPaused && !debugPaused) {
            physics_->setWaterLevel(settings_.waterLevel);
            physics_->step(registry_, dt);
        }

#ifndef HELIOS_RUNTIME_ONLY
        if (!editor_.assistantPendingActionJsons.empty()) {
            const std::string undoLabel = editor_.assistantPendingUndoLabel.empty()
                ? std::string("AI Assistant Proposal")
                : editor_.assistantPendingUndoLabel;
            undoStack_.pushSnapshot(undoLabel, registry_, settings_, totalTime_);

            AgentContext actx = makeAgentContext();
            editor_.assistantLastActionResults.clear();

            for (const std::string& rawAction : editor_.assistantPendingActionJsons) {
                bool handledScript = false;
                try {
                    const nlohmann::json j = nlohmann::json::parse(rawAction);
                    if (j.is_object() && j.value("cmd", "") == "create_script") {
                        handledScript = true;
                        std::string name = j.value("name", j.value("path", ""));
                        const std::string content = j.value("content", "");
                        // Sanitize strictly to assets/scripts/<safe>.luau (no traversal / absolute paths)
                        namespace fs = std::filesystem;
                        if (!name.empty() && name.find("..") == std::string::npos &&
                            name.find(':') == std::string::npos && name[0] != '/' && name[0] != '\\') {
                            std::string stem = fs::path(name).filename().string();
                            std::string clean;
                            for (char ch : stem) {
                                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.') {
                                    clean.push_back(ch);
                                }
                            }
                            if (clean.size() < 5 || clean.substr(clean.size() - 5) != ".luau") {
                                clean += ".luau";
                            }
                            const fs::path scriptsDir = fs::path("assets") / "scripts";
                            std::error_code ec;
                            fs::create_directories(scriptsDir, ec);
                            const fs::path outPath = scriptsDir / clean;
                            std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
                            if (ofs.is_open()) {
                                ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
                                ofs.close();
                                const std::string relPath = "assets/scripts/" + clean;
                                std::string attachedTo;
                                if (j.contains("entity") && j["entity"].is_string()) {
                                    const std::string entName = j["entity"].get<std::string>();
                                    const EntityId eid = registry_.findByName(entName);
                                    if (eid != kInvalidEntity && registry_.isAlive(eid)) {
                                        auto& sc = registry_.has<ScriptComponent>(eid)
                                            ? registry_.get<ScriptComponent>(eid)
                                            : registry_.add<ScriptComponent>(eid);
                                        sc.scriptPath = relPath;
                                        sc.enabled = true;
                                        sc.errorState = false;
                                        attachedTo = " -> " + entName;
                                    }
                                } else if (editor_.selectedEntity != kInvalidEntity && registry_.isAlive(editor_.selectedEntity)) {
                                    auto& sc = registry_.has<ScriptComponent>(editor_.selectedEntity)
                                        ? registry_.get<ScriptComponent>(editor_.selectedEntity)
                                        : registry_.add<ScriptComponent>(editor_.selectedEntity);
                                    sc.scriptPath = relPath;
                                    sc.enabled = true;
                                    sc.errorState = false;
                                    attachedTo = " -> " + registry_.getName(editor_.selectedEntity);
                                }
                                if (scripting_) scripting_->reloadScript(relPath);
                                editor_.assistantLastActionResults.push_back("[OK] create_script: " + relPath + attachedTo);
                            } else {
                                editor_.assistantLastActionResults.push_back("[ERR] create_script: failed to open " + outPath.string());
                            }
                        } else {
                            editor_.assistantLastActionResults.push_back("[ERR] create_script: rejected unsafe path");
                        }
                    }
                } catch (const std::exception& ex) {
                    handledScript = true;
                    editor_.assistantLastActionResults.push_back(std::string("[ERR] invalid JSON action: ") + ex.what());
                }

                if (!handledScript) {
                    const BatchCommandResult br = agentBridge_.executeActionJson(rawAction, actx);
                    editor_.assistantLastActionResults.push_back(
                        (br.ok ? "[OK] " : "[ERR] ") + br.cmd + ": " + br.message);
                }
            }

            editor_.assistantPendingActionJsons.clear();
            editor_.assistantPendingUndoLabel.clear();
            syncUndoEditorState();
            editor_.statusMessage = "AI Assistant applied " + std::to_string(editor_.assistantLastActionResults.size()) + " action(s)";
        }
#endif

        // Handle dirty Terrain/Foliage regenerated via Inspector or scripts.
        registry_.each<TerrainComponent>([this](EntityId id, TerrainComponent& ter) {
            if (ter.dirty) regenerateTerrainEntity(id);
        });
        scatterAllDirtyFoliage();

        registry_.updateHierarchy();

        if (assets_.version != uploadedAssetVersion_) {
            renderer_->uploadAssets(assets_);
            uploadedAssetVersion_ = assets_.version;
        }

        // Rebuild IBL sky/irradiance/prefilter if sun shifted noticeably.
        if (std::abs(settings_.timeOfDay - lastSunTimeOfDay_) > 0.04f ||
            std::abs(settings_.sunAzimuth - lastSunAzimuth_) > 1.0f) {
            lastSunTimeOfDay_ = settings_.timeOfDay;
            lastSunAzimuth_ = settings_.sunAzimuth;
            renderer_->rebuildIBL();
        }

        const CameraState cam = buildActiveCameraState();
        cameraTeleported_ = false;

        if (audio_) {
            audio_->update(registry_, cam.position, cam.forward, cam.up, dt);
        }

        // Automated screenshot capture on target frame.
        if (automatedRun && !options_.screenshotPath.empty() && !captureRequested_ && frameCount_ >= targetFrames - 2) {
            renderer_->captureNextFrame(options_.screenshotPath);
            captureRequested_ = true;
        }

        if (editor_.selectedEntity != kInvalidEntity && !registry_.isAlive(editor_.selectedEntity)) {
            editor_.selectedEntity = kInvalidEntity;
        }
        editor_.viewportTextureId = renderer_->getViewportTextureId();

        ImGuiDrawCallback drawUI = nullptr;
        if (editor_.showEditorUI && editorUI_) {
            drawUI = [this]() {
                editorUI_->draw(registry_, assets_, settings_, editor_, stats_);
            };
        }

        // Cycle quality tier with F6 during play/runtime mode
        if ((editor_.isPlaying || editor_.runtimeMode) && window_.wasKeyPressed(GLFW_KEY_F6)) {
            const int nextPreset = (settings_.qualityPreset + 1) % 4;
            applyQualityPreset(settings_, nextPreset);
            static const char* kNames[4] = {"Performance", "Balanced", "Quality", "Ultra RT"};
            editor_.statusMessage = std::string("Quality: ") + kNames[nextPreset];
        }

        // Open-world cell streaming + floating origin check
        glm::vec3 streamFocus = cam.position;
        worldStreamer_.updateStreaming(registry_, streamFocus);
        if (worldStreamer_.checkAndRebaseOrigin(registry_, streamFocus, physics_.get())) {
            const glm::vec3 shift = cam.position - streamFocus;
            editor_.editorCamPos -= shift;
            scriptCamPos_ -= shift;
            cameraTeleported_ = true;
        }

        // Periodic editor autosave for crash recovery (every 60s when not in play/automated run)
        if (!editor_.isPlaying && !editor_.runtimeMode && !automatedRun) {
            autosaveTimer_ += dt;
            if (autosaveTimer_ >= 60.0f) {
                autosaveTimer_ = 0.0f;
                std::filesystem::create_directories(".helios/autosave");
                SceneSerializer::saveToFile(".helios/autosave/autosave_scene.json", registry_, settings_);
            }
        }

        const auto cpuStart = clock::now();
        renderer_->renderFrame(registry_, assets_, cam, settings_, editor_, stats_, dt, totalTime_, drawUI);
        const auto cpuEnd = clock::now();
        stats_.cpuTimeMs = std::chrono::duration<float, std::milli>(cpuEnd - cpuStart).count();
        stats_.entityCount = static_cast<uint32_t>(registry_.entityCount());

        const float frameMs = std::chrono::duration<float, std::milli>(clock::now() - frameStart).count();
        stats_.frameTimeMs = frameMs;
        if (frameMs > 0.01f) stats_.fps = 1000.0f / frameMs;
        if (frameCount_ >= 5) { // Skip initial shader/upload warmup frames for honest steady-state stats
            frameTimesMs_.push_back(frameMs);
        }

        ++frameCount_;

        if (captureRequested_ && !renderer_->isScreenshotPending()) {
            captureCompleted_ = true;
        }

        if (automatedRun && frameCount_ >= targetFrames &&
            (options_.screenshotPath.empty() || captureCompleted_) &&
            agentBridge_.isBatchFinished()) {
            break;
        }
    }

    if (automatedRun || !frameTimesMs_.empty()) {
        logBenchmarkSummary();
    }

    if (!options_.jsonReportPath.empty()) {
        writeRunJsonReport(
            options_.jsonReportPath,
            activeModeName(),
            editor_.activeScenePath,
            options_.screenshotPath,
            frameCount_,
            frameTimesMs_,
            stats_,
            buildActiveCameraState(),
            settings_,
            editor_.gpuName,
            agentBridge_.batchResults());
    }

    shutdown();
    return 0;
}

void Application::shutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;

    if (agentBridge_.isIpcEnabled()) {
        AgentContext ctx = makeAgentContext();
        agentBridge_.publishState(ctx, false);
        agentBridge_.disableIpc();
    }

    if (renderer_) {
        renderer_->waitIdle();
    }
    if (editorUI_) {
        editorUI_->shutdown();
        editorUI_.reset();
    }
    if (scripting_) {
        scripting_->shutdown();
        scripting_.reset();
    }
    gUdpNet.close();
    if (audio_) {
        audio_->shutdown();
        audio_.reset();
    }
    if (physics_) {
        if (voxelWorld_ && voxelWorld_->isActive()) {
            voxelWorld_->shutdown(registry_, physics_.get());
        }
        physics_->endPlay();
        physics_->shutdown();
        physics_.reset();
    }
    voxelWorld_.reset();
    if (renderer_) {
        renderer_->shutdown();
        renderer_.reset();
    }
    window_.shutdown();
    initialized_ = false;
}

} // namespace helios

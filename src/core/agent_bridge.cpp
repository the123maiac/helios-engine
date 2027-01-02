#include "core/agent_bridge.hpp"
#include "core/log.hpp"
#include "core/prefab.hpp"
#include "core/scene.hpp"
#include "systems/procedural_assets.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <sstream>
#include <unordered_set>

namespace helios {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

const std::vector<std::string>& canonicalAudioClips() {
    static const std::vector<std::string> kClips = {
        "wind_ambience",
        "fire_brazier",
        "footstep_stone",
        "impact_stone",
        "impact_wood",
        "launch_whoosh",
        "relic_hum"
    };
    return kClips;
}

bool isKnownAudioClip(const std::string& name) {
    static const std::unordered_set<std::string> kValid = {
        "wind_ambience", "wind", "ambience",
        "fire_brazier", "fire", "brazier",
        "footstep_stone", "footstep", "step",
        "impact_stone", "stone_impact", "impact",
        "impact_wood", "wood_impact",
        "launch_whoosh", "whoosh", "launch",
        "relic_hum", "relic"
    };
    return kValid.count(name) > 0;
}

json vec3ToJson(const glm::vec3& v) {
    return json::array({v.x, v.y, v.z});
}

json vec4ToJson(const glm::vec4& v) {
    return json::array({v.x, v.y, v.z, v.w});
}

bool isFiniteVec3(const glm::vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

std::string lowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool parseEnumVal(const json& v, const std::vector<std::string>& names, int& outIdx) {
    if (v.is_number_integer()) {
        const int idx = v.get<int>();
        if (idx >= 0 && idx < static_cast<int>(names.size())) {
            outIdx = idx;
            return true;
        }
        return false;
    }
    if (v.is_string()) {
        const std::string low = lowerStr(v.get<std::string>());
        for (size_t i = 0; i < names.size(); ++i) {
            if (low == names[i]) {
                outIdx = static_cast<int>(i);
                return true;
            }
        }
        return false;
    }
    return false;
}

glm::vec3 jsonToVec3(const json& j, const glm::vec3& fallback = glm::vec3(0.0f)) {
    if (!j.is_array() || j.size() < 3) return fallback;
    return glm::vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
}

glm::vec4 jsonToVec4(const json& j, const glm::vec4& fallback = glm::vec4(1.0f)) {
    if (!j.is_array() || j.size() < 4) return fallback;
    return glm::vec4(j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>());
}

json settingsToJson(const RenderSettings& s) {
    return json{
        {"timeOfDay", s.timeOfDay},
        {"sunAzimuth", s.sunAzimuth},
        {"sunIntensity", s.sunIntensity},
        {"fogDensity", s.fogDensity},
        {"fogHeightFalloff", s.fogHeightFalloff},
        {"volumetricIntensity", s.volumetricIntensity},
        {"gtaoStrength", s.gtaoStrength},
        {"ssgiStrength", s.ssgiStrength},
        {"ssrStrength", s.ssrStrength},
        {"bloomIntensity", s.bloomIntensity},
        {"exposureBias", s.exposureBias},
        {"autoExposure", s.autoExposure},
        {"taaEnabled", s.taaEnabled},
        {"shadowsEnabled", s.shadowsEnabled},
        {"fogEnabled", s.fogEnabled},
        {"iblEnabled", s.iblEnabled},
        {"dustEnabled", s.dustEnabled},
        {"tonemapMode", s.tonemapMode},
        {"renderScale", s.renderScale},
        {"dynamicRes", s.dynamicRes},
        {"targetFps", s.targetFps},
        {"vsync", s.vsync},
        {"wireframe", s.wireframe},
        {"showDebugBounds", s.showDebugBounds},
        {"waterLevel", s.waterLevel},
        {"skyTint", vec3ToJson(s.skyTint)},
        {"rayTracingEnabled", s.rayTracingEnabled},
        {"rtShadows", s.rtShadows},
        {"rtReflections", s.rtReflections},
        {"rtGi", s.rtGi},
        {"upscalerMode", s.upscalerMode},
        {"qualityPreset", s.qualityPreset},
        {"clusteredLighting", s.clusteredLighting},
        {"meshletCulling", s.meshletCulling},
        {"foliageEnabled", s.foliageEnabled},
        {"windSpeed", s.windSpeed},
        {"windDirectionDeg", s.windDirectionDeg}
    };
}

bool applySingleSetting(RenderSettings& s, const std::string& key, const json& val, std::string& err) {
    try {
        if (key == "timeOfDay")                s.timeOfDay = std::clamp(val.get<float>(), 0.0f, 24.0f);
        else if (key == "sunAzimuth")          s.sunAzimuth = val.get<float>();
        else if (key == "sunIntensity")        s.sunIntensity = std::max(0.0f, val.get<float>());
        else if (key == "fogDensity")          s.fogDensity = std::max(0.0f, val.get<float>());
        else if (key == "fogHeightFalloff")    s.fogHeightFalloff = std::max(0.001f, val.get<float>());
        else if (key == "volumetricIntensity") s.volumetricIntensity = std::max(0.0f, val.get<float>());
        else if (key == "gtaoStrength")        s.gtaoStrength = std::clamp(val.get<float>(), 0.0f, 2.0f);
        else if (key == "ssgiStrength")        s.ssgiStrength = std::clamp(val.get<float>(), 0.0f, 2.0f);
        else if (key == "ssrStrength")         s.ssrStrength = std::clamp(val.get<float>(), 0.0f, 2.0f);
        else if (key == "bloomIntensity")      s.bloomIntensity = std::max(0.0f, val.get<float>());
        else if (key == "exposureBias")        s.exposureBias = val.get<float>();
        else if (key == "autoExposure")        s.autoExposure = val.get<bool>();
        else if (key == "taaEnabled")          s.taaEnabled = val.get<bool>();
        else if (key == "shadowsEnabled")      s.shadowsEnabled = val.get<bool>();
        else if (key == "fogEnabled")          s.fogEnabled = val.get<bool>();
        else if (key == "iblEnabled")          s.iblEnabled = val.get<bool>();
        else if (key == "dustEnabled")         s.dustEnabled = val.get<bool>();
        else if (key == "tonemapMode")         s.tonemapMode = std::clamp(val.get<int>(), 0, 1);
        else if (key == "renderScale")         s.renderScale = std::clamp(val.get<float>(), 0.5f, 1.0f);
        else if (key == "dynamicRes")          s.dynamicRes = val.get<bool>();
        else if (key == "targetFps")           s.targetFps = std::max(15.0f, val.get<float>());
        else if (key == "vsync")               s.vsync = val.get<bool>();
        else if (key == "wireframe")           s.wireframe = val.get<bool>();
        else if (key == "showDebugBounds")     s.showDebugBounds = val.get<bool>();
        else if (key == "waterLevel")          s.waterLevel = val.get<float>();
        else if (key == "skyTint")             s.skyTint = jsonToVec3(val, s.skyTint);
        else if (key == "rayTracingEnabled")   s.rayTracingEnabled = val.get<bool>();
        else if (key == "rtShadows")           s.rtShadows = val.get<bool>();
        else if (key == "rtReflections")       s.rtReflections = val.get<bool>();
        else if (key == "rtGi")                s.rtGi = val.get<bool>();
        else if (key == "upscalerMode")        s.upscalerMode = std::clamp(val.get<int>(), 0, 2);
        else if (key == "qualityPreset")       applyQualityPreset(s, val.get<int>());
        else if (key == "clusteredLighting")   s.clusteredLighting = val.get<bool>();
        else if (key == "meshletCulling")      s.meshletCulling = val.get<bool>();
        else if (key == "foliageEnabled")      s.foliageEnabled = val.get<bool>();
        else if (key == "windSpeed")           s.windSpeed = std::max(0.0f, val.get<float>());
        else if (key == "windDirectionDeg")    s.windDirectionDeg = val.get<float>();
        else {
            err = "Unknown RenderSettings key: " + key;
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        err = "Invalid value for '" + key + "': " + ex.what();
        return false;
    }
}

const char* logLevelStr(LogLevel lv) {
    switch (lv) {
        case LogLevel::Trace: return "trace";
        case LogLevel::Info:  return "info";
        case LogLevel::Warn:  return "warn";
        case LogLevel::Error: return "error";
    }
    return "info";
}

bool resolveExistingFile(const std::string& path, const std::string& sceneDir) {
    if (path.empty()) return true;
    if (fs::exists(path)) return true;
    if (!sceneDir.empty() && fs::exists(fs::path(sceneDir) / path)) return true;
    const std::string candidates[] = {
        "assets/" + path,
        "../assets/" + path,
        "../../assets/" + path,
        "../../../" + path
    };
    for (const auto& c : candidates) {
        if (fs::exists(c)) return true;
    }
    return false;
}

bool writeTextOut(const std::string& path, const std::string& text) {
    if (path == "-") {
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        return true;
    }
    try {
        const fs::path p(path);
        if (p.has_parent_path()) fs::create_directories(p.parent_path());
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
        ofs.put('\n');
        return true;
    } catch (...) {
        return false;
    }
}

EntityId resolveEntityRef(const Registry& registry, const json& obj) {
    if (obj.contains("id") && obj["id"].is_number_integer()) {
        const EntityId id = obj["id"].get<EntityId>();
        return registry.isAlive(id) ? id : kInvalidEntity;
    }
    if (obj.contains("name") && obj["name"].is_string()) {
        return registry.findByName(obj["name"].get<std::string>());
    }
    if (obj.contains("entity") && obj["entity"].is_string()) {
        return registry.findByName(obj["entity"].get<std::string>());
    }
    return kInvalidEntity;
}

EntityId resolveParentRef(const Registry& registry, const json& val) {
    if (val.is_number_integer()) {
        const EntityId id = val.get<EntityId>();
        return registry.isAlive(id) ? id : kInvalidEntity;
    }
    if (val.is_string()) {
        const std::string name = val.get<std::string>();
        if (name.empty()) return kInvalidEntity;
        return registry.findByName(name);
    }
    return kInvalidEntity;
}

void patchTransform(TransformComponent& tf, const json& obj) {
    if (obj.contains("position"))         tf.position = jsonToVec3(obj["position"], tf.position);
    else if (obj.contains("pos"))         tf.position = jsonToVec3(obj["pos"], tf.position);
    if (obj.contains("rotationDeg"))      tf.setEulerDegrees(jsonToVec3(obj["rotationDeg"], tf.eulerDegrees()));
    else if (obj.contains("rotDeg"))      tf.setEulerDegrees(jsonToVec3(obj["rotDeg"], tf.eulerDegrees()));
    if (obj.contains("rotationQuat") && obj["rotationQuat"].is_array() && obj["rotationQuat"].size() == 4) {
        const auto& q = obj["rotationQuat"];
        tf.rotation = glm::normalize(glm::quat(q[0].get<float>(), q[1].get<float>(), q[2].get<float>(), q[3].get<float>()));
    }
    if (obj.contains("scale")) {
        if (obj["scale"].is_number()) {
            const float s = obj["scale"].get<float>();
            tf.scale = glm::vec3(s);
        } else {
            tf.scale = jsonToVec3(obj["scale"], tf.scale);
        }
    }
    tf.dirty = true;
}

void patchMeshRenderer(Registry& reg, EntityId id, const AssetLibrary& assets, const json& obj) {
    auto& mr = reg.has<MeshRendererComponent>(id)
        ? reg.get<MeshRendererComponent>(id)
        : reg.add<MeshRendererComponent>(id);
    if (obj.contains("meshName"))         mr.meshName = obj["meshName"].get<std::string>();
    else if (obj.contains("mesh"))        mr.meshName = obj["mesh"].get<std::string>();
    if (obj.contains("materialName"))     mr.materialName = obj["materialName"].get<std::string>();
    else if (obj.contains("material"))    mr.materialName = obj["material"].get<std::string>();
    if (obj.contains("castShadows"))  mr.castShadows = obj["castShadows"].get<bool>();
    if (obj.contains("visible"))      mr.visible = obj["visible"].get<bool>();
    if (obj.contains("albedoTint"))   mr.albedoTint = jsonToVec4(obj["albedoTint"], mr.albedoTint);
    if (obj.contains("roughnessMul")) mr.roughnessMul = obj["roughnessMul"].get<float>();
    if (obj.contains("metallicMul"))  mr.metallicMul = obj["metallicMul"].get<float>();
    if (obj.contains("emissiveMul"))  mr.emissiveMul = obj["emissiveMul"].get<float>();
    if (!mr.meshName.empty()) {
        const int32_t idx = assets.findMeshIndex(mr.meshName);
        if (idx >= 0) mr.meshHandle = static_cast<uint32_t>(idx + 1);
    }
    if (!mr.materialName.empty()) {
        const int32_t idx = assets.findMaterialIndex(mr.materialName);
        if (idx >= 0) mr.materialHandle = static_cast<uint32_t>(idx + 1);
    }
}

void patchLight(Registry& reg, EntityId id, const json& obj) {
    auto& lc = reg.has<LightComponent>(id)
        ? reg.get<LightComponent>(id)
        : reg.add<LightComponent>(id);
    if (obj.contains("type")) {
        if (obj["type"].is_string()) {
            const std::string t = obj["type"].get<std::string>();
            if (t == "directional" || t == "Directional") lc.type = LightType::Directional;
            else if (t == "spot" || t == "Spot")          lc.type = LightType::Spot;
            else                                          lc.type = LightType::Point;
        } else {
            lc.type = static_cast<LightType>(obj["type"].get<uint32_t>());
        }
    }
    if (obj.contains("color"))        lc.color = jsonToVec3(obj["color"], lc.color);
    if (obj.contains("intensity"))    lc.intensity = obj["intensity"].get<float>();
    if (obj.contains("range"))        lc.range = obj["range"].get<float>();
    if (obj.contains("innerConeDeg")) lc.innerCone = glm::radians(obj["innerConeDeg"].get<float>());
    if (obj.contains("outerConeDeg")) lc.outerCone = glm::radians(obj["outerConeDeg"].get<float>());
    if (obj.contains("castShadows"))  lc.castShadows = obj["castShadows"].get<bool>();
}

void patchRigidBody(Registry& reg, EntityId id, const json& obj) {
    auto& rb = reg.has<RigidBodyComponent>(id)
        ? reg.get<RigidBodyComponent>(id)
        : reg.add<RigidBodyComponent>(id);
    if (obj.contains("type")) {
        if (obj["type"].is_string()) {
            const std::string t = obj["type"].get<std::string>();
            if (t == "dynamic" || t == "Dynamic")         rb.type = RigidBodyType::Dynamic;
            else if (t == "kinematic" || t == "Kinematic") rb.type = RigidBodyType::Kinematic;
            else                                           rb.type = RigidBodyType::Static;
        } else {
            rb.type = static_cast<RigidBodyType>(obj["type"].get<uint32_t>());
        }
    }
    if (obj.contains("mass"))            rb.mass = obj["mass"].get<float>();
    if (obj.contains("friction"))        rb.friction = obj["friction"].get<float>();
    if (obj.contains("restitution"))     rb.restitution = obj["restitution"].get<float>();
    if (obj.contains("linearVelocity"))  rb.linearVelocity = jsonToVec3(obj["linearVelocity"], rb.linearVelocity);
    if (obj.contains("angularVelocity")) rb.angularVelocity = jsonToVec3(obj["angularVelocity"], rb.angularVelocity);
    if (obj.contains("enabled"))         rb.enabled = obj["enabled"].get<bool>();
}

void patchCollider(Registry& reg, EntityId id, const json& obj) {
    auto& col = reg.has<ColliderComponent>(id)
        ? reg.get<ColliderComponent>(id)
        : reg.add<ColliderComponent>(id);
    if (obj.contains("type")) {
        if (obj["type"].is_string()) {
            const std::string t = obj["type"].get<std::string>();
            if (t == "sphere" || t == "Sphere")       col.type = ColliderType::Sphere;
            else if (t == "capsule" || t == "Capsule") col.type = ColliderType::Capsule;
            else if (t == "mesh" || t == "Mesh")       col.type = ColliderType::Mesh;
            else                                       col.type = ColliderType::Box;
        } else {
            col.type = static_cast<ColliderType>(obj["type"].get<uint32_t>());
        }
    }
    if (obj.contains("halfExtents")) col.halfExtents = jsonToVec3(obj["halfExtents"], col.halfExtents);
    if (obj.contains("radius"))      col.radius = obj["radius"].get<float>();
    if (obj.contains("height"))      col.height = obj["height"].get<float>();
    if (obj.contains("offset"))      col.offset = jsonToVec3(obj["offset"], col.offset);
}

void patchAudioSource(Registry& reg, EntityId id, const json& obj) {
    auto& a = reg.has<AudioSourceComponent>(id)
        ? reg.get<AudioSourceComponent>(id)
        : reg.add<AudioSourceComponent>(id);
    if (obj.contains("clipName")) a.clipName = obj["clipName"].get<std::string>();
    if (obj.contains("volume"))   a.volume = obj["volume"].get<float>();
    if (obj.contains("minDist"))  a.minDist = obj["minDist"].get<float>();
    if (obj.contains("maxDist"))  a.maxDist = obj["maxDist"].get<float>();
    if (obj.contains("loop"))     a.loop = obj["loop"].get<bool>();
    if (obj.contains("spatial"))  a.spatial = obj["spatial"].get<bool>();
    if (obj.contains("playing"))  a.playing = obj["playing"].get<bool>();
}

void patchScript(Registry& reg, EntityId id, const json& obj) {
    auto& s = reg.has<ScriptComponent>(id)
        ? reg.get<ScriptComponent>(id)
        : reg.add<ScriptComponent>(id);
    if (obj.contains("scriptPath")) s.scriptPath = obj["scriptPath"].get<std::string>();
    if (obj.contains("enabled"))    s.enabled = obj["enabled"].get<bool>();
    s.errorState = false;
    s.lastError.clear();
}

void patchCamera(Registry& reg, EntityId id, const json& obj) {
    auto& c = reg.has<CameraComponent>(id)
        ? reg.get<CameraComponent>(id)
        : reg.add<CameraComponent>(id);
    if (obj.contains("fovDeg"))    c.fovDeg = obj["fovDeg"].get<float>();
    if (obj.contains("nearPlane")) c.nearPlane = obj["nearPlane"].get<float>();
    if (obj.contains("farPlane"))  c.farPlane = obj["farPlane"].get<float>();
    if (obj.contains("primary"))   c.primary = obj["primary"].get<bool>();
}

void patchPlayer(Registry& reg, EntityId id, const json& obj) {
    auto& p = reg.has<PlayerControllerComponent>(id)
        ? reg.get<PlayerControllerComponent>(id)
        : reg.add<PlayerControllerComponent>(id);
    if (obj.contains("moveSpeed"))        p.moveSpeed = obj["moveSpeed"].get<float>();
    if (obj.contains("sprintMultiplier")) p.sprintMultiplier = obj["sprintMultiplier"].get<float>();
    if (obj.contains("jumpSpeed"))        p.jumpSpeed = obj["jumpSpeed"].get<float>();
    if (obj.contains("height"))           p.height = obj["height"].get<float>();
    if (obj.contains("radius"))           p.radius = obj["radius"].get<float>();
    if (obj.contains("eyeHeight"))        p.eyeHeight = obj["eyeHeight"].get<float>();
}

void patchTerrain(Registry& reg, EntityId id, const json& obj) {
    auto& t = reg.has<TerrainComponent>(id)
        ? reg.get<TerrainComponent>(id)
        : reg.add<TerrainComponent>(id);
    if (obj.contains("resolution"))    t.resolution = std::clamp(obj["resolution"].get<uint32_t>(), 16u, 512u);
    if (obj.contains("worldSize"))     t.worldSize = std::max(4.0f, obj["worldSize"].get<float>());
    if (obj.contains("maxHeight"))     t.maxHeight = std::max(0.0f, obj["maxHeight"].get<float>());
    if (obj.contains("seed"))          t.seed = obj["seed"].get<uint32_t>();
    if (obj.contains("heightmapPath")) t.heightmapPath = obj["heightmapPath"].get<std::string>();
    if (obj.contains("uvTiling"))      t.uvTiling = std::max(0.5f, obj["uvTiling"].get<float>());
    if (obj.contains("castShadows"))   t.castShadows = obj["castShadows"].get<bool>();
    t.dirty = true;
}

void patchFoliage(Registry& reg, EntityId id, const json& obj) {
    auto& f = reg.has<FoliageComponent>(id)
        ? reg.get<FoliageComponent>(id)
        : reg.add<FoliageComponent>(id);
    if (obj.contains("meshName"))     f.meshName = obj["meshName"].get<std::string>();
    if (obj.contains("materialName")) f.materialName = obj["materialName"].get<std::string>();
    if (obj.contains("density"))      f.density = std::max(0.0f, obj["density"].get<float>());
    if (obj.contains("maxInstances")) f.maxInstances = std::clamp(obj["maxInstances"].get<uint32_t>(), 1u, 32768u);
    if (obj.contains("radius"))       f.radius = std::max(1.0f, obj["radius"].get<float>());
    if (obj.contains("minScale"))     f.minScale = std::max(0.05f, obj["minScale"].get<float>());
    if (obj.contains("maxScale"))     f.maxScale = std::max(f.minScale, obj["maxScale"].get<float>());
    if (obj.contains("windStrength")) f.windStrength = std::max(0.0f, obj["windStrength"].get<float>());
    if (obj.contains("seed"))         f.seed = obj["seed"].get<uint32_t>();
    if (obj.contains("alignToSlope")) f.alignToSlope = obj["alignToSlope"].get<bool>();
    if (obj.contains("castShadows"))  f.castShadows = obj["castShadows"].get<bool>();
    f.dirty = true;
    ++f.gpuVersion;
}

void patchAnimator(Registry& reg, EntityId id, const json& obj) {
    auto& a = reg.has<AnimatorComponent>(id)
        ? reg.get<AnimatorComponent>(id)
        : reg.add<AnimatorComponent>(id);
    if (obj.contains("clipName"))      a.clipName = obj["clipName"].get<std::string>();
    if (obj.contains("time"))          a.time = obj["time"].get<float>();
    if (obj.contains("speed"))         a.speed = obj["speed"].get<float>();
    if (obj.contains("playing"))       a.playing = obj["playing"].get<bool>();
    if (obj.contains("loop"))          a.loop = obj["loop"].get<bool>();
    if (obj.contains("blendDuration")) a.blendDuration = std::max(0.0f, obj["blendDuration"].get<float>());
}

void patchReverbZone(Registry& reg, EntityId id, const json& obj) {
    auto& rz = reg.has<AudioReverbZoneComponent>(id)
        ? reg.get<AudioReverbZoneComponent>(id)
        : reg.add<AudioReverbZoneComponent>(id);
    if (obj.contains("halfExtents")) rz.halfExtents = jsonToVec3(obj["halfExtents"], rz.halfExtents);
    if (obj.contains("decayTime"))   rz.decayTime = std::clamp(obj["decayTime"].get<float>(), 0.1f, 8.0f);
    if (obj.contains("wetMix"))      rz.wetMix = std::clamp(obj["wetMix"].get<float>(), 0.0f, 1.0f);
    if (obj.contains("occlusion"))   rz.occlusion = obj["occlusion"].get<bool>();
}

json buildStateJson(const AgentContext& ctx, bool running) {
    json j;
    j["engine"] = "Helios Engine";
    j["running"] = running;
    j["mode"] = ctx.mode;
    j["frame"] = ctx.frameCount;
    j["totalTime"] = ctx.totalTime;
    if (ctx.editor) {
        j["isPlaying"] = ctx.editor->isPlaying;
        j["isPaused"] = ctx.editor->isPaused;
        j["selectedEntity"] = ctx.editor->selectedEntity;
        j["activeScenePath"] = ctx.editor->activeScenePath;
        j["gpuName"] = ctx.editor->gpuName;
        j["statusMessage"] = ctx.editor->statusMessage;
        j["undoCount"] = ctx.editor->undoCount;
        j["redoCount"] = ctx.editor->redoCount;
        j["undoLabel"] = ctx.editor->undoLabel;
        j["redoLabel"] = ctx.editor->redoLabel;
        j["hudItemCount"] = ctx.editor->hudItems.size();
        const auto& dbg = ctx.editor->scriptDebugger;
        j["scriptDebugger"] = {
            {"active", dbg.active},
            {"paused", dbg.paused},
            {"pausedScript", dbg.pausedScript},
            {"pausedFunction", dbg.pausedFunction},
            {"pausedLine", dbg.pausedLine},
            {"breakpointHits", dbg.breakpointHits},
            {"statusText", dbg.statusText},
            {"breakpointCount", dbg.breakpoints.size()},
            {"errorCount", dbg.errors.size()}
        };
        j["voxelWorldActive"] = ctx.editor->voxelWorldActive;
        j["voxelBiomeName"] = ctx.editor->voxelBiomeName;
        j["voxelLoadedChunks"] = ctx.editor->voxelLoadedChunks;
        j["voxelCachedMeshes"] = ctx.editor->voxelCachedMeshes;
        j["voxelGreedyReductionPct"] = ctx.editor->voxelGreedyReductionPct;
    }
    if (ctx.registry) {
        j["entityCount"] = ctx.registry->entityCount();
        json ents = json::array();
        for (EntityId id : ctx.registry->entities()) {
            json e{{"id", id}, {"name", ctx.registry->getName(id)}};
            if (const auto* tf = ctx.registry->tryGet<TransformComponent>(id)) {
                e["pos"] = vec3ToJson(tf->position);
            }
            if (const auto* mr = ctx.registry->tryGet<MeshRendererComponent>(id)) {
                e["mesh"] = mr->meshName;
                e["material"] = mr->materialName;
            }
            if (ctx.registry->has<LightComponent>(id)) e["hasLight"] = true;
            if (ctx.registry->has<RigidBodyComponent>(id)) e["hasPhysics"] = true;
            if (ctx.registry->has<ScriptComponent>(id)) e["hasScript"] = true;
            ents.push_back(std::move(e));
        }
        j["entities"] = std::move(ents);
    }
    if (ctx.cb.getCamera) {
        const CameraState cam = ctx.cb.getCamera();
        j["camera"] = {
            {"pos", vec3ToJson(cam.position)},
            {"yawDeg", glm::degrees(cam.yaw)},
            {"pitchDeg", glm::degrees(cam.pitch)},
            {"fovDeg", cam.fovDeg}
        };
    }
    if (ctx.settings) {
        j["renderSettings"] = settingsToJson(*ctx.settings);
    }
    if (ctx.stats) {
        j["stats"] = {
            {"fps", ctx.stats->fps},
            {"frameTimeMs", ctx.stats->frameTimeMs},
            {"cpuTimeMs", ctx.stats->cpuTimeMs},
            {"gpuTimeMs", ctx.stats->gpuTimeMs},
            {"drawCalls", ctx.stats->drawCalls},
            {"culledDrawCalls", ctx.stats->culledDrawCalls},
            {"triangleCount", ctx.stats->triangleCount},
            {"vramUsedMB", ctx.stats->vramUsedMB},
            {"renderRes", json::array({ctx.stats->renderWidth, ctx.stats->renderHeight})},
            {"outputRes", json::array({ctx.stats->outputWidth, ctx.stats->outputHeight})},
            {"rtSupported", ctx.stats->rtSupported},
            {"rtEnabled", ctx.stats->rtEnabled},
            {"blasCount", ctx.stats->blasCount},
            {"tlasInstances", ctx.stats->tlasInstances},
            {"clusterCount", ctx.stats->clusterCount},
            {"culledClusters", ctx.stats->culledClusters},
            {"foliageInstances", ctx.stats->foliageInstances},
            {"skinnedEntities", ctx.stats->skinnedEntities}
        };
    }
    return j;
}

} // namespace

// -----------------------------------------------------------------------------
// Headless Utilities
// -----------------------------------------------------------------------------
bool runListAssetsHeadless(const std::string& outputPath) {
    AssetLibrary assets;
    generateProceduralAssets(assets);

    json root;
    root["engine"] = "Helios Engine";

    json meshesJson = json::array();
    for (const auto& m : assets.meshes) {
        meshesJson.push_back(json{
            {"name", m.name},
            {"vertices", m.vertices.size()},
            {"indices", m.indices.size()},
            {"aabbMin", m.bounds.valid() ? vec3ToJson(m.bounds.min) : json::array({0, 0, 0})},
            {"aabbMax", m.bounds.valid() ? vec3ToJson(m.bounds.max) : json::array({0, 0, 0})}
        });
    }
    root["meshes"] = std::move(meshesJson);

    json matsJson = json::array();
    for (const auto& mat : assets.materials) {
        matsJson.push_back(json{
            {"name", mat.name},
            {"isWater", mat.isWater},
            {"alphaCutout", mat.alphaCutout},
            {"roughness", mat.roughness},
            {"metallic", mat.metallic},
            {"emissiveIntensity", mat.emissiveIntensity}
        });
    }
    root["materials"] = std::move(matsJson);

    json texJson = json::array();
    for (const auto& t : assets.textures) {
        texJson.push_back(json{
            {"name", t.name},
            {"width", t.width},
            {"height", t.height},
            {"srgb", t.srgb},
            {"hdr", t.hdr}
        });
    }
    root["textures"] = std::move(texJson);
    json animJson = json::array();
    for (const auto& a : assets.animations) {
        animJson.push_back(json{
            {"name", a.name},
            {"duration", a.duration},
            {"looping", a.looping},
            {"trackCount", a.tracks.size()}
        });
    }
    root["animations"] = std::move(animJson);
    root["audioClips"] = canonicalAudioClips();

    const std::string dump = root.dump(2);
    const std::string target = outputPath.empty() ? "-" : outputPath;
    if (!writeTextOut(target, dump)) {
        HELIOS_ERROR("Agent", "Failed to write assets JSON to {}", target);
        return false;
    }
    return true;
}

bool runExportSceneHeadless(const std::string& outputPath, int sceneKind, const std::string& jsonReportPath) {
    AssetLibrary assets;
    Registry registry;
    RenderSettings settings;
    const char* modeName = "blank";
    if (sceneKind == 1) {
        buildTempleCourtyardScene(registry, assets, settings);
        modeName = "demo";
    } else if (sceneKind == 2) {
        buildOpenWorldValleyScene(registry, assets, settings);
        modeName = "valley";
    } else {
        buildBlankScene(registry, assets, settings);
    }
    const bool ok = SceneSerializer::saveToFile(outputPath, registry, settings);
    json report{
        {"ok", ok},
        {"mode", modeName},
        {"path", outputPath},
        {"entityCount", registry.entityCount()}
    };
    const std::string dump = report.dump(2);
    if (!jsonReportPath.empty()) {
        writeTextOut(jsonReportPath, dump);
    }
    std::fwrite(dump.data(), 1, dump.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
    return ok;
}

int runValidateSceneHeadless(const std::string& scenePath, const std::string& jsonReportPath) {
    AssetLibrary assets;
    generateProceduralAssets(assets);

    json errors = json::array();
    json warnings = json::array();
    json missingMeshes = json::array();
    json missingMaterials = json::array();
    json missingScripts = json::array();
    size_t entityCount = 0;

    std::ifstream ifs(scenePath, std::ios::binary);
    if (!ifs.is_open()) {
        errors.push_back("Unable to open scene file: " + scenePath);
    } else {
        std::ostringstream ss;
        ss << ifs.rdbuf();
        json root;
        try {
            root = json::parse(ss.str());
        } catch (const std::exception& ex) {
            errors.push_back(std::string("JSON parse error: ") + ex.what());
        }

        if (errors.empty()) {
            try {
            if (!root.is_object()) {
                errors.push_back("Scene root must be a JSON object");
            } else {
                const std::string sceneDir = fs::path(scenePath).parent_path().string();

                if (root.contains("renderSettings") && root["renderSettings"].is_object()) {
                    const auto& rs = root["renderSettings"];
                    for (const auto& [k, v] : rs.items()) {
                        if (v.is_number() && !std::isfinite(v.get<double>())) {
                            errors.push_back("Non-finite renderSettings." + k);
                        }
                    }
                    if (rs.contains("timeOfDay") && rs["timeOfDay"].is_number()) {
                        const float tod = rs["timeOfDay"].get<float>();
                        if (tod < 0.0f || tod > 24.0f) warnings.push_back("renderSettings.timeOfDay outside [0, 24]");
                    }
                    if (rs.contains("renderScale") && rs["renderScale"].is_number()) {
                        const float sc = rs["renderScale"].get<float>();
                        if (sc < 0.5f || sc > 1.0f) warnings.push_back("renderSettings.renderScale outside [0.5, 1.0]");
                    }
                }

                if (!root.contains("entities") || !root["entities"].is_array()) {
                    errors.push_back("Missing or invalid 'entities' array");
                } else {
                    const auto& entities = root["entities"];
                    entityCount = entities.size();
                    std::unordered_set<uint32_t> seenIds;
                    std::unordered_map<uint32_t, uint32_t> parentMap;

                    for (size_t i = 0; i < entities.size(); ++i) {
                        const auto& e = entities[i];
                        if (!e.is_object()) {
                            errors.push_back("Entity[" + std::to_string(i) + "] is not an object");
                            continue;
                        }
                        const std::string label = e.value("name", "Entity[" + std::to_string(i) + "]");
                        uint32_t id = 0;
                        if (e.contains("id") && e["id"].is_number_integer()) {
                            id = e["id"].get<uint32_t>();
                            if (id == 0) {
                                errors.push_back(label + ": entity id 0 is reserved");
                            } else if (!seenIds.insert(id).second) {
                                errors.push_back(label + ": duplicate entity id " + std::to_string(id));
                            }
                        } else {
                            warnings.push_back(label + ": missing integer 'id'");
                        }

                        if (e.contains("parent") && e["parent"].is_number_integer()) {
                            const uint32_t pid = e["parent"].get<uint32_t>();
                            if (id != 0 && pid != 0) parentMap[id] = pid;
                        }

                        if (e.contains("transform") && e["transform"].is_object()) {
                            const auto& tj = e["transform"];
                            if (tj.contains("position") && !isFiniteVec3(jsonToVec3(tj["position"]))) {
                                errors.push_back(label + ": non-finite transform.position");
                            }
                            if (tj.contains("rotationDeg") && !isFiniteVec3(jsonToVec3(tj["rotationDeg"]))) {
                                errors.push_back(label + ": non-finite transform.rotationDeg");
                            }
                            if (tj.contains("scale")) {
                                const glm::vec3 sc = jsonToVec3(tj["scale"], glm::vec3(1.0f));
                                if (!isFiniteVec3(sc)) {
                                    errors.push_back(label + ": non-finite transform.scale");
                                } else if (sc.x <= 0.0f || sc.y <= 0.0f || sc.z <= 0.0f) {
                                    errors.push_back(label + ": transform.scale must be > 0");
                                }
                            }
                        }

                        if (e.contains("meshRenderer") && e["meshRenderer"].is_object()) {
                            const auto& mr = e["meshRenderer"];
                            const std::string meshName = mr.value("meshName", "");
                            const std::string matName = mr.value("materialName", "");
                            const bool hasProceduralTerrain = e.contains("terrain") && e["terrain"].is_object();
                            if (!meshName.empty() && !hasProceduralTerrain && assets.findMeshIndex(meshName) < 0) {
                                errors.push_back(label + ": missing mesh '" + meshName + "'");
                                missingMeshes.push_back(meshName);
                            }
                            if (!matName.empty() && assets.findMaterialIndex(matName) < 0) {
                                errors.push_back(label + ": missing material '" + matName + "'");
                                missingMaterials.push_back(matName);
                            }
                        }

                        if (e.contains("script") && e["script"].is_object()) {
                            const std::string sp = e["script"].value("scriptPath", "");
                            if (!sp.empty() && !resolveExistingFile(sp, sceneDir)) {
                                errors.push_back(label + ": missing script '" + sp + "'");
                                missingScripts.push_back(sp);
                            }
                        }

                        if (e.contains("audioSource") && e["audioSource"].is_object()) {
                            const std::string clip = e["audioSource"].value("clipName", "");
                            if (!clip.empty() && !isKnownAudioClip(clip)) {
                                warnings.push_back(label + ": unknown audio clip '" + clip + "'");
                            }
                        }

                        if (e.contains("rigidBody") && e["rigidBody"].is_object()) {
                            const auto& rb = e["rigidBody"];
                            int rbType = 0;
                            if (rb.contains("type") && !parseEnumVal(rb["type"], {"static", "dynamic", "kinematic"}, rbType)) {
                                errors.push_back(label + ": invalid rigidBody.type");
                            }
                            const float mass = rb.contains("mass") && rb["mass"].is_number() ? rb["mass"].get<float>() : 1.0f;
                            if (rbType == 1 && (!std::isfinite(mass) || mass <= 0.0f)) {
                                errors.push_back(label + ": dynamic rigidBody mass must be > 0");
                            }
                        }

                        if (e.contains("collider") && e["collider"].is_object()) {
                            const auto& col = e["collider"];
                            int colType = 0;
                            if (col.contains("type") && !parseEnumVal(col["type"], {"box", "sphere", "capsule", "mesh"}, colType)) {
                                errors.push_back(label + ": invalid collider.type");
                            }
                        }

                        if (e.contains("light") && e["light"].is_object()) {
                            const auto& lc = e["light"];
                            int lightType = 1;
                            if (lc.contains("type") && !parseEnumVal(lc["type"], {"directional", "point", "spot"}, lightType)) {
                                errors.push_back(label + ": invalid light.type");
                            }
                            const float intensity = lc.contains("intensity") && lc["intensity"].is_number() ? lc["intensity"].get<float>() : 1.0f;
                            if (!std::isfinite(intensity) || intensity < 0.0f) {
                                errors.push_back(label + ": invalid light intensity");
                            }
                        }
                    }

                    // Validate parent existence and detect hierarchy cycles.
                    for (const auto& [childId, parentId] : parentMap) {
                        if (seenIds.count(parentId) == 0) {
                            errors.push_back("Entity " + std::to_string(childId) + " references missing parent id " + std::to_string(parentId));
                            continue;
                        }
                        uint32_t cur = parentId;
                        std::unordered_set<uint32_t> visited;
                        visited.insert(childId);
                        while (cur != 0) {
                            if (!visited.insert(cur).second) {
                                errors.push_back("Hierarchy cycle detected involving entity id " + std::to_string(childId));
                                break;
                            }
                            auto it = parentMap.find(cur);
                            cur = (it != parentMap.end()) ? it->second : 0;
                        }
                    }
                }
            }
            } catch (const std::exception& ex) {
                errors.push_back(std::string("Scene validation error: ") + ex.what());
            }
        }
    }

    const bool valid = errors.empty();
    json report{
        {"ok", valid},
        {"valid", valid},
        {"scenePath", scenePath},
        {"entityCount", entityCount},
        {"errors", errors},
        {"warnings", warnings},
        {"missingMeshes", missingMeshes},
        {"missingMaterials", missingMaterials},
        {"missingScripts", missingScripts}
    };
    const std::string dump = report.dump(2);
    if (!jsonReportPath.empty()) {
        writeTextOut(jsonReportPath, dump);
    }
    std::fwrite(dump.data(), 1, dump.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
    return valid ? 0 : 1;
}

std::string renderSettingsToJsonString(const RenderSettings& settings) {
    return settingsToJson(settings).dump(2);
}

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
    const std::vector<BatchCommandResult>& batchResults) {
    float avgMs = stats.frameTimeMs;
    float minMs = stats.frameTimeMs;
    float maxMs = stats.frameTimeMs;
    float p99Ms = stats.frameTimeMs;
    if (!frameTimesMs.empty()) {
        std::vector<float> sorted = frameTimesMs;
        std::sort(sorted.begin(), sorted.end());
        const double sum = std::accumulate(sorted.begin(), sorted.end(), 0.0);
        avgMs = static_cast<float>(sum / static_cast<double>(sorted.size()));
        minMs = sorted.front();
        maxMs = sorted.back();
        const size_t p99Idx = std::min(sorted.size() - 1, static_cast<size_t>(sorted.size() * 0.99));
        p99Ms = sorted[p99Idx];
    }

    const float avgFps = (avgMs > 0.001f) ? 1000.0f / avgMs : 0.0f;
    const float minFps = (maxMs > 0.001f) ? 1000.0f / maxMs : 0.0f;
    const float p99Fps = (p99Ms > 0.001f) ? 1000.0f / p99Ms : 0.0f;

    float steadyAvgMs = avgMs;
    float steadyP99Ms = p99Ms;
    size_t steadySampleCount = frameTimesMs.size();
    if (frameTimesMs.size() > 60) {
        std::vector<float> steady(frameTimesMs.begin() + 25, frameTimesMs.end());
        steadySampleCount = steady.size();
        std::sort(steady.begin(), steady.end());
        const double sSum = std::accumulate(steady.begin(), steady.end(), 0.0);
        steadyAvgMs = static_cast<float>(sSum / static_cast<double>(steady.size()));
        steadyP99Ms = steady[std::min(steady.size() - 1, static_cast<size_t>(steady.size() * 0.99))];
    }
    const float steadyAvgFps = (steadyAvgMs > 0.001f) ? 1000.0f / steadyAvgMs : 0.0f;

    const auto logs = Log::snapshot();
    uint32_t warnCount = 0;
    uint32_t errCount = 0;
    uint32_t valErrCount = 0;
    uint32_t externalLayerErrCount = 0;
    for (const auto& entry : logs) {
        if (entry.level == LogLevel::Warn) ++warnCount;
        if (entry.level == LogLevel::Error) {
            ++errCount;
            const bool isExternalLayer =
                entry.message.find("EOSOverlayVkLayer") != std::string::npos ||
                entry.message.find("loader_get_json") != std::string::npos;
            if (isExternalLayer) {
                ++externalLayerErrCount;
            } else if (entry.category.find("Vulkan") != std::string::npos ||
                       entry.message.find("VUID") != std::string::npos ||
                       entry.message.find("VALIDATION") != std::string::npos) {
                ++valErrCount;
            }
        }
    }

    json recentLogs = json::array();
    const size_t startIdx = (logs.size() > 50) ? (logs.size() - 50) : 0;
    for (size_t i = startIdx; i < logs.size(); ++i) {
        recentLogs.push_back(json{
            {"level", logLevelStr(logs[i].level)},
            {"category", logs[i].category},
            {"message", logs[i].message},
            {"t", logs[i].timestampSec}
        });
    }

    json passes = json::array();
    for (const auto& [name, ms] : stats.passTimingsMs) {
        passes.push_back(json{{"name", name}, {"ms", ms}});
    }

    json batches = json::array();
    for (const auto& br : batchResults) {
        json parsedData = nullptr;
        try {
            if (!br.dataJson.empty()) parsedData = json::parse(br.dataJson);
        } catch (...) {}
        batches.push_back(json{
            {"index", br.index},
            {"cmd", br.cmd},
            {"ok", br.ok},
            {"message", br.message},
            {"data", parsedData}
        });
    }

    json report{
        {"engine", "Helios Engine"},
        {"gpuName", gpuName},
        {"mode", mode},
        {"scenePath", scenePath},
        {"framesRendered", framesRendered},
        {"outputRes", json::array({stats.outputWidth, stats.outputHeight})},
        {"renderRes", json::array({stats.renderWidth, stats.renderHeight})},
        {"avgFps", avgFps},
        {"minFps", minFps},
        {"p99Fps", p99Fps},
        {"avgFrameMs", avgMs},
        {"p99FrameMs", p99Ms},
        {"steadyAvgFps", steadyAvgFps},
        {"steadyAvgMs", steadyAvgMs},
        {"steadyP99Ms", steadyP99Ms},
        {"steadySampleCount", steadySampleCount},
        {"minFrameMs", minMs},
        {"maxFrameMs", maxMs},
        {"gpuMs", stats.gpuTimeMs},
        {"cpuMs", stats.cpuTimeMs},
        {"drawCalls", stats.drawCalls},
        {"culledDrawCalls", stats.culledDrawCalls},
        {"triangleCount", stats.triangleCount},
        {"entityCount", stats.entityCount},
        {"vramUsedMB", stats.vramUsedMB},
        {"rtSupported", stats.rtSupported},
        {"rtEnabled", stats.rtEnabled},
        {"blasCount", stats.blasCount},
        {"tlasInstances", stats.tlasInstances},
        {"clusterCount", stats.clusterCount},
        {"culledClusters", stats.culledClusters},
        {"foliageInstances", stats.foliageInstances},
        {"skinnedEntities", stats.skinnedEntities},
        {"lodDowngrades", stats.lodDowngrades},
        {"camera", json{
            {"pos", vec3ToJson(camera.position)},
            {"yawDeg", glm::degrees(camera.yaw)},
            {"pitchDeg", glm::degrees(camera.pitch)},
            {"fovDeg", camera.fovDeg}
        }},
        {"renderSettings", settingsToJson(settings)},
        {"screenshotPath", screenshotPath},
        {"passTimingsMs", std::move(passes)},
        {"validationErrors", valErrCount},
        {"externalLayerErrors", externalLayerErrCount},
        {"warningCount", warnCount},
        {"errorCount", errCount},
        {"recentLogs", std::move(recentLogs)},
        {"batchResults", std::move(batches)}
    };

    const bool ok = writeTextOut(outputPath, report.dump(2));
    if (ok) {
        HELIOS_INFO("Agent", "Wrote JSON report to {}", outputPath);
    } else {
        HELIOS_ERROR("Agent", "Failed to write JSON report to {}", outputPath);
    }
    return ok;
}

// -----------------------------------------------------------------------------
// AgentBridge (IPC mailbox + batch command runner)
// -----------------------------------------------------------------------------
AgentBridge::~AgentBridge() {
    disableIpc();
}

bool AgentBridge::writeFileAtomic(const std::string& targetPath, const std::string& contents) {
    try {
        const fs::path target(targetPath);
        if (target.has_parent_path()) fs::create_directories(target.parent_path());
        const fs::path tmp = target.string() + ".tmp";
        {
            std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) return false;
            ofs.write(contents.data(), static_cast<std::streamsize>(contents.size()));
            ofs.flush();
            if (!ofs.good()) return false;
        }
        std::error_code ec;
        fs::rename(tmp, target, ec);
        if (ec) {
            // Windows rename may fail if target exists and isn't overwritten automatically.
            fs::remove(target, ec);
            ec.clear();
            fs::rename(tmp, target, ec);
            if (ec) {
                fs::remove(tmp, ec);
                return false;
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool AgentBridge::enableIpc(const std::string& dirPath) {
    if (dirPath.empty()) return false;
    try {
        fs::create_directories(dirPath);
        // Remove stale cmd.json from any crashed prior session.
        std::error_code ec;
        fs::remove(fs::path(dirPath) / "cmd.json", ec);
        ipcDir_ = dirPath;
        ipcEnabled_ = true;
        statePublishTimer_ = 1.0f;
        HELIOS_INFO("AgentIPC", "Live mailbox active at {}", fs::absolute(dirPath).string());
        return true;
    } catch (const std::exception& ex) {
        HELIOS_WARN("AgentIPC", "Failed to create IPC dir '{}': {}", dirPath, ex.what());
        return false;
    }
}

void AgentBridge::disableIpc() {
    if (!ipcEnabled_) return;
    ipcEnabled_ = false;
}

bool AgentBridge::loadBatchCommands(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        HELIOS_ERROR("Agent", "Failed to open batch commands file: {}", path);
        return false;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    json doc;
    try {
        doc = json::parse(ss.str());
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Agent", "Invalid batch commands JSON '{}': {}", path, ex.what());
        return false;
    }

    batchCommandsJson_.clear();
    batchResults_.clear();
    batchCursor_ = 0;
    waitFramesRemaining_ = 0;
    waitingForScreenshot_ = false;

    const json* arr = nullptr;
    if (doc.is_array()) arr = &doc;
    else if (doc.is_object() && doc.contains("commands") && doc["commands"].is_array()) arr = &doc["commands"];

    if (!arr) {
        Log::error("Agent", "Batch commands file must be a JSON array or {\"commands\": [...]}");
        return false;
    }
    for (const auto& item : *arr) {
        batchCommandsJson_.push_back(item.dump());
    }
    batchLoaded_ = true;
    HELIOS_INFO("Agent", "Loaded {} batch commands from {}", batchCommandsJson_.size(), path);
    return true;
}

BatchCommandResult AgentBridge::executeJsonCommand(
    const std::string& cmdJsonStr,
    int index,
    AgentContext& ctx,
    int& outWaitFrames,
    bool& outWaitScreenshot) {
    BatchCommandResult res;
    res.index = index;
    outWaitFrames = 0;
    outWaitScreenshot = false;

    json j;
    try {
        j = json::parse(cmdJsonStr);
    } catch (const std::exception& ex) {
        res.cmd = "parse_error";
        res.message = ex.what();
        return res;
    }

    if (!j.is_object() || !j.contains("cmd") || !j["cmd"].is_string()) {
        res.cmd = "invalid";
        res.message = "Command must be a JSON object with string field 'cmd'";
        return res;
    }

    const std::string cmd = j["cmd"].get<std::string>();
    res.cmd = cmd;

    try {
    if (cmd == "get_state") {
        res.ok = true;
        res.message = "ok";
        res.dataJson = buildStateJson(ctx, true).dump();
        return res;
    }

    if (cmd == "set_camera") {
        if (!ctx.cb.setCamera || !ctx.cb.getCamera) {
            res.message = "Camera callback unavailable";
            return res;
        }
        CameraState cur = ctx.cb.getCamera();
        glm::vec3 pos = j.contains("pos") ? jsonToVec3(j["pos"], cur.position) : cur.position;
        if (j.contains("position")) pos = jsonToVec3(j["position"], pos);
        float yawRad = cur.yaw;
        float pitchRad = cur.pitch;
        if (j.contains("lookAt")) {
            const glm::vec3 target = jsonToVec3(j["lookAt"]);
            const glm::vec3 d = target - pos;
            if (glm::length(d) > 1e-4f) {
                const glm::vec3 dir = glm::normalize(d);
                pitchRad = std::asin(std::clamp(dir.y, -0.99f, 0.99f));
                yawRad = std::atan2(-dir.x, -dir.z);
            }
        }
        if (j.contains("yawDeg"))   yawRad = glm::radians(j["yawDeg"].get<float>());
        if (j.contains("yaw"))      yawRad = j["yaw"].get<float>();
        if (j.contains("pitchDeg")) pitchRad = glm::radians(std::clamp(j["pitchDeg"].get<float>(), -88.0f, 88.0f));
        if (j.contains("pitch"))    pitchRad = std::clamp(j["pitch"].get<float>(), glm::radians(-88.0f), glm::radians(88.0f));
        ctx.cb.setCamera(pos, yawRad, pitchRad);
        if (ctx.cb.markCameraTeleported) ctx.cb.markCameraTeleported();
        res.ok = true;
        res.message = "Camera updated";
        res.dataJson = json{{"pos", vec3ToJson(pos)}, {"yawDeg", glm::degrees(yawRad)}, {"pitchDeg", glm::degrees(pitchRad)}}.dump();
        return res;
    }

    if (cmd == "set_setting") {
        if (!ctx.settings) {
            res.message = "RenderSettings unavailable";
            return res;
        }
        std::string err;
        bool sunChanged = false;
        if (j.contains("settings") && j["settings"].is_object()) {
            for (const auto& [k, v] : j["settings"].items()) {
                if (!applySingleSetting(*ctx.settings, k, v, err)) {
                    res.message = err;
                    return res;
                }
                if (k == "timeOfDay" || k == "sunAzimuth" || k == "skyTint") sunChanged = true;
            }
        } else if (j.contains("key") && j["key"].is_string() && j.contains("value")) {
            const std::string k = j["key"].get<std::string>();
            if (!applySingleSetting(*ctx.settings, k, j["value"], err)) {
                res.message = err;
                return res;
            }
            if (k == "timeOfDay" || k == "sunAzimuth" || k == "skyTint") sunChanged = true;
        } else {
            res.message = "Provide either {'key','value'} or {'settings':{...}}";
            return res;
        }
        if (sunChanged && ctx.cb.rebuildIBL) ctx.cb.rebuildIBL();
        res.ok = true;
        res.message = "Settings updated";
        res.dataJson = settingsToJson(*ctx.settings).dump();
        return res;
    }

    if (cmd == "spawn_entity") {
        if (!ctx.registry || !ctx.assets) {
            res.message = "Registry/AssetLibrary unavailable";
            return res;
        }
        const std::string name = j.value("name", "Entity");
        if (ctx.cb.recordUndo) ctx.cb.recordUndo("Spawn " + name);
        const EntityId id = ctx.registry->createEntity(name);
        if (j.contains("tag") && j["tag"].is_string()) {
            ctx.registry->add<TagComponent>(id, j["tag"].get<std::string>());
        }
        patchTransform(ctx.registry->get<TransformComponent>(id), j);
        if (j.contains("transform") && j["transform"].is_object()) {
            patchTransform(ctx.registry->get<TransformComponent>(id), j["transform"]);
        }
        if (j.contains("meshName") || j.contains("mesh") ||
            j.contains("materialName") || j.contains("material") ||
            j.contains("meshRenderer")) {
            patchMeshRenderer(*ctx.registry, id, *ctx.assets,
                j.contains("meshRenderer") && j["meshRenderer"].is_object() ? j["meshRenderer"] : j);
        }
        if (j.contains("light") && j["light"].is_object()) patchLight(*ctx.registry, id, j["light"]);
        if (j.contains("rigidBody") && j["rigidBody"].is_object()) patchRigidBody(*ctx.registry, id, j["rigidBody"]);
        if (j.contains("collider") && j["collider"].is_object()) patchCollider(*ctx.registry, id, j["collider"]);
        if (j.contains("audioSource") && j["audioSource"].is_object()) patchAudioSource(*ctx.registry, id, j["audioSource"]);
        if (j.contains("script") && j["script"].is_object()) patchScript(*ctx.registry, id, j["script"]);
        if (j.contains("camera") && j["camera"].is_object()) patchCamera(*ctx.registry, id, j["camera"]);
        if (j.contains("playerController") && j["playerController"].is_object()) patchPlayer(*ctx.registry, id, j["playerController"]);
        if (j.contains("terrain") && j["terrain"].is_object()) patchTerrain(*ctx.registry, id, j["terrain"]);
        if (j.contains("foliage") && j["foliage"].is_object()) patchFoliage(*ctx.registry, id, j["foliage"]);
        if (j.contains("animator") && j["animator"].is_object()) patchAnimator(*ctx.registry, id, j["animator"]);
        if (j.contains("audioReverbZone") && j["audioReverbZone"].is_object()) patchReverbZone(*ctx.registry, id, j["audioReverbZone"]);
        if (j.contains("parent")) {
            const EntityId pid = resolveParentRef(*ctx.registry, j["parent"]);
            if (pid != kInvalidEntity) ctx.registry->setParent(id, pid);
        }
        ctx.registry->updateHierarchy();
        res.ok = true;
        res.message = "Spawned entity '" + name + "'";
        res.dataJson = json{{"id", id}, {"name", name}}.dump();
        return res;
    }

    if (cmd == "modify_entity") {
        if (!ctx.registry || !ctx.assets) {
            res.message = "Registry/AssetLibrary unavailable";
            return res;
        }
        const EntityId id = resolveEntityRef(*ctx.registry, j);
        if (id == kInvalidEntity) {
            res.message = "Entity not found";
            return res;
        }
        if (ctx.cb.recordUndo) ctx.cb.recordUndo("Modify " + ctx.registry->getName(id));
        if (j.contains("newName") && j["newName"].is_string()) {
            ctx.registry->setName(id, j["newName"].get<std::string>());
        }
        if (j.contains("tag") && j["tag"].is_string()) {
            if (auto* t = ctx.registry->tryGet<TagComponent>(id)) t->tag = j["tag"].get<std::string>();
            else ctx.registry->add<TagComponent>(id, j["tag"].get<std::string>());
        }
        if (auto* tf = ctx.registry->tryGet<TransformComponent>(id)) {
            patchTransform(*tf, j);
            if (j.contains("transform") && j["transform"].is_object()) patchTransform(*tf, j["transform"]);
        }
        if (j.contains("visible") || j.contains("meshName") || j.contains("mesh") ||
            j.contains("materialName") || j.contains("material") ||
            j.contains("castShadows") || j.contains("albedoTint") || j.contains("roughnessMul") ||
            j.contains("metallicMul") || j.contains("emissiveMul")) {
            patchMeshRenderer(*ctx.registry, id, *ctx.assets, j);
        }
        if (j.contains("meshRenderer") && j["meshRenderer"].is_object()) {
            patchMeshRenderer(*ctx.registry, id, *ctx.assets, j["meshRenderer"]);
        }
        if (j.contains("light") && j["light"].is_object()) patchLight(*ctx.registry, id, j["light"]);
        if (j.contains("rigidBody") && j["rigidBody"].is_object()) patchRigidBody(*ctx.registry, id, j["rigidBody"]);
        if (j.contains("collider") && j["collider"].is_object()) patchCollider(*ctx.registry, id, j["collider"]);
        if (j.contains("audioSource") && j["audioSource"].is_object()) patchAudioSource(*ctx.registry, id, j["audioSource"]);
        if (j.contains("script") && j["script"].is_object()) patchScript(*ctx.registry, id, j["script"]);
        if (j.contains("camera") && j["camera"].is_object()) patchCamera(*ctx.registry, id, j["camera"]);
        if (j.contains("playerController") && j["playerController"].is_object()) patchPlayer(*ctx.registry, id, j["playerController"]);
        if (j.contains("terrain") && j["terrain"].is_object()) patchTerrain(*ctx.registry, id, j["terrain"]);
        if (j.contains("foliage") && j["foliage"].is_object()) patchFoliage(*ctx.registry, id, j["foliage"]);
        if (j.contains("animator") && j["animator"].is_object()) patchAnimator(*ctx.registry, id, j["animator"]);
        if (j.contains("audioReverbZone") && j["audioReverbZone"].is_object()) patchReverbZone(*ctx.registry, id, j["audioReverbZone"]);
        if (j.contains("parent")) {
            const EntityId pid = resolveParentRef(*ctx.registry, j["parent"]);
            ctx.registry->setParent(id, pid);
        }
        ctx.registry->updateHierarchy();
        res.ok = true;
        res.message = "Modified entity " + std::to_string(id);
        res.dataJson = json{{"id", id}, {"name", ctx.registry->getName(id)}}.dump();
        return res;
    }

    if (cmd == "create_material") {
        if (!ctx.assets) {
            res.message = "AssetLibrary unavailable";
            return res;
        }
        const std::string name = j.value("name", "");
        if (name.empty()) {
            res.message = "Missing material 'name'";
            return res;
        }
        MaterialDesc mat;
        mat.name = name;
        if (j.contains("baseColor") && j["baseColor"].is_array()) {
            const auto& c = j["baseColor"];
            if (c.size() >= 4) mat.baseColor = jsonToVec4(c, mat.baseColor);
            else if (c.size() == 3) mat.baseColor = glm::vec4(jsonToVec3(c, glm::vec3(1.0f)), 1.0f);
        } else if (j.contains("color") && j["color"].is_array()) {
            const auto& c = j["color"];
            if (c.size() >= 4) mat.baseColor = jsonToVec4(c, mat.baseColor);
            else if (c.size() == 3) mat.baseColor = glm::vec4(jsonToVec3(c, glm::vec3(1.0f)), 1.0f);
        }
        if (j.contains("roughness") && j["roughness"].is_number()) {
            mat.roughness = std::clamp(j["roughness"].get<float>(), 0.0f, 1.0f);
        }
        if (j.contains("metallic") && j["metallic"].is_number()) {
            mat.metallic = std::clamp(j["metallic"].get<float>(), 0.0f, 1.0f);
        }
        if (j.contains("emissiveColor") && j["emissiveColor"].is_array()) {
            mat.emissiveColor = jsonToVec3(j["emissiveColor"], mat.emissiveColor);
        } else if (j.contains("emissive") && j["emissive"].is_array()) {
            mat.emissiveColor = jsonToVec3(j["emissive"], mat.emissiveColor);
        }
        if (j.contains("emissiveIntensity") && j["emissiveIntensity"].is_number()) {
            mat.emissiveIntensity = std::max(0.0f, j["emissiveIntensity"].get<float>());
        }
        if (j.contains("doubleSided") && j["doubleSided"].is_boolean()) {
            mat.doubleSided = j["doubleSided"].get<bool>();
        }
        if (j.contains("isWater") && j["isWater"].is_boolean()) {
            mat.isWater = j["isWater"].get<bool>();
        }
        const uint32_t matIdx = ctx.assets->addMaterial(std::move(mat));
        res.ok = true;
        res.message = "Created material '" + name + "'";
        res.dataJson = json{{"index", matIdx}, {"name", name}}.dump();
        return res;
    }

    if (cmd == "focus_entity") {
        if (!ctx.registry || !ctx.cb.setCamera || !ctx.cb.getCamera) {
            res.message = "Registry or camera callback unavailable";
            return res;
        }
        const EntityId id = resolveEntityRef(*ctx.registry, j);
        if (id == kInvalidEntity) {
            res.message = "Entity not found";
            return res;
        }
        const auto* tf = ctx.registry->tryGet<TransformComponent>(id);
        if (!tf) {
            res.message = "Entity has no TransformComponent";
            return res;
        }
        const glm::vec3 target = tf->worldPosition();
        const float defaultDist = std::clamp(glm::length(tf->scale) * 3.8f, 3.5f, 22.0f);
        const float dist = (j.contains("distance") && j["distance"].is_number())
            ? std::clamp(j["distance"].get<float>(), 1.0f, 120.0f)
            : defaultDist;
        const CameraState cur = ctx.cb.getCamera();
        glm::vec3 viewDir = glm::length(cur.forward) > 1e-4f
            ? glm::normalize(cur.forward)
            : glm::normalize(glm::vec3(0.0f, -0.22f, -1.0f));
        const glm::vec3 pos = target - viewDir * dist;
        const glm::vec3 toTarget = glm::normalize(target - pos);
        const float pitchRad = std::asin(std::clamp(toTarget.y, -0.99f, 0.99f));
        const float yawRad = std::atan2(-toTarget.x, -toTarget.z);
        ctx.cb.setCamera(pos, yawRad, pitchRad);
        if (ctx.cb.markCameraTeleported) ctx.cb.markCameraTeleported();
        res.ok = true;
        res.message = "Focused camera on '" + ctx.registry->getName(id) + "'";
        res.dataJson = json{{"id", id}, {"name", ctx.registry->getName(id)}, {"pos", vec3ToJson(pos)}}.dump();
        return res;
    }

    if (cmd == "duplicate_entity") {
        if (!ctx.registry) {
            res.message = "Registry unavailable";
            return res;
        }
        const EntityId srcId = resolveEntityRef(*ctx.registry, j);
        if (srcId == kInvalidEntity) {
            res.message = "Entity not found";
            return res;
        }
        if (ctx.cb.recordUndo) ctx.cb.recordUndo("Duplicate " + ctx.registry->getName(srcId));
        const EntityId dupId = ctx.registry->duplicateEntity(srcId);
        if (dupId == kInvalidEntity || !ctx.registry->isAlive(dupId)) {
            res.message = "Failed to duplicate entity";
            return res;
        }
        if (j.contains("newName") && j["newName"].is_string()) {
            ctx.registry->setName(dupId, j["newName"].get<std::string>());
        }
        if (auto* tf = ctx.registry->tryGet<TransformComponent>(dupId)) {
            patchTransform(*tf, j);
            if (j.contains("transform") && j["transform"].is_object()) patchTransform(*tf, j["transform"]);
            if (j.contains("offset") && j["offset"].is_array()) {
                tf->position += jsonToVec3(j["offset"]);
                tf->dirty = true;
            }
        }
        ctx.registry->updateHierarchy();
        if (ctx.editor) ctx.editor->selectedEntity = dupId;
        res.ok = true;
        res.message = "Duplicated entity '" + ctx.registry->getName(dupId) + "'";
        res.dataJson = json{{"id", dupId}, {"name", ctx.registry->getName(dupId)}}.dump();
        return res;
    }

    if (cmd == "delete_entity") {
        if (!ctx.registry || !ctx.editor) {
            res.message = "Registry unavailable";
            return res;
        }
        const EntityId id = resolveEntityRef(*ctx.registry, j);
        if (id == kInvalidEntity) {
            res.message = "Entity not found";
            return res;
        }
        if (ctx.cb.recordUndo) ctx.cb.recordUndo("Delete " + ctx.registry->getName(id));
        ctx.registry->destroyEntity(id);
        if (ctx.editor->selectedEntity != kInvalidEntity && !ctx.registry->isAlive(ctx.editor->selectedEntity)) {
            ctx.editor->selectedEntity = kInvalidEntity;
        }
        res.ok = true;
        res.message = "Deleted entity " + std::to_string(id);
        return res;
    }

    if (cmd == "select_entity") {
        if (!ctx.registry || !ctx.editor) {
            res.message = "Registry unavailable";
            return res;
        }
        if ((j.contains("id") && j["id"].is_number_integer() && j["id"].get<uint32_t>() == 0) ||
            (j.contains("name") && j["name"].is_string() && j["name"].get<std::string>().empty())) {
            ctx.editor->selectedEntity = kInvalidEntity;
            res.ok = true;
            res.message = "Selection cleared";
            return res;
        }
        const EntityId id = resolveEntityRef(*ctx.registry, j);
        if (id == kInvalidEntity) {
            res.message = "Entity not found";
            return res;
        }
        ctx.editor->selectedEntity = id;
        res.ok = true;
        res.message = "Selected entity " + std::to_string(id);
        res.dataJson = json{{"id", id}, {"name", ctx.registry->getName(id)}}.dump();
        return res;
    }

    if (cmd == "load_scene") {
        const std::string path = j.value("path", "");
        if (path.empty() || !ctx.cb.loadScene) {
            res.message = "Missing scene 'path'";
            return res;
        }
        res.ok = ctx.cb.loadScene(path);
        res.message = res.ok ? ("Loaded " + path) : ("Failed to load " + path);
        return res;
    }

    if (cmd == "save_scene") {
        const std::string path = j.value("path", "");
        if (!ctx.cb.saveScene) {
            res.message = "saveScene unavailable";
            return res;
        }
        res.ok = ctx.cb.saveScene(path);
        res.message = res.ok ? "Scene saved" : "Failed to save scene";
        return res;
    }

    if (cmd == "new_blank") {
        if (!ctx.cb.newBlankScene) { res.message = "Unavailable"; return res; }
        ctx.cb.newBlankScene();
        res.ok = true;
        res.message = "Loaded blank scene";
        return res;
    }

    if (cmd == "load_demo") {
        if (!ctx.cb.loadDemoScene) { res.message = "Unavailable"; return res; }
        ctx.cb.loadDemoScene();
        res.ok = true;
        res.message = "Loaded Temple Courtyard demo";
        return res;
    }

    if (cmd == "play") {
        if (!ctx.cb.enterPlay) { res.message = "Unavailable"; return res; }
        ctx.cb.enterPlay();
        res.ok = true;
        res.message = "Entered Play mode";
        return res;
    }

    if (cmd == "pause") {
        if (!ctx.cb.togglePause) { res.message = "Unavailable"; return res; }
        const bool hasVal = j.contains("paused") && j["paused"].is_boolean();
        ctx.cb.togglePause(hasVal, hasVal ? j["paused"].get<bool>() : false);
        res.ok = true;
        res.message = (ctx.editor && ctx.editor->isPaused) ? "Paused" : "Resumed";
        return res;
    }

    if (cmd == "stop") {
        if (!ctx.cb.exitPlay) { res.message = "Unavailable"; return res; }
        ctx.cb.exitPlay();
        res.ok = true;
        res.message = "Stopped Play mode";
        return res;
    }

    if (cmd == "launch_sphere") {
        if (!ctx.cb.launchSphere) { res.message = "Unavailable"; return res; }
        if (ctx.editor && !ctx.editor->isPlaying) {
            res.message = "Enter play mode before calling launch_sphere";
            return res;
        }
        const float speed = j.value("speed", 22.0f);
        const float radius = j.value("radius", 0.32f);
        const bool hasOrigin = j.contains("origin");
        const bool hasDir = j.contains("direction");
        const glm::vec3 origin = hasOrigin ? jsonToVec3(j["origin"]) : glm::vec3(0.0f);
        const glm::vec3 dir = hasDir ? jsonToVec3(j["direction"], glm::vec3(0, 0, -1)) : glm::vec3(0, 0, -1);
        const EntityId spawned = ctx.cb.launchSphere(speed, radius, hasOrigin, origin, hasDir, dir);
        res.ok = (spawned != kInvalidEntity);
        res.message = res.ok ? "Launched sphere" : "Failed to launch sphere";
        res.dataJson = json{{"id", spawned}}.dump();
        return res;
    }

    if (cmd == "step_frames") {
        const int count = std::clamp(j.value("count", 1), 1, 2000);
        outWaitFrames = count;
        res.ok = true;
        res.message = "Stepping " + std::to_string(count) + " frames";
        return res;
    }

    if (cmd == "screenshot") {
        const std::string path = j.value("path", "");
        if (path.empty() || !ctx.cb.requestScreenshot) {
            res.message = "Missing screenshot 'path'";
            return res;
        }
        ctx.cb.requestScreenshot(path);
        outWaitScreenshot = true;
        outWaitFrames = 2;
        res.ok = true;
        res.message = "Screenshot requested: " + path;
        res.dataJson = json{{"path", path}}.dump();
        return res;
    }

    if (cmd == "reload_shaders") {
        if (ctx.cb.reloadShaders) ctx.cb.reloadShaders();
        res.ok = true;
        res.message = "Shaders reloaded";
        return res;
    }

    if (cmd == "reload_scripts") {
        if (ctx.cb.reloadScripts) ctx.cb.reloadScripts();
        res.ok = true;
        res.message = "Scripts reloaded";
        return res;
    }

    if (cmd == "get_logs") {
        const int limit = std::clamp(j.value("limit", 64), 1, 512);
        const auto all = Log::snapshot();
        const size_t start = (all.size() > static_cast<size_t>(limit)) ? (all.size() - static_cast<size_t>(limit)) : 0;
        json arr = json::array();
        for (size_t i = start; i < all.size(); ++i) {
            arr.push_back(json{
                {"level", logLevelStr(all[i].level)},
                {"category", all[i].category},
                {"message", all[i].message},
                {"t", all[i].timestampSec}
            });
        }
        res.ok = true;
        res.message = "ok";
        res.dataJson = arr.dump();
        return res;
    }

    if (cmd == "load_valley") {
        if (!ctx.cb.loadValleyScene) { res.message = "Unavailable"; return res; }
        ctx.cb.loadValleyScene();
        res.ok = true;
        res.message = "Loaded Sunlit Valley demo";
        return res;
    }

    if (cmd == "import_gltf") {
        if (!ctx.cb.importGltf) { res.message = "import_gltf unavailable"; return res; }
        const std::string path = j.value("path", "");
        if (path.empty()) { res.message = "Missing 'path' for import_gltf"; return res; }
        const glm::vec3 pos = j.contains("position") ? jsonToVec3(j["position"])
                            : (j.contains("pos") ? jsonToVec3(j["pos"]) : glm::vec3(0.0f));
        float uniformScale = 1.0f;
        if (j.contains("scale") && j["scale"].is_number()) {
            uniformScale = std::max(0.001f, j["scale"].get<float>());
        }
        res.ok = ctx.cb.importGltf(path, pos, uniformScale);
        res.message = res.ok ? ("Imported glTF/GLB: " + path) : ("Failed to import glTF/GLB: " + path);
        res.dataJson = json{{"path", path}, {"pos", vec3ToJson(pos)}, {"scale", uniformScale}}.dump();
        return res;
    }

    if (cmd == "undo") {
        if (!ctx.cb.undo) { res.message = "Undo unavailable"; return res; }
        res.ok = ctx.cb.undo();
        res.message = res.ok ? "Undo applied" : "Nothing to undo";
        res.dataJson = json{{"undoCount", ctx.editor ? ctx.editor->undoCount : 0}, {"redoCount", ctx.editor ? ctx.editor->redoCount : 0}}.dump();
        return res;
    }

    if (cmd == "redo") {
        if (!ctx.cb.redo) { res.message = "Redo unavailable"; return res; }
        res.ok = ctx.cb.redo();
        res.message = res.ok ? "Redo applied" : "Nothing to redo";
        res.dataJson = json{{"undoCount", ctx.editor ? ctx.editor->undoCount : 0}, {"redoCount", ctx.editor ? ctx.editor->redoCount : 0}}.dump();
        return res;
    }

    if (cmd == "save_prefab") {
        if (!ctx.registry || !ctx.cb.savePrefab) { res.message = "savePrefab unavailable"; return res; }
        const EntityId id = resolveEntityRef(*ctx.registry, j);
        const std::string path = j.value("path", "");
        if (id == kInvalidEntity || path.empty()) { res.message = "Provide entity id/name and path"; return res; }
        res.ok = ctx.cb.savePrefab(path, id);
        res.message = res.ok ? ("Saved prefab " + path) : ("Failed to save prefab " + path);
        res.dataJson = json{{"id", id}, {"path", path}}.dump();
        return res;
    }

    if (cmd == "spawn_prefab") {
        if (!ctx.registry || !ctx.cb.spawnPrefab) { res.message = "spawnPrefab unavailable"; return res; }
        const std::string path = j.value("path", "");
        if (path.empty()) { res.message = "Missing prefab 'path'"; return res; }
        const glm::vec3 pos = j.contains("position") ? jsonToVec3(j["position"]) : (j.contains("pos") ? jsonToVec3(j["pos"]) : glm::vec3(0.0f));
        const EntityId parent = j.contains("parent") ? resolveParentRef(*ctx.registry, j["parent"]) : kInvalidEntity;
        const EntityId spawned = ctx.cb.spawnPrefab(path, pos, parent);
        res.ok = (spawned != kInvalidEntity);
        res.message = res.ok ? ("Spawned prefab " + path) : ("Failed to spawn prefab " + path);
        res.dataJson = json{{"id", spawned}, {"path", path}}.dump();
        return res;
    }

    if (cmd == "list_prefabs") {
        const std::string dir = j.value("dir", "assets/prefabs");
        const auto list = PrefabSystem::listPrefabs(dir);
        res.ok = true;
        res.message = "ok";
        res.dataJson = json(list).dump();
        return res;
    }

    if (cmd == "scatter_foliage") {
        if (!ctx.registry || !ctx.cb.scatterFoliage) { res.message = "scatterFoliage unavailable"; return res; }
        EntityId id = resolveEntityRef(*ctx.registry, j);
        if (id == kInvalidEntity) {
            const std::string name = j.value("name", "FoliageLayer");
            if (ctx.cb.recordUndo) ctx.cb.recordUndo("Create Foliage " + name);
            id = ctx.registry->createEntity(name);
            patchTransform(ctx.registry->get<TransformComponent>(id), j);
        } else {
            if (ctx.cb.recordUndo) ctx.cb.recordUndo("Scatter Foliage " + ctx.registry->getName(id));
        }
        patchFoliage(*ctx.registry, id, j);
        res.ok = ctx.cb.scatterFoliage(id);
        size_t count = 0;
        if (const auto* f = ctx.registry->tryGet<FoliageComponent>(id)) count = f->instances.size();
        res.message = res.ok ? ("Scattered " + std::to_string(count) + " instances") : "Foliage scatter failed";
        res.dataJson = json{{"id", id}, {"instances", count}}.dump();
        return res;
    }

    if (cmd == "set_terrain") {
        if (!ctx.registry || !ctx.cb.regenerateTerrain) { res.message = "set_terrain unavailable"; return res; }
        EntityId id = resolveEntityRef(*ctx.registry, j);
        if (id == kInvalidEntity) {
            ctx.registry->each<TerrainComponent>([&id](EntityId eid, const TerrainComponent&) {
                if (id == kInvalidEntity) id = eid;
            });
        }
        if (id == kInvalidEntity) {
            const std::string name = j.value("name", "Terrain");
            if (ctx.cb.recordUndo) ctx.cb.recordUndo("Create Terrain " + name);
            id = ctx.registry->createEntity(name);
            auto& mr = ctx.registry->add<MeshRendererComponent>(id);
            mr.meshName = name;
            mr.materialName = j.value("materialName", "MediterraneanTerrain");
            mr.castShadows = true;
            mr.visible = true;
        } else {
            if (ctx.cb.recordUndo) ctx.cb.recordUndo("Edit Terrain " + ctx.registry->getName(id));
        }
        patchTerrain(*ctx.registry, id, j);
        res.ok = ctx.cb.regenerateTerrain(id);
        res.message = res.ok ? "Terrain updated" : "Terrain update failed";
        res.dataJson = json{{"id", id}}.dump();
        return res;
    }

    if (cmd == "playtest_audit") {
        if (!ctx.cb.playtestAuditJson) { res.message = "playtestAudit unavailable"; return res; }
        res.dataJson = ctx.cb.playtestAuditJson();
        bool passed = true;
        try { passed = json::parse(res.dataJson).value("passed", false); } catch (...) {}
        res.ok = true;
        res.message = passed ? "Playtest audit passed" : "Playtest audit found issues";
        return res;
    }

    if (cmd == "get_hud_items") {
        json arr = json::array();
        if (ctx.editor) {
            for (const auto& item : ctx.editor->hudItems) {
                arr.push_back(json{
                    {"isText", item.isText},
                    {"x", item.x}, {"y", item.y}, {"w", item.w}, {"h", item.h},
                    {"color", vec4ToJson(item.color)},
                    {"text", item.text},
                    {"scale", item.scale},
                    {"normalized", item.normalized}
                });
            }
        }
        res.ok = true;
        res.message = "ok";
        res.dataJson = arr.dump();
        return res;
    }

    if (cmd == "debug_state") {
        if (!ctx.editor) { res.message = "EditorState unavailable"; return res; }
        const auto& dbg = ctx.editor->scriptDebugger;
        auto valuesToJson = [](const std::vector<ScriptDebugValue>& vals) {
            json arr = json::array();
            for (const auto& v : vals) {
                arr.push_back(json{{"name", v.name}, {"type", v.type}, {"value", v.value}, {"isArgument", v.isArgument}});
            }
            return arr;
        };
        json bpArr = json::array();
        for (const auto& bp : dbg.breakpoints) {
            bpArr.push_back(json{{"script", bp.script}, {"line", bp.line}, {"enabled", bp.enabled}, {"verified", bp.verified}});
        }
        json stackArr = json::array();
        for (const auto& f : dbg.callStack) {
            stackArr.push_back(json{
                {"level", f.level}, {"script", f.script}, {"function", f.function}, {"line", f.line},
                {"isNative", f.isNative}, {"locals", valuesToJson(f.locals)}, {"upvalues", valuesToJson(f.upvalues)}
            });
        }
        json errs = json::array();
        for (const auto& e : dbg.errors) {
            errs.push_back(json{
                {"script", e.script}, {"function", e.function}, {"line", e.line},
                {"entity", e.entity}, {"message", e.message}
            });
        }
        res.ok = true;
        res.message = "ok";
        res.dataJson = json{
            {"active", dbg.active}, {"paused", dbg.paused}, {"pausedEntity", dbg.pausedEntity},
            {"pausedScript", dbg.pausedScript}, {"pausedFunction", dbg.pausedFunction}, {"pausedLine", dbg.pausedLine},
            {"breakpointHits", dbg.breakpointHits}, {"statusText", dbg.statusText},
            {"breakpoints", bpArr}, {"callStack", stackArr}, {"errors", errs}, {"loadedScripts", dbg.loadedScripts}
        }.dump();
        return res;
    }

    if (cmd == "debug_set_breakpoints") {
        if (!ctx.editor) { res.message = "EditorState unavailable"; return res; }
        auto& list = ctx.editor->scriptDebugger.breakpoints;
        list.clear();
        if (j.contains("breakpoints") && j["breakpoints"].is_array()) {
            for (const auto& item : j["breakpoints"]) {
                if (!item.is_object()) continue;
                ScriptBreakpoint bp;
                bp.script = item.value("script", "");
                bp.line = std::max(1, item.value("line", 1));
                bp.enabled = item.value("enabled", true);
                if (bp.script.empty()) continue;
                list.push_back(std::move(bp));
            }
        }
        res.ok = true;
        res.message = "Breakpoints set (" + std::to_string(list.size()) + ")";
        res.dataJson = json{{"count", list.size()}}.dump();
        return res;
    }

    if (cmd == "debug_add_breakpoint" || cmd == "debug_clear_breakpoints") {
        if (!ctx.editor) { res.message = "EditorState unavailable"; return res; }
        auto& list = ctx.editor->scriptDebugger.breakpoints;
        if (cmd == "debug_clear_breakpoints") {
            list.clear();
            res.ok = true;
            res.message = "Breakpoints cleared";
            res.dataJson = json{{"count", 0}}.dump();
            return res;
        }
        const std::string script = j.value("script", "");
        const int line = std::max(1, j.value("line", 1));
        const bool enabled = j.value("enabled", true);
        if (script.empty()) { res.message = "Provide 'script' and 'line'"; return res; }
        bool exists = false;
        for (auto& bp : list) {
            if (bp.script == script && bp.line == line) {
                bp.enabled = enabled;
                exists = true;
                break;
            }
        }
        if (!exists) list.push_back(ScriptBreakpoint{script, line, enabled, false});
        res.ok = true;
        res.message = exists ? "Breakpoint updated" : "Breakpoint added";
        res.dataJson = json{{"script", script}, {"line", line}, {"enabled", enabled}}.dump();
        return res;
    }

    if (cmd == "debug_pause" || cmd == "debug_continue" || cmd == "debug_step" || cmd == "debug_abort" || cmd == "debug_clear_errors") {
        if (!ctx.editor) { res.message = "EditorState unavailable"; return res; }
        auto& dbg = ctx.editor->scriptDebugger;
        if (cmd == "debug_pause") {
            if (!ctx.editor->isPlaying) { res.message = "Enter play mode before pausing scripts"; return res; }
            dbg.requestPause = true;
            res.message = "Pause requested";
        } else if (cmd == "debug_continue") {
            if (!dbg.paused) { res.message = "Script debugger is not paused"; return res; }
            dbg.requestContinue = true;
            res.message = "Continue requested";
        } else if (cmd == "debug_step") {
            if (!dbg.paused) { res.message = "Script debugger is not paused"; return res; }
            const std::string mode = j.value("mode", "into");
            if (mode == "over") dbg.requestStepOver = true;
            else if (mode == "out") dbg.requestStepOut = true;
            else dbg.requestStepInto = true;
            res.message = "Step requested (" + mode + ")";
        } else if (cmd == "debug_abort") {
            if (!dbg.paused) { res.message = "Script debugger is not paused"; return res; }
            dbg.requestAbort = true;
            res.message = "Abort requested";
        } else {
            dbg.requestClearErrors = true;
            res.message = "Errors cleared";
        }
        res.ok = true;
        return res;
    }

    if (cmd == "load_voxel") {
        if (!ctx.cb.loadVoxel) { res.message = "load_voxel unavailable"; return res; }
        const std::string cfg = j.value("worldConfig", "assets/world/default_open_world.json");
        const bool hasSeed = j.contains("seed") && j["seed"].is_number_integer();
        const uint32_t seed = hasSeed ? j["seed"].get<uint32_t>() : 1337u;
        const bool hasDist = j.contains("renderDistance") && j["renderDistance"].is_number_integer();
        const int dist = hasDist ? std::clamp(j["renderDistance"].get<int>(), 2, 12) : 6;
        res.ok = ctx.cb.loadVoxel(cfg, hasSeed, seed, hasDist, dist);
        res.message = res.ok ? "Loaded Voxel Open World" : "Failed to load Voxel Open World";
        if (res.ok && ctx.cb.voxelStatsJson) res.dataJson = ctx.cb.voxelStatsJson();
        return res;
    }

    if (cmd == "voxel_set_block") {
        if (!ctx.cb.voxelSetBlock) { res.message = "voxel_set_block unavailable"; return res; }
        if (!j.contains("x") || !j["x"].is_number_integer() ||
            !j.contains("y") || !j["y"].is_number_integer() ||
            !j.contains("z") || !j["z"].is_number_integer() ||
            !j.contains("block") || !j["block"].is_string()) {
            res.message = "Provide integer x, y, z and string block";
            return res;
        }
        const int32_t x = j["x"].get<int32_t>();
        const int32_t y = j["y"].get<int32_t>();
        const int32_t z = j["z"].get<int32_t>();
        const std::string block = j["block"].get<std::string>();
        if (block.empty()) {
            res.message = "Field 'block' must be non-empty";
            return res;
        }
        res.ok = ctx.cb.voxelSetBlock(x, y, z, block);
        res.message = res.ok ? ("Set block (" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + ") = " + block)
                             : "voxel_set_block failed (voxel world inactive, out of bounds, unbreakable, or unknown block)";
        res.dataJson = json{{"x", x}, {"y", y}, {"z", z}, {"block", block}}.dump();
        return res;
    }

    if (cmd == "voxel_get_block") {
        if (!ctx.cb.voxelGetBlock) { res.message = "voxel_get_block unavailable"; return res; }
        if (!j.contains("x") || !j["x"].is_number_integer() ||
            !j.contains("y") || !j["y"].is_number_integer() ||
            !j.contains("z") || !j["z"].is_number_integer()) {
            res.message = "Provide integer x, y, z";
            return res;
        }
        const int32_t x = j["x"].get<int32_t>();
        const int32_t y = j["y"].get<int32_t>();
        const int32_t z = j["z"].get<int32_t>();
        const std::string block = ctx.cb.voxelGetBlock(x, y, z);
        res.ok = true;
        res.message = "ok";
        res.dataJson = json{{"x", x}, {"y", y}, {"z", z}, {"block", block}}.dump();
        return res;
    }

    if (cmd == "voxel_stats") {
        if (!ctx.cb.voxelStatsJson) { res.message = "voxel_stats unavailable"; return res; }
        res.ok = true;
        res.message = "ok";
        res.dataJson = ctx.cb.voxelStatsJson();
        return res;
    }

    if (cmd == "quit") {
        if (ctx.cb.requestQuit) ctx.cb.requestQuit();
        res.ok = true;
        res.message = "Quit requested";
        return res;
    }

    res.message = "Unknown command: " + cmd;
    return res;
    } catch (const std::exception& ex) {
        res.ok = false;
        res.message = std::string("Invalid command arguments for '") + cmd + "': " + ex.what();
        return res;
    }
}

void AgentBridge::flushPendingIpc(AgentContext& ctx) {
    if (!pendingIpc_.active) return;

    if (pendingIpc_.waitFrames > 0) {
        --pendingIpc_.waitFrames;
        return;
    }

    const bool stillPending = ctx.cb.isScreenshotPending && ctx.cb.isScreenshotPending();
    std::error_code ec;
    const bool fileReady = pendingIpc_.screenshotPath.empty() ||
        (fs::exists(pendingIpc_.screenshotPath, ec) && !ec && fs::file_size(pendingIpc_.screenshotPath, ec) > 0 && !ec);

    if ((stillPending || !fileReady) && pendingIpc_.maxFramesLeft > 0) {
        --pendingIpc_.maxFramesLeft;
        return;
    }

    json dataVal = nullptr;
    try { dataVal = json::parse(pendingIpc_.dataJson); } catch (...) {}
    const bool ok = fileReady;
    json resultJson{
        {"cmd", pendingIpc_.cmd},
        {"ok", ok},
        {"message", ok ? ("Screenshot saved: " + pendingIpc_.screenshotPath)
                       : ("Screenshot timed out waiting for file: " + pendingIpc_.screenshotPath)},
        {"data", dataVal}
    };
    if (!pendingIpc_.reqId.empty()) resultJson["reqId"] = pendingIpc_.reqId;

    const fs::path resPath = fs::path(ipcDir_) / "result.json";
    writeFileAtomic(resPath.string(), resultJson.dump(2));
    pendingIpc_ = PendingIpcResult{};
    publishState(ctx, true);
}

void AgentBridge::pollIpc(AgentContext& ctx) {
    if (!ipcEnabled_ || pendingIpc_.active) return;
    const fs::path cmdPath = fs::path(ipcDir_) / "cmd.json";
    std::error_code ec;
    if (!fs::exists(cmdPath, ec)) return;

    std::string raw;
    {
        std::ifstream ifs(cmdPath, std::ios::binary);
        if (!ifs.is_open()) return;
        std::ostringstream ss;
        ss << ifs.rdbuf();
        raw = ss.str();
    }
    if (raw.empty()) return;

    json parsed;
    try {
        parsed = json::parse(raw);
    } catch (...) {
        // Might be partially written if writer didn't rename atomically — retry next tick.
        return;
    }

    // Consume cmd.json immediately after parsing succeeds.
    fs::remove(cmdPath, ec);

    std::string reqId;
    if (parsed.is_object() && parsed.contains("id") && parsed["id"].is_string()) {
        reqId = parsed["id"].get<std::string>();
    }

    json resultJson;
    if (parsed.is_array()) {
        json arr = json::array();
        int dummyWait = 0;
        bool dummyShot = false;
        for (size_t i = 0; i < parsed.size(); ++i) {
            BatchCommandResult br = executeJsonCommand(parsed[i].dump(), static_cast<int>(i), ctx, dummyWait, dummyShot);
            json dataVal = nullptr;
            try { dataVal = json::parse(br.dataJson); } catch (...) {}
            arr.push_back(json{{"index", br.index}, {"cmd", br.cmd}, {"ok", br.ok}, {"message", br.message}, {"data", dataVal}});
        }
        resultJson = json{{"ok", true}, {"results", std::move(arr)}};
    } else {
        int waitFrames = 0;
        bool waitShot = false;
        BatchCommandResult br = executeJsonCommand(raw, 0, ctx, waitFrames, waitShot);
        if (waitShot && br.ok) {
            std::string shotPath;
            try {
                const json d = json::parse(br.dataJson);
                shotPath = d.value("path", "");
            } catch (...) {}
            pendingIpc_.active = true;
            pendingIpc_.reqId = reqId;
            pendingIpc_.cmd = br.cmd;
            pendingIpc_.message = br.message;
            pendingIpc_.dataJson = br.dataJson;
            pendingIpc_.screenshotPath = shotPath;
            pendingIpc_.waitFrames = std::max(1, waitFrames);
            pendingIpc_.maxFramesLeft = 45;
            return;
        }
        json dataVal = nullptr;
        try { dataVal = json::parse(br.dataJson); } catch (...) {}
        resultJson = json{
            {"cmd", br.cmd},
            {"ok", br.ok},
            {"message", br.message},
            {"data", dataVal}
        };
        if (!reqId.empty()) resultJson["reqId"] = reqId;
    }

    const fs::path resPath = fs::path(ipcDir_) / "result.json";
    writeFileAtomic(resPath.string(), resultJson.dump(2));
    publishState(ctx, true);
}

void AgentBridge::publishState(const AgentContext& ctx, bool running) {
    if (!ipcEnabled_) return;
    const fs::path statePath = fs::path(ipcDir_) / "state.json";
    writeFileAtomic(statePath.string(), buildStateJson(ctx, running).dump(2));
}

BatchCommandResult AgentBridge::executeActionJson(const std::string& cmdJsonStr, AgentContext& ctx) {
    int waitFrames = 0;
    bool waitShot = false;
    return executeJsonCommand(cmdJsonStr, 0, ctx, waitFrames, waitShot);
}

void AgentBridge::tick(AgentContext& ctx, float dt) {
    // 1. Live IPC mailbox polling
    if (ipcEnabled_) {
        flushPendingIpc(ctx);
        pollIpc(ctx);
        statePublishTimer_ += dt;
        if (statePublishTimer_ >= 0.5f) {
            statePublishTimer_ = 0.0f;
            publishState(ctx, true);
        }
    }

    // 2. Batch command execution
    if (!batchLoaded_) return;

    if (waitingForScreenshot_) {
        if (ctx.cb.isScreenshotPending && ctx.cb.isScreenshotPending()) {
            return;
        }
        waitingForScreenshot_ = false;
    }

    if (waitFramesRemaining_ > 0) {
        --waitFramesRemaining_;
        return;
    }

    while (batchCursor_ < batchCommandsJson_.size()) {
        int waitFrames = 0;
        bool waitShot = false;
        const int idx = static_cast<int>(batchCursor_);
        const std::string cmdStr = batchCommandsJson_[batchCursor_++];
        BatchCommandResult res = executeJsonCommand(cmdStr, idx, ctx, waitFrames, waitShot);
        HELIOS_INFO("Batch", "[{}] {} -> {} ({})", idx, res.cmd, res.ok ? "OK" : "ERR", res.message);
        batchResults_.push_back(std::move(res));

        if (waitShot) waitingForScreenshot_ = true;
        if (waitFrames > 0) {
            waitFramesRemaining_ = waitFrames;
            break;
        }
    }
}

} // namespace helios

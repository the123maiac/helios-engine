#include "core/scene.hpp"
#include "core/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace helios {
namespace {

using json = nlohmann::json;

std::string toLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

LightType parseLightType(const json& j, LightType fallback = LightType::Point) {
    if (!j.contains("type")) return fallback;
    const auto& v = j["type"];
    if (v.is_string()) {
        const std::string t = toLowerCopy(v.get<std::string>());
        if (t == "directional") return LightType::Directional;
        if (t == "spot") return LightType::Spot;
        if (t == "point") return LightType::Point;
        return fallback;
    }
    if (v.is_number_integer()) return static_cast<LightType>(std::clamp(v.get<int>(), 0, 2));
    return fallback;
}

RigidBodyType parseRigidBodyType(const json& j, RigidBodyType fallback = RigidBodyType::Static) {
    if (!j.contains("type")) return fallback;
    const auto& v = j["type"];
    if (v.is_string()) {
        const std::string t = toLowerCopy(v.get<std::string>());
        if (t == "dynamic") return RigidBodyType::Dynamic;
        if (t == "kinematic") return RigidBodyType::Kinematic;
        if (t == "static") return RigidBodyType::Static;
        return fallback;
    }
    if (v.is_number_integer()) return static_cast<RigidBodyType>(std::clamp(v.get<int>(), 0, 2));
    return fallback;
}

ColliderType parseColliderType(const json& j, ColliderType fallback = ColliderType::Box) {
    if (!j.contains("type")) return fallback;
    const auto& v = j["type"];
    if (v.is_string()) {
        const std::string t = toLowerCopy(v.get<std::string>());
        if (t == "sphere") return ColliderType::Sphere;
        if (t == "capsule") return ColliderType::Capsule;
        if (t == "mesh") return ColliderType::Mesh;
        if (t == "box") return ColliderType::Box;
        return fallback;
    }
    if (v.is_number_integer()) return static_cast<ColliderType>(std::clamp(v.get<int>(), 0, 3));
    return fallback;
}

json vec3ToJson(const glm::vec3& v) {
    return json::array({v.x, v.y, v.z});
}

json vec4ToJson(const glm::vec4& v) {
    return json::array({v.x, v.y, v.z, v.w});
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

void jsonToSettings(const json& j, RenderSettings& s) {
    if (!j.is_object()) return;
    s.timeOfDay           = j.value("timeOfDay", s.timeOfDay);
    s.sunAzimuth          = j.value("sunAzimuth", s.sunAzimuth);
    s.sunIntensity        = j.value("sunIntensity", s.sunIntensity);
    s.fogDensity          = j.value("fogDensity", s.fogDensity);
    s.fogHeightFalloff    = j.value("fogHeightFalloff", s.fogHeightFalloff);
    s.volumetricIntensity = j.value("volumetricIntensity", s.volumetricIntensity);
    s.gtaoStrength        = j.value("gtaoStrength", s.gtaoStrength);
    s.ssgiStrength        = j.value("ssgiStrength", s.ssgiStrength);
    s.ssrStrength         = j.value("ssrStrength", s.ssrStrength);
    s.bloomIntensity      = j.value("bloomIntensity", s.bloomIntensity);
    s.exposureBias        = j.value("exposureBias", s.exposureBias);
    s.autoExposure        = j.value("autoExposure", s.autoExposure);
    s.taaEnabled          = j.value("taaEnabled", s.taaEnabled);
    s.shadowsEnabled      = j.value("shadowsEnabled", s.shadowsEnabled);
    s.fogEnabled          = j.value("fogEnabled", s.fogEnabled);
    s.iblEnabled          = j.value("iblEnabled", s.iblEnabled);
    s.dustEnabled         = j.value("dustEnabled", s.dustEnabled);
    s.tonemapMode         = j.value("tonemapMode", s.tonemapMode);
    s.renderScale         = j.value("renderScale", s.renderScale);
    s.dynamicRes          = j.value("dynamicRes", s.dynamicRes);
    s.targetFps           = j.value("targetFps", s.targetFps);
    s.vsync               = j.value("vsync", s.vsync);
    s.wireframe           = j.value("wireframe", s.wireframe);
    s.showDebugBounds     = j.value("showDebugBounds", s.showDebugBounds);
    s.waterLevel          = j.value("waterLevel", s.waterLevel);
    if (j.contains("skyTint")) s.skyTint = jsonToVec3(j["skyTint"], s.skyTint);
    s.rayTracingEnabled   = j.value("rayTracingEnabled", s.rayTracingEnabled);
    s.rtShadows           = j.value("rtShadows", s.rtShadows);
    s.rtReflections       = j.value("rtReflections", s.rtReflections);
    s.rtGi                = j.value("rtGi", s.rtGi);
    s.upscalerMode        = j.value("upscalerMode", s.upscalerMode);
    s.qualityPreset       = j.value("qualityPreset", s.qualityPreset);
    s.clusteredLighting   = j.value("clusteredLighting", s.clusteredLighting);
    s.meshletCulling      = j.value("meshletCulling", s.meshletCulling);
    s.foliageEnabled      = j.value("foliageEnabled", s.foliageEnabled);
    s.windSpeed           = j.value("windSpeed", s.windSpeed);
    s.windDirectionDeg    = j.value("windDirectionDeg", s.windDirectionDeg);
}

} // namespace

std::string SceneSerializer::serializeToString(
    const Registry& registry,
    const RenderSettings& settings) {
    json root;
    root["version"] = 1;
    root["engine"] = "Helios Engine";
    root["renderSettings"] = settingsToJson(settings);

    json entitiesJson = json::array();
    for (EntityId id : registry.entities()) {
        json e;
        e["id"] = id;
        e["name"] = registry.getName(id);
        if (const auto* tag = registry.tryGet<TagComponent>(id)) {
            e["tag"] = tag->tag;
            if (!tag->prefabSource.empty()) {
                e["prefabSource"] = tag->prefabSource;
            }
        }
        const EntityId parent = registry.getParent(id);
        if (parent != kInvalidEntity) {
            e["parent"] = parent;
        }
        if (const auto* tf = registry.tryGet<TransformComponent>(id)) {
            e["transform"] = {
                {"position", vec3ToJson(tf->position)},
                {"rotationDeg", vec3ToJson(tf->eulerDegrees())},
                {"rotationQuat", json::array({tf->rotation.w, tf->rotation.x, tf->rotation.y, tf->rotation.z})},
                {"scale", vec3ToJson(tf->scale)}
            };
        }
        if (const auto* mr = registry.tryGet<MeshRendererComponent>(id)) {
            e["meshRenderer"] = {
                {"meshName", mr->meshName},
                {"materialName", mr->materialName},
                {"castShadows", mr->castShadows},
                {"visible", mr->visible},
                {"albedoTint", vec4ToJson(mr->albedoTint)},
                {"roughnessMul", mr->roughnessMul},
                {"metallicMul", mr->metallicMul},
                {"emissiveMul", mr->emissiveMul}
            };
        }
        if (const auto* lc = registry.tryGet<LightComponent>(id)) {
            e["light"] = {
                {"type", static_cast<uint32_t>(lc->type)},
                {"color", vec3ToJson(lc->color)},
                {"intensity", lc->intensity},
                {"range", lc->range},
                {"innerConeDeg", glm::degrees(lc->innerCone)},
                {"outerConeDeg", glm::degrees(lc->outerCone)},
                {"castShadows", lc->castShadows}
            };
        }
        if (const auto* rb = registry.tryGet<RigidBodyComponent>(id)) {
            e["rigidBody"] = {
                {"type", static_cast<uint32_t>(rb->type)},
                {"mass", rb->mass},
                {"friction", rb->friction},
                {"restitution", rb->restitution},
                {"linearVelocity", vec3ToJson(rb->linearVelocity)},
                {"angularVelocity", vec3ToJson(rb->angularVelocity)},
                {"enabled", rb->enabled}
            };
        }
        if (const auto* col = registry.tryGet<ColliderComponent>(id)) {
            e["collider"] = {
                {"type", static_cast<uint32_t>(col->type)},
                {"halfExtents", vec3ToJson(col->halfExtents)},
                {"radius", col->radius},
                {"height", col->height},
                {"offset", vec3ToJson(col->offset)}
            };
        }
        if (const auto* aud = registry.tryGet<AudioSourceComponent>(id)) {
            e["audioSource"] = {
                {"clipName", aud->clipName},
                {"volume", aud->volume},
                {"minDist", aud->minDist},
                {"maxDist", aud->maxDist},
                {"loop", aud->loop},
                {"spatial", aud->spatial},
                {"playing", aud->playing}
            };
        }
        if (const auto* sc = registry.tryGet<ScriptComponent>(id)) {
            e["script"] = {
                {"scriptPath", sc->scriptPath},
                {"enabled", sc->enabled}
            };
        }
        if (const auto* cam = registry.tryGet<CameraComponent>(id)) {
            e["camera"] = {
                {"fovDeg", cam->fovDeg},
                {"nearPlane", cam->nearPlane},
                {"farPlane", cam->farPlane},
                {"primary", cam->primary}
            };
        }
        if (const auto* pc = registry.tryGet<PlayerControllerComponent>(id)) {
            e["playerController"] = {
                {"moveSpeed", pc->moveSpeed},
                {"sprintMultiplier", pc->sprintMultiplier},
                {"jumpSpeed", pc->jumpSpeed},
                {"height", pc->height},
                {"radius", pc->radius},
                {"eyeHeight", pc->eyeHeight}
            };
        }
        if (const auto* ter = registry.tryGet<TerrainComponent>(id)) {
            e["terrain"] = {
                {"resolution", ter->resolution},
                {"worldSize", ter->worldSize},
                {"maxHeight", ter->maxHeight},
                {"seed", ter->seed},
                {"heightmapPath", ter->heightmapPath},
                {"uvTiling", ter->uvTiling},
                {"castShadows", ter->castShadows}
            };
        }
        if (const auto* fol = registry.tryGet<FoliageComponent>(id)) {
            e["foliage"] = {
                {"meshName", fol->meshName},
                {"materialName", fol->materialName},
                {"density", fol->density},
                {"maxInstances", fol->maxInstances},
                {"radius", fol->radius},
                {"minScale", fol->minScale},
                {"maxScale", fol->maxScale},
                {"windStrength", fol->windStrength},
                {"seed", fol->seed},
                {"alignToSlope", fol->alignToSlope},
                {"castShadows", fol->castShadows}
            };
        }
        if (const auto* sk = registry.tryGet<SkeletonComponent>(id)) {
            json ibmArr = json::array();
            for (const auto& m : sk->inverseBindMatrices) {
                json mj = json::array();
                for (int c = 0; c < 4; ++c)
                    for (int r = 0; r < 4; ++r)
                        mj.push_back(m[c][r]);
                ibmArr.push_back(std::move(mj));
            }
            json posArr = json::array();
            for (const auto& p : sk->restLocalPos) posArr.push_back(vec3ToJson(p));
            json rotArr = json::array();
            for (const auto& q : sk->restLocalRot) rotArr.push_back(json::array({q.w, q.x, q.y, q.z}));
            json sclArr = json::array();
            for (const auto& s : sk->restLocalScale) sclArr.push_back(vec3ToJson(s));
            e["skeleton"] = {
                {"jointCount", sk->jointCount},
                {"parentIndices", sk->parentIndices},
                {"boneNames", sk->boneNames},
                {"inverseBindMatrices", std::move(ibmArr)},
                {"restLocalPos", std::move(posArr)},
                {"restLocalRot", std::move(rotArr)},
                {"restLocalScale", std::move(sclArr)}
            };
        }
        if (const auto* anim = registry.tryGet<AnimatorComponent>(id)) {
            e["animator"] = {
                {"clipName", anim->clipName},
                {"time", anim->time},
                {"speed", anim->speed},
                {"playing", anim->playing},
                {"loop", anim->loop},
                {"blendDuration", anim->blendDuration}
            };
        }
        if (const auto* rz = registry.tryGet<AudioReverbZoneComponent>(id)) {
            e["audioReverbZone"] = {
                {"halfExtents", vec3ToJson(rz->halfExtents)},
                {"decayTime", rz->decayTime},
                {"wetMix", rz->wetMix},
                {"occlusion", rz->occlusion}
            };
        }
        if (const auto* jc = registry.tryGet<JointComponent>(id)) {
            e["joint"] = {
                {"type", static_cast<uint32_t>(jc->type)},
                {"connectedEntity", jc->connectedEntity},
                {"anchorLocal", vec3ToJson(jc->anchorLocal)},
                {"axisLocal", vec3ToJson(jc->axisLocal)},
                {"minAngleDeg", jc->minAngleDeg},
                {"maxAngleDeg", jc->maxAngleDeg},
                {"minDistance", jc->minDistance},
                {"maxDistance", jc->maxDistance}
            };
        }
        if (const auto* vc = registry.tryGet<VehicleComponent>(id)) {
            e["vehicle"] = {
                {"enabled", vc->enabled},
                {"chassisMass", vc->chassisMass},
                {"chassisHalfExtents", vec3ToJson(vc->chassisHalfExtents)},
                {"wheelRadius", vc->wheelRadius},
                {"wheelWidth", vc->wheelWidth},
                {"suspensionMinLen", vc->suspensionMinLen},
                {"suspensionMaxLen", vc->suspensionMaxLen},
                {"halfTrack", vc->halfTrack},
                {"frontAxleZ", vc->frontAxleZ},
                {"rearAxleZ", vc->rearAxleZ},
                {"wheelMountY", vc->wheelMountY},
                {"maxEngineTorque", vc->maxEngineTorque},
                {"maxSteerDeg", vc->maxSteerDeg}
            };
        }
        entitiesJson.push_back(std::move(e));
    }

    root["entities"] = std::move(entitiesJson);
    return root.dump(2);
}

bool SceneSerializer::deserializeFromString(
    const std::string& jsonText,
    Registry& registry,
    RenderSettings& settings) {
    json root;
    try {
        root = json::parse(jsonText);
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Scene", "Failed to parse scene JSON: {}", ex.what());
        return false;
    }

    if (!root.is_object()) {
        HELIOS_ERROR("Scene", "Invalid scene root object");
        return false;
    }

    registry.clear();
    if (root.contains("renderSettings")) {
        jsonToSettings(root["renderSettings"], settings);
    }

    try {
    std::vector<std::pair<EntityId, EntityId>> parentLinks;
    if (root.contains("entities") && root["entities"].is_array()) {
        for (const auto& e : root["entities"]) {
            if (!e.is_object()) continue;
            const EntityId reqId = e.value("id", kInvalidEntity);
            const std::string name = e.value("name", "Entity");
            const EntityId id = (reqId != kInvalidEntity)
                ? registry.createEntityWithId(reqId, name)
                : registry.createEntity(name);

            if ((e.contains("tag") && e["tag"].is_string()) || (e.contains("prefabSource") && e["prefabSource"].is_string())) {
                TagComponent tc;
                if (e.contains("tag") && e["tag"].is_string()) tc.tag = e["tag"].get<std::string>();
                if (e.contains("prefabSource") && e["prefabSource"].is_string()) tc.prefabSource = e["prefabSource"].get<std::string>();
                registry.add<TagComponent>(id, std::move(tc));
            }
            if (e.contains("parent")) {
                const EntityId pid = e["parent"].get<EntityId>();
                if (pid != kInvalidEntity) parentLinks.emplace_back(id, pid);
            }
            if (e.contains("transform") && e["transform"].is_object()) {
                const auto& tj = e["transform"];
                auto& tf = registry.get<TransformComponent>(id);
                if (tj.contains("position")) tf.position = jsonToVec3(tj["position"], tf.position);
                if (tj.contains("rotationQuat") && tj["rotationQuat"].is_array() && tj["rotationQuat"].size() == 4) {
                    const auto& q = tj["rotationQuat"];
                    tf.rotation = glm::normalize(glm::quat(q[0].get<float>(), q[1].get<float>(), q[2].get<float>(), q[3].get<float>()));
                } else if (tj.contains("rotationDeg")) {
                    tf.setEulerDegrees(jsonToVec3(tj["rotationDeg"]));
                }
                if (tj.contains("scale")) tf.scale = jsonToVec3(tj["scale"], tf.scale);
                tf.dirty = true;
            }
            if (e.contains("meshRenderer") && e["meshRenderer"].is_object()) {
                const auto& mj = e["meshRenderer"];
                auto& mr = registry.add<MeshRendererComponent>(id);
                mr.meshName     = mj.value("meshName", "");
                mr.materialName = mj.value("materialName", "");
                mr.castShadows  = mj.value("castShadows", true);
                mr.visible      = mj.value("visible", true);
                if (mj.contains("albedoTint")) mr.albedoTint = jsonToVec4(mj["albedoTint"], mr.albedoTint);
                mr.roughnessMul = mj.value("roughnessMul", 1.0f);
                mr.metallicMul  = mj.value("metallicMul", 1.0f);
                mr.emissiveMul  = mj.value("emissiveMul", 1.0f);
            }
            if (e.contains("light") && e["light"].is_object()) {
                const auto& lj = e["light"];
                auto& lc = registry.add<LightComponent>(id);
                lc.type        = parseLightType(lj, LightType::Point);
                if (lj.contains("color")) lc.color = jsonToVec3(lj["color"], lc.color);
                lc.intensity   = lj.value("intensity", 10.0f);
                lc.range       = lj.value("range", 14.0f);
                lc.innerCone   = glm::radians(lj.value("innerConeDeg", 20.0f));
                lc.outerCone   = glm::radians(lj.value("outerConeDeg", 35.0f));
                lc.castShadows = lj.value("castShadows", false);
            }
            if (e.contains("rigidBody") && e["rigidBody"].is_object()) {
                const auto& rj = e["rigidBody"];
                auto& rb = registry.add<RigidBodyComponent>(id);
                rb.type            = parseRigidBodyType(rj, RigidBodyType::Static);
                rb.mass            = rj.value("mass", 1.0f);
                rb.friction        = rj.value("friction", 0.6f);
                rb.restitution     = rj.value("restitution", 0.15f);
                if (rj.contains("linearVelocity")) rb.linearVelocity = jsonToVec3(rj["linearVelocity"]);
                if (rj.contains("angularVelocity")) rb.angularVelocity = jsonToVec3(rj["angularVelocity"]);
                rb.enabled         = rj.value("enabled", true);
            }
            if (e.contains("collider") && e["collider"].is_object()) {
                const auto& cj = e["collider"];
                auto& col = registry.add<ColliderComponent>(id);
                col.type = parseColliderType(cj, ColliderType::Box);
                if (cj.contains("halfExtents")) col.halfExtents = jsonToVec3(cj["halfExtents"], col.halfExtents);
                col.radius = cj.value("radius", 0.5f);
                col.height = cj.value("height", 1.8f);
                if (cj.contains("offset")) col.offset = jsonToVec3(cj["offset"]);
            }
            if (e.contains("vehicle") && e["vehicle"].is_object()) {
                const auto& vj = e["vehicle"];
                auto& vc = registry.add<VehicleComponent>(id);
                vc.enabled = vj.value("enabled", true);
                vc.chassisMass = vj.value("chassisMass", vc.chassisMass);
                if (vj.contains("chassisHalfExtents")) vc.chassisHalfExtents = jsonToVec3(vj["chassisHalfExtents"], vc.chassisHalfExtents);
                vc.wheelRadius = vj.value("wheelRadius", vc.wheelRadius);
                vc.wheelWidth = vj.value("wheelWidth", vc.wheelWidth);
                vc.suspensionMinLen = vj.value("suspensionMinLen", vc.suspensionMinLen);
                vc.suspensionMaxLen = vj.value("suspensionMaxLen", vc.suspensionMaxLen);
                vc.halfTrack = vj.value("halfTrack", vc.halfTrack);
                vc.frontAxleZ = vj.value("frontAxleZ", vc.frontAxleZ);
                vc.rearAxleZ = vj.value("rearAxleZ", vc.rearAxleZ);
                vc.wheelMountY = vj.value("wheelMountY", vc.wheelMountY);
                vc.maxEngineTorque = vj.value("maxEngineTorque", vc.maxEngineTorque);
                vc.maxSteerDeg = vj.value("maxSteerDeg", vc.maxSteerDeg);
            }
            if (e.contains("audioSource") && e["audioSource"].is_object()) {
                const auto& aj = e["audioSource"];
                auto& aud = registry.add<AudioSourceComponent>(id);
                aud.clipName = aj.value("clipName", "");
                aud.volume   = aj.value("volume", 1.0f);
                aud.minDist  = aj.value("minDist", 1.5f);
                aud.maxDist  = aj.value("maxDist", 28.0f);
                aud.loop     = aj.value("loop", false);
                aud.spatial  = aj.value("spatial", true);
                aud.playing  = aj.value("playing", false);
            }
            if (e.contains("script") && e["script"].is_object()) {
                const auto& sj = e["script"];
                auto& sc = registry.add<ScriptComponent>(id);
                sc.scriptPath = sj.value("scriptPath", "");
                sc.enabled    = sj.value("enabled", true);
            }
            if (e.contains("camera") && e["camera"].is_object()) {
                const auto& kj = e["camera"];
                auto& cam = registry.add<CameraComponent>(id);
                cam.fovDeg    = kj.value("fovDeg", 58.0f);
                cam.nearPlane = kj.value("nearPlane", 0.1f);
                cam.farPlane  = kj.value("farPlane", 450.0f);
                cam.primary   = kj.value("primary", false);
            }
            if (e.contains("playerController") && e["playerController"].is_object()) {
                const auto& pj = e["playerController"];
                auto& pc = registry.add<PlayerControllerComponent>(id);
                pc.moveSpeed        = pj.value("moveSpeed", 5.5f);
                pc.sprintMultiplier = pj.value("sprintMultiplier", 1.75f);
                pc.jumpSpeed        = pj.value("jumpSpeed", 5.8f);
                pc.height           = pj.value("height", 1.8f);
                pc.radius           = pj.value("radius", 0.35f);
                pc.eyeHeight        = pj.value("eyeHeight", 1.62f);
            }
            if (e.contains("terrain") && e["terrain"].is_object()) {
                const auto& tj = e["terrain"];
                auto& ter = registry.add<TerrainComponent>(id);
                ter.resolution    = tj.value("resolution", 128u);
                ter.worldSize     = tj.value("worldSize", 120.0f);
                ter.maxHeight     = tj.value("maxHeight", 14.0f);
                ter.seed          = tj.value("seed", 42u);
                ter.heightmapPath = tj.value("heightmapPath", "");
                ter.uvTiling      = tj.value("uvTiling", 14.0f);
                ter.castShadows   = tj.value("castShadows", true);
                ter.dirty         = true;
            }
            if (e.contains("foliage") && e["foliage"].is_object()) {
                const auto& fj = e["foliage"];
                auto& fol = registry.add<FoliageComponent>(id);
                fol.meshName     = fj.value("meshName", "");
                fol.materialName = fj.value("materialName", "");
                fol.density      = fj.value("density", 0.8f);
                fol.maxInstances = fj.value("maxInstances", 4096u);
                fol.radius       = fj.value("radius", 48.0f);
                fol.minScale     = fj.value("minScale", 0.75f);
                fol.maxScale     = fj.value("maxScale", 1.35f);
                fol.windStrength = fj.value("windStrength", 0.35f);
                fol.seed         = fj.value("seed", 1337u);
                fol.alignToSlope = fj.value("alignToSlope", true);
                fol.castShadows  = fj.value("castShadows", false);
                fol.dirty        = true;
            }
            if (e.contains("skeleton") && e["skeleton"].is_object()) {
                const auto& skj = e["skeleton"];
                auto& sk = registry.add<SkeletonComponent>(id);
                sk.jointCount = skj.value("jointCount", 0u);
                if (skj.contains("parentIndices") && skj["parentIndices"].is_array()) {
                    sk.parentIndices = skj["parentIndices"].get<std::vector<int32_t>>();
                }
                if (skj.contains("boneNames") && skj["boneNames"].is_array()) {
                    sk.boneNames = skj["boneNames"].get<std::vector<std::string>>();
                }
                if (skj.contains("inverseBindMatrices") && skj["inverseBindMatrices"].is_array()) {
                    for (const auto& mj : skj["inverseBindMatrices"]) {
                        if (mj.is_array() && mj.size() == 16) {
                            glm::mat4 m(1.0f);
                            int k = 0;
                            for (int c = 0; c < 4; ++c)
                                for (int r = 0; r < 4; ++r)
                                    m[c][r] = mj[k++].get<float>();
                            sk.inverseBindMatrices.push_back(m);
                        }
                    }
                }
                if (skj.contains("restLocalPos") && skj["restLocalPos"].is_array()) {
                    for (const auto& pv : skj["restLocalPos"]) sk.restLocalPos.push_back(jsonToVec3(pv));
                }
                if (skj.contains("restLocalRot") && skj["restLocalRot"].is_array()) {
                    for (const auto& rv : skj["restLocalRot"]) {
                        if (rv.is_array() && rv.size() == 4) {
                            sk.restLocalRot.emplace_back(rv[0].get<float>(), rv[1].get<float>(), rv[2].get<float>(), rv[3].get<float>());
                        }
                    }
                }
                if (skj.contains("restLocalScale") && skj["restLocalScale"].is_array()) {
                    for (const auto& sv : skj["restLocalScale"]) sk.restLocalScale.push_back(jsonToVec3(sv, glm::vec3(1.0f)));
                }
                sk.finalSkinMatrices.assign(sk.jointCount, glm::mat4(1.0f));
            }
            if (e.contains("animator") && e["animator"].is_object()) {
                const auto& aj = e["animator"];
                auto& anim = registry.add<AnimatorComponent>(id);
                anim.clipName      = aj.value("clipName", "");
                anim.time          = aj.value("time", 0.0f);
                anim.speed         = aj.value("speed", 1.0f);
                anim.playing       = aj.value("playing", true);
                anim.loop          = aj.value("loop", true);
                anim.blendDuration = aj.value("blendDuration", 0.25f);
            }
            if (e.contains("audioReverbZone") && e["audioReverbZone"].is_object()) {
                const auto& rzj = e["audioReverbZone"];
                auto& rz = registry.add<AudioReverbZoneComponent>(id);
                if (rzj.contains("halfExtents")) rz.halfExtents = jsonToVec3(rzj["halfExtents"], rz.halfExtents);
                rz.decayTime = rzj.value("decayTime", 1.8f);
                rz.wetMix    = rzj.value("wetMix", 0.32f);
                rz.occlusion = rzj.value("occlusion", true);
            }
            if (e.contains("joint") && e["joint"].is_object()) {
                const auto& jj = e["joint"];
                auto& jc = registry.add<JointComponent>(id);
                if (jj.contains("type") && jj["type"].is_string()) {
                    const std::string t = toLowerCopy(jj["type"].get<std::string>());
                    if (t == "fixed") jc.type = JointType::Fixed;
                    else if (t == "distance") jc.type = JointType::Distance;
                    else jc.type = JointType::Hinge;
                } else {
                    jc.type = static_cast<JointType>(std::clamp(jj.value("type", 1), 0, 2));
                }
                jc.connectedEntity = jj.value("connectedEntity", kInvalidEntity);
                if (jj.contains("anchorLocal")) jc.anchorLocal = jsonToVec3(jj["anchorLocal"]);
                if (jj.contains("axisLocal")) jc.axisLocal = jsonToVec3(jj["axisLocal"], {0.0f, 0.0f, 1.0f});
                jc.minAngleDeg = jj.value("minAngleDeg", -85.0f);
                jc.maxAngleDeg = jj.value("maxAngleDeg", 85.0f);
                jc.minDistance = jj.value("minDistance", 0.5f);
                jc.maxDistance = jj.value("maxDistance", 3.0f);
            }
        }
    }

    for (const auto& [child, parent] : parentLinks) {
        registry.setParent(child, parent);
    }

    registry.updateHierarchy();
    registry.snapshotPrevTransforms();
    return true;
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Scene", "Failed to deserialize scene JSON: {}", ex.what());
        registry.clear();
        return false;
    }
}

bool SceneSerializer::saveToFile(
    const std::string& path,
    const Registry& registry,
    const RenderSettings& settings) {
    try {
        const std::filesystem::path p(path);
        if (p.has_parent_path()) {
            std::filesystem::create_directories(p.parent_path());
        }
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            HELIOS_ERROR("Scene", "Unable to open file for writing: {}", path);
            return false;
        }
        const std::string text = serializeToString(registry, settings);
        ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
        ofs.close();
        HELIOS_INFO("Scene", "Saved scene ({} entities) to {}", registry.entityCount(), path);
        return true;
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Scene", "Exception saving scene {}: {}", path, ex.what());
        return false;
    }
}

bool SceneSerializer::loadFromFile(
    const std::string& path,
    Registry& registry,
    RenderSettings& settings) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        HELIOS_ERROR("Scene", "Unable to open scene file: {}", path);
        return false;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    const bool ok = deserializeFromString(ss.str(), registry, settings);
    if (ok) {
        HELIOS_INFO("Scene", "Loaded scene ({} entities) from {}", registry.entityCount(), path);
    }
    return ok;
}

} // namespace helios

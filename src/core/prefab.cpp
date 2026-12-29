#include "core/prefab.hpp"
#include "core/log.hpp"
#include "core/scene.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stack>
#include <unordered_map>

namespace helios {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

std::string resolvePrefabPath(const std::string& path) {
    if (path.empty()) return path;
    if (fs::exists(path)) return path;
    const std::string candidates[] = {
        "assets/prefabs/" + path,
        "assets/prefabs/" + path + ".prefab.json",
        "assets/" + path,
        "../assets/prefabs/" + path,
        "../assets/" + path,
        "../../assets/prefabs/" + path
    };
    for (const auto& c : candidates) {
        if (fs::exists(c)) return c;
    }
    return path;
}

} // namespace

bool PrefabSystem::savePrefab(const std::string& path, const Registry& registry, EntityId rootEntity) {
    if (!registry.isAlive(rootEntity)) {
        HELIOS_ERROR("Prefab", "Cannot save invalid entity {} as prefab", rootEntity);
        return false;
    }

    // Collect full subtree iteratively.
    std::vector<EntityId> subtree;
    std::stack<EntityId> stack;
    stack.push(rootEntity);
    while (!stack.empty()) {
        const EntityId curr = stack.top();
        stack.pop();
        if (!registry.isAlive(curr)) continue;
        subtree.push_back(curr);
        for (EntityId child : registry.getChildren(curr)) {
            stack.push(child);
        }
    }

    // Build a temporary mini-registry preserving subtree parent links and relative root transform.
    std::unordered_map<EntityId, EntityId> tempMap;
    Registry temp;
    RenderSettings dummySettings;
    const std::string fullJson = SceneSerializer::serializeToString(registry, dummySettings);
    json fullDoc;
    try {
        fullDoc = json::parse(fullJson);
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Prefab", "Failed to serialize scene for prefab: {}", ex.what());
        return false;
    }

    std::unordered_map<uint32_t, bool> inSubtree;
    for (EntityId id : subtree) inSubtree[id] = true;

    json entitiesJson = json::array();
    if (fullDoc.contains("entities") && fullDoc["entities"].is_array()) {
        for (auto e : fullDoc["entities"]) {
            if (!e.is_object() || !e.contains("id")) continue;
            const uint32_t eid = e["id"].get<uint32_t>();
            if (!inSubtree.count(eid)) continue;
            if (eid == rootEntity) {
                e.erase("parent");
                if (e.contains("transform") && e["transform"].is_object()) {
                    e["transform"]["position"] = json::array({0.0f, 0.0f, 0.0f});
                }
            } else if (e.contains("parent")) {
                const uint32_t pid = e["parent"].get<uint32_t>();
                if (!inSubtree.count(pid)) e.erase("parent");
            }
            entitiesJson.push_back(std::move(e));
        }
    }

    json prefab{
        {"version", 1},
        {"engine", "Helios Engine"},
        {"type", "prefab"},
        {"rootId", rootEntity},
        {"rootName", registry.getName(rootEntity)},
        {"entities", std::move(entitiesJson)}
    };

    try {
        const fs::path p(path);
        if (p.has_parent_path()) fs::create_directories(p.parent_path());
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            HELIOS_ERROR("Prefab", "Unable to write prefab file: {}", path);
            return false;
        }
        const std::string text = prefab.dump(2);
        ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
        ofs.put('\n');
        HELIOS_INFO("Prefab", "Saved prefab '{}' ({} entities) to {}", registry.getName(rootEntity), subtree.size(), path);
        return true;
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Prefab", "Exception saving prefab '{}': {}", path, ex.what());
        return false;
    }
}

EntityId PrefabSystem::instantiatePrefab(
    const std::string& path,
    Registry& registry,
    const AssetLibrary& assets,
    const glm::vec3& position,
    EntityId parent,
    bool useOverridePos) {
    const std::string resolved = resolvePrefabPath(path);
    std::ifstream ifs(resolved, std::ios::binary);
    if (!ifs.is_open()) {
        HELIOS_ERROR("Prefab", "Unable to open prefab file: {}", path);
        return kInvalidEntity;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();

    json doc;
    try {
        doc = json::parse(ss.str());
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Prefab", "Invalid prefab JSON '{}': {}", resolved, ex.what());
        return kInvalidEntity;
    }

    if (!doc.is_object() || !doc.contains("entities") || !doc["entities"].is_array() || doc["entities"].empty()) {
        HELIOS_ERROR("Prefab", "Prefab '{}' has no entities", resolved);
        return kInvalidEntity;
    }

    // Load entities into a temporary Registry so all SceneSerializer component decoders stay unified!
    Registry temp;
    RenderSettings dummy;
    if (!SceneSerializer::deserializeFromString(doc.dump(), temp, dummy)) {
        return kInvalidEntity;
    }

    const uint32_t savedRootId = doc.value("rootId", 0u);
    std::unordered_map<EntityId, EntityId> remap;
    EntityId spawnedRoot = kInvalidEntity;

    for (EntityId oldId : temp.entities()) {
        const EntityId newId = registry.createEntity(temp.getName(oldId));
        remap[oldId] = newId;
        if (oldId == savedRootId || (spawnedRoot == kInvalidEntity && temp.getParent(oldId) == kInvalidEntity)) {
            spawnedRoot = newId;
        }
    }

    auto copyIfPresent = [&]<typename T>() {
        for (EntityId oldId : temp.entities()) {
            if (const auto* comp = temp.tryGet<T>(oldId)) {
                registry.add<T>(remap[oldId], *comp);
            }
        }
    };

    copyIfPresent.template operator()<TagComponent>();
    copyIfPresent.template operator()<TransformComponent>();
    copyIfPresent.template operator()<MeshRendererComponent>();
    copyIfPresent.template operator()<LightComponent>();
    copyIfPresent.template operator()<RigidBodyComponent>();
    copyIfPresent.template operator()<ColliderComponent>();
    copyIfPresent.template operator()<AudioSourceComponent>();
    copyIfPresent.template operator()<ScriptComponent>();
    copyIfPresent.template operator()<CameraComponent>();
    copyIfPresent.template operator()<PlayerControllerComponent>();
    copyIfPresent.template operator()<TerrainComponent>();
    copyIfPresent.template operator()<FoliageComponent>();
    copyIfPresent.template operator()<SkeletonComponent>();
    copyIfPresent.template operator()<AnimatorComponent>();
    copyIfPresent.template operator()<AudioReverbZoneComponent>();

    // Remap joints and mesh/material handles cleanly.
    for (EntityId oldId : temp.entities()) {
        const EntityId newId = remap[oldId];
        if (const auto* jc = temp.tryGet<JointComponent>(oldId)) {
            JointComponent mapped = *jc;
            if (mapped.connectedEntity != kInvalidEntity) {
                auto it = remap.find(mapped.connectedEntity);
                mapped.connectedEntity = (it != remap.end()) ? it->second : kInvalidEntity;
            }
            registry.add<JointComponent>(newId, mapped);
        }
        if (auto* mr = registry.tryGet<MeshRendererComponent>(newId)) {
            if (!mr->meshName.empty()) {
                const int32_t mIdx = assets.findMeshIndex(mr->meshName);
                if (mIdx >= 0) mr->meshHandle = static_cast<uint32_t>(mIdx + 1);
            }
            if (!mr->materialName.empty()) {
                const int32_t mtIdx = assets.findMaterialIndex(mr->materialName);
                if (mtIdx >= 0) mr->materialHandle = static_cast<uint32_t>(mtIdx + 1);
            }
        }
        if (auto* tf = registry.tryGet<TransformComponent>(newId)) {
            tf->dirty = true;
        }
    }

    // Reconstruct hierarchy links using remapped IDs.
    for (EntityId oldId : temp.entities()) {
        const EntityId oldParent = temp.getParent(oldId);
        if (oldParent != kInvalidEntity && remap.count(oldParent)) {
            registry.setParent(remap[oldId], remap[oldParent]);
        }
    }

    if (spawnedRoot != kInvalidEntity) {
        if (useOverridePos) {
            if (auto* tf = registry.tryGet<TransformComponent>(spawnedRoot)) {
                tf->position = position;
                tf->dirty = true;
            }
        }
        if (parent != kInvalidEntity && registry.isAlive(parent)) {
            registry.setParent(spawnedRoot, parent);
        }
        auto& tag = registry.has<TagComponent>(spawnedRoot)
            ? registry.get<TagComponent>(spawnedRoot)
            : registry.add<TagComponent>(spawnedRoot);
        tag.prefabSource = resolved;
    }

    registry.updateHierarchy();
    HELIOS_INFO("Prefab", "Instantiated prefab '{}' ({} entities) as root {}", resolved, remap.size(), spawnedRoot);
    return spawnedRoot;
}

std::vector<std::string> PrefabSystem::listPrefabs(const std::string& dir) {
    std::vector<std::string> out;
    std::string target = dir;
    if (!fs::exists(target)) {
        const std::string candidates[] = {"assets/prefabs", "../assets/prefabs", "../../assets/prefabs"};
        for (const auto& c : candidates) {
            if (fs::exists(c)) { target = c; break; }
        }
    }
    if (!fs::exists(target) || !fs::is_directory(target)) return out;
    for (const auto& entry : fs::directory_iterator(target)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        if (name.ends_with(".prefab.json") || name.ends_with(".json")) {
            out.push_back(entry.path().generic_string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace helios

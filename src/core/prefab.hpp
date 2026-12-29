#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"

#include <string>
#include <vector>

namespace helios {

class PrefabSystem {
public:
    // Saves rootEntity and its full descendant subtree into a JSON prefab file.
    static bool savePrefab(const std::string& path, const Registry& registry, EntityId rootEntity);

    // Instantiates a prefab JSON file into registry, remapping all EntityIds
    // and parent/child relationships cleanly. Returns the spawned root EntityId.
    static EntityId instantiatePrefab(
        const std::string& path,
        Registry& registry,
        const AssetLibrary& assets,
        const glm::vec3& position = glm::vec3(0.0f),
        EntityId parent = kInvalidEntity,
        bool useOverridePos = true);

    static std::vector<std::string> listPrefabs(const std::string& dir = "assets/prefabs");
};

} // namespace helios

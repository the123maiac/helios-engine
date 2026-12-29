#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"

#include <string>

namespace helios {

class SceneSerializer {
public:
    static bool saveToFile(
        const std::string& path,
        const Registry& registry,
        const RenderSettings& settings);

    static bool loadFromFile(
        const std::string& path,
        Registry& registry,
        RenderSettings& settings);

    static std::string serializeToString(
        const Registry& registry,
        const RenderSettings& settings);

    static bool deserializeFromString(
        const std::string& jsonText,
        Registry& registry,
        RenderSettings& settings);
};

} // namespace helios

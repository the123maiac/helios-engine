#pragma once

#include "core/ecs.hpp"
#include "core/interfaces.hpp"
#include "core/types.hpp"

#include <glm/glm.hpp>

#include <cstdint>

namespace helios {

// Open-world cell streaming and double-precision floating-origin manager.
// Keeps distant optional world cells deactivated within a per-frame budget
// and rebases root entities, focus coordinates, and Jolt physics bodies
// whenever distance from the local origin exceeds originRebaseThreshold.
class WorldStreamer {
public:
    float cellSize = 256.0f;
    float activeRadius = 420.0f;
    float originRebaseThreshold = 2048.0f;
    float rebaseSnap = 512.0f;

    void reset();

    void updateStreaming(Registry& registry, const glm::vec3& focusPos, uint32_t maxUpdatesPerFrame = 32);

    bool checkAndRebaseOrigin(Registry& registry, glm::vec3& focusPos, IPhysicsSystem* physics);

    const glm::dvec3& worldOriginOffset() const { return worldOriginOffset_; }
    uint32_t activeEntities() const { return activeEntities_; }
    uint32_t culledEntities() const { return culledEntities_; }
    uint32_t rebaseCount() const { return rebaseCount_; }

private:
    glm::dvec3 worldOriginOffset_{0.0};
    uint32_t activeEntities_ = 0;
    uint32_t culledEntities_ = 0;
    uint32_t rebaseCount_ = 0;
};

} // namespace helios

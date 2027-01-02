#include "systems/world_streaming.hpp"

#include "core/log.hpp"

#include <cmath>

namespace helios {

void WorldStreamer::reset() {
    worldOriginOffset_ = glm::dvec3(0.0);
    activeEntities_ = 0;
    culledEntities_ = 0;
    rebaseCount_ = 0;
}

void WorldStreamer::updateStreaming(Registry& registry, const glm::vec3& focusPos, uint32_t maxUpdatesPerFrame) {
    const float radiusSq = activeRadius * activeRadius;
    uint32_t updates = 0;
    uint32_t active = 0;
    uint32_t culled = 0;

    registry.each<TagComponent>([&](EntityId ent, const TagComponent& tag) {
        if (tag.tag.find("stream_cell") == std::string::npos) return;
        auto* mr = registry.tryGet<MeshRendererComponent>(ent);
        const auto* tc = registry.tryGet<TransformComponent>(ent);
        if (!mr || !tc) return;

        const glm::vec3 d = tc->worldPosition() - focusPos;
        const bool shouldShow = (d.x * d.x + d.z * d.z) <= radiusSq;
        if (mr->visible != shouldShow && updates < maxUpdatesPerFrame) {
            mr->visible = shouldShow;
            ++updates;
        }
        if (mr->visible) ++active;
        else ++culled;
    });

    activeEntities_ = active;
    culledEntities_ = culled;
}

bool WorldStreamer::checkAndRebaseOrigin(Registry& registry, glm::vec3& focusPos, IPhysicsSystem* physics) {
    const float horizDist = std::sqrt(focusPos.x * focusPos.x + focusPos.z * focusPos.z);
    if (horizDist < originRebaseThreshold) return false;

    const float snap = std::max(rebaseSnap, 64.0f);
    const glm::vec3 delta(
        std::floor(focusPos.x / snap) * snap,
        0.0f,
        std::floor(focusPos.z / snap) * snap);
    if (std::abs(delta.x) < 1e-3f && std::abs(delta.z) < 1e-3f) return false;

    registry.each<TransformComponent>([&](EntityId ent, TransformComponent& tc) {
        if (registry.getParent(ent) != kInvalidEntity) return;
        tc.position -= delta;
        tc.prevWorld[3].x -= delta.x;
        tc.prevWorld[3].y -= delta.y;
        tc.prevWorld[3].z -= delta.z;
        tc.dirty = true;
    });

    focusPos -= delta;
    worldOriginOffset_ += glm::dvec3(delta);
    ++rebaseCount_;

    if (physics) {
        physics->shiftOrigin(delta);
    }
    registry.updateHierarchy();

    HELIOS_INFO("Streaming", "Floating origin rebased by ({:.1f}, {:.1f}, {:.1f}) -> total offset ({:.1f}, {:.1f}, {:.1f}) [count={}]",
                delta.x, delta.y, delta.z, worldOriginOffset_.x, worldOriginOffset_.y, worldOriginOffset_.z, rebaseCount_);
    return true;
}

} // namespace helios

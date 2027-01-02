#pragma once

#include "core/interfaces.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace helios {

class PhysicsSystem final : public IPhysicsSystem {
public:
    PhysicsSystem();
    ~PhysicsSystem() override;

    PhysicsSystem(const PhysicsSystem&) = delete;
    PhysicsSystem& operator=(const PhysicsSystem&) = delete;

    bool init() override;
    void shutdown() override;

    void beginPlay(Registry& registry, const AssetLibrary& assets) override;
    void endPlay() override;
    void step(Registry& registry, float dt) override;

    void updatePlayer(
        Registry& registry,
        EntityId playerEntity,
        const glm::vec3& wishDirWorld,
        bool jump,
        bool sprint,
        float dt) override;
    bool isPlayerGrounded() const override { return playerGrounded_; }

    EntityId launchSphere(
        Registry& registry,
        AssetLibrary& assets,
        const glm::vec3& origin,
        const glm::vec3& direction,
        float speed,
        float radius) override;

    RaycastHit raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDist) const override;
    void setCollisionCallback(CollisionCallback cb) override { collisionCallback_ = std::move(cb); }

    void applyImpulse(EntityId entity, const glm::vec3& impulse) override;
    void setLinearVelocity(EntityId entity, const glm::vec3& velocity) override;
    glm::vec3 getLinearVelocity(EntityId entity) const override;
    void setWaterLevel(float waterLevel) override { waterLevel_ = waterLevel; }
    void setGravity(const glm::vec3& gravity) override;
    void updateChunkCollider(EntityId entity, const MeshData& mesh) override;
    void removeChunkCollider(EntityId entity) override;
    void addStaticBoxCollider(EntityId entity, const glm::vec3& pos, const glm::vec3& halfExtents) override;
    void addDynamicBoxCollider(EntityId entity, const glm::vec3& pos, const glm::vec3& halfExtents, float mass = 5.0f) override;
    void setVehicleInput(EntityId entity, float throttle, float steer, float brake, float handbrake) override;
    float getVehicleSpeed(EntityId entity) const override;
    float getVehicleRpm(EntityId entity) const override;
    void shiftOrigin(const glm::vec3& delta) override;

private:
    struct PendingContact {
        EntityId a = kInvalidEntity;
        EntityId b = kInvalidEntity;
        glm::vec3 pos{0.0f};
        float impactSpeed = 0.0f;
    };

    struct Impl;
    std::unique_ptr<Impl> impl_;

    bool initialized_ = false;
    bool inPlay_ = false;
    bool playerGrounded_ = false;
    float coyoteTimer_ = 0.0f;
    float jumpBufferTimer_ = 0.0f;
    float accumulator_ = 0.0f;
    float waterLevel_ = -100.0f;
    uint32_t launchedCount_ = 0;

    std::unordered_map<EntityId, uint32_t> entityToBodyRaw_;
    std::unordered_map<uint32_t, EntityId> bodyRawToEntity_;
    EntityId playerEntity_ = kInvalidEntity;

    CollisionCallback collisionCallback_{};
    mutable std::mutex contactMutex_;
    std::vector<PendingContact> pendingContacts_;
};

} // namespace helios

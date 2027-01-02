#include "systems/physics.hpp"

#include "core/log.hpp"
#include "systems/terrain_foliage.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <thread>

namespace helios {

namespace {

std::atomic<int> g_joltInitRefs{0};

void joltTrace(const char* inFMT, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, inFMT);
    std::vsnprintf(buffer, sizeof(buffer), inFMT, args);
    va_end(args);
    Log::trace("Physics", buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool joltAssertFailed(const char* inExpression, const char* inMessage, const char* inFile, JPH::uint inLine) {
    HELIOS_ERROR("Physics", "Jolt assert failed: {} ({}) at {}:{}", inExpression, inMessage ? inMessage : "", inFile, inLine);
    return false;
}
#endif

namespace Layers {
inline constexpr JPH::ObjectLayer NON_MOVING = 0;
inline constexpr JPH::ObjectLayer MOVING = 1;
inline constexpr JPH::ObjectLayer NUM_LAYERS = 2;
} // namespace Layers

namespace BroadPhaseLayers {
inline constexpr JPH::BroadPhaseLayer NON_MOVING(0);
inline constexpr JPH::BroadPhaseLayer MOVING(1);
inline constexpr JPH::uint NUM_LAYERS = 2;
} // namespace BroadPhaseLayers

class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override {
        switch (inObject1) {
        case Layers::NON_MOVING:
            return inObject2 == Layers::MOVING;
        case Layers::MOVING:
            return true;
        default:
            return false;
        }
    }
};

class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
public:
    BPLayerInterfaceImpl() {
        objectToBroadPhase_[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
        objectToBroadPhase_[Layers::MOVING] = BroadPhaseLayers::MOVING;
    }

    JPH::uint GetNumBroadPhaseLayers() const override {
        return BroadPhaseLayers::NUM_LAYERS;
    }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override {
        return objectToBroadPhase_[inLayer];
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override {
        switch (static_cast<JPH::BroadPhaseLayer::Type>(inLayer)) {
        case static_cast<JPH::BroadPhaseLayer::Type>(BroadPhaseLayers::NON_MOVING): return "NON_MOVING";
        case static_cast<JPH::BroadPhaseLayer::Type>(BroadPhaseLayers::MOVING):     return "MOVING";
        default: return "INVALID";
        }
    }
#endif

private:
    JPH::BroadPhaseLayer objectToBroadPhase_[Layers::NUM_LAYERS];
};

class ObjectVsBroadPhaseLayerFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override {
        switch (inLayer1) {
        case Layers::NON_MOVING:
            return inLayer2 == BroadPhaseLayers::MOVING;
        case Layers::MOVING:
            return true;
        default:
            return false;
        }
    }
};

inline JPH::Vec3 toJolt(const glm::vec3& v) {
    return JPH::Vec3(v.x, v.y, v.z);
}

inline JPH::Quat toJolt(const glm::quat& q) {
    const glm::quat n = glm::normalize(q);
    return JPH::Quat(n.x, n.y, n.z, n.w);
}

inline glm::vec3 fromJolt(const JPH::Vec3& v) {
    return glm::vec3(v.GetX(), v.GetY(), v.GetZ());
}

inline glm::quat fromJolt(const JPH::Quat& q) {
    return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ());
}

void decomposeWorld(const TransformComponent& t, glm::vec3& outPos, glm::quat& outRot, glm::vec3& outScale) {
    outPos = glm::vec3(t.world[3]);
    glm::vec3 xAxis = glm::vec3(t.world[0]);
    glm::vec3 yAxis = glm::vec3(t.world[1]);
    glm::vec3 zAxis = glm::vec3(t.world[2]);
    outScale.x = std::max(glm::length(xAxis), 1e-4f);
    outScale.y = std::max(glm::length(yAxis), 1e-4f);
    outScale.z = std::max(glm::length(zAxis), 1e-4f);

    glm::mat3 rotMat(
        xAxis / outScale.x,
        yAxis / outScale.y,
        zAxis / outScale.z);
    if (glm::determinant(rotMat) < 0.0f) {
        rotMat[0] = -rotMat[0];
    }
    outRot = glm::normalize(glm::quat_cast(rotMat));
}

JPH::ShapeRefC buildShape(
    const ColliderComponent& col,
    const RigidBodyComponent& rb,
    const glm::vec3& worldScale,
    const MeshRendererComponent* mr,
    const AssetLibrary& assets) {
    JPH::ShapeRefC baseShape;

    switch (col.type) {
    case ColliderType::Sphere: {
        const float maxS = std::max({std::abs(worldScale.x), std::abs(worldScale.y), std::abs(worldScale.z)});
        const float r = std::max(col.radius * maxS, 0.03f);
        JPH::SphereShapeSettings s(r);
        auto res = s.Create();
        if (res.IsValid()) baseShape = res.Get();
        break;
    }
    case ColliderType::Capsule: {
        const float maxXZ = std::max(std::abs(worldScale.x), std::abs(worldScale.z));
        const float r = std::max(col.radius * maxXZ, 0.03f);
        const float halfH = std::max((col.height * std::abs(worldScale.y)) * 0.5f - r, 0.02f);
        JPH::CapsuleShapeSettings s(halfH, r);
        auto res = s.Create();
        if (res.IsValid()) baseShape = res.Get();
        break;
    }
    case ColliderType::Mesh: {
        if (rb.type == RigidBodyType::Static && mr) {
            const MeshData* md = nullptr;
            if (!mr->meshName.empty()) {
                md = assets.findMesh(mr->meshName);
            }
            if (!md && mr->meshHandle > 0 && mr->meshHandle <= assets.meshes.size()) {
                md = &assets.meshes[mr->meshHandle - 1];
            }
            if (md && md->indices.size() >= 3 && !md->vertices.empty()) {
                JPH::TriangleList tris;
                tris.reserve(md->indices.size() / 3);
                for (size_t i = 0; i + 2 < md->indices.size(); i += 3) {
                    const uint32_t i0 = md->indices[i];
                    const uint32_t i1 = md->indices[i + 1];
                    const uint32_t i2 = md->indices[i + 2];
                    if (i0 >= md->vertices.size() || i1 >= md->vertices.size() || i2 >= md->vertices.size()) continue;
                    const glm::vec3 p0 = md->vertices[i0].pos * worldScale;
                    const glm::vec3 p1 = md->vertices[i1].pos * worldScale;
                    const glm::vec3 p2 = md->vertices[i2].pos * worldScale;
                    const glm::vec3 e1 = p1 - p0;
                    const glm::vec3 e2 = p2 - p0;
                    if (glm::length(glm::cross(e1, e2)) < 1e-6f) continue;
                    tris.emplace_back(toJolt(p0), toJolt(p1), toJolt(p2));
                }
                if (!tris.empty()) {
                    JPH::MeshShapeSettings s(tris);
                    auto res = s.Create();
                    if (res.IsValid()) baseShape = res.Get();
                }
            }
        }
        if (!baseShape) {
            const glm::vec3 he = glm::max(col.halfExtents * glm::abs(worldScale), glm::vec3(0.03f));
            JPH::BoxShapeSettings s(toJolt(he), std::min({0.02f, he.x * 0.2f, he.y * 0.2f, he.z * 0.2f}));
            auto res = s.Create();
            if (res.IsValid()) baseShape = res.Get();
        }
        break;
    }
    case ColliderType::Box:
    default: {
        const glm::vec3 he = glm::max(col.halfExtents * glm::abs(worldScale), glm::vec3(0.03f));
        const float convexRadius = std::min({0.025f, he.x * 0.2f, he.y * 0.2f, he.z * 0.2f});
        JPH::BoxShapeSettings s(toJolt(he), convexRadius);
        auto res = s.Create();
        if (res.IsValid()) baseShape = res.Get();
        break;
    }
    }

    if (baseShape && glm::length(col.offset) > 1e-4f) {
        JPH::RotatedTranslatedShapeSettings rt(toJolt(col.offset * worldScale), JPH::Quat::sIdentity(), baseShape);
        auto res = rt.Create();
        if (res.IsValid()) baseShape = res.Get();
    }
    return baseShape;
}

} // namespace

struct PhysicsSystem::Impl {
    BPLayerInterfaceImpl bpLayerInterface;
    ObjectVsBroadPhaseLayerFilterImpl objVsBpFilter;
    ObjectLayerPairFilterImpl objPairFilter;

    class ContactListenerImpl final : public JPH::ContactListener {
    public:
        explicit ContactListenerImpl(PhysicsSystem* owner) : owner_(owner) {}

        void OnContactAdded(
            const JPH::Body& inBody1,
            const JPH::Body& inBody2,
            const JPH::ContactManifold& inManifold,
            JPH::ContactSettings& /*ioSettings*/) override {
            const glm::vec3 v1 = fromJolt(inBody1.GetLinearVelocity());
            const glm::vec3 v2 = fromJolt(inBody2.GetLinearVelocity());
            const glm::vec3 n = fromJolt(inManifold.mWorldSpaceNormal);
            const float relNormal = std::abs(glm::dot(v1 - v2, n));
            const float relTotal = glm::length(v1 - v2);
            const float impactSpeed = std::max(relNormal, relTotal * 0.45f);
            if (impactSpeed < 0.9f) return;

            PendingContact pc;
            pc.a = static_cast<EntityId>(inBody1.GetUserData());
            pc.b = static_cast<EntityId>(inBody2.GetUserData());
            pc.pos = fromJolt(inManifold.GetWorldSpaceContactPointOn1(0));
            pc.impactSpeed = impactSpeed;

            std::lock_guard<std::mutex> lock(owner_->contactMutex_);
            if (owner_->pendingContacts_.size() < 64) {
                owner_->pendingContacts_.push_back(pc);
            }
        }

    private:
        PhysicsSystem* owner_;
    };

    class BodyActivationListenerImpl final : public JPH::BodyActivationListener {
    public:
        void OnBodyActivated(const JPH::BodyID&, JPH::uint64) override {}
        void OnBodyDeactivated(const JPH::BodyID&, JPH::uint64) override {}
    };

    std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator;
    std::unique_ptr<JPH::JobSystemThreadPool> jobSystem;
    std::unique_ptr<JPH::PhysicsSystem> physicsSystem;
    std::unique_ptr<ContactListenerImpl> contactListener;
    std::unique_ptr<BodyActivationListenerImpl> activationListener;
    std::vector<JPH::Ref<JPH::Constraint>> constraints;
    std::unordered_map<EntityId, JPH::Ref<JPH::VehicleConstraint>> vehicles;
    JPH::Ref<JPH::VehicleCollisionTester> vehicleTester;
    JPH::Ref<JPH::CharacterVirtual> character;
    JPH::ShapeRefC characterShape;
};

PhysicsSystem::PhysicsSystem() : impl_(std::make_unique<Impl>()) {}

PhysicsSystem::~PhysicsSystem() {
    shutdown();
}

bool PhysicsSystem::init() {
    if (initialized_) return true;

    if (g_joltInitRefs.fetch_add(1) == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Trace = joltTrace;
        JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = joltAssertFailed;)
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }

    impl_->tempAllocator = std::make_unique<JPH::TempAllocatorImpl>(10 * 1024 * 1024);
    const unsigned int hwThreads = std::max(2u, std::min(4u, std::thread::hardware_concurrency()));
    impl_->jobSystem = std::make_unique<JPH::JobSystemThreadPool>(
        JPH::cMaxPhysicsJobs,
        JPH::cMaxPhysicsBarriers,
        static_cast<int>(hwThreads - 1));

    impl_->physicsSystem = std::make_unique<JPH::PhysicsSystem>();
    constexpr JPH::uint cMaxBodies = 4096;
    constexpr JPH::uint cNumBodyMutexes = 0;
    constexpr JPH::uint cMaxBodyPairs = 4096;
    constexpr JPH::uint cMaxContactConstraints = 2048;

    impl_->physicsSystem->Init(
        cMaxBodies,
        cNumBodyMutexes,
        cMaxBodyPairs,
        cMaxContactConstraints,
        impl_->bpLayerInterface,
        impl_->objVsBpFilter,
        impl_->objPairFilter);

    impl_->physicsSystem->SetGravity(JPH::Vec3(0.0f, -9.81f, 0.0f));

    impl_->contactListener = std::make_unique<Impl::ContactListenerImpl>(this);
    impl_->activationListener = std::make_unique<Impl::BodyActivationListenerImpl>();
    impl_->physicsSystem->SetContactListener(impl_->contactListener.get());
    impl_->physicsSystem->SetBodyActivationListener(impl_->activationListener.get());

    initialized_ = true;
    HELIOS_INFO("Physics", "Jolt Physics v5.1.0 initialized ({} worker threads, HeightField/Joints/Buoyancy enabled).", hwThreads - 1);
    return true;
}

void PhysicsSystem::shutdown() {
    if (!initialized_) return;
    endPlay();

    impl_->physicsSystem.reset();
    impl_->contactListener.reset();
    impl_->activationListener.reset();
    impl_->jobSystem.reset();
    impl_->tempAllocator.reset();

    if (g_joltInitRefs.fetch_sub(1) == 1) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }

    initialized_ = false;
    HELIOS_INFO("Physics", "Jolt Physics shut down cleanly.");
}

void PhysicsSystem::beginPlay(Registry& registry, const AssetLibrary& assets) {
    if (!initialized_) init();
    endPlay();

    registry.updateHierarchy();

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();
    uint32_t staticCount = 0;
    uint32_t dynamicCount = 0;
    uint32_t kinematicCount = 0;
    uint32_t heightFieldCount = 0;
    uint32_t jointCount = 0;

    // 1. Static HeightFieldShape colliders for TerrainComponent entities
    registry.each<TerrainComponent>([&](EntityId entity, TerrainComponent& tc) {
        if (tc.heights.size() < static_cast<size_t>(tc.resolution) * tc.resolution || tc.dirty) {
            generateTerrainHeights(tc);
        }
        if (tc.resolution < 2) return;
        const float halfSize = tc.worldSize * 0.5f;
        const float step = tc.worldSize / static_cast<float>(tc.resolution - 1);

        JPH::HeightFieldShapeSettings hfSettings(
            tc.heights.data(),
            JPH::Vec3(-halfSize, 0.0f, -halfSize),
            JPH::Vec3(step, 1.0f, step),
            tc.resolution);
        auto res = hfSettings.Create();
        if (!res.IsValid()) {
            HELIOS_WARN("Physics", "Failed to build HeightFieldShape for terrain entity {}.", entity);
            return;
        }
        glm::vec3 pos(0.0f);
        if (const auto* tf = registry.tryGet<TransformComponent>(entity)) {
            pos = glm::vec3(tf->world[3]);
        }
        JPH::BodyCreationSettings settings(res.Get(), toJolt(pos), JPH::Quat::sIdentity(), JPH::EMotionType::Static, Layers::NON_MOVING);
        settings.mFriction = 0.72f;
        settings.mRestitution = 0.08f;
        settings.mUserData = static_cast<JPH::uint64>(entity);
        JPH::BodyID id = bodyInterface.CreateAndAddBody(settings, JPH::EActivation::DontActivate);
        if (!id.IsInvalid()) {
            const uint32_t raw = id.GetIndexAndSequenceNumber();
            entityToBodyRaw_[entity] = raw;
            bodyRawToEntity_[raw] = entity;
            ++heightFieldCount;
        }
    });

    // 1b. Jolt Wheeled Vehicles (VehicleConstraint + WheeledVehicleController)
    uint32_t vehicleCount = 0;
    impl_->vehicleTester = new JPH::VehicleCollisionTesterRay(Layers::MOVING);
    registry.each<VehicleComponent>([&](EntityId entity, VehicleComponent& vc) {
        if (!vc.enabled) return;
        auto* tf = registry.tryGet<TransformComponent>(entity);
        if (!tf) return;
        glm::vec3 worldPos, worldScale;
        glm::quat worldRot;
        decomposeWorld(*tf, worldPos, worldRot, worldScale);

        const glm::vec3 he = glm::max(vc.chassisHalfExtents, glm::vec3(0.4f, 0.25f, 0.8f));
        const float comY = he.y + vc.wheelRadius * 0.6f;
        JPH::BoxShapeSettings boxS(toJolt(he), 0.05f);
        auto shapeRes = boxS.Create();
        if (!shapeRes.IsValid()) return;
        JPH::RotatedTranslatedShapeSettings comShape(JPH::Vec3(0.0f, comY, 0.0f), JPH::Quat::sIdentity(), shapeRes.Get());
        auto comRes = comShape.Create();
        if (!comRes.IsValid()) return;

        JPH::BodyCreationSettings bcs(comRes.Get(), toJolt(worldPos), toJolt(worldRot), JPH::EMotionType::Dynamic, Layers::MOVING);
        bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        bcs.mMassPropertiesOverride.mMass = std::max(vc.chassisMass, 250.0f);
        bcs.mAllowSleeping = false;
        bcs.mFriction = 0.65f;
        bcs.mUserData = static_cast<JPH::uint64>(entity);

        JPH::Body* body = bodyInterface.CreateBody(bcs);
        if (!body) return;
        bodyInterface.AddBody(body->GetID(), JPH::EActivation::Activate);
        const uint32_t raw = body->GetID().GetIndexAndSequenceNumber();
        entityToBodyRaw_[entity] = raw;
        bodyRawToEntity_[raw] = entity;

        JPH::VehicleConstraintSettings vcs;
        vcs.mUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
        vcs.mForward = JPH::Vec3(0.0f, 0.0f, -1.0f);
        vcs.mMaxPitchRollAngle = JPH::DegreesToRadians(62.0f);

        auto makeWheel = [&](float x, float z, bool front) {
            auto* w = new JPH::WheelSettingsWV();
            w->mPosition = JPH::Vec3(x, vc.wheelMountY - comY, z);
            w->mSuspensionDirection = JPH::Vec3(0.0f, -1.0f, 0.0f);
            w->mSteeringAxis = JPH::Vec3(0.0f, 1.0f, 0.0f);
            w->mWheelUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
            w->mWheelForward = JPH::Vec3(0.0f, 0.0f, -1.0f);
            w->mRadius = std::max(vc.wheelRadius, 0.2f);
            w->mWidth = std::max(vc.wheelWidth, 0.15f);
            w->mSuspensionMinLength = vc.suspensionMinLen;
            w->mSuspensionMaxLength = std::max(vc.suspensionMaxLen, vc.suspensionMinLen + 0.1f);
            w->mSuspensionSpring.mFrequency = 1.75f;
            w->mSuspensionSpring.mDamping = 0.65f;
            w->mMaxSteerAngle = front ? JPH::DegreesToRadians(vc.maxSteerDeg) : 0.0f;
            w->mMaxHandBrakeTorque = front ? 0.0f : 4200.0f;
            return JPH::Ref<JPH::WheelSettings>(w);
        };
        vcs.mWheels.push_back(makeWheel(-vc.halfTrack, vc.frontAxleZ, true));
        vcs.mWheels.push_back(makeWheel( vc.halfTrack, vc.frontAxleZ, true));
        vcs.mWheels.push_back(makeWheel(-vc.halfTrack, vc.rearAxleZ, false));
        vcs.mWheels.push_back(makeWheel( vc.halfTrack, vc.rearAxleZ, false));

        auto* ctrl = new JPH::WheeledVehicleControllerSettings();
        ctrl->mEngine.mMaxTorque = vc.maxEngineTorque;
        ctrl->mTransmission.mMode = JPH::ETransmissionMode::Auto;
        JPH::VehicleDifferentialSettings dFront;
        dFront.mLeftWheel = 0; dFront.mRightWheel = 1; dFront.mEngineTorqueRatio = 0.5f;
        JPH::VehicleDifferentialSettings dRear;
        dRear.mLeftWheel = 2; dRear.mRightWheel = 3; dRear.mEngineTorqueRatio = 0.5f;
        ctrl->mDifferentials.push_back(dFront);
        ctrl->mDifferentials.push_back(dRear);
        vcs.mController = ctrl;

        JPH::Ref<JPH::VehicleConstraint> constraint = new JPH::VehicleConstraint(*body, vcs);
        constraint->SetVehicleCollisionTester(impl_->vehicleTester);
        impl_->physicsSystem->AddConstraint(constraint);
        impl_->physicsSystem->AddStepListener(constraint);
        impl_->vehicles[entity] = constraint;
        ++vehicleCount;
    });

    // 2. Standard RigidBody + Collider entities
    registry.each<RigidBodyComponent>([&](EntityId entity, RigidBodyComponent& rb) {
        if (!rb.enabled) return;
        if (registry.has<PlayerControllerComponent>(entity)) return;
        if (entityToBodyRaw_.find(entity) != entityToBodyRaw_.end()) return; // Terrain already added

        auto* transform = registry.tryGet<TransformComponent>(entity);
        auto* collider = registry.tryGet<ColliderComponent>(entity);
        if (!transform || !collider) return;

        glm::vec3 worldPos, worldScale;
        glm::quat worldRot;
        decomposeWorld(*transform, worldPos, worldRot, worldScale);

        const auto* mr = registry.tryGet<MeshRendererComponent>(entity);
        JPH::ShapeRefC shape = buildShape(*collider, rb, worldScale, mr, assets);
        if (!shape) return;

        JPH::EMotionType motion = JPH::EMotionType::Static;
        JPH::ObjectLayer layer = Layers::NON_MOVING;
        JPH::EActivation activation = JPH::EActivation::DontActivate;

        switch (rb.type) {
        case RigidBodyType::Static:
            motion = JPH::EMotionType::Static;
            layer = Layers::NON_MOVING;
            activation = JPH::EActivation::DontActivate;
            ++staticCount;
            break;
        case RigidBodyType::Dynamic:
            motion = JPH::EMotionType::Dynamic;
            layer = Layers::MOVING;
            activation = (glm::length(rb.linearVelocity) > 0.01f || registry.has<JointComponent>(entity))
                ? JPH::EActivation::Activate
                : JPH::EActivation::DontActivate;
            ++dynamicCount;
            break;
        case RigidBodyType::Kinematic:
            motion = JPH::EMotionType::Kinematic;
            layer = Layers::MOVING;
            activation = JPH::EActivation::Activate;
            ++kinematicCount;
            break;
        }

        JPH::BodyCreationSettings settings(shape, toJolt(worldPos), toJolt(worldRot), motion, layer);
        settings.mFriction = std::clamp(rb.friction, 0.0f, 1.5f);
        settings.mRestitution = std::clamp(rb.restitution, 0.0f, 0.95f);
        settings.mUserData = static_cast<JPH::uint64>(entity);
        settings.mAllowSleeping = !registry.has<JointComponent>(entity);
        if (rb.type == RigidBodyType::Dynamic) {
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = std::max(rb.mass, 0.1f);
            settings.mLinearDamping = 0.05f;
            settings.mAngularDamping = 0.08f;
            settings.mLinearVelocity = toJolt(rb.linearVelocity);
            settings.mAngularVelocity = toJolt(rb.angularVelocity);
        }

        JPH::BodyID id = bodyInterface.CreateAndAddBody(settings, activation);
        if (!id.IsInvalid()) {
            const uint32_t raw = id.GetIndexAndSequenceNumber();
            entityToBodyRaw_[entity] = raw;
            bodyRawToEntity_[raw] = entity;
        }
    });

    // 3. Build JointComponent constraints (Fixed / Hinge / Distance)
    registry.each<JointComponent>([&](EntityId entity, const JointComponent& jc) {
        auto itA = entityToBodyRaw_.find(entity);
        if (itA == entityToBodyRaw_.end()) return;
        const JPH::BodyID idA(itA->second);

        JPH::BodyLockWrite lockA(impl_->physicsSystem->GetBodyLockInterface(), idA);
        if (!lockA.Succeeded()) return;
        JPH::Body& bodyA = lockA.GetBody();
        const JPH::RVec3 anchorWorld = bodyA.GetPosition() + bodyA.GetRotation() * toJolt(jc.anchorLocal);
        const JPH::Vec3 axisWorld = (bodyA.GetRotation() * toJolt(glm::length(jc.axisLocal) > 1e-4f ? glm::normalize(jc.axisLocal) : glm::vec3(0, 0, 1))).Normalized();
        lockA.ReleaseLock();

        auto createWithBodyB = [&](JPH::Body& bodyRefA, JPH::Body& bodyRefB) {
            JPH::Ref<JPH::Constraint> c;
            switch (jc.type) {
            case JointType::Fixed: {
                JPH::FixedConstraintSettings s;
                s.mPoint1 = s.mPoint2 = anchorWorld;
                c = s.Create(bodyRefA, bodyRefB);
                break;
            }
            case JointType::Distance: {
                JPH::DistanceConstraintSettings s;
                s.mPoint1 = s.mPoint2 = anchorWorld;
                s.mMinDistance = std::max(0.05f, jc.minDistance);
                s.mMaxDistance = std::max(s.mMinDistance, jc.maxDistance);
                c = s.Create(bodyRefA, bodyRefB);
                break;
            }
            case JointType::Hinge:
            default: {
                JPH::HingeConstraintSettings s;
                s.mPoint1 = s.mPoint2 = anchorWorld;
                s.mHingeAxis1 = s.mHingeAxis2 = axisWorld;
                const JPH::Vec3 perp = axisWorld.GetNormalizedPerpendicular();
                s.mNormalAxis1 = s.mNormalAxis2 = perp;
                s.mLimitsMin = JPH::DegreesToRadians(std::clamp(jc.minAngleDeg, -179.0f, 0.0f));
                s.mLimitsMax = JPH::DegreesToRadians(std::clamp(jc.maxAngleDeg, 0.0f, 179.0f));
                c = s.Create(bodyRefA, bodyRefB);
                break;
            }
            }
            if (c) {
                impl_->physicsSystem->AddConstraint(c);
                impl_->constraints.push_back(c);
                ++jointCount;
            }
        };

        auto itB = (jc.connectedEntity != kInvalidEntity) ? entityToBodyRaw_.find(jc.connectedEntity) : entityToBodyRaw_.end();
        if (itB != entityToBodyRaw_.end()) {
            JPH::BodyID ids[2] = {idA, JPH::BodyID(itB->second)};
            JPH::BodyLockMultiWrite multi(impl_->physicsSystem->GetBodyLockInterface(), ids, 2);
            JPH::Body* bA = multi.GetBody(0);
            JPH::Body* bB = multi.GetBody(1);
            if (bA && bB) createWithBodyB(*bA, *bB);
        } else {
            JPH::BodyLockWrite lockW(impl_->physicsSystem->GetBodyLockInterface(), idA);
            if (lockW.Succeeded()) {
                createWithBodyB(lockW.GetBody(), JPH::Body::sFixedToWorld);
            }
        }
    });

    impl_->physicsSystem->OptimizeBroadPhase();
    inPlay_ = true;
    accumulator_ = 0.0f;
    playerGrounded_ = false;
    coyoteTimer_ = 0.0f;
    jumpBufferTimer_ = 0.0f;
    playerEntity_ = kInvalidEntity;
    HELIOS_INFO("Physics", "Play started: {} heightfields, {} vehicles, {} static, {} dynamic, {} kinematic, {} joints.",
                heightFieldCount, vehicleCount, staticCount, dynamicCount, kinematicCount, jointCount);
}

void PhysicsSystem::endPlay() {
    if (!initialized_ || !impl_->physicsSystem) return;

    impl_->character = nullptr;
    impl_->characterShape = nullptr;
    playerEntity_ = kInvalidEntity;
    playerGrounded_ = false;
    coyoteTimer_ = 0.0f;
    jumpBufferTimer_ = 0.0f;

    for (auto& [ent, vc] : impl_->vehicles) {
        if (vc) {
            impl_->physicsSystem->RemoveStepListener(vc);
            impl_->physicsSystem->RemoveConstraint(vc);
        }
    }
    impl_->vehicles.clear();
    impl_->vehicleTester = nullptr;

    for (auto& c : impl_->constraints) {
        if (c) impl_->physicsSystem->RemoveConstraint(c);
    }
    impl_->constraints.clear();

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();
    for (const auto& [entity, raw] : entityToBodyRaw_) {
        const JPH::BodyID id(raw);
        if (!id.IsInvalid()) {
            bodyInterface.RemoveBody(id);
            bodyInterface.DestroyBody(id);
        }
    }
    entityToBodyRaw_.clear();
    bodyRawToEntity_.clear();

    {
        std::lock_guard<std::mutex> lock(contactMutex_);
        pendingContacts_.clear();
    }

    inPlay_ = false;
    accumulator_ = 0.0f;
}

void PhysicsSystem::step(Registry& registry, float dt) {
    if (!initialized_ || !inPlay_) return;

    dt = std::clamp(dt, 0.0f, 0.05f);
    constexpr float kFixedDt = 1.0f / 60.0f;
    accumulator_ += dt;

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();

    int steps = 0;
    while (accumulator_ >= kFixedDt && steps < 4) {
        // Sync kinematic bodies from ECS into Jolt (use world transform for parented bodies too)
        registry.each<RigidBodyComponent>([&](EntityId entity, RigidBodyComponent& rb) {
            if (rb.type != RigidBodyType::Kinematic) return;
            auto it = entityToBodyRaw_.find(entity);
            if (it == entityToBodyRaw_.end()) return;
            auto* transform = registry.tryGet<TransformComponent>(entity);
            if (!transform) return;
            const JPH::BodyID bid(it->second);
            glm::vec3 worldPos = transform->position;
            glm::quat worldRot = transform->rotation;
            if (registry.getParent(entity) != kInvalidEntity) {
                glm::vec3 dummyScale;
                decomposeWorld(*transform, worldPos, worldRot, dummyScale);
            }
            bodyInterface.MoveKinematic(bid, toJolt(worldPos), toJolt(worldRot), kFixedDt);
            bodyInterface.ActivateBody(bid);
        });

        // Generalized Archimedes water buoyancy + fluid drag across any scene with waterLevel > -50
        if (waterLevel_ > -50.0f) {
            registry.each<RigidBodyComponent>([&](EntityId entity, RigidBodyComponent& rb) {
                if (rb.type != RigidBodyType::Dynamic) return;
                auto it = entityToBodyRaw_.find(entity);
                if (it == entityToBodyRaw_.end()) return;
                const JPH::BodyID id(it->second);
                const glm::vec3 pos = fromJolt(bodyInterface.GetPosition(id));
                if (pos.y < waterLevel_ + 0.35f) {
                    const float submersion = std::clamp((waterLevel_ + 0.35f - pos.y) / 0.70f, 0.0f, 1.0f);
                    const float mass = std::max(rb.mass, 0.5f);
                    const float upForce = mass * 16.5f * submersion;
                    bodyInterface.AddForce(id, JPH::Vec3(0.0f, upForce, 0.0f));
                    const glm::vec3 v = fromJolt(bodyInterface.GetLinearVelocity(id));
                    const glm::vec3 w = fromJolt(bodyInterface.GetAngularVelocity(id));
                    bodyInterface.SetLinearVelocity(id, toJolt(v * (1.0f - 0.06f * submersion)));
                    bodyInterface.SetAngularVelocity(id, toJolt(w * (1.0f - 0.08f * submersion)));
                }
            });
        }

        // Push VehicleComponent inputs to Jolt WheeledVehicleController
        for (auto& [ent, vConstraint] : impl_->vehicles) {
            auto* vc = registry.tryGet<VehicleComponent>(ent);
            if (!vc || !vConstraint) continue;
            auto* ctrl = static_cast<JPH::WheeledVehicleController*>(vConstraint->GetController());
            if (!ctrl) continue;
            ctrl->SetDriverInput(vc->throttle, vc->steer, vc->brake, vc->handbrake);
            if (std::abs(vc->throttle) > 0.01f || std::abs(vc->steer) > 0.01f || vc->brake > 0.01f) {
                auto itB = entityToBodyRaw_.find(ent);
                if (itB != entityToBodyRaw_.end()) bodyInterface.ActivateBody(JPH::BodyID(itB->second));
            }
        }

        impl_->physicsSystem->Update(
            kFixedDt,
            1,
            impl_->tempAllocator.get(),
            impl_->jobSystem.get());

        accumulator_ -= kFixedDt;
        ++steps;
    }

    // Sync dynamic bodies back to ECS and reap orphaned bodies for entities destroyed mid-Play
    std::vector<EntityId> deadEntities;
    for (const auto& [entity, raw] : entityToBodyRaw_) {
        if (!registry.isAlive(entity)) {
            deadEntities.push_back(entity);
            continue;
        }
        auto* rb = registry.tryGet<RigidBodyComponent>(entity);
        auto* vc = registry.tryGet<VehicleComponent>(entity);
        auto* t = registry.tryGet<TransformComponent>(entity);
        if (!t || (!vc && (!rb || rb->type != RigidBodyType::Dynamic))) continue;

        const JPH::BodyID id(raw);
        JPH::RVec3 pos;
        JPH::Quat rot;
        bodyInterface.GetPositionAndRotation(id, pos, rot);
        t->position = fromJolt(pos);
        t->rotation = fromJolt(rot);
        t->dirty = true;

        const glm::vec3 linVel = fromJolt(bodyInterface.GetLinearVelocity(id));
        const glm::vec3 angVel = fromJolt(bodyInterface.GetAngularVelocity(id));
        if (rb) {
            rb->linearVelocity = linVel;
            rb->angularVelocity = angVel;
        }
        if (vc) {
            vc->speedKmh = glm::length(linVel) * 3.6f;
            auto vIt = impl_->vehicles.find(entity);
            if (vIt != impl_->vehicles.end() && vIt->second) {
                auto* ctrl = static_cast<JPH::WheeledVehicleController*>(vIt->second->GetController());
                if (ctrl) vc->engineRpm = ctrl->GetEngine().GetCurrentRPM();
            }
        }
    }
    for (EntityId dead : deadEntities) {
        auto it = entityToBodyRaw_.find(dead);
        if (it == entityToBodyRaw_.end()) continue;
        const JPH::BodyID id(it->second);
        if (!id.IsInvalid()) {
            bodyInterface.RemoveBody(id);
            bodyInterface.DestroyBody(id);
        }
        bodyRawToEntity_.erase(it->second);
        entityToBodyRaw_.erase(it);
    }

    // Dispatch top 8 loudest contact events outside physics lock
    std::vector<PendingContact> events;
    {
        std::lock_guard<std::mutex> lock(contactMutex_);
        if (!pendingContacts_.empty()) {
            events.swap(pendingContacts_);
        }
    }
    if (collisionCallback_ && !events.empty()) {
        std::sort(events.begin(), events.end(), [](const PendingContact& lhs, const PendingContact& rhs) {
            return lhs.impactSpeed > rhs.impactSpeed;
        });
        const size_t maxEvents = std::min<size_t>(events.size(), 8);
        for (size_t i = 0; i < maxEvents; ++i) {
            collisionCallback_(events[i].a, events[i].b, events[i].pos, events[i].impactSpeed);
        }
    }
}

void PhysicsSystem::updatePlayer(
    Registry& registry,
    EntityId playerEntity,
    const glm::vec3& wishDirWorld,
    bool jump,
    bool sprint,
    float dt) {
    if (!initialized_ || !inPlay_ || !registry.isAlive(playerEntity)) return;

    auto* t = registry.tryGet<TransformComponent>(playerEntity);
    auto* pc = registry.tryGet<PlayerControllerComponent>(playerEntity);
    if (!t || !pc) return;

    dt = std::clamp(dt, 0.0f, 0.05f);

    if (!impl_->character || playerEntity_ != playerEntity) {
        const float r = std::max(pc->radius, 0.25f);
        const float halfH = std::max(pc->height * 0.5f - r, 0.15f);
        JPH::CapsuleShapeSettings cap(halfH, r);
        auto capRes = cap.Create();
        if (!capRes.IsValid()) return;

        JPH::RotatedTranslatedShapeSettings rt(JPH::Vec3(0.0f, halfH + r, 0.0f), JPH::Quat::sIdentity(), capRes.Get());
        auto rtRes = rt.Create();
        if (!rtRes.IsValid()) return;
        impl_->characterShape = rtRes.Get();

        JPH::CharacterVirtualSettings settings;
        settings.mShape = impl_->characterShape;
        settings.mMaxSlopeAngle = JPH::DegreesToRadians(50.0f);
        settings.mMass = 75.0f;
        settings.mMaxStrength = 200.0f;
        settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -r);
        settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;

        impl_->character = new JPH::CharacterVirtual(
            &settings,
            toJolt(t->position),
            JPH::Quat::sIdentity(),
            0,
            impl_->physicsSystem.get());
        playerEntity_ = playerEntity;
    }

    auto* ch = impl_->character.GetPtr();
    // Auto-sync Jolt capsule whenever player entity is teleported externally (e.g. exiting a car)
    if (glm::length(fromJolt(ch->GetPosition()) - t->position) > 0.85f) {
        ch->SetPosition(toJolt(t->position));
        ch->SetLinearVelocity(JPH::Vec3::sZero());
    }
    ch->UpdateGroundVelocity();

    const bool grounded = (ch->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround);
    playerGrounded_ = grounded;

    // Responsive platformer polish: 0.12s coyote time + 0.12s jump buffering
    constexpr float kCoyoteSec = 0.12f;
    constexpr float kJumpBufferSec = 0.12f;
    coyoteTimer_ = grounded ? kCoyoteSec : std::max(0.0f, coyoteTimer_ - dt);
    jumpBufferTimer_ = jump ? kJumpBufferSec : std::max(0.0f, jumpBufferTimer_ - dt);

    glm::vec3 wish = wishDirWorld;
    wish.y = 0.0f;
    const float wishLen = glm::length(wish);
    if (wishLen > 1e-4f) wish /= wishLen;
    const float targetSpeed = pc->moveSpeed * (sprint ? pc->sprintMultiplier : 1.0f);
    const glm::vec3 desiredHoriz = wish * targetSpeed;

    const JPH::Vec3 currentVel = ch->GetLinearVelocity();
    glm::vec3 horizVel(currentVel.GetX(), 0.0f, currentVel.GetZ());
    float vertVel = currentVel.GetY();

    if (grounded) {
        const float blend = 1.0f - std::exp(-16.0f * dt);
        horizVel = glm::mix(horizVel, desiredHoriz, blend);
        vertVel = std::max(ch->GetGroundVelocity().GetY(), 0.0f);
    } else {
        const float airBlend = 1.0f - std::exp(-4.0f * dt);
        horizVel = glm::mix(horizVel, desiredHoriz, airBlend);
        vertVel -= 18.0f * dt;
    }

    if (coyoteTimer_ > 0.0f && jumpBufferTimer_ > 0.0f) {
        vertVel = pc->jumpSpeed;
        coyoteTimer_ = 0.0f;
        jumpBufferTimer_ = 0.0f;
        playerGrounded_ = false;
    }

    ch->SetLinearVelocity(JPH::Vec3(horizVel.x, vertVel, horizVel.z));

    JPH::CharacterVirtual::ExtendedUpdateSettings updateSettings;
    updateSettings.mStickToFloorStepDown = JPH::Vec3(0.0f, -0.45f, 0.0f);
    updateSettings.mWalkStairsStepUp = JPH::Vec3(0.0f, 0.42f, 0.0f);

    ch->ExtendedUpdate(
        dt,
        JPH::Vec3(0.0f, -18.0f, 0.0f),
        updateSettings,
        impl_->physicsSystem->GetDefaultBroadPhaseLayerFilter(Layers::MOVING),
        impl_->physicsSystem->GetDefaultLayerFilter(Layers::MOVING),
        {},
        {},
        *impl_->tempAllocator);

    playerGrounded_ = (ch->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround);
    t->position = fromJolt(ch->GetPosition());
    t->dirty = true;
}

EntityId PhysicsSystem::launchSphere(
    Registry& registry,
    AssetLibrary& assets,
    const glm::vec3& origin,
    const glm::vec3& direction,
    float speed,
    float radius) {
    const glm::vec3 dir = glm::length(direction) > 1e-4f ? glm::normalize(direction) : glm::vec3(0.0f, 0.0f, -1.0f);
    radius = std::clamp(radius, 0.08f, 1.5f);

    const std::string meshName = assets.findMesh("LaunchSphere") ? "LaunchSphere" : "Sphere";
    const bool useBronze = (launchedCount_ % 2 == 0);
    const std::string matName = useBronze && assets.findMaterial("AgedBronze")
        ? "AgedBronze"
        : (assets.findMaterial("CarvedMarble") ? "CarvedMarble" : "");

    const EntityId id = registry.createEntity("LaunchedSphere_" + std::to_string(++launchedCount_));
    auto& t = registry.add<TransformComponent>(id);
    t.position = origin;
    t.scale = glm::vec3(radius * 2.0f);
    t.dirty = true;

    auto& mr = registry.add<MeshRendererComponent>(id);
    mr.meshName = meshName;
    if (const int32_t mIdx = assets.findMeshIndex(meshName); mIdx >= 0) {
        mr.meshHandle = static_cast<MeshHandle>(mIdx + 1);
    }
    mr.materialName = matName;
    if (!matName.empty()) {
        if (const int32_t matIdx = assets.findMaterialIndex(matName); matIdx >= 0) {
            mr.materialHandle = static_cast<MaterialHandle>(matIdx + 1);
        }
    }
    mr.castShadows = true;
    mr.visible = true;

    auto& rb = registry.add<RigidBodyComponent>(id);
    rb.type = RigidBodyType::Dynamic;
    rb.mass = std::max(8.0f, 55.0f * radius * radius * radius * 16.0f);
    rb.friction = 0.48f;
    rb.restitution = 0.30f;
    rb.linearVelocity = dir * speed;
    rb.enabled = true;

    auto& col = registry.add<ColliderComponent>(id);
    col.type = ColliderType::Sphere;
    col.radius = 0.5f;

    registry.updateHierarchy();

    if (initialized_ && inPlay_) {
        JPH::SphereShapeSettings shapeSettings(radius);
        auto shapeRes = shapeSettings.Create();
        if (shapeRes.IsValid()) {
            JPH::BodyCreationSettings settings(
                shapeRes.Get(),
                toJolt(origin),
                JPH::Quat::sIdentity(),
                JPH::EMotionType::Dynamic,
                Layers::MOVING);
            settings.mFriction = rb.friction;
            settings.mRestitution = rb.restitution;
            settings.mLinearDamping = 0.04f;
            settings.mAngularDamping = 0.06f;
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = rb.mass;
            settings.mLinearVelocity = toJolt(rb.linearVelocity);
            settings.mUserData = static_cast<JPH::uint64>(id);

            JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();
            JPH::BodyID bodyId = bodyInterface.CreateAndAddBody(settings, JPH::EActivation::Activate);
            if (!bodyId.IsInvalid()) {
                const uint32_t raw = bodyId.GetIndexAndSequenceNumber();
                entityToBodyRaw_[id] = raw;
                bodyRawToEntity_[raw] = id;
            }
        }
    }

    return id;
}

RaycastHit PhysicsSystem::raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDist) const {
    RaycastHit out;
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem) return out;
    const float len = glm::length(direction);
    if (len < 1e-5f || maxDist <= 0.0f) return out;
    const glm::vec3 dir = direction / len;

    JPH::RRayCast ray(toJolt(origin), toJolt(dir * maxDist));
    JPH::RayCastResult hit;
    if (impl_->physicsSystem->GetNarrowPhaseQuery().CastRay(ray, hit)) {
        out.hit = true;
        out.distance = hit.mFraction * maxDist;
        out.position = origin + dir * out.distance;

        JPH::BodyLockRead lock(impl_->physicsSystem->GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded()) {
            const JPH::Body& body = lock.GetBody();
            out.entity = static_cast<EntityId>(body.GetUserData());
            out.normal = fromJolt(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, toJolt(out.position)));
        }
    }
    return out;
}

void PhysicsSystem::applyImpulse(EntityId entity, const glm::vec3& impulse) {
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem) return;
    auto it = entityToBodyRaw_.find(entity);
    if (it == entityToBodyRaw_.end()) return;
    impl_->physicsSystem->GetBodyInterface().AddImpulse(JPH::BodyID(it->second), toJolt(impulse));
}

void PhysicsSystem::setLinearVelocity(EntityId entity, const glm::vec3& velocity) {
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem) return;
    auto it = entityToBodyRaw_.find(entity);
    if (it == entityToBodyRaw_.end()) return;
    impl_->physicsSystem->GetBodyInterface().SetLinearVelocity(JPH::BodyID(it->second), toJolt(velocity));
}

glm::vec3 PhysicsSystem::getLinearVelocity(EntityId entity) const {
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem) return glm::vec3(0.0f);
    auto it = entityToBodyRaw_.find(entity);
    if (it == entityToBodyRaw_.end()) return glm::vec3(0.0f);
    return fromJolt(impl_->physicsSystem->GetBodyInterface().GetLinearVelocity(JPH::BodyID(it->second)));
}

void PhysicsSystem::updateChunkCollider(EntityId entity, const MeshData& mesh) {
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem || entity == kInvalidEntity) return;

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();
    auto removeExisting = [&]() {
        auto it = entityToBodyRaw_.find(entity);
        if (it != entityToBodyRaw_.end()) {
            const JPH::BodyID oldId(it->second);
            if (!oldId.IsInvalid()) {
                bodyInterface.RemoveBody(oldId);
                bodyInterface.DestroyBody(oldId);
            }
            bodyRawToEntity_.erase(it->second);
            entityToBodyRaw_.erase(it);
        }
    };

    if (mesh.vertices.empty() || mesh.indices.size() < 3) {
        removeExisting();
        return;
    }

    JPH::TriangleList tris;
    tris.reserve(mesh.indices.size() / 3);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t i0 = mesh.indices[i];
        const uint32_t i1 = mesh.indices[i + 1];
        const uint32_t i2 = mesh.indices[i + 2];
        if (i0 >= mesh.vertices.size() || i1 >= mesh.vertices.size() || i2 >= mesh.vertices.size()) continue;
        const glm::vec3 p0 = mesh.vertices[i0].pos;
        const glm::vec3 p1 = mesh.vertices[i1].pos;
        const glm::vec3 p2 = mesh.vertices[i2].pos;
        const glm::vec3 cross = glm::cross(p1 - p0, p2 - p0);
        if (glm::dot(cross, cross) < 1e-10f) continue;
        tris.emplace_back(toJolt(p0), toJolt(p1), toJolt(p2));
    }
    if (tris.empty()) {
        removeExisting();
        return;
    }

    JPH::MeshShapeSettings shapeSettings(tris);
    auto shapeRes = shapeSettings.Create();
    if (!shapeRes.IsValid()) {
        HELIOS_WARN("Physics", "Failed to build chunk MeshShape for entity {}.", entity);
        return;
    }

    removeExisting();

    JPH::BodyCreationSettings settings(
        shapeRes.Get(),
        JPH::RVec3::sZero(),
        JPH::Quat::sIdentity(),
        JPH::EMotionType::Static,
        Layers::NON_MOVING);
    settings.mFriction = 0.72f;
    settings.mRestitution = 0.05f;
    settings.mUserData = static_cast<JPH::uint64>(entity);

    const JPH::BodyID id = bodyInterface.CreateAndAddBody(settings, JPH::EActivation::DontActivate);
    if (!id.IsInvalid()) {
        const uint32_t raw = id.GetIndexAndSequenceNumber();
        entityToBodyRaw_[entity] = raw;
        bodyRawToEntity_[raw] = entity;
    }
}

void PhysicsSystem::removeChunkCollider(EntityId entity) {
    if (!initialized_ || !impl_->physicsSystem || entity == kInvalidEntity) return;
    auto it = entityToBodyRaw_.find(entity);
    if (it == entityToBodyRaw_.end()) return;
    JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();
    const JPH::BodyID oldId(it->second);
    if (!oldId.IsInvalid()) {
        bodyInterface.RemoveBody(oldId);
        bodyInterface.DestroyBody(oldId);
    }
    bodyRawToEntity_.erase(it->second);
    entityToBodyRaw_.erase(it);
}

void PhysicsSystem::addStaticBoxCollider(EntityId entity, const glm::vec3& pos, const glm::vec3& halfExtents) {
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem || entity == kInvalidEntity) return;
    removeChunkCollider(entity);
    const glm::vec3 he(
        std::max(halfExtents.x, 0.05f),
        std::max(halfExtents.y, 0.05f),
        std::max(halfExtents.z, 0.05f));
    const float convexRadius = std::min({0.02f, he.x * 0.2f, he.y * 0.2f, he.z * 0.2f});
    JPH::BoxShapeSettings shapeSettings(toJolt(he), convexRadius);
    auto shapeRes = shapeSettings.Create();
    if (!shapeRes.IsValid()) {
        HELIOS_WARN("Physics", "Failed to build static BoxShape for entity {}.", entity);
        return;
    }
    JPH::BodyCreationSettings settings(
        shapeRes.Get(),
        toJolt(pos),
        JPH::Quat::sIdentity(),
        JPH::EMotionType::Static,
        Layers::NON_MOVING);
    settings.mFriction = 0.72f;
    settings.mRestitution = 0.05f;
    settings.mUserData = static_cast<JPH::uint64>(entity);
    JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();
    const JPH::BodyID id = bodyInterface.CreateAndAddBody(settings, JPH::EActivation::DontActivate);
    if (!id.IsInvalid()) {
        const uint32_t raw = id.GetIndexAndSequenceNumber();
        entityToBodyRaw_[entity] = raw;
        bodyRawToEntity_[raw] = entity;
    }
}

void PhysicsSystem::setGravity(const glm::vec3& gravity) {
    if (!initialized_ || !impl_->physicsSystem) return;
    impl_->physicsSystem->SetGravity(toJolt(gravity));
}

void PhysicsSystem::addDynamicBoxCollider(EntityId entity, const glm::vec3& pos, const glm::vec3& halfExtents, float mass) {
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem || entity == kInvalidEntity) return;
    removeChunkCollider(entity);
    const glm::vec3 he(
        std::max(halfExtents.x, 0.05f),
        std::max(halfExtents.y, 0.05f),
        std::max(halfExtents.z, 0.05f));
    const float convexRadius = std::min({0.02f, he.x * 0.2f, he.y * 0.2f, he.z * 0.2f});
    JPH::BoxShapeSettings shapeSettings(toJolt(he), convexRadius);
    auto shapeRes = shapeSettings.Create();
    if (!shapeRes.IsValid()) return;
    JPH::BodyCreationSettings settings(
        shapeRes.Get(),
        toJolt(pos),
        JPH::Quat::sIdentity(),
        JPH::EMotionType::Dynamic,
        Layers::MOVING);
    settings.mFriction = 0.58f;
    settings.mRestitution = 0.18f;
    settings.mLinearDamping = 0.05f;
    settings.mAngularDamping = 0.08f;
    settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    settings.mMassPropertiesOverride.mMass = std::max(mass, 0.2f);
    settings.mUserData = static_cast<JPH::uint64>(entity);
    JPH::BodyInterface& bodyInterface = impl_->physicsSystem->GetBodyInterface();
    const JPH::BodyID id = bodyInterface.CreateAndAddBody(settings, JPH::EActivation::Activate);
    if (!id.IsInvalid()) {
        const uint32_t raw = id.GetIndexAndSequenceNumber();
        entityToBodyRaw_[entity] = raw;
        bodyRawToEntity_[raw] = entity;
    }
}

void PhysicsSystem::setVehicleInput(EntityId entity, float throttle, float steer, float brake, float handbrake) {
    auto it = impl_->vehicles.find(entity);
    if (it == impl_->vehicles.end() || !it->second) return;
    auto* ctrl = static_cast<JPH::WheeledVehicleController*>(it->second->GetController());
    if (ctrl) {
        ctrl->SetDriverInput(std::clamp(throttle, -1.0f, 1.0f),
                             std::clamp(steer, -1.0f, 1.0f),
                             std::clamp(brake, 0.0f, 1.0f),
                             std::clamp(handbrake, 0.0f, 1.0f));
    }
    auto bIt = entityToBodyRaw_.find(entity);
    if (bIt != entityToBodyRaw_.end() && (std::abs(throttle) > 0.01f || std::abs(steer) > 0.01f)) {
        impl_->physicsSystem->GetBodyInterface().ActivateBody(JPH::BodyID(bIt->second));
    }
}

float PhysicsSystem::getVehicleSpeed(EntityId entity) const {
    auto bIt = entityToBodyRaw_.find(entity);
    if (bIt == entityToBodyRaw_.end() || !impl_->physicsSystem) return 0.0f;
    return glm::length(fromJolt(impl_->physicsSystem->GetBodyInterface().GetLinearVelocity(JPH::BodyID(bIt->second)))) * 3.6f;
}

float PhysicsSystem::getVehicleRpm(EntityId entity) const {
    auto it = impl_->vehicles.find(entity);
    if (it == impl_->vehicles.end() || !it->second) return 0.0f;
    auto* ctrl = static_cast<JPH::WheeledVehicleController*>(it->second->GetController());
    return ctrl ? ctrl->GetEngine().GetCurrentRPM() : 0.0f;
}

void PhysicsSystem::shiftOrigin(const glm::vec3& delta) {
    if (!initialized_ || !inPlay_ || !impl_->physicsSystem) return;
    JPH::BodyInterface& bi = impl_->physicsSystem->GetBodyInterface();
    const JPH::RVec3 shift = toJolt(delta);
    for (const auto& [ent, raw] : entityToBodyRaw_) {
        const JPH::BodyID bid(raw);
        if (!bid.IsInvalid()) {
            bi.SetPosition(bid, bi.GetPosition(bid) - shift, JPH::EActivation::DontActivate);
        }
    }
    if (impl_->character) {
        impl_->character->SetPosition(impl_->character->GetPosition() - shift);
    }
}

} // namespace helios

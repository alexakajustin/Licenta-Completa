#pragma once

#include "Simulation/JoltCommon.h"
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Collision/ContactListener.h>

#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class GameObject;

// Layer declarations
namespace Layers {
    static constexpr JPH::ObjectLayer NON_MOVING = 0;
    static constexpr JPH::ObjectLayer MOVING = 1;
    static constexpr JPH::ObjectLayer NUM_LAYERS = 2;
}

namespace BroadPhaseLayers {
    static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
    static constexpr JPH::BroadPhaseLayer MOVING(1);
    static constexpr JPH::uint NUM_LAYERS(2);
}

// Convert GLM to Jolt
inline JPH::Vec3 ToJolt(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }
inline glm::vec3 ToGlm(const JPH::Vec3& v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); }

/**
 * @struct RaycastHit
 * @brief Result of a physics raycast, spherecast, or collision contact.
 * Stores the target GameObject by monotonic 64-bit ID so cached Lua hits never dangle.
 */
struct RaycastHit {
    uint64_t objectId = 0;
    glm::vec3 point{ 0.0f };
    glm::vec3 normal{ 0.0f, 1.0f, 0.0f };
    float distance = 0.0f;
    float fraction = 0.0f;
    bool isTrigger = false;

    GameObject* GetObject() const;
};

class PhysicsSystem {
public:
    static PhysicsSystem& GetInstance() {
        static PhysicsSystem instance;
        return instance;
    }

    void Init();
    void Shutdown();

    // Steps simulation using a fixed-timestep accumulator (clamped to mMaxSubSteps) and dispatches contact callbacks.
    void Update(float deltaTime);
    // Runs exactly one fixed physics step of 'dt' seconds and dispatches contact callbacks.
    void StepFixed(float dt);
    void ResetAccumulator() { mAccumulator = 0.0f; mAlpha = 1.0f; }

    // Where a body is at the moment being drawn: between its last two steps, so motion is smooth at
    // any frame rate (steps come 60 times a second, frames do not)
    void GetDrawnPose(JPH::BodyID id, JPH::Vec3& position, JPH::Quat& rotation) const;
    // The body was put somewhere: it does not glide there from where it was
    void ForgetPreviousPose(JPH::BodyID id);

    float GetFixedTimestep() const { return mFixedTimestep; }
    void SetFixedTimestep(float dt) { if (dt >= 1.0f / 240.0f && dt <= 0.25f) mFixedTimestep = dt; }
    int GetMaxSubSteps() const { return mMaxSubSteps; }
    void SetMaxSubSteps(int steps) { if (steps >= 1 && steps <= 32) mMaxSubSteps = steps; }

    glm::vec3 GetGravity() const;
    void SetGravity(const glm::vec3& gravity);

    // Queries
    bool Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, RaycastHit& outHit,
        const GameObject* ignore = nullptr, bool includeTriggers = false) const;
    std::vector<RaycastHit> RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
        const GameObject* ignore = nullptr, bool includeTriggers = false) const;
    bool SphereCast(const glm::vec3& origin, float radius, const glm::vec3& direction, float maxDistance, RaycastHit& outHit,
        const GameObject* ignore = nullptr, bool includeTriggers = false) const;
    std::vector<GameObject*> OverlapSphere(const glm::vec3& center, float radius,
        const GameObject* ignore = nullptr, bool includeTriggers = true) const;

    // Body metadata tracking (safe during Jolt multithreaded OnContactRemoved where bodies cannot be locked)
    void RegisterBody(JPH::BodyID id, uint64_t gameObjectId, bool isSensor);
    void UnregisterBody(JPH::BodyID id);
    bool IsBodySensor(JPH::BodyID id) const;
    uint64_t GetBodyObjectID(JPH::BodyID id) const;

    // Allows CharacterVirtual (which is not in the broadphase directly) to feed solid/trigger hits into the same callback pipeline
    void ReportCharacterContact(uint64_t characterObjId, JPH::BodyID otherBodyId, const glm::vec3& point, const glm::vec3& normal);
    void FlushCharacterContacts(uint64_t characterObjId);
    void ClearContacts();

    JPH::PhysicsSystem* GetJoltSystem() { return mPhysicsSystem.get(); }
    JPH::BodyInterface& GetBodyInterface() { return mPhysicsSystem->GetBodyInterface(); }
    JPH::TempAllocator* GetTempAllocator() { return mTempAllocator.get(); }

private:
    PhysicsSystem() = default;
    ~PhysicsSystem() = default;

    void DispatchContactEvents();

    std::unique_ptr<JPH::PhysicsSystem> mPhysicsSystem;
    std::unique_ptr<JPH::TempAllocatorImpl> mTempAllocator;
    std::unique_ptr<JPH::JobSystemThreadPool> mJobSystem;

    // We must hold pointers to the interfaces to keep them alive
    void* mBPLayerInterface = nullptr;
    void* mObjectVsBPLayerFilter = nullptr;
    void* mObjectLayerPairFilter = nullptr;
    void* mContactListener = nullptr;

    float mFixedTimestep = 1.0f / 60.0f;
    float mAccumulator = 0.0f;
    float mAlpha = 1.0f; // How far the drawn moment is from the last step but one to the last one

    struct PreviousPose { JPH::Vec3 position; JPH::Quat rotation; uint64_t step = 0; };
    std::vector<PreviousPose> mPreviousPoses; // By body index; valid when 'step' is the last one
    JPH::BodyIDVector mActiveBodies;
    uint64_t mStep = 0;
    int mMaxSubSteps = 4;

    struct BodyMeta {
        uint64_t objectId = 0;
        bool isSensor = false;
    };

    struct PairKey {
        uint32_t bodyA = 0; // JPH::BodyID::GetIndexAndSequenceNumber(), ordered bodyA <= bodyB
        uint32_t bodyB = 0;
        bool operator==(const PairKey& o) const { return bodyA == o.bodyA && bodyB == o.bodyB; }
    };
    struct PairKeyHash {
        size_t operator()(const PairKey& k) const {
            return (static_cast<size_t>(k.bodyA) << 32) ^ static_cast<size_t>(k.bodyB);
        }
    };
    struct SubShapeKeyHash {
        size_t operator()(const JPH::SubShapeIDPair& p) const { return static_cast<size_t>(p.GetHash()); }
    };

    struct ActivePairState {
        uint64_t objA = 0;
        uint64_t objB = 0;
        bool isSensor = false;
        int subShapeCount = 0;
        bool reportedEnter = false;
        bool touchedThisStep = false;
        glm::vec3 point{ 0.0f };
        glm::vec3 normalAToB{ 0.0f, 1.0f, 0.0f };
        float penetration = 0.0f;
    };

    struct QueuedContactEvent {
        enum class Kind { Enter, Stay, Exit } kind = Kind::Enter;
        uint64_t objA = 0;
        uint64_t objB = 0;
        bool isSensor = false;
        glm::vec3 point{ 0.0f };
        glm::vec3 normalAToB{ 0.0f, 1.0f, 0.0f };
        float penetration = 0.0f;
    };

    mutable std::mutex mContactMutex;
    std::unordered_map<uint32_t, BodyMeta> mBodyMeta;
    std::unordered_map<JPH::SubShapeIDPair, PairKey, SubShapeKeyHash> mSubShapeToPair;
    std::unordered_map<PairKey, ActivePairState, PairKeyHash> mActivePairs;
    std::vector<QueuedContactEvent> mPendingExits;

    // Virtual character contacts keyed by (characterObjId, otherObjId)
    struct CharContactState {
        uint64_t otherObjId = 0;
        bool isSensor = false;
        bool wasActive = false;
        bool activeNow = false;
        glm::vec3 point{ 0.0f };
        glm::vec3 normalToChar{ 0.0f, 1.0f, 0.0f };
    };
    std::unordered_map<uint64_t, std::unordered_map<uint64_t, CharContactState>> mCharContacts;

    bool mInitialized = false;
    friend class EngineContactListener;
};

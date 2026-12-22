#include "PhysicsSystem.h"
#include "Scene/GameObject.h"
#include "Scene/GameObjectRegistry.h"
#include "Scene/LuaScriptComponent.h"

#include <iostream>
#include <cstdarg>
#include <cmath>
#include <algorithm>
#include <thread>

#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>

JPH_SUPPRESS_WARNINGS

GameObject* RaycastHit::GetObject() const {
    return objectId != 0 ? GameObjectRegistry::FindByID(objectId) : nullptr;
}

static void TraceImpl(const char* inFMT, ...) {
    va_list list;
    va_start(list, inFMT);
    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), inFMT, list);
    va_end(list);
    std::cout << "[Jolt] " << buffer << std::endl;
}

#ifdef JPH_ENABLE_ASSERTS
static bool AssertFailedImpl(const char* inExpression, const char* inMessage, const char* inFile, JPH::uint inLine) {
    std::cerr << "[Jolt Assert] " << inFile << ":" << inLine << " (" << inExpression << ") " << (inMessage ? inMessage : "") << std::endl;
    return true; // Break
}
#endif // JPH_ENABLE_ASSERTS

class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
public:
    BPLayerInterfaceImpl() {
        mObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
        mObjectToBroadPhase[Layers::MOVING] = BroadPhaseLayers::MOVING;
    }
    virtual JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }
    virtual JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override {
        JPH_ASSERT(inLayer < Layers::NUM_LAYERS);
        return mObjectToBroadPhase[inLayer];
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    virtual const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override {
        switch ((JPH::BroadPhaseLayer::Type)inLayer) {
            case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::NON_MOVING: return "NON_MOVING";
            case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::MOVING: return "MOVING";
            default: JPH_ASSERT(false); return "INVALID";
        }
    }
#endif
private:
    JPH::BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS];
};

class ObjectVsBroadPhaseLayerFilterImpl : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    virtual bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override {
        switch (inLayer1) {
            case Layers::NON_MOVING: return inLayer2 == BroadPhaseLayers::MOVING;
            case Layers::MOVING: return true;
            default: JPH_ASSERT(false); return false;
        }
    }
};

class ObjectLayerPairFilterImpl : public JPH::ObjectLayerPairFilter {
public:
    virtual bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override {
        switch (inObject1) {
            case Layers::NON_MOVING: return inObject2 == Layers::MOVING;
            case Layers::MOVING: return true;
            default: JPH_ASSERT(false); return false;
        }
    }
};

/**
 * @class EngineContactListener
 * @brief Thread-safe Jolt ContactListener recording sub-shape pairs and manifold metadata
 * so enter/stay/exit callbacks fire cleanly on the main thread after the step unlocks all bodies.
 */
class EngineContactListener final : public JPH::ContactListener {
public:
    explicit EngineContactListener(PhysicsSystem& owner) : mOwner(owner) {}

    void RecordContact(const JPH::Body& inBody1, const JPH::Body& inBody2,
                       const JPH::ContactManifold& inManifold, const JPH::ContactSettings& ioSettings) {
        const uint32_t raw1 = inBody1.GetID().GetIndexAndSequenceNumber();
        const uint32_t raw2 = inBody2.GetID().GetIndexAndSequenceNumber();
        const bool swapped = raw1 > raw2;

        PhysicsSystem::PairKey pairKey;
        pairKey.bodyA = swapped ? raw2 : raw1;
        pairKey.bodyB = swapped ? raw1 : raw2;

        const uint64_t obj1 = inBody1.GetUserData();
        const uint64_t obj2 = inBody2.GetUserData();
        const uint64_t objA = swapped ? obj2 : obj1;
        const uint64_t objB = swapped ? obj1 : obj2;
        if (objA == 0 || objB == 0 || objA == objB) return;

        const bool isSensor = ioSettings.mIsSensor || inBody1.IsSensor() || inBody2.IsSensor();

        glm::vec3 point(0.0f);
        if (!inManifold.mRelativeContactPointsOn1.empty()) {
            JPH::RVec3 wp = inManifold.GetWorldSpaceContactPointOn1(0);
            point = glm::vec3((float)wp.GetX(), (float)wp.GetY(), (float)wp.GetZ());
        } else {
            JPH::RVec3 wp = inBody1.GetPosition();
            point = glm::vec3((float)wp.GetX(), (float)wp.GetY(), (float)wp.GetZ());
        }

        // mWorldSpaceNormal points from body1 towards body2 (direction to move body2 out of collision)
        glm::vec3 n12 = ToGlm(inManifold.mWorldSpaceNormal);
        float nLen = glm::length(n12);
        if (nLen > 1e-5f) n12 /= nLen;
        else n12 = glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 normalAToB = swapped ? -n12 : n12;

        const JPH::SubShapeIDPair subPair(
            inBody1.GetID(), inManifold.mSubShapeID1,
            inBody2.GetID(), inManifold.mSubShapeID2);

        std::lock_guard<std::mutex> lock(mOwner.mContactMutex);
        auto& state = mOwner.mActivePairs[pairKey];
        if (mOwner.mSubShapeToPair.find(subPair) == mOwner.mSubShapeToPair.end()) {
            mOwner.mSubShapeToPair.emplace(subPair, pairKey);
            state.subShapeCount++;
        }
        state.objA = objA;
        state.objB = objB;
        state.isSensor = isSensor;
        state.point = point;
        state.normalAToB = normalAToB;
        state.penetration = inManifold.mPenetrationDepth;
        state.touchedThisStep = true;
    }

    virtual void OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
                                const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) override {
        RecordContact(inBody1, inBody2, inManifold, ioSettings);
    }

    virtual void OnContactPersisted(const JPH::Body& inBody1, const JPH::Body& inBody2,
                                    const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) override {
        RecordContact(inBody1, inBody2, inManifold, ioSettings);
    }

    virtual void OnContactRemoved(const JPH::SubShapeIDPair& inSubShapePair) override {
        std::lock_guard<std::mutex> lock(mOwner.mContactMutex);
        auto itSub = mOwner.mSubShapeToPair.find(inSubShapePair);
        if (itSub == mOwner.mSubShapeToPair.end()) return;

        PhysicsSystem::PairKey pairKey = itSub->second;
        mOwner.mSubShapeToPair.erase(itSub);

        auto itPair = mOwner.mActivePairs.find(pairKey);
        if (itPair == mOwner.mActivePairs.end()) return;

        itPair->second.subShapeCount--;
        if (itPair->second.subShapeCount <= 0) {
            if (itPair->second.reportedEnter) {
                PhysicsSystem::QueuedContactEvent ev;
                ev.kind = PhysicsSystem::QueuedContactEvent::Kind::Exit;
                ev.objA = itPair->second.objA;
                ev.objB = itPair->second.objB;
                ev.isSensor = itPair->second.isSensor;
                ev.point = itPair->second.point;
                ev.normalAToB = itPair->second.normalAToB;
                ev.penetration = 0.0f;
                mOwner.mPendingExits.push_back(ev);
            }
            mOwner.mActivePairs.erase(itPair);
        }
    }

private:
    PhysicsSystem& mOwner;
};

namespace {
    class QueryBodyFilter final : public JPH::BodyFilter {
    public:
        QueryBodyFilter(const PhysicsSystem& sys, uint64_t ignoreObjectId, bool includeTriggers)
            : mSys(sys), mIgnoreObjectId(ignoreObjectId), mIncludeTriggers(includeTriggers) {}

        virtual bool ShouldCollide(const JPH::BodyID& inBodyID) const override {
            if (mIgnoreObjectId != 0 && mSys.GetBodyObjectID(inBodyID) == mIgnoreObjectId)
                return false;
            if (!mIncludeTriggers && mSys.IsBodySensor(inBodyID))
                return false;
            return true;
        }

        virtual bool ShouldCollideLocked(const JPH::Body& inBody) const override {
            if (mIgnoreObjectId != 0 && inBody.GetUserData() == mIgnoreObjectId)
                return false;
            if (!mIncludeTriggers && inBody.IsSensor())
                return false;
            return true;
        }

    private:
        const PhysicsSystem& mSys;
        uint64_t mIgnoreObjectId = 0;
        bool mIncludeTriggers = false;
    };

    void DispatchScriptsCollision(GameObject* self, GameObject* other, const RaycastHit& hit, bool isEnter) {
        if (!self || !other) return;
        for (const auto& comp : self->GetComponents()) {
            auto* script = dynamic_cast<LuaScriptComponent*>(comp.get());
            if (script && script->IsRunning()) {
                if (isEnter) script->OnCollisionEnter(other, hit);
                else script->OnCollisionStay(other, hit);
            }
        }
    }

    void DispatchScriptsCollisionExit(GameObject* self, GameObject* other) {
        if (!self || !other) return;
        for (const auto& comp : self->GetComponents()) {
            auto* script = dynamic_cast<LuaScriptComponent*>(comp.get());
            if (script && script->IsRunning()) {
                script->OnCollisionExit(other);
            }
        }
    }

    void DispatchScriptsTrigger(GameObject* self, GameObject* other, int phase /*0=Enter, 1=Stay, 2=Exit*/) {
        if (!self || !other) return;
        for (const auto& comp : self->GetComponents()) {
            auto* script = dynamic_cast<LuaScriptComponent*>(comp.get());
            if (script && script->IsRunning()) {
                if (phase == 0) script->OnTriggerEnter(other);
                else if (phase == 1) script->OnTriggerStay(other);
                else script->OnTriggerExit(other);
            }
        }
    }
}

void PhysicsSystem::Init() {
    if (mInitialized) return;

    JPH::RegisterDefaultAllocator();

    JPH::Trace = TraceImpl;
    JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = AssertFailedImpl;)

    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();

    mTempAllocator = std::make_unique<JPH::TempAllocatorImpl>(10 * 1024 * 1024);
    unsigned int threads = std::thread::hardware_concurrency();
    int workerThreads = threads > 1 ? static_cast<int>(threads - 1) : 1;
    mJobSystem = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, workerThreads);

    mBPLayerInterface = new BPLayerInterfaceImpl();
    mObjectVsBPLayerFilter = new ObjectVsBroadPhaseLayerFilterImpl();
    mObjectLayerPairFilter = new ObjectLayerPairFilterImpl();
    mContactListener = new EngineContactListener(*this);

    const JPH::uint cMaxBodies = 10240;
    const JPH::uint cNumBodyMutexes = 0;
    const JPH::uint cMaxBodyPairs = 10240;
    const JPH::uint cMaxContactConstraints = 10240;

    mPhysicsSystem = std::make_unique<JPH::PhysicsSystem>();
    mPhysicsSystem->Init(cMaxBodies, cNumBodyMutexes, cMaxBodyPairs, cMaxContactConstraints,
        *static_cast<BPLayerInterfaceImpl*>(mBPLayerInterface),
        *static_cast<ObjectVsBroadPhaseLayerFilterImpl*>(mObjectVsBPLayerFilter),
        *static_cast<ObjectLayerPairFilterImpl*>(mObjectLayerPairFilter));
    mPhysicsSystem->SetContactListener(static_cast<EngineContactListener*>(mContactListener));

    mAccumulator = 0.0f;
    mInitialized = true;
    std::cout << "Jolt Physics Initialized." << std::endl;
}

void PhysicsSystem::Shutdown() {
    if (!mInitialized) return;

    ClearContacts();
    {
        std::lock_guard<std::mutex> lock(mContactMutex);
        mBodyMeta.clear();
    }

    if (mPhysicsSystem) {
        mPhysicsSystem->SetContactListener(nullptr);
    }
    mPhysicsSystem.reset();
    delete static_cast<EngineContactListener*>(mContactListener);
    mContactListener = nullptr;
    delete static_cast<ObjectLayerPairFilterImpl*>(mObjectLayerPairFilter);
    mObjectLayerPairFilter = nullptr;
    delete static_cast<ObjectVsBroadPhaseLayerFilterImpl*>(mObjectVsBPLayerFilter);
    mObjectVsBPLayerFilter = nullptr;
    delete static_cast<BPLayerInterfaceImpl*>(mBPLayerInterface);
    mBPLayerInterface = nullptr;

    mJobSystem.reset();
    mTempAllocator.reset();

    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;

    mAccumulator = 0.0f;
    mInitialized = false;
}

void PhysicsSystem::StepFixed(float dt) {
    if (!mInitialized || dt <= 0.0f) return;

    {
        std::lock_guard<std::mutex> lock(mContactMutex);
        for (auto& [key, state] : mActivePairs) {
            state.touchedThisStep = false;
        }
    }

    mAlpha = 1.0f;
    mStep++;
    mPhysicsSystem->GetActiveBodies(JPH::EBodyType::RigidBody, mActiveBodies);
    const JPH::BodyInterface& bodies = mPhysicsSystem->GetBodyInterfaceNoLock();
    for (const JPH::BodyID& id : mActiveBodies) {
        if (id.GetIndex() >= mPreviousPoses.size()) mPreviousPoses.resize(id.GetIndex() + 64);
        PreviousPose& previous = mPreviousPoses[id.GetIndex()];
        bodies.GetPositionAndRotation(id, previous.position, previous.rotation);
        previous.step = mStep;
    }

    const int cCollisionSteps = 1;
    mPhysicsSystem->Update(dt, cCollisionSteps, mTempAllocator.get(), mJobSystem.get());
    DispatchContactEvents();
}

void PhysicsSystem::Update(float deltaTime) {
    if (!mInitialized || deltaTime <= 0.0f) return;

    // Clamp huge frame spikes so we never enter a spiral of death
    float maxAccum = mFixedTimestep * static_cast<float>(mMaxSubSteps);
    mAccumulator += deltaTime;
    if (mAccumulator > maxAccum) {
        mAccumulator = maxAccum;
    }

    int stepsRun = 0;
    while (mAccumulator + 1e-6f >= mFixedTimestep && stepsRun < mMaxSubSteps) {
        StepFixed(mFixedTimestep);
        mAccumulator -= mFixedTimestep;
        if (mAccumulator < 0.0f) mAccumulator = 0.0f;
        stepsRun++;
    }
    mAlpha = std::clamp(mAccumulator / mFixedTimestep, 0.0f, 1.0f);
}

void PhysicsSystem::GetDrawnPose(JPH::BodyID id, JPH::Vec3& position, JPH::Quat& rotation) const {
    mPhysicsSystem->GetBodyInterface().GetPositionAndRotation(id, position, rotation);
    if (mAlpha >= 1.0f || id.GetIndex() >= mPreviousPoses.size()) return;
    const PreviousPose& previous = mPreviousPoses[id.GetIndex()];
    if (previous.step != mStep || mStep == 0) return; // Asleep, or just put there
    position = previous.position + mAlpha * (position - previous.position);
    rotation = previous.rotation.SLERP(rotation, mAlpha).Normalized();
}

void PhysicsSystem::ForgetPreviousPose(JPH::BodyID id) {
    if (!id.IsInvalid() && id.GetIndex() < mPreviousPoses.size()) mPreviousPoses[id.GetIndex()].step = 0;
}

glm::vec3 PhysicsSystem::GetGravity() const {
    if (!mInitialized || !mPhysicsSystem) return glm::vec3(0.0f, -9.81f, 0.0f);
    return ToGlm(mPhysicsSystem->GetGravity());
}

void PhysicsSystem::SetGravity(const glm::vec3& gravity) {
    if (!mInitialized || !mPhysicsSystem) return;
    mPhysicsSystem->SetGravity(ToJolt(gravity));
}

void PhysicsSystem::RegisterBody(JPH::BodyID id, uint64_t gameObjectId, bool isSensor) {
    if (id.IsInvalid()) return;
    std::lock_guard<std::mutex> lock(mContactMutex);
    mBodyMeta[id.GetIndexAndSequenceNumber()] = BodyMeta{ gameObjectId, isSensor };
    ForgetPreviousPose(id); // The index may have been another body's
}

void PhysicsSystem::UnregisterBody(JPH::BodyID id) {
    if (id.IsInvalid()) return;
    const uint32_t raw = id.GetIndexAndSequenceNumber();
    std::lock_guard<std::mutex> lock(mContactMutex);
    mBodyMeta.erase(raw);

    for (auto it = mSubShapeToPair.begin(); it != mSubShapeToPair.end(); ) {
        if (it->first.GetBody1ID() == id || it->first.GetBody2ID() == id) {
            it = mSubShapeToPair.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = mActivePairs.begin(); it != mActivePairs.end(); ) {
        if (it->first.bodyA == raw || it->first.bodyB == raw) {
            if (it->second.reportedEnter) {
                QueuedContactEvent ev;
                ev.kind = QueuedContactEvent::Kind::Exit;
                ev.objA = it->second.objA;
                ev.objB = it->second.objB;
                ev.isSensor = it->second.isSensor;
                ev.point = it->second.point;
                ev.normalAToB = it->second.normalAToB;
                mPendingExits.push_back(ev);
            }
            it = mActivePairs.erase(it);
        } else {
            ++it;
        }
    }
}

bool PhysicsSystem::IsBodySensor(JPH::BodyID id) const {
    if (id.IsInvalid()) return false;
    std::lock_guard<std::mutex> lock(mContactMutex);
    auto it = mBodyMeta.find(id.GetIndexAndSequenceNumber());
    return it != mBodyMeta.end() && it->second.isSensor;
}

uint64_t PhysicsSystem::GetBodyObjectID(JPH::BodyID id) const {
    if (id.IsInvalid()) return 0;
    std::lock_guard<std::mutex> lock(mContactMutex);
    auto it = mBodyMeta.find(id.GetIndexAndSequenceNumber());
    return it != mBodyMeta.end() ? it->second.objectId : 0;
}

void PhysicsSystem::ClearContacts() {
    std::lock_guard<std::mutex> lock(mContactMutex);
    mSubShapeToPair.clear();
    mActivePairs.clear();
    mPendingExits.clear();
    mCharContacts.clear();
}

void PhysicsSystem::ReportCharacterContact(uint64_t characterObjId, JPH::BodyID otherBodyId, const glm::vec3& point, const glm::vec3& normal) {
    if (characterObjId == 0 || otherBodyId.IsInvalid()) return;
    std::lock_guard<std::mutex> lock(mContactMutex);
    auto itMeta = mBodyMeta.find(otherBodyId.GetIndexAndSequenceNumber());
    if (itMeta == mBodyMeta.end() || itMeta->second.objectId == 0 || itMeta->second.objectId == characterObjId) return;

    auto& entry = mCharContacts[characterObjId][itMeta->second.objectId];
    entry.otherObjId = itMeta->second.objectId;
    entry.isSensor = itMeta->second.isSensor;
    entry.activeNow = true;
    entry.point = point;
    entry.normalToChar = normal;
}

void PhysicsSystem::FlushCharacterContacts(uint64_t characterObjId) {
    std::vector<QueuedContactEvent> events;
    {
        std::lock_guard<std::mutex> lock(mContactMutex);
        auto itChar = mCharContacts.find(characterObjId);
        if (itChar == mCharContacts.end()) return;

        auto& map = itChar->second;
        for (auto it = map.begin(); it != map.end(); ) {
            CharContactState& st = it->second;
            if (st.activeNow) {
                QueuedContactEvent ev;
                ev.kind = st.wasActive ? QueuedContactEvent::Kind::Stay : QueuedContactEvent::Kind::Enter;
                ev.objA = characterObjId;
                ev.objB = st.otherObjId;
                ev.isSensor = st.isSensor;
                ev.point = st.point;
                ev.normalAToB = -st.normalToChar; // A=character -> B=other
                events.push_back(ev);

                st.wasActive = true;
                st.activeNow = false;
                ++it;
            } else {
                if (st.wasActive) {
                    QueuedContactEvent ev;
                    ev.kind = QueuedContactEvent::Kind::Exit;
                    ev.objA = characterObjId;
                    ev.objB = st.otherObjId;
                    ev.isSensor = st.isSensor;
                    ev.point = st.point;
                    ev.normalAToB = -st.normalToChar;
                    events.push_back(ev);
                }
                it = map.erase(it);
            }
        }
    }

    for (const auto& ev : events) {
        GameObject* a = GameObjectRegistry::FindByID(ev.objA);
        GameObject* b = GameObjectRegistry::FindByID(ev.objB);
        if (!a || !b) continue;

        if (ev.isSensor) {
            int phase = (ev.kind == QueuedContactEvent::Kind::Enter) ? 0 : (ev.kind == QueuedContactEvent::Kind::Stay ? 1 : 2);
            DispatchScriptsTrigger(a, b, phase);
            DispatchScriptsTrigger(b, a, phase);
        } else if (ev.kind == QueuedContactEvent::Kind::Exit) {
            DispatchScriptsCollisionExit(a, b);
            DispatchScriptsCollisionExit(b, a);
        } else {
            const bool isEnter = (ev.kind == QueuedContactEvent::Kind::Enter);
            RaycastHit hitForA{ ev.objB, ev.point, -ev.normalAToB, 0.0f, 0.0f, false };
            RaycastHit hitForB{ ev.objA, ev.point, ev.normalAToB, 0.0f, 0.0f, false };
            DispatchScriptsCollision(a, b, hitForA, isEnter);
            DispatchScriptsCollision(b, a, hitForB, isEnter);
        }
    }
}

void PhysicsSystem::DispatchContactEvents() {
    std::vector<QueuedContactEvent> events;
    {
        std::lock_guard<std::mutex> lock(mContactMutex);
        events.swap(mPendingExits);

        for (auto& [key, state] : mActivePairs) {
            if (!state.reportedEnter) {
                state.reportedEnter = true;
                QueuedContactEvent ev;
                ev.kind = QueuedContactEvent::Kind::Enter;
                ev.objA = state.objA;
                ev.objB = state.objB;
                ev.isSensor = state.isSensor;
                ev.point = state.point;
                ev.normalAToB = state.normalAToB;
                ev.penetration = state.penetration;
                events.push_back(ev);
            } else if (state.touchedThisStep) {
                QueuedContactEvent ev;
                ev.kind = QueuedContactEvent::Kind::Stay;
                ev.objA = state.objA;
                ev.objB = state.objB;
                ev.isSensor = state.isSensor;
                ev.point = state.point;
                ev.normalAToB = state.normalAToB;
                ev.penetration = state.penetration;
                events.push_back(ev);
            }
        }
    }

    for (const auto& ev : events) {
        GameObject* a = GameObjectRegistry::FindByID(ev.objA);
        GameObject* b = GameObjectRegistry::FindByID(ev.objB);
        if (!a || !b) continue;

        if (ev.isSensor) {
            int phase = (ev.kind == QueuedContactEvent::Kind::Enter) ? 0 : (ev.kind == QueuedContactEvent::Kind::Stay ? 1 : 2);
            DispatchScriptsTrigger(a, b, phase);
            DispatchScriptsTrigger(b, a, phase);
        } else if (ev.kind == QueuedContactEvent::Kind::Exit) {
            DispatchScriptsCollisionExit(a, b);
            DispatchScriptsCollisionExit(b, a);
        } else {
            const bool isEnter = (ev.kind == QueuedContactEvent::Kind::Enter);
            // normalAToB points from A towards B, so surface normal pointing towards A is -normalAToB
            RaycastHit hitForA{ ev.objB, ev.point, -ev.normalAToB, ev.penetration, 0.0f, false };
            RaycastHit hitForB{ ev.objA, ev.point, ev.normalAToB, ev.penetration, 0.0f, false };
            DispatchScriptsCollision(a, b, hitForA, isEnter);
            DispatchScriptsCollision(b, a, hitForB, isEnter);
        }
    }
}

bool PhysicsSystem::Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
                            RaycastHit& outHit, const GameObject* ignore, bool includeTriggers) const {
    if (!mInitialized || !mPhysicsSystem || maxDistance <= 0.0f) return false;
    float dirLen = glm::length(direction);
    if (dirLen <= 1e-6f) return false;
    glm::vec3 unitDir = direction / dirLen;

    JPH::RRayCast ray(ToJolt(origin), ToJolt(unitDir * maxDistance));
    JPH::RayCastResult hit;
    QueryBodyFilter bodyFilter(*this, ignore ? ignore->GetID() : 0, includeTriggers);

    if (!mPhysicsSystem->GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, bodyFilter)) {
        return false;
    }

    JPH::RVec3 hitPoint = ray.GetPointOnRay(hit.mFraction);
    glm::vec3 normal(0.0f, 1.0f, 0.0f);
    uint64_t hitObjId = 0;
    bool sensor = false;

    {
        JPH::BodyLockRead lock(mPhysicsSystem->GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded()) {
            const JPH::Body& body = lock.GetBody();
            normal = ToGlm(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPoint));
            hitObjId = body.GetUserData();
            sensor = body.IsSensor();
        }
    }
    if (hitObjId == 0) hitObjId = GetBodyObjectID(hit.mBodyID);

    outHit.objectId = hitObjId;
    outHit.point = glm::vec3((float)hitPoint.GetX(), (float)hitPoint.GetY(), (float)hitPoint.GetZ());
    outHit.normal = normal;
    outHit.fraction = hit.mFraction;
    outHit.distance = hit.mFraction * maxDistance;
    outHit.isTrigger = sensor;
    return outHit.GetObject() != nullptr;
}

std::vector<RaycastHit> PhysicsSystem::RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
                                                  const GameObject* ignore, bool includeTriggers) const {
    std::vector<RaycastHit> results;
    if (!mInitialized || !mPhysicsSystem || maxDistance <= 0.0f) return results;
    float dirLen = glm::length(direction);
    if (dirLen <= 1e-6f) return results;
    glm::vec3 unitDir = direction / dirLen;

    JPH::RRayCast ray(ToJolt(origin), ToJolt(unitDir * maxDistance));
    JPH::RayCastSettings settings;
    settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;
    settings.mBackFaceModeConvex = JPH::EBackFaceMode::IgnoreBackFaces;

    JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
    QueryBodyFilter bodyFilter(*this, ignore ? ignore->GetID() : 0, includeTriggers);
    mPhysicsSystem->GetNarrowPhaseQuery().CastRay(ray, settings, collector, {}, {}, bodyFilter);

    if (!collector.HadHit()) return results;
    collector.Sort();

    results.reserve(collector.mHits.size());
    for (const JPH::RayCastResult& hit : collector.mHits) {
        JPH::RVec3 hitPoint = ray.GetPointOnRay(hit.mFraction);
        glm::vec3 normal(0.0f, 1.0f, 0.0f);
        uint64_t hitObjId = 0;
        bool sensor = false;

        {
            JPH::BodyLockRead lock(mPhysicsSystem->GetBodyLockInterface(), hit.mBodyID);
            if (lock.Succeeded()) {
                const JPH::Body& body = lock.GetBody();
                normal = ToGlm(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPoint));
                hitObjId = body.GetUserData();
                sensor = body.IsSensor();
            }
        }
        if (hitObjId == 0) hitObjId = GetBodyObjectID(hit.mBodyID);
        if (hitObjId == 0 || GameObjectRegistry::FindByID(hitObjId) == nullptr) continue;

        RaycastHit out;
        out.objectId = hitObjId;
        out.point = glm::vec3((float)hitPoint.GetX(), (float)hitPoint.GetY(), (float)hitPoint.GetZ());
        out.normal = normal;
        out.fraction = hit.mFraction;
        out.distance = hit.mFraction * maxDistance;
        out.isTrigger = sensor;
        results.push_back(out);
    }
    return results;
}

bool PhysicsSystem::SphereCast(const glm::vec3& origin, float radius, const glm::vec3& direction, float maxDistance,
                               RaycastHit& outHit, const GameObject* ignore, bool includeTriggers) const {
    if (!mInitialized || !mPhysicsSystem || radius <= 0.0f || maxDistance <= 0.0f) return false;
    float dirLen = glm::length(direction);
    if (dirLen <= 1e-6f) return false;
    glm::vec3 unitDir = direction / dirLen;

    JPH::RefConst<JPH::Shape> sphere = new JPH::SphereShape(radius);
    JPH::RMat44 startTransform = JPH::RMat44::sTranslation(ToJolt(origin));
    JPH::RShapeCast shapeCast = JPH::RShapeCast::sFromWorldTransform(sphere, JPH::Vec3::sReplicate(1.0f), startTransform, ToJolt(unitDir * maxDistance));

    JPH::ShapeCastSettings settings;
    settings.SetBackFaceMode(JPH::EBackFaceMode::IgnoreBackFaces);

    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    QueryBodyFilter bodyFilter(*this, ignore ? ignore->GetID() : 0, includeTriggers);
    mPhysicsSystem->GetNarrowPhaseQuery().CastShape(shapeCast, settings, JPH::RVec3::sZero(), collector, {}, {}, bodyFilter);

    if (!collector.HadHit()) return false;

    const JPH::ShapeCastResult& hit = collector.mHit;
    uint64_t hitObjId = GetBodyObjectID(hit.mBodyID2);
    bool sensor = IsBodySensor(hit.mBodyID2);
    if (hitObjId == 0) {
        JPH::BodyLockRead lock(mPhysicsSystem->GetBodyLockInterface(), hit.mBodyID2);
        if (lock.Succeeded()) {
            hitObjId = lock.GetBody().GetUserData();
            sensor = lock.GetBody().IsSensor();
        }
    }

    glm::vec3 axis = ToGlm(hit.mPenetrationAxis);
    float axisLen = glm::length(axis);
    glm::vec3 normal = axisLen > 1e-5f ? (-axis / axisLen) : -unitDir;

    outHit.objectId = hitObjId;
    outHit.point = ToGlm(hit.mContactPointOn2);
    outHit.normal = normal;
    outHit.fraction = hit.mFraction;
    outHit.distance = hit.mFraction * maxDistance;
    outHit.isTrigger = sensor;
    return outHit.GetObject() != nullptr;
}

std::vector<GameObject*> PhysicsSystem::OverlapSphere(const glm::vec3& center, float radius,
                                                      const GameObject* ignore, bool includeTriggers) const {
    std::vector<GameObject*> objects;
    if (!mInitialized || !mPhysicsSystem || radius <= 0.0f) return objects;

    JPH::RefConst<JPH::Shape> sphere = new JPH::SphereShape(radius);
    JPH::RMat44 transform = JPH::RMat44::sTranslation(ToJolt(center));
    JPH::CollideShapeSettings settings;

    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    QueryBodyFilter bodyFilter(*this, ignore ? ignore->GetID() : 0, includeTriggers);
    mPhysicsSystem->GetNarrowPhaseQuery().CollideShape(
        sphere, JPH::Vec3::sReplicate(1.0f), transform, settings, JPH::RVec3::sZero(), collector, {}, {}, bodyFilter);

    if (!collector.HadHit()) return objects;

    std::unordered_set<uint64_t> seen;
    for (const JPH::CollideShapeResult& hit : collector.mHits) {
        uint64_t objId = GetBodyObjectID(hit.mBodyID2);
        if (objId == 0) {
            JPH::BodyLockRead lock(mPhysicsSystem->GetBodyLockInterface(), hit.mBodyID2);
            if (lock.Succeeded()) objId = lock.GetBody().GetUserData();
        }
        if (objId == 0 || !seen.insert(objId).second) continue;
        if (GameObject* go = GameObjectRegistry::FindByID(objId)) {
            objects.push_back(go);
        }
    }
    return objects;
}

#pragma once

#include "Scene/Component.h"
#include "Simulation/JoltCommon.h"
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

struct MeshData;
#include <glm/glm.hpp>

class RigidBody : public Component {
public:
    enum class BodyType {
        Static,
        Kinematic,
        Dynamic
    };

    RigidBody(GameObject* owner);
    virtual ~RigidBody();

    virtual void Start() override;
    virtual void Update(float deltaTime) override;
    virtual void DrawInspector() override;
    std::string GetName() const override { return "RigidBody"; }

    // Getters for serialization
    BodyType GetType() const { return mType; }
    float GetMass() const { return mMass; }
    float GetFriction() const { return mFriction; }
    float GetRestitution() const { return mRestitution; }
    bool GetLockRotation() const { return mLockRotation; }

    void RecreateBody();
    // Off: out of the physics world (kept, its settings too); on: back in
    void SetBodyEnabled(bool enabled) { if (enabled) CreateBody(); else DestroyBody(); }

    // Properties
    void SetType(BodyType type);
    void SetMass(float mass);
    void SetFriction(float friction);
    void SetRestitution(float restitution);
    void SetLinearVelocity(const glm::vec3& velocity);
    glm::vec3 GetLinearVelocity() const;
    void SetPosition(const glm::vec3& position, bool activate = true);
    void SetLockRotation(bool lock);
    void AddForce(const glm::vec3& force);
    void AddImpulse(const glm::vec3& impulse);
    bool IsSensor() const { return mIsSensor; }
    bool IsInitialized() const { return mIsInitialized; }

    JPH::BodyID GetBodyID() const { return mBodyID; }

    // A shape built in advance (a worker thread: big terrain meshes take long to cook); the next
    // CreateBody uses it instead of building one from the colliders
    void SetPrebuiltShape(JPH::ShapeRefC shape) { mPrebuiltShape = shape; }
    // Static triangle mesh shape of a mesh (scaled); thread-safe
    static JPH::ShapeRefC BuildStaticMeshShape(const MeshData& md, const glm::vec3& scale);

private:
    void CreateBody();
    void DestroyBody();

    BodyType mType = BodyType::Dynamic;
    float mMass = 1.0f;
    float mFriction = 0.2f;
    float mRestitution = 0.0f;
    bool mLockRotation = false;

    JPH::BodyID mBodyID;
    JPH::ShapeRefC mPrebuiltShape;
    bool mIsInitialized = false;
    bool mIsSensor = false;
};

#include "RigidBody.h"
#include "GameObject.h"
#include "BoxCollider.h"
#include "CapsuleCollider.h"
#include "Simulation/PhysicsSystem.h"

#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include "Scene/MeshCollider.h"
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include "Editor/ScriptReference.h"

RigidBody::RigidBody(GameObject* owner) : Component(owner) {
}

RigidBody::~RigidBody() {
    DestroyBody();
}

void RigidBody::Start() {
    CreateBody();
}

void RigidBody::Update(float deltaTime) {
    if (!mIsInitialized || mType == BodyType::Static) return;

    JPH::Vec3 position;
    JPH::Quat rotation;
    PhysicsSystem::GetInstance().GetDrawnPose(mBodyID, position, rotation);

    glm::vec3 glmPos = ToGlm(position);
    
    glm::quat glmRot(rotation.GetW(), rotation.GetX(), rotation.GetY(), rotation.GetZ());
    glm::mat4 rotMat = glm::mat4_cast(glmRot);
    glm::mat4 modelMat = glm::translate(glm::mat4(1.0f), glmPos) * rotMat;
    modelMat = glm::scale(modelMat, gameObject->GetTransform().GetScale());
    
    gameObject->GetTransform().SetFromMatrix(modelMat);
}

JPH::ShapeRefC RigidBody::BuildStaticMeshShape(const MeshData& md, const glm::vec3& scale)
{
    int triCount = md.GetTriangleCount();
    if (triCount <= 0) return nullptr;
    JPH::TriangleList triangles;
    triangles.reserve(triCount);
    for (int i = 0; i < triCount; ++i) {
        glm::vec3 v0, v1, v2;
        md.GetTriangle(i, v0, v1, v2);
        v0 *= scale; v1 *= scale; v2 *= scale;
        triangles.push_back(JPH::Triangle(JPH::Float3(v0.x, v0.y, v0.z), JPH::Float3(v1.x, v1.y, v1.z), JPH::Float3(v2.x, v2.y, v2.z)));
    }
    JPH::MeshShapeSettings meshSettings(triangles);
    JPH::ShapeSettings::ShapeResult result = meshSettings.Create();
    return result.IsValid() ? result.Get() : nullptr;
}

void RigidBody::CreateBody() {
    if (mIsInitialized) return;

    auto physics = PhysicsSystem::GetInstance().GetJoltSystem();
    if (!physics) return;

    auto& bodyInterface = physics->GetBodyInterface();

    JPH::ShapeRefC shape;

    BoxCollider* box = gameObject->GetComponent<BoxCollider>();
    CapsuleCollider* capsule = gameObject->GetComponent<CapsuleCollider>();
    MeshCollider* mesh = gameObject->GetComponent<MeshCollider>();

    std::cout << "[Physics] CreateBody for: " << gameObject->GetName() << " (box: " << (box != nullptr) << ", capsule: " << (capsule != nullptr) << ", mesh: " << (mesh != nullptr) << ")" << std::endl;

    if (mPrebuiltShape) {
        shape = mPrebuiltShape;
    } else if (box) {
        glm::vec3 scale = gameObject->GetTransform().GetScale();
        glm::vec3 halfExtents = glm::max(glm::abs(box->size * scale) * 0.5f, glm::vec3(0.005f));
        shape = new JPH::BoxShape(ToJolt(halfExtents));
        if (glm::dot(box->offset, box->offset) > 1e-8f) {
            shape = new JPH::RotatedTranslatedShape(ToJolt(box->offset * scale), JPH::Quat::sIdentity(), shape);
        }
    } else if (capsule) {
        // Jolt capsule is along Y-axis, half height is the cylindrical part's half height
        glm::vec3 scale = gameObject->GetTransform().GetScale();
        float radius = std::max(0.01f, std::abs(capsule->radius * scale.x));
        float height = std::max(radius * 2.02f, std::abs(capsule->height * scale.y));
        float halfHeight = std::max(0.01f, (height * 0.5f) - radius);
        shape = new JPH::CapsuleShape(halfHeight, radius);
        if (glm::dot(capsule->offset, capsule->offset) > 1e-8f) {
            shape = new JPH::RotatedTranslatedShape(ToJolt(capsule->offset * scale), JPH::Quat::sIdentity(), shape);
        }
    } else if (mesh) {
        std::string prim = gameObject->GetPrimitiveType();
        glm::vec3 scale = gameObject->GetTransform().GetScale();

        if (prim == "Plane" && !gameObject->HasCustomMesh()) {
            // Plane primitive goes from -1 to 1 in X and Z.
            shape = new JPH::BoxShape(ToJolt(glm::vec3(1.0f * scale.x, 0.05f, 1.0f * scale.z)));
            std::cout << "[Physics] Created Plane BoxShape for " << gameObject->GetName() << std::endl;
        } else if (prim == "Cube" && !gameObject->HasCustomMesh()) {
            shape = new JPH::BoxShape(ToJolt(glm::vec3(0.5f * scale.x, 0.5f * scale.y, 0.5f * scale.z)));
            std::cout << "[Physics] Created Cube BoxShape for " << gameObject->GetName() << std::endl;
        } else if (prim == "Sphere" && !gameObject->HasCustomMesh()) {
            shape = new JPH::SphereShape(1.0f * scale.x);
            std::cout << "[Physics] Created Sphere SphereShape for " << gameObject->GetName() << " with radius " << (1.0f * scale.x) << std::endl;
        } else {
            // Custom mesh or procedural object: check CPU mesh data
            const MeshData& md = gameObject->GetCPUMeshData();
            int triCount = md.GetTriangleCount();
            std::cout << "[Physics] MeshCollider on " << gameObject->GetName() << " has triCount: " << triCount << std::endl;
            if (triCount > 0) {
                if (mType == BodyType::Dynamic || mType == BodyType::Kinematic) {
                    // ConvexHullShape for dynamic meshes to support motion and inertia calculations in Jolt
                    // Jolt takes at most 256 vertices on the final hull: of a bigger mesh, the outermost
                    // vertex in each of 128 directions, so tips and corners stay in
                    std::vector<JPH::Vec3> points;
                    const int vertexCount = md.GetVertexCount();
                    constexpr int kDirections = 128;
                    if (vertexCount <= kDirections) {
                        for (int i = 0; i < vertexCount; ++i) points.push_back(ToJolt(md.GetPosition(i) * scale));
                    } else {
                        std::vector<glm::vec3> vertices(vertexCount);
                        for (int i = 0; i < vertexCount; ++i) vertices[i] = md.GetPosition(i) * scale;
                        std::vector<int> picked;
                        for (int d = 0; d < kDirections; ++d) {
                            const float y = 1.0f - 2.0f * (d + 0.5f) / kDirections, r = std::sqrt(1.0f - y * y), a = 2.39996323f * d;
                            const glm::vec3 dir(r * std::cos(a), y, r * std::sin(a));
                            int best = 0;
                            float most = -FLT_MAX;
                            for (int i = 0; i < vertexCount; ++i)
                                if (const float along = glm::dot(vertices[i], dir); along > most) { most = along; best = i; }
                            if (std::find(picked.begin(), picked.end(), best) == picked.end()) picked.push_back(best);
                        }
                        for (int i : picked) points.push_back(ToJolt(vertices[i]));
                    }
                    JPH::ConvexHullShapeSettings settings(points.data(), (int)points.size());
                    JPH::ShapeSettings::ShapeResult result = settings.Create();
                    if (result.IsValid()) {
                        shape = result.Get();
                        std::cout << "[Physics] Created JPH::ConvexHullShape for dynamic custom mesh " << gameObject->GetName() << std::endl;
                    } else {
                        shape = new JPH::BoxShape(JPH::Vec3(0.5f, 0.5f, 0.5f));
                        std::cout << "[Physics] Failed to create ConvexHullShape fallback to BoxShape for " << gameObject->GetName() << std::endl;
                    }
                } else {
                    // MeshShape for static concave geometry (e.g. terrains)
                    shape = BuildStaticMeshShape(md, scale);
                    if (shape) {
                        std::cout << "[Physics] Created JPH::MeshShape for static custom mesh " << gameObject->GetName() << std::endl;
                    } else {
                        shape = new JPH::BoxShape(JPH::Vec3(0.5f, 0.5f, 0.5f));
                        std::cout << "[Physics] Failed to create MeshShape fallback to BoxShape for " << gameObject->GetName() << std::endl;
                    }
                }
            } else {
                shape = new JPH::BoxShape(JPH::Vec3(0.5f, 0.5f, 0.5f));
                std::cout << "[Physics] Empty MeshCollider fallback to BoxShape for " << gameObject->GetName() << std::endl;
            }
        }
    } else {
        // Fallback to a 1x1x1 box
        shape = new JPH::BoxShape(JPH::Vec3(0.5f, 0.5f, 0.5f));
        std::cout << "[Physics] No collider fallback to BoxShape for " << gameObject->GetName() << std::endl;
    }

    JPH::EMotionType motionType;
    JPH::ObjectLayer layer;

    switch (mType) {
        case BodyType::Static:
            motionType = JPH::EMotionType::Static;
            layer = Layers::NON_MOVING;
            break;
        case BodyType::Kinematic:
            motionType = JPH::EMotionType::Kinematic;
            layer = Layers::MOVING;
            break;
        case BodyType::Dynamic:
        default:
            motionType = JPH::EMotionType::Dynamic;
            layer = Layers::MOVING;
            break;
    }

    glm::vec3 pos = gameObject->GetTransform().GetPosition();
    // The same order as Transform::GetModelMatrix (Y, X, Z), or anything turned around two axes
    // collides somewhere else than where it is drawn
    glm::vec3 euler = glm::radians(gameObject->GetTransform().GetRotation());
    JPH::Quat rot = JPH::Quat::sRotation(JPH::Vec3::sAxisY(), euler.y) * JPH::Quat::sRotation(JPH::Vec3::sAxisX(), euler.x)
        * JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), euler.z);

    mIsSensor = (box && box->isTrigger) || (capsule && capsule->isTrigger);

    JPH::BodyCreationSettings bodySettings(shape, ToJolt(pos), rot, motionType, layer);
    bodySettings.mUserData = gameObject ? gameObject->GetID() : 0;
    bodySettings.mIsSensor = mIsSensor;
    bodySettings.mCollideKinematicVsNonDynamic = mIsSensor || (mType == BodyType::Kinematic);
    // A static MeshShape can never move (Jolt can't give it mass: allowing it to asserted "Invalid mass")
    bodySettings.mAllowDynamicOrKinematic = !(mType == BodyType::Static && shape->GetSubType() == JPH::EShapeSubType::Mesh);
    
    if (mType == BodyType::Dynamic) {
        bodySettings.mMassPropertiesOverride.mMass = mMass;
        bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        // Small fast things do not fall through thin ground, and nothing trips on the seams between triangles
        bodySettings.mMotionQuality = JPH::EMotionQuality::LinearCast;
        bodySettings.mEnhancedInternalEdgeRemoval = true;
        if (mLockRotation) {
            bodySettings.mAllowedDOFs = JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ;
        }
    }

    bodySettings.mFriction = mFriction;
    bodySettings.mRestitution = mRestitution;

    JPH::Body* body = bodyInterface.CreateBody(bodySettings);
    if (body) {
        mBodyID = body->GetID();
        PhysicsSystem::GetInstance().RegisterBody(mBodyID, bodySettings.mUserData, mIsSensor);
        bodyInterface.AddBody(mBodyID, (mType == BodyType::Static && !mIsSensor) ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
        mIsInitialized = true;
        std::cout << "[Physics] Successfully created Jolt body with ID " << mBodyID.GetIndex() << " for: " << gameObject->GetName() << " (motionType: " << (int)motionType << ", sensor: " << mIsSensor << ")" << std::endl;
    } else {
        std::cout << "[Physics] FAILED to create Jolt body for: " << gameObject->GetName() << std::endl;
    }
}

void RigidBody::DestroyBody() {
    if (!mIsInitialized) return;

    PhysicsSystem::GetInstance().UnregisterBody(mBodyID);
    auto physics = PhysicsSystem::GetInstance().GetJoltSystem();
    if (physics) {
        auto& bodyInterface = physics->GetBodyInterface();
        bodyInterface.RemoveBody(mBodyID);
        bodyInterface.DestroyBody(mBodyID);
    }
    mIsInitialized = false;
    mIsSensor = false;
}

void RigidBody::SetType(BodyType type) {
    if (mType == type) return;
    mType = type;
    if (mIsInitialized) {
        DestroyBody();
        CreateBody();
    }
}

void RigidBody::SetMass(float mass) {
    mMass = mass;
    if (mIsInitialized && mType == BodyType::Dynamic) {
        DestroyBody();
        CreateBody();
    }
}

void RigidBody::SetFriction(float friction) {
    mFriction = friction;
    if (mIsInitialized) {
        auto& bodyInterface = PhysicsSystem::GetInstance().GetBodyInterface();
        bodyInterface.SetFriction(mBodyID, friction);
    }
}

void RigidBody::SetRestitution(float restitution) {
    mRestitution = restitution;
    if (mIsInitialized) {
        auto& bodyInterface = PhysicsSystem::GetInstance().GetBodyInterface();
        bodyInterface.SetRestitution(mBodyID, restitution);
    }
}

void RigidBody::SetLinearVelocity(const glm::vec3& velocity) {
    if (mIsInitialized && mType != BodyType::Static) {
        auto& bodyInterface = PhysicsSystem::GetInstance().GetBodyInterface();
        bodyInterface.SetLinearVelocity(mBodyID, ToJolt(velocity));
    }
}

glm::vec3 RigidBody::GetLinearVelocity() const {
    if (mIsInitialized) {
        auto& bodyInterface = PhysicsSystem::GetInstance().GetBodyInterface();
        return ToGlm(bodyInterface.GetLinearVelocity(mBodyID));
    }
    return glm::vec3(0.0f);
}

void RigidBody::SetPosition(const glm::vec3& position, bool activate) {
    if (mIsInitialized) {
        auto& bodyInterface = PhysicsSystem::GetInstance().GetBodyInterface();
        bodyInterface.SetPosition(mBodyID, ToJolt(position), activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        PhysicsSystem::GetInstance().ForgetPreviousPose(mBodyID);
    }
    if (gameObject) {
        gameObject->GetTransform().SetPosition(position);
    }
}

void RigidBody::SetLockRotation(bool lock) {
    mLockRotation = lock;
    if (mIsInitialized && mType == BodyType::Dynamic) {
        DestroyBody();
        CreateBody();
    }
}

void RigidBody::AddForce(const glm::vec3& force) {
    if (mIsInitialized && mType == BodyType::Dynamic) {
        auto& bodyInterface = PhysicsSystem::GetInstance().GetBodyInterface();
        bodyInterface.AddForce(mBodyID, ToJolt(force));
    }
}

void RigidBody::AddImpulse(const glm::vec3& impulse) {
    if (mIsInitialized && mType == BodyType::Dynamic) {
        auto& bodyInterface = PhysicsSystem::GetInstance().GetBodyInterface();
        bodyInterface.AddImpulse(mBodyID, ToJolt(impulse));
    }
}

void RigidBody::DrawInspector() {
    bool headerOpen = ImGui::CollapsingHeader("RigidBody", ImGuiTreeNodeFlags_DefaultOpen);
    ScriptReference::ComponentDragSource(this);
    if (headerOpen) {
        int currentType = static_cast<int>(mType);
        const char* types[] = { "Static", "Kinematic", "Dynamic" };
        if (ImGui::Combo("Body Type", &currentType, types, IM_ARRAYSIZE(types))) {
            SetType(static_cast<BodyType>(currentType));
        }

        if (mType == BodyType::Dynamic) {
            float mass = mMass;
            if (ImGui::DragFloat("Mass", &mass, 0.1f, 0.01f, 1000.0f)) SetMass(mass);
            
            bool lockRot = mLockRotation;
            if (ImGui::Checkbox("Lock Rotation", &lockRot)) SetLockRotation(lockRot);
        }

        float friction = mFriction;
        if (ImGui::DragFloat("Friction", &friction, 0.05f, 0.0f, 1.0f)) SetFriction(friction);

        float restitution = mRestitution;
        if (ImGui::DragFloat("Restitution", &restitution, 0.05f, 0.0f, 1.0f)) SetRestitution(restitution);
    }
}

void RigidBody::RecreateBody() {
    DestroyBody();
    CreateBody();
}

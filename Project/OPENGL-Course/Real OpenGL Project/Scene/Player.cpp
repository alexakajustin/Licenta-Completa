#include "Scene/Player.h"
#include "Core/Camera.h"
#include "Core/Window.h"
#include "Scene/SceneManager.h"
#include "Scene/GameObject.h"
#include "Scene/RigidBody.h"
#include "Scene/CapsuleCollider.h"
#include "Simulation/PhysicsSystem.h"
#include <cstdio>

#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>

#include <GLFW/glfw3.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <imgui.h>
#include "Editor/ScriptReference.h"

namespace {
	// Feel and safety limits that no scene needs to touch
	constexpr float kLongestStep = 1.0f / 120.0f; // s
	constexpr int   kMaxSteps = 16;               // Per frame
	constexpr float kCoyoteTime = 0.12f, kJumpBufferTime = 0.12f;
	constexpr float kTerminalSpeed = 60.0f;
	constexpr float kSteepExtra = 22.0f;          // Degrees over maxSlopeAngle that can be climbed for a moment
	constexpr float kGroundPress = 0.4f;          // Pushed into the ground, so contact is not lost (m/s)

	float Tan(float degrees) { return std::tan(glm::radians(degrees)); }

	// Speed kept going up a grade: none lost up to 15 degrees, 60% left at the walkable limit, 35% on the steepest banks
	float UphillSpeed(float gradeDegrees, float maxSlope)
	{
		float walk = glm::smoothstep(15.0f, std::max(16.0f, maxSlope), gradeDegrees);
		float bank = glm::smoothstep(maxSlope, maxSlope + kSteepExtra, gradeDegrees);
		return glm::mix(glm::mix(1.0f, 0.6f, walk), 0.35f, bank);
	}

	glm::vec3 Towards(const glm::vec3& from, const glm::vec3& to, float maxChange)
	{
		glm::vec3 d = to - from;
		float len = glm::length(d);
		return len <= maxChange || len < 1e-6f ? to : from + d * (maxChange / len);
	}

	// Filters out the player's own companion RigidBody and trigger sensors during CharacterVirtual sweeps
	class CharacterMoveBodyFilter final : public JPH::BodyFilter {
	public:
		CharacterMoveBodyFilter(const PhysicsSystem& sys, JPH::BodyID selfBodyId, uint64_t selfObjId)
			: mSys(sys), mSelfBodyId(selfBodyId), mSelfObjId(selfObjId) {}

		virtual bool ShouldCollide(const JPH::BodyID& inBodyID) const override {
			if (!mSelfBodyId.IsInvalid() && inBodyID == mSelfBodyId) return false;
			if (mSelfObjId != 0 && mSys.GetBodyObjectID(inBodyID) == mSelfObjId) return false;
			if (mSys.IsBodySensor(inBodyID)) return false;
			return true;
		}

		virtual bool ShouldCollideLocked(const JPH::Body& inBody) const override {
			if (!mSelfBodyId.IsInvalid() && inBody.GetID() == mSelfBodyId) return false;
			if (mSelfObjId != 0 && inBody.GetUserData() == mSelfObjId) return false;
			if (inBody.IsSensor()) return false;
			return true;
		}

	private:
		const PhysicsSystem& mSys;
		JPH::BodyID mSelfBodyId;
		uint64_t mSelfObjId = 0;
	};

	// Forwards CharacterVirtual contacts into PhysicsSystem so OnCollisionEnter/Stay/Exit fire on scripts
	class PlayerCharacterContactListener final : public JPH::CharacterContactListener {
	public:
		explicit PlayerCharacterContactListener(GameObject* owner) : mOwner(owner) {}

		virtual bool OnContactValidate(const JPH::CharacterVirtual* /*inCharacter*/, const JPH::CharacterContact& inContact) override {
			if (inContact.mIsSensorB || PhysicsSystem::GetInstance().IsBodySensor(inContact.mBodyB)) {
				return false; // Sensors never block walking; companion kinematic RigidBody handles trigger overlaps
			}
			return true;
		}

		virtual void OnContactAdded(const JPH::CharacterVirtual* /*inCharacter*/, const JPH::CharacterContact& inContact, JPH::CharacterContactSettings& /*ioSettings*/) override {
			if (!mOwner || inContact.mBodyB.IsInvalid()) return;
			glm::vec3 pt((float)inContact.mPosition.GetX(), (float)inContact.mPosition.GetY(), (float)inContact.mPosition.GetZ());
			PhysicsSystem::GetInstance().ReportCharacterContact(mOwner->GetID(), inContact.mBodyB, pt, ToGlm(inContact.mContactNormal));
		}

		virtual void OnContactPersisted(const JPH::CharacterVirtual* /*inCharacter*/, const JPH::CharacterContact& inContact, JPH::CharacterContactSettings& /*ioSettings*/) override {
			if (!mOwner || inContact.mBodyB.IsInvalid()) return;
			glm::vec3 pt((float)inContact.mPosition.GetX(), (float)inContact.mPosition.GetY(), (float)inContact.mPosition.GetZ());
			PhysicsSystem::GetInstance().ReportCharacterContact(mOwner->GetID(), inContact.mBodyB, pt, ToGlm(inContact.mContactNormal));
		}

	private:
		GameObject* mOwner = nullptr;
	};
}

// What every query of one frame needs
struct Player::MoveContext {
	PhysicsSystem& system;
	JPH::PhysicsSystem* jolt;
	JPH::TempAllocator* temp;
	const JPH::BroadPhaseLayerFilter& broad;
	const JPH::ObjectLayerFilter& layers;
	const JPH::BodyFilter& bodies;
	RigidBody* body;
};

// =====================================================================
// Lifecycle
// =====================================================================

Player::Player(GameObject* owner)
	: Component(owner)
{
}

Player::~Player()
{
	DestroyCharacter();
}

void Player::DestroyCharacter()
{
	if (mCharacter && gameObject) {
		PhysicsSystem::GetInstance().FlushCharacterContacts(gameObject->GetID());
	}
	mCharacter = nullptr;
	mContactListener.reset();
	mPhysicsInitialized = false;
	mWasControllingMovement = false;
}

void Player::EnsurePhysicsInitialized()
{
	if (!gameObject) return;
	JPH::PhysicsSystem* jolt = PhysicsSystem::GetInstance().GetJoltSystem();
	if (!jolt) return;

	if (mPhysicsInitialized && mCharacter && !mNeedsRebuild) return;

	CapsuleCollider* cap = gameObject->GetComponent<CapsuleCollider>();
	if (!cap) {
		cap = gameObject->AddComponent<CapsuleCollider>();
		cap->radius = radius;
		cap->height = std::max(eyeHeight + 0.15f, radius * 2.2f);
		cap->offset = glm::vec3(0.0f, cap->height * 0.5f, 0.0f);
	}

	// Keep a companion RigidBody in the world so triggers, raycasts, and freecam scripts work seamlessly
	RigidBody* rb = gameObject->GetComponent<RigidBody>();
	if (!rb) {
		rb = gameObject->AddComponent<RigidBody>();
		rb->SetType(controlsMovement ? RigidBody::BodyType::Kinematic : RigidBody::BodyType::Dynamic);
		rb->SetLockRotation(true);
		rb->SetMass(80.0f);
	}
	glm::vec3 scale = gameObject->GetTransform().GetScale();
	float effRadius = std::max(0.05f, std::abs(cap->radius * scale.x));
	float effHeight = std::max(effRadius * 2.1f, std::abs(cap->height * scale.y));

	// Both stand on the feet
	auto capsule = [&](float height) -> JPH::RefConst<JPH::Shape> {
		float halfCyl = std::max(0.01f, height * 0.5f - effRadius);
		return new JPH::RotatedTranslatedShape(JPH::Vec3(0.0f, halfCyl + effRadius, 0.0f), JPH::Quat::sIdentity(),
			new JPH::CapsuleShape(halfCyl, effRadius));
	};
	mStandingShape = capsule(effHeight);
	mCrouchShape = capsule(std::max(effRadius * 2.1f, effHeight * std::clamp(crouchHeight, 0.2f, 1.0f)));
	mCapsuleRadius = effRadius;
	mCrouched = false;

	// The body others see (triggers, rays, things that fall on the player) is this same capsule,
	// whatever the collider's offset: at 0 it stood half in the ground
	rb->SetPrebuiltShape(mStandingShape);
	if (rb->IsInitialized()) rb->RecreateBody();
	else rb->Start();

	JPH::CharacterVirtualSettings settings;
	settings.mShape = mStandingShape;
	settings.mMaxSlopeAngle = JPH::DegreesToRadians(maxSlopeAngle);
	settings.mMaxStrength = 250.0f;
	settings.mMass = rb ? rb->GetMass() : 80.0f;
	settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
	settings.mCharacterPadding = 0.02f;
	settings.mPenetrationRecoverySpeed = 1.0f;
	settings.mPredictiveContactDistance = 0.1f;
	settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -effRadius); // Only contacts below sphere center count as floor support
	settings.mEnhancedInternalEdgeRemoval = true;

	glm::vec3 startPos = gameObject->GetTransform().GetPosition();
	mCharacter = new JPH::CharacterVirtual(&settings, ToJolt(startPos), JPH::Quat::sIdentity(), gameObject->GetID(), jolt);
	if (!mContactListener) {
		mContactListener = std::make_unique<PlayerCharacterContactListener>(gameObject);
	}
	mCharacter->SetListener(mContactListener.get());

	mLastCharacterPos = startPos;
	mPhysicsInitialized = true;
	mNeedsRebuild = false;
}

// =====================================================================
// Core Update
// =====================================================================

void Player::StepSimulation(float deltaTime, const glm::vec3& desiredHorizontalVel, bool wantsJump)
{
	if (!gameObject || deltaTime <= 0.0f) return;
	EnsurePhysicsInitialized();
	if (!mCharacter) return;

	auto& physSys = PhysicsSystem::GetInstance();
	JPH::PhysicsSystem* jolt = physSys.GetJoltSystem();
	JPH::TempAllocator* tempAlloc = physSys.GetTempAllocator();
	if (!jolt || !tempAlloc) return;

	const float dt = std::min(deltaTime, 0.1f);
	RigidBody* rb = gameObject->GetComponent<RigidBody>();

	// Taking over from a script, or put somewhere else by one (or by the gizmo)
	const glm::vec3 transformPos = gameObject->GetTransform().GetPosition();
	if (!mWasControllingMovement || glm::distance(transformPos, mLastCharacterPos) > 0.01f) {
		mCharacter->SetPosition(ToJolt(transformPos));
		if (!mWasControllingMovement) {
			verticalVelocity = 0.0f;
			mMove = glm::vec3(0.0f);
		}
		mWasControllingMovement = true;
		grounded = mClimbing = false;
	}

	// Keep companion RigidBody kinematic while CharacterVirtual drives movement so Jolt gravity never fights us
	if (rb && rb->GetType() != RigidBody::BodyType::Kinematic) {
		rb->SetType(RigidBody::BodyType::Kinematic);
	}

	CharacterMoveBodyFilter bodyFilter(physSys, rb ? rb->GetBodyID() : JPH::BodyID(), gameObject->GetID());
	auto bpFilter = jolt->GetDefaultBroadPhaseLayerFilter(Layers::MOVING);
	auto layerFilter = jolt->GetDefaultLayerFilter(Layers::MOVING);
	const MoveContext ctx{ physSys, jolt, tempAlloc, bpFilter, layerFilter, bodyFilter, rb };

	UpdateStance(ctx, dt);
	const glm::vec3 wish = glm::vec3(desiredHorizontalVel.x, 0.0f, desiredHorizontalVel.z) * (mCrouched ? crouchMultiplier : 1.0f);

	// A press counts for a moment: asked for just before landing, the jump happens on landing
	if (wantsJump && !mJumpHeld) mJumpBuffer = kJumpBufferTime;
	mJumpHeld = wantsJump;

	// Pieces short enough in time (the same jump at any frame rate) and in length (one long step
	// over uneven ground meets several surfaces at once, and gets caught between them)
	const float speed = std::max(glm::length(wish), glm::length(mMove)) * 1.4f + std::abs(verticalVelocity);
	const int steps = std::clamp((int)std::ceil(std::max(dt / kLongestStep, speed * dt / (mCapsuleRadius * 0.6f)) - 1e-3f), 1, kMaxSteps);
	const glm::vec3 before = ToGlm(mCharacter->GetPosition());
	for (int i = 0; i < steps; i++) MoveStep(ctx, dt / steps, wish);
	const glm::vec3 after = ToGlm(mCharacter->GetPosition());

	mRealVelocity = (after - before) / dt;
	ReportIfStuck(dt, glm::length(wish), glm::length(glm::vec2(after.x - before.x, after.z - before.z)));

	mLastCharacterPos = after;
	gameObject->GetTransform().SetPosition(after);
	if (rb && rb->IsInitialized()) {
		rb->SetLinearVelocity(glm::vec3(0.0f));
		if (after != before || ToGlm(jolt->GetBodyInterface().GetPosition(rb->GetBodyID())) != after)
			rb->SetPosition(after, true);
	}

	physSys.FlushCharacterContacts(gameObject->GetID());
}

void Player::MoveStep(const MoveContext& ctx, float h, const glm::vec3& wish)
{
	const JPH::Vec3 gravityVec(0.0f, -gravity, 0.0f);
	const float wishSpeed = glm::length(wish);
	const glm::vec3 wishDir = wishSpeed > 1e-3f ? wish / wishSpeed : glm::vec3(0.0f);
	const glm::vec3 start = ToGlm(mCharacter->GetPosition());

	mCharacter->UpdateGroundVelocity();
	const glm::vec3 groundVel = grounded ? ToGlm(mCharacter->GetGroundVelocity()) : glm::vec3(0.0f);

	// A bank too steep to stand on, right in front, that can be climbed for a moment
	const float standCos = std::cos(glm::radians(maxSlopeAngle));
	const float bankCos = std::cos(glm::radians(std::min(maxSlopeAngle + kSteepExtra, 85.0f)));
	auto bankAhead = [&]() {
		if (wishSpeed <= 1e-3f || steepClimbHeight <= 0.0f) return false;
		for (const JPH::CharacterContact& c : mCharacter->GetActiveContacts()) {
			const glm::vec3 n = ToGlm(c.mSurfaceNormal);
			if (!c.mIsSensorB && n.y < standCos && n.y > bankCos && n.x * wishDir.x + n.z * wishDir.z < -0.05f) return true;
		}
		return false;
	};
	mClimbing = !mRising && bankAhead() && FindFooting(ctx, start, wishDir);
	auto applySlopeLimit = [&]() {
		mCharacter->SetMaxSlopeAngle(glm::radians(mClimbing ? std::min(maxSlopeAngle + kSteepExtra, 85.0f) : maxSlopeAngle));
	};
	applySlopeLimit();

	// The surface under the feet: of all the ones touched, the one that rises most along the way
	glm::vec3 footing(0.0f, 1.0f, 0.0f);
	const glm::vec3 heading = glm::length(mMove) > 1e-3f ? glm::normalize(mMove) : wishDir;
	if (grounded) {
		const float limitCos = mClimbing ? bankCos : standCos;
		float rise = -1e9f;
		for (const JPH::CharacterContact& c : mCharacter->GetActiveContacts()) {
			const glm::vec3 n = ToGlm(c.mSurfaceNormal);
			if (!c.mHadCollision || c.mWasDiscarded || n.y < limitCos) continue;
			const float r = -(n.x * heading.x + n.z * heading.z) / n.y;
			if (r > rise) { rise = r; footing = n; }
		}
	}

	// Horizontal speed: quickly to what is asked for on the ground, keeping its momentum in the air
	{
		const float grade = grounded ? glm::degrees(std::atan(-(footing.x * wishDir.x + footing.z * wishDir.z) / footing.y)) : 0.0f;
		const glm::vec3 target = wish * UphillSpeed(grade, maxSlopeAngle);
		const float reference = std::max({ wishSpeed, moveSpeed, 0.5f });
		if (grounded) mMove = Towards(mMove, target, reference * h / std::max(wishSpeed > 1e-3f ? accelerationTime : brakingTime, 1e-3f));
		else if (wishSpeed > 1e-3f) mMove = Towards(mMove, target, reference * airControl * h / std::max(accelerationTime, 1e-3f));
	}

	// Jump: on the ground, or a moment after leaving it
	mCoyoteTimer = grounded ? kCoyoteTime : std::max(0.0f, mCoyoteTimer - h);
	bool jumped = false;
	if (mJumpBuffer > 0.0f && mCoyoteTimer > 0.0f) {
		// The speed gained from the ground itself (running uphill, a lift) goes into the jump
		const float rising = grounded ? -(footing.x * mMove.x + footing.z * mMove.z) / footing.y : 0.0f;
		verticalVelocity = jumpForce + std::clamp(rising, 0.0f, jumpForce) + std::max(0.0f, groundVel.y);
		mMove += glm::vec3(groundVel.x, 0.0f, groundVel.z);
		mCoyoteTimer = mJumpBuffer = 0.0f;
		mRising = jumped = true;
		grounded = mClimbing = false;
		applySlopeLimit();
	}
	mJumpBuffer = std::max(0.0f, mJumpBuffer - h);

	const bool onGround = grounded;
	glm::vec3 velocity;
	if (onGround) {
		verticalVelocity = 0.0f;
		velocity = groundVel;
		// Along the surface. Standing still nothing pushes, so nobody creeps down a slope
		if (glm::length(mMove) > 1e-3f)
			velocity += mMove + glm::vec3(0.0f, -(footing.x * mMove.x + footing.z * mMove.z) / footing.y, 0.0f) - footing * kGroundPress;
	} else {
		// Average of the speeds at the two ends: the height of a jump does not depend on the step
		const float previous = verticalVelocity;
		verticalVelocity = std::max(-kTerminalSpeed, verticalVelocity - gravity * h);
		velocity = mMove + glm::vec3(0.0f, 0.5f * (previous + verticalVelocity), 0.0f);
		velocity = ToGlm(mCharacter->CancelVelocityTowardsSteepSlopes(ToJolt(velocity)));
	}

	using Ground = JPH::CharacterBase::EGroundState;
	auto supported = [&]() { return mCharacter->GetGroundState() == Ground::OnGround; };
	auto position = [&]() { return ToGlm(mCharacter->GetPosition()); };
	const float wantedStep = glm::length(mMove) * h;
	// How far along the way (what the ground carries us does not count)
	auto advanced = [&]() { return glm::dot(position() - start - groundVel * h, heading); };

	mCharacter->SetLinearVelocity(ToJolt(velocity));
	mCharacter->StartTrackingContactChanges();
	mCharacter->Update(h, gravityVec, ctx.broad, ctx.layers, ctx.bodies, {}, *ctx.temp);

	// Ran into a bank within this step: climb it now, not after a hiccup
	if (onGround && !mClimbing && wantedStep > 1e-5f && advanced() < wantedStep * 0.7f && bankAhead() && FindFooting(ctx, start, wishDir)) {
		mClimbing = true;
		applySlopeLimit();
		mCharacter->SetPosition(ToJolt(start));
		mCharacter->Update(h, gravityVec, ctx.broad, ctx.layers, ctx.bodies, {}, *ctx.temp);
	}

	float snapped = 0.0f; // Moved up or down at once
	if (onGround) {
		// Over an edge or a crest: down to the ground if it is close, off into the air if not
		if (!mCharacter->IsSupported()) {
			const glm::vec3 at = position();
			const float reach = stepHeight + wantedStep * Tan(std::min(maxSlopeAngle + kSteepExtra, 75.0f));
			if (reach > 0.0f && mCharacter->StickToFloor(JPH::Vec3(0.0f, -reach, 0.0f), ctx.broad, ctx.layers, ctx.bodies, {}, *ctx.temp)) {
				if (supported()) snapped = position().y - at.y;
				else mCharacter->SetPosition(ToJolt(at));
			}
		}
		// Against something steep: step onto it
		const float missing = wantedStep - std::max(0.0f, advanced());
		if (stepHeight > 0.0f && missing > 1e-4f && mCharacter->CanWalkStairs(ToJolt(mMove))) {
			const float y = position().y;
			if (mCharacter->WalkStairs(h, JPH::Vec3(0.0f, stepHeight, 0.0f), ToJolt(heading * std::max(0.02f, missing)),
				ToJolt(heading * std::max(0.15f, mCapsuleRadius * 0.6f)), JPH::Vec3::sZero(), ctx.broad, ctx.layers, ctx.bodies, {}, *ctx.temp))
				snapped += position().y - y;
		}
	}
	mCharacter->FinishTrackingContactChanges();

	const glm::vec3 end = position();
	const glm::vec3 moved = end - start;

	// Pushed against something for longer than a bump, the speed is gone
	if (wantedStep > 1e-5f && advanced() < wantedStep * 0.95f) {
		glm::vec3 real = glm::vec3(moved.x, 0.0f, moved.z) / h - glm::vec3(groundVel.x, 0.0f, groundVel.z);
		if (glm::length(real) > glm::length(mMove)) real = glm::normalize(real) * glm::length(mMove);
		mMove = glm::mix(mMove, real, 1.0f - std::exp(-20.0f * h));
	}

	// Ceiling: the way up is blocked
	if (verticalVelocity > 0.0f && moved.y < verticalVelocity * h * 0.25f && !jumped) verticalVelocity = 0.0f;
	if (verticalVelocity <= 0.0f) mRising = false;

	grounded = supported() && !mRising;
	sliding = !grounded && mCharacter->GetGroundState() == Ground::OnSteepGround;
	groundNormal = grounded || sliding ? ToGlm(mCharacter->GetGroundNormal()) : glm::vec3(0.0f, 1.0f, 0.0f);
	if (sliding) verticalVelocity = std::max(verticalVelocity, std::min(moved.y / h, 0.0f) - 1.0f); // Held up by the slope
	if (grounded && !onGround) {
		const glm::vec3 g = ToGlm(mCharacter->GetGroundVelocity());
		mMove -= glm::vec3(g.x, 0.0f, g.z);
	} else if (!grounded && onGround && !jumped) {
		mMove += glm::vec3(groundVel.x, 0.0f, groundVel.z);
	}

	UpdateEye(h, snapped, (moved.y - snapped) / h, onGround);
	if (grounded) verticalVelocity = 0.0f;
}

// Whether ground that can be stood on is near in a direction, no higher than a bank may be
bool Player::FindFooting(const MoveContext& ctx, const glm::vec3& feet, const glm::vec3& dir) const
{
	const float standCos = std::cos(glm::radians(maxSlopeAngle));
	const float reach = steepClimbHeight / Tan(std::clamp(maxSlopeAngle, 10.0f, 80.0f)) + mCapsuleRadius;
	const int probes = std::clamp((int)std::ceil(reach / 0.25f), 3, 12);
	const float top = steepClimbHeight + 0.05f;
	for (int i = 1; i <= probes; i++) {
		const glm::vec3 from = feet + dir * (mCapsuleRadius + reach * (float)i / probes) + glm::vec3(0.0f, top, 0.0f);
		const JPH::RRayCast ray(ToJolt(from), JPH::Vec3(0.0f, -(top + stepHeight + 1.0f), 0.0f));
		JPH::RayCastResult hit;
		if (!ctx.jolt->GetNarrowPhaseQuery().CastRay(ray, hit, ctx.broad, ctx.layers, ctx.bodies))
			return false; // Higher than that (or a hole)
		JPH::BodyLockRead lock(ctx.jolt->GetBodyLockInterface(), hit.mBodyID);
		if (lock.Succeeded() && lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, ray.GetPointOnRay(hit.mFraction)).GetY() >= standCos)
			return true;
	}
	return false;
}

void Player::UpdateStance(const MoveContext& ctx, float dt)
{
	if (const bool wants = mWantsCrouch || mCrouchKey; wants != mCrouched) {
		const JPH::Shape* shape = wants ? mCrouchShape.GetPtr() : mStandingShape.GetPtr();
		// Standing up under something waits until there is room
		if (mCharacter->SetShape(shape, 0.03f, ctx.broad, ctx.layers, ctx.bodies, {}, *ctx.temp)) {
			mCrouched = wants;
			if (ctx.body && ctx.body->IsInitialized())
				ctx.jolt->GetBodyInterface().SetShape(ctx.body->GetBodyID(), shape, false, JPH::EActivation::Activate);
		}
	}
	const float target = mCrouched ? std::clamp(crouchHeight, 0.2f, 1.0f) : 1.0f;
	mStance = glm::mix(target, mStance, std::exp(-14.0f * dt));
}

// The camera hangs on a critically damped spring and keeps its own vertical speed for an instant:
// a step, a crease in the ground or a landing moves it smoothly instead of at once
void Player::UpdateEye(float h, float snapped, float climbSpeed, bool onGround)
{
	const float size = eyeHeight / 1.7f;
	if (grounded) {
		const float now = onGround ? climbSpeed : 0.0f; // Just landed: from falling to nothing
		mEyeSpring -= snapped;
		mEyeSpringVel -= now - mSurfaceVel;
		mSurfaceVel = now;
	} else {
		mSurfaceVel = verticalVelocity;
	}
	const float w = 16.0f;
	mEyeSpringVel += (-w * w * mEyeSpring - 2.0f * w * mEyeSpringVel) * h;
	mEyeSpring += mEyeSpringVel * h;
	const float most = 0.3f * size;
	if (std::abs(mEyeSpring) > most) {
		mEyeSpring = std::clamp(mEyeSpring, -most, most);
		if (mEyeSpring * mEyeSpringVel > 0.0f) mEyeSpringVel = 0.0f;
	}

	const float speed = glm::length(mMove);
	const float stepsPerSecond = std::min(speed / (0.8f * std::max(size, 0.1f)), 2.8f);
	mBobPhase = std::fmod(mBobPhase + glm::pi<float>() * stepsPerSecond * h, glm::two_pi<float>());
	mBobAmount = glm::mix(grounded ? std::min(1.0f, speed / std::max(moveSpeed, 0.1f)) : 0.0f, mBobAmount, std::exp(-8.0f * h));
}

glm::vec3 Player::GetEyeOffset() const
{
	const float amplitude = headBob * mBobAmount * 0.04f * eyeHeight / 1.7f;
	const glm::vec3 right(-std::sin(glm::radians(yaw)), 0.0f, std::cos(glm::radians(yaw)));
	return glm::vec3(0.0f, eyeHeight * mStance + mEyeSpring * cameraSmoothing + std::sin(2.0f * mBobPhase) * amplitude, 0.0f)
		+ right * (std::cos(mBobPhase) * amplitude * 0.6f);
}

// Pushing a direction yet barely moving, with no wall to blame: logged once per time it happens,
// with what holds the character, so it can be found again
void Player::ReportIfStuck(float dt, float wanted, float moved)
{
	if (wanted <= 0.5f || moved >= wanted * dt * 0.1f) { mStuckTime = 0.0f; mStuckReported = false; return; }
	mStuckTime += dt;
	if (mStuckTime < 0.3f || mStuckReported) return;
	mStuckReported = true;
	for (const JPH::CharacterContact& c : mCharacter->GetActiveContacts())
		if (c.mHadCollision && std::abs(c.mSurfaceNormal.GetY()) < 0.25f) return;
	const char* states[] = { "OnGround", "OnSteepGround", "NotSupported", "InAir" };
	const glm::vec3 p = ToGlm(mCharacter->GetPosition());
	printf("[Player] STUCK at (%.2f, %.2f, %.2f): %s, vertical velocity %.2f\n", p.x, p.y, p.z,
		states[std::clamp((int)mCharacter->GetGroundState(), 0, 3)], verticalVelocity);
	for (const JPH::CharacterContact& c : mCharacter->GetActiveContacts()) {
		const JPH::Vec3 n = c.mSurfaceNormal;
		printf("[Player]   contact with object %llu, surface (%.3f, %.3f, %.3f) = %.1f deg, distance %.3f, collided %d\n",
			(unsigned long long)c.mUserData, n.GetX(), n.GetY(), n.GetZ(),
			glm::degrees(std::acos(std::clamp(n.GetY(), -1.0f, 1.0f))), c.mDistance, (int)c.mHadCollision);
	}
}

void Player::CopySettings(const Player& o)
{
	moveSpeed = o.moveSpeed; turnSpeed = o.turnSpeed; eyeHeight = o.eyeHeight; radius = o.radius;
	jumpForce = o.jumpForce; gravity = o.gravity; stepHeight = o.stepHeight; maxSlopeAngle = o.maxSlopeAngle;
	steepClimbHeight = o.steepClimbHeight; sprintMultiplier = o.sprintMultiplier;
	crouchMultiplier = o.crouchMultiplier; crouchHeight = o.crouchHeight;
	accelerationTime = o.accelerationTime; brakingTime = o.brakingTime; airControl = o.airControl;
	cameraSmoothing = o.cameraSmoothing; headBob = o.headBob;
	mNeedsRebuild = true;
}

void Player::Update(float deltaTime, Window& window, SceneManager& /*scene*/, Camera& camera)
{
	EnsurePhysicsInitialized();
	if (!gameObject) return;

	sprinting = false;
	glm::vec3 desiredHoriz(0.0f);
	bool wantsJump = false;
	mCrouchKey = false;

	// Only process input if cursor is locked (gameplay active)
	if (!window.isCursorEnabled())
	{
		ProcessMouseLook(window.getXChange(), window.getYChange());
		if (controlsMovement)
		{
			bool* keys = window.getKeys();
			desiredHoriz = ProcessKeyboard(keys);
			wantsJump = keys[GLFW_KEY_SPACE];
			mCrouchKey = keys[GLFW_KEY_LEFT_CONTROL] || keys[GLFW_KEY_C];
		}
	}

	if (controlsMovement)
	{
		StepSimulation(deltaTime, desiredHoriz, wantsJump);
	}
	else
	{
		// External script (e.g. freecam.lua, vehicle) drives the RigidBody directly
		mWasControllingMovement = false;
		grounded = sliding = sprinting = false;
		mStance = 1.0f;
		mEyeSpring = mEyeSpringVel = mSurfaceVel = mBobAmount = 0.0f;
		mMove = mRealVelocity = glm::vec3(0.0f);
	}

	camera.setCameraPosition(gameObject->GetTransform().GetPosition() + GetEyeOffset());
	camera.setYaw(yaw);
	camera.setPitch(pitch);
	camera.update();
}

// =====================================================================
// State Reset
// =====================================================================

void Player::ResetPlayState(float initialYaw, float initialPitch)
{
	yaw = initialYaw;
	pitch = initialPitch;
	verticalVelocity = 0.0f;
	mCoyoteTimer = mJumpBuffer = 0.0f;
	mJumpHeld = mRising = false;
	grounded = sliding = sprinting = false;
	mClimbing = mWantsCrouch = mCrouchKey = false;
	mMove = mRealVelocity = glm::vec3(0.0f);
	mStance = 1.0f;
	mEyeSpring = mEyeSpringVel = mSurfaceVel = 0.0f;
	mBobPhase = mBobAmount = 0.0f;
	groundNormal = glm::vec3(0.0f, 1.0f, 0.0f);
	mWasControllingMovement = false;
	if (mCharacter && gameObject) {
		glm::vec3 pos = gameObject->GetTransform().GetPosition();
		mCharacter->SetPosition(ToJolt(pos));
		mCharacter->SetLinearVelocity(JPH::Vec3::sZero());
		mLastCharacterPos = pos;
	}
}

// =====================================================================
// Input Processing
// =====================================================================

glm::vec3 Player::ProcessKeyboard(bool* keys)
{
	glm::vec3 flatFront = GetFlatFront();
	glm::vec3 flatRight = glm::normalize(glm::cross(flatFront, glm::vec3(0.0f, 1.0f, 0.0f)));

	glm::vec3 delta(0.0f);
	if (keys[GLFW_KEY_W]) delta += flatFront;
	if (keys[GLFW_KEY_S]) delta -= flatFront;
	if (keys[GLFW_KEY_D]) delta += flatRight;
	if (keys[GLFW_KEY_A]) delta -= flatRight;

	const bool moving = glm::length(delta) > 0.001f;
	sprinting = moving && keys[GLFW_KEY_LEFT_SHIFT] && !mCrouched;
	return moving ? glm::normalize(delta) * moveSpeed * (sprinting ? sprintMultiplier : 1.0f) : glm::vec3(0.0f);
}

void Player::ProcessMouseLook(float xChange, float yChange)
{
	yaw   += xChange * turnSpeed;
	pitch += yChange * turnSpeed;

	if (pitch > 89.0f)  pitch = 89.0f;
	if (pitch < -89.0f) pitch = -89.0f;
}

// =====================================================================
// Direction Helpers
// =====================================================================

glm::vec3 Player::GetFlatFront() const
{
	glm::vec3 dir;
	dir.x = cos(glm::radians(yaw));
	dir.y = 0.0f;
	dir.z = sin(glm::radians(yaw));
	return glm::normalize(dir);
}

glm::vec3 Player::GetLookDirection() const
{
	glm::vec3 dir;
	dir.x = cos(glm::radians(yaw)) * cos(glm::radians(pitch));
	dir.y = sin(glm::radians(pitch));
	dir.z = sin(glm::radians(yaw)) * cos(glm::radians(pitch));
	return glm::normalize(dir);
}

void Player::DrawInspector()
{
	bool headerOpen = ImGui::CollapsingHeader("Player", ImGuiTreeNodeFlags_DefaultOpen);
	ScriptReference::ComponentDragSource(this);
	if (headerOpen)
	{
		ImGui::SeparatorText("Movement");
		ImGui::DragFloat("Move Speed", &moveSpeed, 0.1f, 0.0f, 100.0f, "%.1f m/s");
		ImGui::DragFloat("Sprint", &sprintMultiplier, 0.05f, 1.0f, 10.0f, "x %.2f");
		ImGui::DragFloat("Acceleration Time", &accelerationTime, 0.005f, 0.0f, 2.0f, "%.3f s");
		ImGui::SetItemTooltip("From standing still to the move speed");
		ImGui::DragFloat("Braking Time", &brakingTime, 0.005f, 0.0f, 2.0f, "%.3f s");
		ImGui::DragFloat("Step Height", &stepHeight, 0.02f, 0.0f, 2.0f, "%.2f m");
		ImGui::DragFloat("Max Slope Angle", &maxSlopeAngle, 0.5f, 5.0f, 85.0f, "%.1f deg");
		ImGui::DragFloat("Steep Climb Height", &steepClimbHeight, 0.05f, 0.0f, 20.0f, "%.2f m");
		ImGui::SetItemTooltip("Banks steeper than the max slope are still climbed when the ground above them\nis within this height; taller ones are slid along or down");

		ImGui::SeparatorText("Jump");
		ImGui::DragFloat("Jump Force", &jumpForce, 0.1f, 0.0f, 50.0f, "%.1f m/s");
		ImGui::DragFloat("Gravity", &gravity, 0.1f, 0.0f, 100.0f, "%.1f m/s2");
		ImGui::SliderFloat("Air Control", &airControl, 0.0f, 1.0f);

		ImGui::SeparatorText("Body");
		if (ImGui::DragFloat("Eye Height", &eyeHeight, 0.05f, 0.2f, 10.0f, "%.2f m")) mNeedsRebuild = true;
		if (ImGui::DragFloat("Radius", &radius, 0.05f, 0.1f, 5.0f, "%.2f m")) mNeedsRebuild = true;
		if (ImGui::SliderFloat("Crouch Height", &crouchHeight, 0.2f, 1.0f, "x %.2f")) mNeedsRebuild = true;
		ImGui::SliderFloat("Crouch Speed", &crouchMultiplier, 0.05f, 1.0f, "x %.2f");

		ImGui::SeparatorText("Camera");
		ImGui::DragFloat("Turn Speed", &turnSpeed, 0.01f, 0.0f, 1000.0f);
		ImGui::SliderFloat("Smoothing", &cameraSmoothing, 0.0f, 1.0f);
		ImGui::SetItemTooltip("How much of the steps, bumps and landings the camera soaks up");
		ImGui::SliderFloat("Head Bob", &headBob, 0.0f, 1.0f);

		ImGui::Text("State:");
		ImGui::Text("%s%s%s", grounded ? (mClimbing ? "Climbing a bank" : "On the ground") : sliding ? "Sliding" : "In the air",
			mCrouched ? ", crouched" : "", sprinting ? ", sprinting" : "");
		ImGui::Text("Speed: %.1f m/s (vertical %.1f)", glm::length(glm::vec2(mRealVelocity.x, mRealVelocity.z)), mRealVelocity.y);
	}
}

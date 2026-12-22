#pragma once

#include "Scene/Component.h"
#include "Simulation/JoltCommon.h"
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <glm/glm.hpp>
#include <memory>

class Camera;
class Window;
class SceneManager;

/**
 * @class Player
 * @brief First-person player controller backed by Jolt CharacterVirtual that drives a Camera during Play Mode.
 *
 * A frame is moved in pieces no longer than about half the capsule's radius, so what happens does not
 * depend on the frame rate or on how fast the player runs. On the ground the player moves along the
 * surface; steps up to stepHeight are stepped on; banks steeper than maxSlopeAngle are climbed when
 * there is footing within steepClimbHeight, and are slid along or down otherwise. The camera follows
 * through a small spring, so steps, bumps and landings do not shake it.
 */
class Player : public Component
{
public:
	Player(GameObject* owner);
	~Player() override;

	// ===== Core Update (called every frame during Play Mode) =====

	void Update(float deltaTime, Window& window, SceneManager& scene, Camera& camera);

	// Moves the character for 'deltaTime' towards a horizontal velocity (m/s); wantsJump: the jump key is held
	void StepSimulation(float deltaTime, const glm::vec3& desiredHorizontalVel, bool wantsJump);

	// Releases the runtime CharacterVirtual instance (called on StopPlayMode / destructor).
	void DestroyCharacter();

	// ===== Configuration =====

	float GetMoveSpeed()     const { return moveSpeed; }
	float GetTurnSpeed()     const { return turnSpeed; }
	float GetEyeHeight()     const { return eyeHeight; }
	float GetRadius()        const { return radius; }
	float GetJumpForce()     const { return jumpForce; }
	float GetGravity()       const { return gravity; }
	float GetStepHeight()    const { return stepHeight; }
	float GetMaxSlopeAngle() const { return maxSlopeAngle; }

	void SetMoveSpeed(float v)     { moveSpeed = v; }
	void SetTurnSpeed(float v)     { turnSpeed = v; }
	void SetEyeHeight(float v)     { eyeHeight = v; mNeedsRebuild = true; }
	void SetRadius(float v)        { radius = v; mNeedsRebuild = true; }
	void SetJumpForce(float v)     { jumpForce = v; }
	void SetGravity(float v)       { gravity = v; }
	void SetStepHeight(float v)    { stepHeight = v; }
	void SetMaxSlopeAngle(float v) { maxSlopeAngle = v; }

	float GetSprintMultiplier() const { return sprintMultiplier; }
	float GetCrouchMultiplier() const { return crouchMultiplier; }
	float GetCrouchHeight()     const { return crouchHeight; }
	float GetAccelerationTime() const { return accelerationTime; }
	float GetBrakingTime()      const { return brakingTime; }
	float GetAirControl()       const { return airControl; }
	float GetSteepClimbHeight() const { return steepClimbHeight; }
	float GetCameraSmoothing()  const { return cameraSmoothing; }
	float GetHeadBob()          const { return headBob; }

	void SetSprintMultiplier(float v) { sprintMultiplier = v; }
	void SetCrouchMultiplier(float v) { crouchMultiplier = v; }
	void SetCrouchHeight(float v)     { crouchHeight = v; mNeedsRebuild = true; }
	void SetAccelerationTime(float v) { accelerationTime = v; }
	void SetBrakingTime(float v)      { brakingTime = v; }
	void SetAirControl(float v)       { airControl = v; }
	void SetSteepClimbHeight(float v) { steepClimbHeight = v; }
	void SetCameraSmoothing(float v)  { cameraSmoothing = v; }
	void SetHeadBob(float v)          { headBob = v; }

	// Every setting of 'other' (duplicating an object)
	void CopySettings(const Player& other);

	// False: the player only looks around and carries the camera; something else (a script: fly,
	// vehicle, cutscene) moves its body
	bool GetControlsMovement() const { return controlsMovement; }
	void SetControlsMovement(bool v) { controlsMovement = v; }

	// ===== State Queries =====

	bool IsGrounded() const { return grounded; }
	float GetYaw()    const { return yaw; }
	float GetPitch()  const { return pitch; }
	float GetVerticalVelocity() const { return verticalVelocity; }
	glm::vec3 GetGroundNormal() const { return groundNormal; }
	glm::vec3 GetForward() const { return GetLookDirection(); } // Where the player looks (with pitch)
	glm::vec3 GetVelocity() const { return mRealVelocity; }     // What the player really moved at (m/s)
	bool IsSliding()   const { return sliding; }                // On ground too steep to stand on
	bool IsSprinting() const { return sprinting; }
	bool IsCrouching() const { return mCrouched; }
	// Crouched until told otherwise (the keys crouch too); standing up waits for headroom
	void SetCrouching(bool v) { mWantsCrouch = v; }
	// The camera from the feet, now: crouch, camera spring and head bob included
	glm::vec3 GetEyeOffset() const;

	/// Reset runtime state (called when entering Play Mode)
	void ResetPlayState(float initialYaw = -90.0f, float initialPitch = 0.0f);

	std::string GetName() const override { return "Player"; }
	void DrawInspector() override;

private:
	struct MoveContext;
	void EnsurePhysicsInitialized();
	void MoveStep(const MoveContext& ctx, float h, const glm::vec3& wish);
	void UpdateStance(const MoveContext& ctx, float dt);
	void UpdateEye(float h, float snapped, float climbSpeed, bool onGround);
	bool FindFooting(const MoveContext& ctx, const glm::vec3& feet, const glm::vec3& dir) const;
	void ReportIfStuck(float dt, float wanted, float moved);

	// ===== Movement Parameters =====
	float moveSpeed     = 5.0f;
	float turnSpeed     = 0.15f;
	float eyeHeight     = 1.7f;    // Camera offset above the player's feet position
	float radius        = 0.3f;    // Player horizontal collision radius
	float jumpForce     = 6.0f;
	float gravity       = 15.0f;
	float stepHeight    = 0.4f;    // Max stair step height (m)
	float maxSlopeAngle = 50.0f;   // Max walkable slope angle (degrees)
	float steepClimbHeight = 1.5f; // Banks steeper than that are climbed up to this height (m)
	float sprintMultiplier = 2.5f;
	float crouchMultiplier = 0.5f;
	float crouchHeight  = 0.6f;    // Of the standing height
	float accelerationTime = 0.1f; // From standing to moveSpeed (s)
	float brakingTime   = 0.08f;   // From moveSpeed to standing (s)
	float airControl    = 0.35f;   // Of the acceleration on the ground
	float cameraSmoothing = 1.0f;  // Steps, bumps and landings soaked up by the camera (0: rigid)
	float headBob       = 0.3f;    // 0: none
	bool  controlsMovement = true;

	// ===== Runtime State (not serialized) =====
	float yaw   = -90.0f;
	float pitch = 0.0f;
	float verticalVelocity = 0.0f;
	float mCoyoteTimer = 0.0f;   // Time left to still jump after leaving the ground
	float mJumpBuffer = 0.0f;    // Time a jump asked for too early is still remembered
	bool  mJumpHeld = false;
	bool  mRising = false;       // In a jump, still going up
	bool  grounded = false;
	bool  sliding = false;
	bool  sprinting = false;
	bool  mClimbing = false;     // On a steep bank with footing in reach
	glm::vec3 mMove{ 0.0f };     // Horizontal velocity over the ground (over the world in the air)
	glm::vec3 mRealVelocity{ 0.0f };
	bool  mWantsCrouch = false, mCrouchKey = false; // Asked for by a script, by the keyboard
	bool  mCrouched = false;
	float mStance = 1.0f;        // Eye height now, of the standing one
	float mEyeSpring = 0.0f, mEyeSpringVel = 0.0f, mSurfaceVel = 0.0f;
	float mBobPhase = 0.0f, mBobAmount = 0.0f;
	float mCapsuleRadius = 0.3f;
	glm::vec3 groundNormal{ 0.0f, 1.0f, 0.0f };
	glm::vec3 mLastCharacterPos{ 0.0f };
	float mStuckTime = 0.0f;     // Pushing a direction but barely moving (ReportIfStuck)
	bool  mStuckReported = false;
	bool  mWasControllingMovement = false;
	bool  mPhysicsInitialized = false;
	bool  mNeedsRebuild = false;

	JPH::Ref<JPH::CharacterVirtual> mCharacter;
	JPH::RefConst<JPH::Shape> mStandingShape, mCrouchShape;
	std::unique_ptr<JPH::CharacterContactListener> mContactListener;

	// ===== Internal Helpers =====

	glm::vec3 ProcessKeyboard(bool* keys);
	void ProcessMouseLook(float xChange, float yChange);
	glm::vec3 GetFlatFront() const;
	glm::vec3 GetLookDirection() const;
};

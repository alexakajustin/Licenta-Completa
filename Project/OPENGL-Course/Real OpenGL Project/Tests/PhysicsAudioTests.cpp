#ifdef RUN_UNIT_TESTS

#include "External Libs/doctest.h"

#include "Simulation/PhysicsSystem.h"
#include "Core/AudioSystem.h"
#include "Core/ScriptEngine.h"
#include "Core/ScriptApi.h"
#include "Core/ResourceHandle.h"
#include "Core/ServiceLocator.h"
#include "Scene/SceneManager.h"
#include "Scene/SceneSerializer.h"
#include "Scene/GameObject.h"
#include "Scene/RigidBody.h"
#include "Scene/BoxCollider.h"
#include "Scene/CapsuleCollider.h"
#include "Scene/Player.h"
#include "Scene/AudioSource.h"
#include "Scene/LuaScriptComponent.h"
#include "Editor/ScriptAnalysis.h"

#include <Jolt/Physics/Collision/Shape/MeshShape.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

namespace
{
	struct ScopedPhysicsWorld
	{
		ScopedPhysicsWorld()
		{
			auto& ps = PhysicsSystem::GetInstance();
			ps.Init();
			ps.ResetAccumulator();
			ps.ClearContacts();
			ps.SetFixedTimestep(1.0f / 60.0f);
			ps.SetGravity(glm::vec3(0.0f, -9.81f, 0.0f));
			ScriptEngine::GetInstance().Init();
		}

		~ScopedPhysicsWorld()
		{
			auto& ps = PhysicsSystem::GetInstance();
			ps.ResetAccumulator();
			ps.ClearContacts();
		}
	};

	// Writes a valid 16-bit mono PCM .wav file (44.1 kHz, sine wave) for real miniaudio decoding & playback tests
	bool WriteTestSineWav(const std::string& path, float durationSec = 0.25f, float freqHz = 440.0f)
	{
		std::error_code ec;
		if (auto parent = std::filesystem::path(path).parent_path(); !parent.empty())
			std::filesystem::create_directories(parent, ec);

		const uint32_t sampleRate = 44100;
		const uint16_t numChannels = 1;
		const uint16_t bitsPerSample = 16;
		const uint32_t numSamples = static_cast<uint32_t>(sampleRate * durationSec);
		const uint32_t dataBytes = numSamples * numChannels * (bitsPerSample / 8);
		const uint32_t riffSize = 36 + dataBytes;
		const uint32_t byteRate = sampleRate * numChannels * (bitsPerSample / 8);
		const uint16_t blockAlign = numChannels * (bitsPerSample / 8);
		const uint32_t fmtChunkSize = 16;
		const uint16_t audioFormat = 1; // PCM

		std::ofstream f(path, std::ios::binary | std::ios::trunc);
		if (!f.is_open()) return false;

		f.write("RIFF", 4);
		f.write(reinterpret_cast<const char*>(&riffSize), 4);
		f.write("WAVE", 4);
		f.write("fmt ", 4);
		f.write(reinterpret_cast<const char*>(&fmtChunkSize), 4);
		f.write(reinterpret_cast<const char*>(&audioFormat), 2);
		f.write(reinterpret_cast<const char*>(&numChannels), 2);
		f.write(reinterpret_cast<const char*>(&sampleRate), 4);
		f.write(reinterpret_cast<const char*>(&byteRate), 4);
		f.write(reinterpret_cast<const char*>(&blockAlign), 2);
		f.write(reinterpret_cast<const char*>(&bitsPerSample), 2);
		f.write("data", 4);
		f.write(reinterpret_cast<const char*>(&dataBytes), 4);

		for (uint32_t i = 0; i < numSamples; ++i)
		{
			float t = static_cast<float>(i) / static_cast<float>(sampleRate);
			int16_t sample = static_cast<int16_t>(std::sin(2.0f * 3.14159265f * freqHz * t) * 12000.0f);
			f.write(reinterpret_cast<const char*>(&sample), sizeof(int16_t));
		}
		return f.good();
	}
}

TEST_CASE("Physics - fixed timestep accumulator steps deterministically")
{
	ScopedPhysicsWorld world;
	SceneManager scene;
	ScopedSceneManagerScope scope(&scene);

	GameObject* ball = new GameObject("FallingBall");
	ball->GetTransform().SetPosition(glm::vec3(0.0f, 10.0f, 0.0f));
	auto* box = ball->AddComponent<BoxCollider>();
	box->size = glm::vec3(1.0f);
	auto* rb = ball->AddComponent<RigidBody>();
	rb->SetType(RigidBody::BodyType::Dynamic);
	rb->Start();
	scene.AddObject(ball);

	const float dt = PhysicsSystem::GetInstance().GetFixedTimestep();

	// Less than one fixed step: accumulator holds time without stepping Jolt yet
	PhysicsSystem::GetInstance().Update(dt * 0.4f);
	rb->Update(dt * 0.4f);
	CHECK(ball->GetTransform().GetPosition().y == doctest::Approx(10.0f));

	// Crosses 1 fixed step threshold -> exactly 1 step runs
	PhysicsSystem::GetInstance().Update(dt * 0.7f);
	rb->Update(dt * 0.7f);
	CHECK(ball->GetTransform().GetPosition().y < 10.0f);
}

TEST_CASE("Physics - Raycast, RaycastAll, SphereCast, OverlapSphere & Lua bindings")
{
	ScopedPhysicsWorld world;
	SceneManager scene;
	ScopedSceneManagerScope scope(&scene);

	// Near trigger at z = -4 (ignored by default raycast, hit when includeTriggers = true)
	GameObject* triggerObj = new GameObject("PickupZone");
	triggerObj->GetTransform().SetPosition(glm::vec3(0.0f, 0.0f, -4.0f));
	auto* trigBox = triggerObj->AddComponent<BoxCollider>();
	trigBox->size = glm::vec3(2.0f);
	trigBox->isTrigger = true;
	auto* trigRb = triggerObj->AddComponent<RigidBody>();
	trigRb->SetType(RigidBody::BodyType::Static);
	trigRb->Start();
	scene.AddObject(triggerObj);

	// First solid wall at z = -10
	GameObject* nearWall = new GameObject("NearWall");
	nearWall->GetTransform().SetPosition(glm::vec3(0.0f, 0.0f, -10.0f));
	nearWall->AddComponent<BoxCollider>()->size = glm::vec3(2.0f);
	auto* nearRb = nearWall->AddComponent<RigidBody>();
	nearRb->SetType(RigidBody::BodyType::Static);
	nearRb->Start();
	scene.AddObject(nearWall);

	// Far wall at z = -20
	GameObject* farWall = new GameObject("FarWall");
	farWall->GetTransform().SetPosition(glm::vec3(0.0f, 0.0f, -20.0f));
	farWall->AddComponent<BoxCollider>()->size = glm::vec3(2.0f);
	auto* farRb = farWall->AddComponent<RigidBody>();
	farRb->SetType(RigidBody::BodyType::Static);
	farRb->Start();
	scene.AddObject(farWall);

	// Off-axis post at x = 1.2, z = -8 (missed by thin center ray, caught by radius 0.6 SphereCast)
	GameObject* sidePost = new GameObject("SidePost");
	sidePost->GetTransform().SetPosition(glm::vec3(1.2f, 0.0f, -8.0f));
	sidePost->AddComponent<BoxCollider>()->size = glm::vec3(1.0f);
	auto* sideRb = sidePost->AddComponent<RigidBody>();
	sideRb->SetType(RigidBody::BodyType::Static);
	sideRb->Start();
	scene.AddObject(sidePost);

	sol::state& lua = ScriptEngine::GetInstance().GetState();
	sol::protected_function_result res = lua.safe_script(R"LUA(
		-- 1. Default Raycast skips trigger and hits NearWall at z = -9 (box center -10, half-size 1)
		local hit = Physics.Raycast(vec3(0, 0, 0), vec3(0, 0, -1), 100)
		assert(hit ~= nil, "Raycast should hit NearWall")
		assert(hit.object ~= nil and hit.object.name == "NearWall", "Expected NearWall, got " .. tostring(hit.object and hit.object.name))
		assert(math.abs(hit.distance - 9.0) < 0.05, "Expected distance ~9.0")
		assert(hit.normal.z > 0.9, "Normal should point back toward origin +Z")
		assert(hit.isTrigger == false)

		-- 2. Including triggers hits PickupZone first at z = -3
		local trigHit = Physics.Raycast(vec3(0, 0, 0), vec3(0, 0, -1), 100, nil, true)
		assert(trigHit ~= nil and trigHit.object.name == "PickupZone")
		assert(trigHit.isTrigger == true)

		-- 3. Ignoring NearWall hits FarWall
		local farHit = Physics.Raycast(vec3(0, 0, 0), vec3(0, 0, -1), 100, hit.object)
		assert(farHit ~= nil and farHit.object.name == "FarWall")

		-- 4. RaycastAll returns sorted solid hits [NearWall, FarWall]
		local allHits = Physics.RaycastAll(vec3(0, 0, 0), vec3(0, 0, -1), 100)
		assert(#allHits == 2, "Expected 2 solid hits")
		assert(allHits[1].object.name == "NearWall" and allHits[2].object.name == "FarWall")
		assert(allHits[1].distance < allHits[2].distance)

		-- 5. SphereCast catches off-axis SidePost before NearWall
		local sphereHit = Physics.SphereCast(vec3(0, 0, 0), 0.8, vec3(0, 0, -1), 100)
		assert(sphereHit ~= nil and sphereHit.object.name == "SidePost")

		-- 6. OverlapSphere finds objects near origin..z=-5
		local nearby = Physics.OverlapSphere(vec3(0, 0, -4), 1.5)
		assert(#nearby == 1 and nearby[1].name == "PickupZone")
		cachedHit = farHit
	)LUA", sol::script_pass_on_error);

	std::string err;
	if (!res.valid()) { sol::error e = res; err = e.what(); }
	INFO(err);
	REQUIRE(res.valid());

	// Dangling pointer safety: remove FarWall and ensure cachedHit.object resolves to nil safely
	scene.RemoveObject("FarWall");
	sol::protected_function_result safeRes = lua.safe_script(
		"assert(cachedHit.object == nil, 'Destroyed hit target must resolve to nil')",
		sol::script_pass_on_error);
	CHECK(safeRes.valid());
}

TEST_CASE("Physics - OnCollisionEnter/Stay/Exit and OnTriggerEnter/Stay/Exit Lua callbacks")
{
	ScopedPhysicsWorld world;
	SceneManager scene;
	ScopedSceneManagerScope scope(&scene);

	const std::string colScriptPath = "Assets/scripts/__test_collision_cb.lua";
	const std::string trigScriptPath = "Assets/scripts/__test_trigger_cb.lua";
	{
		std::ofstream f(colScriptPath, std::ios::trunc);
		f << R"(
			enters = 0
			stays = 0
			exits = 0
			lastOther = ""
			lastNormalY = 0
			function OnCollisionEnter(other, hit)
				enters = enters + 1
				lastOther = other.name
				lastNormalY = hit.normal.y
			end
			function OnCollisionStay(other, hit)
				stays = stays + 1
			end
			function OnCollisionExit(other)
				exits = exits + 1
			end
		)";
	}
	{
		std::ofstream f(trigScriptPath, std::ios::trunc);
		f << R"(
			trigEnters = 0
			trigStays = 0
			trigExits = 0
			visitor = ""
			function OnTriggerEnter(other)
				trigEnters = trigEnters + 1
				visitor = other.name
			end
			function OnTriggerStay(other)
				trigStays = trigStays + 1
			end
			function OnTriggerExit(other)
				trigExits = trigExits + 1
			end
		)";
	}

	// 1. Solid collision test: floor + crate resting on it
	GameObject* floorObj = new GameObject("ArenaFloor");
	floorObj->GetTransform().SetPosition(glm::vec3(0.0f, -0.5f, 0.0f));
	floorObj->AddComponent<BoxCollider>()->size = glm::vec3(20.0f, 1.0f, 20.0f);
	auto* floorRb = floorObj->AddComponent<RigidBody>();
	floorRb->SetType(RigidBody::BodyType::Static);
	floorRb->Start();
	auto* floorScript = floorObj->AddComponent<LuaScriptComponent>(colScriptPath);
	floorScript->ReloadScript();
	scene.AddObject(floorObj);

	GameObject* crate = new GameObject("Crate");
	crate->GetTransform().SetPosition(glm::vec3(0.0f, 0.45f, 0.0f)); // slightly penetrating top of floor (y=0)
	crate->AddComponent<BoxCollider>()->size = glm::vec3(1.0f);
	auto* crateRb = crate->AddComponent<RigidBody>();
	crateRb->SetType(RigidBody::BodyType::Dynamic);
	crateRb->Start();
	scene.AddObject(crate);

	PhysicsSystem::GetInstance().StepFixed(1.0f / 60.0f);
	CHECK(floorScript->GetEnvironment()["enters"].get<int>() == 1);
	CHECK(floorScript->GetEnvironment()["lastOther"].get<std::string>() == "Crate");
	CHECK(std::abs(floorScript->GetEnvironment()["lastNormalY"].get<float>()) > 0.5f);

	PhysicsSystem::GetInstance().StepFixed(1.0f / 60.0f);
	CHECK(floorScript->GetEnvironment()["stays"].get<int>() >= 1);

	// Teleport crate far up -> contact ends -> OnCollisionExit fires
	crateRb->SetPosition(glm::vec3(0.0f, 50.0f, 0.0f), true);
	crateRb->SetLinearVelocity(glm::vec3(0.0f));
	PhysicsSystem::GetInstance().StepFixed(1.0f / 60.0f);
	CHECK(floorScript->GetEnvironment()["exits"].get<int>() == 1);

	// 2. Sensor trigger test: projectile passes straight through sensor without slowing down
	GameObject* gate = new GameObject("CheckpointGate");
	gate->GetTransform().SetPosition(glm::vec3(0.0f, 20.0f, 0.0f));
	auto* gateBox = gate->AddComponent<BoxCollider>();
	gateBox->size = glm::vec3(2.0f, 2.0f, 2.0f);
	gateBox->isTrigger = true;
	auto* gateRb = gate->AddComponent<RigidBody>();
	gateRb->SetType(RigidBody::BodyType::Static);
	gateRb->Start();
	CHECK(gateRb->IsSensor() == true);
	auto* gateScript = gate->AddComponent<LuaScriptComponent>(trigScriptPath);
	gateScript->ReloadScript();
	scene.AddObject(gate);

	GameObject* orb = new GameObject("RunnerOrb");
	orb->GetTransform().SetPosition(glm::vec3(0.0f, 20.0f, 0.0f));
	orb->AddComponent<BoxCollider>()->size = glm::vec3(0.5f);
	auto* orbRb = orb->AddComponent<RigidBody>();
	orbRb->SetType(RigidBody::BodyType::Kinematic);
	orbRb->Start();
	orbRb->SetLinearVelocity(glm::vec3(10.0f, 0.0f, 0.0f));
	scene.AddObject(orb);

	PhysicsSystem::GetInstance().StepFixed(1.0f / 60.0f);
	CHECK(gateScript->GetEnvironment()["trigEnters"].get<int>() == 1);
	CHECK(gateScript->GetEnvironment()["visitor"].get<std::string>() == "RunnerOrb");
	// Sensor must not block velocity
	CHECK(orbRb->GetLinearVelocity().x == doctest::Approx(10.0f));

	PhysicsSystem::GetInstance().StepFixed(1.0f / 60.0f);
	CHECK(gateScript->GetEnvironment()["trigStays"].get<int>() >= 1);

	// Move outside sensor volume -> OnTriggerExit
	orbRb->SetPosition(glm::vec3(25.0f, 20.0f, 0.0f), true);
	PhysicsSystem::GetInstance().StepFixed(1.0f / 60.0f);
	CHECK(gateScript->GetEnvironment()["trigExits"].get<int>() == 1);

	floorScript->Stop();
	gateScript->Stop();
	std::error_code ec;
	std::filesystem::remove(colScriptPath, ec);
	std::filesystem::remove(trigScriptPath, ec);
}

TEST_CASE("Player - JPH::CharacterVirtual grounding, no mid-air double jump, and stair stepping")
{
	ScopedPhysicsWorld world;
	SceneManager scene;
	ScopedSceneManagerScope scope(&scene);

	// Flat ground top surface at y = 0
	GameObject* ground = new GameObject("Ground");
	ground->GetTransform().SetPosition(glm::vec3(0.0f, -0.5f, 0.0f));
	ground->AddComponent<BoxCollider>()->size = glm::vec3(40.0f, 1.0f, 40.0f);
	auto* groundRb = ground->AddComponent<RigidBody>();
	groundRb->SetType(RigidBody::BodyType::Static);
	groundRb->Start();
	scene.AddObject(ground);

	// 0.30 m step in front of the player at x = [1.5 .. 3.5], top at y = 0.30 (within stepHeight = 0.40)
	GameObject* stair = new GameObject("LowStep");
	stair->GetTransform().SetPosition(glm::vec3(2.5f, 0.15f, 0.0f));
	stair->AddComponent<BoxCollider>()->size = glm::vec3(2.0f, 0.30f, 4.0f);
	auto* stairRb = stair->AddComponent<RigidBody>();
	stairRb->SetType(RigidBody::BodyType::Static);
	stairRb->Start();
	scene.AddObject(stair);

	GameObject* heroObj = new GameObject("Hero");
	heroObj->GetTransform().SetPosition(glm::vec3(0.0f, 0.5f, 0.0f));
	Player* player = heroObj->AddComponent<Player>();
	player->SetJumpForce(8.0f);
	player->SetGravity(20.0f);
	player->SetStepHeight(0.4f);
	scene.AddObject(heroObj);

	// 1. Settle onto ground
	for (int i = 0; i < 30; ++i)
		player->StepSimulation(1.0f / 60.0f, glm::vec3(0.0f), false);

	REQUIRE(player->IsGrounded() == true);
	CHECK(heroObj->GetTransform().GetPosition().y == doctest::Approx(0.0f).epsilon(0.05f));
	CHECK(player->GetGroundNormal().y > 0.95f);

	// 2. Jump once -> launches upward and leaves ground
	player->StepSimulation(1.0f / 60.0f, glm::vec3(0.0f), true);
	CHECK(player->IsGrounded() == false);
	CHECK(player->GetVerticalVelocity() > 5.0f);

	// Step until near jump apex (verticalVelocity near 0, well above ground)
	for (int i = 0; i < 22; ++i)
		player->StepSimulation(1.0f / 60.0f, glm::vec3(0.0f), false);

	float apexY = heroObj->GetTransform().GetPosition().y;
	CHECK(apexY > 1.0f);
	REQUIRE(player->IsGrounded() == false);

	// Attempt mid-air double jump right near apex where velocity ~ 0 -> must NOT boost verticalVelocity!
	float velBeforeAirJump = player->GetVerticalVelocity();
	player->StepSimulation(1.0f / 60.0f, glm::vec3(0.0f), true);
	CHECK(player->GetVerticalVelocity() < velBeforeAirJump);

	// Land back on ground
	for (int i = 0; i < 60; ++i)
		player->StepSimulation(1.0f / 60.0f, glm::vec3(0.0f), false);
	REQUIRE(player->IsGrounded() == true);

	// 3. Walk +X onto the 0.30 m stair step -> climbs smoothly onto y ~= 0.30
	for (int i = 0; i < 45; ++i)
		player->StepSimulation(1.0f / 60.0f, glm::vec3(5.0f, 0.0f, 0.0f), false);

	CHECK(player->IsGrounded() == true);
	CHECK(heroObj->GetTransform().GetPosition().x > 2.0f);
	CHECK(heroObj->GetTransform().GetPosition().y == doctest::Approx(0.30f).epsilon(0.06f));
}

namespace
{
	// Ground along X given by a height profile, 20 m wide, as a triangle mesh (like a terrain)
	struct ProfileGround
	{
		JPH::BodyID id;
		ProfileGround(const std::vector<glm::vec2>& profile)
		{
			JPH::TriangleList triangles;
			for (size_t i = 0; i + 1 < profile.size(); i++)
			{
				auto at = [&](size_t k, float z) { return JPH::Float3(profile[k].x, profile[k].y, z); };
				triangles.push_back(JPH::Triangle(at(i, -10.0f), at(i, 10.0f), at(i + 1, -10.0f)));
				triangles.push_back(JPH::Triangle(at(i + 1, -10.0f), at(i, 10.0f), at(i + 1, 10.0f)));
			}
			JPH::BodyCreationSettings settings(JPH::MeshShapeSettings(triangles).Create().Get(), JPH::RVec3::sZero(), JPH::Quat::sIdentity(),
				JPH::EMotionType::Static, Layers::NON_MOVING);
			id = PhysicsSystem::GetInstance().GetBodyInterface().CreateAndAddBody(settings, JPH::EActivation::DontActivate);
		}
		~ProfileGround()
		{
			auto& bodies = PhysicsSystem::GetInstance().GetBodyInterface();
			bodies.RemoveBody(id);
			bodies.DestroyBody(id);
		}
	};

	struct Walker
	{
		GameObject object{ "Walker" };
		Player* player;
		Walker(const glm::vec3& feet)
		{
			object.GetTransform().SetPosition(feet);
			player = object.AddComponent<Player>();
			Go(0.5f, 0.0f);
		}
		glm::vec3 At() { return object.GetTransform().GetPosition(); }
		void Go(float seconds, float speed, bool jump = false, float dt = 1.0f / 60.0f)
		{
			for (float t = 0.0f; t < seconds - 1e-4f; t += dt) player->StepSimulation(dt, glm::vec3(speed, 0.0f, 0.0f), jump);
		}
	};
}

TEST_CASE("Player - uneven ground: low steep banks are climbed, tall ones are not, slopes hold")
{
	ScopedPhysicsWorld world;
	const float steep = std::tan(glm::radians(57.0f)); // Over the 50 degrees that can be walked

	SUBCASE("a steep bank a few centimetres or a metre high does not stop anyone")
	{
		for (float height : { 0.05f, 0.25f, 0.6f, 1.2f })
			for (float speed : { 1.5f, 5.0f, 25.0f, 60.0f })
				for (float fps : { 30.0f, 60.0f, 240.0f })
				{
					CAPTURE(height); CAPTURE(speed); CAPTURE(fps);
					ProfileGround ground({ { -200.0f, 0.0f }, { 2.0f, 0.0f }, { 2.0f + height / steep, height }, { 200.0f, height } });
					Walker walker(glm::vec3(0.0f, 0.02f, 0.0f));
					walker.Go(2.5f / speed + 1.8f, speed, false, 1.0f / fps);
					CHECK(walker.At().x > 2.5f + height / steep);
					CHECK(walker.At().y == doctest::Approx(height).epsilon(0.03));
					CHECK(walker.player->IsGrounded());
				}
	}
	SUBCASE("a bank higher than that is a wall")
	{
		ProfileGround ground({ { -200.0f, 0.0f }, { 2.0f, 0.0f }, { 2.0f + 12.0f / steep, 12.0f }, { 200.0f, 12.0f } });
		Walker walker(glm::vec3(0.0f, 0.02f, 0.0f));
		walker.Go(4.0f, 6.0f);
		CHECK(walker.At().y < 1.0f);
		CHECK(walker.At().x < 3.0f);
	}
	SUBCASE("a slope of 45 degrees is walked up, slower, and stood on without creeping")
	{
		ProfileGround ground({ { -200.0f, 0.0f }, { 1.0f, 0.0f }, { 101.0f, 100.0f } });
		Walker walker(glm::vec3(0.0f, 0.02f, 0.0f));
		walker.Go(3.0f, 5.0f);
		const glm::vec3 up = walker.At();
		CHECK(up.y > 7.0f);
		CHECK(up.x < 14.0f);
		walker.Go(0.3f, 0.0f);
		const glm::vec3 stop = walker.At();
		CHECK(walker.player->IsGrounded());
		walker.Go(3.0f, 0.0f);
		CHECK(glm::distance(walker.At(), stop) < 0.005f);
	}
	SUBCASE("running over a crest stays on the ground")
	{
		ProfileGround ground({ { -200.0f, 0.0f }, { 0.0f, 0.0f }, { 10.0f, 5.0f }, { 40.0f, -10.0f }, { 200.0f, -10.0f } });
		Walker walker(glm::vec3(-3.0f, 0.02f, 0.0f));
		int air = 0;
		for (int i = 0; i < 180; i++) { walker.Go(1.0f / 60.0f, 9.0f); air += !walker.player->IsGrounded(); }
		CHECK(walker.At().x > 20.0f);
		CHECK(air == 0);
	}
}

TEST_CASE("Player - jumps the same at any frame rate, early and late presses count")
{
	ScopedPhysicsWorld world;
	ProfileGround ground({ { -50.0f, 0.0f }, { 5.0f, 0.0f }, { 5.01f, -20.0f }, { 50.0f, -20.0f } });

	for (float fps : { 24.0f, 60.0f, 144.0f, 400.0f })
	{
		CAPTURE(fps);
		Walker walker(glm::vec3(0.0f, 0.02f, 0.0f));
		float top = 0.0f;
		for (float t = 0.0f; t < 1.2f; t += 1.0f / fps)
		{
			walker.player->StepSimulation(1.0f / fps, glm::vec3(0.0f), t == 0.0f);
			top = std::max(top, walker.At().y);
		}
		CHECK(top == doctest::Approx(6.0f * 6.0f / (2.0f * 15.0f)).epsilon(0.04)); // v^2 / 2g
		CHECK(walker.player->IsGrounded());
	}

	SUBCASE("pressed just before landing: jumps on landing; pressed long before: does not")
	{
		for (bool late : { true, false })
		{
			CAPTURE(late);
			Walker walker(glm::vec3(0.0f, 0.02f, 0.0f));
			walker.Go(1.0f / 60.0f, 0.0f, true);
			while (walker.player->GetVerticalVelocity() > -(late ? 5.0f : 2.0f)) walker.Go(1.0f / 60.0f, 0.0f);
			REQUIRE_FALSE(walker.player->IsGrounded());
			walker.Go(1.0f / 60.0f, 0.0f, true);
			float again = 0.0f;
			for (int i = 0; i < 40; i++) { walker.Go(1.0f / 60.0f, 0.0f); if (i > 12) again = std::max(again, walker.At().y); }
			if (late) CHECK(again > 0.8f); else CHECK(again < 0.5f);
		}
	}
	SUBCASE("a moment after running off an edge a jump still works")
	{
		Walker walker(glm::vec3(3.0f, 0.02f, 0.0f));
		while (walker.player->IsGrounded()) walker.Go(1.0f / 60.0f, 5.0f);
		walker.Go(3.0f / 60.0f, 5.0f);
		walker.Go(1.0f / 60.0f, 5.0f, true);
		CHECK(walker.player->GetVerticalVelocity() > 5.0f);
	}
}

TEST_CASE("Player - crouches under a low ceiling, the camera soaks up steps, settings are kept")
{
	ScopedPhysicsWorld world;
	SceneManager scene;
	ScopedSceneManagerScope scope(&scene);
	auto box = [&](const char* name, glm::vec3 position, glm::vec3 size)
	{
		GameObject* object = new GameObject(name);
		object->GetTransform().SetPosition(position);
		object->AddComponent<BoxCollider>()->size = size;
		auto* body = object->AddComponent<RigidBody>();
		body->SetType(RigidBody::BodyType::Static);
		body->Start();
		scene.AddObject(object);
	};
	box("Floor", glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(60.0f, 1.0f, 20.0f));

	SUBCASE("crouching")
	{
		box("Ceiling", glm::vec3(5.0f, 1.8f, 0.0f), glm::vec3(4.0f, 1.0f, 10.0f)); // 1.3 m of room from x = 3 to 7
		Walker walker(glm::vec3(0.0f, 0.02f, 0.0f));
		walker.Go(1.5f, 4.0f);
		CHECK(walker.At().x < 3.0f);
		walker.player->SetCrouching(true);
		walker.Go(2.0f, 4.0f);
		CHECK(walker.At().x > 4.0f);
		CHECK(walker.player->IsCrouching());
		CHECK(walker.player->GetEyeOffset().y < 1.2f);
		walker.player->SetCrouching(false);
		walker.Go(0.3f, 0.0f);
		CHECK(walker.player->IsCrouching()); // No room to stand
		walker.Go(3.0f, 4.0f);
		CHECK_FALSE(walker.player->IsCrouching());
		CHECK(walker.player->GetEyeOffset().y == doctest::Approx(1.7f).epsilon(0.03));
	}
	SUBCASE("rides a moving platform and pushes a crate")
	{
		auto moving = [&](const char* name, glm::vec3 position, glm::vec3 size, RigidBody::BodyType type)
		{
			GameObject* object = new GameObject(name);
			object->GetTransform().SetPosition(position);
			object->AddComponent<BoxCollider>()->size = size;
			auto* body = object->AddComponent<RigidBody>();
			body->SetType(type);
			body->SetMass(15.0f);
			body->Start();
			scene.AddObject(object);
			return body;
		};
		RigidBody* lift = moving("Lift", glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(3.0f, 0.2f, 3.0f), RigidBody::BodyType::Kinematic);
		Walker rider(glm::vec3(0.0f, 0.62f, 0.0f));
		REQUIRE(rider.player->IsGrounded());
		lift->SetLinearVelocity(glm::vec3(2.0f, 0.5f, 0.0f));
		int air = 0;
		for (int i = 0; i < 288; i++) // 144 frames a second, 60 steps
		{
			rider.Go(1.0f / 144.0f, 0.0f, false, 1.0f / 144.0f);
			PhysicsSystem::GetInstance().Update(1.0f / 144.0f);
			air += !rider.player->IsGrounded();
		}
		CHECK(rider.At().x == doctest::Approx(4.0f).epsilon(0.05));
		CHECK(rider.At().y == doctest::Approx(1.6f).epsilon(0.05));
		CHECK(air < 5);

		RigidBody* crate = moving("Crate", glm::vec3(-10.0f, 0.51f, 0.0f), glm::vec3(1.0f), RigidBody::BodyType::Dynamic);
		Walker pusher(glm::vec3(-13.0f, 0.02f, 0.0f));
		for (int i = 0; i < 180; i++) { pusher.Go(1.0f / 60.0f, 4.0f); PhysicsSystem::GetInstance().StepFixed(1.0f / 60.0f); }
		crate->Update(0.0f);
		CHECK(crate->GetGameObject()->GetTransform().GetPosition().x > -9.0f);
		CHECK(pusher.At().x < crate->GetGameObject()->GetTransform().GetPosition().x);
	}
	SUBCASE("a step moves the feet at once, the camera smoothly")
	{
		box("Step", glm::vec3(5.0f, 0.15f, 0.0f), glm::vec3(6.0f, 0.3f, 10.0f));
		Walker walker(glm::vec3(0.0f, 0.02f, 0.0f));
		walker.player->SetHeadBob(0.0f);
		float feet = 0.0f, eye = 0.0f;
		for (int i = 0; i < 60; i++)
		{
			const float y0 = walker.At().y, e0 = y0 + walker.player->GetEyeOffset().y;
			walker.Go(1.0f / 60.0f, 4.0f);
			feet = std::max(feet, std::abs(walker.At().y - y0));
			eye = std::max(eye, std::abs(walker.At().y + walker.player->GetEyeOffset().y - e0));
		}
		CHECK(walker.At().y == doctest::Approx(0.3f).epsilon(0.05));
		CHECK(feet > 0.1f);
		CHECK(eye < feet * 0.5f);
		walker.Go(1.0f, 0.0f);
		CHECK(walker.player->GetEyeOffset().y == doctest::Approx(1.7f).epsilon(0.01));
	}
	SUBCASE("settings survive saving and duplicating")
	{
		GameObject* hero = new GameObject("Hero");
		Player* player = hero->AddComponent<Player>();
		player->SetSteepClimbHeight(3.0f); player->SetSprintMultiplier(1.8f); player->SetCrouchHeight(0.5f);
		player->SetAccelerationTime(0.25f); player->SetAirControl(0.1f); player->SetHeadBob(0.0f); player->SetCameraSmoothing(0.4f);
		scene.AddObject(hero);
		const std::string path = "Tests_player_settings.json";
		REQUIRE(SceneSerializer::SaveScene(path, scene));
		SceneManager loaded;
		DirectionalLight light;
		PointLight pointLights[1];
		SpotLight spotLights[1];
		unsigned int points = 0, spots = 0;
		REQUIRE(SceneSerializer::LoadScene(path, loaded, light, pointLights, points, spotLights, spots, nullptr, nullptr));
		std::filesystem::remove(path);
		Player* back = loaded.FindPlayer();
		REQUIRE(back != nullptr);
		std::unique_ptr<GameObject> twin(hero->Clone("Twin"));
		Player* copy = twin->GetComponent<Player>();
		REQUIRE(copy != nullptr);
		for (Player* p : { back, copy })
		{
			CHECK(p->GetSteepClimbHeight() == doctest::Approx(3.0f));
			CHECK(p->GetSprintMultiplier() == doctest::Approx(1.8f));
			CHECK(p->GetCrouchHeight() == doctest::Approx(0.5f));
			CHECK(p->GetAccelerationTime() == doctest::Approx(0.25f));
			CHECK(p->GetAirControl() == doctest::Approx(0.1f));
			CHECK(p->GetHeadBob() == doctest::Approx(0.0f));
			CHECK(p->GetCameraSmoothing() == doctest::Approx(0.4f));
		}
	}
}

TEST_CASE("Physics - bodies collide where they are drawn, and move smoothly between steps")
{
	ScopedPhysicsWorld world;
	auto& physics = PhysicsSystem::GetInstance();

	SUBCASE("turned around several axes")
	{
		GameObject plank("Plank");
		plank.GetTransform().SetRotation(glm::vec3(35.0f, 50.0f, 20.0f));
		plank.AddComponent<BoxCollider>()->size = glm::vec3(4.0f, 0.2f, 1.0f);
		auto* body = plank.AddComponent<RigidBody>();
		body->SetType(RigidBody::BodyType::Static);
		body->Start();
		const glm::mat4 drawn = plank.GetTransform().GetModelMatrix();
		const JPH::Quat turned = physics.GetBodyInterface().GetRotation(body->GetBodyID());
		CHECK(glm::distance(ToGlm(turned * JPH::Vec3::sAxisX()), glm::vec3(drawn[0])) < 1e-3f);
		CHECK(glm::distance(ToGlm(turned * JPH::Vec3::sAxisY()), glm::vec3(drawn[1])) < 1e-3f);
		CHECK(glm::distance(ToGlm(turned * JPH::Vec3::sAxisZ()), glm::vec3(drawn[2])) < 1e-3f);
	}
	SUBCASE("drawn between two steps, but not gliding when put somewhere")
	{
		GameObject cart("Cart");
		cart.AddComponent<BoxCollider>()->size = glm::vec3(1.0f);
		auto* body = cart.AddComponent<RigidBody>();
		body->SetType(RigidBody::BodyType::Kinematic);
		body->Start();
		body->SetLinearVelocity(glm::vec3(6.0f, 0.0f, 0.0f)); // 0.1 m a step
		float last = 0.0f, least = 1.0f, most = 0.0f;
		for (int i = 0; i < 200; i++) // 200 frames a second, 60 steps
		{
			physics.Update(1.0f / 200.0f);
			body->Update(1.0f / 200.0f);
			const float x = cart.GetTransform().GetPosition().x;
			if (i > 10) { least = std::min(least, x - last); most = std::max(most, x - last); }
			last = x;
		}
		CHECK(least == doctest::Approx(0.03f).epsilon(0.05));
		CHECK(most == doctest::Approx(0.03f).epsilon(0.05));
		body->SetLinearVelocity(glm::vec3(0.0f));
		body->SetPosition(glm::vec3(0.0f, 50.0f, 0.0f));
		body->Update(0.0f);
		CHECK(cart.GetTransform().GetPosition().y == doctest::Approx(50.0f));
	}
	SUBCASE("a small fast body does not go through thin ground")
	{
		ProfileGround ground({ { -50.0f, 0.0f }, { 50.0f, 0.0f } });
		GameObject bullet("Bullet");
		bullet.GetTransform().SetPosition(glm::vec3(0.3f, 5.0f, 0.2f));
		bullet.AddComponent<BoxCollider>()->size = glm::vec3(0.1f);
		auto* body = bullet.AddComponent<RigidBody>();
		body->SetType(RigidBody::BodyType::Dynamic);
		body->Start();
		body->SetLinearVelocity(glm::vec3(0.0f, -150.0f, 0.0f));
		for (int i = 0; i < 30; i++) physics.StepFixed(1.0f / 60.0f);
		body->Update(0.0f);
		CHECK(bullet.GetTransform().GetPosition().y > -0.05f);
	}
}

TEST_CASE("Audio - miniaudio AudioSystem, AudioSource, Lua bindings, and SceneSerializer round-trip")
{
	const std::string wavPath = "Assets/Audio/__test_tone.wav";
	REQUIRE(WriteTestSineWav(wavPath, 0.25f, 440.0f) == true);

	AudioSystem& audio = AudioSystem::GetInstance();
	REQUIRE(audio.Init() == true);
	ScriptEngine::GetInstance().Init();

	// 1. Duration probing via ma_decoder and ResourceHandle::Audio
	float probed = AudioSystem::ProbeDurationSeconds(wavPath);
	CHECK(probed == doctest::Approx(0.25f).epsilon(0.02f));

	ResourceHandle::ClearAudioCache();
	ResourceHandle handle = ResourceHandle::Audio(wavPath);
	REQUIRE(handle.IsValid() == true);
	AudioClip* clip = handle.ResolveAudio();
	REQUIRE(clip != nullptr);
	CHECK(clip->GetDuration() == doctest::Approx(0.25f).epsilon(0.02f));

	// 2. AudioSource component + Lua Audio / AudioSource API
	SceneManager scene;
	ScopedSceneManagerScope scope(&scene);

	GameObject* emitter = new GameObject("RiverSpeaker");
	emitter->GetTransform().SetPosition(glm::vec3(4.0f, 1.0f, -3.0f));
	scene.AddObject(emitter);

	sol::state& lua = ScriptEngine::GetInstance().GetState();
	lua["testWavPath"] = wavPath;
	sol::protected_function_result res = lua.safe_script(R"(
		Audio.SetMasterVolume(0.5)
		assert(math.abs(Audio.GetMasterVolume() - 0.5) < 1e-4)
		assert(Audio.Play(testWavPath, 0.4, 1.0) == true)
		assert(Audio.PlayAt(testWavPath, vec3(2, 0, -5), 0.4, 1.0, 40.0) == true)

		local obj = Scene.Find("RiverSpeaker")
		local src = obj:AddAudioSource(testWavPath)
		assert(src ~= nil)
		src.volume = 0.75
		src.pitch = 1.25
		src.spatial = true
		src.loop = true
		src.minDistance = 2.0
		src.maxDistance = 80.0
		assert(src.duration > 0.2)
		assert(src:Play() == true)
		assert(src.isPlaying == true)
		src:Stop()
		assert(src.isPlaying == false)
		Audio.StopAll()
		Audio.SetMasterVolume(1.0)
	)", sol::script_pass_on_error);

	std::string err;
	if (!res.valid()) { sol::error e = res; err = e.what(); }
	INFO(err);
	REQUIRE(res.valid());

	audio.Update(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));

	// 3. SceneSerializer SnapshotObject / RestoreObject & SaveScene / LoadScene preserve AudioSource
	AudioSource* src = emitter->GetComponent<AudioSource>();
	REQUIRE(src != nullptr);
	src->SetPlayOnStart(false);

	std::string snap = SceneSerializer::SnapshotObject(emitter);
	GameObject* restored = new GameObject("RestoredSpeaker");
	scene.AddObject(restored);
	SceneSerializer::RestoreObject(restored, snap, &scene);

	AudioSource* restoredSrc = restored->GetComponent<AudioSource>();
	REQUIRE(restoredSrc != nullptr);
	CHECK(restoredSrc->GetClipPath() == wavPath);
	CHECK(restoredSrc->GetVolume() == doctest::Approx(0.75f));
	CHECK(restoredSrc->GetPitch() == doctest::Approx(1.25f));
	CHECK(restoredSrc->GetMinDistance() == doctest::Approx(2.0f));
	CHECK(restoredSrc->GetMaxDistance() == doctest::Approx(80.0f));
	CHECK(restoredSrc->IsSpatial() == true);
	CHECK(restoredSrc->IsLooping() == true);
	CHECK(restoredSrc->GetPlayOnStart() == false);

	// 4. ScriptApi metadata & ScriptAnalysis type inference on collision callbacks
	auto& reg = ScriptApi::Registry::Get();
	CHECK(reg.FindType("Physics") != nullptr);
	CHECK(reg.FindType("RaycastHit") != nullptr);
	CHECK(reg.FindType("Audio") != nullptr);
	CHECK(reg.FindType("AudioSource") != nullptr);

	const std::string cbCode = R"LUA(
		function OnCollisionEnter(other, hit)
			local n = other.name
			local p = hit.point
			local d = hit.distance
		end
		function OnTriggerEnter(other)
			other:SetVisible(false)
		end
	)LUA";
	ScriptAnalysis::DocumentModel docModel;
	docModel.Build(cbCode, nullptr);
	CHECK(docModel.InferVariable("other", 2) == "GameObject");
	CHECK(docModel.InferVariable("hit", 2) == "RaycastHit");
	auto analysis = ScriptAnalysis::Compile(cbCode, "cb_test.lua", docModel);
	CHECK(analysis.errors == 0);
	CHECK(analysis.warnings == 0);

	audio.StopAll();
	ResourceHandle::ClearAudioCache();
	std::error_code ec;
	std::filesystem::remove(wavPath, ec);
}



#endif // RUN_UNIT_TESTS

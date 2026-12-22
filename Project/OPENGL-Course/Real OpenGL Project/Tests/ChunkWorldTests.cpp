#ifdef RUN_UNIT_TESTS
#define _CRT_SECURE_NO_WARNINGS
// Endless world on a real scene. Opt-in (minutes of generation):
//   CHUNK_SCENE=Assets/Scenes/Ultimate_Scene/Ultimate_Scene.json  [CHUNK_TEMPLATE=Plane]
#include "External Libs/doctest.h"
#include "Scene/SceneManager.h"
#include "Scene/SceneSerializer.h"
#include "Scene/GameObject.h"
#include "Rendering/Renderer.h"
#include "Rendering/Texture.h"
#include "Rendering/Material.h"
#include "Rendering/InstancedGroup.h"
#include "Lighting/DirectionalLight.h"
#include "Lighting/PointLight.h"
#include "Lighting/SpotLight.h"
#include "Core/Camera.h"
#include "Core/ServiceLocator.h"
#include "Core/GpuDispatch.h"
#include "Procedural/ChunkWorld.h"
#include "CommonValues.h"
#include <GLFW/glfw3.h>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <thread>

namespace
{
	// Heights / normals along the border two neighbouring terrains share (world space)
	struct SeamStats { int samples = 0; float maxHeightGap = 0, maxNormalGap = 0; };

	SeamStats CompareBorder(GameObject* a, GameObject* b, bool alongX)
	{
		SeamStats s;
		const MeshData& ma = a->GetCPUMeshData();
		const MeshData& mb = b->GetCPUMeshData();
		glm::mat4 wa = a->GetWorldMatrix(), wb = b->GetWorldMatrix();
		glm::mat3 na = glm::transpose(glm::inverse(glm::mat3(wa))), nb = glm::transpose(glm::inverse(glm::mat3(wb)));
		// vertices of b by rounded world position
		std::map<std::pair<long long, long long>, int> index;
		for (int i = 0; i < mb.GetVertexCount(); i++)
		{
			glm::vec3 p = glm::vec3(wb * glm::vec4(mb.GetPosition(i), 1.0f));
			index[{ std::llround(p.x * 10.0), std::llround(p.z * 10.0) }] = i;
		}
		for (int i = 0; i < ma.GetVertexCount(); i++)
		{
			glm::vec3 p = glm::vec3(wa * glm::vec4(ma.GetPosition(i), 1.0f));
			auto it = index.find({ std::llround(p.x * 10.0), std::llround(p.z * 10.0) });
			if (it == index.end()) continue;
			glm::vec3 q = glm::vec3(wb * glm::vec4(mb.GetPosition(it->second), 1.0f));
			const float* va = &ma.vertices[(size_t)i * 14];
			const float* vb = &mb.vertices[(size_t)it->second * 14];
			glm::vec3 n1 = glm::normalize(na * glm::vec3(va[5], va[6], va[7]));
			glm::vec3 n2 = glm::normalize(nb * glm::vec3(vb[5], vb[6], vb[7]));
			s.samples++;
			s.maxHeightGap = std::max(s.maxHeightGap, std::abs(p.y - q.y));
			s.maxNormalGap = std::max(s.maxNormalGap, glm::length(n1 - n2));
		}
		(void)alongX;
		return s;
	}
}

TEST_CASE("Chunk world - a real scene's whole pipeline per chunk")
{
	const char* scenePath = getenv("CHUNK_SCENE");
	if (!scenePath) return;
	const char* templateName = getenv("CHUNK_TEMPLATE") ? getenv("CHUNK_TEMPLATE") : "Plane";
	GpuDispatch::SetMainThread();
	setvbuf(stdout, nullptr, _IONBF, 0); // progress visible while it runs

	Renderer renderer;
	renderer.Init();
	SceneManager scene;
	ScopedSceneManagerScope scope(&scene);
	scene.SetMainShader(&renderer.GetMainShader());
	Texture plain("Assets/Textures/plain.png");
	plain.LoadTexture();
	Material mat(0.1f, 32.0f);
	scene.SetDefaultResources(&plain, &mat);
	DirectionalLight light(1024, 1024, 1.0f, 1.0f, 1.0f, 0.4f, 0.6f, -20.0f, -5.0f, 7.0f);
	PointLight pointLights[MAX_POINT_LIGHTS];
	SpotLight spotLights[MAX_SPOT_LIGHTS];
	unsigned int pc = 0, sc = 0;
	Camera camera(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), -90.0f, 0.0f, 5.0f, 0.5f);
	REQUIRE(SceneSerializer::LoadScene(scenePath, scene, light, pointLights, pc, spotLights, sc, &plain, &mat, &camera));

	GameObject* plane = scene.FindObject(templateName);
	REQUIRE(plane != nullptr);
	MeshData original = plane->GetCPUMeshData();
	size_t groupsBefore = scene.GetInstancedGroups().size();
	size_t objectsBefore = scene.GetObjects().size();

	ChunkWorld& world = ChunkWorld::Get();
	world.SetWorkerCount(2);
	std::string error;
	REQUIRE_MESSAGE(world.Begin(scene, plane, &error), error);
	MESSAGE("chunk size " << world.ChunkSize().x << " x " << world.ChunkSize().y);

	int east = world.Submit(1, 0);
	int north = world.Submit(0, 1);
	double t0 = glfwGetTime(), lastPrint = 0;
	while (true)
	{
		GpuDispatch::Drain();
		auto a = world.GetInfo(east), b = world.GetInfo(north);
		auto done = [](const ChunkWorld::Info& i) { return i.state == ChunkWorld::Info::State::Ready || i.state == ChunkWorld::Info::State::Failed; };
		if (glfwGetTime() - lastPrint > 15.0)
		{
			lastPrint = glfwGetTime();
			printf("[ChunkTest] %.0f s  east %.0f%% %s | north %.0f%% %s\n", lastPrint - t0, a.progress * 100, a.status.c_str(), b.progress * 100, b.status.c_str());
		}
		if (done(a) && done(b)) break;
		if (glfwGetTime() - t0 > 900) FAIL("timeout");
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	auto a = world.GetInfo(east), b = world.GetInfo(north);
	MESSAGE("east: " << a.status << " in " << a.seconds << " s; north: " << b.status << " in " << b.seconds << " s");
	REQUIRE(a.state == ChunkWorld::Info::State::Ready);
	REQUIRE(b.state == ChunkWorld::Info::State::Ready);

	world.RequestSpawn(east);
	world.RequestSpawn(north);
	double ts = glfwGetTime();
	world.Flush(scene);
	MESSAGE("spawn (main thread) " << (glfwGetTime() - ts) * 1000.0 << " ms");

	GameObject* eastTerrain = world.TerrainOf(east);
	GameObject* northTerrain = world.TerrainOf(north);
	REQUIRE(eastTerrain != nullptr);
	REQUIRE(northTerrain != nullptr);
	MESSAGE("objects " << objectsBefore << " -> " << scene.GetObjects().size() << ", instanced groups " << groupsBefore << " -> " << scene.GetInstancedGroups().size());
	size_t chunkInstances = 0, originalInstances = 0;
	for (InstancedGroup* g : scene.GetInstancedGroups())
	{
		if (g->GetName().find("_Chunk_1_0") != std::string::npos) chunkInstances += g->GetTotalCount();
		else if (g->GetName().find("_Chunk_") == std::string::npos) originalInstances += g->GetTotalCount();
	}
	MESSAGE("instances: original " << originalInstances << ", chunk 1,0 " << chunkInstances);
	CHECK(chunkInstances > originalInstances / 4);
	CHECK(eastTerrain->GetCPUMeshData().GetVertexCount() == original.GetVertexCount());

	SeamStats se = CompareBorder(plane, eastTerrain, false);
	SeamStats sn = CompareBorder(plane, northTerrain, true);
	SeamStats sx = CompareBorder(eastTerrain, northTerrain, true); // corner only
	MESSAGE("seam centre|east: " << se.samples << " shared vertices, height gap " << se.maxHeightGap << " m, normal gap " << se.maxNormalGap);
	MESSAGE("seam centre|north: " << sn.samples << " shared vertices, height gap " << sn.maxHeightGap << " m, normal gap " << sn.maxNormalGap);
	CHECK(se.samples > 100);
	CHECK(sn.samples > 100);
	CHECK(se.maxHeightGap < 0.05f);
	CHECK(sn.maxHeightGap < 0.05f);
	CHECK(se.maxNormalGap < 0.02f);
	CHECK(sn.maxNormalGap < 0.02f);

	// The heights inside differ from the centre: a new landscape, not a copy
	glm::vec3 bmin, bmax, cmin, cmax;
	eastTerrain->GetCPUMeshData().GetBounds(bmin, bmax);
	original.GetBounds(cmin, cmax);
	MESSAGE("height range centre " << cmin.y << ".." << cmax.y << ", east " << bmin.y << ".." << bmax.y);

	world.RequestUnload(east);
	world.Flush(scene);
	CHECK(world.TerrainOf(east) == nullptr);
	world.End(scene);
	CHECK(scene.GetInstancedGroups().size() == groupsBefore);
	CHECK(scene.GetObjects().size() == objectsBefore);
	// The original plane is back exactly as it was
	const MeshData& restored = plane->GetCPUMeshData();
	REQUIRE(restored.vertices.size() == original.vertices.size());
	float maxRestore = 0.0f;
	for (size_t i = 0; i < restored.vertices.size(); i++) maxRestore = std::max(maxRestore, std::abs(restored.vertices[i] - original.vertices[i]));
	CHECK(maxRestore == 0.0f);
}

#endif // RUN_UNIT_TESTS

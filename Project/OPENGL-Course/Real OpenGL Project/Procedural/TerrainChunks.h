#pragma once

#include "Rendering/MeshData.h"
#include <glm/glm.hpp>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

class GameObject;
class SceneManager;

/**
 * @file TerrainChunks.h
 * @brief Infinite terrain made of chunks that continue a terrain plane seamlessly.
 *
 * A terrain plane displaced by Perlin Noise samples the noise at its normalized position
 * (0..1 across the mesh) plus an offset. Chunk (x, z) is the same plane moved by x / z plane
 * widths with the noise offset moved by x / z: heights, normals and UVs continue across chunk
 * borders. Normals come from the height function itself (not from the triangles), so the
 * shading matches on both sides of a border too. A skirt around each chunk hides cracks where
 * neighbours have a different vertex density (e.g. next to an eroded, higher resolution centre).
 *
 * Meshes are built on a worker thread; the main thread only uploads them (SpawnChunk).
 */
struct TerrainChunkRequest
{
	int chunkX = 0, chunkZ = 0;
	int resolution = 257;                          // vertices per side
	glm::vec2 localMin = glm::vec2(-1.0f);         // template mesh extent on X / Z (local units)
	glm::vec2 localMax = glm::vec2(1.0f);
	// Perlin Noise node parameters (same meaning)
	float amplitude = 400.0f;
	float frequency = 0.5f;
	int octaves = 8;
	float persistence = 0.45f;
	bool ridged = true;
	int seed = 42;
	float offsetX = 0.0f, offsetZ = 0.0f;          // the template's own offset (chunk 0, 0)
	float skirtDepth = 20.0f;                      // local units below the border
};

class TerrainChunks
{
public:
	static TerrainChunks& Get();

	// Synchronous build (worker thread, tests)
	static MeshData Build(const TerrainChunkRequest& request);

	// Queue a build; returns a job id (> 0)
	int Submit(const TerrainChunkRequest& request);
	enum class State { Unknown, Pending, Ready };
	State GetState(int id);
	// Moves the finished mesh out (false if not ready); the job is forgotten afterwards
	bool Take(int id, MeshData& out);
	void Cancel(int id);
	void CancelAll();
	int PendingCount();

	// Main thread: creates the chunk object next to 'templateObject' (its material, texture
	// layers, scale), optionally with a static mesh collider. Not saved with the scene.
	static GameObject* SpawnChunk(SceneManager& scene, GameObject* templateObject, const TerrainChunkRequest& request,
		const MeshData& mesh, const std::string& name, bool collider, bool addToScene = true);

	// World-space size of one chunk of 'templateObject' (its mesh extent times its scale)
	static glm::vec2 ChunkSize(GameObject* templateObject);
	static void TemplateExtent(GameObject* templateObject, glm::vec2& localMin, glm::vec2& localMax);

	~TerrainChunks();

private:
	TerrainChunks() = default;
	void EnsureWorker();
	void WorkerLoop();

	struct Job
	{
		TerrainChunkRequest request;
		MeshData mesh;
		bool done = false;
	};

	std::mutex m_Mutex;
	std::condition_variable m_Wake;
	std::deque<int> m_Queue;
	std::map<int, Job> m_Jobs;
	int m_NextId = 1;
	std::thread m_Worker;
	std::atomic<bool> m_Stop{ false };
};

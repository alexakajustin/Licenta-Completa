#pragma once

#include "Rendering/MeshData.h"
#include "Procedural/WorldRivers.h"
#include "Procedural/RiverNode.h"
#include "Simulation/JoltCommon.h"
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <glm/glm.hpp>

class SceneManager;
class GameObject;
class InstancedGroup;
class Texture;
class Material;
class PerlinNoiseGenerator;

/**
 * @file ChunkWorld.h
 * @brief An endless world: the scene's whole procedural pipeline, run again for every chunk.
 *
 * The scene's terrain object (the "template", e.g. Ultimate Scene's Plane) is chunk 0, 0. Chunk
 * (x, z) is the same object moved by x / z of its widths, and every Node Editor tab (terrain,
 * river, erosion, forests, grass...) runs for it exactly as for the original: the Perlin Noise
 * offset moves by x / z so the landscape continues, the other seeds change so chunks don't repeat.
 *
 * Each chunk runs on a worker thread in a private sandbox scene: its own copy of the template plus
 * the scene's model objects the graphs read (borrowed, read-only), and fresh copies of the graphs.
 * GL work the nodes do (mesh / instance buffers) is marshalled to the main thread (GpuDispatch).
 * The finished chunk's objects and instanced groups then move into the real scene ("_Chunk_x_z").
 *
 * Borders: river and erosion are simulated per chunk, so near the border every chunk is brought
 * back to one shared profile (the noise, lowered like the original plane's border). Neighbours then
 * meet exactly - heights and normals - while the inside of each chunk is the pipeline's own result.
 * The original plane gets the same border treatment while the world streams (restored afterwards).
 */
class ChunkWorld
{
public:
	static ChunkWorld& Get();

	struct Info
	{
		enum class State { Unknown, Queued, Running, Ready, Failed, Spawned, Cancelled } state = State::Unknown;
		int x = 0, z = 0;
		float progress = 0.0f;   // 0..1
		std::string status;      // what runs now / the error
		double seconds = 0.0;    // generation time so far
	};

	// Starts a world around 'templateObject' (idempotent). Snapshots the graphs, treats the original
	// plane's border. False if the template is unusable.
	bool Begin(SceneManager& scene, GameObject* templateObject, std::string* error = nullptr);
	bool Active() const { return m_Active; }
	GameObject* Template() const { return m_Template; }
	glm::vec2 ChunkSize() const { return m_ChunkSize; }

	int Submit(int x, int z);        // job id (> 0), 0 if no world
	Info GetInfo(int id);
	void Cancel(int id);
	void RequestSpawn(int id);       // moved into the scene at the next Flush
	void RequestUnload(int id);      // removed from the scene at the next Flush
	GameObject* TerrainOf(int id);   // the chunk's terrain object once spawned
	int Pending();                   // queued + running

	// Main thread, once per frame (after scripts): spawns / unloads / disposes finished jobs
	void Flush(SceneManager& scene);

	// Ends the world: cancels jobs, removes every chunk, restores the original plane
	void End(SceneManager& scene);

	void SetWorkerCount(int count);
	// Rivers continue from chunk to chunk: one network for the whole world (WorldRivers), carved
	// into every chunk after its erosion (the River node of each chunk then passes its terrain
	// through). The original plane is regenerated the same way while the world runs (its own
	// rivers knew nothing of its neighbours) and comes back at End. On by default when the scene's
	// graphs have a River node; takes effect at the next Begin.
	void SetWorldRivers(bool on) { m_WorldRiversWanted = on; }
	bool WorldRiversActive() const { return m_WorldRiversOn; }
	WorldRivers& Rivers() { return m_Rivers; }
	int WorkerCount() const { return m_WorkerCount; }

	~ChunkWorld();

	// Border profile (public for tests)
	struct Noise
	{
		bool valid = false;
		float amplitude = 0, frequency = 0, persistence = 0, offsetX = 0, offsetZ = 0;
		int octaves = 1, seed = 0;
		bool ridged = false;
	};
	static void BlendBorder(MeshData& mesh, const Noise& noise, int chunkX, int chunkZ, glm::vec2 localMin, glm::vec2 localMax,
		float scaleY, float edgeLowering, float bandWidth, bool offsetUVs);
	static float MeasureEdgeLowering(const MeshData& mesh, const Noise& noise, glm::vec2 localMin, glm::vec2 localMax, float scaleY);

private:
	ChunkWorld() = default;

	struct Job
	{
		int id = 0, x = 0, z = 0;
		Info::State state = Info::State::Queued;
		std::atomic<bool> cancel{ false };
		std::atomic<float> progress{ 0.0f };
		std::string status;
		double started = 0.0, seconds = 0.0;
		std::unique_ptr<SceneManager> sandbox;
		GameObject* terrain = nullptr;      // in the sandbox, then in the scene
		JPH::ShapeRefC collider;
		bool spawnRequested = false, unloadRequested = false;
		std::vector<GameObject*> objects;   // in the real scene once spawned
		std::vector<std::string> groups;
		bool origin = false;                // Chunk 0, 0 standing in for the original plane
	};

	void WorkerLoop();
	void RunJob(Job& job);
	void Spawn(SceneManager& scene, Job& job);
	void Unload(SceneManager& scene, Job& job);
	void DisposeSandbox(Job& job);
	void StopWorkers();
	void ApplyWorldRivers(Job& job, GameObject* terrain, MeshData& md, SceneManager& sandbox);
	void HideOrigin(SceneManager& scene);
	void RestoreOrigin(SceneManager& scene);

	// Session (main thread snapshot, read-only for workers)
	bool m_Active = false;
	GameObject* m_Template = nullptr;
	std::string m_TemplateName;
	glm::vec3 m_TemplatePos{ 0 }, m_TemplateRot{ 0 }, m_TemplateScale{ 1 };
	glm::vec2 m_LocalMin{ -1 }, m_LocalMax{ 1 }, m_ChunkSize{ 0 };
	std::vector<std::pair<std::string, std::string>> m_Tabs;   // name, serialized graph
	std::map<std::string, GameObject*> m_Borrowed;             // model objects the graphs read
	Texture* m_DefaultTexture = nullptr;
	Material* m_DefaultMaterial = nullptr;
	Noise m_Noise;
	float m_EdgeLowering = 0.0f;
	float m_BandWidth = 0.06f;
	bool m_TemplateCollider = false;
	MeshData m_TemplateBackup;
	bool m_TemplateTouched = false;
	// World rivers
	WorldRivers m_Rivers;
	bool m_WorldRiversWanted = true, m_WorldRiversOn = false;
	RiverNode::ApplyParams m_RiverApply;
	float m_LakeDig = 4.0f;
	std::string m_RiverWaterName, m_LakeWaterName;
	std::shared_ptr<PerlinNoiseGenerator> m_WorldNoise;
	std::vector<std::string> m_OriginObjectNames, m_OriginGroupNames; // What the graphs made for the original plane
	std::vector<GameObject*> m_HiddenObjects;
	std::vector<InstancedGroup*> m_HiddenGroups;
	bool m_TemplateHidden = false;

	std::mutex m_Mutex;
	std::condition_variable m_Wake;
	std::deque<int> m_Queue;
	std::map<int, std::unique_ptr<Job>> m_Jobs;
	int m_NextId = 1;
	std::vector<std::thread> m_Workers;
	std::atomic<bool> m_Stop{ false };
	int m_WorkerCount = 3;
};

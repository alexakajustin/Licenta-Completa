#include "Procedural/TerrainChunks.h"
#include "Procedural/PerlinNoiseGenerator.h"
#include "Scene/GameObject.h"
#include "Scene/SceneManager.h"
#include "Scene/MeshCollider.h"
#include "Scene/RigidBody.h"
#include "Rendering/Mesh.h"

#include <algorithm>
#include <cmath>
#include <vector>

TerrainChunks& TerrainChunks::Get()
{
	static TerrainChunks instance;
	return instance;
}

TerrainChunks::~TerrainChunks()
{
	m_Stop = true;
	m_Wake.notify_all();
	if (m_Worker.joinable()) m_Worker.join();
}

// =========================================================================
// Mesh
// =========================================================================

MeshData TerrainChunks::Build(const TerrainChunkRequest& r)
{
	const int n = std::max(2, r.resolution);
	const glm::vec2 range = glm::max(r.localMax - r.localMin, glm::vec2(1e-4f));

	PerlinNoiseGenerator noise;
	noise.SetAmplitude(r.amplitude);
	noise.SetFrequency(r.frequency);
	noise.SetOctaves(r.octaves);
	noise.SetPersistence(r.persistence);
	noise.SetRidged(r.ridged);
	noise.SetSeed(r.seed);
	noise.SetOffset(r.offsetX + (float)r.chunkX, r.offsetZ + (float)r.chunkZ);

	// Heights on the grid plus a one-vertex apron, so border normals see both sides
	const int g = n + 2;
	std::vector<float> h((size_t)g * g);
	const float step = 1.0f / (float)(n - 1);
	{
		unsigned threads = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
		std::vector<std::thread> pool;
		for (unsigned t = 0; t < threads; t++)
		{
			pool.emplace_back([&, t]() {
				for (int z = (int)t; z < g; z += (int)threads)
					for (int x = 0; x < g; x++)
						h[(size_t)z * g + x] = noise.HeightAt((x - 1) * step, (z - 1) * step);
			});
		}
		for (auto& th : pool) th.join();
	}
	auto H = [&](int x, int z) { return h[(size_t)(z + 1) * g + (x + 1)]; };

	MeshData data;
	data.vertices.reserve((size_t)(n * n + 8 * n) * 14);
	data.indices.reserve((size_t)(n - 1) * (n - 1) * 6 + (size_t)n * 48);

	// Local-space spacing of the grid (normals in local space, like the Perlin node's)
	const float dx = range.x * step, dz = range.y * step;
	for (int z = 0; z < n; z++)
	{
		for (int x = 0; x < n; x++)
		{
			float u = x * step, v = z * step;
			float px = r.localMin.x + u * range.x;
			float pz = r.localMin.y + v * range.y;
			glm::vec3 normal = glm::normalize(glm::vec3(-(H(x + 1, z) - H(x - 1, z)) / (2.0f * dx), 1.0f, -(H(x, z + 1) - H(x, z - 1)) / (2.0f * dz)));
			glm::vec3 tangent = glm::normalize(glm::vec3(1.0f, 0.0f, 0.0f) - normal * normal.x);
			glm::vec3 bitangent = glm::cross(tangent, normal); // flat: (0, 0, 1) like the plane primitive
			// UVs continue across chunks (chunk x + local u), like one big plane
			data.AddVertex(px, H(x, z), pz, (float)r.chunkX + u, (float)r.chunkZ + v,
				normal.x, normal.y, normal.z, tangent.x, tangent.y, tangent.z, bitangent.x, bitangent.y, bitangent.z);
		}
	}
	for (int z = 0; z < n - 1; z++)
	{
		for (int x = 0; x < n - 1; x++)
		{
			unsigned tl = z * n + x, tr = tl + 1, bl = (z + 1) * n + x, br = bl + 1;
			data.AddTriangle(tl, bl, tr);
			data.AddTriangle(tr, bl, br);
		}
	}

	// Skirt: each border edge gets a strip hanging below it (both windings: seen from any side)
	if (r.skirtDepth > 0.0f)
	{
		auto skirt = [&](auto borderIndex) {
			unsigned first = (unsigned)data.GetVertexCount();
			for (int i = 0; i < n; i++)
			{
				unsigned src = borderIndex(i);
				const float* s = &data.vertices[(size_t)src * 14];
				float vtx[14];
				std::copy(s, s + 14, vtx);
				vtx[1] -= r.skirtDepth;
				data.AddVertex(vtx[0], vtx[1], vtx[2], vtx[3], vtx[4], vtx[5], vtx[6], vtx[7], vtx[8], vtx[9], vtx[10], vtx[11], vtx[12], vtx[13]);
			}
			for (int i = 0; i < n - 1; i++)
			{
				unsigned a = borderIndex(i), b = borderIndex(i + 1), c = first + i, d = first + i + 1;
				data.AddTriangle(a, c, b); data.AddTriangle(b, c, d);
				data.AddTriangle(a, b, c); data.AddTriangle(b, d, c);
			}
		};
		skirt([&](int i) { return (unsigned)i; });                         // z = 0
		skirt([&](int i) { return (unsigned)((n - 1) * n + i); });         // z = max
		skirt([&](int i) { return (unsigned)(i * n); });                   // x = 0
		skirt([&](int i) { return (unsigned)(i * n + n - 1); });           // x = max
	}
	return data;
}

// =========================================================================
// Jobs
// =========================================================================

void TerrainChunks::EnsureWorker()
{
	if (!m_Worker.joinable()) m_Worker = std::thread(&TerrainChunks::WorkerLoop, this);
}

void TerrainChunks::WorkerLoop()
{
	while (true)
	{
		int id = 0;
		TerrainChunkRequest request;
		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			m_Wake.wait(lock, [this] { return m_Stop || !m_Queue.empty(); });
			if (m_Stop) return;
			id = m_Queue.front();
			m_Queue.pop_front();
			auto it = m_Jobs.find(id);
			if (it == m_Jobs.end()) continue; // cancelled
			request = it->second.request;
		}
		MeshData mesh = Build(request);
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto it = m_Jobs.find(id);
		if (it == m_Jobs.end()) continue; // cancelled while building
		it->second.mesh = std::move(mesh);
		it->second.done = true;
	}
}

int TerrainChunks::Submit(const TerrainChunkRequest& request)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	EnsureWorker();
	int id = m_NextId++;
	m_Jobs[id].request = request;
	m_Queue.push_back(id);
	m_Wake.notify_one();
	return id;
}

TerrainChunks::State TerrainChunks::GetState(int id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_Jobs.find(id);
	if (it == m_Jobs.end()) return State::Unknown;
	return it->second.done ? State::Ready : State::Pending;
}

bool TerrainChunks::Take(int id, MeshData& out)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_Jobs.find(id);
	if (it == m_Jobs.end() || !it->second.done) return false;
	out = std::move(it->second.mesh);
	m_Jobs.erase(it);
	return true;
}

void TerrainChunks::Cancel(int id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Jobs.erase(id);
	m_Queue.erase(std::remove(m_Queue.begin(), m_Queue.end(), id), m_Queue.end());
}

void TerrainChunks::CancelAll()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Jobs.clear();
	m_Queue.clear();
}

int TerrainChunks::PendingCount()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	int n = 0;
	for (const auto& j : m_Jobs) if (!j.second.done) n++;
	return n;
}

// =========================================================================
// Scene
// =========================================================================

void TerrainChunks::TemplateExtent(GameObject* templateObject, glm::vec2& localMin, glm::vec2& localMax)
{
	localMin = glm::vec2(-1.0f);
	localMax = glm::vec2(1.0f);
	if (!templateObject) return;
	const MeshData& md = templateObject->GetCPUMeshData();
	if (md.GetVertexCount() == 0) return; // primitive plane: -1..1
	glm::vec3 bmin, bmax;
	md.GetBounds(bmin, bmax);
	localMin = glm::vec2(bmin.x, bmin.z);
	localMax = glm::vec2(bmax.x, bmax.z);
}

glm::vec2 TerrainChunks::ChunkSize(GameObject* templateObject)
{
	glm::vec2 mn, mx;
	TemplateExtent(templateObject, mn, mx);
	glm::vec3 s = templateObject ? templateObject->GetTransform().GetScale() : glm::vec3(1.0f);
	return glm::vec2((mx.x - mn.x) * s.x, (mx.y - mn.y) * s.z);
}

GameObject* TerrainChunks::SpawnChunk(SceneManager& scene, GameObject* templateObject, const TerrainChunkRequest& request,
	const MeshData& mesh, const std::string& name, bool collider, bool addToScene)
{
	GameObject* obj = new GameObject(name);
	obj->SetSaveInScene(false); // streamed content: regenerated, never written to the scene file

	glm::vec3 position(0.0f), rotation(0.0f), scale(1.0f);
	if (templateObject)
	{
		const Transform& t = templateObject->GetTransform();
		position = t.GetPosition();
		rotation = t.GetRotation();
		scale = t.GetScale();
	}
	glm::vec2 range = request.localMax - request.localMin;
	position += glm::vec3(request.chunkX * range.x * scale.x, 0.0f, request.chunkZ * range.y * scale.z);
	obj->GetTransform().SetPosition(position);
	obj->GetTransform().SetRotation(rotation);
	obj->GetTransform().SetScale(scale);

	Mesh* gpu = mesh.ToMesh();
	glm::vec3 bmin, bmax;
	mesh.GetBounds(bmin, bmax);
	if (gpu) gpu->SetBounds(bmin, bmax);
	obj->SetMesh(gpu);
	obj->SetCPUMeshData(mesh);

	// Look like the template
	if (templateObject)
	{
		obj->SetMaterial(templateObject->GetMaterial());
		obj->SetTexture(templateObject->GetTexture());
		obj->SetNormalMap(templateObject->GetNormalMap());
		for (const TextureLayer& layer : templateObject->GetTextureLayers()) obj->AddTextureLayer(layer);
		obj->SetUseTessellation(templateObject->GetUseTessellation());
		obj->SetTessLevel(templateObject->GetTessLevel());
		obj->SetTessDistance(templateObject->GetTessDistance());
		obj->SetTessDisplacementScale(templateObject->GetTessDisplacementScale());
		obj->SetTessDisplacementBias(templateObject->GetTessDisplacementBias());
	}

	if (addToScene) scene.AddObject(obj);
	if (collider)
	{
		// Static from the start: a mesh shape must never become a dynamic body (AddComponent
		// would create the body as Dynamic before SetType could run)
		obj->AddComponent<MeshCollider>();
		auto body = std::make_unique<RigidBody>(obj);
		body->SetType(RigidBody::BodyType::Static);
		RigidBody* rb = body.get();
		std::vector<std::unique_ptr<Component>> comps;
		comps.push_back(std::move(body));
		obj->AttachComponents(comps);
		rb->Start();
	}
	return obj;
}

#include "Procedural/ChunkWorld.h"
#include "Procedural/LandscapeErosionNode.h"
#include "Procedural/PerlinNoiseGenerator.h"
#include "Core/GpuDispatch.h"
#include "Nodes/NodeGraph.h"
#include "Nodes/NodeRandom.h"
#include "Scene/SceneManager.h"
#include "Scene/GameObject.h"
#include "Scene/MeshCollider.h"
#include "Scene/RigidBody.h"
#include "Simulation/PhysicsSystem.h"
#include "Rendering/Mesh.h"
#include "Rendering/InstancedGroup.h"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>
#include "Rendering/Material.h"

namespace
{
	struct ChunkCancelled {};

	double Now() { return glfwGetTime(); }

	PerlinNoiseGenerator MakeNoise(const ChunkWorld::Noise& n, int cx, int cz)
	{
		PerlinNoiseGenerator gen;
		gen.SetAmplitude(n.amplitude);
		gen.SetFrequency(n.frequency);
		gen.SetOctaves(n.octaves);
		gen.SetPersistence(n.persistence);
		gen.SetRidged(n.ridged);
		gen.SetSeed(n.seed);
		gen.SetOffset(n.offsetX + (float)cx, n.offsetZ + (float)cz);
		return gen;
	}

	template <typename T>
	T* ParamTarget(GraphNode* node, const std::string& key)
	{
		NodeParam* p = node->FindParam(key);
		return p ? static_cast<T*>(p->target) : nullptr;
	}

	// Rebuild a mesh's GPU buffers from its CPU data (any thread: GL goes through GpuDispatch)
	void Upload(GameObject* obj, MeshData& md)
	{
		glm::vec3 bmin, bmax;
		md.GetBounds(bmin, bmax);
		if (obj->GetMesh())
			obj->GetMesh()->CreateMesh(md.vertices.data(), md.indices.data(), (unsigned int)md.vertices.size(), (unsigned int)md.indices.size());
		else
			obj->SetMesh(md.ToMesh());
		if (obj->GetMesh()) obj->GetMesh()->SetBounds(bmin, bmax);
		obj->SetCPUMeshData(md);
	}

	void AddStaticCollider(GameObject* obj, JPH::ShapeRefC shape)
	{
		if (!obj->GetComponent<MeshCollider>()) obj->AddComponent<MeshCollider>();
		auto body = std::make_unique<RigidBody>(obj);
		body->SetType(RigidBody::BodyType::Static);
		if (shape) body->SetPrebuiltShape(shape);
		RigidBody* rb = body.get();
		std::vector<std::unique_ptr<Component>> comps;
		comps.push_back(std::move(body));
		obj->AttachComponents(comps);
		rb->Start();
	}
}

ChunkWorld& ChunkWorld::Get()
{
	static ChunkWorld instance;
	return instance;
}

ChunkWorld::~ChunkWorld()
{
	m_Stop = true;
	m_Wake.notify_all();
	for (auto& w : m_Workers) if (w.joinable()) w.detach(); // process exit: the GL thread is gone
}

// =========================================================================
// Borders
// =========================================================================

float ChunkWorld::MeasureEdgeLowering(const MeshData& mesh, const Noise& noise, glm::vec2 localMin, glm::vec2 localMax, float scaleY)
{
	if (!noise.valid) return 0.0f;
	PerlinNoiseGenerator gen = MakeNoise(noise, 0, 0);
	glm::vec2 range = glm::max(localMax - localMin, glm::vec2(1e-6f));
	int count = mesh.GetVertexCount();
	int g = (int)std::lround(std::sqrt((double)count));
	float edge = g > 1 ? 0.5f / (float)(g - 1) : 1e-3f;
	std::vector<float> diffs;
	for (int i = 0; i < count; i++)
	{
		const float* v = &mesh.vertices[(size_t)i * 14];
		float nx = (v[0] - localMin.x) / range.x, nz = (v[2] - localMin.y) / range.y;
		float d = std::min(std::min(nx, 1.0f - nx), std::min(nz, 1.0f - nz));
		if (d < edge) diffs.push_back(gen.HeightAt(nx, nz) / scaleY - v[1]);
	}
	if (diffs.empty()) return 0.0f;
	std::nth_element(diffs.begin(), diffs.begin() + diffs.size() / 2, diffs.end());
	return diffs[diffs.size() / 2]; // median: a river leaving the map doesn't move it
}

void ChunkWorld::BlendBorder(MeshData& mesh, const Noise& noise, int cx, int cz, glm::vec2 localMin, glm::vec2 localMax,
	float scaleY, float edgeLowering, float band, bool offsetUVs)
{
	if (!noise.valid) return;
	PerlinNoiseGenerator gen = MakeNoise(noise, cx, cz);
	const glm::vec2 range = glm::max(localMax - localMin, glm::vec2(1e-6f));
	auto target = [&](float nx, float nz) { return gen.HeightAt(nx, nz) / scaleY - edgeLowering; };
	const int count = mesh.GetVertexCount();

	// Heights: back to the shared profile toward the border (smooth, 1 at the border, 0 at 'band')
	for (int i = 0; i < count; i++)
	{
		float* v = &mesh.vertices[(size_t)i * 14];
		float nx = (v[0] - localMin.x) / range.x, nz = (v[2] - localMin.y) / range.y;
		float d = std::min(std::min(nx, 1.0f - nx), std::min(nz, 1.0f - nz));
		if (d < band)
		{
			float t = std::clamp(d / band, 0.0f, 1.0f);
			float w = 1.0f - t * t * (3.0f - 2.0f * t);
			v[1] = v[1] + (target(nx, nz) - v[1]) * w;
		}
		if (offsetUVs) { v[3] += (float)cx; v[4] += (float)cz; } // textures continue across chunks
	}

	// Normals in the band from the heights; beyond the border, the neighbour's heights there (the
	// shared profile): both sides of a border compute the same normals
	int g = (int)std::lround(std::sqrt((double)count));
	if (g < 3 || g * g != count) return;
	const float* v0 = &mesh.vertices[0];
	const float* v1 = &mesh.vertices[14];
	if (!(v1[0] > v0[0])) return; // not the plane's row-major layout
	const float step = 1.0f / (float)(g - 1);
	const float dx = range.x * step, dz = range.y * step;
	const int bandCells = (int)std::ceil(band / step) + 2;
	auto H = [&](int x, int z) -> float {
		if (x >= 0 && z >= 0 && x < g && z < g) return mesh.vertices[((size_t)z * g + x) * 14 + 1];
		return target(x * step, z * step);
	};
	for (int z = 0; z < g; z++)
	{
		for (int x = 0; x < g; x++)
		{
			if (std::min(std::min(x, g - 1 - x), std::min(z, g - 1 - z)) > bandCells) continue;
			float* v = &mesh.vertices[((size_t)z * g + x) * 14];
			glm::vec3 n = glm::normalize(glm::vec3(-(H(x + 1, z) - H(x - 1, z)) / (2.0f * dx), 1.0f, -(H(x, z + 1) - H(x, z - 1)) / (2.0f * dz)));
			glm::vec3 t = glm::vec3(v[8], v[9], v[10]);
			t = t - n * glm::dot(n, t);
			t = glm::length(t) > 1e-5f ? glm::normalize(t) : glm::vec3(1, 0, 0);
			glm::vec3 b = glm::cross(t, n);
			v[5] = n.x; v[6] = n.y; v[7] = n.z;
			v[8] = t.x; v[9] = t.y; v[10] = t.z;
			v[11] = b.x; v[12] = b.y; v[13] = b.z;
		}
	}
}

// =========================================================================
// Session
// =========================================================================

bool ChunkWorld::Begin(SceneManager& scene, GameObject* templateObject, std::string* error)
{
	auto fail = [&](const std::string& e) { if (error) *error = e; return false; };
	if (!templateObject) return fail("no template object");
	if (m_Active && m_Template == templateObject) return true;
	if (m_Active) End(scene);

	m_Template = templateObject;
	m_TemplateName = templateObject->GetName();
	const Transform& tr = templateObject->GetTransform();
	m_TemplatePos = tr.GetPosition();
	m_TemplateRot = tr.GetRotation();
	m_TemplateScale = tr.GetScale();
	m_LocalMin = glm::vec2(-1.0f);
	m_LocalMax = glm::vec2(1.0f);
	if (templateObject->HasCustomMesh() && templateObject->GetCPUMeshData().GetVertexCount() > 0)
	{
		glm::vec3 bmin, bmax;
		templateObject->GetCPUMeshData().GetBounds(bmin, bmax);
		m_LocalMin = glm::vec2(bmin.x, bmin.z);
		m_LocalMax = glm::vec2(bmax.x, bmax.z);
	}
	m_ChunkSize = glm::vec2((m_LocalMax.x - m_LocalMin.x) * m_TemplateScale.x, (m_LocalMax.y - m_LocalMin.y) * m_TemplateScale.z);
	if (m_ChunkSize.x <= 0.0f || m_ChunkSize.y <= 0.0f) return fail("the template has no size");
	m_TemplateCollider = templateObject->GetComponent<MeshCollider>() != nullptr;
	m_DefaultTexture = scene.GetDefaultTexture();
	m_DefaultMaterial = scene.GetDefaultMaterial();

	// Graphs, the noise that shapes the land, the objects the graphs read
	m_Tabs.clear();
	m_Borrowed.clear();
	m_Noise = Noise();
	std::set<std::string> referenced;
	for (auto& tab : scene.GetGraphTabs())
	{
		if (!tab.graph) continue;
		m_Tabs.push_back({ tab.name, tab.graph->Serialize().dump() });
		for (GraphNode* n : tab.graph->GetNodes())
		{
			if (!n) continue;
			for (auto& p : n->params)
				if (p.kind == NodeParam::Kind::Objects && p.target)
					for (const auto& name : *static_cast<std::vector<std::string>*>(p.target)) referenced.insert(name);
			if (n->type == "perlin_noise" && !m_Noise.valid)
			{
				m_Noise.valid = true;
				if (auto* f = ParamTarget<float>(n, "amplitude")) m_Noise.amplitude = *f;
				if (auto* f = ParamTarget<float>(n, "frequency")) m_Noise.frequency = *f;
				if (auto* f = ParamTarget<float>(n, "persistence")) m_Noise.persistence = *f;
				if (auto* f = ParamTarget<float>(n, "offsetX")) m_Noise.offsetX = *f;
				if (auto* f = ParamTarget<float>(n, "offsetZ")) m_Noise.offsetZ = *f;
				if (auto* i = ParamTarget<int>(n, "octaves")) m_Noise.octaves = *i;
				if (auto* i = ParamTarget<int>(n, "seed")) m_Noise.seed = *i;
				if (auto* b = ParamTarget<bool>(n, "ridged")) m_Noise.ridged = *b;
			}
		}
	}
	if (m_Tabs.empty()) return fail("the scene has no node graphs");
	for (const auto& name : referenced)
	{
		if (name == m_TemplateName) continue;
		if (GameObject* obj = scene.FindObject(name)) m_Borrowed[name] = obj;
	}

	// The original plane gets the shared border profile too (undone in End)
	m_EdgeLowering = 0.0f;
	m_TemplateTouched = false;
	if (m_Noise.valid && templateObject->HasCustomMesh())
	{
		const MeshData& md = templateObject->GetCPUMeshData();
		m_EdgeLowering = MeasureEdgeLowering(md, m_Noise, m_LocalMin, m_LocalMax, m_TemplateScale.y);
		m_TemplateBackup = md;
		MeshData blended = md;
		BlendBorder(blended, m_Noise, 0, 0, m_LocalMin, m_LocalMax, m_TemplateScale.y, m_EdgeLowering, m_BandWidth, false);
		Upload(templateObject, blended);
		if (RigidBody* rb = templateObject->GetComponent<RigidBody>()) rb->RecreateBody();
		m_TemplateTouched = true;
	}

	// What the graphs made for the original plane (stood in for by chunk 0, 0 with world rivers)
	m_OriginObjectNames.clear();
	m_OriginGroupNames.clear();
	RiverNode* river = nullptr;
	for (auto& tab : scene.GetGraphTabs())
	{
		if (!tab.graph) continue;
		for (GraphNode* n : tab.graph->GetNodes())
		{
			if (!n) continue;
			for (const auto& o : n->ownedObjects) if (o != m_TemplateName) m_OriginObjectNames.push_back(o);
			for (const auto& g : n->ownedGroups) m_OriginGroupNames.push_back(g);
			if (!river) river = dynamic_cast<RiverNode*>(n);
		}
	}

	// One river network for the whole world, on the land's shared profile (the noise, lowered
	// like the borders): every chunk carves the same rivers where it meets its neighbours
	m_WorldRiversOn = false;
	m_Rivers.Reset();
	if (m_WorldRiversWanted && river && m_Noise.valid && m_TemplateRot == glm::vec3(0.0f))
	{
		m_RiverApply = RiverNode::ApplyParams();
		m_RiverApply.lakeWaterOffset = river->GetLakeWaterOffset();
		m_RiverApply.smoothPasses = river->GetSmoothPasses();
		m_RiverApply.recomputeNormals = false;
		m_RiverApply.openEdges = true;
		m_LakeDig = river->GetLakeDepth();
		m_RiverWaterName = "River_Water_" + std::to_string(river->id);
		m_LakeWaterName = "Lake_Water_" + std::to_string(river->id);
		m_WorldNoise = std::make_shared<PerlinNoiseGenerator>(MakeNoise(m_Noise, 0, 0));
		auto noise = m_WorldNoise;
		const float x0 = m_TemplatePos.x + m_LocalMin.x * m_TemplateScale.x, z0 = m_TemplatePos.z + m_LocalMin.y * m_TemplateScale.z;
		const float sx = m_ChunkSize.x, sz = m_ChunkSize.y, sy = std::max(m_TemplateScale.y, 1e-6f), lower = m_EdgeLowering;
		WorldRivers::Settings rs;
		rs.baseWidth = river->GetBaseWidth();
		rs.baseDepth = river->GetBaseDepth();
		rs.seed = NodeRandom::Mix((uint64_t)(uint32_t)m_Noise.seed, 0x5249564552ull);
		// About as many springs per chunk as the River node makes on its terrain
		rs.springSpacing = std::sqrt(sx * sz * rs.springChance / (float)std::max(river->GetSpringCount(), 1));
		m_Rivers.Configure([noise, x0, z0, sx, sz, sy, lower](float x, float z) {
			return noise->HeightAt((x - x0) / sx, (z - z0) / sz) / sy - lower;
		}, rs);
		m_WorldRiversOn = true;
	}

	printf("[ChunkWorld] World around '%s': chunks %.0f x %.0f m, %d graphs, %d borrowed objects, border lowering %.2f%s\n",
		m_TemplateName.c_str(), m_ChunkSize.x, m_ChunkSize.y, (int)m_Tabs.size(), (int)m_Borrowed.size(), m_EdgeLowering,
		m_WorldRiversOn ? ", world rivers" : "");
	m_Active = true;
	// The original plane's stand-in, with the world's rivers (spawned as soon as it is ready)
	if (m_WorldRiversOn)
	{
		int id = Submit(0, 0);
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto it = m_Jobs.find(id);
		if (it != m_Jobs.end()) it->second->origin = true;
	}
	return true;
}

void ChunkWorld::SetWorkerCount(int count)
{
	m_WorkerCount = std::clamp(count, 1, 16);
}

// =========================================================================
// Jobs
// =========================================================================

int ChunkWorld::Submit(int x, int z)
{
	if (!m_Active) return 0;
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Stop = false;
	while ((int)m_Workers.size() < m_WorkerCount) m_Workers.emplace_back(&ChunkWorld::WorkerLoop, this);
	auto job = std::make_unique<Job>();
	int id = m_NextId++;
	job->id = id;
	job->x = x;
	job->z = z;
	job->status = "Queued";
	m_Jobs[id] = std::move(job);
	m_Queue.push_back(id);
	m_Wake.notify_one();
	return id;
}

void ChunkWorld::WorkerLoop()
{
	while (true)
	{
		Job* job = nullptr;
		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			m_Wake.wait(lock, [this] { return m_Stop || !m_Queue.empty(); });
			if (m_Stop) return;
			int id = m_Queue.front();
			m_Queue.pop_front();
			auto it = m_Jobs.find(id);
			if (it == m_Jobs.end()) continue;
			job = it->second.get();
			if (job->cancel) { job->state = Info::State::Cancelled; continue; }
			job->state = Info::State::Running;
			job->started = Now();
		}
		Info::State result = Info::State::Ready;
		std::string message = "Ready";
		try { RunJob(*job); }
		catch (const ChunkCancelled&) { result = Info::State::Cancelled; message = "Cancelled"; }
		catch (const std::exception& e) { result = Info::State::Failed; message = e.what(); }
		catch (...) { result = Info::State::Failed; message = "Unknown error"; }
		if (job->cancel) { result = Info::State::Cancelled; message = "Cancelled"; }
		std::lock_guard<std::mutex> lock(m_Mutex);
		job->state = result;
		job->status = message;
		job->seconds = Now() - job->started;
		job->progress = 1.0f;
		printf("[ChunkWorld] Chunk %d, %d: %s in %.1f s\n", job->x, job->z, message.c_str(), job->seconds);
	}
}

void ChunkWorld::RunJob(Job& job)
{
	job.sandbox = std::make_unique<SceneManager>();
	SceneManager& sandbox = *job.sandbox;
	sandbox.SetDefaultResources(m_DefaultTexture, m_DefaultMaterial);
	sandbox.GetGraphTabs().clear();

	// The chunk's own copy of the template plane, moved to its place
	GameObject* terrain = new GameObject(m_TemplateName);
	terrain->SetPrimitiveType("Plane");
	terrain->SetSaveInScene(false);
	terrain->GetTransform().SetPosition(m_TemplatePos + glm::vec3(job.x * m_ChunkSize.x, 0.0f, job.z * m_ChunkSize.y));
	terrain->GetTransform().SetRotation(m_TemplateRot);
	terrain->GetTransform().SetScale(m_TemplateScale);
	if (m_Template)
	{
		terrain->SetMaterial(m_Template->GetMaterial());
		terrain->SetTexture(m_Template->GetTexture());
		terrain->SetNormalMap(m_Template->GetNormalMap());
		for (const TextureLayer& layer : m_Template->GetTextureLayers()) terrain->AddTextureLayer(layer);
		terrain->SetUseTessellation(m_Template->GetUseTessellation());
		terrain->SetTessLevel(m_Template->GetTessLevel());
		terrain->SetTessDistance(m_Template->GetTessDistance());
		terrain->SetTessDisplacementScale(m_Template->GetTessDisplacementScale());
		terrain->SetTessDisplacementBias(m_Template->GetTessDisplacementBias());
	}
	sandbox.AddObject(terrain);
	job.terrain = terrain;
	for (auto& b : m_Borrowed) sandbox.AddBorrowedObject(b.second); // read-only: never modified or deleted through the sandbox

	// Fresh copies of every graph: the land continues (Perlin offset), the rest varies (seeds)
	const bool origin = job.x == 0 && job.z == 0;
	for (auto& [name, text] : m_Tabs)
	{
		SceneManager::GraphTab tab;
		tab.name = name;
		tab.graph = std::make_unique<NodeGraph>();
		tab.graph->Deserialize(json::parse(text), sandbox);
		tab.graph->keepComponents = false;
		for (GraphNode* n : tab.graph->GetNodes())
		{
			if (!n) continue;
			n->ownedObjects.clear();
			n->ownedGroups.clear();
			if (m_WorldRiversOn) if (auto* rn = dynamic_cast<RiverNode*>(n)) rn->worldMode = true;
			if (auto* le = dynamic_cast<LandscapeErosionNode*>(n)) le->worldMode = true; // Tiles that must meet
			if (n->type == "perlin_noise")
			{
				if (auto* f = ParamTarget<float>(n, "offsetX")) *f += (float)job.x;
				if (auto* f = ParamTarget<float>(n, "offsetZ")) *f += (float)job.z;
				continue;
			}
			if (origin) continue;
			for (auto& p : n->params)
			{
				if (p.kind != NodeParam::Kind::Seed || !p.target) continue;
				int& seed = *static_cast<int*>(p.target);
				uint64_t cell = ((uint64_t)(uint32_t)job.x << 32) | (uint32_t)job.z;
				seed = (int)(NodeRandom::Mix((uint64_t)(uint32_t)seed, cell) & 0x7FFFFFFF);
			}
		}
		sandbox.GetGraphTabs().push_back(std::move(tab));
	}

	auto& tabs = sandbox.GetGraphTabs();
	bool blended = false;
	for (size_t t = 0; t < tabs.size(); t++)
	{
		if (job.cancel) throw ChunkCancelled();
		const std::string tabName = tabs[t].name;
		auto progress = [&](float overall, float, const std::string& msg) {
			if (job.cancel) throw ChunkCancelled();
			job.progress = ((float)t + overall / 100.0f) / (float)tabs.size();
			std::lock_guard<std::mutex> lock(m_Mutex);
			job.status = "[" + tabName + "] " + msg;
		};
		tabs[t].graph->Execute(sandbox, m_DefaultTexture, m_DefaultMaterial, progress);

		// The terrain exists now: shared border before anything is placed on it
		if (!blended && terrain->HasCustomMesh() && m_Noise.valid)
		{
			MeshData md = terrain->GetCPUMeshData();
			BlendBorder(md, m_Noise, job.x, job.z, m_LocalMin, m_LocalMax, m_TemplateScale.y, m_EdgeLowering, m_BandWidth, true);
			if (m_WorldRiversOn)
			{
				{ std::lock_guard<std::mutex> lock(m_Mutex); job.status = "[" + tabName + "] World rivers"; }
				ApplyWorldRivers(job, terrain, md, sandbox);
			}
			Upload(terrain, md);
			blended = true;
		}
	}
	if (job.cancel) throw ChunkCancelled();

	// Where the time went (the expensive nodes)
	for (auto& tab : tabs)
		for (GraphNode* n : tab.graph->GetNodes())
			if (n && n->status.ms > 300.0)
				printf("[ChunkWorld]   chunk %d,%d  %s / %s: %.1f s%s\n", job.x, job.z, tab.name.c_str(), n->title.c_str(), n->status.ms / 1000.0,
					n->status.failed ? (" FAILED: " + n->status.message).c_str() : "");

	// The physics shape is cooked here, not on the main thread
	if (m_TemplateCollider && terrain->HasCustomMesh())
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		job.status = "Collider";
	}
	// (only with physics running: Jolt's allocator and factory exist then)
	if (m_TemplateCollider && terrain->HasCustomMesh() && PhysicsSystem::GetInstance().GetJoltSystem())
		job.collider = RigidBody::BuildStaticMeshShape(terrain->GetCPUMeshData(), m_TemplateScale);
}

ChunkWorld::Info ChunkWorld::GetInfo(int id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	Info info;
	auto it = m_Jobs.find(id);
	if (it == m_Jobs.end()) return info;
	const Job& j = *it->second;
	info.state = j.state;
	info.x = j.x;
	info.z = j.z;
	info.progress = j.progress;
	info.status = j.status;
	info.seconds = j.state == Info::State::Running ? Now() - j.started : j.seconds;
	return info;
}

void ChunkWorld::Cancel(int id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_Jobs.find(id);
	if (it == m_Jobs.end()) return;
	it->second->cancel = true;
	if (it->second->state == Info::State::Queued) it->second->state = Info::State::Cancelled;
	if (it->second->state == Info::State::Ready) it->second->state = Info::State::Cancelled;
}

void ChunkWorld::RequestSpawn(int id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_Jobs.find(id);
	if (it != m_Jobs.end()) it->second->spawnRequested = true;
}

void ChunkWorld::RequestUnload(int id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_Jobs.find(id);
	if (it == m_Jobs.end()) return;
	it->second->unloadRequested = true;
	it->second->cancel = true;
	if (it->second->state == Info::State::Queued) it->second->state = Info::State::Cancelled;
}

GameObject* ChunkWorld::TerrainOf(int id)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_Jobs.find(id);
	return (it != m_Jobs.end() && it->second->state == Info::State::Spawned) ? it->second->terrain : nullptr;
}

int ChunkWorld::Pending()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	int n = 0;
	for (auto& j : m_Jobs) if (j.second->state == Info::State::Queued || j.second->state == Info::State::Running) n++;
	return n;
}

// =========================================================================
// World rivers
// =========================================================================

void ChunkWorld::ApplyWorldRivers(Job& job, GameObject* terrain, MeshData& md, SceneManager& sandbox)
{
	const int count = md.GetVertexCount();
	const int g = (int)std::lround(std::sqrt((double)count));
	if (g < 3 || g * g != count || !(md.vertices[14] > md.vertices[0])) return; // Not the plane's square grid
	const glm::vec3 sc = m_TemplateScale;
	const glm::vec3 origin = terrain->GetTransform().GetPosition();

	// In the graphs' frame: metres, centred on the terrain's position (RiverNode works in it)
	for (int i = 0; i < count; i++) { float* v = &md.vertices[(size_t)i * 14]; v[0] *= sc.x; v[1] *= sc.y; v[2] *= sc.z; }
	const float x0 = md.vertices[0], z0 = md.vertices[2];
	const float cell = (md.vertices[(size_t)(g - 1) * 14] - md.vertices[0]) / (float)(g - 1);
	const glm::vec2 wmin(origin.x + x0, origin.z + z0);
	const glm::vec2 wmax = wmin + glm::vec2((float)(g - 1) * cell);
	auto toGrid = [&](glm::vec2 w) { return (w - wmin) / cell; };

	std::vector<WorldRivers::River> rivers;
	std::vector<WorldRivers::Lake> lakes;
	const double gather0 = Now();
	m_Rivers.Gather(wmin, wmax, rivers, lakes);
	const double gatherSeconds = Now() - gather0;
	if (job.cancel) throw ChunkCancelled();

	std::vector<float> original(count);
	for (int i = 0; i < count; i++) original[i] = md.vertices[(size_t)i * 14 + 1];
	const std::vector<float> before = original; // The ground as it came (normals are redone where it moved)

	// Lakes: the vertices under a world lake's water (its lattice cells), the bed dug from its shore
	// (the shore's distance from the world lattice: both sides of a border dig alike)
	std::vector<float> lakeLevel(count, -1.0f);
	std::vector<bool> lakeMask(count, false);
	std::vector<float> lakeShore(count, -16.0f); // Metres from its shore (lakeShape)
	const float step = m_Rivers.GetSettings().step;
	auto cellKey = [](int i, int j) { return ((int64_t)i << 32) ^ (int64_t)(uint32_t)j; };
	// A vertex's world position as both chunks sharing it compute it: to the millimetre (their
	// floats differ in the last bits, and a border can fall exactly between two lattice nodes)
	auto canon = [](glm::vec2 w) { return glm::dvec2(std::round((double)w.x * 1000.0) / 1000.0, std::round((double)w.y * 1000.0) / 1000.0); };
	auto latticeOf = [&](glm::vec2 w) { glm::dvec2 c = canon(w); return glm::ivec2((int)std::lround(c.x / step), (int)std::lround(c.y / step)); };
	// Vertex (x, z) of this chunk's grid in the world, exactly: from the chunk's index (the last
	// column of one chunk is the first of the next to the millimetre; adding up the cell size
	// drifted by centimetres over the grid)
	const double startX = (double)m_TemplatePos.x + (double)job.x * (double)m_ChunkSize.x + (double)m_LocalMin.x * (double)sc.x;
	const double startZ = (double)m_TemplatePos.z + (double)job.z * (double)m_ChunkSize.y + (double)m_LocalMin.y * (double)sc.z;
	auto vertexWorld = [&](int x, int z) {
		double wx = startX + (double)m_ChunkSize.x * (double)x / (double)(g - 1);
		double wz = startZ + (double)m_ChunkSize.y * (double)z / (double)(g - 1);
		return glm::vec2((float)(std::round(wx * 1000.0) / 1000.0), (float)(std::round(wz * 1000.0) / 1000.0));
	};
	std::vector<std::unordered_map<int64_t, int>> lakeCells(lakes.size());
	for (size_t l = 0; l < lakes.size(); l++)
		for (size_t c = 0; c < lakes[l].cells.size(); c++) lakeCells[l][cellKey(lakes[l].cells[c].x, lakes[l].cells[c].y)] = (int)c;
	auto lakeBed = [&](const WorldRivers::Lake& L, float shoreMetres) {
		const float shelf = glm::clamp(0.25f * std::sqrt(L.area), 8.0f, 48.0f);
		float t = glm::clamp(shoreMetres / shelf, 0.0f, 1.0f);
		return L.level - std::clamp(m_LakeDig, 0.0f, 50.0f) * t * t * (3.0f - 2.0f * t);
	};

	// A lake's shape: metres from its shore at w (> 0: under its water). The shore is the shared
	// profile's own contour at the lake's level; its lattice nodes, smoothed (a quadratic B-spline
	// over 3 x 3), only say which side of a saddle belongs to it, so it rounds off past its outlet
	// instead of ending along the lattice's squares
	auto lakeShape = [&](size_t l, glm::vec2 w, float base) {
		const auto& L = lakes[l];
		if (base >= L.level + 2.0f || w.x < L.boundsMin.x - step || w.y < L.boundsMin.y - step || w.x > L.boundsMax.x + step || w.y > L.boundsMax.y + step) return -16.0f;
		const glm::dvec2 q = canon(w) / (double)step;
		const glm::ivec2 n = latticeOf(w);
		const float fx = (float)(q.x - n.x), fz = (float)(q.y - n.y);
		const float wx[3] = { 0.5f * (0.5f - fx) * (0.5f - fx), 0.75f - fx * fx, 0.5f * (0.5f + fx) * (0.5f + fx) };
		const float wz[3] = { 0.5f * (0.5f - fz) * (0.5f - fz), 0.75f - fz * fz, 0.5f * (0.5f + fz) * (0.5f + fz) };
		float metres = 0.0f;
		for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) {
			auto it = lakeCells[l].find(cellKey(n.x + i - 1, n.y + j - 1));
			metres += wx[i] * wz[j] * (it != lakeCells[l].end() ? L.shore[it->second] : -0.5f * step);
		}
		return std::min(metres + 0.3f * step, (L.level - base) * 8.0f);
	};
	// The lake at w (-1: none). One basin can hold another, filled less high: the higher water covers it
	auto lakeAt = [&](glm::vec2 w, float base, float& shore) {
		int best = -1;
		for (size_t l = 0; l < lakes.size(); l++) {
			if (best >= 0 && lakes[l].level <= lakes[(size_t)best].level) continue;
			const float s = lakeShape(l, w, base);
			if (s > 0.0f) { best = (int)l; shore = s; }
		}
		return best;
	};

	// The ground both sides of a border agree on: the shared profile with the world's rivers and
	// lakes cut into it (a simple channel and bank profile around the world's river points). The
	// chunk's own carving fades into it over the last cells before its border.
	const float bucket = 32.0f;
	std::unordered_map<int64_t, std::vector<const WorldRivers::Point*>> riverBuckets;
	for (const auto& r : rivers)
		for (const auto& pt : r.points)
			riverBuckets[cellKey((int)std::floor(pt.pos.x / bucket), (int)std::floor(pt.pos.y / bucket))].push_back(&pt);
	auto sharedGround = [&](glm::vec2 w) {
		float base = m_Rivers.Height(w.x, w.y) * sc.y;
		float h = base;
		glm::ivec2 lc = latticeOf(w);
		float shore = 0.0f;
		const int lake = lakeAt(w, base, shore);
		if (lake >= 0) h = std::min(h, lakeBed(lakes[(size_t)lake], shore));
		float cut = 1e30f, bank = -1e30f;
		bool inChannel = false;
		int bi = (int)std::floor(w.x / bucket), bj = (int)std::floor(w.y / bucket);
		for (int dj = -2; dj <= 2; dj++)
			for (int di = -2; di <= 2; di++)
			{
				auto it = riverBuckets.find(cellKey(bi + di, bj + dj));
				if (it == riverBuckets.end()) continue;
				for (const WorldRivers::Point* pt : it->second)
				{
					if (pt->lake >= 0) continue;
					float dist = glm::length(w - pt->pos);
					float W = std::max(pt->width, 0.5f);
					if (dist <= W)
					{
						float r = dist / W;
						float depthHere = std::min(0.5f * pt->depth, 0.3f * (W / cell) * (W / cell));
						cut = std::min(cut, pt->water - depthHere * (1.0f - r * r));
						inChannel = true;
					}
					else if (dist < W + 40.0f)
					{
						cut = std::min(cut, pt->water + 0.08f + (dist - W) * 0.6f);   // Valley walls cut into higher ground
						if (dist < W + cell) bank = std::max(bank, pt->water + 0.08f); // A bank holds the water
					}
				}
			}
		h = std::min(h, cut);
		// A lake's rim: ground beside it lower than its water is raised into a bank that holds it
		// (sloping away at ~27 degrees), as in the chunk's own ground (below)
		for (size_t l = 0; l < lakes.size() && lake < 0; l++)
		{
			const auto& L = lakes[l];
			if (base >= L.level + 0.1f) continue;
			float nearest = 1e30f;
			for (int dj = -3; dj <= 3; dj++)
				for (int di = -3; di <= 3; di++)
					if (lakeCells[l].count(cellKey(lc.x + di, lc.y + dj)))
						nearest = std::min(nearest, glm::length(w - glm::vec2((float)(lc.x + di), (float)(lc.y + dj)) * step) - 0.5f * step);
			if (nearest > 1e29f) continue;
			h = std::max(h, L.level + 0.1f - std::max(nearest, 0.0f) * 0.5f);
		}
		if (!inChannel) h = std::max(h, std::min(bank, base + 3.0f));
		return h;
	};
	for (size_t l = 0; l < lakes.size(); l++)
	{
		const auto& L = lakes[l];
		glm::vec2 a = glm::max(toGrid(L.boundsMin - step), glm::vec2(0.0f)), b = glm::min(toGrid(L.boundsMax + step), glm::vec2((float)(g - 1)));
		for (int z = (int)std::floor(a.y); z <= (int)std::ceil(b.y); z++)
		{
			for (int x = (int)std::floor(a.x); x <= (int)std::ceil(b.x); x++)
			{
				if (x < 0 || z < 0 || x >= g || z >= g) continue;
				int i = z * g + x;
				if (original[i] >= L.level || (lakeMask[i] && lakeLevel[i] >= L.level)) continue;
				glm::vec2 w = vertexWorld(x, z);
				const float shore = lakeShape(l, w, m_Rivers.Height(w.x, w.y) * sc.y);
				if (!lakeMask[i]) lakeShore[i] = std::max(lakeShore[i], shore);
				if (shore <= 0.0f) continue;
				lakeShore[i] = shore;
				lakeMask[i] = true;
				lakeLevel[i] = L.level;
				float bed = lakeBed(L, shore);
				float& h = md.vertices[(size_t)i * 14 + 1];
				if (h > bed) h = bed;
			}
		}
	}
	// Rims: the eroded ground can lie lower than a lake's level just past its basin (the level comes
	// from the shared profile); there the lake's edge hung down to it, a wall of water. The ground
	// within a few cells of the lake is raised into a bank just over the water, falling away at
	// ~27 degrees (a rim, a dam at worst), and counts as ground the water reaches up to
	{
		const int reach = 8; // Cells
		std::vector<float> rimLevel(count, -1e30f), rimDist(count, 1e30f);
		std::vector<int> frontier;
		for (int i = 0; i < count; i++) if (lakeMask[i]) { rimLevel[i] = lakeLevel[i]; rimDist[i] = 0.0f; frontier.push_back(i); }
		for (int ring = 1; ring <= reach && !frontier.empty(); ring++)
		{
			std::vector<int> next;
			for (int c : frontier)
			{
				int cx = c % g, cz = c / g;
				for (int dz = -1; dz <= 1; dz++)
					for (int dx = -1; dx <= 1; dx++)
					{
						int nx = cx + dx, nz = cz + dz;
						if ((dx == 0 && dz == 0) || nx < 0 || nz < 0 || nx >= g || nz >= g) continue;
						int n = nz * g + nx;
						float dist = rimDist[c] + ((dx != 0 && dz != 0) ? 1.41421356f : 1.0f) * cell;
						if (lakeMask[n])
						{
							// A lower lake right past it: the bank between the two stands in that one's water
							if (rimLevel[c] < lakeLevel[n] + 0.05f || rimLevel[c] + 0.1f - std::max(dist - 1.5f * cell, 0.0f) * 0.5f <= lakeLevel[n]) continue;
							lakeMask[n] = false;
							lakeShore[n] = -16.0f;
							rimLevel[n] = rimLevel[c];
							rimDist[n] = dist;
							next.push_back(n);
							continue;
						}
						if (dist >= rimDist[n] - 1e-4f && rimLevel[c] <= rimLevel[n]) continue;
						if (dist < rimDist[n]) rimDist[n] = dist;
						rimLevel[n] = std::max(rimLevel[n], rimLevel[c]);
						next.push_back(n);
					}
			}
			frontier.swap(next);
		}
		for (int i = 0; i < count; i++)
		{
			if (rimLevel[i] < -1e29f) continue;
			// Through the water's edge at one slope, under it and out of it: the waterline runs where
			// the shape says. Between a bank and a bed far under it, it followed the grid in steps
			const float beach = 0.4f;
			if (lakeMask[i])
			{
				float& bed = md.vertices[(size_t)i * 14 + 1];
				bed = std::max(bed, lakeLevel[i] - 0.03f - beach * lakeShore[i]);
				continue;
			}
			// (Level over the first ring, its corners too: past a corner left lower no cell held the
			// lake, and its edge hung from there down to its own bed)
			float rim = rimLevel[i] + glm::clamp(-beach * lakeShore[i], 0.03f, 0.6f) - std::max(rimDist[i] - 1.5f * cell, 0.0f) * 0.5f;
			float& h = md.vertices[(size_t)i * 14 + 1];
			if (h < rim) { h = rim; original[i] = std::max(original[i], rim); }
		}
	}

	// Rivers: the parts over this chunk and some way past its borders, so that both sides of a
	// border see the same river around it and draw the same water there
	std::vector<RiverCourse> paths;
	const glm::vec2 frame(md.vertices[0], md.vertices[2]);
	const float around = 110.0f / cell, hi = (float)(g - 1);     // Cells
	auto inside = [&](glm::vec2 q) { return q.x >= -around && q.y >= -around && q.x <= hi + around && q.y <= hi + around; };
	for (const auto& r : rivers)
	{
		RiverCourse course;
		float inLake = 0.0f;
		auto flush = [&]() {
			if (course.size() >= 2) { course = RiverChannel::Resample(course, 1.0f); RiverChannel::FinishCourse(course); paths.push_back(course); }
			course.clear();
		};
		for (size_t i = 0; i < r.points.size(); i++)
		{
			const auto& w = r.points[i];
			// Anywhere under a lake's water the river is that lake, whatever its own profile says
			float shore = 0.0f;
			int in = lakeAt(w.pos, m_Rivers.Height(w.pos.x, w.pos.y) * sc.y, shore);
			if (in < 0 && w.lake < (int)lakes.size()) in = w.lake;
			const bool lake = in >= 0;
			inLake = lake ? inLake + (i > 0 ? glm::length(w.pos - r.points[i - 1].pos) : 0.0f) : 0.0f;
			const glm::vec2 q = toGrid(w.pos);
			if (!inside(q)) { flush(); continue; }
			RiverPoint s;
			s.pos = frame + q * cell;
			s.width = std::max(w.width, 0.8f * cell);
			s.depth = w.depth;
			s.water = lake ? lakes[(size_t)in].level + m_RiverApply.lakeWaterOffset : w.water;
			s.lake = glm::clamp(inLake / (4.0f * s.width), 0.0f, 1.0f);
			// Even toward the border: how uneven depends on where the piece begins, which is not the
			// same on its other side
			const float border = std::min(std::min(std::abs(q.x), std::abs(hi - q.x)), std::min(std::abs(q.y), std::abs(hi - q.y))) * cell;
			s.ragged = glm::smoothstep(20.0f, 60.0f, border);
			course.push_back(s);
		}
		flush();
	}

	int lakeVerts = 0, crossings = 0;
	for (bool b : lakeMask) lakeVerts += b ? 1 : 0;
	auto within = [&](const RiverPoint& sp) { const glm::vec2 q = (sp.pos - frame) / cell; return q.x >= 0.0f && q.y >= 0.0f && q.x <= hi && q.y <= hi; };
	for (const auto& pth : paths) for (size_t i = 1; i < pth.size(); i++) if (within(pth[i]) != within(pth[i - 1])) crossings++;
	printf("[ChunkWorld]   chunk %d,%d rivers: %zu in reach, %zu pieces over the chunk, %d border crossings, %zu lakes (%d vertices under water), network %.2f s\n",
		job.x, job.z, rivers.size(), paths.size(), crossings, lakes.size(), lakeVerts, gatherSeconds);
	if (!paths.empty() || !lakes.empty())
	{
		RiverNode::ApplyParams params = m_RiverApply;
		const int band = 8; // Cells
		params.finishGround = [&](MeshData& ground) {
			for (int z = 0; z < g; z++)
				for (int x = 0; x < g; x++)
				{
					int e = std::min(std::min(x, g - 1 - x), std::min(z, g - 1 - z));
					if (e >= band) continue;
					float t = (float)e / (float)band;
					float wgt = 1.0f - t * t * (3.0f - 2.0f * t);
					float& h = ground.vertices[((size_t)z * g + x) * 14 + 1];
					h = glm::mix(h, sharedGround(vertexWorld(x, z)), wgt);
				}
		};
		RiverNode::ApplyResult res = RiverNode::ApplyNetwork(md, g, params, paths, lakeLevel, lakeMask, original);

		// The water surfaces, like the River node's (in the terrain's frame at its position)
		auto makeWater = [&](const std::string& name, MeshData& mesh, const std::string& matPath) {
			if (GameObject* existing = sandbox.FindObject(name))
			{
				if (sandbox.IsBorrowed(existing)) sandbox.ReleaseBorrowed(existing);
				else sandbox.RemoveObject(name);
			}
			if (mesh.vertices.empty() || mesh.indices.empty()) return;
			GameObject* obj = new GameObject(name);
			obj->GetTransform().SetPosition(origin);
			obj->GetTransform().SetRotation(glm::vec3(0.0f));
			obj->GetTransform().SetScale(glm::vec3(1.0f));
			if (Material* mat = Material::LoadFromFile(matPath)) obj->SetMaterial(mat);
			obj->SetMesh(mesh.ToMesh());
			obj->SetCPUMeshData(mesh);
			sandbox.AddObject(obj);
		};
		makeWater(m_RiverWaterName, res.riverMesh, "Assets/Materials/River.mat");
		makeWater(m_LakeWaterName, res.lakeMesh, "Assets/Materials/Water.mat");
	}

	// Back to the object's frame; normals where the ground moved (the border's neighbours: the
	// shared profile, as BlendBorder does)
	for (int i = 0; i < count; i++) { float* v = &md.vertices[(size_t)i * 14]; v[0] /= sc.x; v[1] /= sc.y; v[2] /= sc.z; }
	std::vector<char> moved(count, 0);
	for (int i = 0; i < count; i++) if (std::abs(md.vertices[(size_t)i * 14 + 1] * sc.y - before[i]) > 1e-3f) moved[i] = 1;
	const glm::vec2 range = glm::max(m_LocalMax - m_LocalMin, glm::vec2(1e-6f));
	const float stepN = 1.0f / (float)(g - 1);
	const float dx = range.x * stepN, dz = range.y * stepN;
	auto H = [&](int x, int z) -> float {
		if (x >= 0 && z >= 0 && x < g && z < g) return md.vertices[((size_t)z * g + x) * 14 + 1];
		return sharedGround(vertexWorld(x, z)) / sc.y;
	};
	for (int z = 0; z < g; z++)
	{
		for (int x = 0; x < g; x++)
		{
			bool near = false;
			for (int oz = -1; oz <= 1 && !near; oz++)
				for (int ox = -1; ox <= 1 && !near; ox++)
				{
					int nx = x + ox, nz = z + oz;
					if (nx >= 0 && nz >= 0 && nx < g && nz < g && moved[nz * g + nx]) near = true;
				}
			if (!near) continue;
			float* v = &md.vertices[((size_t)z * g + x) * 14];
			glm::vec3 n = glm::normalize(glm::vec3(-(H(x + 1, z) - H(x - 1, z)) / (2.0f * dx), 1.0f, -(H(x, z + 1) - H(x, z - 1)) / (2.0f * dz)));
			glm::vec3 t = glm::vec3(v[8], v[9], v[10]);
			t = t - n * glm::dot(n, t);
			t = glm::length(t) > 1e-5f ? glm::normalize(t) : glm::vec3(1, 0, 0);
			glm::vec3 b = glm::cross(t, n);
			v[5] = n.x; v[6] = n.y; v[7] = n.z;
			v[8] = t.x; v[9] = t.y; v[10] = t.z;
			v[11] = b.x; v[12] = b.y; v[13] = b.z;
		}
	}
}

void ChunkWorld::HideOrigin(SceneManager& scene)
{
	if (m_TemplateHidden) return;
	m_TemplateHidden = true;
	if (m_Template)
	{
		m_Template->SetVisible(false);
		if (RigidBody* rb = m_Template->GetComponent<RigidBody>()) rb->SetBodyEnabled(false);
	}
	for (const auto& name : m_OriginObjectNames)
		if (GameObject* obj = scene.FindObject(name))
			if (obj->GetVisible()) { obj->SetVisible(false); m_HiddenObjects.push_back(obj); }
	for (const auto& name : m_OriginGroupNames)
		if (InstancedGroup* grp = scene.TakeInstancedGroup(name)) m_HiddenGroups.push_back(grp);
}

void ChunkWorld::RestoreOrigin(SceneManager& scene)
{
	if (!m_TemplateHidden) return;
	m_TemplateHidden = false;
	auto& objects = scene.GetObjects();
	auto inScene = [&](GameObject* o) { return std::find(objects.begin(), objects.end(), o) != objects.end(); };
	if (m_Template && inScene(m_Template))
	{
		m_Template->SetVisible(true);
		if (RigidBody* rb = m_Template->GetComponent<RigidBody>()) rb->SetBodyEnabled(true);
	}
	for (GameObject* obj : m_HiddenObjects) if (inScene(obj)) obj->SetVisible(true);
	for (InstancedGroup* grp : m_HiddenGroups) scene.AddInstancedGroup(grp);
	m_HiddenObjects.clear();
	m_HiddenGroups.clear();
}

// =========================================================================
// Main thread: scene changes
// =========================================================================

void ChunkWorld::DisposeSandbox(Job& job)
{
	if (!job.sandbox) return;
	std::set<GameObject*> borrowed;
	for (auto& b : m_Borrowed) borrowed.insert(b.second);
	for (GameObject* obj : job.sandbox->DetachObjects())
		if (!borrowed.count(obj)) delete obj;
	for (InstancedGroup* g : job.sandbox->DetachInstancedGroups()) delete g;
	job.sandbox.reset();
	if (job.state != Info::State::Spawned) job.terrain = nullptr;
}

void ChunkWorld::Spawn(SceneManager& scene, Job& job)
{
	std::set<GameObject*> borrowed;
	for (auto& b : m_Borrowed) borrowed.insert(b.second);
	const std::string suffix = "_Chunk_" + std::to_string(job.x) + "_" + std::to_string(job.z);
	if (job.origin) HideOrigin(scene);

	for (GameObject* obj : job.sandbox->DetachObjects())
	{
		if (borrowed.count(obj)) continue;
		obj->SetName(obj->GetName() + suffix);
		obj->SetSaveInScene(false);
		scene.AddObject(obj);
		job.objects.push_back(obj);
	}
	for (InstancedGroup* g : job.sandbox->DetachInstancedGroups())
	{
		g->SetName(g->GetName() + suffix);
		job.groups.push_back(g->GetName());
		scene.AddInstancedGroup(g);
	}
	if (job.terrain && m_TemplateCollider) AddStaticCollider(job.terrain, job.collider);
	job.collider = nullptr;
	job.state = Info::State::Spawned;
	DisposeSandbox(job);
}

void ChunkWorld::Unload(SceneManager& scene, Job& job)
{
	auto& objects = scene.GetObjects();
	for (GameObject* obj : job.objects)
		if (std::find(objects.begin(), objects.end(), obj) != objects.end()) scene.RemoveObject(obj->GetName());
	for (const auto& name : job.groups) scene.RemoveInstancedGroup(name);
	job.objects.clear();
	job.groups.clear();
	job.terrain = nullptr;
}

void ChunkWorld::Flush(SceneManager& scene)
{
	if (m_Jobs.empty()) return;
	std::vector<int> erase;
	for (auto& [id, ptr] : m_Jobs)
	{
		Job& job = *ptr;
		Info::State state;
		bool spawn, unload;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			state = job.state;
			spawn = job.spawnRequested || job.origin;   // The original plane's stand-in comes in by itself
			unload = job.unloadRequested && !job.origin;
		}
		if (state == Info::State::Running || state == Info::State::Queued) continue;
		if (state == Info::State::Spawned)
		{
			if (unload) { Unload(scene, job); erase.push_back(id); }
			continue;
		}
		if (state == Info::State::Ready && spawn && !unload) { Spawn(scene, job); continue; }
		if (state == Info::State::Cancelled || state == Info::State::Failed || (state == Info::State::Ready && unload))
		{
			DisposeSandbox(job);
			if (unload || state == Info::State::Cancelled) erase.push_back(id); // failed jobs stay to be read
		}
	}
	std::lock_guard<std::mutex> lock(m_Mutex);
	for (int id : erase) m_Jobs.erase(id);
}

void ChunkWorld::StopWorkers()
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		for (auto& j : m_Jobs) j.second->cancel = true;
		m_Stop = true;
	}
	m_Wake.notify_all();
	// Workers may be waiting for GL work: keep serving it until they are out
	for (auto& w : m_Workers)
	{
		while (w.joinable())
		{
			GpuDispatch::Drain();
			// join only when the thread finished: poll with a short timed wait on the queue lock
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			bool running = false;
			{
				std::lock_guard<std::mutex> lock(m_Mutex);
				for (auto& j : m_Jobs) if (j.second->state == Info::State::Running) { running = true; break; }
			}
			if (!running) { GpuDispatch::Drain(); w.join(); }
		}
	}
	m_Workers.clear();
}

void ChunkWorld::End(SceneManager& scene)
{
	StopWorkers();
	for (auto& [id, ptr] : m_Jobs)
	{
		if (ptr->state == Info::State::Spawned) Unload(scene, *ptr);
		DisposeSandbox(*ptr);
	}
	m_Jobs.clear();
	m_Queue.clear();
	RestoreOrigin(scene);
	m_Rivers.Reset();
	m_WorldRiversOn = false;
	m_WorldNoise.reset();

	if (m_TemplateTouched && m_Template)
	{
		auto& objects = scene.GetObjects();
		if (std::find(objects.begin(), objects.end(), m_Template) != objects.end())
		{
			MeshData original = m_TemplateBackup;
			Upload(m_Template, original);
			if (RigidBody* rb = m_Template->GetComponent<RigidBody>()) rb->RecreateBody();
		}
	}
	m_TemplateBackup = MeshData();
	m_TemplateTouched = false;
	m_Active = false;
	m_Template = nullptr;
	m_Borrowed.clear();
	m_Tabs.clear();
	m_Stop = false;
}

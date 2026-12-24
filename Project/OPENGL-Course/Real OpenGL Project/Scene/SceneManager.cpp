#include <functional>
#include "Scene/SceneManager.h"
#include "Scene/GameObjectRegistry.h"
#include "CommonValues.h"
#include "Scene/GameObject.h"
#include "Rendering/Material.h"
#include "Rendering/Texture.h"
#include "Rendering/Shader.h"
#include "Application.h"
#include "Rendering/PrimitiveGenerator.h"
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/norm.hpp>
#include <iostream>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <thread>
#include <unordered_set>
#include <unordered_map>
#include <map>
#include "Rendering/InstancedGroup.h"
#include "Rendering/Renderer.h"
#include "Scene/UndoActions.h"
#include "Rendering/Reflections.h"
#include "GraphicsSettings.h"
#include "Scene/Planet.h"
#include "Scene/Player.h"
#include "Editor/DebugOverlay.h"
#include "Core/ServiceLocator.h"

// =====================================================================
// Constructor / Destructor
// =====================================================================

SceneManager::SceneManager()
	: pickingFBO(0), pickingTexture(0), pickingDepth(0),
	  pickWidth(0), pickHeight(0), pickingInitialized(false),
	  lightIconTexture(nullptr), iconMesh(nullptr), debugSphereMesh(nullptr), debugCubeMesh(nullptr),
	  sharedNextId(std::make_shared<int>(1))
{
	EnsureDefaultTab();
}

SceneManager::~SceneManager()
{
	if (ServiceLocator::GetSceneManager() == this) {
		ServiceLocator::Provide(static_cast<SceneManager*>(nullptr));
	}

	Clear();
	ClearClipboard();
	
	if (pickingFBO) glDeleteFramebuffers(1, &pickingFBO);
	if (pickingTexture) glDeleteTextures(1, &pickingTexture);
	if (pickingDepth) glDeleteRenderbuffers(1, &pickingDepth);

	if (iconMesh) { iconMesh->Release(); iconMesh = nullptr; }
	if (debugSphereMesh) { debugSphereMesh->Release(); debugSphereMesh = nullptr; }
	if (debugCubeMesh) { debugCubeMesh->Release(); debugCubeMesh = nullptr; }

	// Cleanup GPU-driven object occlusion culling resources
	if (objectBoundsSSBO) glDeleteBuffers(1, &objectBoundsSSBO);
	for (ObjectCullSlot& slot : objectCullSlots) {
		if (slot.fence) glDeleteSync(slot.fence);
		if (slot.buffer) glDeleteBuffers(1, &slot.buffer);
	}
	if (waterQueries[0]) glDeleteQueries(4, waterQueries);
	waterVotes.Shutdown();
	if (waterClipMap) glDeleteTextures(1, &waterClipMap);
	if (objectCullShader) { delete objectCullShader; objectCullShader = nullptr; }
}

// =====================================================================
// Object & Light Management
// =====================================================================

void SceneManager::AddObject(GameObject* obj)
{
	if (!obj) return;
	// Prevent duplicate pointers which cause double-frees during Clear()
	if (std::find(objects.begin(), objects.end(), obj) == objects.end()) {
		objects.push_back(obj);
	}
}

void SceneManager::ReleaseBorrowed(GameObject* obj)
{
	if (!borrowedObjects.erase(obj)) return;
	objects.erase(std::remove(objects.begin(), objects.end(), obj), objects.end());
	selectedObjectIndices.clear();
}

void SceneManager::RemoveObject(const std::string& name)
{
	for (int i = 0; i < (int)objects.size(); i++)
	{
		if (objects[i]->GetName() == name)
		{
			if (IsBorrowed(objects[i])) { ReleaseBorrowed(objects[i]); return; }	// Not this scene's to delete
			DeleteGameObject(i);
			return;
		}
	}
}

void SceneManager::DeleteSelectedObjects()
{
	for (auto* group : instancedGroups) {
		if (group) group->DeleteSelectedInstances(this);
	}

	if (selectedObjectIndices.empty()) return;

	// Snapshot for undo: capture objects, their indices, and parent info
	std::vector<DeletedObjectEntry> undoEntries;
	std::vector<int> prevSelection = selectedObjectIndices;

	// Collect objects to delete (sorted ascending by index for snapshot)
	std::vector<std::pair<int, GameObject*>> toDelete;
	for (int idx : selectedObjectIndices) {
		if (idx >= 0 && idx < (int)objects.size()) {
			toDelete.push_back({ idx, objects[idx] });
		}
	}

	// Also collect children that will be recursively deleted
	std::vector<GameObject*> allToDelete;
	for (auto& [idx, obj] : toDelete) {
		allToDelete.push_back(obj);
		// Collect children recursively
		std::function<void(GameObject*)> collectChildren = [&](GameObject* parent) {
			for (auto* child : parent->GetChildren()) {
				allToDelete.push_back(child);
				collectChildren(child);
			}
		};
		collectChildren(obj);
	}

	// Build entries for all objects that will be removed (in order of their indices)
	for (auto* obj : allToDelete) {
		auto it = std::find(objects.begin(), objects.end(), obj);
		if (it != objects.end()) {
			int idx = (int)(it - objects.begin());
			// Check if already captured
			bool alreadyCaptured = false;
			for (auto& e : undoEntries) {
				if (e.object == obj) { alreadyCaptured = true; break; }
			}
			if (!alreadyCaptured) {
				undoEntries.push_back({ obj, idx, obj->GetParent(), obj->GetName() });
			}
		}
	}

	// Remove objects from scene WITHOUT freeing memory (undo action owns them)
	// Process in descending index order to preserve indices
	std::sort(undoEntries.begin(), undoEntries.end(),
		[](const DeletedObjectEntry& a, const DeletedObjectEntry& b) {
			return a.originalIndex > b.originalIndex;
		});

	for (auto& entry : undoEntries) {
		auto it = std::find(objects.begin(), objects.end(), entry.object);
		if (it != objects.end()) {
			int idx = (int)(it - objects.begin());
			// Detach from parent without triggering world recalc
			if (entry.object->GetParent()) {
				entry.object->GetParent()->RemoveChild(entry.object);
			}
			// Orphan children that are NOT being deleted
			for (auto* child : entry.object->GetChildren()) {
				bool childBeingDeleted = false;
				for (auto& e : undoEntries) {
					if (e.object == child) { childBeingDeleted = true; break; }
				}
				if (!childBeingDeleted) {
					child->SetParent(nullptr);
				}
			}
			objects.erase(objects.begin() + idx);
		}
	}

	// Clean up InstancedGroups associated with any deleted scatter parents.
	// This MUST happen after removing objects but before pushing the undo action,
	// because the instanced data (GPU buffers) cannot be meaningfully restored by undo.
	for (auto& entry : undoEntries) {
		std::string name = entry.name;
		if (name.find("Scatter_Group_") == 0) {
			std::string idStr = name.substr(14); // everything after "Scatter_Group_"
			std::string prefix = "Scatter_Instanced_" + idStr;

			// Collect matching groups first, then remove (to avoid iterator invalidation)
			std::vector<std::string> toRemove;
			for (auto* group : instancedGroups) {
				if (group && group->GetName().find(prefix) == 0) {
					toRemove.push_back(group->GetName());
				}
			}
			for (const auto& groupName : toRemove) {
				RemoveInstancedGroup(groupName);
			}
		}
	}

	// Push undo action (it now owns the deleted objects' memory)
	undoManager.PushAction(std::make_unique<DeleteObjectsAction>(this, undoEntries, prevSelection));

	ClearSelection();
}

void SceneManager::DeleteSelectedLights()
{
	if (selectedLightIndices.empty()) return;

	// Snapshot for undo
	std::vector<DeletedLightEntry> undoEntries;
	std::vector<int> prevSelection = selectedLightIndices;

	// Sort descending to maintain indices
	std::vector<int> sorted = selectedLightIndices;
	std::sort(sorted.rbegin(), sorted.rend());

	for (int idx : sorted) {
		if (idx < 0 || idx >= (int)lights.size()) continue;
		LightObject* lo = lights[idx];

		DeletedLightEntry entry;
		entry.light = lo;
		entry.originalIndex = idx;
		entry.type = lo->GetLightType();
		entry.name = lo->GetName();
		entry.color = *lo->GetColorPtr();
		entry.ambientIntensity = *lo->GetAmbientIntensityPtr();
		entry.diffuseIntensity = *lo->GetDiffuseIntensityPtr();
		if (lo->GetPositionPtr()) entry.position = *lo->GetPositionPtr();
		if (lo->GetDirectionPtr()) entry.direction = *lo->GetDirectionPtr();
		if (lo->GetConstantPtr()) entry.constant = *lo->GetConstantPtr();
		if (lo->GetLinearPtr()) entry.linear = *lo->GetLinearPtr();
		if (lo->GetExponentPtr()) entry.exponent = *lo->GetExponentPtr();
		if (entry.type == LightType::Spot && lo->GetSpotEdgePtr())
			entry.edge = *lo->GetSpotEdgePtr();

		undoEntries.push_back(entry);
	}

	// Now actually delete
	for (int idx : sorted) {
		DeleteLight(idx);
	}

	// Push undo action
	undoManager.PushAction(std::make_unique<DeleteLightsAction>(this, undoEntries, prevSelection));

	ClearSelection();
}

void SceneManager::DeleteGameObject(int index)
{
	if (index < 0 || index >= (int)objects.size()) return;
	DeleteGameObject(objects[index]);
}

void SceneManager::DeleteGameObject(GameObject* obj)
{
	if (!obj) return;

	// Handle Scatter instanced groups cleanup
	std::string name = obj->GetName();
	if (name.find("Scatter_Group_") == 0) {
		std::string idStr = name.substr(14);
		std::string prefix = "Scatter_Instanced_" + idStr;
		
		std::vector<std::string> toRemove;
		for (auto* group : instancedGroups) {
			if (group && group->GetName().find(prefix) == 0) {
				toRemove.push_back(group->GetName());
			}
		}
		for (const auto& groupName : toRemove) {
			RemoveInstancedGroup(groupName);
		}
	}

	// Recursive deletion: delete all children first (pointer-based, no index shifting issues)
	std::vector<GameObject*> childrenCopy = obj->GetChildren();
	for (auto* child : childrenCopy) {
		DeleteGameObject(child);
	}

	// Now delete 'obj' itself — find its CURRENT position in the list
	// (safe because child deletions above may have shifted indices)
	auto it = std::find(objects.begin(), objects.end(), obj);
	if (it != objects.end()) {
		int index = (int)(it - objects.begin());
		objects.erase(it);
		delete obj;

		// Update selection indices
		std::vector<int> newSelection;
		for (int selIdx : selectedObjectIndices) {
			if (selIdx == index) continue;
			if (selIdx > index) newSelection.push_back(selIdx - 1);
			else newSelection.push_back(selIdx);
		}
		selectedObjectIndices = newSelection;

		if (selectedObjectIndices.empty()) AbortGizmoDrag();
	}
	else {
		// Object not in scene list, just free it
		delete obj;
	}
}

GameObject* SceneManager::FindObject(const std::string& name)
{
	std::unordered_set<GameObject*> visited;
	std::function<GameObject*(GameObject*)> searchRecursive = [&](GameObject* current) -> GameObject* {
		if (!current || visited.count(current)) return nullptr;
		visited.insert(current);
		if (current->GetName() == name) return current;
		for (auto* child : current->GetChildren()) {
			GameObject* found = searchRecursive(child);
			if (found) return found;
		}
		return nullptr;
	};

	for (auto* obj : objects)
	{
		if (obj && !obj->GetParent()) {
			GameObject* found = searchRecursive(obj);
			if (found) return found;
		}
	}

	for (auto* obj : objects)
	{
		if (obj) {
			GameObject* found = searchRecursive(obj);
			if (found) return found;
		}
	}
	return nullptr;
}

bool SceneManager::IsWaterObject(const GameObject* obj)
{
	Material* mat = obj ? obj->GetMaterial() : nullptr;
	if (!mat || !mat->GetShader()) return false;
	const std::string& vPath = mat->GetShader()->GetVertexPath();
	return vPath.find("water.vert") != std::string::npos || vPath.find("river.vert") != std::string::npos;
}

bool SceneManager::HasWater() const
{
	return std::any_of(objects.begin(), objects.end(), [](const GameObject* obj) { return obj && obj->GetVisible() && IsWaterObject(obj); });
}

void SceneManager::RefreshWaterSurfaces()
{
	auto Mix = [](size_t& sig, size_t v) { sig = (sig ^ v) * 1099511628211ull; };
	for (auto& entry : waterSurfaces) entry.second.seen = false;
	waterSignature = 1469598103934665603ull;
	for (GameObject* obj : objects) {
		if (!IsWaterObject(obj)) continue;
		// What it is: its mesh (the vertices' storage, their count, a sample of them) and placement
		const MeshData& md = obj->GetCPUMeshData();
		const int count = md.GetVertexCount();
		const glm::mat4 world = obj->GetWorldMatrix();
		size_t sig = 1469598103934665603ull;
		auto MixFloat = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); Mix(sig, u); };
		Mix(sig, (size_t)obj);
		Mix(sig, (size_t)count);
		Mix(sig, md.indices.size());
		Mix(sig, (size_t)md.vertices.data());
		for (int i = 0; i < count; i += std::max(1, count / 32)) for (int c = 0; c < 3; c++) MixFloat(md.vertices[(size_t)i * 14 + c]);
		for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) MixFloat(world[c][r]);
		Mix(waterSignature, sig);

		WaterSurface& surface = waterSurfaces[obj];
		surface.seen = true;
		if (surface.signature == sig) continue;
		surface.signature = sig;
		surface.boxes.clear();
		surface.cells.clear();
		if (count == 0) {	// No CPU mesh: its bounds (a flat plane)
			glm::vec3 bmin, bmax;
			obj->GetWorldBounds(bmin, bmax);
			surface.boxes.push_back({ bmin, bmax });
			surface.flatHeight = bmax.y;
			continue;
		}

		const float CELL = 48.0f;
		auto Key = [&](float x, float z) { return ((int64_t)std::floor(x / CELL) << 32) ^ (int64_t)(uint32_t)(int)std::floor(z / CELL); };
		auto Point = [&](size_t i) { const float* v = &md.vertices[i * 14]; return glm::vec3(world * glm::vec4(v[0], v[1], v[2], 1.0f)); };
		std::unordered_map<int64_t, size_t> cellOf, boxOf;
		const int step = std::max(1, count / 40000);
		for (int i = 0; i < count; i += step) {
			const glm::vec3 p = Point((size_t)i);
			auto it = cellOf.try_emplace(Key(p.x, p.z), surface.cells.size());
			if (it.second) surface.cells.push_back({ glm::vec2(p.x, p.z), glm::vec2(p.x, p.z), {} });
			WaterSurface::Cell& cell = surface.cells[it.first->second];
			cell.lo = glm::min(cell.lo, glm::vec2(p.x, p.z));
			cell.hi = glm::max(cell.hi, glm::vec2(p.x, p.z));
			cell.points.push_back(p);
		}
		// Boxes from whole triangles (a lake may be two of them), with room for the waves
		for (size_t i = 0; i + 2 < md.indices.size(); i += 3) {
			if (md.indices[i] >= (unsigned)count || md.indices[i + 1] >= (unsigned)count || md.indices[i + 2] >= (unsigned)count) continue;
			const glm::vec3 a = Point(md.indices[i]), b = Point(md.indices[i + 1]), c = Point(md.indices[i + 2]);
			const glm::vec3 lo = glm::min(a, glm::min(b, c)) - 1.0f, hi = glm::max(a, glm::max(b, c)) + 1.0f;
			auto it = boxOf.try_emplace(Key((lo.x + hi.x) * 0.5f, (lo.z + hi.z) * 0.5f), surface.boxes.size());
			if (it.second) surface.boxes.push_back({ lo, hi });
			auto& box = surface.boxes[it.first->second];
			box.first = glm::min(box.first, lo);
			box.second = glm::max(box.second, hi);
		}
	}
	for (auto it = waterSurfaces.begin(); it != waterSurfaces.end();) it = it->second.seen ? std::next(it) : waterSurfaces.erase(it);
}

bool SceneManager::IsWaterInFrustum(const Frustum& frustum)
{
	RefreshWaterSurfaces();
	for (GameObject* obj : objects) {
		auto it = waterSurfaces.find(obj);
		if (it == waterSurfaces.end() || !obj->GetVisible()) continue;
		for (auto& box : it->second.boxes)
			if (frustum.IsBoxVisible(box.first, box.second)) return true;
	}
	return false;
}

bool SceneManager::FindNearestWater(const glm::vec3& position, float& height)
{
	RefreshWaterSurfaces();
	float bestDistSq = 1e30f;
	bool found = false;
	auto RectDistSq = [&](const glm::vec2& lo, const glm::vec2& hi) {
		const float dx = std::max({ lo.x - position.x, 0.0f, position.x - hi.x });
		const float dz = std::max({ lo.y - position.z, 0.0f, position.z - hi.y });
		return dx * dx + dz * dz;
	};
	for (GameObject* obj : objects) {
		auto it = waterSurfaces.find(obj);
		if (it == waterSurfaces.end()) continue;
		const WaterSurface& surface = it->second;
		if (surface.cells.empty()) {
			if (surface.boxes.empty()) continue;
			const auto& b = surface.boxes[0];
			const float d2 = RectDistSq(glm::vec2(b.first.x, b.first.z), glm::vec2(b.second.x, b.second.z));
			if (d2 < bestDistSq) { bestDistSq = d2; height = surface.flatHeight; found = true; }
			continue;
		}
		// The vertex horizontally nearest (a river's surface follows its bed downhill)
		for (const auto& cell : surface.cells) {
			if (RectDistSq(cell.lo, cell.hi) >= bestDistSq) continue;
			for (const glm::vec3& p : cell.points) {
				const float dx = p.x - position.x, dz = p.z - position.z, d2 = dx * dx + dz * dz;
				if (d2 < bestDistSq) { bestDistSq = d2; height = p.y; found = true; }
			}
		}
	}
	return found;
}

void SceneManager::UpdateWaterClipMap()
{
	RefreshWaterSurfaces();
	if (waterSignature == waterClipSignature && (waterClipMap != 0 || waterSurfaces.empty())) return;
	waterClipSignature = waterSignature;
	if (waterSurfaces.empty()) { if (waterClipMap) { glDeleteTextures(1, &waterClipMap); waterClipMap = 0; } return; }
	std::vector<GameObject*> water;
	for (GameObject* obj : objects) if (waterSurfaces.count(obj)) water.push_back(obj);

	// The water's triangles, in the world
	struct Tri { glm::vec3 a, b, c; };
	std::vector<Tri> tris;
	glm::vec2 lo(1e30f), hi(-1e30f);
	for (GameObject* obj : water) {
		const MeshData& md = obj->GetCPUMeshData();
		const glm::mat4 world = obj->GetWorldMatrix();
		if (md.GetVertexCount() == 0 || md.indices.size() < 3) {	// No CPU mesh: its bounds' top
			glm::vec3 bmin, bmax;
			obj->GetWorldBounds(bmin, bmax);
			glm::vec3 p00(bmin.x, bmax.y, bmin.z), p10(bmax.x, bmax.y, bmin.z), p01(bmin.x, bmax.y, bmax.z), p11(bmax.x, bmax.y, bmax.z);
			tris.push_back({ p00, p10, p11 }); tris.push_back({ p00, p11, p01 });
		} else {
			auto V = [&](unsigned int i) { const float* v = &md.vertices[(size_t)i * 14]; return glm::vec3(world * glm::vec4(v[0], v[1], v[2], 1.0f)); };
			const size_t nv = (size_t)md.GetVertexCount();
			for (size_t i = 0; i + 2 < md.indices.size(); i += 3) {
				if (md.indices[i] >= nv || md.indices[i + 1] >= nv || md.indices[i + 2] >= nv) continue;
				tris.push_back({ V(md.indices[i]), V(md.indices[i + 1]), V(md.indices[i + 2]) });
			}
		}
	}
	for (const Tri& t : tris)
		for (const glm::vec3& p : { t.a, t.b, t.c }) { lo = glm::min(lo, glm::vec2(p.x, p.z)); hi = glm::max(hi, glm::vec2(p.x, p.z)); }
	lo -= glm::vec2(28.0f); hi += glm::vec2(28.0f);	// Room to carry the surface past its shores

	// About a metre a texel, at most 2048 a side
	const glm::vec2 ext = hi - lo;
	const int W = std::clamp((int)std::ceil(ext.x / 1.0f), 16, 2048), H = std::clamp((int)std::ceil(ext.y / 1.0f), 16, 2048);
	const glm::vec2 cell(ext.x / W, ext.y / H);
	const float EMPTY = -1.0e30f;
	std::vector<float> map((size_t)W * H, EMPTY);
	for (const Tri& t : tris) {
		glm::vec2 a(t.a.x, t.a.z), b(t.b.x, t.b.z), c(t.c.x, t.c.z);
		float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
		if (std::abs(area) < 1e-8f) continue;
		glm::vec2 tmin = glm::min(a, glm::min(b, c)), tmax = glm::max(a, glm::max(b, c));
		int x0 = std::max(0, (int)std::floor((tmin.x - lo.x) / cell.x)), x1 = std::min(W - 1, (int)std::floor((tmax.x - lo.x) / cell.x));
		int z0 = std::max(0, (int)std::floor((tmin.y - lo.y) / cell.y)), z1 = std::min(H - 1, (int)std::floor((tmax.y - lo.y) / cell.y));
		for (int z = z0; z <= z1; z++)
			for (int x = x0; x <= x1; x++) {
				glm::vec2 p = lo + (glm::vec2(x, z) + 0.5f) * cell;
				float w0 = ((b.x - p.x) * (c.y - p.y) - (c.x - p.x) * (b.y - p.y)) / area;
				float w1 = ((c.x - p.x) * (a.y - p.y) - (a.x - p.x) * (c.y - p.y)) / area;
				float w2 = 1.0f - w0 - w1;
				if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
				float y = w0 * t.a.y + w1 * t.b.y + w2 * t.c.y;
				float& m = map[(size_t)z * W + x];
				m = std::max(m, y);
			}
	}
	// The surface carried on past the shores (each ring the mean of the last): the clip is per
	// vertex, terrain vertices are metres apart, and a clip value jumping at the shore (water's
	// height inside, the plane's outside) cut the banks into a comb - sky through its gaps. A
	// height that runs on smoothly puts the cut where the bank meets the water
	// (ring by ring: only the cells next to the last ring are looked at, not the whole map each time)
	const int EXTEND = std::max(8, (int)std::ceil(24.0f / std::min(cell.x, cell.y)));
	std::vector<uint8_t> queued((size_t)W * H, 0);
	std::vector<int> ring, nextRing;
	std::vector<float> ringValue;
	auto QueueEmptyNeighbours = [&](int index, std::vector<int>& out) {
		const int x = index % W, z = index / W;
		for (int zz = std::max(z - 1, 0); zz <= std::min(z + 1, H - 1); zz++)
			for (int xx = std::max(x - 1, 0); xx <= std::min(x + 1, W - 1); xx++) {
				const size_t i = (size_t)zz * W + xx;
				if (map[i] > EMPTY || queued[i]) continue;
				queued[i] = 1;
				out.push_back((int)i);
			}
	};
	for (int i = 0; i < W * H; i++) if (map[i] > EMPTY) QueueEmptyNeighbours(i, ring);
	for (int pass = 0; pass < EXTEND && !ring.empty(); pass++) {
		ringValue.resize(ring.size());
		for (size_t k = 0; k < ring.size(); k++) {
			const int x = ring[k] % W, z = ring[k] / W;
			float sum = 0.0f; int cnt = 0;
			for (int zz = std::max(z - 1, 0); zz <= std::min(z + 1, H - 1); zz++)
				for (int xx = std::max(x - 1, 0); xx <= std::min(x + 1, W - 1); xx++) {
					const float v = map[(size_t)zz * W + xx];
					if (v > EMPTY) { sum += v; cnt++; }
				}
			ringValue[k] = sum / std::max(cnt, 1);
		}
		for (size_t k = 0; k < ring.size(); k++) map[ring[k]] = ringValue[k];
		nextRing.clear();
		for (int i : ring) QueueEmptyNeighbours(i, nextRing);
		ring.swap(nextRing);
	}

	if (!waterClipMap) glGenTextures(1, &waterClipMap);
	glBindTexture(GL_TEXTURE_2D, waterClipMap);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, W, H, 0, GL_RED, GL_FLOAT, map.data());
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);
	waterClipBounds = glm::vec4(lo.x, lo.y, 1.0f / ext.x, 1.0f / ext.y);
}

void SceneManager::SetWaterClipUniforms(GLuint program, bool reflectionPass) const
{
	GLint en = glGetUniformLocation(program, "waterReflectionClipEnabled");
	if (en == -1) return;
	const bool on = reflectionPass && waterClipActive && waterClipMap != 0;
	glUniform1i(en, on ? 1 : 0);
	if (!on) return;
	glUniform1i(glGetUniformLocation(program, "waterReflectionClipMap"), WATER_CLIP_UNIT);
	glUniform4fv(glGetUniformLocation(program, "waterReflectionClipBounds"), 1, glm::value_ptr(waterClipBounds));
	glUniform3fv(glGetUniformLocation(program, "waterReflectionEye"), 1, glm::value_ptr(waterClipEye));
}

void SceneManager::GetAllObjects(std::vector<GameObject*>& outList)
{
	outList.clear();
	std::unordered_set<GameObject*> visited;

	std::function<void(GameObject*)> collect = [&](GameObject* obj) {
		if (!obj || visited.count(obj)) return;
		visited.insert(obj);
		outList.push_back(obj);
		for (auto* child : obj->GetChildren()) {
			collect(child);
		}
	};

	for (auto* obj : objects) {
		if (obj && !obj->GetParent()) {
			collect(obj);
		}
	}

	for (auto* obj : objects) {
		if (obj) {
			collect(obj);
		}
	}
}

Player* SceneManager::FindPlayer()
{
	for (auto* obj : objects)
	{
		Player* player = obj->GetComponent<Player>();
		if (player) return player;
	}
	return nullptr;
}

void SceneManager::RenderAll(const glm::mat4& projection, const glm::mat4& view, const glm::vec3& cameraPos,
	DirectionalLight* dLight, PointLight* pLights, unsigned int pCount,
	SpotLight* sLights, unsigned int sCount,
	float time, const Frustum* frustum, Shader* overrideShader, float screenWidth, float screenHeight, class Renderer* renderer, 
	GLuint sceneDepthTexture, GLuint reflectionTexture, GLuint refractionTexture, glm::vec4 clipPlane, glm::mat4 shadowTransform, const GraphicsSettings* gs,
	float customCullDistance)
{
	// Object cost breakdown (DebugOverlay) measures the main view only: reflections and
	// cubemap captures have no depth texture, shadow and picking passes an override shader
	DebugOverlay* profiler = (!overrideShader && sceneDepthTexture != 0) ? DebugOverlay::GetInstance() : nullptr;

	struct Batch {
		Mesh* mesh;
		Material* material;
		Texture* texture;
		Texture* normalMap;
		bool isSelected;
		std::vector<glm::mat4> matrices;
	};
	std::vector<Batch> batchList;

	GLuint lastShaderID = 0;
	// Depth texture bound to shaders' sceneDepthMap. Switched to a copy for the water pass
	// (water writes depth, so it must not sample the live depth attachment).
	GLuint sceneDepthReadTexture = sceneDepthTexture;

	auto PrepareShader = [&](Shader* s) {
		if (!s) return;
		if (s->GetShaderID() != lastShaderID) {
			s->UseShader();
			lastShaderID = s->GetShaderID();

			// Prevent state leakage from batch rendering
			GLint useInstLoc = glGetUniformLocation(s->GetShaderID(), "useInstancing");
			if (useInstLoc != -1) glUniform1i(useInstLoc, 0);

			// Upload Globals
			GLint projLoc = s->GetProjectionLocation();
			GLint viewLoc = s->GetViewLocation();
			GLint eyeLoc = s->GetEyePositionLocation();
			GLint timeLoc = glGetUniformLocation(s->GetShaderID(), "time");

			if (projLoc != -1) glUniformMatrix4fv(projLoc, 1, GL_FALSE, glm::value_ptr(projection));
			if (viewLoc != -1) glUniformMatrix4fv(viewLoc, 1, GL_FALSE, glm::value_ptr(view));
			if (eyeLoc != -1) glUniform3f(eyeLoc, cameraPos.x, cameraPos.y, cameraPos.z);
			if (timeLoc != -1) glUniform1f(timeLoc, time);
			
			GLint clipLoc = glGetUniformLocation(s->GetShaderID(), "clipPlane");
			if (clipLoc != -1) glUniform4fv(clipLoc, 1, glm::value_ptr(clipPlane));
			SetWaterClipUniforms(s->GetShaderID(), clipPlane != glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
			
			GLint depthMapLoc = glGetUniformLocation(s->GetShaderID(), "sceneDepthMap");
			if (depthMapLoc != -1) {
				glActiveTexture(GL_TEXTURE14);
				glBindTexture(GL_TEXTURE_2D, sceneDepthReadTexture);
				glUniform1i(depthMapLoc, 14); // Binding 14
			}

			GLint reflectionMapLoc = glGetUniformLocation(s->GetShaderID(), "reflectionMap");
			if (reflectionMapLoc != -1) {
				glActiveTexture(GL_TEXTURE15);
				glBindTexture(GL_TEXTURE_2D, reflectionTexture);
				glUniform1i(reflectionMapLoc, 15); // Binding 15
			}

			GLint refractionMapLoc = glGetUniformLocation(s->GetShaderID(), "refractionMap");
			if (refractionMapLoc != -1) {
				glActiveTexture(GL_TEXTURE16);
				glBindTexture(GL_TEXTURE_2D, refractionTexture);
				glUniform1i(refractionMapLoc, 16); // Binding 16
			}

			GLint skyboxLoc = glGetUniformLocation(s->GetShaderID(), "skybox");
			if (skyboxLoc != -1 && renderer) {
				glActiveTexture(GL_TEXTURE2);
				// Prefer the scene cubemap: it captures sky + all other models,
				// so reflective objects (spheres, statues) correctly mirror the scene.
				// If currently rendering a cubemap face, fall back to avoid feedback loops.
				GLuint sceneCubemap = (!renderer->IsRenderingCubemap()) ? renderer->GetSceneCubemapID() : 0;
				if (sceneCubemap != 0) {
					glBindTexture(GL_TEXTURE_CUBE_MAP, sceneCubemap);
				} else if (gs && gs->volumetricSkyEnabled) {
					glBindTexture(GL_TEXTURE_CUBE_MAP, renderer->GetProceduralSkyTextureID());
				} else {
					glBindTexture(GL_TEXTURE_CUBE_MAP, renderer->GetSkybox().GetTextureID());
				}
				glUniform1i(skyboxLoc, 2);
			}

			// Water: the camera's surroundings, for reflections screen space can't see
			GLint cameraProbeLoc = glGetUniformLocation(s->GetShaderID(), "cameraProbe");
			if (cameraProbeLoc != -1) {
				GLuint probe = (renderer && !renderer->IsRenderingCubemap()) ? renderer->GetCameraProbeID() : 0;
				glActiveTexture(GL_TEXTURE0 + 34);
				glBindTexture(GL_TEXTURE_CUBE_MAP, probe);
				glUniform1i(cameraProbeLoc, 34);
				glUniform1i(glGetUniformLocation(s->GetShaderID(), "cameraProbeValid"), probe != 0 ? 1 : 0);
			}

			// Screen size is required for depth sampling via gl_FragCoord
			GLint screenSizeLoc = glGetUniformLocation(s->GetShaderID(), "screenSize");
			if (screenSizeLoc != -1) glUniform2f(screenSizeLoc, screenWidth > 0.0f ? screenWidth : 1920.0f, screenHeight > 0.0f ? screenHeight : 1080.0f);

			waterFoam.Bind(s->GetShaderID()); // Water shaders: obstacle foam map + foam pattern

			// Water shaders add the fog along their reflections themselves (the volumetric fog
			// only covers the way from the camera to the surface)
			const GraphicsSettings* fogSettings = gs ? gs : graphicsSettings;
			if (fogSettings && dLight) s->SetAnalyticFog(*fogSettings, *dLight);
			GLint waterDetailLoc = glGetUniformLocation(s->GetShaderID(), "waterDetail");
			if (waterDetailLoc != -1) glUniform1f(waterDetailLoc, fogSettings ? fogSettings->waterDetail : 1.0f);
			GLint waterCausticsLoc = glGetUniformLocation(s->GetShaderID(), "waterCaustics");
			if (waterCausticsLoc != -1) glUniform1f(waterCausticsLoc, fogSettings ? fogSettings->waterCaustics : 0.0f);
			GLint mirrorLoc = glGetUniformLocation(s->GetShaderID(), "waterMirrorPlane");
			if (mirrorLoc != -1) {
				const GLuint id = s->GetShaderID();
				const bool on = reflectionTexture != 0 && planarMirrors[0].colour != 0;
				const glm::vec4 planes[2] = { planarMirrors[0].plane, planarMirrors[1].plane };
				const glm::mat4 cameras[2] = { planarMirrors[0].viewProj, planarMirrors[1].viewProj };
				glUniform4fv(mirrorLoc, 2, glm::value_ptr(planes[0]));
				glUniformMatrix4fv(glGetUniformLocation(id, "waterMirrorViewProj"), 2, GL_FALSE, glm::value_ptr(cameras[0]));
				glUniform2f(glGetUniformLocation(id, "waterMirrorShare"), on ? planarPresence * planarBlend : 0.0f, on ? planarPresence * (1.0f - planarBlend) : 0.0f);
				glUniformMatrix4fv(glGetUniformLocation(id, "viewProjection"), 1, GL_FALSE, glm::value_ptr(projection * view));
				glUniform1i(glGetUniformLocation(id, "waterVoting"), waterVoting ? 1 : 0);
				glActiveTexture(GL_TEXTURE21);
				glBindTexture(GL_TEXTURE_2D, on ? planarMirrors[1].colour : 0);
				glUniform1i(glGetUniformLocation(id, "reflectionMapBefore"), 21);
			}

			if (dLight) s->SetDirectionalLight(dLight);
			if (pLights) s->SetPointLights(pLights, pCount, 4, 0);
			if (sLights) s->SetSpotLights(sLights, sCount, 4 + pCount, pCount);

			if (dLight) {
				// For CSM, the shadow map binding and matrix updates are handled by the Renderer
				// before calling RenderAll, to avoid redundant state changes in the batch loop.
				// However, if we are not using an override shader (main pass), we ensure split distances are set.
				if (!overrideShader) {
					s->SetCascadedShadows(*dLight);
					// View matrix for depth calculation
					GLint vLoc = glGetUniformLocation(s->GetShaderID(), "viewMatrix");
					if (vLoc != -1) {
						glUniformMatrix4fv(vLoc, 1, GL_FALSE, glm::value_ptr(view));
					}

					// Bind shadow maps for main pass shaders
					s->SetDirectionalShadowMap(3);
					s->SetDirectionalShadowColorMap(20);
				} else {
					// For override shaders (like shadow pass), we need to upload the single shadow transform
					GLint lightTransLoc = glGetUniformLocation(s->GetShaderID(), "directionalLightTransform");
					if (lightTransLoc != -1) {
						glUniformMatrix4fv(lightTransLoc, 1, GL_FALSE, glm::value_ptr(shadowTransform));
					}
				}
			}
		}
	};

	std::unordered_set<GameObject*> selectedObjs;
	if (!overrideShader) {
		for (int idx : selectedObjectIndices) {
			if (idx >= 0 && idx < (int)objects.size()) {
				selectedObjs.insert(objects[idx]);
			}
		}
	}

	std::vector<std::pair<GameObject*, bool>> debugCullingList;
	bool debugShowCulling = (!overrideShader && graphicsSettings && graphicsSettings->debugShowCulling);
	
	// GPU occlusion results apply to the main view only
	const bool useObjectOcclusion = !overrideShader && sceneDepthTexture != 0 && graphicsSettings && graphicsSettings->enableOcclusionCulling && hizTexture != 0;

	auto RenderQueue = [&](const std::vector<GameObject*>& queue) {
		std::vector<Batch> localBatchList;

		// 1. Collect and Render Single Objects
		for (auto* obj : queue) {
			if (!obj->GetVisible()) continue;
			if (obj == excludeObject) continue;
			
			Mesh* msh = obj->GetMesh();
			Model* mdl = obj->GetModel();
			Material* mat = obj->GetMaterial();
			Texture* tex = obj->GetTexture();
			Texture* norm = obj->GetNormalMap();

			if (!msh && !mdl) continue;
			// Water casts no shadow (it is translucent; its ribbons and skirts run under the banks and
			// would print dark slabs on the ground beside them)
			if (overrideShader && IsWaterObject(obj)) continue;

			// ===== MULTI-LAYER CULLING PIPELINE =====
			bool isCulled = false;

			if (frustum || customCullDistance > 0.0f) {
				glm::vec3 bmin, bmax;
				obj->GetWorldBounds(bmin, bmax);
 
				// GEOMETRIC SHRINK: Pull the AABB inside by a tiny amount (2cm). 
				// This helps with precision issues without culling thin objects like trees.
				float shrinkAmount = 0.02f;
				bmin += glm::vec3(shrinkAmount);
				bmax -= glm::vec3(shrinkAmount);
				// Ensure we didn't invert the box for tiny objects
				if (bmin.x > bmax.x) std::swap(bmin.x, bmax.x);
				if (bmin.y > bmax.y) std::swap(bmin.y, bmax.y);
				if (bmin.z > bmax.z) std::swap(bmin.z, bmax.z);
 
				bool isWater = IsWaterObject(obj);
 
				bool cameraInside = (cameraPos.x >= bmin.x && cameraPos.x <= bmax.x && 
									 cameraPos.z >= bmin.z && cameraPos.z <= bmax.z);
 
				bool isReflection = (!overrideShader && sceneDepthTexture == 0);
 
				if (!cameraInside && !isWater && !isReflection) 
				{
					float dx = glm::max(bmin.x - cameraPos.x, glm::max(0.0f, cameraPos.x - bmax.x));
					float dy = glm::max(bmin.y - cameraPos.y, glm::max(0.0f, cameraPos.y - bmax.y));
					float dz = glm::max(bmin.z - cameraPos.z, glm::max(0.0f, cameraPos.z - bmax.z));
					float distSq = dx*dx + dy*dy + dz*dz;
 
					float maxDist = customCullDistance > 0.0f ? customCullDistance : 2000.0f;
					if (customCullDistance <= 0.0f && graphicsSettings) {
						maxDist = overrideShader ? graphicsSettings->shadowDistance : graphicsSettings->renderDistance;
					}
 
					glm::vec3 sphereCenter; float sphereRadius;
					obj->GetWorldBoundingSphere(sphereCenter, sphereRadius);
					// Big objects stay visible further, like the instanced groups (InstancedGroup::
					// DrawDistanceScale): a 2 km terrain chunk was cut 1 km away while its trees,
					// river and lake (drawn further) floated over nothing. Not for shadows.
					if (!overrideShader && customCullDistance <= 0.0f) maxDist *= glm::clamp(sphereRadius / 2.0f, 1.0f, 10.0f);

					if (distSq > maxDist * maxDist) isCulled = true;
					else if (frustum && !frustum->IsSphereVisible(sphereCenter, sphereRadius)) isCulled = true;
					else if (frustum && !overrideShader && screenHeight > 0.0f && !Frustum::IsLargeEnough(sphereCenter, sphereRadius, 0.5f, projection, screenHeight, cameraPos)) isCulled = true;
					else if (frustum && !frustum->IsBoxVisible(bmin, bmax)) isCulled = true;
					// GPU occlusion culling (object_cull.glsl), results a few frames old.
					// CRITICAL: We must NOT apply camera-based occlusion culling during override shader passes (like shadow maps).
					// Shadow casting objects must be rendered into the shadow map even if they are occluded from the player's view.
					else if (useObjectOcclusion && frustum && occludedObjects.count(obj)) isCulled = true;
				}
			}

			// Secondary views (the water's mirror, probe faces): only what they see
			if (!isCulled && frustum && !overrideShader && sceneDepthTexture == 0) {
				glm::vec3 fmin, fmax;
				obj->GetWorldBounds(fmin, fmax);
				if (!frustum->IsBoxVisible(fmin, fmax)) isCulled = true;
			}

			if (debugShowCulling) debugCullingList.push_back({ obj, isCulled });
			
			// If culled, skip the normal rendering paths.
			// If we are in debug mode, we still continue so we don't draw the solid mesh,
			// leaving only the red wireframe from the debug list.
			if (isCulled) continue;

			Shader* targetShader = overrideShader ? overrideShader : ((mat && mat->GetShader()) ? mat->GetShader() : mainShader);
			if (!targetShader) continue;

			bool hasLayers = !obj->GetTextureLayers().empty();
			bool isPickingPass = (overrideShader && pickingInitialized && overrideShader->GetShaderID() == pickingShader.GetShaderID());
			bool isSelected = false;
			if (!overrideShader && selectedObjs.size() > 1) {
				isSelected = selectedObjs.find(obj) != selectedObjs.end();
			}

			if (msh && !mdl && msh->IsInstanced() && !hasLayers && !isPickingPass) {
				bool isShadowPass = (overrideShader && renderer && (overrideShader->GetShaderID() == renderer->GetDirectionalShadowShader().GetShaderID() || overrideShader->GetShaderID() == renderer->GetTessShadowShader().GetShaderID()));
				
				bool found = false;
				for (auto& b : localBatchList) {
					// AGGRESSIVE SHADOW BATCHING: If it's a shadow pass, ignore material/texture for opaque objects
					if (b.mesh == msh && b.isSelected == isSelected) {
						if (isShadowPass) {
							b.matrices.push_back(obj->GetWorldMatrix());
							found = true;
							break;
						} else if (b.material == mat && b.texture == tex && b.normalMap == norm) {
							b.matrices.push_back(obj->GetWorldMatrix());
							found = true;
							break;
						}
					}
				}
				if (!found) localBatchList.push_back({ msh, mat, tex, norm, isSelected, {obj->GetWorldMatrix()} });
			} else {
				if (!isCulled) {
					PrepareShader(targetShader);

					// === FAST SHADOW PATH ===
					// For shadow/override passes, skip ALL material, texture, LOD debug overhead.
					// The shadow shader only needs: model matrix + vertex positions.
					// This eliminates ~40 wasted uniform uploads per object per shadow cascade.
					if (overrideShader && msh) {
						glm::mat4 modelMatrix = obj->GetWorldMatrix();
						glUniformMatrix4fv(targetShader->GetModelLocation(), 1, GL_FALSE, glm::value_ptr(modelMatrix));
						
						// Handle transparency for shadow color mapping
						GLint alphaLoc = glGetUniformLocation(targetShader->GetShaderID(), "materialAlpha");
						if (alphaLoc != -1) {
							glUniform1f(alphaLoc, mat ? mat->GetAlpha() : 1.0f);
						}
						
						// Configure diffuse texture: if present, bind it and enable useDiffuseTexture;
						// otherwise, explicitly disable useDiffuseTexture to prevent alpha-discarding.
						GLint useDiffuseLoc = glGetUniformLocation(targetShader->GetShaderID(), "useDiffuseTexture");
						// Imported models keep their diffuse in texture layer 0 (same fallback as
						// GameObject::RenderSingle), otherwise cutout cards cast solid rectangles
						Texture* tex = obj->GetTexture();
						if (!tex && !obj->GetTextureLayers().empty()) tex = obj->GetTextureLayers()[0].texture;
						if (tex && useDiffuseLoc != -1) {
							glUniform1i(useDiffuseLoc, 1);
							GLint texLoc = glGetUniformLocation(targetShader->GetShaderID(), "theTexture");
							if (texLoc != -1) glUniform1i(texLoc, 0);
							tex->UseTexture();
						} else if (useDiffuseLoc != -1) {
							glUniform1i(useDiffuseLoc, 0);
						}
						
						msh->RenderMesh();
					}
					// For override shader with model (no mesh), use simplified render
					else if (overrideShader && mdl) {
						glm::mat4 modelMatrix = obj->GetWorldMatrix();
						glUniformMatrix4fv(targetShader->GetModelLocation(), 1, GL_FALSE, glm::value_ptr(modelMatrix));

						// Ensure useDiffuseTexture is disabled since RenderModelGeometryOnly does not bind textures
						GLint useDiffuseLoc = glGetUniformLocation(targetShader->GetShaderID(), "useDiffuseTexture");
						if (useDiffuseLoc != -1) {
							glUniform1i(useDiffuseLoc, 0);
						}

						mdl->RenderModelGeometryOnly();
					}
					// === FULL RENDER PATH (main pass only) ===
					else {
					bool renderAsTessellated = false;
					if (obj->GetUseTessellation() && renderer) {
						bool hasDispMap = false;
						float maxTiling = 1.0f;
						for (const auto& layer : obj->GetTextureLayers()) {
							if (layer.displacementMap) {
								hasDispMap = true;
								if (layer.tiling > maxTiling) maxTiling = layer.tiling;
							}
						}

						if (hasDispMap && msh) {
							Shader* tessShaderToUse = nullptr;
							bool isShadowPass = (overrideShader && renderer && overrideShader->GetShaderID() == renderer->GetDirectionalShadowShader().GetShaderID());
							if (isShadowPass) tessShaderToUse = &renderer->GetTessShadowShader();
							else if (!overrideShader) tessShaderToUse = &renderer->GetTessShader();

							if (tessShaderToUse && tessShaderToUse->GetShaderID() != 0) {
								renderAsTessellated = true;
								PrepareShader(tessShaderToUse);
								targetShader = tessShaderToUse;
								GLuint sid = tessShaderToUse->GetShaderID();
								GLint maxTilingLoc = glGetUniformLocation(sid, "maxLayerTiling");
								if (maxTilingLoc != -1) glUniform1f(maxTilingLoc, maxTiling);
								if (isShadowPass) {
									GLint lightTransLoc = glGetUniformLocation(sid, "directionalLightTransform");
									if (lightTransLoc != -1) glUniformMatrix4fv(lightTransLoc, 1, GL_FALSE, glm::value_ptr(shadowTransform));
								}
							}
						}
					}

					// Per-object cost tracking (main view only)
					if (profiler) profiler->BeginObject(obj->GetName(), mdl ? (int)mdl->GetMeshCount() : 1);

					// Cache uniform locations per shader to avoid 8x glGetUniformLocation per object
					static struct CachedLocs {
						GLuint shaderID = 0;
						GLint baseColor, useNormalMap, useDiffuseTexture, theTexture, normalMap;
						GLint probeParallax, probePosition, probeBoxMin, probeBoxMax, reflectionDeferred;
					} cachedRenderLocs;
					
					GLuint sid = targetShader->GetShaderID();
					if (cachedRenderLocs.shaderID != sid) {
						cachedRenderLocs.shaderID = sid;
						cachedRenderLocs.baseColor = glGetUniformLocation(sid, "material.baseColor");
						cachedRenderLocs.useNormalMap = glGetUniformLocation(sid, "useNormalMap");
						cachedRenderLocs.useDiffuseTexture = glGetUniformLocation(sid, "useDiffuseTexture");
						cachedRenderLocs.theTexture = glGetUniformLocation(sid, "theTexture");
						cachedRenderLocs.normalMap = glGetUniformLocation(sid, "normalMap");
						cachedRenderLocs.probeParallax = glGetUniformLocation(sid, "probeParallax");
						cachedRenderLocs.probePosition = glGetUniformLocation(sid, "probePosition");
						cachedRenderLocs.probeBoxMin = glGetUniformLocation(sid, "probeBoxMin");
						cachedRenderLocs.probeBoxMax = glGetUniformLocation(sid, "probeBoxMax");
						cachedRenderLocs.reflectionDeferred = glGetUniformLocation(sid, "reflectionDeferred");
					}

					// Bind the object's custom local cubemap if it exists
					bool boundCustomCubemap = false;
					if (!overrideShader && renderer && !renderer->IsRenderingCubemap()) {
						GLuint customCubemap = obj->GetCustomCubemapID();
						if (customCubemap != 0) {
							glActiveTexture(GL_TEXTURE2);
							glBindTexture(GL_TEXTURE_CUBE_MAP, customCubemap);
							boundCustomCubemap = true;
						}
					}

					// The object's reflection probe: parallax-corrected lookups against its proxy box
					bool deferReflection = false;
					if (cachedRenderLocs.probeParallax != -1) {
						glm::vec3 probePos, probeMin, probeMax;
						bool parallax = boundCustomCubemap && renderer->GetReflectionProbe(obj, probePos, probeMin, probeMax);
						glUniform1i(cachedRenderLocs.probeParallax, parallax ? 1 : 0);
						if (parallax) {
							glUniform3fv(cachedRenderLocs.probePosition, 1, glm::value_ptr(probePos));
							glUniform3fv(cachedRenderLocs.probeBoxMin, 1, glm::value_ptr(probeMin));
							glUniform3fv(cachedRenderLocs.probeBoxMax, 1, glm::value_ptr(probeMax));
						}
						// Main view with SSR: the reflection goes to attachments 2-4 for the SSR pass
						Material* reflMat = obj->GetMaterial();
						if (reflMat && reflMat->GetReflectivity() > 0.0f && Reflections::GetTarget() != 0 && cachedRenderLocs.reflectionDeferred != -1) {
							GLint drawFbo = 0;
							glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
							deferReflection = (GLuint)drawFbo == Reflections::GetTarget();
						}
						if (cachedRenderLocs.reflectionDeferred != -1) glUniform1i(cachedRenderLocs.reflectionDeferred, deferReflection ? 1 : 0);
						if (deferReflection) {
							Reflections::Use();
							static const GLenum buffers[5] = { GL_COLOR_ATTACHMENT0, GL_NONE, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3, GL_COLOR_ATTACHMENT4 };
							glDrawBuffers(5, buffers);
							// The data targets are written as is: the transparency blending of the
							// colour would mix them (their alpha is not an opacity)
							for (GLuint i = 2; i < 5; i++) glDisablei(GL_BLEND, i);
						}
					}

					obj->RenderSingle(
						targetShader->GetModelLocation(), targetShader->GetSpecularIntensityLocation(), targetShader->GetShininessLocation(),
						cachedRenderLocs.baseColor,
						targetShader->GetTilingLocation(), targetShader->GetOffsetLocation(),
						cachedRenderLocs.useNormalMap,
						cachedRenderLocs.useDiffuseTexture,
						cachedRenderLocs.theTexture,
						cachedRenderLocs.normalMap,
						cameraPos, graphicsSettings, sid, targetShader->HasTessellation(),
						sceneDepthTexture == 0 ? 0.5f : 1.0f // Secondary views (reflection) switch sooner
					);

					if (deferReflection) {
						glDrawBuffer(GL_COLOR_ATTACHMENT0);
						glUniform1i(cachedRenderLocs.reflectionDeferred, 0);
						if (glIsEnabledi(GL_BLEND, 0)) for (GLuint i = 2; i < 5; i++) glEnablei(GL_BLEND, i);
					}

					// Restore default/procedural skybox cube map
					if (boundCustomCubemap) {
						glActiveTexture(GL_TEXTURE2);
						GLuint sceneCubemap = renderer->GetSceneCubemapID();
						if (sceneCubemap != 0) {
							glBindTexture(GL_TEXTURE_CUBE_MAP, sceneCubemap);
						} else if (gs && gs->volumetricSkyEnabled) {
							glBindTexture(GL_TEXTURE_CUBE_MAP, renderer->GetProceduralSkyTextureID());
						} else {
							glBindTexture(GL_TEXTURE_CUBE_MAP, renderer->GetSkybox().GetTextureID());
						}
					}

					if (profiler) profiler->EndObject();
					} // end full render path
				}
			}
		}

		// 2. Render Batches
		for (auto& b : localBatchList) {
			if (b.matrices.empty()) continue;
			Shader* targetShader = overrideShader ? overrideShader : ((b.material && b.material->GetShader()) ? b.material->GetShader() : mainShader);
			if (!targetShader) continue;
			PrepareShader(targetShader);

			if (b.material) {
				b.material->UseMaterial(targetShader->GetSpecularIntensityLocation(), targetShader->GetShininessLocation(), glGetUniformLocation(targetShader->GetShaderID(), "material.baseColor"), targetShader->GetTilingLocation(), targetShader->GetOffsetLocation());
				b.material->Bind(targetShader->GetShaderID());
				GLint alphaLoc = glGetUniformLocation(targetShader->GetShaderID(), "materialAlpha");
				if (alphaLoc != -1) glUniform1f(alphaLoc, b.material->GetAlpha());
			} else {
				glUniform1f(targetShader->GetSpecularIntensityLocation(), 0.0f);
				glUniform1f(targetShader->GetShininessLocation(), 1.0f);
				GLint baseColorLoc = glGetUniformLocation(targetShader->GetShaderID(), "material.baseColor");
				if (baseColorLoc != -1) {
					glUniform4f(baseColorLoc, 1.0f, 1.0f, 1.0f, 1.0f);
				}
				glUniform2f(targetShader->GetTilingLocation(), 1.0f, 1.0f);
				glUniform2f(targetShader->GetOffsetLocation(), 0.0f, 0.0f);
				GLint alphaLoc = glGetUniformLocation(targetShader->GetShaderID(), "materialAlpha");
				if (alphaLoc != -1) glUniform1f(alphaLoc, 1.0f);
			}

			GLint useDiffuseLoc = glGetUniformLocation(targetShader->GetShaderID(), "useDiffuseTexture");
			GLint texLoc = glGetUniformLocation(targetShader->GetShaderID(), "theTexture");
			if (b.texture) {
				if (useDiffuseLoc != -1) glUniform1i(useDiffuseLoc, 1);
				if (texLoc != -1) glUniform1i(texLoc, 0);
				b.texture->UseTexture();
			} else {
				if (useDiffuseLoc != -1) glUniform1i(useDiffuseLoc, 0);
			}

			GLint useNormalLoc = glGetUniformLocation(targetShader->GetShaderID(), "useNormalMap");
			GLint normLoc = glGetUniformLocation(targetShader->GetShaderID(), "normalMap");
			if (!overrideShader && b.normalMap) {
				if (useNormalLoc != -1) glUniform1i(useNormalLoc, 1);
				if (normLoc != -1) glUniform1i(normLoc, 1);
				b.normalMap->UseNormalMap();
			} else {
				if (useNormalLoc != -1) glUniform1i(useNormalLoc, 0);
			}

			GLint uLayerCountLoc = glGetUniformLocation(targetShader->GetShaderID(), "textureLayerCount");
			if (uLayerCountLoc != -1) glUniform1i(uLayerCountLoc, 0);
			GLint instLoc = glGetUniformLocation(targetShader->GetShaderID(), "useInstancing");
			if (instLoc != -1) glUniform1i(instLoc, 1);
			if (profiler) profiler->BeginObject("[Static batches]", 1);
			b.mesh->RenderInstancedMesh((unsigned int)b.matrices.size(), b.matrices.data());
			if (profiler) profiler->EndObject();
			if (instLoc != -1) glUniform1i(instLoc, 0);
		}
	};

	std::vector<GameObject*> opaqueObjects;
	std::vector<GameObject*> transparentObjects;
	std::unordered_set<GameObject*> processed;	std::function<void(GameObject*)> CollectRecursive = [&](GameObject* obj) {
		if (!obj || !obj->GetVisible() || processed.find(obj) != processed.end()) return;
		processed.insert(obj);

		if (obj->GetMesh() || obj->GetModel()) {
			Material* mat = obj->GetMaterial();
			// If it's an override shader pass (like shadows), we don't care about sorting or depth masks; render all in opaque bucket
			if (overrideShader || (mat && mat->GetAlpha() >= 0.99f) || !mat) {
				opaqueObjects.push_back(obj);
			} else {
				transparentObjects.push_back(obj);
			}
		}
		for (auto* child : obj->GetChildren()) CollectRecursive(child);
	};

	// Only start recursion from roots or objects whose parents are NOT in the scene list
	// This ensures we catch everything exactly once regardless of how it was added.
	std::unordered_set<GameObject*> inScene;
	for (auto* obj : objects) if (obj->GetParent()) { inScene.insert(objects.begin(), objects.end()); break; }
	for (auto* obj : objects) {
		if (!obj->GetParent() || !inScene.count(obj->GetParent())) CollectRecursive(obj);
	}

	// ================================================================
	// GPU-Driven Object Occlusion Culling
	// Dispatch compute shader to test all objects against the Hi-Z pyramid of the last frame, and
	// take the newest results the GPU has ready (never waits for them).
	// ================================================================
	std::vector<GameObject*> allCullObjects;

	const glm::vec3 cameraDir = -glm::vec3(view[0][2], view[1][2], view[2][2]);
	if (useObjectOcclusion) {
		// Build flat list of all objects for culling (opaque + transparent)
		allCullObjects.reserve(opaqueObjects.size() + transparentObjects.size());
		for (auto* obj : opaqueObjects) allCullObjects.push_back(obj);
		for (auto* obj : transparentObjects) allCullObjects.push_back(obj);

		if (profiler) profiler->BeginObject("[Occlusion: object cull]", 0);
		CollectObjectCull(cameraPos, cameraDir);
		DispatchObjectCull(projection, (int)screenWidth, (int)screenHeight, allCullObjects);
		if (profiler) profiler->EndObject();
	}

	// 1. Opaque objects (they write depth). In the colour views they are drawn after the instanced
	// groups' first phase, below: the terrain, layers of textures deep, then only shades the pixels
	// the trees and the grass leave free. The Hi-Z pyramid is built from both.
	const bool drawsGroups = !overrideShader && !instancedGroups.empty() && cullShader && instancedRenderShader;
	if (!drawsGroups) RenderQueue(opaqueObjects);

	// ================================================================
	// GPU-Driven Instanced Groups (grass, foliage, rocks, etc.)
	// They are opaque too and are drawn BEFORE the refraction capture and the water: rocks,
	// logs and plants standing in a lake or river must be in the refraction (their submerged
	// part is seen through the water, tinted) and in the depth the water reads
	// (intersection foam and absorption around them).
	// These bypass the entire GameObject pipeline for maximum performance.
	// NOTE: Shadow pass for instanced groups is handled separately by
	// Renderer::DirectionalShadowMapPass() via CullAndDrawShadow(),
	// which uses a dedicated instanced shadow vertex shader.
	// We skip instanced groups here when overrideShader is set (shadow/picking pass).
	// ================================================================
	if (drawsGroups) {
		GLint polygonMode[2] = { GL_FILL, GL_FILL };
		glGetIntegerv(GL_POLYGON_MODE, polygonMode);

		// Sanitize GL state before GPU-driven instanced rendering.
		// Previous passes (opaque objects, texture layers, Hi-Z compute) may leave
		// stale state that causes intermittent rendering glitches (hollow/dark meshes)
		// especially on AMD drivers.
		auto InstancedState = [&]() {
			glDepthMask(GL_TRUE);
			glEnable(GL_DEPTH_TEST);
			glDepthFunc(GL_LESS);
			glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

			// Unbind any stale VAO/VBO state from previous draw calls
			glBindVertexArray(0);
			glBindBuffer(GL_ARRAY_BUFFER, 0);

			// Disable face culling for instanced foliage — grass blades, flowers, etc.
			// are thin double-sided geometry that must be visible from both sides.
			glDisable(GL_CULL_FACE);
		};
		auto DrawOpaqueObjects = [&]() {
			glEnable(GL_CULL_FACE);
			glPolygonMode(GL_FRONT_AND_BACK, polygonMode[0]); // Wireframe view
			lastShaderID = 0; // The groups bound their own programs
			RenderQueue(opaqueObjects);
			InstancedState();
		};
		InstancedState();

		// Determine if we can do two-phase occlusion culling:
		// Need a valid depth texture + occlusion culling enabled in settings
		bool useTwoPhase = (sceneDepthTexture != 0 && graphicsSettings && graphicsSettings->enableOcclusionCulling);

		// ================================================================
		// Helper lambda: bind all lighting/material uniforms for a group's shader
		// ================================================================
		Shader* lastShader = nullptr;
		auto BindSceneState = [&](Shader* targetRenderShader) {
			{
				targetRenderShader->UseShader();
				GLuint sid = targetRenderShader->GetShaderID();

				GLint eyeLoc = targetRenderShader->GetEyePositionLocation();
				if (eyeLoc != -1) glUniform3f(eyeLoc, cameraPos.x, cameraPos.y, cameraPos.z);

				if (dLight) {
					targetRenderShader->SetDirectionalLight(dLight);
					
					targetRenderShader->SetCascadedShadows(*dLight);
					
					GLint vLoc = glGetUniformLocation(sid, "viewMatrix");
					if (vLoc != -1) {
						glUniformMatrix4fv(vLoc, 1, GL_FALSE, glm::value_ptr(view));
					}
					
					dLight->GetShadowMap()->Read(GL_TEXTURE3);
					targetRenderShader->SetDirectionalShadowMap(3);
				}
				if (pLights) targetRenderShader->SetPointLights(pLights, pCount, 4, 0);
				if (sLights) targetRenderShader->SetSpotLights(sLights, sCount, 4 + pCount, pCount);

				GLint timeLoc = glGetUniformLocation(sid, "time");
				if (timeLoc != -1) glUniform1f(timeLoc, time);

				GLint clipLoc = glGetUniformLocation(sid, "clipPlane");
				if (clipLoc != -1) {
					glUniform4fv(clipLoc, 1, glm::value_ptr(clipPlane));
				}
				SetWaterClipUniforms(sid, clipPlane != glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));

				GLint depthMapLoc = glGetUniformLocation(sid, "sceneDepthMap");
				if (depthMapLoc != -1) {
					glActiveTexture(GL_TEXTURE14);
					glBindTexture(GL_TEXTURE_2D, sceneDepthTexture);
					glUniform1i(depthMapLoc, 14);
				}

				GLint reflectionMapLoc = glGetUniformLocation(sid, "reflectionMap");
				if (reflectionMapLoc != -1) {
					glActiveTexture(GL_TEXTURE15);
					glBindTexture(GL_TEXTURE_2D, reflectionTexture);
					glUniform1i(reflectionMapLoc, 15);
				}

				GLint skyboxLoc = glGetUniformLocation(sid, "skybox");
				if (skyboxLoc != -1 && renderer) {
					glActiveTexture(GL_TEXTURE2);
					if (gs && gs->volumetricSkyEnabled) {
						glBindTexture(GL_TEXTURE_CUBE_MAP, renderer->GetProceduralSkyTextureID());
					} else {
						glBindTexture(GL_TEXTURE_CUBE_MAP, renderer->GetSkybox().GetTextureID());
					}
					glUniform1i(skyboxLoc, 2);
				}

				GLint screenSizeLoc = glGetUniformLocation(sid, "screenSize");
				if (screenSizeLoc != -1) glUniform2f(screenSizeLoc, screenHeight > 0.0f ? (screenHeight * ((projection[0][0]) > 0 ? (projection[1][1] / projection[0][0]) : 1.77f)) : 1920.0f, screenHeight > 0.0f ? screenHeight : 1080.0f);

				if (dLight) {
					dLight->GetShadowMap()->ReadColor(GL_TEXTURE20);
					GLint scmLoc = glGetUniformLocation(sid, "directionalShadowColorMap");
					if (scmLoc != -1) glUniform1i(scmLoc, 20);
				}
			}
		};
		auto BindShaderState = [&](InstancedGroup* group) -> Shader* {
			Shader* targetRenderShader = instancedRenderShader;
			if (renderer && group->GetMaterial() && group->GetMaterial()->GetShader()) {
				targetRenderShader = renderer->GetInstancedShader(group->GetMaterial()->GetShader());
			}
			if (targetRenderShader != lastShader) {
				BindSceneState(targetRenderShader);
				lastShader = targetRenderShader;
			}
			return targetRenderShader;
		};

		// Tree impostors are lit like the meshes: same lights, cascades and clip plane, bound once
		// per call (their own uniforms are set per group, InstancedGroup::DrawImpostors)
		if (Shader* impostorShader = impostors.GetShader()) {
			BindSceneState(impostorShader);
			lastShader = nullptr;
		}

		// Secondary views (water reflection, cubemap captures) have no depth texture: cheaper
		// LODs and far less grass — nobody looks at a reflection that closely
		const GraphicsSettings* passSettings = gs ? gs : graphicsSettings;
		bool secondaryView = (sceneDepthTexture == 0);
		InstancedGroup::CullPass pass = InstancedGroup::CameraPass(projection, view, cameraPos, passSettings,
			secondaryView ? 0.5f : 1.0f, secondaryView ? 0.3f : 1.0f);
		pass.screenSize = glm::vec2(screenWidth, screenHeight);
		if (secondaryView) {
			// The surroundings are captured for soft reflections: the near ones are enough. The water's
			// mirror shows all the camera sees: the trees of a far bank are impostors, cheap ones, and
			// a mirror that ends before the bank does shows the sky between those it still has
			if (renderer && renderer->IsRenderingCubemap()) {
				pass.maxDrawDistance = std::min(pass.maxDrawDistance, 400.0f);
				pass.sizeScaledDistance = false;
			}
			pass.detailMaxDistance = 140.0f;	// Grass on the far bank: without it the mirror looked through the bank
		}

		auto DrawAllGroups = [&]() {
			for (auto* group : instancedGroups) {
				if (!group) continue;
				Shader* targetRenderShader = BindShaderState(group);
				if (profiler) {
					// "Scatter_Instanced_5005_Cedar A_Leaves" -> "Cedar A_Leaves [GPU]"
					std::string label = group->GetName();
					const std::string prefix = "Scatter_Instanced_";
					if (label.rfind(prefix, 0) == 0) {
						size_t idEnd = label.find('_', prefix.size());
						if (idEnd != std::string::npos) label = label.substr(idEnd + 1);
					}
					profiler->BeginObject(label + " [GPU]", group->GetLODCount() + (group->DrawsImpostor() ? 1 : 0));
				}
				group->CullAndDraw(cullShader->GetShaderID(), *targetRenderShader, pass, projection, view, passSettings);
				if (profiler) profiler->EndObject();
			}
		};

		if (useTwoPhase) {
			// ================================================================
			// TWO-PHASE GPU OCCLUSION CULLING (Haar & Aaltonen, SIGGRAPH 2015)
			// 1. Draw what was visible last frame: it fills the depth buffer
			// 2. Build the Hi-Z pyramid from it, test every instance, draw the newly
			//    visible ones and keep the visible set for the next frame
			// ================================================================
			pass.phase = 0;
			DrawAllGroups();
			DrawOpaqueObjects();

			glMemoryBarrier(GL_FRAMEBUFFER_BARRIER_BIT);
			if (profiler) profiler->BeginObject("[Occlusion: Hi-Z build]", 0);
			GenerateHiZMap((int)screenWidth, (int)screenHeight, sceneDepthTexture);
			if (profiler) profiler->EndObject();

			lastShader = nullptr; // Force shader re-bind after compute shader usage
			pass.phase = 1;
			pass.hizTexture = hizTexture;
			DrawAllGroups();
		} else {
			DrawAllGroups();
			DrawOpaqueObjects();
		}

		glEnable(GL_CULL_FACE);
		glPolygonMode(GL_FRONT_AND_BACK, polygonMode[0]);
	}

	lastShaderID = 0; // The instanced pass bound its own programs

	// 1.5 Capture Refraction Texture (Copy opaque results to refraction texture)
	// for the water, the only one to read it
	if (refractionTexture > 0 && !overrideShader && std::any_of(transparentObjects.begin(), transparentObjects.end(), IsWaterObject)) {
		glBindTexture(GL_TEXTURE_2D, refractionTexture);
		if (profiler) profiler->BeginObject("[Refraction copy]", 0);
		glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, (GLsizei)screenWidth, (GLsizei)screenHeight);
		if (profiler) profiler->EndObject();
	}

	// 1.6 Water foam map: foam where objects cross the water surface + their wakes downstream.
	// Main view only (the reflection pass clips the scene and does not draw the water).
	if (!overrideShader && renderer && !renderer->IsRenderingCubemap() && clipPlane == glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)) {
		std::vector<GameObject*> waterObjs, obstacleObjs, groundObjs;
		for (GameObject* obj : transparentObjects) if (IsWaterObject(obj)) waterObjs.push_back(obj);
		if (!waterObjs.empty()) {
			// Terrains (texture layers) are not obstacles: the shoreline foam comes from the water depth
			for (GameObject* obj : opaqueObjects) if (obj->GetTextureLayers().empty()) obstacleObjs.push_back(obj);
			for (GameObject* obj : opaqueObjects) if (!obj->GetTextureLayers().empty()) groundObjs.push_back(obj);
			if (profiler) profiler->BeginObject("[Water foam map]", 0);
			waterFoam.Update(waterObjs, obstacleObjs, groundObjs, instancedGroups, cullShader ? cullShader->GetShaderID() : 0,
				cameraPos, gs ? gs : graphicsSettings, time);
			if (profiler) profiler->EndObject();
			lastShaderID = 0;
		}
	}

	// 2. Sort and Render transparent objects
	if (!transparentObjects.empty() && !overrideShader) {
		// Painter's algorithm: Back-to-front sorting relative to camera location
		std::sort(transparentObjects.begin(), transparentObjects.end(), [&](GameObject* a, GameObject* b) {
			float distA = glm::length(glm::vec3(a->GetWorldMatrix()[3]) - cameraPos);
			float distB = glm::length(glm::vec3(b->GetWorldMatrix()[3]) - cameraPos);
			return distA > distB;
		});

		// Water (lakes + rivers) first, WITH depth writes. The water shaders composite the
		// refraction of the opaque scene themselves (alpha is only < 1 along the shoreline), so they
		// behave like opaque surfaces and need real depth: where a river runs into a lake, the
		// lower surface is hidden instead of both being blended on top of each other in an
		// arbitrary order. They read the opaque depth from a copy (no feedback loop).
		std::vector<GameObject*> waterObjects, otherTransparent;
		for (GameObject* obj : transparentObjects)
			(IsWaterObject(obj) ? waterObjects : otherTransparent).push_back(obj);

		// Not in the planar water reflection: the surface lies on its clip plane, and the water
		// shaders would sample reflection/refraction maps that do not exist in that pass
		bool waterReflectionPass = clipPlane != glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		if (!waterObjects.empty() && !waterReflectionPass)
		{
			if (sceneDepthTexture > 0) {
				if (profiler) profiler->BeginObject("[Water depth copy]", 0);
				int w = (int)screenWidth, h = (int)screenHeight;
				if (waterDepthCopy == 0 || waterDepthCopyW != w || waterDepthCopyH != h) {
					if (waterDepthCopy == 0) glGenTextures(1, &waterDepthCopy);
					glBindTexture(GL_TEXTURE_2D, waterDepthCopy);
					// Same format as the viewport depth attachment (Application::InitViewportFBO)
					glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
					glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
					waterDepthCopyW = w; waterDepthCopyH = h;
				}
				glBindTexture(GL_TEXTURE_2D, waterDepthCopy);
				glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
				sceneDepthReadTexture = waterDepthCopy;
				lastShaderID = 0; // Force PrepareShader to bind the copy
				if (profiler) profiler->EndObject();
			}

			// Lakes before rivers: at a river mouth the river stays just above the lake and fades
			// out over it while the lake fades out up the channel (RiverNode): the lake must already
			// be in the frame (and its depth) when the river is blended over it
			std::stable_partition(waterObjects.begin(), waterObjects.end(), [](GameObject* obj) {
				Material* m = obj->GetMaterial();
				return !(m && m->GetShader() && m->GetShader()->GetVertexPath().find("river.vert") != std::string::npos);
			});
			glDepthMask(GL_TRUE);
			// Did any of it show? Read a few frames later: the planar mirror is skipped while none does
			const bool query = sceneDepthTexture > 0 && !(renderer && renderer->IsRenderingCubemap());
			if (query) {
				if (!waterQueries[0]) glGenQueries(4, waterQueries);
				for (int k = 0; k < 4; k++) {	// Oldest first
					const int q = (waterQueryNext + k) % 4;
					if (!waterQueryPending[q]) continue;
					GLint ready = 0;
					glGetQueryObjectiv(waterQueries[q], GL_QUERY_RESULT_AVAILABLE, &ready);
					if (!ready) continue;
					GLuint any = 0;
					glGetQueryObjectuiv(waterQueries[q], GL_QUERY_RESULT, &any);
					waterQueryPending[q] = false;
					waterHiddenFrames = any ? 0 : std::min(waterHiddenFrames + 1, 1 << 20);
				}
			}
			const bool queryThis = query && !waterQueryPending[waterQueryNext];
			if (queryThis) glBeginQuery(GL_ANY_SAMPLES_PASSED, waterQueries[waterQueryNext]);
			waterVoting = query && waterVotes.Begin();
			RenderQueue(waterObjects);
			if (waterVoting) waterVotes.End();
			waterVoting = false;
			if (queryThis) {
				glEndQuery(GL_ANY_SAMPLES_PASSED);
				waterQueryPending[waterQueryNext] = true;
				waterQueryNext = (waterQueryNext + 1) % 4;
			}

			sceneDepthReadTexture = sceneDepthTexture;
			lastShaderID = 0;
		}

		// Other transparent objects: Z-Write OFF so overlapping ones don't clip each other
		glDepthMask(GL_FALSE);

		if (sceneDepthTexture > 0) {
			glActiveTexture(GL_TEXTURE14);
			glBindTexture(GL_TEXTURE_2D, sceneDepthTexture);
		}

		RenderQueue(otherTransparent);
		glDepthMask(GL_TRUE); // Restore depth mask
	}


	// ================================================================
	// Selection Wireframe Overlay (multi-select only)
	// Dead-simple approach: render selected objects as bright wireframe
	// using the gizmo shader. Works with ANY mesh/model regardless of
	// material or custom shader — no selectionTint uniform needed.
	// ================================================================
	if (!overrideShader && selectedObjs.size() > 1 && gizmoShader.GetShaderID()) {
		// ... (existing wireframe code)
		glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
		glLineWidth(2.0f);
		glDepthFunc(GL_LEQUAL);
		glDisable(GL_CULL_FACE);
		gizmoShader.UseShader();
		glUniformMatrix4fv(gizmoShader.GetProjectionLocation(), 1, GL_FALSE, glm::value_ptr(projection));
		glUniformMatrix4fv(gizmoShader.GetViewLocation(), 1, GL_FALSE, glm::value_ptr(view));
		GLint colorLoc = glGetUniformLocation(gizmoShader.GetShaderID(), "gizmoColor");
		GLint modelLoc = gizmoShader.GetModelLocation();
		glUniform3f(colorLoc, 1.0f, 0.5f, 0.0f);
		for (auto* obj : selectedObjs) {
			glm::mat4 modelMatrix = obj->GetWorldMatrix();
			glUniformMatrix4fv(modelLoc, 1, GL_FALSE, glm::value_ptr(modelMatrix));
			if (obj->GetModel()) obj->GetModel()->RenderModel(-1, -1, -1, -1);
			else if (obj->GetMesh()) obj->GetMesh()->RenderMesh();
		}
	}

	// Debug Bounds Visualization
	if (!overrideShader && graphicsSettings && graphicsSettings->debugShowBounds && gizmoShader.GetShaderID()) {
		glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
		glDisable(GL_CULL_FACE);
		gizmoShader.UseShader();
		glUniformMatrix4fv(gizmoShader.GetProjectionLocation(), 1, GL_FALSE, glm::value_ptr(projection));
		glUniformMatrix4fv(gizmoShader.GetViewLocation(), 1, GL_FALSE, glm::value_ptr(view));
		GLint colorLoc = glGetUniformLocation(gizmoShader.GetShaderID(), "gizmoColor");
		GLint modelLoc = gizmoShader.GetModelLocation();

		// Recursive visual bounds drawing helper
		std::function<void(GameObject*, const glm::vec3&)> drawVisualBounds = [&](GameObject* obj, const glm::vec3& color) {
			if (!obj) return;

			if (obj->GetModel() || obj->GetMesh() || obj->HasCustomMesh()) {
				glm::vec3 localMin(0.0f), localMax(0.0f);
				if (obj->GetModel() && !obj->HasCustomMesh()) {
					localMin = obj->GetModel()->GetMinBound();
					localMax = obj->GetModel()->GetMaxBound();
				}
				else if (obj->HasCustomMesh()) {
					if (obj->GetCPUMeshData().GetVertexCount() > 0) {
						obj->GetCPUMeshData().GetBounds(localMin, localMax);
					}
				}
				else if (obj->GetMesh()) {
					obj->GetMesh()->GetBounds(localMin, localMax);
				}

				glm::mat4 world = obj->GetWorldMatrix();
				glm::vec3 corners[8] = {
					{localMin.x, localMin.y, localMin.z}, {localMax.x, localMin.y, localMin.z},
					{localMin.x, localMax.y, localMin.z}, {localMin.x, localMin.y, localMax.z},
					{localMax.x, localMax.y, localMin.z}, {localMax.x, localMin.y, localMax.z},
					{localMin.x, localMax.y, localMax.z}, {localMax.x, localMax.y, localMax.z},
				};

				glm::vec3 worldMin(1e10f), worldMax(-1e10f);
				for (int i = 0; i < 8; i++) {
					glm::vec3 worldCorner = glm::vec3(world * glm::vec4(corners[i], 1.0f));
					worldMin = glm::min(worldMin, worldCorner);
					worldMax = glm::max(worldMax, worldCorner);
				}

				if (worldMin.x < 1e9f) {
					glm::vec3 center = (worldMin + worldMax) * 0.5f;
					glm::vec3 size = worldMax - worldMin;

					glm::mat4 boxMatrix = glm::translate(glm::mat4(1.0f), center);
					boxMatrix = glm::scale(boxMatrix, size);
					glUniformMatrix4fv(modelLoc, 1, GL_FALSE, glm::value_ptr(boxMatrix));

					glUniform3f(colorLoc, color.r, color.g, color.b);
					if (debugCubeMesh) debugCubeMesh->RenderMesh();
				}
			}

			for (auto* child : obj->GetChildren()) {
				drawVisualBounds(child, color);
			}
		};

		for (auto* obj : objects) {
			// 1. Draw parent bounding sphere in Cyan
			glUniform3f(colorLoc, 0.0f, 1.0f, 1.0f);
			glm::vec3 center; float radius;
			obj->GetWorldBoundingSphere(center, radius);
			glm::mat4 sphereMatrix = glm::translate(glm::mat4(1.0f), center);
			float sphereScale = debugSphereMesh ? radius : radius * 2.0f;
			sphereMatrix = glm::scale(sphereMatrix, glm::vec3(sphereScale));
			glUniformMatrix4fv(modelLoc, 1, GL_FALSE, glm::value_ptr(sphereMatrix));
			if (debugSphereMesh) debugSphereMesh->RenderMesh();

			// 2. Draw root visual bounding box in Yellow
			drawVisualBounds(obj, glm::vec3(1.0f, 1.0f, 0.0f));

			// 3. Draw child visual bounding boxes recursively in Green
			for (auto* child : obj->GetChildren()) {
				drawVisualBounds(child, glm::vec3(0.0f, 1.0f, 0.0f));
			}
		}
		glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
		glEnable(GL_CULL_FACE);
	}

	// ================================================================
	// Debug Culling Visualization (Optimized Separate Pass)
	// ================================================================
	if (debugShowCulling && gizmoShader.GetShaderID() && !debugCullingList.empty()) {
		glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
		glDisable(GL_CULL_FACE);
		glDisable(GL_DEPTH_TEST); // Show everything through walls/each other
		
		gizmoShader.UseShader();
		
		glUniformMatrix4fv(gizmoShader.GetProjectionLocation(), 1, GL_FALSE, glm::value_ptr(projection));
		glUniformMatrix4fv(gizmoShader.GetViewLocation(), 1, GL_FALSE, glm::value_ptr(view));
		
		// Batch debug wireframes by color to minimize draw calls
		struct DebugBatch {
			std::vector<glm::mat4> matrices;
			Mesh* mesh = nullptr;
			Model* model = nullptr;
		};
		std::map<Mesh*, DebugBatch> greenMeshBatches, redMeshBatches;
		std::map<Model*, DebugBatch> greenModelBatches, redModelBatches;

		for (auto& entry : debugCullingList) {
			GameObject* obj = entry.first;
			bool objCulled = entry.second;

			if (objCulled) {
				if (obj->GetModel()) redModelBatches[obj->GetModel()].matrices.push_back(obj->GetWorldMatrix());
				else if (obj->GetMesh()) redMeshBatches[obj->GetMesh()].matrices.push_back(obj->GetWorldMatrix());
			} else {
				if (obj->GetModel()) greenModelBatches[obj->GetModel()].matrices.push_back(obj->GetWorldMatrix());
				else if (obj->GetMesh()) greenMeshBatches[obj->GetMesh()].matrices.push_back(obj->GetWorldMatrix());
			}
		}

		GLint colorLoc = glGetUniformLocation(gizmoShader.GetShaderID(), "gizmoColor");
		GLint modelLoc = gizmoShader.GetModelLocation();
		GLint instLoc = glGetUniformLocation(gizmoShader.GetShaderID(), "useInstancing");

		auto DrawDebugBatch = [&](const std::map<Mesh*, DebugBatch>& batches, const glm::vec3& color) {
			glUniform3f(colorLoc, color.r, color.g, color.b);
			for (auto& pair : batches) {
				const auto& b = pair.second;
				if (b.matrices.empty()) continue;
				
				if (pair.first->IsInstanced()) {
					if (instLoc != -1) glUniform1i(instLoc, 1);
					pair.first->RenderInstancedMesh((unsigned int)b.matrices.size(), b.matrices.data());
				} else {
					if (instLoc != -1) glUniform1i(instLoc, 0);
					for (const auto& m : b.matrices) {
						glUniformMatrix4fv(modelLoc, 1, GL_FALSE, glm::value_ptr(m));
						pair.first->RenderMesh();
					}
				}
			}
		};

		// 1. Draw Green Batches (Visible)
		DrawDebugBatch(greenMeshBatches, glm::vec3(0.0f, 1.0f, 0.0f));
		for (auto& pair : greenModelBatches) {
			glUniform3f(colorLoc, 0.0f, 1.0f, 0.0f);
			if (instLoc != -1) glUniform1i(instLoc, 0); // Models don't support instancing yet here
			for (const auto& m : pair.second.matrices) {
				glUniformMatrix4fv(modelLoc, 1, GL_FALSE, glm::value_ptr(m));
				pair.first->RenderModel(-1, -1, -1, -1);
			}
		}

		// 2. Draw Red Batches (Culled)
		DrawDebugBatch(redMeshBatches, glm::vec3(1.0f, 0.0f, 0.0f));
		for (auto& pair : redModelBatches) {
			glUniform3f(colorLoc, 1.0f, 0.0f, 0.0f);
			if (instLoc != -1) glUniform1i(instLoc, 0);
			for (const auto& m : pair.second.matrices) {
				glUniformMatrix4fv(modelLoc, 1, GL_FALSE, glm::value_ptr(m));
				pair.first->RenderModel(-1, -1, -1, -1);
			}
		}
		
		if (instLoc != -1) glUniform1i(instLoc, 0);
		
		glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
		glEnable(GL_CULL_FACE);
		glEnable(GL_DEPTH_TEST);
	}
	
	if (!overrideShader && sceneDepthTexture != 0) {
		prevViewProj = projection * view;
		prevCameraPos = cameraPos;
		prevCameraDir = cameraDir;
	}
}


void SceneManager::AddLight(LightObject* light)
{
	if (light) lights.push_back(light);
}

void SceneManager::Clear()
{
	printf("[SceneManager] Clearing scene (%d objects)...\n", (int)objects.size());

	// 1. Orphan objects to avoid O(N^2) recursion in destructors
	for (auto* obj : objects) {
		if (obj) obj->Orphan();
	}

	// 2. Safe deletion (swap-to-delete prevents iterator invalidation from GameObject destructor)
	std::vector<GameObject*> toDelete = std::move(objects);
	objects.clear();
	for (auto* obj : toDelete) delete obj;
	
	std::vector<LightObject*> lightsToDelete = std::move(lights);
	lights.clear();
	for (auto* light : lightsToDelete) delete light;

	ClearInstancedGroups();
	waterSurfaces.clear();
	occludedObjects.clear();
	for (ObjectCullSlot& slot : objectCullSlots) slot.tested.clear();	// They point to deleted objects

	selectedObjectIndices.clear();
	selectedLightIndices.clear();
	ClearGraphs();
	undoManager.Clear();
}

// =====================================================================
// Multi-Tab Graph Management
// =====================================================================

void SceneManager::SetActiveTabIndex(int index)
{
	if (index >= 0 && index < (int)graphTabs.size())
		activeTabIndex = index;
}

void SceneManager::AddGraphTab(const std::string& name)
{
	GraphTab tab;
	tab.name = name;
	tab.graph = std::make_unique<NodeGraph>(sharedNextId);
	graphTabs.push_back(std::move(tab));
}

void SceneManager::RemoveGraphTab(int index)
{
	if ((int)graphTabs.size() <= 1) return; // Always keep at least one tab
	if (index < 0 || index >= (int)graphTabs.size()) return;

	graphTabs.erase(graphTabs.begin() + index);

	// Adjust active tab index
	if (activeTabIndex > index)
		activeTabIndex--;
	else if (activeTabIndex >= (int)graphTabs.size())
		activeTabIndex = (int)graphTabs.size() - 1;
}

void SceneManager::RenameGraphTab(int index, const std::string& newName)
{
	if (index >= 0 && index < (int)graphTabs.size())
		graphTabs[index].name = newName;
}

void SceneManager::ClearGraphs()
{
	graphTabs.clear();
	activeTabIndex = 0;
	*sharedNextId = 1;
	EnsureDefaultTab();
}

void SceneManager::EnsureDefaultTab()
{
	if (graphTabs.empty())
		AddGraphTab("Main");
}

void SceneManager::ExecutePipeline(Texture* defaultTex, Material* defaultMat, std::function<void(float, float, const std::string&)> progressCallback)
{
	int totalTabs = (int)graphTabs.size();
	if (totalTabs == 0) return;

	for (int t = 0; t < totalTabs; t++)
	{
		const std::string& tabName = graphTabs[t].name;
		NodeGraph& graph = *graphTabs[t].graph;

		// Wrap the progress callback to include tab name and scale across pipeline
		auto tabCallback = [&](float overall, float node, const std::string& msg) {
			if (progressCallback) {
				float tabStart = ((float)t / (float)totalTabs) * 100.0f;
				float tabSpan  = 100.0f / (float)totalTabs;
				float scaledOverall = tabStart + (overall / 100.0f) * tabSpan;
				progressCallback(scaledOverall, node, "[" + tabName + "] " + msg);
			}
		};

		graph.Execute(*this, defaultTex, defaultMat, tabCallback);
	}
}

GraphNode* SceneManager::FindNodeInAllGraphs(int nodeId, NodeGraph** outGraph)
{
	for (auto& tab : graphTabs)
	{
		GraphNode* node = tab.graph->FindNode(nodeId);
		if (node) {
			if (outGraph) *outGraph = tab.graph.get();
			return node;
		}
	}
	return nullptr;
}

void SceneManager::NotifyAllGraphsObjectRenamed(const std::string& oldName, const std::string& newName)
{
	for (auto& tab : graphTabs)
		tab.graph->NotifyObjectRenamed(oldName, newName);
}

// =====================================================================
// Undo Helpers (no memory management, no undo recording)
// =====================================================================

void SceneManager::InsertObjectAt(GameObject* obj, int index)
{
	if (!obj) return;
	if (index < 0 || index > (int)objects.size()) index = (int)objects.size();
	objects.insert(objects.begin() + index, obj);
}

void SceneManager::RemoveObjectRaw(int index)
{
	if (index < 0 || index >= (int)objects.size()) return;
	// DO NOT delete the object — caller (undo action) owns the memory
	objects.erase(objects.begin() + index);

	// Update selection indices
	std::vector<int> newSelection;
	for (int selIdx : selectedObjectIndices) {
		if (selIdx == index) continue;
		if (selIdx > index) newSelection.push_back(selIdx - 1);
		else newSelection.push_back(selIdx);
	}
	selectedObjectIndices = newSelection;
	if (selectedObjectIndices.empty()) AbortGizmoDrag();
}

// =====================================================================
// GPU-Driven Instanced Groups Management
// =====================================================================

void SceneManager::AddInstancedGroup(InstancedGroup* group)
{
	if (group) {
		// Remove any existing group with the same name
		RemoveInstancedGroup(group->GetName());
		instancedGroups.push_back(group);
		printf("[SceneManager] Added instanced group '%s' (%u instances)\n",
			group->GetName().c_str(), group->GetTotalCount());
	}
}

void SceneManager::RemoveInstancedGroup(const std::string& name)
{
	for (auto it = instancedGroups.begin(); it != instancedGroups.end(); ++it) {
		if ((*it)->GetName() == name) {
			delete *it;
			instancedGroups.erase(it);
			return;
		}
	}
}

InstancedGroup* SceneManager::TakeInstancedGroup(const std::string& name)
{
	for (auto it = instancedGroups.begin(); it != instancedGroups.end(); ++it) {
		if ((*it)->GetName() == name) {
			InstancedGroup* g = *it;
			instancedGroups.erase(it);
			return g;
		}
	}
	return nullptr;
}

void SceneManager::ClearInstancedGroups()
{
	for (auto* group : instancedGroups) delete group;
	instancedGroups.clear();
}

// =====================================================================
// DRY Helpers
// =====================================================================

std::string SceneManager::GetSelectedName() const
{
	int obj = GetSelectedIndex();
	int light = GetSelectedLightIndex();
	
	if (obj != -1 && obj < (int)objects.size())
		return objects[obj]->GetName();
	else if (light != -1 && light < (int)lights.size())
		return lights[light]->GetName();
	return "None";
}

// ========== Selection Implementation ==========

void SceneManager::SetSelectedIndex(int index, bool multiSelect, bool rangeSelect)
{
	if (index >= 0 && index < (int)objects.size()) {
		GameObject* obj = objects[index];
		GameObject* p = obj;
		while (p) {
			if (p->GetComponent<Player>()) {
				auto it = std::find(objects.begin(), objects.end(), p);
				if (it != objects.end()) {
					index = (int)std::distance(objects.begin(), it);
				}
				break;
			}
			p = p->GetParent();
		}
	}

	if (!multiSelect && !rangeSelect) {
		selectedObjectIndices.clear();
		selectedLightIndices.clear();
	}

	if (index < 0) return;
	selectedLightIndices.clear(); // Cannot select both lights and objects in multi-select for now

	if (rangeSelect && !selectedObjectIndices.empty()) {
		int start = selectedObjectIndices.back();
		int end = index;
		if (start > end) std::swap(start, end);
		
		for (int i = start; i <= end; i++) {
			if (!IsObjectSelected(i)) selectedObjectIndices.push_back(i);
		}
	} else if (multiSelect) {
		auto it = std::find(selectedObjectIndices.begin(), selectedObjectIndices.end(), index);
		if (it != selectedObjectIndices.end()) {
			selectedObjectIndices.erase(it);
		} else {
			selectedObjectIndices.push_back(index);
		}
	} else {
		selectedObjectIndices.push_back(index);
	}
	AbortGizmoDrag();
}

int SceneManager::GetSelectedIndex() const 
{ 
	return selectedObjectIndices.empty() ? -1 : selectedObjectIndices.back(); 
}

bool SceneManager::IsObjectSelected(int index) const 
{
	return std::find(selectedObjectIndices.begin(), selectedObjectIndices.end(), index) != selectedObjectIndices.end();
}

void SceneManager::SetSelectedLightIndex(int index, bool multiSelect, bool rangeSelect)
{
	if (!multiSelect && !rangeSelect) {
		selectedObjectIndices.clear();
		selectedLightIndices.clear();
	}

	if (index < 0) return;
	selectedObjectIndices.clear();

	if (rangeSelect && !selectedLightIndices.empty()) {
		int start = selectedLightIndices.back();
		int end = index;
		if (start > end) std::swap(start, end);
		for (int i = start; i <= end; i++) {
			if (!IsLightSelected(i)) selectedLightIndices.push_back(i);
		}
	} else if (multiSelect) {
		auto it = std::find(selectedLightIndices.begin(), selectedLightIndices.end(), index);
		if (it != selectedLightIndices.end()) {
			selectedLightIndices.erase(it);
		} else {
			selectedLightIndices.push_back(index);
		}
	} else {
		selectedLightIndices.push_back(index);
	}
	AbortGizmoDrag();
}

int SceneManager::GetSelectedLightIndex() const 
{ 
	return selectedLightIndices.empty() ? -1 : selectedLightIndices.back(); 
}

bool SceneManager::IsLightSelected(int index) const 
{
	return std::find(selectedLightIndices.begin(), selectedLightIndices.end(), index) != selectedLightIndices.end();
}

void SceneManager::BoxSelect(glm::vec2 rectMin, glm::vec2 rectMax, const glm::mat4& projection, const glm::mat4& view, float viewportWidth, float viewportHeight, bool additive, GLuint depthFBO, glm::ivec2 depthSize)
{
	if (!additive) {
		selectedObjectIndices.clear();
		selectedLightIndices.clear();
		for (auto* group : instancedGroups) if (group) group->ClearSelection();
	}

	glm::mat4 vp = projection * view;

	// Helper: project world position to viewport pixel coordinates
	// Returns false if behind camera
	auto ProjectToScreen = [&](glm::vec3 worldPos, glm::vec2& screenPos, float& outDepth) -> bool {
		glm::vec4 clip = vp * glm::vec4(worldPos, 1.0f);
		if (clip.w <= 0.0f) return false; // Behind camera

		glm::vec3 ndc = glm::vec3(clip) / clip.w;
		// NDC to viewport pixel coords
		screenPos.x = (ndc.x * 0.5f + 0.5f) * viewportWidth;
		screenPos.y = (1.0f - (ndc.y * 0.5f + 0.5f)) * viewportHeight; // Y flipped (0 at top)
		outDepth = ndc.z * 0.5f + 0.5f; // Map [-1, 1] to [0, 1]
		return true;
	};

	// Optional: Read depth buffer for occlusion culling
	std::vector<float> depthBuffer;
	// The scene may be drawn smaller than it is shown (render scale)
	if (depthSize.x <= 0 || depthSize.y <= 0) depthSize = glm::ivec2((int)viewportWidth, (int)viewportHeight);
	const glm::vec2 toDepth = glm::vec2(depthSize) / glm::max(glm::vec2(viewportWidth, viewportHeight), glm::vec2(1.0f));
	int rX = (int)(rectMin.x * toDepth.x);
	int rY = (int)((viewportHeight - rectMax.y) * toDepth.y); // OpenGL Y starts at bottom
	int rW = (int)((rectMax.x - rectMin.x) * toDepth.x);
	int rH = (int)((rectMax.y - rectMin.y) * toDepth.y);

	if (depthFBO != 0) {
		// Clamp to viewport bounds
		if (rX < 0) { rW += rX; rX = 0; }
		if (rY < 0) { rH += rY; rY = 0; }
		if (rX + rW > depthSize.x) rW = depthSize.x - rX;
		if (rY + rH > depthSize.y) rH = depthSize.y - rY;

		if (rW > 0 && rH > 0) {
			depthBuffer.resize(rW * rH);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, depthFBO);
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			glReadPixels(rX, rY, rW, rH, GL_DEPTH_COMPONENT, GL_FLOAT, depthBuffer.data());
			glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		}
	}

	auto GetLinearDepth = [&](float d) -> float {
		float ndc = d * 2.0f - 1.0f;
		float A = projection[2][2];
		float B = projection[3][2];
		float denom = A + ndc;
		if (std::abs(denom) < 0.00001f) return 10000.0f;
		return std::abs(B / denom);
	};

	auto IsVisible = [&](glm::vec2 screenPos, float depth) -> bool {
		if (depthBuffer.empty()) return true;

		int lx = glm::min((int)(screenPos.x * toDepth.x) - rX, rW - 1);
		int ly = (int)((viewportHeight - screenPos.y) * toDepth.y) - rY;
		if (ly < 0) ly = 0;
		if (ly >= rH) ly = rH - 1;

		if (lx >= 0 && lx < rW) {
			float sampledDepth = depthBuffer[lx + ly * rW];
			
			// Depth buffer is highly non-linear. Bias must be applied in linear space.
			float linDepth = GetLinearDepth(depth);
			float linSampled = GetLinearDepth(sampledDepth);
			
			// 1.5 meters bias accounts for instance bounding spheres and slopes.
			return linDepth <= linSampled + 1.5f; 
		}
		return false;
	};

	// Select regular objects
	for (int i = 0; i < (int)objects.size(); i++) {
		glm::vec3 worldPos = glm::vec3(objects[i]->GetWorldMatrix()[3]);
		glm::vec2 screenPos;
		float depth;
		if (!ProjectToScreen(worldPos, screenPos, depth)) continue;

		if (screenPos.x >= rectMin.x && screenPos.x <= rectMax.x &&
			screenPos.y >= rectMin.y && screenPos.y <= rectMax.y) {
			
			if (IsVisible(screenPos, depth)) {
				int finalIndex = i;
				GameObject* p = objects[i];
				while (p) {
					if (p->GetComponent<Player>()) {
						auto it = std::find(objects.begin(), objects.end(), p);
						if (it != objects.end()) {
							finalIndex = (int)std::distance(objects.begin(), it);
						}
						break;
					}
					p = p->GetParent();
				}
				if (!IsObjectSelected(finalIndex)) {
					selectedObjectIndices.push_back(finalIndex);
				}
			}
		}
	}

	// Select lights  
	if (selectedObjectIndices.empty()) {
		for (int i = 0; i < (int)lights.size(); i++) {
			glm::vec3* lightPos = lights[i]->GetPositionPtr();
			if (!lightPos) continue;

			glm::vec2 screenPos;
			float depth;
			if (!ProjectToScreen(*lightPos, screenPos, depth)) continue;

			if (screenPos.x >= rectMin.x && screenPos.x <= rectMax.x &&
				screenPos.y >= rectMin.y && screenPos.y <= rectMax.y) {
				
				if (IsVisible(screenPos, depth)) {
					if (!IsLightSelected(i)) {
						selectedLightIndices.push_back(i);
					}
				}
			}
		}
	}

	// Select instanced scatter objects that fall within the box (in-place, no extraction)
	int totalInstancesSelected = 0;
	for (auto* group : instancedGroups) {
		if (!group || group->cpuInstances.empty()) continue;

		std::vector<int> matchingIndices;
		for (int i = 0; i < (int)group->cpuInstances.size(); i++) {
			const auto& inst = group->cpuInstances[i];
			glm::vec3 worldPos(inst.positionAndScale.x, inst.positionAndScale.y, inst.positionAndScale.z);

			glm::vec2 screenPos;
			float depth;
			if (!ProjectToScreen(worldPos, screenPos, depth)) continue;

			if (screenPos.x >= rectMin.x && screenPos.x <= rectMax.x &&
				screenPos.y >= rectMin.y && screenPos.y <= rectMax.y) {
				
				if (IsVisible(screenPos, depth)) {
					matchingIndices.push_back(i);
				}
			}
		}

		// Select instances in-place on GPU instead of extracting to GameObjects.
		// This keeps all instances in the fast instanced rendering pipeline and
		// prevents the massive FPS drop from creating thousands of individual draw calls.
		if (!matchingIndices.empty()) {
			group->SelectInstances(matchingIndices, additive);
			totalInstancesSelected += (int)matchingIndices.size();
		}
	}

	// If we selected both objects and lights, keep only objects
	if (!selectedObjectIndices.empty() && !selectedLightIndices.empty()) {
		selectedLightIndices.clear();
	}

	AbortGizmoDrag();
	
	printf("[SceneManager] Box selected %d objects, %d lights, %d instances\n", 
		(int)selectedObjectIndices.size(), (int)selectedLightIndices.size(), totalInstancesSelected);
}

// =====================================================================
// Creation / Deletion
// =====================================================================

void SceneManager::CreateGameObject(const std::string& type, glm::vec3 spawnPos)
{
	GameObject* obj = nullptr;
	std::string name = UniqueName(type);

	if (type == "Plane") {
		obj = new GameObject(name);
		obj->SetMesh(PrimitiveGenerator::CreatePlane());
	}
	else if (type == "Cube") {
		obj = new GameObject(name);
		obj->SetMesh(PrimitiveGenerator::CreateCube());
	}
	else if (type == "Sphere") {
		obj = new GameObject(name);
		obj->SetMesh(PrimitiveGenerator::CreateSphere());
	}
	else if (type == "Planet") {
		Planet* planet = new Planet(name);
		planet->Generate();
		obj = planet;
	}
	else {
		obj = new GameObject(name);
		if (type == "Player") obj->AddComponent<Player>();
	}

	obj->SetPrimitiveType(type == "Empty Object" || type == "Player" ? "Empty" : type);
	obj->GetTransform().SetPosition(spawnPos);

	objects.push_back(obj);
	SetSelectedIndex((int)objects.size() - 1);

	// Record undo action
	undoManager.PushAction(std::make_unique<CreateObjectAction>(this, std::vector<GameObject*>{obj}, "Create " + type));
}

#include "Core/AssetManager.h"
#include "Core/ParallelLoad.h"
#include "Rendering/MeshUpload.h"
#include "Core/ServiceLocator.h"
#include "Rendering/MeshSimplifier.h"

// =========================================================
// DEFERRED LOD GENERATION — Process a few meshes per frame
// instead of blocking for minutes during model instantiation
// =========================================================
struct PendingLODWork {
	uint64_t object;	// By id: it may be deleted before its turn comes
	MeshData meshData;
};
static std::vector<PendingLODWork> s_lodQueue;

// Call this every frame from Application::Run() to process pending LODs
void SceneManager_ProcessDeferredLODs()
{
	if (s_lodQueue.empty()) return;

	// Process up to 3 meshes per frame to avoid frame spikes
	int processed = 0;
	while (!s_lodQueue.empty() && processed < 3)
	{
		auto& work = s_lodQueue.back();
		GameObject* obj = GameObjectRegistry::FindByID(work.object);
		
		if (obj && obj->GetMesh())
		{
			int triCount = work.meshData.GetTriangleCount();
			if (triCount >= 500) 
			{
				// Generate only 2 LOD levels (50% and 12%) — 3 levels wastes memory
				static const float lodRatios[2] = { 0.50f, 0.12f };
				for (int level = 0; level < 2; level++) {
					MeshData simplified = MeshSimplifier::Simplify(work.meshData, lodRatios[level]);
					if (simplified.GetTriangleCount() < 1) continue;

					Mesh* lodMesh = new Mesh();
					lodMesh->CreateMesh(
						(GLfloat*)simplified.vertices.data(),
						(unsigned int*)simplified.indices.data(),
						(unsigned int)simplified.vertices.size(),
						(unsigned int)simplified.indices.size()
					);

					glm::vec3 bmin, bmax;
					obj->GetMesh()->GetBounds(bmin, bmax);
					lodMesh->SetBounds(bmin, bmax);
					lodMesh->AddRef();
					obj->SetLODMesh(level, lodMesh);
				}
			}
		}

		s_lodQueue.pop_back();
		processed++;
	}

	if (s_lodQueue.empty()) {
		printf("[LOD] All deferred LODs generated.\n");
	}
}

// Queue a mesh for deferred LOD generation
static void QueueLODGeneration(GameObject* obj, const MeshData& meshData)
{
	if (meshData.GetTriangleCount() < 500) return;
	s_lodQueue.push_back({ obj->GetID(), meshData });
}

void SceneManager::InstantiateModel(const std::filesystem::path& path, glm::vec3 spawnPos)
{
	std::string baseName = path.stem().string();
	Model* model = ServiceLocator::GetAssetManager()->GetModel(path.string());
	if (!model) return;

	// Responsive Wait: Ensure model is ready before modular detection
	while (ServiceLocator::GetAssetManager()->GetActiveTasksCount() > 0) {
		ServiceLocator::GetAssetManager()->Update();
		AssetManager::WaitForLoaders();
	}

	// If the model has multiple meshes, explode it into a modular hierarchy
	// (e.g. Tree -> [Trunk, Leaves], or full scene -> all components)
	if (model->GetMeshCount() > 1) 
	{
		GameObject* root = new GameObject(baseName + " (Root)");
		root->GetTransform().SetPosition(spawnPos);
		root->SetModelSourcePath(path.string());
		objects.push_back(root);

		const auto& meshNames = model->GetMeshNames();
		const auto& meshDataList = model->GetMeshDataList();

		// ================================================================
		// STATIC BATCHING: Merge meshes by material into combined VBOs
		// Instead of 1600 individual draw calls, merge into ~30 per material.
		// This is THE fix for CPU-bound scenes with many small meshes.
		// ================================================================
		struct BatchGroup {
			unsigned int matIdx = 0;
			Material* material = nullptr;
			Texture* diffuse = nullptr;
			Texture* normal = nullptr;
			std::vector<size_t> meshes; // Of the model
			std::shared_ptr<MeshData> merged;
			glm::vec3 boundsMin, boundsMax;
			MeshUpload upload;
			Mesh* mesh = nullptr;
		};

		// Group meshes by material index
		std::map<unsigned int, BatchGroup> batchGroups;

		for (size_t i = 0; i < model->GetMeshCount(); i++) 
		{
			if (i >= meshDataList.size()) continue;
			
			unsigned int matIdx = model->GetMaterialIndex((unsigned int)i);
			auto& group = batchGroups[matIdx];
			
			if (!group.material) {
				// First mesh in this group — initialize
				group.matIdx = matIdx;
				group.material = model->GetMaterialInstance(matIdx);
				group.diffuse = model->GetTexture(matIdx);
				group.normal = model->GetNormalMap(matIdx);
			}

			const MeshData& md = meshDataList[i];
			if (md.vertices.empty() || md.indices.empty()) continue;

			group.meshes.push_back(i);
		}

		// Merge the groups, on all cores
		std::vector<BatchGroup*> groups;
		for (auto& [matIdx, group] : batchGroups) if (!group.meshes.empty()) groups.push_back(&group);
		const std::shared_ptr<StagingBuffer> staging = StagingBuffer::Acquire();
		ParallelLoad::Work work;
		work.load = [&](size_t g) -> size_t {
			BatchGroup& group = *groups[g];
			auto merged = std::make_shared<MeshData>();
			size_t vertexFloats = 0, indexCount = 0;
			for (size_t m : group.meshes) { vertexFloats += meshDataList[m].vertices.size(); indexCount += meshDataList[m].indices.size(); }
			merged->vertices.reserve(vertexFloats);
			merged->indices.reserve(indexCount);
			for (size_t m : group.meshes) {
				// Vertices as they are (no transform needed: children are at root origin), indices
				// behind those of the meshes before
				const MeshData& md = meshDataList[m];
				const unsigned int vertexOffset = (unsigned int)(merged->vertices.size() / 14); // 14 floats per vertex
				merged->vertices.insert(merged->vertices.end(), md.vertices.begin(), md.vertices.end());
				for (unsigned int idx : md.indices) merged->indices.push_back(idx + vertexOffset);
			}
			merged->GetBounds(group.boundsMin, group.boundsMax);
			group.merged = merged;
			return group.upload.Stage(*merged, *staging);
		};
		work.finish = [&](size_t g) {
			BatchGroup& group = *groups[g];
			if (group.merged) group.mesh = group.upload.Finish(*group.merged, group.boundsMin, group.boundsMax);
		};
		work.meanwhile = [&](size_t) { staging->Recycle(); };
		ParallelLoad::Run(groups.size(), work);

		// Create one merged GameObject per batch group
		int batchIdx = 0;
		for (auto& [matIdx, group] : batchGroups) 
		{
			Mesh* mergedMesh = group.mesh;
			if (!mergedMesh) continue;
			mergedMesh->AddRef();

			// Create a single GameObject for this batch
			std::string batchName = baseName + "_Batch_" + std::to_string(batchIdx) + " (" + std::to_string(group.meshes.size()) + " meshes)";
			GameObject* batchObj = new GameObject(batchName);
			batchObj->SetMesh(mergedMesh);

			if (group.material) {
				batchObj->SetMaterial(group.material);
			} else {
				batchObj->SetMaterial(new Material());
			}

			if (group.diffuse || group.normal) {
				TextureLayer layer;
				layer.texture = group.diffuse;
				layer.normalMap = group.normal;
				layer.texturePath = group.diffuse ? group.diffuse->GetFileLocation() : "";
				layer.normalMapPath = group.normal ? group.normal->GetFileLocation() : "";
				batchObj->AddTextureLayer(layer);
			}

			root->AddChild(batchObj);
			objects.push_back(batchObj);
			batchIdx++;

			// Save merged data as custom mesh so it gets properly serialized and reloaded
			batchObj->SetCPUMeshData(group.merged, group.boundsMin, group.boundsMax);
		}

		printf("[SceneManager] STATIC BATCHED '%s': %d meshes -> %d batched objects\n", baseName.c_str(), (int)model->GetMeshCount(), batchIdx);
		SetSelectedIndex((int)objects.size() - batchIdx - 1);

		// Record undo for all created objects (root + batched children)
		std::vector<GameObject*> created;
		created.push_back(root);
		for (int i = 0; i < batchIdx; i++) {
			created.push_back(objects[objects.size() - batchIdx + i]);
		}
		undoManager.PushAction(std::make_unique<CreateObjectAction>(this, created, "Instantiate " + baseName));
	}
	else 
	{
		// Fallback for single-mesh models
		GameObject* newObj = new GameObject(baseName + " " + std::to_string(objects.size()));
		newObj->GetTransform().SetPosition(spawnPos);
		newObj->SetModelSourcePath(path.string());
		
		// Set the model source so obj->GetModel() works for both single and multi-mesh models.
		newObj->SetModel(model);
		// Set the mesh directly so LOD switching works (Model::RenderModel bypasses LOD)
		if (model->GetMeshCount() == 1) {
			newObj->SetMesh(model->GetMesh(0));
		}
		
		unsigned int matIdx = model->GetMaterialIndex(0);
		Material* matInst = model->GetMaterialInstance(matIdx);
		if (matInst) {
			newObj->SetMaterial(matInst);
		} else if (!newObj->GetMaterial()) {
			newObj->SetMaterial(new Material());
		}

		// UNIFIED FIX: Initialize the first Texture Layer
		Texture* diffuse = model->GetTexture(matIdx);
		Texture* normal = model->GetNormalMap(matIdx);
		if (diffuse || normal) {
			TextureLayer layer;
			layer.texture = diffuse;
			layer.normalMap = normal;
			layer.texturePath = diffuse ? diffuse->GetFileLocation() : "";
			layer.normalMapPath = normal ? normal->GetFileLocation() : "";
			newObj->AddTextureLayer(layer);
		}

		// === AUTO-LOD GENERATION ===
		const auto& meshDataList = model->GetMeshDataList();
		if (!meshDataList.empty() && newObj->GetMesh()) {
			QueueLODGeneration(newObj, meshDataList[0]);
		}

		objects.push_back(newObj);
		SetSelectedIndex((int)objects.size() - 1);
		printf("[SceneManager] Instantiated single-mesh model: %s\n", baseName.c_str());

		// Record undo
		undoManager.PushAction(std::make_unique<CreateObjectAction>(this, std::vector<GameObject*>{newObj}, "Instantiate " + baseName));
	}
}

void SceneManager::CreateLight(LightType type, glm::vec3 spawnPos)
{
	if (type == LightType::Point) {
		if (globalPointLights && globalPointLightCount && *globalPointLightCount < MAX_POINT_LIGHTS) {
			unsigned int idx = *globalPointLightCount;
			globalPointLights[idx] = PointLight(1024, 1024, 0.01f, 100.0f, 1.0f, 1.0f, 1.0f, 0.1f, 0.8f, 0.0f, 5.0f, 0.0f, 1.0f, 0.02f, 0.01f);
			*globalPointLights[idx].GetPositionPtr() = spawnPos;
			
			LightObject* newLightObj = new LightObject("Point Light " + std::to_string(lights.size()), &globalPointLights[idx]);
			lights.push_back(newLightObj);
			(*globalPointLightCount)++;
			SetSelectedLightIndex((int)lights.size() - 1);

			// Record undo
			auto action = std::make_unique<CreateLightAction>(this, type, "Create Point Light");
			action->SetCreatedIndex((int)lights.size() - 1);
			undoManager.PushAction(std::move(action));
		}
	} else if (type == LightType::Spot) {
		if (globalSpotLights && globalSpotLightCount && *globalSpotLightCount < MAX_SPOT_LIGHTS) {
			unsigned int idx = *globalSpotLightCount;
			globalSpotLights[idx] = SpotLight(1024, 1024, 0.01f, 100.0f, 1.0f, 1.0f, 1.0f, 0.1f, 1.0f, 0.0f, 5.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.02f, 0.01f, 20.0f);
			*globalSpotLights[idx].GetPositionPtr() = spawnPos;
			
			LightObject* newLightObj = new LightObject("Spot Light " + std::to_string(lights.size()), &globalSpotLights[idx]);
			lights.push_back(newLightObj);
			(*globalSpotLightCount)++;
			SetSelectedLightIndex((int)lights.size() - 1);

			// Record undo
			auto action = std::make_unique<CreateLightAction>(this, type, "Create Spot Light");
			action->SetCreatedIndex((int)lights.size() - 1);
			undoManager.PushAction(std::move(action));
		}
	}
}

void SceneManager::DeleteLight(int index)
{
	if (index < 0 || index >= (int)lights.size()) return;

	LightObject* light = lights[index];
	LightType type = light->GetLightType();

	if (type == LightType::Directional) return;

	if (type == LightType::Point && globalPointLights && globalPointLightCount) {
		PointLight* ptr = light->GetPointLight();
		int arrayIdx = (int)(ptr - globalPointLights);
		if (arrayIdx >= 0 && arrayIdx < (int)*globalPointLightCount) {
			for (unsigned int j = arrayIdx; j < *globalPointLightCount - 1; j++)
				globalPointLights[j] = std::move(globalPointLights[j + 1]);
			(*globalPointLightCount)--;

			for (auto* lo : lights) {
				if (lo == light) continue;
				if (lo->GetLightType() == LightType::Point && lo->GetPointLight() > ptr)
					lo->SetPointLight(lo->GetPointLight() - 1);
			}
		}
	}
	else if (type == LightType::Spot && globalSpotLights && globalSpotLightCount) {
		SpotLight* ptr = light->GetSpotLight();
		int arrayIdx = (int)(ptr - globalSpotLights);
		if (arrayIdx >= 0 && arrayIdx < (int)*globalSpotLightCount) {
			for (unsigned int j = arrayIdx; j < *globalSpotLightCount - 1; j++)
				globalSpotLights[j] = std::move(globalSpotLights[j + 1]);
			(*globalSpotLightCount)--;

			for (auto* lo : lights) {
				if (lo == light) continue;
				if (lo->GetLightType() == LightType::Spot && lo->GetSpotLight() > ptr)
					lo->SetSpotLight(lo->GetSpotLight() - 1);
			}
		}
	}

	delete light;
	lights.erase(lights.begin() + index);
	selectedLightIndices.clear();
}

std::string SceneManager::UniqueName(const std::string& wanted) const
{
	std::unordered_set<std::string> taken;
	for (const GameObject* obj : objects) taken.insert(obj->GetName());
	if (!taken.count(wanted)) return wanted;
	// "Cube (2)" counts on from "Cube"
	std::string base = wanted;
	const size_t open = base.rfind(" (");
	if (open != std::string::npos && open > 0 && base.back() == ')' && base.size() > open + 3
		&& std::all_of(base.begin() + open + 2, base.end() - 1, [](unsigned char ch) { return std::isdigit(ch); }))
		base.resize(open);
	for (int n = 1;; n++) {
		const std::string name = base + " (" + std::to_string(n) + ")";
		if (!taken.count(name)) return name;
	}
}

std::vector<GameObject*> SceneManager::SelectedBranches() const
{
	std::unordered_set<GameObject*> selected;
	for (int idx : selectedObjectIndices) if (idx >= 0 && idx < (int)objects.size()) selected.insert(objects[idx]);
	std::vector<GameObject*> branches;
	for (int idx : selectedObjectIndices) {
		if (idx < 0 || idx >= (int)objects.size()) continue;
		bool inside = false;
		for (GameObject* p = objects[idx]->GetParent(); p && !inside; p = p->GetParent()) inside = selected.count(p) > 0;
		if (!inside) branches.push_back(objects[idx]);
	}
	return branches;
}

void SceneManager::AddClone(GameObject* source, GameObject* parent, std::vector<GameObject*>& created)
{
	GameObject* clone = source->Clone(UniqueName(source->GetName()));
	if (parent) parent->AddChild(clone);
	// Every object of the branch is one of the scene's (the list draws, saves and deletes them)
	std::function<void(GameObject*)> add = [&](GameObject* obj) {
		objects.push_back(obj);
		created.push_back(obj);
		for (GameObject* child : obj->GetChildren()) add(child);
	};
	const int index = (int)objects.size();
	add(clone);
	SetSelectedIndex(index, true);
}

void SceneManager::DuplicateSelected()
{
	const std::vector<GameObject*> branches = SelectedBranches();
	if (branches.empty()) {
		if (selectedLightIndices.empty()) return;
		CopySelected();
		Paste();
		return;
	}
	ClearSelection();
	std::vector<GameObject*> created;
	for (GameObject* obj : branches) AddClone(obj, obj->GetParent(), created);
	undoManager.PushAction(std::make_unique<CreateObjectAction>(this, created, branches.size() == 1 ? "Duplicate " + branches[0]->GetName() : "Duplicate objects"));
}

void SceneManager::Reparent(const std::vector<GameObject*>& moved, GameObject* parent)
{
	for (GameObject* obj : moved) {
		bool cycle = obj == parent;
		for (GameObject* p = parent; p && !cycle; p = p->GetParent()) cycle = p == obj;
		if (cycle || obj->GetParent() == parent) continue;
		auto action = std::make_unique<ReparentAction>(obj, obj->GetParent(), parent);
		obj->SetParent(parent);
		undoManager.PushAction(std::move(action));
	}
}

void SceneManager::CopySelected()
{
	ClearClipboard();

	// Whole branches: a selected child of a selected object comes along with it
	for (GameObject* original : SelectedBranches()) {
		clipboardObjects.push_back(original->Clone(original->GetName()));
		clipboardParents.push_back(original->GetParent());
	}

	// Copy Lights
	for (int idx : selectedLightIndices) {
		if (idx >= 0 && idx < (int)lights.size()) {
			LightObject* lo = lights[idx];
			LightClipboardEntry entry;
			entry.type = lo->GetLightType();
			entry.name = lo->GetName();
			entry.color = *lo->GetColorPtr();
			entry.ambientIntensity = *lo->GetAmbientIntensityPtr();
			entry.diffuseIntensity = *lo->GetDiffuseIntensityPtr();
			
			if (lo->GetPositionPtr()) entry.position = *lo->GetPositionPtr();
			if (lo->GetDirectionPtr()) entry.direction = *lo->GetDirectionPtr();
			if (lo->GetConstantPtr()) entry.constant = *lo->GetConstantPtr();
			if (lo->GetLinearPtr()) entry.linear = *lo->GetLinearPtr();
			if (lo->GetExponentPtr()) entry.exponent = *lo->GetExponentPtr();
			if (entry.type == LightType::Spot) entry.edge = *lo->GetSpotEdgePtr();
			
			clipboardLights.push_back(entry);
		}
	}

	if (!clipboardObjects.empty() || !clipboardLights.empty()) {
		printf("[SceneManager] Copied %d objects and %d lights to clipboard.\n", 
			(int)clipboardObjects.size(), (int)clipboardLights.size());
	}
}

void SceneManager::Paste()
{
	if (clipboardObjects.empty() && clipboardLights.empty()) return;

	ClearSelection();

	std::vector<GameObject*> pasted;
	for (size_t i = 0; i < clipboardObjects.size(); i++) {
		// Cloned again, so it can be pasted many times; next to the original where that still has its parent
		GameObject* parent = clipboardParents[i];
		if (std::find(objects.begin(), objects.end(), parent) == objects.end()) parent = nullptr;
		AddClone(clipboardObjects[i], parent, pasted);
	}
	if (!pasted.empty()) undoManager.PushAction(std::make_unique<CreateObjectAction>(this, pasted, pasted.size() == 1 ? "Paste " + pasted[0]->GetName() : "Paste objects"));

	// Paste Lights
	for (const auto& entry : clipboardLights) {
		const size_t lightsBefore = lights.size();
		CreateLight(entry.type, entry.position);
		if (lights.size() == lightsBefore) continue;	// No room for another
		// The new light is now at lights.back(), and it's already selected by CreateLight
		LightObject* lo = lights.back();
		lo->SetName(entry.name);
		*lo->GetColorPtr() = entry.color;
		*lo->GetAmbientIntensityPtr() = entry.ambientIntensity;
		*lo->GetDiffuseIntensityPtr() = entry.diffuseIntensity;
		if (lo->GetDirectionPtr()) *lo->GetDirectionPtr() = entry.direction;
		if (lo->GetConstantPtr()) *lo->GetConstantPtr() = entry.constant;
		if (lo->GetLinearPtr()) *lo->GetLinearPtr() = entry.linear;
		if (lo->GetExponentPtr()) *lo->GetExponentPtr() = entry.exponent;
		if (entry.type == LightType::Spot) *lo->GetSpotEdgePtr() = entry.edge;
		
		// If we are pasting multiple lights, we need to add them to selection
		// CreateLight already adds one, but Paste might handle multiple
		if (clipboardLights.size() > 1) {
			if (!IsLightSelected((int)lights.size() - 1)) {
				selectedLightIndices.push_back((int)lights.size() - 1);
			}
		}
	}

	printf("[SceneManager] Pasted %d objects and %d lights.\n", 
		(int)clipboardObjects.size(), (int)clipboardLights.size());
}

void SceneManager::ClearClipboard()
{
	for (auto* obj : clipboardObjects) {
		// Since these are detached clones, we need a way to delete them.
		// However, GameObject destructor removes from parent.
		// But these aren't in the scene list, so it's safe.
		delete obj; 
	}
	clipboardObjects.clear();
	clipboardParents.clear();
	clipboardLights.clear();
}

// =====================================================================
// Picking System
// =====================================================================

static glm::vec3 EncodeID(int id)
{
	return glm::vec3(
		(((id & 0x0000FF) >> 0) + 0.5f) / 255.0f,
		(((id & 0x00FF00) >> 8) + 0.5f) / 255.0f,
		(((id & 0xFF0000) >> 16) + 0.5f) / 255.0f
	);
}

static int DecodeID(unsigned char pixel[3])
{
	return pixel[0] + pixel[1] * 256 + pixel[2] * 256 * 256;
}

void SceneManager::InitPicking(int width, int height)
{
	if (pickingFBO && width == pickWidth && height == pickHeight) return;

	if (pickingFBO) {
		glDeleteFramebuffers(1, &pickingFBO);
		glDeleteTextures(1, &pickingTexture);
		glDeleteRenderbuffers(1, &pickingDepth);
	}

	printf("[SceneManager] Initializing picking FBO: %d x %d (Previous: %d x %d, FBO ID: %u)\n", 
		width, height, pickWidth, pickHeight, pickingFBO);

	pickWidth = width;
	pickHeight = height;

	glGenFramebuffers(1, &pickingFBO);
	glBindFramebuffer(GL_FRAMEBUFFER, pickingFBO);

	glGenTextures(1, &pickingTexture);
	glBindTexture(GL_TEXTURE_2D, pickingTexture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, width, height, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pickingTexture, 0);

	glGenRenderbuffers(1, &pickingDepth);
	glBindRenderbuffer(GL_RENDERBUFFER, pickingDepth);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT, width, height);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, pickingDepth);

	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		printf("Picking framebuffer not complete!\n");

	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	if (!pickingInitialized) {
		pickingShader.CreateFromFiles("Shaders/picking.vert", "Shaders/picking.frag");
		pickingInitialized = true;
	}
}

int SceneManager::PickObject(float mouseX, float mouseY, const glm::mat4& projection, const glm::mat4& view, glm::vec3 cameraPos, float viewportWidth, float viewportHeight, bool additive)
{
	if (!pickingInitialized) return -1;

	// State safety for picking pass - disable all interference
	GLint oldViewport[4];
	glGetIntegerv(GL_VIEWPORT, oldViewport);
	
	GLboolean oldBlend = glIsEnabled(GL_BLEND);
	GLboolean oldScissor = glIsEnabled(GL_SCISSOR_TEST);
	GLboolean oldDepthTest = glIsEnabled(GL_DEPTH_TEST);
	GLboolean oldCullFace = glIsEnabled(GL_CULL_FACE);
	GLboolean oldDither = glIsEnabled(GL_DITHER);
	GLint oldDepthFunc; glGetIntegerv(GL_DEPTH_FUNC, &oldDepthFunc);
	GLint oldCullMode; glGetIntegerv(GL_CULL_FACE_MODE, &oldCullMode);
	GLint oldPolygonMode[2]; glGetIntegerv(GL_POLYGON_MODE, oldPolygonMode);

	glDisable(GL_BLEND);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_STENCIL_TEST);
	glDisable(GL_DITHER);
#ifdef GL_MULTISAMPLE
	glDisable(GL_MULTISAMPLE);
#endif
#ifdef GL_FRAMEBUFFER_SRGB
	glDisable(GL_FRAMEBUFFER_SRGB);
#endif

	glBindFramebuffer(GL_FRAMEBUFFER, pickingFBO);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	glViewport(0, 0, pickWidth, pickHeight);
	
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glDepthFunc(GL_LESS);
	glDepthMask(GL_TRUE);
	glEnable(GL_DEPTH_TEST);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);

	pickingShader.UseShader();

	glUniformMatrix4fv(pickingShader.GetProjectionLocation(), 1, GL_FALSE, glm::value_ptr(projection));
	glUniformMatrix4fv(pickingShader.GetViewLocation(), 1, GL_FALSE, glm::value_ptr(view));

	GLint modelLoc = pickingShader.GetModelLocation();
	GLint colorLoc = glGetUniformLocation(pickingShader.GetShaderID(), "pickingColor");
	GLint isBillboardLoc = glGetUniformLocation(pickingShader.GetShaderID(), "isBillboard");
	GLint worldPosLoc = glGetUniformLocation(pickingShader.GetShaderID(), "worldPos");
	GLint iconSizeLoc = glGetUniformLocation(pickingShader.GetShaderID(), "iconSize");

	// Reset uniform state: Ensure objects are NOT drawn as billboards
	glUniform1i(isBillboardLoc, 0);

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE); 
	glEnable(GL_CULL_FACE);

	// Scale mouse coordinates from viewport window space to picking FBO space
	float scaleX = (float)pickWidth / viewportWidth;
	float scaleY = (float)pickHeight / viewportHeight;
	int readX = (int)(mouseX * scaleX);
	int readY = pickHeight - (int)(mouseY * scaleY);

	// 1. OBJECTS PASS (Base Geometry)
	for (int i = 0; i < (int)objects.size(); i++)
	{
		glm::vec3 color = EncodeID(i + 1);
		glUniform3f(colorLoc, color.r, color.g, color.b);
		glm::mat4 modelMatrix = objects[i]->GetWorldMatrix();
		glUniformMatrix4fv(modelLoc, 1, GL_FALSE, glm::value_ptr(modelMatrix));
		if (objects[i]->GetModel()) objects[i]->GetModel()->RenderModel(-1, -1, -1, -1);
		else if (objects[i]->GetMesh()) objects[i]->GetMesh()->RenderMesh();
	}

	// Capture depth of regular objects BEFORE we clear it for icons/gizmos
	glFlush(); 
	float sceneDepth;
	glReadPixels(readX, readY, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &sceneDepth);

	// 2. OVERLAY PASS (Icons, Gizmos) - Clear depth so they draw on top
	glClear(GL_DEPTH_BUFFER_BIT);

	// Light icons
	if (iconMesh)
	{
		glDisable(GL_CULL_FACE);
		glUniform1i(isBillboardLoc, 1);
		glUniform1f(iconSizeLoc, 0.7f);
		for (int i = 0; i < (int)lights.size(); i++)
		{
			glm::vec3 color = EncodeID(i + 10000);
			glUniform3f(colorLoc, color.r, color.g, color.b);
			glm::vec3* pos = lights[i]->GetPositionPtr();
			if (pos) {
				glUniform3f(worldPosLoc, pos->x, pos->y, pos->z);
				iconMesh->RenderMesh();
			}
		}
	}

	glEnable(GL_CULL_FACE);
	glFlush();
	glFinish(); // Ensure AMD driver completes FBO rendering before final read

	unsigned char pixel[3];
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(readX, readY, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, pixel);
	int pickedID = DecodeID(pixel);

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDrawBuffer(GL_BACK);
	glReadBuffer(GL_BACK);
	glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
	
	// Restore all modified states
	if (oldBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
	if (oldScissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
#ifdef GL_MULTISAMPLE
	glEnable(GL_MULTISAMPLE);
#endif
	if (!oldDepthTest) glDisable(GL_DEPTH_TEST); else glEnable(GL_DEPTH_TEST);
	if (!oldCullFace) glDisable(GL_CULL_FACE); else glEnable(GL_CULL_FACE);
	if (oldDither) glEnable(GL_DITHER); else glDisable(GL_DITHER);
	glDepthFunc(oldDepthFunc);
	glCullFace(oldCullMode);
	glPolygonMode(GL_FRONT_AND_BACK, oldPolygonMode[0]);

	// Smart Instance Selection (Raycast) — select in-place, don't extract
	bool instanceWon = false;
	
	// Only try to select scatter if we didn't hit a Light Icon (10000-19999)
	if (pickedID < 10000) {
		glm::vec3 rayDir = GetMouseRay(mouseX, mouseY, projection, view, viewportWidth, viewportHeight);
		float bestDist = FLT_MAX;
		InstancedGroup* bestGroup = nullptr;
		int bestIndex = -1;

		for (auto* group : instancedGroups) {
			int hitIndex;
			float hitDist;
			if (group->Raycast(cameraPos, rayDir, hitIndex, hitDist)) {
				if (hitDist < bestDist) {
					bestDist = hitDist;
					bestGroup = group;
					bestIndex = hitIndex;
				}
			}
		}

		if (bestGroup && bestIndex != -1) {
			// Project hit point into window space to compare against original scene depth
			glm::vec3 hitPoint = cameraPos + rayDir * bestDist;
			glm::vec4 clipSpace = projection * view * glm::vec4(hitPoint, 1.0f);
			float ndcDepth = clipSpace.z / clipSpace.w;
			float winDepth = ndcDepth * 0.5f + 0.5f;

			// If hit point is closer than the original world objects (terrain, floor, etc.)
			auto GetLinearDepth = [&](float d) -> float {
				float ndc = d * 2.0f - 1.0f;
				float A = projection[2][2];
				float B = projection[3][2];
				float denom = A + ndc;
				if (std::abs(denom) < 0.00001f) return 10000.0f;
				return std::abs(B / denom);
			};

			float linWinDepth = GetLinearDepth(winDepth);
			float linSceneDepth = GetLinearDepth(sceneDepth);

			// The hit is on the instance's real triangles now: it only has to be in front of the
			// scene's surface (a little slack for depth precision), not 1.5 m behind it
			if (linWinDepth <= linSceneDepth * 1.002f + 0.05f) {
				instanceWon = true;
				// Select in-place on GPU instead of extracting to a costly GameObject.
				// This keeps all instances in the fast instanced rendering pipeline.
				if (!additive) ClearSelection(); // Clear regular object/light selection
				bestGroup->SelectInstances({bestIndex}, additive);
				return 30000 + bestIndex; // Return a special ID indicating instance selection
			}
		}
	}

	// Final Selection Logic
	if (!instanceWon) {
		if (pickedID > 0 && pickedID <= (int)objects.size()) {
			SetSelectedIndex(pickedID - 1, additive);
		}
		else if (pickedID >= 10000 && pickedID < 10000 + (int)lights.size()) {
			SetSelectedLightIndex(pickedID - 10000, additive);
		}
		else if (pickedID < 20000 && !additive) {
			// If we hit background (0) or something else below gizmos, clear selection
			ClearSelection();
		}
	}

	return pickedID;
}

// =====================================================================
// Icons
// =====================================================================

void SceneManager::InitIcons()
{
	iconShader.CreateFromFiles("Shaders/icon.vert", "Shaders/icon.frag");
	
	if (iconShader.GetShaderID() == 0) {
		printf("Icon shader failed to initialize!\n");
		return;
	}

	lightIconTexture = new Texture("Icons/Light.png");
	if (!lightIconTexture->LoadTextureA()) {
		printf("Failed to load Light.png icon!\n");
		delete lightIconTexture;
		lightIconTexture = nullptr;
		return;
	}

	CreateIconMesh();
	debugSphereMesh = PrimitiveGenerator::CreateSphere(16, 16);
	debugCubeMesh = PrimitiveGenerator::CreateCube();
}

void SceneManager::CreateIconMesh()
{
	unsigned int indices[] = { 0, 2, 1, 1, 2, 3 };

	GLfloat vertices[] = {
		-0.5f, -0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
		 0.5f, -0.5f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
		-0.5f,  0.5f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
		 0.5f,  0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f
	};

	iconMesh = new Mesh();
	iconMesh->CreateMesh(vertices, indices, 56, 6);
}

void SceneManager::RenderIcons(glm::mat4 projection, glm::mat4 view)
{
	if (!iconMesh || !lightIconTexture || iconShader.GetShaderID() == 0) return;

	while (glGetError() != GL_NO_ERROR);

	iconShader.UseShader();
	
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	glDepthMask(GL_TRUE);
	glDisable(GL_CULL_FACE);
	
	GLint projLoc = iconShader.GetProjectionLocation();
	GLint viewLoc = iconShader.GetViewLocation();
	
	if (projLoc != -1) glUniformMatrix4fv(projLoc, 1, GL_FALSE, glm::value_ptr(projection));
	if (viewLoc != -1) glUniformMatrix4fv(viewLoc, 1, GL_FALSE, glm::value_ptr(view));
	
	GLint worldPosLoc = glGetUniformLocation(iconShader.GetShaderID(), "worldPos");
	GLint iconSizeLoc = glGetUniformLocation(iconShader.GetShaderID(), "iconSize");
	GLint textureLoc = glGetUniformLocation(iconShader.GetShaderID(), "theTexture");
	GLint iconColorLoc = glGetUniformLocation(iconShader.GetShaderID(), "iconColor");
	
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, lightIconTexture->GetTextureID());
	
	if (textureLoc != (GLuint)-1) glUniform1i(textureLoc, 0); 
	if (iconSizeLoc != (GLuint)-1) glUniform1f(iconSizeLoc, 0.5f); 

	for (auto* light : lights)
	{
		if (!light) continue;

		glm::vec3* pos = light->GetPositionPtr();
		if (pos)
		{
			if (worldPosLoc != -1) glUniform3f(worldPosLoc, pos->x, pos->y, pos->z);
			
			glm::vec3* color = light->GetColorPtr();
			if (iconColorLoc != -1 && color) glUniform3f(iconColorLoc, color->x, color->y, color->z);
			
			iconMesh->RenderMesh();
		}
	}

	glUseProgram(0);
	glEnable(GL_CULL_FACE);
	
	GLenum err = glGetError();
	if (err != GL_NO_ERROR) {
		printf("OpenGL error in RenderIcons: 0x%x\n", err);
	}
}

// =====================================================================
// Gizmo
// =====================================================================

void SceneManager::InitGizmo()
{
	gizmoShader.CreateFromFiles("Shaders/gizmo.vert", "Shaders/gizmo.frag");
	if (gizmoShader.GetShaderID() == 0) printf("Gizmo shader failed to initialize!\n");
}

namespace {
	// PackedInstance rotation, exactly as instanced_object.vert builds it (rz * ry * rx of its
	// column-major matrices)
	glm::mat3 InstanceRotation(const glm::vec3& eulerDeg)
	{
		glm::vec3 r = glm::radians(eulerDeg);
		float cx = std::cos(r.x), sx = std::sin(r.x), cy = std::cos(r.y), sy = std::sin(r.y), cz = std::cos(r.z), sz = std::sin(r.z);
		glm::mat3 rx(1, 0, 0, 0, cx, -sx, 0, sx, cx);
		glm::mat3 ry(cy, 0, sy, 0, 1, 0, -sy, 0, cy);
		glm::mat3 rz(cz, -sz, 0, sz, cz, 0, 0, 0, 1);
		return rz * ry * rx;
	}

	// Inverse of InstanceRotation (that matrix is Rz(-z) * Ry(-y) * Rx(-x) in the usual sense)
	glm::vec3 InstanceEuler(const glm::mat3& m)
	{
		float b = std::asin(glm::clamp(-m[0][2], -1.0f, 1.0f));
		float a, c;
		if (std::abs(m[0][2]) < 0.9999f) {
			a = std::atan2(m[1][2], m[2][2]);
			c = std::atan2(m[0][1], m[0][0]);
		}
		else { // Gimbal lock: put it all in one angle
			a = 0.0f;
			c = std::atan2(-m[1][0], m[1][1]);
		}
		return -glm::degrees(glm::vec3(a, b, c));
	}

	// What a child's local transform is relative to (mirrors GameObject::GetWorldMatrix)
	glm::mat4 ParentFrame(GameObject* obj)
	{
		if (!obj->GetParent()) return glm::mat4(1.0f);
		glm::mat4 p = obj->GetParent()->GetWorldMatrix();
		if (!obj->GetInheritScale()) {
			p[0] = glm::normalize(p[0]);
			p[1] = glm::normalize(p[1]);
			p[2] = glm::normalize(p[2]);
		}
		return p;
	}

	glm::mat3 Orthonormal(const glm::mat4& m)
	{
		glm::vec3 x = glm::vec3(m[0]), y = glm::vec3(m[1]), z = glm::vec3(m[2]);
		float lx = glm::length(x), ly = glm::length(y), lz = glm::length(z);
		if (lx < 1e-6f || ly < 1e-6f || lz < 1e-6f) return glm::mat3(1.0f);
		return glm::mat3(x / lx, y / ly, z / lz);
	}
}

// Pivot and orientation for the selection: objects first, then lights, then scattered instances
// (one kind is dragged at a time, as the selection allows only one kind anyway)
bool SceneManager::GetGizmoTarget(glm::vec3& pivot, glm::mat3& orientation, bool& canRotate, bool& canScale)
{
	bool center = gizmo.pivot == TransformGizmo::Pivot::Center;
	orientation = glm::mat3(1.0f);
	int active = GetSelectedIndex();
	if (active != -1) {
		glm::mat4 w = objects[active]->GetWorldMatrix();
		orientation = Orthonormal(w);
		if (center) {
			glm::vec3 lo(FLT_MAX), hi(-FLT_MAX);
			for (int idx : selectedObjectIndices) {
				if (idx < 0 || idx >= (int)objects.size()) continue;
				glm::vec3 bMin, bMax;
				objects[idx]->GetWorldBounds(bMin, bMax);
				lo = glm::min(lo, bMin);
				hi = glm::max(hi, bMax);
			}
			pivot = (lo + hi) * 0.5f;
		}
		else {
			pivot = glm::vec3(w[3]);
		}
		canRotate = canScale = true;
		return true;
	}

	int activeLight = GetSelectedLightIndex();
	if (activeLight != -1) {
		glm::vec3* lp = lights[activeLight]->GetPositionPtr();
		if (!lp) return false; // Directional: nothing to move
		glm::vec3 sum(0.0f);
		int count = 0, withDirection = 0;
		for (int idx : selectedLightIndices) {
			if (idx < 0 || idx >= (int)lights.size()) continue;
			glm::vec3* p = lights[idx]->GetPositionPtr();
			if (!p) continue;
			sum += *p;
			count++;
			if (lights[idx]->GetDirectionPtr()) withDirection++;
		}
		pivot = center && count > 0 ? sum / (float)count : *lp;
		canRotate = withDirection > 0 || count > 1; // Spot lights turn; several lights orbit the pivot
		canScale = count > 1;                        // Spreads a group of lights
		return true;
	}

	glm::vec3 sum(0.0f), last(0.0f);
	int count = 0;
	glm::vec3 lastRot(0.0f);
	for (auto* group : instancedGroups) {
		if (!group || group->selectedInstanceIndices.empty()) continue;
		for (int idx : group->selectedInstanceIndices) {
			if (idx < 0 || idx >= (int)group->cpuInstances.size()) continue;
			const auto& inst = group->cpuInstances[idx];
			last = glm::vec3(inst.positionAndScale);
			lastRot = glm::vec3(inst.rotationAndFlags);
			sum += last;
			count++;
		}
	}
	if (count == 0) return false;
	pivot = center ? sum / (float)count : last;
	orientation = InstanceRotation(lastRot);
	canRotate = canScale = true;
	return true;
}

void SceneManager::SyncGizmo(const glm::mat4& view, const glm::mat4& projection, glm::vec2 viewportSize)
{
	gizmo.SetView(view, projection, viewportSize);
	if (gizmo.IsDragging()) return; // The drag keeps its own pivot
	glm::vec3 pivot;
	glm::mat3 orientation;
	bool canRotate = false, canScale = false;
	if (!isBoxSelecting && GetGizmoTarget(pivot, orientation, canRotate, canScale))
		gizmo.SetTarget(pivot, orientation, canRotate, canScale);
	else
		gizmo.ClearTarget();
}

void SceneManager::UpdateGizmoHover(float mouseX, float mouseY, bool inViewport)
{
	if (gizmo.IsDragging()) return;
	gizmo.SetHovered(inViewport ? gizmo.HitTest(glm::vec2(mouseX, mouseY)) : TransformGizmo::None);
}

void SceneManager::DrawGizmo(ImDrawList* drawList, glm::vec2 viewportScreenPos, const glm::mat4& view, const glm::mat4& projection, glm::vec2 viewportSize)
{
	SyncGizmo(view, projection, viewportSize);
	if (!isBoxSelecting) gizmo.Draw(drawList, viewportScreenPos);
}

void SceneManager::BeginGizmoDrag()
{
	gizmoObjects.clear();
	gizmoLights.clear();
	gizmoInstances.clear();
	gizmoChanged = false;

	if (!selectedObjectIndices.empty()) {
		std::set<GameObject*> selected;
		for (int idx : selectedObjectIndices)
			if (idx >= 0 && idx < (int)objects.size()) selected.insert(objects[idx]);
		for (GameObject* obj : selected) {
			// A child whose parent moves too follows it: transforming it as well would do it twice
			bool ancestorSelected = false;
			for (GameObject* p = obj->GetParent(); p; p = p->GetParent())
				if (selected.count(p)) { ancestorSelected = true; break; }
			if (ancestorSelected) continue;
			Transform& t = obj->GetTransform();
			gizmoObjects.push_back({ obj, obj->GetWorldMatrix(), ParentFrame(obj), t.GetPosition(), t.GetRotation(), t.GetScale() });
		}
	}
	else if (!selectedLightIndices.empty()) {
		for (int idx : selectedLightIndices) {
			if (idx < 0 || idx >= (int)lights.size()) continue;
			LightObject* lo = lights[idx];
			glm::vec3* p = lo->GetPositionPtr();
			if (!p) continue;
			glm::vec3* d = lo->GetDirectionPtr();
			gizmoLights.push_back({ lo, *p, d != nullptr, d ? *d : glm::vec3(0.0f) });
		}
	}
	else {
		for (auto* group : instancedGroups) {
			if (!group || group->selectedInstanceIndices.empty()) continue;
			for (int idx : group->selectedInstanceIndices) {
				if (idx < 0 || idx >= (int)group->cpuInstances.size()) continue;
				const auto& inst = group->cpuInstances[idx];
				gizmoInstances.push_back({ group, idx, inst.positionAndScale, inst.rotationAndFlags });
			}
		}
	}
}

// The drag's result applied to every start state (never accumulated: no drift)
void SceneManager::ApplyGizmoDrag()
{
	TransformGizmo::Handle h = gizmo.GetActive();
	const bool move = TransformGizmo::IsMove(h), rotate = TransformGizmo::IsRotate(h);
	const glm::vec3 P = gizmo.GetDragPivot();
	const glm::vec3 T = gizmo.GetTranslation();
	const glm::quat Q = gizmo.GetRotation();
	const glm::mat3 R = glm::mat3_cast(Q);
	const glm::vec3 S = gizmo.GetScale();
	const glm::mat3 B = gizmo.GetDragAxes();
	const glm::mat3 Bt = glm::transpose(B);

	auto NewPosition = [&](const glm::vec3& p0) {
		if (move) return p0 + T;
		if (rotate) return P + R * (p0 - P);
		return P + B * (S * (Bt * (p0 - P)));
	};

	for (auto& st : gizmoObjects) {
		Transform& t = st.object->GetTransform();
		glm::mat4 invParent = glm::inverse(st.parent);
		glm::vec3 worldPos = NewPosition(glm::vec3(st.world[3]));
		if (rotate) {
			glm::mat4 w(glm::mat3(R) * glm::mat3(st.world));
			w[3] = glm::vec4(worldPos, 1.0f);
			t.SetFromMatrix(invParent * w);
			t.SetScale(st.scale); // Rotating never changes the scale (no rounding drift)
		}
		else {
			t.SetPosition(glm::vec3(invParent * glm::vec4(worldPos, 1.0f)));
			if (!move) {
				// The object's own axes, weighted by how much each lies along each gizmo axis
				glm::mat3 axes = Orthonormal(st.world);
				glm::vec3 f;
				for (int j = 0; j < 3; j++) {
					glm::vec3 c = Bt * axes[j];
					f[j] = c.x * c.x * S.x + c.y * c.y * S.y + c.z * c.z * S.z;
				}
				t.SetScale(st.scale * f);
			}
			else {
				t.SetRotation(st.rotation);
				t.SetScale(st.scale);
			}
		}
		st.object->SetDirty();
	}

	for (auto& st : gizmoLights) {
		st.light->SetPosition(NewPosition(st.position));
		if (st.hasDirection) {
			glm::vec3* d = st.light->GetDirectionPtr();
			if (d) *d = rotate ? glm::normalize(R * st.direction) : st.direction;
		}
	}

	if (!gizmoInstances.empty()) {
		std::set<InstancedGroup*> dirty;
		float uniform = std::cbrt(S.x * S.y * S.z);
		for (auto& st : gizmoInstances) {
			if (st.index < 0 || st.index >= (int)st.group->cpuInstances.size()) continue;
			auto& inst = st.group->cpuInstances[st.index];
			glm::vec3 pos = NewPosition(glm::vec3(st.positionAndScale));
			inst.positionAndScale = glm::vec4(pos, st.positionAndScale.w * (move || rotate ? 1.0f : uniform));
			glm::vec3 euler = rotate ? InstanceEuler(R * InstanceRotation(glm::vec3(st.rotationAndFlags))) : glm::vec3(st.rotationAndFlags);
			inst.rotationAndFlags = glm::vec4(euler, st.rotationAndFlags.w);
			dirty.insert(st.group);
		}
		for (auto* group : dirty) group->ReuploadGPU();
	}
	gizmoChanged = true;
}

void SceneManager::RestoreGizmoStart()
{
	for (auto& st : gizmoObjects) {
		Transform& t = st.object->GetTransform();
		t.SetPosition(st.position);
		t.SetRotation(st.rotation);
		t.SetScale(st.scale);
		st.object->SetDirty();
	}
	for (auto& st : gizmoLights) {
		st.light->SetPosition(st.position);
		glm::vec3* d = st.light->GetDirectionPtr();
		if (st.hasDirection && d) *d = st.direction;
	}
	std::set<InstancedGroup*> dirty;
	for (auto& st : gizmoInstances) {
		if (st.index < 0 || st.index >= (int)st.group->cpuInstances.size()) continue;
		st.group->cpuInstances[st.index].positionAndScale = st.positionAndScale;
		st.group->cpuInstances[st.index].rotationAndFlags = st.rotationAndFlags;
		dirty.insert(st.group);
	}
	for (auto* group : dirty) group->ReuploadGPU();
}

// One undo step per drag, and none for a click that moved nothing
void SceneManager::EndGizmoDrag()
{
	TransformGizmo::Handle h = gizmo.GetActive();
	const char* verb = TransformGizmo::IsMove(h) ? "Move" : TransformGizmo::IsRotate(h) ? "Rotate" : "Scale";
	auto Describe = [&](size_t n, const char* one, const char* many) {
		return n == 1 ? std::string(verb) + " " + one : std::string(verb) + " " + std::to_string(n) + " " + many;
	};

	if (gizmoChanged && !gizmoObjects.empty()) {
		std::vector<TransformSnapshot> before, after;
		for (auto& st : gizmoObjects) {
			Transform& t = st.object->GetTransform();
			if (t.GetPosition() == st.position && t.GetRotation() == st.rotation && t.GetScale() == st.scale) continue;
			before.push_back({ st.object, st.position, st.rotation, st.scale });
			after.push_back({ st.object, t.GetPosition(), t.GetRotation(), t.GetScale() });
		}
		if (!before.empty()) undoManager.PushAction(std::make_unique<TransformAction>(Describe(before.size(), "Object", "Objects"), before, after));
	}
	if (gizmoChanged && !gizmoLights.empty()) {
		std::vector<LightTransformSnapshot> before, after;
		for (auto& st : gizmoLights) {
			glm::vec3* p = st.light->GetPositionPtr();
			glm::vec3* d = st.light->GetDirectionPtr();
			glm::vec3 pos = p ? *p : st.position, dir = d ? *d : st.direction;
			if (pos == st.position && (!st.hasDirection || dir == st.direction)) continue;
			before.push_back({ st.light, st.position, st.hasDirection, st.direction });
			after.push_back({ st.light, pos, st.hasDirection, dir });
		}
		if (!before.empty()) undoManager.PushAction(std::make_unique<LightTransformAction>(Describe(before.size(), "Light", "Lights"), before, after));
	}
	if (gizmoChanged && !gizmoInstances.empty()) {
		std::vector<InstanceTransformSnapshot> before, after;
		for (auto& st : gizmoInstances) {
			if (st.index < 0 || st.index >= (int)st.group->cpuInstances.size()) continue;
			const auto& inst = st.group->cpuInstances[st.index];
			if (inst.positionAndScale == st.positionAndScale && inst.rotationAndFlags == st.rotationAndFlags) continue;
			before.push_back({ st.group, st.index, glm::vec3(st.positionAndScale), true, st.positionAndScale.w, glm::vec3(st.rotationAndFlags) });
			after.push_back({ st.group, st.index, glm::vec3(inst.positionAndScale), true, inst.positionAndScale.w, glm::vec3(inst.rotationAndFlags) });
		}
		if (!before.empty()) undoManager.PushAction(std::make_unique<TransformInstancesAction>(Describe(before.size(), "Instance", "Instances"), before, after));
	}
	gizmo.End();
	activeDragAxis = 0;
	gizmoObjects.clear();
	gizmoLights.clear();
	gizmoInstances.clear();
}

void SceneManager::CancelGizmoDrag()
{
	if (!gizmo.IsDragging()) return;
	RestoreGizmoStart();
	gizmo.End();
	activeDragAxis = 0;
	gizmoObjects.clear();
	gizmoLights.clear();
	gizmoInstances.clear();
}

void SceneManager::AbortGizmoDrag()
{
	gizmo.End();
	activeDragAxis = 0;
	gizmoObjects.clear();
	gizmoLights.clear();
	gizmoInstances.clear();
}

// =====================================================================
// Mouse/Gizmo Interaction
// =====================================================================

void SceneManager::HandleMousePress(int button, int action, float mouseX, float mouseY, const glm::mat4& projection, const glm::mat4& view, glm::vec3 cameraPos, float viewportWidth, float viewportHeight, bool additive)
{
	if (button != GLFW_MOUSE_BUTTON_LEFT) return;
	if (action == GLFW_PRESS) {
		// A gizmo handle under the mouse wins over anything in the scene (tested in screen space,
		// no picking render needed)
		if (viewportWidth > 0 && viewportHeight > 0 && !isBoxSelecting) {
			SyncGizmo(view, projection, glm::vec2(viewportWidth, viewportHeight));
			if (gizmo.Begin(glm::vec2(mouseX, mouseY))) {
				BeginGizmoDrag();
				activeDragAxis = (int)gizmo.GetActive();
				return;
			}
		}

		// Hard re-sync picking FBO if window size changed (e.g. maximization or High DPI switch)
		if (viewportWidth > 0 && viewportHeight > 0) InitPicking((int)viewportWidth, (int)viewportHeight);
		PickObject(mouseX, mouseY, projection, view, cameraPos, viewportWidth, viewportHeight, additive);
	}
	else if (action == GLFW_RELEASE) {
		if (activeDragAxis != 0) EndGizmoDrag();
	}
}

void SceneManager::HandleMouseMove(float mouseX, float mouseY, const glm::mat4& projection, const glm::mat4& view, float viewportWidth, float viewportHeight, bool snapInvert)
{
	if (activeDragAxis == 0 || !gizmo.IsDragging()) return;
	if (viewportWidth > 0 && viewportHeight > 0) gizmo.SetView(view, projection, glm::vec2(viewportWidth, viewportHeight));
	if (gizmo.Update(glm::vec2(mouseX, mouseY), snapInvert)) ApplyGizmoDrag();
}

// =====================================================================
// Math Utilities
// =====================================================================

glm::vec3 SceneManager::GetMouseRay(float mouseX, float mouseY, const glm::mat4& projection, const glm::mat4& view, float viewportWidth, float viewportHeight)
{
	// Map to NDC using specific viewport dimensions
	float x = (2.0f * mouseX) / viewportWidth - 1.0f;
	float y = 1.0f - (2.0f * mouseY) / viewportHeight;
	
	glm::vec4 rayClip = glm::vec4(x, y, -1.0f, 1.0f);
	glm::vec4 rayEye = glm::inverse(projection) * rayClip;
	rayEye = glm::vec4(rayEye.x, rayEye.y, -1.0f, 0.0f);
	
	glm::vec3 rayWorld = glm::vec3(glm::inverse(view) * rayEye);
	return glm::normalize(rayWorld);
}

bool SceneManager::RayPlaneIntersect(glm::vec3 rayOrigin, glm::vec3 rayDir, glm::vec3 planePoint, glm::vec3 planeNormal, glm::vec3& intersectPoint)
{
	float denom = glm::dot(planeNormal, rayDir);
	if (std::abs(denom) > 1e-6) {
		float t = glm::dot(planePoint - rayOrigin, planeNormal) / denom;
		if (t >= 0) {
			intersectPoint = rayOrigin + rayDir * t;
			return true;
		}
	}
	return false;
}

void SceneManager::GenerateHiZMap(int screenWidth, int screenHeight, GLuint sceneDepthTexture)
{
	// 1. Initialize shaders if needed
	if (!hizComputeShader) {
		hizComputeShader = new Shader();
		hizComputeShader->CreateComputeShader("Assets/Shaders/hiz_downsample.glsl");
	}
	if (!hizCopyShader) {
		hizCopyShader = new Shader();
		hizCopyShader->CreateComputeShader("Assets/Shaders/hiz_copy.glsl");
	}

	if (screenWidth <= 0 || screenHeight <= 0) return;

	// 2. Resize or create the Hi-Z texture
	if (hizTexture == 0 || hizWidth != screenWidth || hizHeight != screenHeight) {
		hizWidth = screenWidth;
		hizHeight = screenHeight;
		hizMipCount = (int)std::floor(std::log2(std::max(screenWidth, screenHeight))) + 1;

		if (hizTexture != 0) glDeleteTextures(1, &hizTexture);

		glGenTextures(1, &hizTexture);
		glBindTexture(GL_TEXTURE_2D, hizTexture);

		// Use nearest filtering for conservative depth logic
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		// Set swizzle so it renders as grayscale in ImGui debug view instead of pure red
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);

		// Allocate immutable storage for the mipmap chain
		glTexStorage2D(GL_TEXTURE_2D, hizMipCount, GL_R32F, screenWidth, screenHeight);
	}

	// 3. Copy Depth Buffer to Mip 0
	hizCopyShader->UseShader();
	glUniform1i(glGetUniformLocation(hizCopyShader->GetShaderID(), "depthTex"), 0);
	
	// Bind scene depth texture to binding 0
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, sceneDepthTexture);
	
	// Bind hizTexture mip 0 as image
	glBindImageTexture(0, hizTexture, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);

	// Dispatch
	int numGroupsX = (screenWidth + 7) / 8;
	int numGroupsY = (screenHeight + 7) / 8;
	glDispatchCompute(numGroupsX, numGroupsY, 1);
	glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);

	// 4. Generate Mipmap Chain
	hizComputeShader->UseShader();
	glUniform1i(glGetUniformLocation(hizComputeShader->GetShaderID(), "inTexture"), 0);
	
	// Bind the full texture for sampling
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, hizTexture);

	int currentWidth = screenWidth;
	int currentHeight = screenHeight;

	for (int i = 1; i < hizMipCount; i++) {
		// Calculate size of this mip level
		int nextWidth = std::max(1, currentWidth / 2);
		int nextHeight = std::max(1, currentHeight / 2);

		// Pass uniforms
		glUniform2f(glGetUniformLocation(hizComputeShader->GetShaderID(), "inputSize"), (float)currentWidth, (float)currentHeight);
		glUniform1i(glGetUniformLocation(hizComputeShader->GetShaderID(), "lod"), i - 1);

		// Bind this mip level as output image
		glBindImageTexture(0, hizTexture, i, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);

		// Dispatch
		numGroupsX = (nextWidth + 7) / 8;
		numGroupsY = (nextHeight + 7) / 8;
		glDispatchCompute(numGroupsX, numGroupsY, 1);
		
		// Barrier to ensure this mip is written before being read by the next iteration
		glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);

		currentWidth = nextWidth;
		currentHeight = nextHeight;
	}

	// Clean up: unbind compute shader so it doesn't leak into subsequent render passes
	glUseProgram(0);
}

// =====================================================================
// GPU-Driven Object Occlusion Culling
// A compute shader tests every object's box against the Hi-Z pyramid of the last frame, from the
// camera that drew it. The results come back a few frames later through mapped buffers; reading
// them never waits for the GPU (glGetBufferSubData did, for the whole frame it had not drawn yet).
// =====================================================================
void SceneManager::CollectObjectCull(const glm::vec3& cameraPos, const glm::vec3& cameraDir)
{
	occludedObjects.clear();
	ObjectCullSlot* newest = nullptr;
	for (ObjectCullSlot& slot : objectCullSlots) {
		if (!slot.frame) continue;
		if (slot.fence) {
			const GLenum state = glClientWaitSync(slot.fence, 0, 0);
			if (state != GL_ALREADY_SIGNALED && state != GL_CONDITION_SATISFIED) continue;
			glDeleteSync(slot.fence);
			slot.fence = nullptr;
		}
		if (!newest || slot.frame > newest->frame) newest = &slot;
	}
	if (!newest || objectCullFrame - newest->frame > 8) return;
	// The view has moved on since: past what the boxes were grown by nothing is known (drawn), and
	// what the screen's edge cut off then may be in sight now
	if (glm::length(cameraPos - newest->cameraPos) > OBJECT_CULL_MARGIN) return;
	const bool turned = glm::dot(cameraDir, newest->cameraDir) < 0.99985f;	// About a degree
	for (size_t i = 0; i < newest->tested.size(); i++) {
		const uint32_t r = newest->results[i];
		if (r == 0 || (r == 2 && !turned)) occludedObjects.insert(newest->tested[i]);
	}
}

void SceneManager::DispatchObjectCull(const glm::mat4& projection, int screenWidth, int screenHeight, const std::vector<GameObject*>& cullList)
{
	objectCullFrame++;
	if (hizTexture == 0 || cullList.empty() || screenWidth <= 0 || screenHeight <= 0) return;
	if (hizWidth != screenWidth || hizHeight != screenHeight) return;	// Just resized: the pyramid is of the old view

	if (!objectCullShader) {
		objectCullShader = new Shader();
		objectCullShader->CreateComputeShader("Assets/Shaders/object_cull.glsl");
		if (!objectCullShader->GetShaderID()) {
			printf("[ObjectCull] Failed to compile object_cull.glsl!\n");
			delete objectCullShader;
			objectCullShader = nullptr;
			return;
		}
	}

	// The oldest slot the GPU is done with; all in flight: no test this frame
	ObjectCullSlot* slot = nullptr;
	for (ObjectCullSlot& s : objectCullSlots) if (!s.fence && (!slot || s.frame < slot->frame)) slot = &s;
	if (!slot) return;

	const size_t objCount = cullList.size();
	if (slot->capacity < objCount) {
		if (slot->buffer) glDeleteBuffers(1, &slot->buffer);
		slot->capacity = objCount + objCount / 2 + 64;
		const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
		glGenBuffers(1, &slot->buffer);
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, slot->buffer);
		glBufferStorage(GL_SHADER_STORAGE_BUFFER, slot->capacity * sizeof(uint32_t), nullptr, flags | GL_CLIENT_STORAGE_BIT);
		slot->results = (const uint32_t*)glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, slot->capacity * sizeof(uint32_t), flags);
		if (!slot->results) { glDeleteBuffers(1, &slot->buffer); slot->buffer = 0; slot->capacity = 0; slot->frame = 0; return; }
	}

	// The objects' boxes, grown by how far the camera may move before the results are used
	struct GPUBounds { glm::vec4 bmin, bmax; };
	static std::vector<GPUBounds> boundsData;
	boundsData.resize(objCount);
	for (size_t i = 0; i < objCount; i++) {
		glm::vec3 bmin, bmax;
		cullList[i]->GetWorldBounds(bmin, bmax);
		boundsData[i] = { glm::vec4(bmin - OBJECT_CULL_MARGIN, 0.0f), glm::vec4(bmax + OBJECT_CULL_MARGIN, 0.0f) };
	}
	if (objectBoundsSSBO == 0) glGenBuffers(1, &objectBoundsSSBO);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, objectBoundsSSBO);
	glBufferData(GL_SHADER_STORAGE_BUFFER, objCount * sizeof(GPUBounds), boundsData.data(), GL_STREAM_DRAW);

	objectCullShader->UseShader();
	GLuint sid = objectCullShader->GetShaderID();
	glUniform1ui(glGetUniformLocation(sid, "objectCount"), (GLuint)objCount);
	glUniformMatrix4fv(glGetUniformLocation(sid, "viewProjTM"), 1, GL_FALSE, glm::value_ptr(prevViewProj));
	glUniform2f(glGetUniformLocation(sid, "viewSize"), (float)screenWidth, (float)screenHeight);
	// Near/far planes from the projection matrix for the linearized depth comparison
	float A = projection[2][2];
	float B = projection[3][2];
	float nearP = B / (A - 1.0f);
	float farP  = (std::abs(A + 1.0f) > 0.0001f) ? (B / (A + 1.0f)) : 20000.0f;
	glUniform1f(glGetUniformLocation(sid, "nearPlane"), nearP);
	glUniform1f(glGetUniformLocation(sid, "farPlane"), farP);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, hizTexture);
	glUniform1i(glGetUniformLocation(sid, "depthTex"), 0);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, objectBoundsSSBO);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, slot->buffer);
	glDispatchCompute((GLuint)(objCount + 63) / 64, 1, 1);
	glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);

	// Unbind so later passes do not write into them
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0);
	glUseProgram(0);

	slot->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	slot->tested = cullList;
	slot->cameraPos = prevCameraPos;
	slot->cameraDir = prevCameraDir;
	slot->frame = objectCullFrame;
}

void SceneManager::GenerateHiZDebug(float nearPlane, float farPlane)
{
	if (hizTexture == 0 || hizWidth <= 0 || hizHeight <= 0) return;

	// Initialize debug shader if needed
	if (!hizDebugShader) {
		hizDebugShader = new Shader();
		hizDebugShader->CreateComputeShader("Assets/Shaders/hiz_debug.glsl");
	}

	// Create/resize debug texture (RGBA8 for ImGui display)
	int debugW = hizWidth / 4;  // Quarter-res for performance
	int debugH = hizHeight / 4;
	if (hizDebugTexture == 0) {
		glGenTextures(1, &hizDebugTexture);
		glBindTexture(GL_TEXTURE_2D, hizDebugTexture);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, debugW, debugH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}

	hizDebugShader->UseShader();
	GLuint sid = hizDebugShader->GetShaderID();

	// Bind Hi-Z texture for sampling
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, hizTexture);
	glUniform1i(glGetUniformLocation(sid, "hizTexture"), 0);

	// Bind debug output image
	glBindImageTexture(0, hizDebugTexture, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);

	// Pass near/far
	glUniform1f(glGetUniformLocation(sid, "nearPlane"), nearPlane);
	glUniform1f(glGetUniformLocation(sid, "farPlane"), farPlane);

	// Dispatch
	int numGroupsX = (debugW + 7) / 8;
	int numGroupsY = (debugH + 7) / 8;
	glDispatchCompute(numGroupsX, numGroupsY, 1);
	glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
}

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <commdlg.h>

#include "Scene/SceneSerializer.h"
#include "Core/Camera.h"
#include "Scene/SceneManager.h"
#include "Scene/GameObject.h"
#include "Scene/BoxCollider.h"
#include "Scene/MeshCollider.h"
#include "Scene/CapsuleCollider.h"
#include "Scene/RigidBody.h"
#include "Scene/Player.h"
#include "Scene/Planet.h"
#include "Scene/LuaScriptComponent.h"
#include "Scene/AudioSource.h"
#include "Lighting/LightObject.h"
#include "Lighting/DirectionalLight.h"
#include "Lighting/PointLight.h"
#include "Lighting/SpotLight.h"
#include "Rendering/Texture.h"
#include "Rendering/Material.h"
#include "Rendering/TextureLayer.h"
#include "Rendering/PrimitiveGenerator.h"
#include "Core/AssetManager.h"
#include "Core/ServiceLocator.h"
#include "Core/ParallelLoad.h"
#include "Rendering/MeshUpload.h"
#include "Rendering/StagingBuffer.h"
#include "Rendering/TextureCache.h"
#include "Rendering/Model.h"
#include "CommonValues.h"

#include "External Libs/nlohmann/json.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <thread>

#pragma comment(lib, "comdlg32.lib")

using json = nlohmann::json;

namespace
{
	// A file is written next to its old version and takes its place when it is complete: a crash or a
	// full disk in the middle of a save leaves the last good one
	bool ReplaceFileWith(const std::string& path, const std::function<bool(const std::string&)>& write)
	{
		const std::string temporary = path + ".tmp";
		if (write(temporary) && MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
		DeleteFileA(temporary.c_str());
		printf("[SceneSerializer] ERROR: Could not write %s\n", path.c_str());
		return false;
	}

	// The files beside a scene are named after its objects; two objects of one name need two files
	std::string SidecarName(std::string name, std::set<std::string>& taken)
	{
		for (char& ch : name) if (strchr(" \\/:<>|*?\"", ch)) ch = '_';
		auto key = [](std::string k) { for (char& ch : k) ch = (char)tolower((unsigned char)ch); return k; };
		std::string unique = name;
		for (int n = 2; !taken.insert(key(unique)).second; n++) unique = name + "_" + std::to_string(n);
		return unique;
	}
}

// =====================================================================
// Win32 Native File Dialogs
// =====================================================================

std::string SceneSerializer::OpenFileDialog(const char* filter, const char* title)
{
	OPENFILENAMEA ofn;
	char szFile[MAX_PATH] = "";
	ZeroMemory(&ofn, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = NULL;
	ofn.lpstrFile = szFile;
	ofn.nMaxFile = sizeof(szFile);
	ofn.lpstrFilter = filter;
	ofn.nFilterIndex = 1;
	ofn.lpstrTitle = title;
	ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

	if (GetOpenFileNameA(&ofn))
	{
		return std::string(szFile);
	}
	return "";
}

std::string SceneSerializer::SaveFileDialog(const char* filter, const char* title)
{
	OPENFILENAMEA ofn;
	char szFile[MAX_PATH] = "";
	ZeroMemory(&ofn, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = NULL;
	ofn.lpstrFile = szFile;
	ofn.nMaxFile = sizeof(szFile);
	ofn.lpstrFilter = filter;
	ofn.nFilterIndex = 1;
	ofn.lpstrTitle = title;
	ofn.lpstrDefExt = "json";
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;

	if (GetSaveFileNameA(&ofn))
	{
		return std::string(szFile);
	}
	return "";
}

// =====================================================================
// Helper: safe texture path extraction
// =====================================================================

static std::string GetTexturePath(Texture* tex)
{
	if (!tex) return "";
	const char* loc = tex->GetFileLocation();
	if (!loc || loc[0] == '\0') return "";
	return std::string(loc);
}

// =====================================================================
// Save Scene
// =====================================================================

bool SceneSerializer::SaveScene(const std::string& filePath, SceneManager& scene, Camera* camera)
{
	bool complete = true;	// Every file beside it written
	std::set<std::string> meshNames, instanceNames;
	json j;
	j["version"] = 1;

	// ========== Serialize Camera ==========
	if (camera)
	{
		json cam;
		cam["position"] = { camera->getCameraPosition().x, camera->getCameraPosition().y, camera->getCameraPosition().z };
		cam["yaw"] = camera->getYaw();
		cam["pitch"] = camera->getPitch();
		cam["front"] = { camera->getCameraDirection().x, camera->getCameraDirection().y, camera->getCameraDirection().z };
		j["camera"] = cam;
	}

	// ========== Serialize Node Graphs (Multi-Tab Pipeline) ==========
	{
		json graphsJson;
		graphsJson["nextId"] = *scene.GetSharedNextId();
		graphsJson["activeTabIndex"] = scene.GetActiveTabIndex();

		json tabsArray = json::array();
		for (const auto& tab : scene.GetGraphTabs()) {
			json tabJson;
			tabJson["name"] = tab.name;
			tabJson["graph"] = tab.graph->Serialize();
			tabsArray.push_back(tabJson);
		}
		graphsJson["tabs"] = tabsArray;
		j["nodeGraphs"] = graphsJson;
	}

	// ========== Serialize Objects (The "Results") ==========
	std::map<GameObject*, int> ptrToSavedIndex;
	int indexCounter = 0;
	for (auto* obj : scene.GetObjects()) {
		ptrToSavedIndex[obj] = indexCounter++;
	}

	json objectsArray = json::array();
	for (auto* obj : scene.GetObjects())
	{
		json objJson;
		objJson["name"] = obj->GetName();
		objJson["primitiveType"] = obj->GetPrimitiveType();
		objJson["modelPath"] = obj->GetModelSourcePath();
		objJson["isVisible"] = obj->GetVisible();

		// Transform
		const Transform& t = obj->GetTransform();
		objJson["transform"]["position"] = { t.GetPosition().x, t.GetPosition().y, t.GetPosition().z };
		objJson["transform"]["rotation"] = { t.GetRotation().x, t.GetRotation().y, t.GetRotation().z };
		objJson["transform"]["scale"] = { t.GetScale().x, t.GetScale().y, t.GetScale().z };

		// Planet Specific
		if (obj->GetPrimitiveType() == "Planet") {
			Planet* planet = dynamic_cast<Planet*>(obj);
			if (planet) {
				objJson["planet"]["subdivisions"] = planet->GetParams().subdivisions;
				objJson["planet"]["seed"] = planet->GetParams().seed;
				objJson["planet"]["radius"] = planet->GetParams().radius;
			}
		}

		// Hierarchy
		objJson["parent"] = obj->GetParent() ? obj->GetParent()->GetName() : "";
		if (obj->GetParent() && ptrToSavedIndex.count(obj->GetParent())) {
			objJson["parentIndex"] = ptrToSavedIndex[obj->GetParent()];
		} else {
			objJson["parentIndex"] = -1;
		}
		objJson["inheritScale"] = obj->GetInheritScale();

		// Textures
		objJson["texturePath"] = GetTexturePath(obj->GetTexture());
		objJson["normalMapPath"] = GetTexturePath(obj->GetNormalMap());

		// Material
		if (obj->GetMaterial())
		{
			Material* mat = obj->GetMaterial();
			if (mat->GetShader()) {
				objJson["material"]["shader_vert"] = mat->GetShader()->GetVertexPath();
				objJson["material"]["shader_frag"] = mat->GetShader()->GetFragmentPath();
				if (mat->GetShader()->HasTessellation()) {
					objJson["material"]["shader_tcs"] = mat->GetShader()->GetTCSPath();
					objJson["material"]["shader_tes"] = mat->GetShader()->GetTESPath();
				}
			}

			// Save all dynamic properties
			for (auto const& [name, val] : mat->GetFloats()) objJson["material"][name] = val;
			for (auto const& [name, val] : mat->GetInts())   objJson["material"][name] = val;
			for (auto const& [name, val] : mat->GetVec2s())  objJson["material"][name] = { val.x, val.y };
			for (auto const& [name, val] : mat->GetVec3s())  objJson["material"][name] = { val.x, val.y, val.z };
			for (auto const& [name, val] : mat->GetVec4s())  objJson["material"][name] = { val.x, val.y, val.z, val.w };
			for (auto const& [name, path] : mat->GetTexturePaths()) objJson["material"][name] = path;
		}

		// SAVE CUSTOM MESH CACHE (.mesh binary sidecar)
		// We save custom vertex data to a separate binary file to avoid JSON bloat.
		// This acts as a 'visual cache' so the scene loads instantly with correct meshes,
		// even before the procedural graph finishes its re-execution.
		if (obj->HasCustomMesh())
		{
			std::filesystem::path scenePath(filePath);
			std::string sceneStem = scenePath.stem().string();
			std::string meshFileName = sceneStem + "_" + SidecarName(obj->GetName(), meshNames) + ".mesh";
			std::string meshFilePath = (scenePath.parent_path() / meshFileName).string();

			if (ReplaceFileWith(meshFilePath, [&](const std::string& path) { return obj->GetCPUMeshData().SaveToBinary(path); })) {
				objJson["customMeshPath"] = meshFileName;
			}
			else complete = false;
		}

		// Texture Layers
		if (!obj->GetTextureLayers().empty())
		{
			json layersArray = json::array();
			for (const auto& layer : obj->GetTextureLayers())
			{
				json layerJson;
				layerJson["texturePath"] = layer.texturePath;
				layerJson["normalMapPath"] = layer.normalMapPath;
				layerJson["blendMode"] = (int)layer.blendMode;
				layerJson["opacity"] = layer.opacity;
				layerJson["tiling"] = layer.tiling;
				layerJson["heightMin"] = layer.heightMin;
				layerJson["heightMax"] = layer.heightMax;
				layerJson["slopeMin"] = layer.slopeMin;
				layerJson["slopeMax"] = layer.slopeMax;
				layerJson["invert"] = layer.invert;
				layerJson["displacementMapPath"] = layer.displacementMapPath;
				layerJson["displacementScale"] = layer.displacementScale;
				layerJson["breakRepetition"] = layer.breakRepetition;
				layersArray.push_back(layerJson);
			}
			objJson["textureLayers"] = layersArray;
		}

		// GPU Tessellation
		if (obj->GetUseTessellation()) {
			objJson["tessellation"]["enabled"] = true;
			objJson["tessellation"]["level"] = obj->GetTessLevel();
			objJson["tessellation"]["distance"] = obj->GetTessDistance();
			objJson["tessellation"]["displacementScale"] = obj->GetTessDisplacementScale();
			objJson["tessellation"]["displacementBias"] = obj->GetTessDisplacementBias();
		}

		// Components
		const auto& components = obj->GetComponents();
		if (!components.empty()) {
			json compsArray = json::array();
			for (const auto& comp : components) {
				json cJson;
				cJson["type"] = comp->GetName();
				if (comp->GetName() == "BoxCollider") {
					BoxCollider* bc = dynamic_cast<BoxCollider*>(comp.get());
					if (bc) {
						cJson["size"] = { bc->size.x, bc->size.y, bc->size.z };
						cJson["offset"] = { bc->offset.x, bc->offset.y, bc->offset.z };
						cJson["isTrigger"] = bc->isTrigger;
					}
				} else if (comp->GetName() == "CapsuleCollider") {
					CapsuleCollider* cc = dynamic_cast<CapsuleCollider*>(comp.get());
					if (cc) {
						cJson["height"] = cc->height;
						cJson["radius"] = cc->radius;
						cJson["offset"] = { cc->offset.x, cc->offset.y, cc->offset.z };
						cJson["isTrigger"] = cc->isTrigger;
					}
				} else if (comp->GetName() == "Player") {
					Player* p = dynamic_cast<Player*>(comp.get());
					if (p) {
						cJson["moveSpeed"] = p->GetMoveSpeed();
						cJson["turnSpeed"] = p->GetTurnSpeed();
						cJson["eyeHeight"] = p->GetEyeHeight();
						cJson["radius"] = p->GetRadius();
						cJson["jumpForce"] = p->GetJumpForce();
						cJson["gravity"] = p->GetGravity();
						cJson["stepHeight"] = p->GetStepHeight();
						cJson["maxSlopeAngle"] = p->GetMaxSlopeAngle();
						cJson["steepClimbHeight"] = p->GetSteepClimbHeight();
						cJson["sprintMultiplier"] = p->GetSprintMultiplier();
						cJson["crouchMultiplier"] = p->GetCrouchMultiplier();
						cJson["crouchHeight"] = p->GetCrouchHeight();
						cJson["accelerationTime"] = p->GetAccelerationTime();
						cJson["brakingTime"] = p->GetBrakingTime();
						cJson["airControl"] = p->GetAirControl();
						cJson["cameraSmoothing"] = p->GetCameraSmoothing();
						cJson["headBob"] = p->GetHeadBob();
					}
				} else if (comp->GetName() == "RigidBody") {
					RigidBody* rb = dynamic_cast<RigidBody*>(comp.get());
					if (rb) {
						cJson["bodyType"] = static_cast<int>(rb->GetType());
						cJson["mass"] = rb->GetMass();
						cJson["friction"] = rb->GetFriction();
						cJson["restitution"] = rb->GetRestitution();
						cJson["lockRotation"] = rb->GetLockRotation();
					}
				} else if (comp->GetName() == "LuaScriptComponent") {
					LuaScriptComponent* sc = dynamic_cast<LuaScriptComponent*>(comp.get());
					if (sc) {
						cJson["filepath"] = sc->GetFilepath();
					}
				} else if (comp->GetName() == "AudioSource") {
					AudioSource* as = dynamic_cast<AudioSource*>(comp.get());
					if (as) {
						cJson["clipPath"] = as->GetClipPath();
						cJson["volume"] = as->GetVolume();
						cJson["pitch"] = as->GetPitch();
						cJson["minDistance"] = as->GetMinDistance();
						cJson["maxDistance"] = as->GetMaxDistance();
						cJson["spatial"] = as->IsSpatial();
						cJson["loop"] = as->IsLooping();
						cJson["playOnStart"] = as->GetPlayOnStart();
					}
				}
				compsArray.push_back(cJson);
			}
			objJson["components"] = compsArray;
		}


		objectsArray.push_back(objJson);
	}
	j["objects"] = objectsArray;

	// ========== Serialize Lights ==========
	json lightsArray = json::array();
	for (auto* light : scene.GetLights())
	{
		json lightJson;
		lightJson["name"] = light->GetName();

		std::string typeStr;
		switch (light->GetLightType())
		{
		case LightType::Directional: typeStr = "Directional"; break;
		case LightType::Point:       typeStr = "Point"; break;
		case LightType::Spot:        typeStr = "Spot"; break;
		}
		lightJson["type"] = typeStr;

		// Color
		glm::vec3* color = light->GetColorPtr();
		if (color) lightJson["color"] = { color->x, color->y, color->z };

		// Intensities
		float* ambient = light->GetAmbientIntensityPtr();
		if (ambient) lightJson["ambientIntensity"] = *ambient;

		float* diffuse = light->GetDiffuseIntensityPtr();
		if (diffuse) lightJson["diffuseIntensity"] = *diffuse;

		// Position (Point/Spot only)
		glm::vec3* pos = light->GetPositionPtr();
		if (pos) lightJson["position"] = { pos->x, pos->y, pos->z };

		// Direction (Directional/Spot only)
		glm::vec3* dir = light->GetDirectionPtr();
		if (dir) lightJson["direction"] = { dir->x, dir->y, dir->z };

		// Attenuation (Point/Spot only)
		float* constant = light->GetConstantPtr();
		float* linear = light->GetLinearPtr();
		float* exponent = light->GetExponentPtr();
		if (constant) lightJson["constant"] = *constant;
		if (linear) lightJson["linear"] = *linear;
		if (exponent) lightJson["exponent"] = *exponent;
		if (light->GetSpotEdgePtr()) lightJson["edge"] = *light->GetSpotEdgePtr();

		lightsArray.push_back(lightJson);
	}
	j["lights"] = lightsArray;

	// ========== Serialize Instanced Groups ==========
	json instancedGroupsArray = json::array();
	for (auto* group : scene.GetInstancedGroups())
	{
		json groupJson;
		groupJson["name"] = group->GetName();
		groupJson["sourceObjectName"] = group->GetSourceObjectName();

		// Save the cpuInstances to a binary file
		std::filesystem::path scenePath(filePath);
		std::string sceneStem = scenePath.stem().string();
		std::string instFileName = sceneStem + "_" + SidecarName(group->GetName(), instanceNames) + ".inst";
		std::string instFilePath = (scenePath.parent_path() / instFileName).string();

		// Write binary instance data
		if (ReplaceFileWith(instFilePath, [&](const std::string& path) {
			std::ofstream instFile(path, std::ios::binary);
			uint32_t count = (uint32_t)group->cpuInstances.size();
			instFile.write((const char*)&count, sizeof(uint32_t));
			if (count > 0) instFile.write((const char*)group->cpuInstances.data(), count * sizeof(InstancedGroup::PackedInstance));
			instFile.close();
			return instFile.good();
		})) groupJson["instanceDataPath"] = instFileName;
		else complete = false;

		instancedGroupsArray.push_back(groupJson);
	}
	j["instancedGroups"] = instancedGroupsArray;

	// ========== Write to File ==========
	std::string text;
	try { text = j.dump(4); }
	catch (const std::exception& e) {	// A name that is not UTF-8
		printf("[SceneSerializer] ERROR: Could not write the scene: %s\n", e.what());
		return false;
	}
	// The version before this one stays beside it
	if (complete) CopyFileA(filePath.c_str(), (filePath + ".bak").c_str(), FALSE);
	if (!complete || !ReplaceFileWith(filePath, [&](const std::string& path) {
		std::ofstream file(path);
		file << text;
		file.close();
		return file.good();
	})) return false;

	printf("[SceneSerializer] Scene saved to: %s\n", filePath.c_str());
	return true;
}

// =====================================================================
// Load Scene
// =====================================================================

namespace
{
	double Seconds()
	{
		return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	// Everything a scene file reads from the disk, loaded before its objects are built: textures and
	// baked meshes on all cores, uploaded by the main thread as they come, and models meanwhile
	class SceneAssets
	{
	public:
		struct BakedMesh
		{
			std::shared_ptr<MeshData> data;
			glm::vec3 min = glm::vec3(0.0f), max = glm::vec3(0.0f);
			MeshUpload upload;
			Mesh* mesh = nullptr;
		};

		void Load(const json& scene, const std::filesystem::path& folder, const SceneProgressCallback& progress)
		{
			const double start = Seconds();
			static const json none = json::array();
			const json& objects = scene.contains("objects") ? scene["objects"] : none;
			meshes.resize(objects.size());
			Collect(objects, folder);
			CollectInstances(scene, folder);
			Shader::CheckSharedSources();	// Shaders edited since the last scene are compiled again

			// The files are read and decoded straight into memory the GPU copies from
			const std::shared_ptr<StagingBuffer> shared = StagingBuffer::Acquire();
			StagingBuffer& staging = *shared;
			AssetManager* models = ServiceLocator::GetAssetManager();
			for (const std::string& path : NeededModels(scene)) models->GetModel(path);

			const size_t firstInstances = requests.size() + meshFiles.size();
			const size_t total = firstInstances + instanceFiles.size();
			double nextUpdate = 0.0;
			auto report = [&](size_t done) {
				models->Update();	// Uploads of the models, staging memory used again
				// Drawing the window waits for the monitor: a few times a second is enough
				if (!progress || Seconds() < nextUpdate) return;
				const int left = models->GetActiveTasksCount();
				const size_t files = total + modelCount;
				const float part = files ? (float)(done + modelCount - (std::min)((size_t)left, modelCount)) / (float)files : 1.0f;
				progress(15.0f + part * 25.0f, part * 100.0f, "Loading Assets (" + std::to_string(total - done + left) + " left)...");
				nextUpdate = Seconds() + 0.1;
			};

			ParallelLoad::Work work;
			work.load = [&](size_t i) -> size_t {
				if (i < requests.size()) return requests[i].Load(&staging);
				if (i >= firstInstances) { ReadInstances(instanceFiles[i - firstInstances]); return 0; }
				const auto& [object, file] = meshFiles[i - requests.size()];
				BakedMesh& baked = meshes[object];
				auto data = std::make_shared<MeshData>();
				if (!data->LoadFromBinary(file)) return 0;
				data->GetBounds(baked.min, baked.max);
				const size_t waiting = baked.upload.Stage(*data, staging);
				baked.data = std::move(data);
				return waiting;
			};
			work.finish = [&](size_t i) {
				if (i < requests.size()) { loaded[{ requests[i].path, requests[i].kind }] = requests[i].Finish(); return; }
				if (i >= firstInstances) return;
				BakedMesh& baked = meshes[meshFiles[i - requests.size()].first];
				if (baked.data) baked.mesh = baked.upload.Finish(*baked.data, baked.min, baked.max);
			};
			work.meanwhile = report;
			ParallelLoad::Run(total, work);

			while (models->GetActiveTasksCount() > 0) {
				report(total);
				AssetManager::WaitForLoaders();
			}
			printf("[SceneSerializer] Assets: %zu textures, %zu meshes, %zu instance files and %zu models in %.2f s\n",
				requests.size(), meshFiles.size(), instanceFiles.size(), modelCount, Seconds() - start);
		}

		// The mesh baked for object i, if it has one
		BakedMesh& MeshOf(size_t i) { return meshes[i]; }

		// The instances saved for a group, read ahead. False: no such file, or damaged
		bool TakeInstances(const std::string& path, std::vector<InstancedGroup::PackedInstance>& instances)
		{
			for (InstanceFile& file : instanceFiles)
			{
				if (file.path != path || !file.ok) continue;
				// (two groups may share a file)
				if (--file.users > 0) instances = file.instances;
				else instances = std::move(file.instances);
				return true;
			}
			return false;
		}

		// The scene's texture of a path. A path is one texture for the whole scene: whichever way it
		// is asked for first (colour or displacement map) is how the others get it
		Texture* GetTexture(const std::string& path, TextureCache::Kind kind = TextureCache::Kind::Colour)
		{
			auto used = textures.find(path);
			if (used != textures.end()) return used->second;
			auto it = loaded.find({ path, kind });
			Texture* texture = it != loaded.end() ? it->second : TextureCache::Get(path, kind);
			if (texture) textures[path] = texture;
			return texture;
		}

	private:
		void Want(const std::string& path, TextureCache::Kind kind = TextureCache::Kind::Colour)
		{
			if (path.empty() || !wanted.insert({ path, kind }).second) return;
			TextureCache::Request request;
			request.path = path;
			request.kind = kind;
			requests.push_back(request);
		}

		void Collect(const json& objects, const std::filesystem::path& folder)
		{
			for (size_t i = 0; i < objects.size(); i++)
			{
				const json& object = objects[i];
				Want(object.value("texturePath", ""));
				Want(object.value("normalMapPath", ""));
				if (object.contains("material"))
					for (auto it = object["material"].begin(); it != object["material"].end(); ++it)
						if (it.value().is_string() && it.key().find("shader") == std::string::npos) Want(it.value().get<std::string>());
				if (object.contains("textureLayers"))
					for (const json& layer : object["textureLayers"]) {
						Want(layer.value("texturePath", ""));
						Want(layer.value("normalMapPath", ""));
						Want(layer.value("displacementMapPath", ""), TextureCache::Kind::Grayscale);
					}
				if (object.contains("customMeshPath"))
					meshFiles.push_back({ i, (folder / object["customMeshPath"].get<std::string>()).string() });
			}
		}

		struct InstanceFile
		{
			std::string path;
			std::vector<InstancedGroup::PackedInstance> instances;
			int users = 1;
			bool ok = false;
		};

		void CollectInstances(const json& scene, const std::filesystem::path& folder)
		{
			if (!scene.contains("instancedGroups")) return;
			for (const json& group : scene["instancedGroups"])
			{
				const std::string name = group.value("instanceDataPath", "");
				if (name.empty()) continue;
				const std::string path = (folder / name).string();
				auto same = std::find_if(instanceFiles.begin(), instanceFiles.end(), [&](const InstanceFile& f) { return f.path == path; });
				if (same != instanceFiles.end()) { same->users++; continue; }
				InstanceFile file;
				file.path = path;
				instanceFiles.push_back(std::move(file));
			}
		}

		static void ReadInstances(InstanceFile& file)
		{
			std::ifstream in(file.path, std::ios::binary | std::ios::ate);
			if (!in) return;
			const uint64_t size = (uint64_t)in.tellg();
			in.seekg(0);
			uint32_t count = 0;
			if (!in.read((char*)&count, sizeof(count))) return;
			if (size < sizeof(count) + (uint64_t)count * sizeof(InstancedGroup::PackedInstance)) return;	// Cut short
			file.instances.resize(count);
			in.read((char*)file.instances.data(), (std::streamsize)count * sizeof(InstancedGroup::PackedInstance));
			file.ok = (bool)in;
		}

		// The models something in the scene uses. An imported model of many meshes is not one of them
		// when all its parts were baked into the scene: its object only remembers where it came from.
		// (Whoever needs it after all, like a node, still gets it: AssetManager::GetLoadedModel.)
		std::set<std::string> NeededModels(const json& scene)
		{
			static const json none = json::array();
			const json& objects = scene.contains("objects") ? scene["objects"] : none;
			auto stringOf = [](const json& object, const char* key) { return object.value(key, ""); };

			std::vector<int> children(objects.size(), 0), unbaked(objects.size(), 0);
			std::map<std::string, size_t> byName;
			for (size_t i = objects.size(); i-- > 0;) byName[stringOf(objects[i], "name")] = i;
			for (const json& object : objects)
			{
				int parent = object.value("parentIndex", -1);
				if (parent < 0) {
					std::string name = stringOf(object, "parent");
					if (name.empty()) name = stringOf(object, "parentName");
					auto it = name.empty() ? byName.end() : byName.find(name);
					if (it == byName.end()) continue;
					parent = (int)it->second;
				}
				if (parent >= (int)objects.size()) continue;
				children[parent]++;
				if (!object.contains("customMeshPath")) unbaked[parent]++;
			}

			std::set<std::string> instanced;
			if (scene.contains("instancedGroups"))
				for (const json& group : scene["instancedGroups"]) instanced.insert(stringOf(group, "sourceObjectName"));
			const std::string graphs = (scene.contains("nodeGraphs") ? scene["nodeGraphs"].dump() : std::string())
				+ (scene.contains("nodeGraph") ? scene["nodeGraph"].dump() : std::string());

			std::set<std::string> needed;
			for (size_t i = 0; i < objects.size(); i++)
			{
				const std::string path = stringOf(objects[i], "modelPath"), name = stringOf(objects[i], "name");
				if (path.empty()) continue;
				const bool onlyParts = Model::PeekMeshCount(path) > 1 && children[i] > 0 && unbaked[i] == 0
					&& !instanced.count(name) && !instanced.count(name.substr(0, name.find(" (")))
					&& graphs.find(json(name).dump()) == std::string::npos;
				if (onlyParts) printf("[SceneSerializer] Not loading '%s': its parts are in the scene\n", path.c_str());
				else needed.insert(path);
			}
			modelCount = needed.size();
			return needed;
		}

		std::vector<TextureCache::Request> requests;
		std::set<std::pair<std::string, TextureCache::Kind>> wanted;
		std::map<std::pair<std::string, TextureCache::Kind>, Texture*> loaded;	// nullptr: cannot be read
		std::map<std::string, Texture*> textures;	// Handed out so far
		std::vector<std::pair<size_t, std::string>> meshFiles;	// Object, file
		std::vector<BakedMesh> meshes;	// Per object
		std::vector<InstanceFile> instanceFiles;
		size_t modelCount = 0;
	};
}

bool SceneSerializer::LoadScene(const std::string& filePath, SceneManager& scene,
	DirectionalLight& mainLight,
	PointLight* pointLights, unsigned int& pointLightCount,
	SpotLight* spotLights, unsigned int& spotLightCount,
	Texture* defaultTexture, Material* defaultMaterial,
	Camera* camera,
	SceneProgressCallback progressCallback)
{
	const double loadStart = Seconds();
	if (progressCallback) progressCallback(5.0f, 0.0f, "Opening Scene File...");

	std::ifstream file(filePath);
	if (!file.is_open())
	{
		printf("[SceneSerializer] ERROR: Could not open file for reading: %s\n", filePath.c_str());
		return false;
	}

	if (progressCallback) progressCallback(10.0f, 0.0f, "Parsing JSON Data...");

	json j;
	try
	{
		file >> j;
	}
	catch (const std::exception& e)
	{
		printf("[SceneSerializer] ERROR: Failed to parse JSON: %s\n", e.what());
		return false;
	}
	file.close();

	// ========== Load Camera ==========
	if (camera && j.contains("camera"))
	{
		auto& cam = j["camera"];
		if (cam.contains("position"))
		{
			auto& p = cam["position"];
			camera->setCameraPosition(glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>()));
		}
		if (cam.contains("yaw")) camera->setYaw(cam["yaw"].get<float>());
		if (cam.contains("pitch")) camera->setPitch(cam["pitch"].get<float>());
		
		// Re-calculate front vector if possible (assuming Camera has a method or handles it via yaw/pitch)
		camera->update(); 
	}

	if (progressCallback) progressCallback(15.0f, 0.0f, "Clearing Current Scene...");

	// ========== Clear existing scene ==========
	scene.Clear();
	pointLightCount = 0;
	spotLightCount = 0;

	// ========== Load the assets, all at once ==========
	const std::filesystem::path sceneFolder = std::filesystem::path(filePath).parent_path();
	SceneAssets assets;
	assets.Load(j, sceneFolder, progressCallback);

	// ========== Load Objects ==========
	if (j.contains("objects"))
	{
		int objCount = (int)j["objects"].size();
		std::vector<GameObject*> loadedObjects(objCount, nullptr);

		// Pass 1: the objects themselves. On this thread: a planet compiles its shader, which a
		// worker would ask this thread to do while this thread waits for the worker
		for (int k = 0; k < objCount; k++)
		{
			auto& objJson = j["objects"][k];
			std::string name = objJson.value("name", "Object");
			if (objJson.value("primitiveType", "") == "Planet") loadedObjects[k] = new Planet(name);
			else loadedObjects[k] = new GameObject(name);
		}

		if (progressCallback) progressCallback(55.0f, 0.0f, "Finalizing Objects...");

		// Pass 1.5: Set properties (non-parallel for safety)
		int objIndex = 0;
		std::map<std::string, Material*> localMaterialCache;

		for (int k = 0; k < objCount; k++)
		{
			auto& objJson = j["objects"][k];
			objIndex++;
			std::string name = objJson.value("name", "Object");
			GameObject* obj = loadedObjects[k];
			if (!obj) continue;

			std::string primType = objJson.value("primitiveType", "");
			std::string modelPath = objJson.value("modelPath", "");
			obj->SetVisible(objJson.value("isVisible", true));

			// Recreate mesh based on primitiveType
			if (primType == "Plane")       obj->SetMesh(PrimitiveGenerator::CreatePlane());
			else if (primType == "Cube")   obj->SetMesh(PrimitiveGenerator::CreateCube());
			else if (primType == "Sphere") obj->SetMesh(PrimitiveGenerator::CreateSphere());

			obj->SetPrimitiveType(primType);

			// Planet initialization
			if (primType == "Planet") {
				Planet* planet = dynamic_cast<Planet*>(obj);
				if (planet && objJson.contains("planet")) {
					auto& pJson = objJson["planet"];
					PlanetParams p = planet->GetParams();
					p.subdivisions = pJson.value("subdivisions", 6);
					p.seed = pJson.value("seed", 12345);
					p.radius = pJson.value("radius", 100.0f);
					planet->SetParams(p);
					if (assets.MeshOf(k).data) planet->SetupAppearance(); // Its mesh is in the scene, set below
					else planet->Generate(); // Rebuild with loaded subdivisions/radius
				}
			}

			if (!modelPath.empty())
			{
				// Only a model of a single mesh is the object's own; one of many is its children's
				if (Model::PeekMeshCount(modelPath) <= 1) {
					Model* model = ServiceLocator::GetAssetManager()->GetLoadedModel(modelPath);
					if (model && model->GetMeshCount() == 1) {
						obj->SetModel(model);
					}
				}
				obj->SetModelSourcePath(modelPath);
			}

			// Load custom binary baked mesh
			if (objJson.contains("customMeshPath"))
			{
				SceneAssets::BakedMesh& baked = assets.MeshOf(k);
				if (baked.data) {
					obj->SetMesh(baked.mesh);
					obj->SetCPUMeshData(baked.data, baked.min, baked.max);
				}
				else printf("[SceneSerializer] WARNING: '%s' has no geometry: %s is missing or damaged (it belongs beside the scene file)\n",
					obj->GetName().c_str(), objJson["customMeshPath"].dump().c_str());
			}

			// Transform
			if (objJson.contains("transform"))
			{
				auto& t = objJson["transform"];
				if (t.contains("position")) {
					auto& p = t["position"];
					obj->GetTransform().SetPosition(glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>()));
				}
				if (t.contains("rotation")) {
					auto& r = t["rotation"];
					obj->GetTransform().SetRotation(glm::vec3(r[0].get<float>(), r[1].get<float>(), r[2].get<float>()));
				}
				if (t.contains("scale")) {
					auto& s = t["scale"];
					obj->GetTransform().SetScale(glm::vec3(s[0].get<float>(), s[1].get<float>(), s[2].get<float>()));
				}
			}

			// Texture
			std::string texPath = objJson.value("texturePath", "");
			if (!texPath.empty())
			{
				if (Texture* tex = assets.GetTexture(texPath)) obj->SetTexture(tex);
			}

			// Normal Map
			std::string normPath = objJson.value("normalMapPath", "");
			if (!normPath.empty())
			{
				if (Texture* norm = assets.GetTexture(normPath)) obj->SetNormalMap(norm);
			}

			// Material Loading (Shared Cache)
			if (objJson.contains("material"))
			{
				auto& matJson = objJson["material"];
				// Simple caching: If it's a modular mesh or has a common material key, reuse it
				std::string matKey = matJson.dump(); // Use full JSON as key for perfect matching
				
				if (localMaterialCache.count(matKey)) {
					obj->SetMaterial(localMaterialCache[matKey]);
				} else {
					Material* mat = new Material();
					mat->SetShader(scene.GetMainShader()); // Default

					if (matJson.contains("shader_vert") && matJson.contains("shader_frag")) {
						std::string vPath = matJson["shader_vert"].get<std::string>();
						std::string fPath = matJson["shader_frag"].get<std::string>();
						if (!vPath.empty() && !fPath.empty()) {
							// One program for all the materials with these files
							std::string tcsPath, tesPath;
							if (matJson.contains("shader_tcs") && matJson.contains("shader_tes")) {
								tcsPath = matJson["shader_tcs"].get<std::string>();
								tesPath = matJson["shader_tes"].get<std::string>();
							}
							mat->SetShader(Shader::GetShared(vPath, fPath, tcsPath, tesPath));
						}
					}

					for (auto it = matJson.begin(); it != matJson.end(); ++it) {
						std::string key = it.key();
						if (key.find("shader") != std::string::npos) continue;

						if (it.value().is_number()) {
							float val = it.value().get<float>();
							
							// Smart type-matching: check the shader's expected type
							if (mat->GetShader()) {
								auto const& props = mat->GetShader()->GetUniformProperties();
								if (props.count(key)) {
									if (props.at(key).type == Shader::UniformType::Int) {
										mat->SetInt(key, (int)val);
										continue;
									}
								}
							}
							mat->SetFloat(key, val);
						}
						else if (it.value().is_string()) {
							std::string path = it.value().get<std::string>();
							if (Texture* t = assets.GetTexture(path)) mat->SetTexture(key, t);
						}
						else if (it.value().is_array()) {
							if (it.value().size() == 2) mat->SetVec2(key, glm::vec2(it.value()[0], it.value()[1]));
							else if (it.value().size() == 3) mat->SetVec3(key, glm::vec3(it.value()[0], it.value()[1], it.value()[2]));
							else if (it.value().size() == 4) mat->SetVec4(key, glm::vec4(it.value()[0], it.value()[1], it.value()[2], it.value()[3]));
						}
					}
					obj->SetMaterial(mat);
					localMaterialCache[matKey] = mat;
				}
			}

			// Texture Layers
			if (objJson.contains("textureLayers"))
			{
				for (const auto& layerJson : objJson["textureLayers"])
				{
					TextureLayer layer;
					std::string tp = layerJson.value("texturePath", "");
					std::string np = layerJson.value("normalMapPath", "");
					std::string dp = layerJson.value("displacementMapPath", "");

					if (!tp.empty()) layer.texture = assets.GetTexture(tp);
					if (!np.empty()) layer.normalMap = assets.GetTexture(np);
					if (!dp.empty()) layer.displacementMap = assets.GetTexture(dp, TextureCache::Kind::Grayscale);

					layer.texturePath = tp;
					layer.normalMapPath = np;
					layer.displacementMapPath = dp;
					layer.blendMode = (LayerBlendMode)layerJson.value("blendMode", 0);
					layer.opacity = layerJson.value("opacity", 1.0f);
					layer.tiling = layerJson.value("tiling", 1.0f);
					layer.heightMin = layerJson.value("heightMin", 0.0f);
					layer.heightMax = layerJson.value("heightMax", 100.0f);
					layer.slopeMin = layerJson.value("slopeMin", 0.0f);
					layer.slopeMax = layerJson.value("slopeMax", 0.5f);
					layer.invert = layerJson.value("invert", false);
					layer.displacementScale = layerJson.value("displacementScale", 0.05f);
					// Older scenes: on for blended ground, off for an object with a single layer (it may be bricks)
					layer.breakRepetition = layerJson.value("breakRepetition", objJson["textureLayers"].size() > 1);
					obj->AddTextureLayer(layer);
				}
			}

			// GPU Tessellation
			if (objJson.contains("tessellation")) {
				auto& tessJson = objJson["tessellation"];
				obj->SetUseTessellation(tessJson.value("enabled", false));
				obj->SetTessLevel(tessJson.value("level", 8.0f));
				obj->SetTessDistance(tessJson.value("distance", 50.0f));
				obj->SetTessDisplacementScale(tessJson.value("displacementScale", 1.0f));
				obj->SetTessDisplacementBias(tessJson.value("displacementBias", -0.5f));
			}

			// Components
			if (objJson.contains("components")) {
				if (objJson["components"].is_array()) {
					for (const auto& cJson : objJson["components"]) {
						std::string type = cJson.value("type", "");
						if (type == "BoxCollider") {
							BoxCollider* bc = obj->AddComponent<BoxCollider>();
							if (cJson.contains("size")) {
								auto& s = cJson["size"];
								bc->size = glm::vec3(s[0].get<float>(), s[1].get<float>(), s[2].get<float>());
							}
							if (cJson.contains("offset")) {
								auto& o = cJson["offset"];
								bc->offset = glm::vec3(o[0].get<float>(), o[1].get<float>(), o[2].get<float>());
							}
							bc->isTrigger = cJson.value("isTrigger", false);
						} else if (type == "CapsuleCollider") {
							CapsuleCollider* cc = obj->AddComponent<CapsuleCollider>();
							cc->height = cJson.value("height", 1.7f);
							cc->radius = cJson.value("radius", 0.5f);
							if (cJson.contains("offset")) {
								auto& o = cJson["offset"];
								cc->offset = glm::vec3(o[0].get<float>(), o[1].get<float>(), o[2].get<float>());
							}
							cc->isTrigger = cJson.value("isTrigger", false);
						} else if (type == "MeshCollider") {
							obj->AddComponent<MeshCollider>();
						} else if (type == "Player") {
							Player* p = obj->AddComponent<Player>();
							p->SetMoveSpeed(cJson.value("moveSpeed", 5.0f));
							p->SetTurnSpeed(cJson.value("turnSpeed", 0.15f));
							p->SetEyeHeight(cJson.value("eyeHeight", 1.7f));
							p->SetRadius(cJson.value("radius", 0.3f));
							p->SetJumpForce(cJson.value("jumpForce", 6.0f));
							p->SetGravity(cJson.value("gravity", 15.0f));
							p->SetStepHeight(cJson.value("stepHeight", 0.4f));
							p->SetMaxSlopeAngle(cJson.value("maxSlopeAngle", 50.0f));
							p->SetSteepClimbHeight(cJson.value("steepClimbHeight", 1.5f));
							p->SetSprintMultiplier(cJson.value("sprintMultiplier", 2.5f));
							p->SetCrouchMultiplier(cJson.value("crouchMultiplier", 0.5f));
							p->SetCrouchHeight(cJson.value("crouchHeight", 0.6f));
							p->SetAccelerationTime(cJson.value("accelerationTime", 0.1f));
							p->SetBrakingTime(cJson.value("brakingTime", 0.08f));
							p->SetAirControl(cJson.value("airControl", 0.35f));
							p->SetCameraSmoothing(cJson.value("cameraSmoothing", 1.0f));
							p->SetHeadBob(cJson.value("headBob", 0.3f));
						} else if (type == "AudioSource") {
							AudioSource* as = obj->AddComponent<AudioSource>(cJson.value("clipPath", ""));
							as->SetVolume(cJson.value("volume", 1.0f));
							as->SetPitch(cJson.value("pitch", 1.0f));
							as->SetMinDistance(cJson.value("minDistance", 1.0f));
							as->SetMaxDistance(cJson.value("maxDistance", 50.0f));
							as->SetSpatial(cJson.value("spatial", true));
							as->SetLooping(cJson.value("loop", false));
							as->SetPlayOnStart(cJson.value("playOnStart", true));
						} else if (type == "RigidBody") {
							RigidBody* rb = obj->AddComponent<RigidBody>();
							rb->SetType(static_cast<RigidBody::BodyType>(cJson.value("bodyType", static_cast<int>(RigidBody::BodyType::Dynamic))));
							rb->SetMass(cJson.value("mass", 1.0f));
							rb->SetFriction(cJson.value("friction", 0.2f));
							rb->SetRestitution(cJson.value("restitution", 0.0f));
							rb->SetLockRotation(cJson.value("lockRotation", false));
						} else if (type == "LuaScript" || type == "LuaScriptComponent") {
							std::string fp = cJson.value("filepath", "");
							if (fp.empty() && cJson.contains("path")) {
								fp = cJson.value("path", "");
							}
							obj->AddComponent<LuaScriptComponent>(fp);
						} else if (cJson.contains("LuaScript")) {
							const auto& scriptJson = cJson["LuaScript"];
							std::string fp = "";
							if (scriptJson.is_string()) {
								fp = scriptJson.get<std::string>();
							} else if (scriptJson.is_object()) {
								fp = scriptJson.value("filepath", "");
								if (fp.empty() && scriptJson.contains("path")) {
									fp = scriptJson.value("path", "");
								}
							}
							obj->AddComponent<LuaScriptComponent>(fp);
						}
					}
				} else if (objJson["components"].is_object()) {
					const auto& comps = objJson["components"];
					if (comps.contains("LuaScript") || comps.contains("LuaScriptComponent")) {
						const auto& scriptJson = comps.contains("LuaScript") ? comps["LuaScript"] : comps["LuaScriptComponent"];
						std::string fp = "";
						if (scriptJson.is_string()) {
							fp = scriptJson.get<std::string>();
						} else if (scriptJson.is_object()) {
							fp = scriptJson.value("filepath", "");
							if (fp.empty() && scriptJson.contains("path")) {
								fp = scriptJson.value("path", "");
							}
						}
						obj->AddComponent<LuaScriptComponent>(fp);
					}
				}
			}

			// Culling Settings
			// Legacy culling settings ignored

			scene.AddObject(obj);
		}

		// Second pass: resolve parent-child relationships and re-link modular meshes
		auto& objects = scene.GetObjects();
		// Pass 2: Hierarchy and Mesh Re-linking (O(1) lookup)
		std::map<Model*, std::map<std::string, size_t>> modelMeshIndexCache;
		for (int i = 0; i < (int)objects.size(); i++)
		{
			auto& objJson = j["objects"][i];
			int parentIndex = objJson.value("parentIndex", -1);
			std::string parentName = objJson.value("parent", "");
			if (parentName.empty()) parentName = objJson.value("parentName", ""); // Handle both naming conventions

			GameObject* parent = nullptr;
			if (parentIndex >= 0 && parentIndex < objCount) {
				parent = loadedObjects[parentIndex];
			} else if (!parentName.empty()) {
				// Fallback to name search for backward compatibility with old saves
				for (auto* o : loadedObjects) {
					if (o && o->GetName() == parentName) { parent = o; break; }
				}
			}

			if (parent && parent != loadedObjects[i])
			{
				parent->AddChild(loadedObjects[i]);

				// MODULAR RE-LINKING: If this is a child of a modular model, re-attach its specific mesh
				std::string sourcePath = parent->GetModelSourcePath();
				if (!sourcePath.empty() && !loadedObjects[i]->GetMesh() && !loadedObjects[i]->GetModel())
				{
					Model* parentModel = ServiceLocator::GetAssetManager()->GetLoadedModel(sourcePath);
					if (parentModel) 
					{
						// Optimize mesh lookup by indexing the model once
						if (modelMeshIndexCache.find(parentModel) == modelMeshIndexCache.end()) {
							auto& indexMap = modelMeshIndexCache[parentModel];
							for (size_t m = 0; m < parentModel->GetMeshCount(); m++) {
								indexMap[parentModel->GetMeshNames()[m]] = m;
							}
						}

						std::string targetName = loadedObjects[i]->GetName();
						size_t suffixPos = targetName.find(" (");
						if (suffixPos != std::string::npos) targetName = targetName.substr(0, suffixPos);

						auto& indexMap = modelMeshIndexCache[parentModel];
						size_t meshIdx = size_t(-1);

						if (indexMap.count(targetName)) {
							meshIdx = indexMap[targetName];
						} else {
							// Fallback to "Mesh_X" check
							if (targetName.find("Mesh_") == 0) {
								try { meshIdx = std::stoull(targetName.substr(5)); } catch (...) {}
							}
						}

						if (meshIdx < parentModel->GetMeshCount()) {
							loadedObjects[i]->SetMesh(parentModel->GetMesh(meshIdx));
							
							// Inherit textures/layers if missing
							if (loadedObjects[i]->GetTextureLayers().empty()) {
								unsigned int matIdx = parentModel->GetMaterialIndex((unsigned int)meshIdx);
								Texture* diffuse = parentModel->GetTexture(matIdx);
								Texture* normal = parentModel->GetNormalMap(matIdx);
								if (diffuse || normal) {
									TextureLayer layer;
									layer.texture = diffuse;
									layer.normalMap = normal;
									layer.texturePath = diffuse ? diffuse->GetFileLocation() : "";
									layer.normalMapPath = normal ? normal->GetFileLocation() : "";
									loadedObjects[i]->AddTextureLayer(layer);
								}
							}
						}
					}
				}
			}
		}
	}

	if (progressCallback) progressCallback(35.0f, 0.0f, "Loading Scene Lights...");

	// ========== Load Lights ==========
	if (j.contains("lights"))
	{
		pointLightCount = 0;
		spotLightCount = 0;

		for (auto& lightJson : j["lights"])
		{
			std::string name = lightJson.value("name", "Light");
			std::string type = lightJson.value("type", "Point");

			glm::vec3 color(1.0f);
			if (lightJson.contains("color"))
			{
				auto& c = lightJson["color"];
				color = glm::vec3(c[0].get<float>(), c[1].get<float>(), c[2].get<float>());
			}
			float ambient = lightJson.value("ambientIntensity", 0.1f);
			float diffuse = lightJson.value("diffuseIntensity", 0.8f);

			if (type == "Directional")
			{
				glm::vec3 dir(0.0f, -1.0f, 0.0f);
				if (lightJson.contains("direction"))
				{
					auto& d = lightJson["direction"];
					dir = glm::vec3(d[0].get<float>(), d[1].get<float>(), d[2].get<float>());
				}

				// Modify the existing directional light in Application
				*mainLight.GetColourPtr() = color;
				*mainLight.GetAmbientIntensityPtr() = ambient;
				*mainLight.GetDiffuseIntensityPtr() = diffuse;
				mainLight.SetDirection(dir);

				// Recreate the wrapper
				LightObject* lightObj = new LightObject(name, &mainLight);
				scene.AddLight(lightObj);
			}
			else if (type == "Point")
			{
				if (pointLightCount < MAX_POINT_LIGHTS)
				{
					glm::vec3 pos(0.0f, 5.0f, 0.0f);
					if (lightJson.contains("position"))
					{
						auto& p = lightJson["position"];
						pos = glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>());
					}

					float con = lightJson.value("constant", 1.0f);
					float lin = lightJson.value("linear", 0.02f);
					float exp = lightJson.value("exponent", 0.01f);

					pointLights[pointLightCount] = PointLight(
						1024, 1024, 0.01f, 100.0f,
						color.r, color.g, color.b,
						ambient, diffuse,
						pos.x, pos.y, pos.z,
						con, lin, exp
					);

					LightObject* lightObj = new LightObject(name, &pointLights[pointLightCount]);
					scene.AddLight(lightObj);
					pointLightCount++;
				}
			}
			else if (type == "Spot")
			{
				if (spotLightCount < MAX_SPOT_LIGHTS)
				{
					glm::vec3 pos(0.0f, 5.0f, 0.0f);
					if (lightJson.contains("position"))
					{
						auto& p = lightJson["position"];
						pos = glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>());
					}

					glm::vec3 dir(0.0f, -1.0f, 0.0f);
					if (lightJson.contains("direction"))
					{
						auto& d = lightJson["direction"];
						dir = glm::vec3(d[0].get<float>(), d[1].get<float>(), d[2].get<float>());
					}

					float con = lightJson.value("constant", 1.0f);
					float lin = lightJson.value("linear", 0.02f);
					float exp = lightJson.value("exponent", 0.01f);

					spotLights[spotLightCount] = SpotLight(
						1024, 1024, 0.01f, 100.0f,
						color.r, color.g, color.b,
						ambient, diffuse,
						pos.x, pos.y, pos.z,
						dir.x, dir.y, dir.z,
						con, lin, exp,
						lightJson.value("edge", 20.0f)
					);

					LightObject* lightObj = new LightObject(name, &spotLights[spotLightCount]);
					scene.AddLight(lightObj);
					spotLightCount++;
				}
			}
		}
	}

	if (progressCallback) progressCallback(38.0f, 0.0f, "Loading Instanced Groups...");

	// ========== Load Instanced Groups ==========
	if (j.contains("instancedGroups"))
	{
		for (auto& groupJson : j["instancedGroups"])
		{
			std::string name = groupJson.value("name", "InstancedGroup");
			std::string sourceObjName = groupJson.value("sourceObjectName", "");

			std::string instFileName = groupJson.value("instanceDataPath", "");
			if (instFileName.empty()) continue;

			std::string instFilePath = (std::filesystem::path(filePath).parent_path() / instFileName).string();
			std::vector<InstancedGroup::PackedInstance> instances;
			if (!assets.TakeInstances(instFilePath, instances))
			{
				printf("[SceneSerializer] Warning: Could not read instance data file %s\n", instFilePath.c_str());
				continue;
			}

			// Reconstruct setup by finding the source object
			GameObject* sourceObj = scene.FindObject(sourceObjName);
			if (!sourceObj && !sourceObjName.empty()) {
				// Fallback to searching by prefix if sourceObjName is a sub-mesh name
				for (auto* obj : scene.GetObjects()) {
					std::string objName = obj->GetName();
					size_t suffixPos = objName.find(" (");
					if (suffixPos != std::string::npos) objName = objName.substr(0, suffixPos);
					
					if (objName == sourceObjName) {
						sourceObj = obj;
						break;
					}
				}
			}

			if (sourceObj && sourceObj->GetMesh())
			{
				Mesh* mesh = sourceObj->GetMesh();
				Material* mat = sourceObj->GetMaterial() ? sourceObj->GetMaterial() : defaultMaterial;
				Texture* tex = sourceObj->GetTexture() ? sourceObj->GetTexture() : defaultTexture;
				Texture* norm = sourceObj->GetNormalMap();
				auto layers = sourceObj->GetTextureLayers();
				
				InstancedGroup* group = new InstancedGroup(name);
				group->SetSourceObjectName(sourceObjName);
				group->Prepare(mesh, std::move(instances), mat, tex, norm, layers); // Uploaded at the end
				scene.AddInstancedGroup(group);
			}
			else if (sourceObj && (sourceObj->GetModel() || !sourceObj->GetModelSourcePath().empty()))
			{
				// Multi-mesh models are not attached to their object (only single-mesh ones are),
				// so take the model from its source path, like the Scatter node does
				Model* model = sourceObj->GetModel() ? sourceObj->GetModel()
					: ServiceLocator::GetAssetManager()->GetLoadedModel(sourceObj->GetModelSourcePath());
				std::vector<std::string> meshNames;
				if (model) meshNames = model->GetMeshNames();
				auto findMesh = [&](const std::string& meshName) -> int {
					for (size_t i = 0; i < meshNames.size(); i++) if (meshNames[i] == meshName) return (int)i;
					return -1;
				};

				// Scatter names sub-mesh groups "<scatter group>_<source>_<mesh name>"
				int mIdx = -1;
				std::string baseName;
				size_t srcPos = name.find("_" + sourceObjName + "_");
				if (srcPos != std::string::npos) {
					baseName = name.substr(srcPos + sourceObjName.length() + 2);
					if (!baseName.empty()) mIdx = findMesh(baseName);
				}
				// Older scenes: sub-mesh index as a "_N" suffix
				if (mIdx < 0) {
					mIdx = 0;
					size_t lastUnderscore = name.find_last_of('_');
					if (lastUnderscore != std::string::npos && lastUnderscore < name.length() - 1) {
						try { mIdx = std::stoi(name.substr(lastUnderscore + 1)); }
						catch (...) { mIdx = 0; }
					}
					baseName.clear();
				}

				if (model && mIdx >= 0 && mIdx < (int)model->GetMeshCount()) {
					Mesh* mesh = model->GetMesh(mIdx);
					unsigned int matIdx = model->GetMaterialIndex(mIdx);
					Material* mat = sourceObj->GetMaterial() ? sourceObj->GetMaterial() : defaultMaterial;
					Texture* tex = sourceObj->GetTexture() ? sourceObj->GetTexture() : model->GetTexture(matIdx);
					if (!tex) tex = defaultTexture;
					Texture* norm = sourceObj->GetNormalMap() ? sourceObj->GetNormalMap() : model->GetNormalMap(matIdx);
					auto layers = sourceObj->GetTextureLayers();

					InstancedGroup* group = new InstancedGroup(name);
					group->SetSourceObjectName(sourceObjName);
					group->Prepare(mesh, std::move(instances), mat, tex, norm, layers); // Uploaded at the end
					// LOD meshes of this part ("<mesh name>_LOD1", "_LOD2")
					if (!baseName.empty()) {
						for (int lod = 1; lod <= 2; lod++) {
							int lodIdx = findMesh(baseName + "_LOD" + std::to_string(lod));
							if (lodIdx >= 0) group->SetLODMesh(lod, model->GetMesh(lodIdx));
						}
					}
					scene.AddInstancedGroup(group);
				}
				else {
					printf("[SceneSerializer] Warning: Could not reconstruct InstancedGroup '%s', no mesh %d in '%s'\n", name.c_str(), mIdx, sourceObjName.c_str());
				}
			}
			else
			{
				printf("[SceneSerializer] Warning: Could not reconstruct InstancedGroup '%s', missing source object '%s'\n", name.c_str(), sourceObjName.c_str());
			}
		}
	}

	// ========== Load Node Graphs (Multi-Tab Pipeline) ==========
	bool hasGraphs = false;

	if (j.contains("nodeGraphs"))
	{
		// New multi-tab format
		if (progressCallback) progressCallback(40.0f, 0.0f, "Restoring Node Graphs...");

		const auto& graphsJson = j["nodeGraphs"];
		int nextId = graphsJson.value("nextId", 1);
		*scene.GetSharedNextId() = nextId;

		scene.GetGraphTabs().clear();
		int loadedActiveTab = graphsJson.value("activeTabIndex", 0);

		if (graphsJson.contains("tabs"))
		{
			for (const auto& tabJson : graphsJson["tabs"])
			{
				std::string tabName = tabJson.value("name", "Unnamed");
				scene.AddGraphTab(tabName);
				auto& tab = scene.GetGraphTabs().back();
				if (tabJson.contains("graph"))
					tab.graph->Deserialize(tabJson["graph"], scene);
			}
		}

		scene.EnsureDefaultTab();
		scene.SetActiveTabIndex(loadedActiveTab);
		hasGraphs = true;
	}
	else if (j.contains("nodeGraph"))
	{
		// Legacy single-graph format — import into default tab
		if (progressCallback) progressCallback(40.0f, 0.0f, "Restoring Node Graph (Legacy)...");

		scene.GetGraphTabs().clear();
		scene.AddGraphTab("Main");
		scene.SetActiveTabIndex(0);
		scene.GetNodeGraph().Deserialize(j["nodeGraph"], scene);
		hasGraphs = true;
		printf("[SceneSerializer] Legacy single-graph imported into 'Main' tab.\n");
	}

	if (hasGraphs)
	{
		if (progressCallback) progressCallback(45.0f, 0.0f, "Waiting for Assets...");

		// Wait for all assets to finish loading before auto-execution.
		// Otherwise, models used by the scatter nodes will be empty, and instances will not spawn.
		ServiceLocator::GetAssetManager()->WaitForAll();

		if (progressCallback) progressCallback(50.0f, 0.0f, "Executing Generation Pipeline...");

		// AUTO-EXECUTE: Recreate the millions of objects across all tabs
		scene.ExecutePipeline(defaultTexture, defaultMaterial, progressCallback);
		printf("[SceneSerializer] Node Graphs restored and auto-executed (%d tabs).\n", (int)scene.GetGraphTabs().size());
	}

	// The groups nodes made again above were replaced; the rest go to the GPU now
	for (InstancedGroup* group : scene.GetInstancedGroups()) group->Upload();

	printf("[SceneSerializer] Scene loaded from: %s (%d objects, %d lights) in %.2f s\n",
		filePath.c_str(), (int)scene.GetObjects().size(), (int)scene.GetLights().size(), Seconds() - loadStart);

	return true;
}

// =====================================================================
// In-Memory Snapshots (for Undo/Redo)
// =====================================================================

std::string SceneSerializer::SnapshotObject(GameObject* obj)
{
	json j;
	if (!obj) return j.dump();

	j["name"] = obj->GetName();

	// Component assignments
	j["has_model"] = (obj->GetModel() != nullptr);
	if (obj->GetModel()) j["model_path"] = obj->GetModel()->GetPath();
	
	j["has_texture"] = (obj->GetTexture() != nullptr);
	if (obj->GetTexture()) j["texture_path"] = obj->GetTexture()->GetFileLocation();
	
	j["has_normal"] = (obj->GetNormalMap() != nullptr);
	if (obj->GetNormalMap()) j["normal_path"] = obj->GetNormalMap()->GetFileLocation();
	
	Material* mat = obj->GetMaterial();
	j["has_material"] = (mat != nullptr);
	if (mat) {
		if (!mat->GetPath().empty()) {
			j["material_path"] = mat->GetPath();
		} else if (mat->GetShader()) {
			j["material_shader_v"] = mat->GetShader()->GetVertexPath();
			j["material_shader_f"] = mat->GetShader()->GetFragmentPath();
		}
	}

	// Transform
	const Transform& t = obj->GetTransform();
	j["pos"] = { t.GetPosition().x, t.GetPosition().y, t.GetPosition().z };
	j["rot"] = { t.GetRotation().x, t.GetRotation().y, t.GetRotation().z };
	j["scl"] = { t.GetScale().x, t.GetScale().y, t.GetScale().z };

	// Tessellation
	j["tess_enabled"] = obj->GetUseTessellation();
	j["tess_level"] = obj->GetTessLevel();
	j["tess_dist"] = obj->GetTessDistance();
	j["tess_disp_scale"] = obj->GetTessDisplacementScale();
	j["tess_disp_bias"] = obj->GetTessDisplacementBias();

	// Material (value properties only — no textures/shaders)
	mat = obj->GetMaterial();
	if (mat) {
		json mj;
		for (auto const& [name, val] : mat->GetFloats()) mj["f"][name] = val;
		for (auto const& [name, val] : mat->GetInts())   mj["i"][name] = val;
		for (auto const& [name, val] : mat->GetVec2s())  mj["v2"][name] = { val.x, val.y };
		for (auto const& [name, val] : mat->GetVec3s())  mj["v3"][name] = { val.x, val.y, val.z };
		for (auto const& [name, val] : mat->GetVec4s())  mj["v4"][name] = { val.x, val.y, val.z, val.w };
		j["mat"] = mj;
	}

	// Texture layer value properties (no texture pointers)
	if (!obj->GetTextureLayers().empty()) {
		json layers = json::array();
		for (const auto& layer : obj->GetTextureLayers()) {
			json lj;
			lj["blend"] = (int)layer.blendMode;
			lj["opacity"] = layer.opacity;
			lj["tiling"] = layer.tiling;
			lj["hMin"] = layer.heightMin;
			lj["hMax"] = layer.heightMax;
			lj["sMin"] = layer.slopeMin;
			lj["sMax"] = layer.slopeMax;
			lj["invert"] = layer.invert;
			lj["dispScale"] = layer.displacementScale;
			lj["breakRep"] = layer.breakRepetition;
			lj["tex"] = layer.texturePath;
			lj["norm"] = layer.normalMapPath;
			lj["disp"] = layer.displacementMapPath;
			layers.push_back(lj);
		}
		j["layers"] = layers;
	}

	// Planet params
	Planet* planet = dynamic_cast<Planet*>(obj);
	if (planet) {
		PlanetParams p = planet->GetParams();
		j["planet_sub"] = p.subdivisions;
		j["planet_seed"] = (int)p.seed;
		j["planet_radius"] = p.radius;
	}

	// Components
	if (auto* script = obj->GetComponent<LuaScriptComponent>()) {
		j["components"]["LuaScript"] = {
			{ "filepath", script->GetFilepath() }
		};
	}
	if (auto* audio = obj->GetComponent<AudioSource>()) {
		j["components"]["AudioSource"] = {
			{ "clipPath", audio->GetClipPath() },
			{ "volume", audio->GetVolume() },
			{ "pitch", audio->GetPitch() },
			{ "minDistance", audio->GetMinDistance() },
			{ "maxDistance", audio->GetMaxDistance() },
			{ "spatial", audio->IsSpatial() },
			{ "loop", audio->IsLooping() },
			{ "playOnStart", audio->GetPlayOnStart() }
		};
	}

	return j.dump();
}

void SceneSerializer::RestoreObject(GameObject* obj, const std::string& jsonStr, SceneManager* scene)
{
	if (!obj || jsonStr.empty()) return;
	json j = json::parse(jsonStr);

	// Name
	if (j.contains("name")) obj->SetName(j["name"].get<std::string>());

	// Model assignment
	if (j.contains("has_model") && !j["has_model"].get<bool>()) {
		obj->SetModel(nullptr);
	} else if (j.contains("model_path")) {
		std::string path = j["model_path"].get<std::string>();
		if (!path.empty() && (!obj->GetModel() || obj->GetModel()->GetPath() != path)) {
			obj->SetModel(ServiceLocator::GetAssetManager()->GetModel(path));
		}
	}

	// Texture assignments
	if (j.contains("has_texture") && !j["has_texture"].get<bool>()) {
		obj->SetTexture(nullptr);
	} else if (j.contains("texture_path")) {
		std::string path = j["texture_path"].get<std::string>();
		if (!path.empty() && (!obj->GetTexture() || std::string(obj->GetTexture()->GetFileLocation()) != path)) {
			Texture* tex = new Texture(path.c_str());
			if (tex->LoadTextureA()) obj->SetTexture(tex); else delete tex;
		}
	}

	if (j.contains("has_normal") && !j["has_normal"].get<bool>()) {
		obj->SetNormalMap(nullptr);
	} else if (j.contains("normal_path")) {
		std::string path = j["normal_path"].get<std::string>();
		if (!path.empty() && (!obj->GetNormalMap() || std::string(obj->GetNormalMap()->GetFileLocation()) != path)) {
			Texture* tex = new Texture(path.c_str());
			if (tex->LoadTextureA()) obj->SetNormalMap(tex); else delete tex;
		}
	}

	// Material assignment
	if (j.contains("has_material") && !j["has_material"].get<bool>()) {
		obj->SetMaterial(nullptr);
	} else {
		if (j.contains("material_path")) {
			std::string path = j["material_path"].get<std::string>();
			if (!path.empty() && (!obj->GetMaterial() || obj->GetMaterial()->GetPath() != path)) {
				obj->SetMaterial(Material::LoadFromFile(path));
			}
		} else if (j.contains("material_shader_v") && j.contains("material_shader_f")) {
			std::string v = j["material_shader_v"];
			std::string f = j["material_shader_f"];
			Material* currentMat = obj->GetMaterial();
			
			// Only replace the material if the shader paths are actually different
			if (!currentMat || !currentMat->GetShader() || 
				currentMat->GetShader()->GetVertexPath() != v || 
				currentMat->GetShader()->GetFragmentPath() != f) 
			{
				Material* newMat = new Material();
				newMat->SetShader(Shader::GetShared(v, f));
				obj->SetMaterial(newMat);
			}
		}
	}

	// Transform
	if (j.contains("pos")) {
		auto& p = j["pos"];
		obj->GetTransform().SetPosition(glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>()));
	}
	if (j.contains("rot")) {
		auto& r = j["rot"];
		obj->GetTransform().SetRotation(glm::vec3(r[0].get<float>(), r[1].get<float>(), r[2].get<float>()));
	}
	if (j.contains("scl")) {
		auto& s = j["scl"];
		obj->GetTransform().SetScale(glm::vec3(s[0].get<float>(), s[1].get<float>(), s[2].get<float>()));
	}
	obj->SetDirty();

	// Tessellation
	if (j.contains("tess_enabled")) obj->SetUseTessellation(j["tess_enabled"].get<bool>());
	if (j.contains("tess_level")) obj->SetTessLevel(j["tess_level"].get<float>());
	if (j.contains("tess_dist")) obj->SetTessDistance(j["tess_dist"].get<float>());
	if (j.contains("tess_disp_scale")) obj->SetTessDisplacementScale(j["tess_disp_scale"].get<float>());
	if (j.contains("tess_disp_bias")) obj->SetTessDisplacementBias(j["tess_disp_bias"].get<float>());

	// Material values
	Material* mat = obj->GetMaterial();
	if (mat && j.contains("mat")) {
		auto& mj = j["mat"];
		if (mj.contains("f")) for (auto it = mj["f"].begin(); it != mj["f"].end(); ++it) mat->SetFloat(it.key(), it.value().get<float>());
		if (mj.contains("i")) for (auto it = mj["i"].begin(); it != mj["i"].end(); ++it) mat->SetInt(it.key(), it.value().get<int>());
		if (mj.contains("v2")) for (auto it = mj["v2"].begin(); it != mj["v2"].end(); ++it) mat->SetVec2(it.key(), glm::vec2(it.value()[0], it.value()[1]));
		if (mj.contains("v3")) for (auto it = mj["v3"].begin(); it != mj["v3"].end(); ++it) mat->SetVec3(it.key(), glm::vec3(it.value()[0], it.value()[1], it.value()[2]));
		if (mj.contains("v4")) for (auto it = mj["v4"].begin(); it != mj["v4"].end(); ++it) mat->SetVec4(it.key(), glm::vec4(it.value()[0], it.value()[1], it.value()[2], it.value()[3]));
	}

	// Texture layer values
	if (j.contains("layers")) {
		auto& layers = obj->GetTextureLayers();
		auto& jLayers = j["layers"];
		layers.resize(jLayers.size());
		for (int i = 0; i < (int)jLayers.size(); i++) {
			auto& lj = jLayers[i];
			if (lj.contains("blend")) layers[i].blendMode = (LayerBlendMode)lj["blend"].get<int>();
			if (lj.contains("opacity")) layers[i].opacity = lj["opacity"].get<float>();
			if (lj.contains("tiling")) layers[i].tiling = lj["tiling"].get<float>();
			if (lj.contains("hMin")) layers[i].heightMin = lj["hMin"].get<float>();
			if (lj.contains("hMax")) layers[i].heightMax = lj["hMax"].get<float>();
			if (lj.contains("sMin")) layers[i].slopeMin = lj["sMin"].get<float>();
			if (lj.contains("sMax")) layers[i].slopeMax = lj["sMax"].get<float>();
			if (lj.contains("invert")) layers[i].invert = lj["invert"].get<bool>();
			if (lj.contains("dispScale")) layers[i].displacementScale = lj["dispScale"].get<float>();
			if (lj.contains("breakRep")) layers[i].breakRepetition = lj["breakRep"].get<bool>();
			
			if (lj.contains("tex")) {
				std::string tPath = lj["tex"].get<std::string>();
				if (!tPath.empty() && layers[i].texturePath != tPath) {
					Texture* tex = new Texture(tPath.c_str());
					if (tex->LoadTextureA()) { layers[i].texture = tex; layers[i].texturePath = tPath; } else delete tex;
				}
			}
			if (lj.contains("norm")) {
				std::string nPath = lj["norm"].get<std::string>();
				if (!nPath.empty() && layers[i].normalMapPath != nPath) {
					Texture* tex = new Texture(nPath.c_str());
					if (tex->LoadTextureA()) { layers[i].normalMap = tex; layers[i].normalMapPath = nPath; } else delete tex;
				}
				else if (nPath.empty()) { layers[i].normalMap = nullptr; layers[i].normalMapPath = ""; }
			}
			if (lj.contains("disp")) {
				std::string dPath = lj["disp"].get<std::string>();
				if (!dPath.empty() && layers[i].displacementMapPath != dPath) {
					Texture* tex = new Texture(dPath.c_str());
					if (tex->LoadTextureGrayscale()) { layers[i].displacementMap = tex; layers[i].displacementMapPath = dPath; } else delete tex;
				}
				else if (dPath.empty()) { layers[i].displacementMap = nullptr; layers[i].displacementMapPath = ""; }
			}
		}
	}

	// Planet
	Planet* planet = dynamic_cast<Planet*>(obj);
	if (planet && j.contains("planet_sub")) {
		PlanetParams p = planet->GetParams();
		p.subdivisions = j["planet_sub"].get<int>();
		p.seed = (unsigned int)j["planet_seed"].get<int>();
		p.radius = j["planet_radius"].get<float>();
		planet->SetParams(p);
		planet->Generate();
		planet->UpdateUniforms();
	}

	// Components
	if (j.contains("components") && j["components"].is_object()) {
		const auto& comps = j["components"];
		if (comps.contains("LuaScript") || comps.contains("LuaScriptComponent")) {
			const auto& scriptJson = comps.contains("LuaScript") ? comps["LuaScript"] : comps["LuaScriptComponent"];
			std::string fp = "";
			if (scriptJson.is_string()) {
				fp = scriptJson.get<std::string>();
			} else if (scriptJson.is_object()) {
				fp = scriptJson.value("filepath", "");
				if (fp.empty() && scriptJson.contains("path")) {
					fp = scriptJson.value("path", "");
				}
			}
			auto* script = obj->GetComponent<LuaScriptComponent>();
			if (!script) {
				obj->AddComponent<LuaScriptComponent>(fp);
			} else {
				script->SetFilepath(fp);
			}
		}
		if (comps.contains("AudioSource") && comps["AudioSource"].is_object()) {
			const auto& aj = comps["AudioSource"];
			auto* audio = obj->GetComponent<AudioSource>();
			if (!audio) audio = obj->AddComponent<AudioSource>(aj.value("clipPath", ""));
			else audio->SetClipPath(aj.value("clipPath", ""));
			audio->SetVolume(aj.value("volume", 1.0f));
			audio->SetPitch(aj.value("pitch", 1.0f));
			audio->SetMinDistance(aj.value("minDistance", 1.0f));
			audio->SetMaxDistance(aj.value("maxDistance", 50.0f));
			audio->SetSpatial(aj.value("spatial", true));
			audio->SetLooping(aj.value("loop", false));
			audio->SetPlayOnStart(aj.value("playOnStart", true));
		}
	}
}

std::string SceneSerializer::SnapshotLight(LightObject* light)
{
	json j;
	if (!light) return j.dump();

	j["name"] = light->GetName();
	j["type"] = (int)light->GetLightType();

	if (light->GetColorPtr()) {
		glm::vec3& c = *light->GetColorPtr();
		j["color"] = { c.x, c.y, c.z };
	}
	if (light->GetAmbientIntensityPtr()) j["ambient"] = *light->GetAmbientIntensityPtr();
	if (light->GetDiffuseIntensityPtr()) j["diffuse"] = *light->GetDiffuseIntensityPtr();
	if (light->GetPositionPtr()) {
		glm::vec3& p = *light->GetPositionPtr();
		j["pos"] = { p.x, p.y, p.z };
	}
	if (light->GetDirectionPtr()) {
		glm::vec3& d = *light->GetDirectionPtr();
		j["dir"] = { d.x, d.y, d.z };
	}
	if (light->GetPitchPtr()) j["pitch"] = *light->GetPitchPtr();
	if (light->GetYawPtr()) j["yaw"] = *light->GetYawPtr();
	if (light->GetConstantPtr()) j["constant"] = *light->GetConstantPtr();
	if (light->GetLinearPtr()) j["linear"] = *light->GetLinearPtr();
	if (light->GetExponentPtr()) j["exponent"] = *light->GetExponentPtr();
	if (light->GetSpotEdgePtr()) j["edge"] = *light->GetSpotEdgePtr();
	if (light->GetSpotEdgePtr()) j["spotEdge"] = *light->GetSpotEdgePtr();

	return j.dump();
}

void SceneSerializer::RestoreLight(LightObject* light, const std::string& jsonStr)
{
	if (!light || jsonStr.empty()) return;
	json j = json::parse(jsonStr);

	if (j.contains("name")) light->SetName(j["name"].get<std::string>());

	if (j.contains("color") && light->GetColorPtr()) {
		auto& c = j["color"];
		*light->GetColorPtr() = glm::vec3(c[0].get<float>(), c[1].get<float>(), c[2].get<float>());
	}
	if (j.contains("ambient") && light->GetAmbientIntensityPtr()) *light->GetAmbientIntensityPtr() = j["ambient"].get<float>();
	if (j.contains("diffuse") && light->GetDiffuseIntensityPtr()) *light->GetDiffuseIntensityPtr() = j["diffuse"].get<float>();
	if (j.contains("pos") && light->GetPositionPtr()) {
		auto& p = j["pos"];
		*light->GetPositionPtr() = glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>());
	}
	if (j.contains("dir") && light->GetDirectionPtr()) {
		auto& d = j["dir"];
		*light->GetDirectionPtr() = glm::vec3(d[0].get<float>(), d[1].get<float>(), d[2].get<float>());
	}
	if (j.contains("pitch") && light->GetPitchPtr()) *light->GetPitchPtr() = j["pitch"].get<float>();
	if (j.contains("yaw") && light->GetYawPtr()) *light->GetYawPtr() = j["yaw"].get<float>();
	if (j.contains("constant") && light->GetConstantPtr()) *light->GetConstantPtr() = j["constant"].get<float>();
	if (j.contains("linear") && light->GetLinearPtr()) *light->GetLinearPtr() = j["linear"].get<float>();
	if (j.contains("exponent") && light->GetExponentPtr()) *light->GetExponentPtr() = j["exponent"].get<float>();
	if (j.contains("edge") && light->GetSpotEdgePtr()) *light->GetSpotEdgePtr() = j["edge"].get<float>();
	if (j.contains("spotEdge") && light->GetSpotEdgePtr()) *light->GetSpotEdgePtr() = j["spotEdge"].get<float>();

	// For directional lights, update direction vector from restored pitch/yaw
	if (light->GetLightType() == LightType::Directional && light->GetDirectionalLight()) {
		light->GetDirectionalLight()->UpdateDirectionFromEuler();
	}
}


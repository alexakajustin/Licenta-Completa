#include "Scene/GameObject.h"
#include "Scene/GameObjectRegistry.h"
#include "Core/ServiceLocator.h"
#include "Scene/SceneManager.h"
#include <algorithm>
#include "Rendering/LODPolicy.h"
#include "Scene/BoxCollider.h"
#include "Scene/CapsuleCollider.h"
#include "Scene/MeshCollider.h"
#include "Scene/RigidBody.h"
#include "Scene/Player.h"
#include "Scene/AudioSource.h"
#include "Scene/LuaScriptComponent.h"
#include "CommonValues.h"
#include "Application.h"
#include <glm/gtx/norm.hpp>
#include "GraphicsSettings.h"

GameObject::GameObject()
	: name("GameObject"), id(0), model(nullptr), mesh(nullptr), texture(nullptr), normalMap(nullptr), material(nullptr)
{
	for (int i = 0; i < 3; i++) lodMeshes[i] = nullptr;
	id = GameObjectRegistry::Register(this);
}

GameObject::GameObject(const std::string& name)
	: name(name), id(0), model(nullptr), mesh(nullptr), texture(nullptr), normalMap(nullptr), material(nullptr)
{
	for (int i = 0; i < 3; i++) lodMeshes[i] = nullptr;
	id = GameObjectRegistry::Register(this);
}

GameObject* GameObject::Clone(const std::string& newName)
{
	GameObject* clone = new GameObject(newName);

	// Copy local transform
	clone->transform = this->transform;
	clone->inheritScale = this->inheritScale;

	// Copy mesh components
	clone->model = this->model;
	if (this->mesh) {
		clone->SetMesh(this->mesh);
	}
	clone->texture = this->texture;
	clone->normalMap = this->normalMap;
	clone->material = this->material;
	clone->textureLayers = this->textureLayers;
	clone->primitiveType = this->primitiveType;
	clone->modelSourcePath = this->modelSourcePath;

	// Copy tessellation settings
	clone->useTessellation = this->useTessellation;
	clone->tessLevel = this->tessLevel;
	clone->tessDistance = this->tessDistance;
	clone->tessDisplacementScale = this->tessDisplacementScale;
	clone->tessDisplacementBias = this->tessDisplacementBias;

	if (this->hasCustomMesh && this->cpuMeshData) {
		clone->SetCPUMeshData(this->cpuMeshData); // Shared ref
	}

	// Copy components list (colliders first, then rigidbodies/players)
	for (const auto& comp : this->components) {
		if (auto* box = dynamic_cast<BoxCollider*>(comp.get())) {
			auto* newBox = clone->AddComponent<BoxCollider>();
			newBox->size = box->size;
			newBox->offset = box->offset;
			newBox->isTrigger = box->isTrigger;
		}
		else if (auto* capsule = dynamic_cast<CapsuleCollider*>(comp.get())) {
			auto* newCapsule = clone->AddComponent<CapsuleCollider>();
			newCapsule->height = capsule->height;
			newCapsule->radius = capsule->radius;
			newCapsule->offset = capsule->offset;
			newCapsule->isTrigger = capsule->isTrigger;
		}
		else if (auto* meshCol = dynamic_cast<MeshCollider*>(comp.get())) {
			clone->AddComponent<MeshCollider>();
		}
	}

	for (const auto& comp : this->components) {
		if (auto* rb = dynamic_cast<RigidBody*>(comp.get())) {
			auto* newRb = clone->AddComponent<RigidBody>();
			newRb->SetType(rb->GetType());
			newRb->SetMass(rb->GetMass());
			newRb->SetFriction(rb->GetFriction());
			newRb->SetRestitution(rb->GetRestitution());
			newRb->SetLockRotation(rb->GetLockRotation());
		}
		else if (auto* player = dynamic_cast<Player*>(comp.get())) {
			auto* newPlayer = clone->AddComponent<Player>();
			newPlayer->CopySettings(*player);
		}
		else if (auto* audio = dynamic_cast<AudioSource*>(comp.get())) {
			auto* newAudio = clone->AddComponent<AudioSource>(audio->GetClipPath());
			newAudio->SetVolume(audio->GetVolume());
			newAudio->SetPitch(audio->GetPitch());
			newAudio->SetMinDistance(audio->GetMinDistance());
			newAudio->SetMaxDistance(audio->GetMaxDistance());
			newAudio->SetSpatial(audio->IsSpatial());
			newAudio->SetLooping(audio->IsLooping());
			newAudio->SetPlayOnStart(audio->GetPlayOnStart());
		}
		else if (auto* script = dynamic_cast<LuaScriptComponent*>(comp.get())) {
			clone->AddComponent<LuaScriptComponent>(script->GetFilepath());
		}
	}

	// Recursively clone children
	for (auto* child : this->children) {
		GameObject* childClone = child->Clone(child->GetName());
		clone->AddChild(childClone); // Safe: preserves local transforms exactly as they were in the source
	}

	return clone;
}

// ---- Texture layer masks (Terrain Layer Mask node) ----
void GameObject::SetLayerMask(int layer, const std::vector<float>& values, int resolution, const glm::vec3& boundsMin, float boundsSize)
{
	if (layer < 0 || layer >= MAX_TEXTURE_LAYERS || resolution <= 1 || (int)values.size() != resolution * resolution) return;
	glm::vec4 bounds(boundsMin.x, boundsMin.z, boundsSize, (float)resolution);
	// All the layers' masks share one grid: another grid replaces the others
	if (resolution != layerMaskResolution || bounds != layerMaskBounds) layerMasks.clear();
	layerMaskResolution = resolution;
	layerMaskBounds = bounds;
	if ((int)layerMasks.size() < MAX_TEXTURE_LAYERS) layerMasks.resize(MAX_TEXTURE_LAYERS);
	layerMasks[layer] = values;
	layerMaskDirty = true;
}

void GameObject::ClearLayerMasks()
{
	layerMasks.clear();
	layerMaskResolution = 0;
	layerMaskDirty = true;
}

float GameObject::SampleLayerMask(int layer, float x, float z) const
{
	if (!HasLayerMask(layer)) return 1.0f;
	int res = layerMaskResolution;
	float u = (x - layerMaskBounds.x) / layerMaskBounds.z * (float)(res - 1);
	float v = (z - layerMaskBounds.y) / layerMaskBounds.z * (float)(res - 1);
	int i = std::clamp((int)std::round(u), 0, res - 1), k = std::clamp((int)std::round(v), 0, res - 1);
	return layerMasks[layer][(size_t)k * res + i];
}

// One uint per texel: 6 bits per layer (layer i in bits 6i..6i+5)
void GameObject::UploadLayerMasks()
{
	layerMaskDirty = false;
	if (layerMaskResolution <= 1) return;
	size_t texels = (size_t)layerMaskResolution * layerMaskResolution;
	std::vector<uint32_t> packed(texels, 0u);
	for (int l = 0; l < (int)layerMasks.size(); l++) {
		if (layerMasks[l].empty()) continue;
		for (size_t t = 0; t < texels; t++) {
			uint32_t q = (uint32_t)std::lround(std::clamp(layerMasks[l][t], 0.0f, 1.0f) * 63.0f);
			packed[t] |= q << (6 * l);
		}
	}
	if (!layerMaskSSBO) glGenBuffers(1, &layerMaskSSBO);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, layerMaskSSBO);
	glBufferData(GL_SHADER_STORAGE_BUFFER, packed.size() * sizeof(uint32_t), packed.data(), GL_STATIC_DRAW);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

GameObject::~GameObject()
{
	GameObjectRegistry::Unregister(id);
	if (layerMaskSSBO) glDeleteBuffers(1, &layerMaskSSBO);
	layerMaskSSBO = 0;
	if (parent) {
		parent->RemoveChild(this);
	}
	
	if (mesh) {
		mesh->Release();
		mesh = nullptr;
	}
	for (int i = 0; i < 3; i++) {
		if (lodMeshes[i]) {
			lodMeshes[i]->Release();
			lodMeshes[i] = nullptr;
		}
	}

	// Note: We don't delete children here because SceneManager owns them in the 'objects' list.
	// We just need to make sure they are orphaned if the parent is deleted alone, 
	// OR better, SceneManager should delete them recursively.
	for (auto* child : children) {
		child->parent = nullptr;
	}

	if (customCubemapId) {
		glDeleteTextures(1, &customCubemapId);
		customCubemapId = 0;
	}
	if (customCubemapFbo) {
		glDeleteFramebuffers(1, &customCubemapFbo);
		customCubemapFbo = 0;
	}
	if (customCubemapDepthRbo) {
		glDeleteRenderbuffers(1, &customCubemapDepthRbo);
		customCubemapDepthRbo = 0;
	}
}

void GameObject::SetParent(GameObject* newParent)
{
	if (parent == newParent) return;

	// Calculate current world matrix to maintain world position
	glm::mat4 worldMat = GetWorldMatrix();

	// Remove from old parent
	if (parent) {
		parent->RemoveChild(this);
	}

	parent = newParent;

	// Add to new parent
	if (parent) {
		parent->AddChild(this);
	}

	// Update local transform to maintain world position, rotation, and scale
	if (parent) {
		glm::mat4 pMat = parent->GetWorldMatrix();
		if (!inheritScale) {
			pMat[0] = glm::normalize(pMat[0]);
			pMat[1] = glm::normalize(pMat[1]);
			pMat[2] = glm::normalize(pMat[2]);
		}
		glm::mat4 invParent = glm::inverse(pMat);
		glm::mat4 localMat = invParent * worldMat;
		transform.SetFromMatrix(localMat);
	} else {
		transform.SetFromMatrix(worldMat);
	}

	SetDirty();
}

glm::mat4 GameObject::GetWorldMatrix()
{
	if (!worldDirty) return cachedWorldMatrix;

	glm::mat4 localModel = transform.GetModelMatrix();
	if (parent) {
		glm::mat4 pWorld = parent->GetWorldMatrix();
		if (!inheritScale) {
			// 1. Calculate world position with NORMALIZED parent basis (for translation only)
			glm::mat4 pBasis = pWorld;
			pBasis[0] = glm::normalize(pBasis[0]);
			pBasis[1] = glm::normalize(pBasis[1]);
			pBasis[2] = glm::normalize(pBasis[2]);
			
			glm::vec3 worldPos = glm::vec3(pBasis * localModel[3]);

			// 2. Calculate world orientation/scale without parent scale
			pBasis[3] = glm::vec4(0, 0, 0, 1);
			cachedWorldMatrix = pBasis * localModel;
			cachedWorldMatrix[3] = glm::vec4(worldPos, 1.0f);
		} else {
			cachedWorldMatrix = pWorld * localModel;
		}
	} else {
		cachedWorldMatrix = localModel;
	}

	worldDirty = false;
	return cachedWorldMatrix;
}

void GameObject::SetDirty()
{
	transform.MarkDirty();
	if (worldDirty && boundsDirty) return; // Already dirty

	worldDirty = true;
	boundsDirty = true;

	for (auto* child : children) {
		child->SetDirty();
	}
}

void GameObject::AddChild(GameObject* child)
{
	if (!child) return;
	
	// Ensure not already a child
	for (auto* c : children) if (c == child) return;

	children.push_back(child);
	child->parent = this;
	child->SetDirty();
}

void GameObject::RemoveChild(GameObject* child)
{
	for (auto it = children.begin(); it != children.end(); ++it) {
		if (*it == child) {
			child->parent = nullptr;
			child->SetDirty();
			children.erase(it);
			return;
		}
	}
}

void GameObject::Orphan()
{
	parent = nullptr;
	children.clear();
}

void GameObject::SetModel(Model* mdl)
{
	model = mdl;
	if (!model) return;

	// Automatically detect LOD meshes from the model if they follow naming conventions
	// (LOD0, LOD1, LOD2)
	size_t meshCount = model->GetMeshCount();
	const auto& meshNames = model->GetMeshNames();

	if (meshCount > 1) {
		Mesh* foundLODs[3] = { nullptr, nullptr, nullptr };
		int highestLOD = -1;

		for (size_t i = 0; i < meshCount; i++) {
			Mesh* msh = model->GetMesh(i);
			if (!msh || i >= meshNames.size()) continue;

			std::string mName = meshNames[i];
			for (auto& c : mName) c = toupper(c);

			if (mName.find("LOD0") != std::string::npos || mName.find("LOD_0") != std::string::npos) {
				SetMesh(msh);
			}
			else if (mName.find("LOD1") != std::string::npos || mName.find("LOD_1") != std::string::npos) {
				foundLODs[0] = msh;
				if (highestLOD < 1) highestLOD = 1;
			}
			else if (mName.find("LOD2") != std::string::npos || mName.find("LOD_2") != std::string::npos) {
				foundLODs[1] = msh;
				if (highestLOD < 2) highestLOD = 2;
			}
			else if (mName.find("LOD3") != std::string::npos || mName.find("LOD_3") != std::string::npos) {
				foundLODs[2] = msh;
				if (highestLOD < 3) highestLOD = 3;
			}
		}

		if (highestLOD >= 1) {
			for (int i = 0; i < 3; i++) {
				if (foundLODs[i]) SetLODMesh(i, foundLODs[i]);
			}
		}
	}
	SetDirty();
}

void GameObject::Render(GLint uniformModel, GLint uniformSpecularIntensity, GLint uniformShininess, GLint uniformMaterialColor, 
	GLint uniformTiling, GLint uniformOffset,
	GLint uniformUseNormalMap, GLint uniformUseDiffuseTexture, GLint uniformDiffuseTexture, GLint uniformNormalMap,
	const glm::vec3& cameraPos, const GraphicsSettings* gs,
	const glm::mat4& parentMatrix, const Frustum* frustum)
{
	glm::mat4 modelMatrix = parentMatrix * GetWorldMatrix();

	// Frustum culling
	if (frustum) {
		glm::vec3 min, max;
		GetWorldBounds(min, max);
		if (!frustum->IsBoxVisible(min, max)) {
			return; 
		}
	}

	RenderSingle(uniformModel, uniformSpecularIntensity, uniformShininess, uniformMaterialColor, uniformTiling, uniformOffset, uniformUseNormalMap, uniformUseDiffuseTexture, uniformDiffuseTexture, uniformNormalMap, cameraPos, gs, 0, false);

	// Recursive render for children
	for (auto* child : children)
	{
		child->Render(uniformModel, uniformSpecularIntensity, uniformShininess, uniformMaterialColor, 
			uniformTiling, uniformOffset,
			uniformUseNormalMap, uniformUseDiffuseTexture, uniformDiffuseTexture, uniformNormalMap, cameraPos, gs, modelMatrix, frustum);
	}
}

void GameObject::RenderSingle(GLint uniformModel, GLint uniformSpecularIntensity, GLint uniformShininess, GLint uniformMaterialColor,
	GLint uniformTiling, GLint uniformOffset,
	GLint uniformUseNormalMap, GLint uniformUseDiffuseTexture, GLint uniformDiffuseTexture, GLint uniformNormalMap,
	const glm::vec3& cameraPos,
	const GraphicsSettings* gs,
	GLuint shaderID,
	bool shaderSupportsTessellation,
	float lodDistanceScale)
{
	glm::mat4 modelMatrix = GetWorldMatrix();
	glUniformMatrix4fv(uniformModel, 1, GL_FALSE, glm::value_ptr(modelMatrix));

	// Reset texture flags to prevent stale state from previous object
	if (uniformUseDiffuseTexture != -1) glUniform1i(uniformUseDiffuseTexture, 0);
	if (uniformUseNormalMap != -1) glUniform1i(uniformUseNormalMap, 0);

	// Apply material if available, otherwise reset to defaults
	if (material)
	{
		material->UseMaterial(uniformSpecularIntensity, uniformShininess, uniformMaterialColor, uniformTiling, uniformOffset);
		material->Bind(shaderID); // IMPORTANT: This uploads all shader-specific properties (baseColor, windSpeed, etc.) using the correct shader program
		
		// Shadow shaders use materialAlpha for transparency color mapping
		static GLuint cachedAlphaShader = 0;
		static GLint cachedAlphaLoc = -1;
		if (cachedAlphaShader != shaderID) { cachedAlphaShader = shaderID; cachedAlphaLoc = glGetUniformLocation(shaderID, "materialAlpha"); }
		if (cachedAlphaLoc != -1) glUniform1f(cachedAlphaLoc, material->GetAlpha());
	}
	else
	{
		glUniform1f(uniformSpecularIntensity, 0.0f);
		glUniform1f(uniformShininess, 1.0f);
		if (uniformMaterialColor != -1) {
			glUniform4f(uniformMaterialColor, 1.0f, 1.0f, 1.0f, 1.0f);
		}
		glUniform2f(uniformTiling, 1.0f, 1.0f);
		glUniform2f(uniformOffset, 0.0f, 0.0f);

		GLint activeProgram = (shaderID == 0) ? 0 : shaderID;
		if (activeProgram == 0) {
			glGetIntegerv(GL_CURRENT_PROGRAM, &activeProgram);
		}
		GLint reflectivityLoc = glGetUniformLocation(activeProgram, "material.reflectivity");
		if (reflectivityLoc != -1) glUniform1f(reflectivityLoc, 0.0f);

		static GLuint cachedAlphaShader2 = 0;
		static GLint cachedAlphaLoc2 = -1;
		if (cachedAlphaShader2 != shaderID) { cachedAlphaShader2 = shaderID; cachedAlphaLoc2 = glGetUniformLocation(shaderID, "materialAlpha"); }
		if (cachedAlphaLoc2 != -1) glUniform1f(cachedAlphaLoc2, 1.0f);
	}

	// ========== Texture Layers Configuration (Must happen BEFORE draw calls) ==========
	if (shaderID != 0)
	{
		if (!textureLayers.empty())
		{
			// Cache uniform locations (done once per shader program)
			static GLuint cachedShaderID = 0;
			static GLint uLayerCount = -1, uLayerOpaqueBits = -1;
			static GLint uLayerSamplers[MAX_TEXTURE_LAYERS];
			static GLint uLayerNormalSamplers[MAX_TEXTURE_LAYERS];
			static GLint uLayerDisplacementSamplers[MAX_TEXTURE_LAYERS];
			static struct {
				GLint blendMode, opacity, tiling, heightMin, heightMax, slopeMin, slopeMax, invert, hasNormalMap, hasDisplacementMap, displacementScale, breakRepetition;
			} uLayer[MAX_TEXTURE_LAYERS];

			if (cachedShaderID != shaderID)
			{
				cachedShaderID = shaderID;
				uLayerCount = glGetUniformLocation(shaderID, "textureLayerCount");
				uLayerOpaqueBits = glGetUniformLocation(shaderID, "layerOpaqueBits");
				for (int i = 0; i < MAX_TEXTURE_LAYERS; i++)
				{
					char buf[128];
					snprintf(buf, sizeof(buf), "textureLayers[%d]", i);
					uLayerSamplers[i] = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerNormalMaps[%d]", i);
					uLayerNormalSamplers[i] = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerDisplacementMaps[%d]", i);
					uLayerDisplacementSamplers[i] = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].blendMode", i);
					uLayer[i].blendMode = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].opacity", i);
					uLayer[i].opacity = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].tiling", i);
					uLayer[i].tiling = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].heightMin", i);
					uLayer[i].heightMin = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].heightMax", i);
					uLayer[i].heightMax = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].slopeMin", i);
					uLayer[i].slopeMin = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].slopeMax", i);
					uLayer[i].slopeMax = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].invert", i);
					uLayer[i].invert = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].hasNormalMap", i);
					uLayer[i].hasNormalMap = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].hasDisplacementMap", i);
					uLayer[i].hasDisplacementMap = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].displacementScale", i);
					uLayer[i].displacementScale = glGetUniformLocation(shaderID, buf);
					snprintf(buf, sizeof(buf), "layerData[%d].breakRepetition", i);
					uLayer[i].breakRepetition = glGetUniformLocation(shaderID, buf);
				}
			}

			int count = 0;
			for (int li = 0; li < (int)textureLayers.size() && li < MAX_TEXTURE_LAYERS; li++) {
				if (textureLayers[li].texture) count = li + 1; else break;
			}
			glUniform1i(uLayerCount, count);
			int opaqueBits = 0;
			for (int li = 0; li < count; li++) if (!textureLayers[li].texture->HasCutoutAlpha()) opaqueBits |= 1 << li;
			glUniform1i(uLayerOpaqueBits, opaqueBits);

			// The layers' masks (Terrain Layer Mask): shader storage 11, which layers have one
			{
				if (layerMaskDirty) UploadLayerMasks();
				int bits = 0;
				for (int l = 0; l < count && l < (int)layerMasks.size(); l++) if (!layerMasks[l].empty()) bits |= 1 << l;
				if (!layerMaskSSBO) bits = 0;
				GLint bitsLoc = glGetUniformLocation(shaderID, "layerMaskBits");
				if (bitsLoc != -1) glUniform1i(bitsLoc, bits);
				if (bits != 0) {
					glUniform4fv(glGetUniformLocation(shaderID, "layerMaskInfo"), 1, glm::value_ptr(layerMaskBounds));
					glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, layerMaskSSBO);
				}
			}

			// Texture unit scheme: diffuse, normal, displacement per layer (shared with InstancedGroup)
			const int* diffuseUnits = LAYER_DIFFUSE_UNITS;
			const int* normalUnits = LAYER_NORMAL_UNITS;
			const int* displacementUnits = LAYER_DISPLACEMENT_UNITS;

			for (int i = 0; i < count; i++)
			{
				const TextureLayer& layer = textureLayers[i];
				if (layer.texture)
				{
					layer.texture->UseTextureOnUnit(GL_TEXTURE0 + diffuseUnits[i]);
					glUniform1i(uLayerSamplers[i], diffuseUnits[i]);
				}
				else
				{
					glActiveTexture(GL_TEXTURE0 + diffuseUnits[i]);
					glBindTexture(GL_TEXTURE_2D, 0);
					glUniform1i(uLayerSamplers[i], diffuseUnits[i]);
				}

				bool hasNorm = (layer.normalMap != nullptr);
				if (hasNorm)
				{
					layer.normalMap->UseTextureOnUnit(GL_TEXTURE0 + normalUnits[i]);
					glUniform1i(uLayerNormalSamplers[i], normalUnits[i]);
				}
				else
				{
					glActiveTexture(GL_TEXTURE0 + normalUnits[i]);
					glBindTexture(GL_TEXTURE_2D, 0);
					glUniform1i(uLayerNormalSamplers[i], normalUnits[i]);
				}

				bool hasDisp = (layer.displacementMap != nullptr);
				if (hasDisp)
				{
					layer.displacementMap->UseTextureOnUnit(GL_TEXTURE0 + displacementUnits[i]);
					glUniform1i(uLayerDisplacementSamplers[i], displacementUnits[i]);
				}
				else
				{
					glActiveTexture(GL_TEXTURE0 + displacementUnits[i]);
					glBindTexture(GL_TEXTURE_2D, 0);
					glUniform1i(uLayerDisplacementSamplers[i], displacementUnits[i]);
				}

				glUniform1i(uLayer[i].blendMode, (int)layer.blendMode);
				glUniform1f(uLayer[i].opacity, layer.opacity);
				glUniform1f(uLayer[i].tiling, layer.tiling);
				glUniform1f(uLayer[i].heightMin, layer.heightMin);
				glUniform1f(uLayer[i].heightMax, layer.heightMax);
				glUniform1f(uLayer[i].slopeMin, layer.slopeMin);
				glUniform1f(uLayer[i].slopeMax, layer.slopeMax);
				glUniform1i(uLayer[i].invert, layer.invert ? 1 : 0);
				glUniform1i(uLayer[i].hasNormalMap, hasNorm ? 1 : 0);
				glUniform1i(uLayer[i].hasDisplacementMap, hasDisp ? 1 : 0);
				glUniform1f(uLayer[i].displacementScale, layer.displacementScale);
				glUniform1i(uLayer[i].breakRepetition, layer.breakRepetition ? 1 : 0);
			}
		}
		else
		{
			// Explicitly set count to 0 if no layers, to prevent leakage
			static GLint uLayerCountLoc = -1;
			static GLuint lastShader = 0;
			if (lastShader != shaderID) {
				uLayerCountLoc = glGetUniformLocation(shaderID, "textureLayerCount");
				lastShader = shaderID;
			}
			if (uLayerCountLoc != -1) glUniform1i(uLayerCountLoc, 0);
		}
	}

	// LOD stages by distance (LODPolicy, Graphics Settings): no impostors for single objects,
	// their last LOD in use reaches the render distance
	Mesh* meshToRender = mesh;
	if (lodCount > 1 && mesh) {
		glm::vec3 sphereCenter;
		float sphereRadius;
		GetWorldBoundingSphere(sphereCenter, sphereRadius);
		LODPolicy::Stages stages = LODPolicy::Build(gs, lodCount, false, lodDistanceScale);
		int lod = stages.rep[LODPolicy::Select(stages, glm::distance(sphereCenter, cameraPos))];
		// lodMeshes[l - 1] holds LOD l; missing levels fall back to the next more detailed one
		for (int l = lod; l >= 1 && meshToRender == mesh; l--)
			if (lodMeshes[l - 1]) meshToRender = lodMeshes[l - 1];
	}

	// LOD Debug Coloring
	static GLuint cachedDebugShader = 0;
	static GLint cachedDebugLODLoc = -1;
	static GLint cachedLodColorLoc = -1;
	if (cachedDebugShader != shaderID) {
		cachedDebugShader = shaderID;
		cachedDebugLODLoc = glGetUniformLocation(shaderID, "debugLODColoring");
		cachedLodColorLoc = glGetUniformLocation(shaderID, "lodDebugColor");
	}
	if (gs && gs->debugLODColoring && meshToRender) {
		if (cachedDebugLODLoc != -1) glUniform1i(cachedDebugLODLoc, 1);
		
		if (cachedLodColorLoc != -1) {
			if (meshToRender == mesh) glUniform3f(cachedLodColorLoc, 1.0f, 0.2f, 0.2f); // RED = LOD0
			else if (lodCount >= 1 && meshToRender == lodMeshes[0]) glUniform3f(cachedLodColorLoc, 0.2f, 1.0f, 0.2f); // GREEN = LOD1
			else if (lodCount >= 2 && meshToRender == lodMeshes[1]) glUniform3f(cachedLodColorLoc, 0.2f, 0.2f, 1.0f); // BLUE = LOD2
			else glUniform3f(cachedLodColorLoc, 1.0f, 1.0f, 0.0f); // YELLOW = Other
		}
	} else {
		if (cachedDebugLODLoc != -1) glUniform1i(cachedDebugLODLoc, 0);
	}

	if (meshToRender) {
		Texture* activeTexture = texture;
		if (!activeTexture && !textureLayers.empty()) {
			activeTexture = textureLayers[0].texture;
		}

		if (activeTexture) {
			glUniform1i(uniformUseDiffuseTexture, 1);
			glUniform1i(uniformDiffuseTexture, 0);
			activeTexture->UseTexture();
		} else {
			glUniform1i(uniformUseDiffuseTexture, 0);
		}

		Texture* activeNormal = normalMap;
		if (!activeNormal && !textureLayers.empty()) {
			activeNormal = textureLayers[0].normalMap;
		}

		if (activeNormal) {
			glUniform1i(uniformUseNormalMap, 1);
			glUniform1i(uniformNormalMap, 1);
			activeNormal->UseNormalMap();
		} else {
			glUniform1i(uniformUseNormalMap, 0);
		}

		// Alpha-tested cards (grass, leaves, fences) are single quads: draw both sides.
		// Restore the previous state rather than forcing culling on (shadow passes disable it).
		bool doubleSided = activeTexture && activeTexture->HasCutoutAlpha();
		GLboolean cullWasEnabled = doubleSided ? glIsEnabled(GL_CULL_FACE) : GL_FALSE;
		if (doubleSided) glDisable(GL_CULL_FACE);
		if (doubleSided) SetFoliageUniform(true);

		// Render. A program with tessellation stages only draws patches (GL_TRIANGLES would be
		// rejected): rivers are tessellated by their shader (river.tcs), not by the object flag
		if (useTessellation || shaderSupportsTessellation) {
			meshToRender->RenderMeshTessellated(shaderSupportsTessellation);
		} else {
			meshToRender->RenderMesh();
		}

		if (doubleSided) SetFoliageUniform(false);
		if (doubleSided && cullWasEnabled) glEnable(GL_CULL_FACE);
	}
	else if (model) {
		// Fallback for models without detected LODs
		if (texture) {
			glUniform1i(uniformUseDiffuseTexture, 1);
			glUniform1i(uniformDiffuseTexture, 0);
			texture->UseTexture();
		} else {
			glUniform1i(uniformUseDiffuseTexture, 0);
		}

		if (normalMap) {
			glUniform1i(uniformUseNormalMap, 1);
			glUniform1i(uniformNormalMap, 1);
			normalMap->UseNormalMap();
		} else {
			glUniform1i(uniformUseNormalMap, 0);
		}

		model->RenderModel(uniformUseNormalMap, uniformUseDiffuseTexture, uniformNormalMap, uniformDiffuseTexture);
	}
}

void GameObject::SetMesh(Mesh* newMesh)
{
	if (mesh == newMesh) return;

	if (mesh)
	{
		mesh->Release();
	}

	mesh = newMesh;

	if (mesh)
	{
		mesh->AddRef();
	}
	SetDirty();
}

void GameObject::SetLODMesh(int level, Mesh* newMesh)
{
	if (level < 0 || level >= 3) return;
	if (lodMeshes[level] == newMesh) return;

	if (lodMeshes[level]) lodMeshes[level]->Release();
	lodMeshes[level] = newMesh;
	if (lodMeshes[level]) lodMeshes[level]->AddRef();

	// Update lodCount
	int count = 1;
	for (int i = 0; i < 3; i++) if (lodMeshes[i]) count = i + 2;
	lodCount = count;
}

Mesh* GameObject::GetLODMesh(int level) const
{
	if (level < 0 || level >= 3) return nullptr;
	return lodMeshes[level];
}

void GameObject::SetCPUMeshData(const MeshData& data)
{
	// Store a unique copy (standard behavior)
	cpuMeshData = std::make_shared<MeshData>(data);
	hasCustomMesh = true;
	// Compute bounds once and cache them
	cpuMeshData->GetBounds(customMeshMin, customMeshMax);
	customBoundsDirty = false;
	SetDirty();
}

void GameObject::SetCPUMeshData(std::shared_ptr<MeshData> data)
{
	// Store a shared reference (memory efficient)
	cpuMeshData = data;
	hasCustomMesh = (cpuMeshData != nullptr);
	if (hasCustomMesh) {
		cpuMeshData->GetBounds(customMeshMin, customMeshMax);
		customBoundsDirty = false;
	} else {
		customBoundsDirty = true;
	}
	SetDirty();
}

void GameObject::SetCPUMeshData(std::shared_ptr<MeshData> data, const glm::vec3& boundsMin, const glm::vec3& boundsMax)
{
	cpuMeshData = std::move(data);
	hasCustomMesh = cpuMeshData != nullptr;
	customMeshMin = boundsMin;
	customMeshMax = boundsMax;
	customBoundsDirty = !hasCustomMesh;
	SetDirty();
}

void GameObject::AddTextureLayer(const TextureLayer& layer)
{
	if ((int)textureLayers.size() < MAX_TEXTURE_LAYERS)
		textureLayers.push_back(layer);
}

void GameObject::RemoveTextureLayer(int index)
{
	if (index >= 0 && index < (int)textureLayers.size())
		textureLayers.erase(textureLayers.begin() + index);
}

const MeshData& GameObject::GetCPUMeshData() const
{
	static MeshData empty;
	if (cpuMeshData) {
		return *cpuMeshData;
	}
	if (model) {
		auto* nonConstThis = const_cast<GameObject*>(this);
		nonConstThis->cpuMeshData = std::make_shared<MeshData>();
		const auto& submeshes = model->GetMeshDataList();
		for (const auto& submesh : submeshes) {
			nonConstThis->cpuMeshData->Append(submesh);
		}
		return *cpuMeshData;
	}
	return empty;
}

void GameObject::GetWorldBounds(glm::vec3& min, glm::vec3& max)
{
	if (!boundsDirty) {
		min = cachedWorldMin;
		max = cachedWorldMax;
		return;
	}

	glm::vec3 worldMin(1e10f), worldMax(-1e10f);
	bool hasAnyBounds = false;

	// 1. Include own mesh bounds
	if (model || mesh || hasCustomMesh) {
		glm::vec3 localMin(0.0f), localMax(0.0f);
		if (model && !hasCustomMesh) {
			localMin = model->GetMinBound();
			localMax = model->GetMaxBound();
		}
		else if (hasCustomMesh) {
			if (customBoundsDirty) {
				if (cpuMeshData) cpuMeshData->GetBounds(customMeshMin, customMeshMax);
				customBoundsDirty = false;
			}
			localMin = customMeshMin;
			localMax = customMeshMax;
		}
		else if (mesh) {
			mesh->GetBounds(localMin, localMax);
		}

		glm::mat4 world = GetWorldMatrix();
		glm::vec3 corners[8] = {
			{localMin.x, localMin.y, localMin.z}, {localMax.x, localMin.y, localMin.z},
			{localMin.x, localMax.y, localMin.z}, {localMin.x, localMin.y, localMax.z},
			{localMax.x, localMax.y, localMin.z}, {localMax.x, localMin.y, localMax.z},
			{localMin.x, localMax.y, localMax.z}, {localMax.x, localMax.y, localMax.z},
		};

		for (int i = 0; i < 8; i++) {
			glm::vec3 worldCorner = glm::vec3(world * glm::vec4(corners[i], 1.0f));
			worldMin = glm::min(worldMin, worldCorner);
			worldMax = glm::max(worldMax, worldCorner);
		}
		hasAnyBounds = true;
	}

	// 2. Include children bounds recursively
	for (auto* child : children) {
		glm::vec3 cMin, cMax;
		child->GetWorldBounds(cMin, cMax);
		
		// Only expand if child actually has bounds (avoiding expanding by infinite/empty bounds)
		if (cMin.x < 1e9f) {
			worldMin = glm::min(worldMin, cMin);
			worldMax = glm::max(worldMax, cMax);
			hasAnyBounds = true;
		}
	}

	// 3. Fallback: if no mesh and no children with bounds, use position
	if (!hasAnyBounds) {
		worldMin = worldMax = transform.GetPosition();
	}

	cachedWorldMin = worldMin;
	cachedWorldMax = worldMax;
	min = cachedWorldMin;
	max = cachedWorldMax;

	// Compute bounding sphere from AABB
	cachedSphereCenter = (min + max) * 0.5f;
	cachedSphereRadius = glm::length(max - cachedSphereCenter);

	boundsDirty = false;
}

void GameObject::GetWorldBoundingSphere(glm::vec3& center, float& radius)
{
	if (boundsDirty) {
		glm::vec3 dummyMin, dummyMax;
		GetWorldBounds(dummyMin, dummyMax); // This will recompute and cache everything
	}
	center = cachedSphereCenter;
	radius = cachedSphereRadius;
}

void GameObject::UpdateComponents(float deltaTime)
{
	for (auto& comp : components) {
		comp->Update(deltaTime);
	}
}

#include "Rendering/Model.h"
#include "Core/ParallelLoad.h"
#include "Core/GpuDispatch.h"
#include "Rendering/MeshUpload.h"
#include "Rendering/StagingBuffer.h"
#include "Rendering/TextureCache.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <memory>

#include <assimp/Exporter.hpp>
#include <assimp/ProgressHandler.hpp>
#include <filesystem>
#include <future>
#include <mutex>

class ModelProgressHandler : public Assimp::ProgressHandler {
public:
	Model* model;
	ModelProgressHandler(Model* m) : model(m) {}
	virtual bool Update(float percentage) override {
		if (percentage >= 0.0f) {
			// Assimp takes 0.0 to 0.5 of the total progress
			model->SetLoadProgress(percentage * 0.5f);
		}
		return true;
	}
};

Model::Model()
{
}

unsigned int Model::PeekMeshCount(const std::string& fileName)
{
	// Assimp's binary dump: 512 bytes of header, then the scene chunk (its id, its size, the
	// scene's flags, the number of meshes...)
	FILE* file = nullptr;
	if (fopen_s(&file, (fileName + ".assbin").c_str(), "rb") != 0 || !file) return 0;
	unsigned char data[512 + 16] = {};
	const bool read = fread(data, 1, sizeof(data), file) == sizeof(data);
	fclose(file);
	uint32_t scene[4];
	std::memcpy(scene, data + 512, sizeof(scene));
	uint16_t compressed = 0;
	std::memcpy(&compressed, data + 62, sizeof(compressed));
	const uint32_t sceneChunk = 0x1239;
	if (!read || std::memcmp(data, "ASSIMP.binary-dump.", 19) != 0 || compressed || scene[0] != sceneChunk) return 0;
	return scene[3];
}

// Assimp reads its dump number by number, each a call into the file system: from memory that is
// several times faster
static const aiScene* ReadBinaryCache(Assimp::Importer& importer, const std::string& path)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = in ? (std::streamoff)in.tellg() : 0;
	if (size <= 0) return nullptr;
	in.seekg(0);
	std::unique_ptr<char[]> bytes(new char[(size_t)size]);	// (not zeroed first)
	if (!in.read(bytes.get(), size)) return nullptr;
	return importer.ReadFileFromMemory(bytes.get(), (size_t)size, 0, "assbin");
}

void Model::LoadModelCPU(const std::string& fileName)
{
	const auto start = std::chrono::steady_clock::now();
	auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
	this->filePath = fileName;
	minBound = glm::vec3(1e10);
	maxBound = glm::vec3(-1e10);

	Assimp::Importer importer;
	importer.SetProgressHandler(new ModelProgressHandler(this));
	
	const aiScene* scene = nullptr;
	std::string cachePath = fileName + ".assbin";

	// Try loading binary cache first (insanely fast)
	if (std::filesystem::exists(cachePath)) {
		printf("[Assimp] Loading from ultra-fast binary cache: %s\n", cachePath.c_str());
		scene = ReadBinaryCache(importer, cachePath); // No post-processing needed, already baked!
		if (scene) SetLoadProgress(0.5f);
	}

	// Fallback to slow OBJ parsing + save binary cache
	if (!scene) {
		scene = importer.ReadFile(fileName, aiProcess_Triangulate | aiProcess_FlipUVs | aiProcess_GenSmoothNormals | aiProcess_JoinIdenticalVertices | aiProcess_CalcTangentSpace);
		
		if (scene) {
			Assimp::Exporter exporter;
			if (exporter.Export(scene, "assbin", cachePath) == aiReturn_SUCCESS) {
				printf("[Assimp] Generated binary cache: %s\n", cachePath.c_str());
			}
		}
	}

	if (!scene)
	{
		printf("Model [%s] failed to load: %s!\n", fileName.c_str(), importer.GetErrorString());
		loadFailed = true;
		return;
	}

	const double readTime = seconds();

	// start from first node
	LoadNode(scene->mRootNode, scene);
	if (const std::shared_ptr<StagingBuffer> staging = StagingBuffer::Current()) UploadMeshes(*staging);
	const double meshTime = seconds();

	// LoadMaterials now only prepares the paths, loading happens in GPU phase or deferred
	LoadMaterials(scene);
	printf("[Model] %s: file %.2f s, %zu meshes %.2f s, %u materials and their textures %.2f s\n", fileName.c_str(),
		readTime, loadedMeshes.size(), meshTime - readTime, scene->mNumMaterials, seconds() - meshTime);

	isCPUReady = true;
}

void Model::UploadMeshes(StagingBuffer& staging)
{
	std::vector<MeshUpload> uploads(loadedMeshes.size());
	std::vector<size_t> staged;
	ParallelLoad::Work work;
	work.load = [&](size_t i) { return uploads[i].Stage(loadedMeshes[i].data, staging); };
	work.finish = [&](size_t i) { staged.push_back(i); };
	work.meanwhile = [&](size_t) {
		if (staged.empty()) return;
		GpuDispatch::Run([&] {
			for (size_t i : staged) {
				LoadedMesh& loaded = loadedMeshes[i];
				loaded.mesh = uploads[i].Finish(loaded.data, loaded.min, loaded.max);
			}
		});
		staged.clear();
	};
	ParallelLoad::Run(loadedMeshes.size(), work);
}

void Model::LoadModelGPU()
{
	if (isGPUReady) return;
	if (loadFailed || !isCPUReady) {
		isGPUReady = true; // Still mark as ready so waiters aren't blocked, but with no meshes
		return;
	}

	for (LoadedMesh& loaded : loadedMeshes)
	{
		// (an empty mesh keeps its place: names and materials go by index)
		Mesh* newMesh = loaded.mesh ? loaded.mesh : loaded.data.ToMesh(loaded.min, loaded.max);
		if (!newMesh) newMesh = new Mesh();
		newMesh->AddRef(); // Model claims ownership reference

		meshList.push_back(newMesh);
		meshNames.push_back(std::move(loaded.name));
		meshToTex.push_back(loaded.materialIndex);
		meshDataList.push_back(std::move(loaded.data));
	}

	// Fallback: replace any texture that failed to load with plain.png
	static Texture* plainFallback = nullptr;
	for (size_t ti = 0; ti < textureList.size(); ti++) {
		if (!textureList[ti] || textureList[ti]->GetTextureID() == 0) {
			if (!plainFallback) {
				plainFallback = new Texture("Assets/Textures/plain.png");
				plainFallback->LoadTexture(); // Sync load on main thread (GL context available)
			}
			textureList[ti] = plainFallback;
			// Keep the original material color from Assimp — plain.png is white,
			// so shader computes: white_texture × material_color = material_color
			printf("[Model GPU] Texture[%d] replaced with plain.png fallback (GPU ID: %u)\n", (int)ti, plainFallback->GetTextureID());
		}
	}
	std::vector<LoadedMesh>().swap(loadedMeshes);
	isGPUReady = true;
}

void Model::LoadNode(aiNode* node, const aiScene* scene)
{
	for (size_t i = 0; i < node->mNumMeshes; i++)
	{
		// The .assbin cache does not keep mesh names (node names survive): fall back to the
		// node's name, or LOD meshes ("Bark_LOD1") are no longer recognised after the first load
		std::string fallback = node->mName.C_Str();
		if (node->mNumMeshes > 1) fallback += "_" + std::to_string(i);
		LoadMesh(scene->mMeshes[node->mMeshes[i]], scene, fallback);
	}

	for (size_t i = 0; i < node->mNumChildren; i++)
	{
		LoadNode(node->mChildren[i], scene);
	}
}

void Model::LoadMesh(aiMesh* mesh, const aiScene* scene, const std::string& fallbackName)
{
	MeshData data;
	data.vertices.resize((size_t)mesh->mNumVertices * 14);
	glm::vec3 meshMin(1e10f), meshMax(-1e10f);

	// Position, texture coordinates, normal, tangent, bitangent
	GLfloat* out = data.vertices.data();
	const aiVector3D zero(0.0f, 0.0f, 0.0f);
	for (unsigned int i = 0; i < mesh->mNumVertices; i++, out += 14)
	{
		const aiVector3D& p = mesh->mVertices[i];
		const aiVector3D& uv = mesh->mTextureCoords[0] ? mesh->mTextureCoords[0][i] : zero;
		const aiVector3D& n = mesh->mNormals ? mesh->mNormals[i] : zero;
		const aiVector3D& t = mesh->mTangents ? mesh->mTangents[i] : zero;
		const aiVector3D& bt = mesh->mBitangents ? mesh->mBitangents[i] : zero;
		const GLfloat vertex[14] = { p.x, p.y, p.z, uv.x, uv.y, n.x, n.y, n.z, t.x, t.y, t.z, bt.x, bt.y, bt.z };
		std::copy(vertex, vertex + 14, out);

		const glm::vec3 position(p.x, p.y, p.z);
		meshMin = glm::min(meshMin, position);
		meshMax = glm::max(meshMax, position);
	}
	minBound = glm::min(minBound, meshMin);
	maxBound = glm::max(maxBound, meshMax);

	data.indices.reserve((size_t)mesh->mNumFaces * 3);
	for (unsigned int i = 0; i < mesh->mNumFaces; i++)
	{
		const aiFace& face = mesh->mFaces[i];
		data.indices.insert(data.indices.end(), face.mIndices, face.mIndices + face.mNumIndices);
	}

	loadedMeshes.push_back({ std::move(data), meshMin, meshMax, mesh->mMaterialIndex,
		mesh->mName.length > 0 ? std::string(mesh->mName.C_Str()) : fallbackName });
}

static std::map<std::string, std::string> s_globalTexturePathCache;
static std::map<std::string, std::string> s_globalTextureBaseNameCache;
static std::mutex s_globalTexturePathCacheMutex;
static bool s_globalTexturePathCacheBuilt = false;

// The picture formats the texture loader reads. Without this, a name guessed from the model's own
// ("scene.png") found the model's other files ("scene.mtl") by their common base name
static bool IsPictureFile(const std::string& lowerFilename)
{
	static const char* const extensions[] = { ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".psd", ".gif", ".hdr", ".pic", ".ppm", ".pgm", ".pnm" };
	const size_t dot = lowerFilename.find_last_of('.');
	if (dot == std::string::npos) return false;
	for (const char* e : extensions) if (lowerFilename.compare(dot, std::string::npos, e) == 0) return true;
	return false;
}

static std::string FindTextureRecursively(const std::string& filename)
{
	if (filename.empty()) return "";
	
	// Convert filename to lowercase for case-insensitive matching
	std::string lowerFilename = filename;
	std::transform(lowerFilename.begin(), lowerFilename.end(), lowerFilename.begin(), [](unsigned char c){ return std::tolower(c); });
	
	// Extract base name
	std::string lowerBaseName = lowerFilename;
	size_t dotPos = lowerBaseName.find_last_of('.');
	if (dotPos != std::string::npos) {
		lowerBaseName = lowerBaseName.substr(0, dotPos);
	}

	std::lock_guard<std::mutex> lock(s_globalTexturePathCacheMutex);

	auto checkCaches = [&]() -> std::string {
		if (s_globalTexturePathCache.find(lowerFilename) != s_globalTexturePathCache.end()) {
			return s_globalTexturePathCache[lowerFilename];
		}
		if (s_globalTextureBaseNameCache.find(lowerBaseName) != s_globalTextureBaseNameCache.end()) {
			return s_globalTextureBaseNameCache[lowerBaseName];
		}
		return "";
	};

	std::string found = checkCaches();
	if (!found.empty()) return found;

	// If we already swept the whole Assets/ folder once, and it's still not found, it literally doesn't exist
	if (s_globalTexturePathCacheBuilt) {
		return "";
	}

	try {
		for (const auto& entry : std::filesystem::recursive_directory_iterator("Assets")) {
			if (entry.is_regular_file()) {
				std::string entryFilename = entry.path().filename().string();
				std::transform(entryFilename.begin(), entryFilename.end(), entryFilename.begin(), [](unsigned char c){ return std::tolower(c); });
				
				if (!IsPictureFile(entryFilename)) continue;

				std::string entryBaseName = entryFilename;
				size_t eDotPos = entryBaseName.find_last_of('.');
				if (eDotPos != std::string::npos) {
					entryBaseName = entryBaseName.substr(0, eDotPos);
				}

				std::string pathStr = entry.path().string();
				std::replace(pathStr.begin(), pathStr.end(), '\\', '/');
				
				// Cache full filename (lowercase)
				if (s_globalTexturePathCache.find(entryFilename) == s_globalTexturePathCache.end()) {
					s_globalTexturePathCache[entryFilename] = pathStr;
				}
				// Cache base name (lowercase)
				if (s_globalTextureBaseNameCache.find(entryBaseName) == s_globalTextureBaseNameCache.end()) {
					s_globalTextureBaseNameCache[entryBaseName] = pathStr;
				}
			}
		}
		s_globalTexturePathCacheBuilt = true;
	} catch (...) { }

	return checkCaches();
}

void Model::LoadMaterials(const aiScene* scene)
{
	textureList.resize(scene->mNumMaterials);
	normalMapList.resize(scene->mNumMaterials);
	materialList.resize(scene->mNumMaterials);

	std::string directory = "";
	size_t slashPos = filePath.find_last_of("/\\");
	if (slashPos != std::string::npos) {
		directory = filePath.substr(0, slashPos + 1);
	}

	std::string modelBaseName = "";
	if (slashPos != std::string::npos) modelBaseName = filePath.substr(slashPos + 1);
	else modelBaseName = filePath;
	size_t mdotPos = modelBaseName.find_last_of('.');
	if (mdotPos != std::string::npos) modelBaseName = modelBaseName.substr(0, mdotPos);

	std::map<std::string, Texture*> textureCache;

	auto tryLoadTexture = [&](const std::string& filename) -> std::string {
		std::string texPath = directory + filename;
		FILE* testFile = nullptr;
		if (fopen_s(&testFile, texPath.c_str(), "r") == 0) {
			fclose(testFile);
			return texPath;
		}
		std::string foundTex = FindTextureRecursively(filename);
		if (!foundTex.empty()) return foundTex;
		return "";
	};

	// Lambda: try to load an embedded texture from GLB/GLTF
	auto tryLoadEmbedded = [&](const aiScene* sc, const char* texPath) -> Texture* {
		const aiTexture* embTex = sc->GetEmbeddedTexture(texPath);
		if (!embTex) return nullptr;

		std::string cacheKey = std::string("*emb*") + texPath;
		if (textureCache.count(cacheKey)) return textureCache[cacheKey];

		Texture* tex = new Texture("(embedded)");
		if (embTex->mHeight == 0) {
			// Compressed format (PNG, JPEG, etc) — mWidth is byte count
			tex->LoadFromMemory((const unsigned char*)embTex->pcData, embTex->mWidth);
		} else {
			// Raw ARGB8888 pixels — convert to RGBA for stbi compatibility
			int pixelCount = embTex->mWidth * embTex->mHeight;
			unsigned char* rgba = (unsigned char*)malloc(pixelCount * 4);
			for (int p = 0; p < pixelCount; p++) {
				rgba[p*4+0] = embTex->pcData[p].r;
				rgba[p*4+1] = embTex->pcData[p].g;
				rgba[p*4+2] = embTex->pcData[p].b;
				rgba[p*4+3] = embTex->pcData[p].a;
			}
			tex->LoadTextureFromData(rgba, embTex->mWidth, embTex->mHeight, 4);
			free(rgba);
		}
		textureCache[cacheKey] = tex;
		embeddedTextures.push_back(tex);
		return tex;
	};
	// A texture file, by its place in 'requests' + 1 until they are loaded
	std::vector<TextureCache::Request> requests;
	std::map<std::string, size_t> requested;
	std::vector<size_t> diffuseFile(scene->mNumMaterials, 0), normalFile(scene->mNumMaterials, 0);
	auto requestTexture = [&](const std::string& path) -> size_t {
		size_t& place = requested[path];
		if (place == 0) {
			TextureCache::Request request;
			request.path = path;
			requests.push_back(request);
			place = requests.size();
		}
		return place;
	};

	for (size_t i = 0; i < scene->mNumMaterials; i++)
	{
		aiMaterial* material = scene->mMaterials[i];

		textureList[i] = nullptr;
		normalMapList[i] = nullptr;

		std::string diffusePath = "";
		aiTextureType diffuseTypes[] = { aiTextureType_DIFFUSE, aiTextureType_BASE_COLOR, aiTextureType_UNKNOWN };
		for (int t = 0; t < 3 && diffusePath.empty() && !textureList[i]; t++) {
			if (material->GetTextureCount(diffuseTypes[t])) {
				aiString path;
				if (material->GetTexture(diffuseTypes[t], 0, &path) == aiReturn_SUCCESS) {
					// Try embedded texture first (GLB/GLTF)
					Texture* embTex = tryLoadEmbedded(scene, path.C_Str());
					if (embTex) {
						textureList[i] = embTex;
						break;
					}

					std::string pathStr = std::string(path.data);
					size_t lastSpace = pathStr.find_last_of(' ');
					if (lastSpace != std::string::npos && pathStr.find('-') != std::string::npos) {
						std::string lastPart = pathStr.substr(lastSpace + 1);
						if (lastPart.find('.') != std::string::npos) pathStr = lastPart;
					}
					size_t idx = pathStr.find_last_of("/\\");
					std::string filename = pathStr.substr(idx == std::string::npos ? 0 : idx + 1);
					
					diffusePath = tryLoadTexture(filename);
					if (diffusePath.empty()) diffusePath = tryLoadTexture(pathStr);
				}
			}
		}

		if (diffusePath.empty() && !textureList[i]) {
			aiString aiMatName;
			material->Get(AI_MATKEY_NAME, aiMatName);
			std::string matName = aiMatName.C_Str();
			
			std::vector<std::string> guesses = {
				matName + "_BaseColor.png", matName + "_Diffuse.png", matName + "_Albedo.png",
				modelBaseName + "_BaseColor.png", modelBaseName + "_Diffuse.png", modelBaseName + "_Albedo.png",
				matName + ".png", matName + ".jpg", modelBaseName + ".png"
			};
			for (const auto& guess : guesses) {
				diffusePath = tryLoadTexture(guess);
				if (!diffusePath.empty()) {
					printf("[Assimp] Guessed Diffuse Texture: %s\n", diffusePath.c_str());
					break;
				}
			}
		}

		if (!diffusePath.empty() && !textureList[i])
		{
			diffuseFile[i] = requestTexture(diffusePath);

			// Robust Normal Map Detection
			size_t dotPos = diffusePath.rfind('.');
			if (dotPos != std::string::npos)
			{
				std::string base = diffusePath.substr(0, dotPos);
				std::string ext = diffusePath.substr(dotPos);
				std::string foundNormal = "";

				std::vector<std::string> suffixes = { "_normal", "_bump", "_n", "_norm", "_NM", "_BUMP", "_NORMAL", "_Normal" };
				for (const auto& s : suffixes) {
					std::string p = base + s + ext;
					FILE* f = nullptr;
					if (fopen_s(&f, p.c_str(), "r") == 0) { fclose(f); foundNormal = p; break; }
				}

				if (foundNormal.empty()) {
					size_t lastSlash = base.find_last_of("/\\");
					std::string dir = (lastSlash == std::string::npos) ? "" : base.substr(0, lastSlash + 1);
					std::string name = (lastSlash == std::string::npos) ? base : base.substr(lastSlash + 1);
					std::vector<std::string> prefixes = { "N_", "n_", "Normal_", "norm_" };
					for (const auto& pr : prefixes) {
						std::string p = dir + pr + name + ext;
						FILE* f = nullptr;
						if (fopen_s(&f, p.c_str(), "r") == 0) { fclose(f); foundNormal = p; break; }
					}
				}
				
				// Try replacing BaseColor with Normal
				if (foundNormal.empty()) {
					std::string replaced = base;
					size_t bcPos = replaced.find("_BaseColor");
					if (bcPos != std::string::npos) {
						replaced.replace(bcPos, 10, "_Normal");
						FILE* f = nullptr;
						if (fopen_s(&f, (replaced + ext).c_str(), "r") == 0) { fclose(f); foundNormal = replaced + ext; }
					}
				}

				if (!foundNormal.empty())
				{
					normalFile[i] = requestTexture(foundNormal);
				}
			}
		}


		// Load Normal/Bump Map from Assimp
		if (!normalFile[i])
		{
			// Check every possible type where a normal/bump map could be hiding in OBJ/MTL
			aiTextureType types[] = { aiTextureType_NORMALS, aiTextureType_HEIGHT, aiTextureType_DISPLACEMENT, aiTextureType_UNKNOWN };
			for (int t = 0; t < 4; t++)
			{
				if (material->GetTextureCount(types[t]))
				{
					aiString path;
					if (material->GetTexture(types[t], 0, &path) == aiReturn_SUCCESS)
					{
						// Try embedded texture first (GLB/GLTF)
						Texture* embNorm = tryLoadEmbedded(scene, path.C_Str());
						if (embNorm) {
							normalMapList[i] = embNorm;
							break;
						}

						std::string pathStr = std::string(path.data);
						// Strip OBJ flags like "-bm 0.001"
						size_t lastSpace = pathStr.find_last_of(' ');
						if (lastSpace != std::string::npos && pathStr.find('-') != std::string::npos) {
							std::string lastPart = pathStr.substr(lastSpace + 1);
							if (lastPart.find('.') != std::string::npos) pathStr = lastPart;
						}

						size_t idx = pathStr.find_last_of("/\\");
						std::string filename = pathStr.substr(idx == std::string::npos ? 0 : idx + 1);
						std::string nPath = directory + filename;
						FILE* testFile = nullptr;
						if (fopen_s(&testFile, nPath.c_str(), "r") != 0) {
							// Fallback: check if the path from Assimp was actually relative
							nPath = directory + pathStr;
							if (fopen_s(&testFile, nPath.c_str(), "r") != 0) {
								std::string foundNormal = FindTextureRecursively(filename);
								if (!foundNormal.empty()) {
									nPath = foundNormal;
									// dummy file open so logic below works
									fopen_s(&testFile, nPath.c_str(), "r");
								}
							}
						}

						if (testFile) {
							fclose(testFile);
							normalFile[i] = requestTexture(nPath);
							printf("[Assimp] Found Normal Map (%d) at: %s\n", (int)types[t], nPath.c_str());
							break;
						}
					}
				}
			}
		}

		Material* mat = new Material();
		
		aiColor3D diffuse(1.0f, 1.0f, 1.0f);
		if (material->Get(AI_MATKEY_COLOR_DIFFUSE, diffuse) == aiReturn_SUCCESS) {
			mat->SetColor(glm::vec3(diffuse.r, diffuse.g, diffuse.b));
		}
		
		aiColor3D ambient(1.0f, 1.0f, 1.0f);
		if (material->Get(AI_MATKEY_COLOR_AMBIENT, ambient) == aiReturn_SUCCESS) {
			mat->SetVec3("material.ambientColor", glm::vec3(ambient.r, ambient.g, ambient.b));
		}
		
		aiColor3D specular(1.0f, 1.0f, 1.0f);
		if (material->Get(AI_MATKEY_COLOR_SPECULAR, specular) == aiReturn_SUCCESS) {
			mat->SetVec3("material.specularColor", glm::vec3(specular.r, specular.g, specular.b));
		}
		
		float shininess = 32.0f;
		if (material->Get(AI_MATKEY_SHININESS, shininess) == aiReturn_SUCCESS) {
			mat->SetShininess(shininess);
		}
		
		float specIntensity = 0.5f;
		if (material->Get(AI_MATKEY_SHININESS_STRENGTH, specIntensity) == aiReturn_SUCCESS) {
			mat->SetSpecularIntensity(specIntensity);
		} else if (specular.r > 0 || specular.g > 0 || specular.b > 0) {
			mat->SetSpecularIntensity((specular.r + specular.g + specular.b) / 3.0f);
		}
		
		float opacity = 1.0f;
		if (material->Get(AI_MATKEY_OPACITY, opacity) == aiReturn_SUCCESS) {
			// Blender's OBJ exporter writes "d 0" when the transparency comes from the texture
			// alpha (map_d / alpha channel, e.g. grass and leaf cards). Taken literally the whole
			// object is invisible; the texture alpha already cuts it out in the shader's alpha
			// test, so render it as an opaque cutout instead. A textureless d 0 stays invisible.
			bool alphaFromTexture = textureList[i] != nullptr || diffuseFile[i] != 0 || material->GetTextureCount(aiTextureType_OPACITY) > 0;
			if (opacity <= 0.001f && alphaFromTexture) {
				opacity = 1.0f;
			}
			mat->SetAlpha(opacity);
		}

		materialList[i] = mat;
	}

	// Decoded on all cores and uploaded as they come, not all in one frame at the end
	const std::shared_ptr<StagingBuffer> staging = StagingBuffer::Current();
	std::vector<Texture*> loaded(requests.size() + 1, nullptr);	// (place 0: no file)
	ParallelLoad::Work work;
	work.load = [&](size_t i) { return requests[i].Load(staging.get()); };
	std::vector<size_t> decoded;
	work.finish = [&](size_t i) { decoded.push_back(i); };
	work.meanwhile = [&](size_t done) {
		// All that came meanwhile at once: the main thread may serve this only once per frame
		if (!decoded.empty()) GpuDispatch::Run([&] { for (size_t i : decoded) loaded[i + 1] = requests[i].Finish(); });
		decoded.clear();
		SetLoadProgress(0.5f + 0.5f * (float)done / (float)requests.size());
	};
	ParallelLoad::Run(requests.size(), work);

	for (size_t i = 0; i < materialList.size(); i++)
	{
		if (!textureList[i]) textureList[i] = loaded[diffuseFile[i]];
		if (!normalMapList[i]) normalMapList[i] = loaded[normalFile[i]];
		if (textureList[i]) materialList[i]->SetTexture("material.diffuseMap", textureList[i]);
		if (normalMapList[i]) materialList[i]->SetTexture("material.normalMap", normalMapList[i]);
	}
	SetLoadProgress(1.0f);
}


void Model::ClearModel()
{
	for (size_t i = 0; i < meshList.size(); i++)
	{
		if (meshList[i])
		{
			meshList[i]->Release(); // Use reference counting instead of direct delete
			meshList[i] = nullptr;
		}
	}
	meshList.clear();
	meshNames.clear();

	for (Texture* tex : embeddedTextures) delete tex;
	embeddedTextures.clear();
	textureList.clear();
	normalMapList.clear();

	for (size_t i = 0; i < materialList.size(); i++)
	{
		if (materialList[i])
		{
			delete materialList[i];
			materialList[i] = nullptr;
		}
	}
}

void Model::RenderModel(GLuint uniformUseNormalMap, GLuint uniformUseDiffuseTexture, GLuint uniformNormalMapSampler, GLuint uniformDiffuseTextureSampler)
{
	if (!isGPUReady) return;

	for (size_t i = 0; i < meshList.size(); i++)
	{
		unsigned int materialIndex = meshToTex[i];

		Texture* diffuse = (materialIndex < textureList.size()) ? textureList[materialIndex] : nullptr;
		if (diffuse)
		{
			glUniform1i(uniformUseDiffuseTexture, 1);
			glUniform1i(uniformDiffuseTextureSampler, 0); // Diffuse to Unit 0
			diffuse->UseTexture();
		}
		else
		{
			glUniform1i(uniformUseDiffuseTexture, 0);
		}

		if (materialIndex < normalMapList.size() && normalMapList[materialIndex])
		{
			glUniform1i(uniformUseNormalMap, 1);
			glUniform1i(uniformNormalMapSampler, 1); // Normal to Unit 1
			normalMapList[materialIndex]->UseNormalMap();
		}
		else
		{
			glUniform1i(uniformUseNormalMap, 0);
		}

		// Alpha-tested cards (grass, leaves) are single quads: draw both sides
		bool doubleSided = diffuse && diffuse->HasCutoutAlpha();
		GLboolean cullWasEnabled = doubleSided ? glIsEnabled(GL_CULL_FACE) : GL_FALSE;
		if (doubleSided) glDisable(GL_CULL_FACE);
		if (doubleSided) SetFoliageUniform(true);

		meshList[i]->RenderMesh();

		if (doubleSided) SetFoliageUniform(false);
		if (doubleSided && cullWasEnabled) glEnable(GL_CULL_FACE);
	}
}

void Model::RenderModelGeometryOnly()
{
	if (!isGPUReady) return;

	for (size_t i = 0; i < meshList.size(); i++)
	{
		meshList[i]->RenderMesh();
	}
}


Model::~Model()
{
}



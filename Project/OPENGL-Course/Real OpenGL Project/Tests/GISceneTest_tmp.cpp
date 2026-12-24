#ifdef RUN_UNIT_TESTS
#define _CRT_SECURE_NO_WARNINGS
// Temporary test (not part of the repo): two frames of a real scene a moment apart
#include "External Libs/doctest.h"
#include "External Libs/nlohmann/json.hpp"
#include "Scene/SceneManager.h"
#include "Scene/SceneSerializer.h"
#include "Scene/GameObject.h"
#include "Rendering/Renderer.h"
#include "Rendering/Texture.h"
#include "Rendering/Material.h"
#include "Rendering/TemporalAA.h"
#include "Rendering/GlobalIllumination.h"
#include "Rendering/CloudShadows.h"
#include "Rendering/CloudVolume.h"
#include "Rendering/VolumetricFog.h"
#include "Rendering/PostProcess.h"
#include "Rendering/AmbientOcclusion.h"
#include "Rendering/PlanarReflection.h"
#include "Rendering/SkyPass.h"
#include "Lighting/DirectionalLight.h"
#include "Lighting/PointLight.h"
#include "Lighting/SpotLight.h"
#include "Core/Camera.h"
#include "Rendering/Shader.h"
#include "Procedural/ChunkWorld.h"
#include "Editor/DebugOverlay.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#pragma comment(lib, "dbghelp.lib")
// Access violations print their stack (symbols from the pdb): a crash on a worker is otherwise silent
static LONG CALLBACK GIS_CrashStack(EXCEPTION_POINTERS* ep)
{
	if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
	static bool init = false;
	HANDLE proc = GetCurrentProcess();
	if (!init) { SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME); SymInitialize(proc, nullptr, TRUE); init = true; }
	void* frames[48];
	USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
	printf("[CRASH] access violation at %p (thread %lu)", ep->ExceptionRecord->ExceptionAddress, GetCurrentThreadId()); printf("%c", 10);
	char buf[sizeof(SYMBOL_INFO) + 256]; SYMBOL_INFO* sym = (SYMBOL_INFO*)buf;
	for (USHORT i = 0; i < n; i++) {
		sym->SizeOfStruct = sizeof(SYMBOL_INFO); sym->MaxNameLen = 255;
		DWORD64 disp = 0; IMAGEHLP_LINE64 line{}; line.SizeOfStruct = sizeof(line); DWORD ld = 0;
		const char* name = SymFromAddr(proc, (DWORD64)frames[i], &disp, sym) ? sym->Name : "?";
		if (SymGetLineFromAddr64(proc, (DWORD64)frames[i], &ld, &line)) printf("[CRASH]   %s  %s:%lu", name, line.FileName, line.LineNumber);
		else printf("[CRASH]   %s", name);
		printf("%c", 10);
	}
	fflush(stdout);
	return EXCEPTION_CONTINUE_SEARCH;
}

#include "Core/GpuDispatch.h"
#include <chrono>
#include <glm/gtc/type_ptr.hpp>
#include "GraphicsSettings.h"
#include "CommonValues.h"
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>
#include <map>
#include <algorithm>

static void SavePFM(const char* path, const std::vector<float>& rgb, int w, int h)
{
	FILE* fp = fopen(path, "wb"); fprintf(fp, "PF\n%d %d\n-1.0\n", w, h);
	fwrite(rgb.data(), 4, rgb.size(), fp); fclose(fp);
}

TEST_CASE("GI scenes")
{
	if (getenv("GI_GPUPRIO")) { typedef long (WINAPI *Fn)(HANDLE, int); if (Fn fn = (Fn)GetProcAddress(LoadLibraryA("gdi32.dll"), "D3DKMTSetProcessSchedulingPriorityClass")) printf("[GIS] load: GPU priority: %ld\n", fn(GetCurrentProcess(), 4)); }
	GpuDispatch::SetMainThread();	// As the app does: GL work of other threads comes to this one
	if (!getenv("GI_BUFFERED")) setvbuf(stdout, nullptr, _IONBF, 0);
	const char* scenePath = getenv("GI_SCENE");
	const char* outDir = getenv("GI_OUT");
	if (!scenePath || !outDir) return;
	const char* tag = getenv("GI_TAG") ? getenv("GI_TAG") : "scene";
	int W = 1280, H = 720;
	if (const char* size = getenv("GI_SIZE")) sscanf(size, "%d %d", &W, &H);

	GraphicsSettings gs;
	const bool full = getenv("GI_FULL") != nullptr;	// The engine's whole frame, with every setting of its own
	if (full) {
		std::ifstream f(getenv("GI_SETTINGS") ? getenv("GI_SETTINGS") : "graphics_settings.json");
		nlohmann::json j;
		REQUIRE(f.is_open());
		f >> j;
#include "GISettings_tmp.inl"
		if (const char* o = getenv("GI_ATMO")) sscanf(o, "%f %f %f", &gs.atmosphereVisibility, &gs.aerialPerspectiveScale, &gs.skyIntensity);
		if (getenv("GI_NOATMO")) gs.physicalAtmosphere = false;
		if (const char* c = getenv("GI_CLOUDS")) sscanf(c, "%f %f", &gs.cloudsDensity, &gs.cloudsLayer);
		if (getenv("GI_NOGODRAYS")) gs.godraysEnabled = false;
		if (getenv("GI_NOFOG")) gs.volumetricFogEnabled = false;
	} else {
		std::ifstream f("graphics_settings.json");
		nlohmann::json j;
		if (f.is_open()) f >> j;
		auto B = [&](const char* k, bool& v) { if (j.contains(k)) v = j[k]; };
		auto F = [&](const char* k, float& v) { if (j.contains(k)) v = j[k]; };
		B("volumetricSkyEnabled", gs.volumetricSkyEnabled);
		B("impostors", gs.impostors);
		F("shadowDistance", gs.shadowDistance);
		F("renderDistance", gs.renderDistance);
		F("detailDistance", gs.detailDistance);
		F("detailDensity", gs.detailDensity);
		F("waterDetail", gs.waterDetail);
		B("physicalAtmosphere", gs.physicalAtmosphere); F("atmosphereVisibility", gs.atmosphereVisibility);
		F("aerialPerspectiveScale", gs.aerialPerspectiveScale); F("skyIntensity", gs.skyIntensity);
		if (const char* o = getenv("GI_ATMO")) sscanf(o, "%f %f %f", &gs.atmosphereVisibility, &gs.aerialPerspectiveScale, &gs.skyIntensity);
		if (getenv("GI_NOATMO")) gs.physicalAtmosphere = false;
		F("cloudsDensity", gs.cloudsDensity); F("cloudsLayer", gs.cloudsLayer);
		if (const char* c = getenv("GI_CLOUDS")) sscanf(c, "%f %f", &gs.cloudsDensity, &gs.cloudsLayer); F("cloudsSharpness", gs.cloudsSharpness); F("cloudsSpeed", gs.cloudsSpeed);
		B("cloudsEnabled", gs.cloudsEnabled);
		auto V = [&](const char* k, glm::vec3& v) { if (j.contains(k)) v = glm::vec3(j[k][0], j[k][1], j[k][2]); };
		V("zenithDay", gs.zenithDay); V("horizonDay", gs.horizonDay); V("zenithSunset", gs.zenithSunset);
		V("horizonSunset", gs.horizonSunset); V("zenithNight", gs.zenithNight); V("horizonNight", gs.horizonNight);
	}
	InstancedGroup::foliageDepthPrepass = getenv("GI_NOPREPASS") == nullptr;
	gs.enableOcclusionCulling = getenv("GI_OCCLUSION") != nullptr;

	Renderer renderer;
	renderer.Init();
	renderer.LoadSkybox({ "Assets/Textures/Skybox_Cute/px.png", "Assets/Textures/Skybox_Cute/nx.png", "Assets/Textures/Skybox_Cute/py.png",
		"Assets/Textures/Skybox_Cute/ny.png", "Assets/Textures/Skybox_Cute/pz.png", "Assets/Textures/Skybox_Cute/nz.png" });
	SceneManager scene;
	scene.SetMainShader(&renderer.GetMainShader());
	scene.SetGraphicsSettings(&gs);
	Texture plain("Assets/Textures/plain.png");
	plain.LoadTexture();
	Material mat(0.1f, 32.0f);
	scene.SetDefaultResources(&plain, &mat);
	DirectionalLight light(2048, 2048, 1.0f, 1.0f, 1.0f, 0.4f, 0.6f, -20.0f, -5.0f, 7.0f);
	PointLight pointLights[MAX_POINT_LIGHTS];
	SpotLight spotLights[MAX_SPOT_LIGHTS];
	unsigned int pc = 0, sc = 0;
	Camera camera(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), -90.0f, 0.0f, 5.0f, 0.5f);
	SceneProgressCallback loadLog;
	std::string loadStage; double loadStart = glfwGetTime(), stageStart = loadStart; int loadCalls = 0;
	if (getenv("GI_LOADTIMES")) loadLog = [&](float, float, const std::string& msg) {	// When each stage of the load starts
		loadCalls++;
		std::string stage = msg.substr(0, msg.find('('));
		if (stage == loadStage) return;
		if (!loadStage.empty()) printf("[GIS] load: %7.0f ms  %s\n", (glfwGetTime() - stageStart) * 1000.0, loadStage.c_str());
		loadStage = stage; stageStart = glfwGetTime();
	};
	REQUIRE(SceneSerializer::LoadScene(scenePath, scene, light, pointLights, pc, spotLights, sc, &plain, &mat, &camera, loadLog));
	if (loadLog) {
		loadLog(100.0f, 0.0f, "done");
		double cpuDone = glfwGetTime();
		glFinish();
		PROCESS_MEMORY_COUNTERS pmc{}; GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
		printf("[GIS] load: %.0f ms in all + %.0f ms GPU, %d progress updates, memory %.0f MB (peak %.0f MB)\n", (cpuDone - loadStart) * 1000.0, (glfwGetTime() - cpuDone) * 1000.0, loadCalls, pmc.WorkingSetSize / 1048576.0, pmc.PeakWorkingSetSize / 1048576.0);
	}
	auto VerifyMeshes = [&](const char* when) {	// What the GPU got against what the files say
		int wrong = 0, checked = 0;
		for (GameObject* o : scene.GetObjects()) {
			const MeshData& d = o->GetCPUMeshData();
			if (d.vertices.empty() || !o->GetMesh()) continue;
			std::vector<GLfloat> v(d.vertices.size()); std::vector<unsigned int> ix(d.indices.size());
			GLint sv = 0, si = 0; glGetNamedBufferParameteriv(o->GetMesh()->GetVBO(), GL_BUFFER_SIZE, &sv); glGetNamedBufferParameteriv(o->GetMesh()->GetIBO(), GL_BUFFER_SIZE, &si);
			glGetNamedBufferSubData(o->GetMesh()->GetVBO(), 0, v.size() * 4, v.data()); glGetNamedBufferSubData(o->GetMesh()->GetIBO(), 0, ix.size() * 4, ix.data());
			size_t dv = 0, fv = v.size(), di = 0; for (size_t q = 0; q < v.size(); q++) if (memcmp(&v[q], &d.vertices[q], 4)) { dv++; if (fv == v.size()) fv = q; }
			for (size_t q = 0; q < ix.size(); q++) di += ix[q] != d.indices[q];
			checked++;
			if (dv || di || sv != (GLint)v.size() * 4 || si != (GLint)ix.size() * 4) { wrong++; size_t lv = 0; for (size_t q = 0; q < v.size(); q++) if (memcmp(&v[q], &d.vertices[q], 4)) lv = q; printf("[GIS] load: verify: last wrong float %zu, there: ", lv); for (size_t q = fv; q < fv + 6 && q < v.size(); q++) { unsigned u; memcpy(&u, &v[q], 4); printf("%08x (%g, should be %g) ", u, v[q], d.vertices[q]); } printf("\n"); if (wrong < 12) printf("[GIS] load: verify: '%s' %.1f MB: %zu of %zu vertex floats (first %zu), %zu of %zu indices differ; sizes %d %d\n", o->GetName().c_str(), (sv + si) / 1048576.0, dv, v.size(), fv, di, ix.size(), sv, si); }
		}
		printf("[GIS] load: verify %s: %d of %d meshes wrong on the GPU\n", when, wrong, checked);
	};
	if (getenv("GI_VERIFYMESH")) VerifyMeshes("after the load");
	if (const char* model = getenv("GI_IMPORT")) {	// Drops a model file into the scene, as the editor does
		double t = glfwGetTime();
		scene.InstantiateModel(model, glm::vec3(0.0f));
		double done = glfwGetTime(); glFinish();
		int same = 0, compared = 0;	// The scene has the same parts, baked when it was made
		const auto& all = scene.GetObjects();
		for (size_t i = 0; i < all.size(); i++) for (size_t k = i + 1; k < all.size(); k++) {
			if (all[i]->GetName().rfind("Batch_") == std::string::npos || all[k]->GetName().rfind("Batch_") == std::string::npos || all[i]->GetName().substr(all[i]->GetName().rfind("Batch_")) != all[k]->GetName().substr(all[k]->GetName().rfind("Batch_")) || all[i]->GetCPUMeshData().vertices.empty() || all[k]->GetCPUMeshData().vertices.empty()) continue;
			const MeshData& x = all[i]->GetCPUMeshData(); const MeshData& y = all[k]->GetCPUMeshData();
			glm::vec3 a0, a1, b0, b1; if (all[i]->GetMesh()) all[i]->GetMesh()->GetBounds(a0, a1); if (all[k]->GetMesh()) all[k]->GetMesh()->GetBounds(b0, b1);
			compared++; same += x.vertices.size() == y.vertices.size() && !memcmp(x.vertices.data(), y.vertices.data(), x.vertices.size() * 4) && x.indices == y.indices && a0 == b0 && a1 == b1;
		}
		printf("[GIS] load: import: %d of %d parts equal to the baked ones\n", same, compared);
		printf("[GIS] load: import %.0f ms + %.0f ms GPU, %d objects\n", (done - t) * 1000.0, (glfwGetTime() - done) * 1000.0, (int)scene.GetObjects().size());
	}
	for (int again = getenv("GI_RELOAD") ? atoi(getenv("GI_RELOAD")) : 0; again > 0; again--) {	// Opened again in the same session
		GLint before[4] = {}, after[4] = {};
		if (GLEW_NVX_gpu_memory_info || GLEW_ATI_meminfo) glGetIntegerv(GL_TEXTURE_FREE_MEMORY_ATI, before);
		double t = glfwGetTime();
		REQUIRE(SceneSerializer::LoadScene(scenePath, scene, light, pointLights, pc, spotLights, sc, &plain, &mat, &camera));
		double done = glfwGetTime(); glFinish();
		if (GLEW_NVX_gpu_memory_info || GLEW_ATI_meminfo) glGetIntegerv(GL_TEXTURE_FREE_MEMORY_ATI, after);
		printf("[GIS] load: again %.0f ms + %.0f ms GPU, video memory %+d MB\n", (done - t) * 1000.0, (glfwGetTime() - done) * 1000.0, (before[0] - after[0]) / 1024);
	}
	if (const char* sun = getenv("GI_SUN")) {	// "elevation azimuth" in degrees: the direction toward the sun
		float el, az; sscanf(sun, "%f %f", &el, &az);
		glm::vec3 to(std::cos(glm::radians(el)) * std::cos(glm::radians(az)), std::sin(glm::radians(el)), std::cos(glm::radians(el)) * std::sin(glm::radians(az)));
		light.SetDirection(-to);
	}
	if (const char* sc = getenv("GI_SUNCOLOR")) { glm::vec3& c = *light.GetColourPtr(); sscanf(sc, "%f %f %f", &c.x, &c.y, &c.z); }
	if (const char* li = getenv("GI_LIGHT")) {	// "ambient diffuse r g b": the sun's intensities and colour
		glm::vec3& c = *light.GetColourPtr();
		sscanf(li, "%f %f %f %f %f", light.GetAmbientIntensityPtr(), light.GetDiffuseIntensityPtr(), &c.x, &c.y, &c.z);
	}
	if (const char* ex = getenv("GI_EXEC")) {
		double tp = glfwGetTime();
		scene.ExecutePipeline(&plain, &mat);
		printf("[GIS] pipeline %.1f s\n", glfwGetTime() - tp);
		for (auto& tab : scene.GetGraphTabs())
			for (GraphNode* n : tab.graph->GetNodes()) {
				if (n->status.ms > 200.0) printf("[GIS]   %s / %s: %.2f s\n", tab.name.c_str(), n->title.c_str(), n->status.ms / 1000.0);
				if (n->status.info.find("rivers:") != std::string::npos) printf("[GIS] river node: %s\n", n->status.info.c_str());
			}
		if (GameObject* t = scene.FindObject("Plane"))
			printf("[GIS] terrain: %zu vertices, %zu triangles\n", t->GetCPUMeshData().vertices.size() / 14, t->GetCPUMeshData().indices.size() / 3);
		if (std::string(ex) == "only") return;
	}
	if (const char* save = getenv("GI_SAVESCENE")) {	// The scene with its generated meshes and instances, as the editor saves it
		CHECK(SceneSerializer::SaveScene(save, scene, &camera));
		printf("[GIS] saved %s\n", save);
		if (!getenv("GI_CAMS")) return;
	}
	if (getenv("GI_LISTWATER")) {
		for (auto& o : scene.GetObjects()) {
			Material* mm = o->GetMaterial();
			if (!mm || !mm->GetShader()) continue;
			const std::string& vp = mm->GetShader()->GetVertexPath();
			if (vp.find("river.vert") == std::string::npos && vp.find("water.vert") == std::string::npos) continue;
			glm::vec3 b0, b1; o->GetWorldBounds(b0, b1);
			printf("[GIS] water %s: (%.0f %.0f %.0f) - (%.0f %.0f %.0f)\n", o->GetName().c_str(), b0.x, b0.y, b0.z, b1.x, b1.y, b1.z);
			const auto& v = o->GetCPUMeshData().vertices;
			size_t n = v.size() / 14;
			glm::mat4 m = o->GetWorldMatrix();
			for (int s = 0; s < 16 && n; s++) {
				size_t i = (n * s / 16) * 14;
				glm::vec4 w = m * glm::vec4(v[i], v[i + 1], v[i + 2], 1.0f);
				printf("[GIS]   %.0f %.0f %.0f\n", w.x, w.y, w.z);
			}
		}
		return;
	}
	if (const char* name = getenv("GI_DUMPTERRAIN")) {	// The generated terrain: x, y, z per vertex
		GameObject* t = scene.FindObject(name);
		REQUIRE(t != nullptr);
		const auto& v = t->GetCPUMeshData().vertices;
		glm::mat4 m = t->GetWorldMatrix();
		std::vector<float> xyz;
		for (size_t i = 0; i + 13 < v.size(); i += 14) {
			glm::vec4 w = m * glm::vec4(v[i], v[i + 1], v[i + 2], 1.0f);
			xyz.push_back(w.x); xyz.push_back(w.y); xyz.push_back(w.z);
		}
		char path[512]; snprintf(path, sizeof(path), "%s/%s_terrain.bin", outDir, tag);
		FILE* fp = fopen(path, "wb"); fwrite(xyz.data(), 4, xyz.size(), fp); fclose(fp);
		printf("[GIS] %s: terrain dumped (%zu vertices)\n", tag, xyz.size() / 3);
		// The river surface: x, z, u (across the channel), y, v per vertex
		if (GameObject* r = scene.FindObject("River_Water_467")) {
			const auto& rv = r->GetCPUMeshData().vertices;
			glm::mat4 rm = r->GetWorldMatrix();
			std::vector<float> xzu;
			for (size_t i = 0; i + 13 < rv.size(); i += 14) {
				glm::vec4 w = rm * glm::vec4(rv[i], rv[i + 1], rv[i + 2], 1.0f);
				xzu.push_back(w.x); xzu.push_back(w.z); xzu.push_back(rv[i + 3]); xzu.push_back(w.y); xzu.push_back(rv[i + 4]);
			}
			snprintf(path, sizeof(path), "%s/%s_river.bin", outDir, tag);
			fp = fopen(path, "wb"); fwrite(xzu.data(), 4, xzu.size(), fp); fclose(fp);
		}
		if (GameObject* r = scene.FindObject("Lake_Water_467")) {	// The lakes' triangles: x, z, y per corner
			const auto& rv = r->GetCPUMeshData().vertices; const auto& ri = r->GetCPUMeshData().indices;
			glm::mat4 rm = r->GetWorldMatrix();
			std::vector<float> xzy;
			for (auto i : ri) { glm::vec4 w = rm * glm::vec4(rv[i * 14], rv[i * 14 + 1], rv[i * 14 + 2], 1.0f); xzy.push_back(w.x); xzy.push_back(w.z); xzy.push_back(w.y); }
			snprintf(path, sizeof(path), "%s/%s_lake.bin", outDir, tag);
			fp = fopen(path, "wb"); fwrite(xzy.data(), 4, xzy.size(), fp); fclose(fp);
		}
		if (!getenv("GI_CAMS")) return;
	}
	if (const char* layerStr = getenv("GI_MASKTEST")) {	// Layer N hidden west of x = 20 (mask check)
		GameObject* t = scene.FindObject("Plane");
		REQUIRE(t != nullptr);
		glm::vec3 bmin, bmax; t->GetWorldBounds(bmin, bmax);
		float size = std::max(bmax.x - bmin.x, bmax.z - bmin.z);
		const int res = 256;
		std::vector<float> m((size_t)res * res);
		for (int k = 0; k < res; k++) for (int i = 0; i < res; i++) m[(size_t)k * res + i] = (bmin.x + i * size / (res - 1)) > 20.0f ? 1.0f : 0.0f;
		t->SetLayerMask(atoi(layerStr), m, res, bmin, size);
	}
	glm::vec3 camPos = camera.getCameraPosition();
	glm::mat4 view = camera.calculateViewMatrix();
	if (const char* s = getenv("GI_CAM")) {
		float x, y, z, yaw, pitch; sscanf(s, "%f %f %f %f %f", &x, &y, &z, &yaw, &pitch);
		Camera c(glm::vec3(x, y, z), glm::vec3(0.0f, 1.0f, 0.0f), yaw, pitch, 5.0f, 0.5f);
		camPos = c.getCameraPosition();
		view = c.calculateViewMatrix();
	}
	glm::mat4 proj = glm::perspective(glm::radians(60.0f), (float)W / H, 0.1f, 20000.0f);

	GLuint fbo, col, dep, refraction;
	glGenFramebuffers(1, &fbo); glGenTextures(1, &col); glGenTextures(1, &dep); glGenTextures(1, &refraction);
	glBindTexture(GL_TEXTURE_2D, col); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, W, H, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glBindTexture(GL_TEXTURE_2D, dep); glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, W, H, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glBindTexture(GL_TEXTURE_2D, refraction); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, W, H, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, col, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, dep, 0);
	REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

	GLuint cloudUbo; glGenBuffers(1, &cloudUbo);
	std::vector<char> zeros(20000, 0);
	glBindBuffer(GL_UNIFORM_BUFFER, cloudUbo); glBufferData(GL_UNIFORM_BUFFER, zeros.size(), zeros.data(), GL_STATIC_DRAW);
	glBindBufferBase(GL_UNIFORM_BUFFER, CLOUD_SHADOW_UBO_BINDING, cloudUbo);

	// The sky behind the scene (Application's full-screen sky pass, at full resolution, no history)
	CloudVolume clouds; clouds.Init();
	renderer.SetClouds(&clouds);
	Shader skyShader; skyShader.CreateFromFiles("Assets/Shaders/volumetric_sky.vert", "Assets/Shaders/volumetric_sky.frag");
	GLuint quadVAO, quadVBO;
	{
		float qv[] = { -1, 1, 0, 0, 1, -1, -1, 0, 0, 0, 1, 1, 0, 1, 1, 1, -1, 0, 1, 0 };
		glGenVertexArrays(1, &quadVAO); glGenBuffers(1, &quadVBO); glBindVertexArray(quadVAO); glBindBuffer(GL_ARRAY_BUFFER, quadVBO);
		glBufferData(GL_ARRAY_BUFFER, sizeof(qv), qv, GL_STATIC_DRAW);
		glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
		glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(3 * sizeof(float)));
		glBindVertexArray(0);
	}
	int skyFrame = 0;
	float simTime = 100.0f;
	auto SkyUniforms = [&]() {
		skyShader.UseShader();
		GLuint id = skyShader.GetShaderID();
		glm::mat4 invProj = glm::inverse(proj), invView = glm::inverse(view);
		glUniformMatrix4fv(glGetUniformLocation(id, "invProjection"), 1, GL_FALSE, glm::value_ptr(invProj));
		glUniformMatrix4fv(glGetUniformLocation(id, "invView"), 1, GL_FALSE, glm::value_ptr(invView));
		glm::vec3 toSun = -glm::normalize(*light.GetDirectionPtr());
		glUniform3fv(glGetUniformLocation(id, "sunDir"), 1, glm::value_ptr(toSun));
		glUniform3fv(glGetUniformLocation(id, "sunColor"), 1, glm::value_ptr(*light.GetColourPtr()));
		glUniform1i(glGetUniformLocation(id, "jitterFrame"), skyFrame++);
		glUniform1i(glGetUniformLocation(id, "cloudsEnabled"), gs.cloudsEnabled ? 1 : 0);
		glUniform3fv(glGetUniformLocation(id, "zenithDay"), 1, glm::value_ptr(gs.zenithDay));
		glUniform3fv(glGetUniformLocation(id, "horizonDay"), 1, glm::value_ptr(gs.horizonDay));
		glUniform3fv(glGetUniformLocation(id, "zenithSunset"), 1, glm::value_ptr(gs.zenithSunset));
		glUniform3fv(glGetUniformLocation(id, "horizonSunset"), 1, glm::value_ptr(gs.horizonSunset));
		glUniform3fv(glGetUniformLocation(id, "zenithNight"), 1, glm::value_ptr(gs.zenithNight));
		glUniform3fv(glGetUniformLocation(id, "horizonNight"), 1, glm::value_ptr(gs.horizonNight));
		glUniform1i(glGetUniformLocation(id, "physicalAtmosphere"), gs.physicalAtmosphere ? 1 : 0);
		glUniform3fv(glGetUniformLocation(id, "cameraWorldPos"), 1, glm::value_ptr(camPos));
		renderer.GetAtmosphere().Bind(id);
		clouds.Bind(id, gs, simTime);
	};
	auto Quad = [&]() { glBindVertexArray(quadVAO); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glBindVertexArray(0); };
	auto DrawSky = [&]() {
		SkyUniforms();
		glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDepthMask(GL_FALSE);
		Quad();
		glDepthMask(GL_TRUE); glEnable(GL_DEPTH_TEST);
	};
	TemporalAA taa; taa.Init();
	GlobalIllumination gi; gi.Init();

	// ---- The engine's whole frame (GI_FULL): Application's passes in its order, down to the
	// tone-mapped viewport. Fixed time step, so two runs go through the same clouds and fog.
	CloudShadowMap cloudShadows; AmbientOcclusion ao; VolumetricFog fog; PostProcess post;
	Shader godray;
	SkyPass viewSky;
	GLuint lastHdr = 0;
	if (full) {
		cloudShadows.Init(); ao.Init(); post.Init();
		viewSky.Init();
		godray.CreateFromFiles("Assets/Shaders/godrays.vert", "Assets/Shaders/godrays.frag");
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	}
	// Application::RenderSky
	auto SkyBinder = [&](const glm::mat4& invProj, const glm::mat4& invView, int frame) {
		SkyUniforms();
		GLuint id = skyShader.GetShaderID();
		glUniformMatrix4fv(glGetUniformLocation(id, "invProjection"), 1, GL_FALSE, glm::value_ptr(invProj));
		glUniformMatrix4fv(glGetUniformLocation(id, "invView"), 1, GL_FALSE, glm::value_ptr(invView));
		glUniform3fv(glGetUniformLocation(id, "cameraWorldPos"), 1, glm::value_ptr(glm::vec3(invView[3])));
		glUniform1i(glGetUniformLocation(id, "jitterFrame"), frame);
	};
	auto FullSky = [&]() {
		SkyPass::Celestial celestial;
		if (gs.physicalAtmosphere) {
			celestial.atmosphere = &renderer.GetAtmosphere();
			celestial.toSun = -glm::normalize(*light.GetDirectionPtr());
			celestial.cameraPos = camPos;
			celestial.time = simTime;
			celestial.sunSize = gs.sunSize; celestial.sunGlow = gs.sunGlow;
		}
		viewSky.Render(fbo, W, H, proj, view, SkyBinder, celestial, renderer.GetWind().GetCloudDrift(), Quad);
	};
	// The app's planar reflection (Rendering/PlanarReflection.h), at 960x540
	PlanarReflection mirror; SkyPass mirrorSky;
	const int RW = W * 3 / 4, RH = H * 3 / 4;
	if (full) mirrorSky.Init();
	// GI_PROFILE=N: GPU and CPU time of every pass over N frames, after a view has settled. Timestamps
	// read a few frames later: the measured frames overlap like the application's
	struct ProfFrame { std::vector<std::pair<const char*, GLuint>> marks; std::vector<double> cpu; };
	std::vector<ProfFrame> profFrames; bool profiling = false;
	std::vector<GLuint> profPool;
	auto Mark = [&](const char* name) {
		if (!profiling) return;
		if (profPool.empty()) { profPool.resize(256); glGenQueries(256, profPool.data()); }
		GLuint query = profPool.back(); profPool.pop_back();
		glQueryCounter(query, GL_TIMESTAMP);
		profFrames.back().marks.push_back({ name, query });
		profFrames.back().cpu.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count());
	};
	bool noMirror = getenv("GI_NOPLANAR") != nullptr;
	float timeScale = 1.0f;	// 0: the world stands still (GI_FREEZE), what still changes is noise
	auto FullFrame = [&]() {
		const float dt = timeScale / 60.0f;
		if (profiling) profFrames.push_back({});
		Mark("start");
		simTime += dt;
		glfwSetTime(simTime);	// The renderer's clock (water, wind) runs at the fixed step too
		scene.UpdateImpostors(&gs);
		renderer.SetFrameTime(simTime);
		renderer.UpdateWind(&gs, dt);
		glm::mat4 sceneProj = taa.BeginFrame(proj, view, W, H, gs.taaEnabled, fbo);
		Mark("setup");
		renderer.DirectionalShadowMapPass(&light, scene, camPos, proj, view, 0.1f, gs.shadowDistance, &gs);
		glm::vec3 toSun = -glm::normalize(*light.GetDirectionPtr());
		Mark("shadow maps");
		cloudShadows.Update(camPos, toSun, gs, clouds, simTime, Quad);
		renderer.UpdateAtmosphere(&gs, light, camPos);
		Mark("cloud shadows + atmosphere");
		gi.Update(scene, camPos, view, light, pointLights, pc, spotLights, sc, gs, renderer.GetCullShaderID(),
			gs.volumetricSkyEnabled ? renderer.GetProceduralSkyTextureID() : renderer.GetSkybox().GetTextureID());
		Mark("global illumination");
		const bool mirrorOn = mirror.Update(scene, camPos, proj, view, dt) && !noMirror;
		scene.ClearPlanarReflection();
		Mark("find water plane");
		if (mirrorOn) {
			mirror.Render(scene, proj, view, RW, RH, Quad,
				[&](GLuint target, int w, int h, const glm::mat4& p, const glm::mat4& v) {
					if (!gs.volumetricSkyEnabled) return;
					mirrorSky.Render(target, w, h, p, v, SkyBinder, SkyPass::Celestial{}, renderer.GetWind().GetCloudDrift(), Quad);
					Mark("reflection: sky");
				},
				[&](const glm::mat4& p, int w, int h) {
					renderer.ReflectionPass(p, view, camPos, scene, light, pointLights, pc, spotLights, sc, w, h, mirror.GetPlane(), &gs);
					Mark("reflection: scene");
				});
			if (getenv("GI_DUMPREFL") && outDir) {	// The mirror's own image and depth
				std::vector<float> c((size_t)RW * RH * 3), d((size_t)RW * RH), d3((size_t)RW * RH * 3);
				glBindTexture(GL_TEXTURE_2D, mirror.GetColour()); glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_FLOAT, c.data());
				glBindTexture(GL_TEXTURE_2D, mirror.GetDepth()); glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, d.data());
				glBindTexture(GL_TEXTURE_2D, 0);
				for (size_t i = 0; i < d.size(); i++) d3[i * 3] = d3[i * 3 + 1] = d3[i * 3 + 2] = d[i];
				char pn[512];
				snprintf(pn, sizeof(pn), "%s/%s_refl.pfm", outDir, tag); SavePFM(pn, c, RW, RH);
				snprintf(pn, sizeof(pn), "%s/%s_refldepth.pfm", outDir, tag); SavePFM(pn, d3, RW, RH);
			}
		} else { mirrorSky.InvalidateHistory(); }
		Mark("reflection: mips");
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glViewport(0, 0, W, H);
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		if (gs.volumetricSkyEnabled) FullSky();
		Mark("sky");
		renderer.RenderPass(sceneProj, view, camPos, scene, light, pointLights, pc, spotLights, sc, W, H, dep, mirrorOn ? mirror.GetColour() : 0, refraction, nullptr, &gs);
		Mark("scene");
		if (gs.aoEnabled) ao.Render(fbo, dep, W, H, proj, gs, Quad);
		Mark("ambient occlusion");
		if (Renderer::AtmosphereLit(&gs)) {
			glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, W, H);
			renderer.GetAtmosphere().ApplyAerialPerspective(dep, proj, view, camPos, gs);
		}
		Mark("aerial perspective");
		if (gs.volumetricFogEnabled) {
			glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, W, H);
			fog.Render(proj, view, camPos, light, dep, W, H, gs, simTime);
		}
		Mark("fog");
		if (gs.godraysEnabled) {	// Application's god ray pass, as it is there
			glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, W, H);
			glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE);
			godray.UseShader();
			GLuint g = godray.GetShaderID();
			glm::mat4 invProj = glm::inverse(proj), invView = glm::inverse(view);
			glUniformMatrix4fv(glGetUniformLocation(g, "projection"), 1, GL_FALSE, glm::value_ptr(proj));
			glUniformMatrix4fv(glGetUniformLocation(g, "view"), 1, GL_FALSE, glm::value_ptr(view));
			glUniformMatrix4fv(glGetUniformLocation(g, "invProjection"), 1, GL_FALSE, glm::value_ptr(invProj));
			glUniformMatrix4fv(glGetUniformLocation(g, "invView"), 1, GL_FALSE, glm::value_ptr(invView));
			glUniform3fv(glGetUniformLocation(g, "sunDir"), 1, glm::value_ptr(toSun));
			glm::vec3 godraySun = light.GetRenderColour();
			glUniform3fv(glGetUniformLocation(g, "sunColor"), 1, glm::value_ptr(godraySun));
			glUniform1i(glGetUniformLocation(g, "skyDrawsSun"), gs.volumetricSkyEnabled && gs.skyboxType == SkyboxType::Atmospheric && gs.physicalAtmosphere ? 1 : 0);
			float sunIntensity = *light.GetAmbientIntensityPtr() + *light.GetDiffuseIntensityPtr();
			glUniform1f(glGetUniformLocation(g, "exposure"), sunIntensity * 0.036f);
			glUniform1f(glGetUniformLocation(g, "decay"), gs.godraysDecay);
			glUniform1f(glGetUniformLocation(g, "density"), gs.godraysDensity);
			glUniform1f(glGetUniformLocation(g, "weight"), sunIntensity * 0.014f);
			glUniform1f(glGetUniformLocation(g, "sunRays"), gs.sunRays); glUniform1f(glGetUniformLocation(g, "sunSize"), gs.sunSize);
			glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, dep); glUniform1i(glGetUniformLocation(g, "depthMap"), 0);
			bool cloudMask = gs.volumetricSkyEnabled && gs.cloudsEnabled && gs.skyboxType == SkyboxType::Atmospheric && viewSky.GetTexture() != 0;
			glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, cloudMask ? viewSky.GetTexture() : 0);
			glUniform1i(glGetUniformLocation(g, "cloudMask"), 1);
			glUniform1i(glGetUniformLocation(g, "useCloudMask"), cloudMask ? 1 : 0);
			glActiveTexture(GL_TEXTURE0);
			Quad();
			glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
		}
		Mark("god rays");
		GLuint hdr = 0;
		if (gs.taaEnabled) hdr = taa.Resolve(col, dep, W, H, Quad);
		Mark("taa");
		post.SetExtraExposure(renderer.GetAtmosphereExposure());
		post.Apply(hdr, col, fbo, W, H, gs, dt, hdr ? gs.taaSharpness : 0.0f, Quad);
		Mark("post");
		lastHdr = hdr ? hdr : post.GetScratch();
	};
	auto Profile = [&](const char* name, int frames) {
		profFrames.clear(); profiling = true;
		auto t0 = std::chrono::steady_clock::now();
		for (int f = 0; f < frames; f++) { FullFrame(); glFlush(); }
		glFinish();
		double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / frames;
		profiling = false;
		std::vector<std::string> order; std::map<std::string, std::vector<double>> gpu, cpu;
		for (auto& fr : profFrames) {
			std::vector<GLuint64> t(fr.marks.size());
			for (size_t i = 0; i < t.size(); i++) { glGetQueryObjectui64v(fr.marks[i].second, GL_QUERY_RESULT, &t[i]); profPool.push_back(fr.marks[i].second); }
			for (size_t i = 1; i < t.size(); i++) {
				const std::string n = fr.marks[i].first;
				if (!gpu.count(n)) order.push_back(n);
				gpu[n].push_back((t[i] - t[i - 1]) / 1e6); cpu[n].push_back(fr.cpu[i] - fr.cpu[i - 1]);
			}
			gpu["TOTAL"].push_back((t.back() - t.front()) / 1e6); cpu["TOTAL"].push_back(fr.cpu.back() - fr.cpu.front());
		}
		order.push_back("TOTAL");
		auto Median = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v.empty() ? 0.0 : v[v.size() / 2]; };
		printf("[PROF] %s %s: %.2f ms per frame\n", tag, name, wall);
		for (auto& n : order) printf("[PROF]   %-28s gpu %7.3f  cpu %7.3f\n", n.c_str(), Median(gpu[n]), Median(cpu[n]));
		if (getenv("GI_PROFILEOBJECTS")) {
			DebugOverlay overlay;	// The scene pass' objects one by one (its own timers)
			overlay.SetObjectProfiling(true);
			for (int f = 0; f < 30; f++) { overlay.BeginFrame(); FullFrame(); overlay.EndFrame(); }
			glFinish(); overlay.BeginFrame();
			std::map<std::string, std::pair<double, double>> sum;
			for (auto& c : overlay.GetObjectCosts()) { sum[c.name].first += c.gpuMs; sum[c.name].second += (double)c.gpuPrimitives; }
			std::vector<std::pair<double, std::string>> top;
			for (auto& kv : sum) top.push_back({ kv.second.first, kv.first });
			std::sort(top.rbegin(), top.rend());
			for (size_t i = 0; i < top.size() && i < 22; i++) printf("[PROF]     %-34s %7.3f ms %10.0f prims\n", top[i].second.c_str(), top[i].first, sum[top[i].second].second);
		}
		fflush(stdout);
	};
	GLuint q; glGenQueries(1, &q);
	double best = 1e9;
	auto Frame = [&]() {
		gs.giEnabled = true;
		scene.UpdateImpostors(&gs);
		renderer.UpdateWind(&gs, 0.016f);
		taa.BeginFrame(proj, view, W, H, true, 0);
		renderer.DirectionalShadowMapPass(&light, scene, camPos, proj, view, 0.1f, gs.shadowDistance, &gs);
		gi.Update(scene, camPos, view, light, pointLights, pc, spotLights, sc, gs, renderer.GetCullShaderID(),
			gs.volumetricSkyEnabled ? renderer.GetProceduralSkyTextureID() : renderer.GetSkybox().GetTextureID());
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glViewport(0, 0, W, H);
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		renderer.UpdateAtmosphere(&gs, light, camPos);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glViewport(0, 0, W, H);
		if (gs.volumetricSkyEnabled) DrawSky();
		glBeginQuery(GL_TIME_ELAPSED, q);
		renderer.RenderPass(proj, view, camPos, scene, light, pointLights, pc, spotLights, sc, W, H, dep, 0, refraction, nullptr, &gs);
		glEndQuery(GL_TIME_ELAPSED);
		if (gs.volumetricSkyEnabled && gs.physicalAtmosphere) {
			glBindFramebuffer(GL_FRAMEBUFFER, fbo);
			glViewport(0, 0, W, H);
			renderer.GetAtmosphere().ApplyAerialPerspective(dep, proj, view, camPos, gs);
		}
		GLuint64 ns = 0; glGetQueryObjectui64v(q, GL_QUERY_RESULT, &ns);
		best = std::min(best, ns / 1e6);
	};
	auto SaveTex = [&](GLuint tex, const char* name, int w, int h, bool alpha) {
		std::vector<float> px((size_t)w * h * 4), rgb((size_t)w * h * 3);
		glBindTexture(GL_TEXTURE_2D, tex);
		glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px.data());
		for (size_t i = 0; i < (size_t)w * h; i++) for (int c = 0; c < 3; c++) rgb[i * 3 + c] = alpha ? px[i * 4 + 3] : px[i * 4 + c];
		char path[512]; snprintf(path, sizeof(path), "%s/%s_%s.pfm", outDir, tag, name);
		SavePFM(path, rgb, w, h);
	};
	auto Save = [&](const char* name) { SaveTex(col, name, W, H, false); };
	// The whole frame: NAME (HDR, before exposure), NAME_ldr (the viewport as shown), NAME_mask (cloud transmittance)
	auto SaveFull = [&](const char* name) {
		std::string n = name;
		SaveTex(lastHdr, n.c_str(), W, H, false);
		SaveTex(col, (n + "_ldr").c_str(), W, H, false);
		SaveTex(viewSky.GetTexture(), (n + "_mask").c_str(), W, H, true);
	};
	if (const char* cr = getenv("GI_CHUNKS")) {
		AddVectoredExceptionHandler(1, GIS_CrashStack);	// Endless world cost: frames before, while chunks generate (stalls), after they spawn
		const int radius = atoi(cr);
		using Clock = std::chrono::steady_clock;
		auto Ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
		auto Measure = [&](const char* label, int n) {
			double cpu = 0, total = 0, worst = 0;
			for (int f = 0; f < n; f++) {
				auto t0 = Clock::now(); FullFrame(); auto t1 = Clock::now(); glFinish(); auto t2 = Clock::now();
				cpu += Ms(t0, t1); total += Ms(t0, t2); worst = std::max(worst, Ms(t0, t2));
			}
			printf("[GIS] %s: frame %.1f ms (cpu submit %.1f ms), worst %.1f ms, %zu objects, %zu groups\n", label, total / n, cpu / n, worst,
				scene.GetObjects().size(), scene.GetInstancedGroups().size());
		};
		for (int f = 0; f < 30; f++) FullFrame();
		Measure("one chunk", 60);
		GpuDispatch::SetMainThread();
		ChunkWorld& world = ChunkWorld::Get();
		std::string err;
		REQUIRE_MESSAGE(world.Begin(scene, scene.FindObject(getenv("CHUNK_TEMPLATE") ? getenv("CHUNK_TEMPLATE") : "Plane"), &err), err);
		world.SetWorkerCount(getenv("GI_WORKERS") ? atoi(getenv("GI_WORKERS")) : 3);
		std::vector<int> ids;
		int ccx = 0, ccz = 0;
		if (const char* cc = getenv("GI_CHUNKCENTER")) sscanf(cc, "%d %d", &ccx, &ccz);	// Chunks around another one, far from the origin
		for (int x = ccx - radius; x <= ccx + radius; x++) for (int z = ccz - radius; z <= ccz + radius; z++) if (x || z) ids.push_back(world.Submit(x, z));
		auto start = Clock::now();
		int frames = 0, spawned = 0, slow = 0; double worst = 0, drainTotal = 0, flushTotal = 0, flushWorst = 0, frameTotal = 0;
		std::vector<bool> asked(ids.size(), false);
		while ((spawned < (int)ids.size() || world.Pending() > 0) && Ms(start, Clock::now()) < 600000.0) {
			auto t0 = Clock::now();
			GpuDispatch::Drain();
			auto t1 = Clock::now();
			for (size_t i = 0; i < ids.size(); i++) {
				ChunkWorld::Info info = world.GetInfo(ids[i]);
				if (info.state == ChunkWorld::Info::State::Ready && !asked[i]) { world.RequestSpawn(ids[i]); asked[i] = true; }
				if (info.state == ChunkWorld::Info::State::Failed && !asked[i]) { printf("[GIS] chunk failed: %s\n", info.status.c_str()); asked[i] = true; spawned++; }
			}
			auto t2 = Clock::now();
			world.Flush(scene);
			auto t3 = Clock::now();
			FullFrame(); glFinish();
			auto t4 = Clock::now();
			spawned = 0;
			for (size_t i = 0; i < ids.size(); i++) { auto s = world.GetInfo(ids[i]).state; if (s == ChunkWorld::Info::State::Spawned || s == ChunkWorld::Info::State::Failed) spawned++; }
			double ms = Ms(t0, t4);
			frames++; frameTotal += ms; worst = std::max(worst, ms); if (ms > 50.0) slow++;
			drainTotal += Ms(t0, t1); flushTotal += Ms(t2, t3); flushWorst = std::max(flushWorst, Ms(t2, t3));
			if (ms > 100.0) printf("[GIS]   %.1f s: frame %.0f ms (gl jobs %.0f, spawn %.0f, render %.0f)\n", Ms(start, t0) / 1000.0, ms, Ms(t0, t1), Ms(t2, t3), Ms(t3, t4));
		}
		printf("[GIS] streaming %d chunks: %.1f s, %d frames, avg %.1f ms, worst %.1f ms, %d frames > 50 ms; gl jobs %.0f ms total, spawn %.0f ms total (worst %.0f)\n",
			(int)ids.size(), Ms(start, Clock::now()) / 1000.0, frames, frameTotal / std::max(frames, 1), worst, slow, drainTotal, flushTotal, flushWorst);
		GpuDispatch::Drain(); world.Flush(scene);	// The last ready one (the origin stand-in comes in by itself)
		Measure("all chunks", 60);
		if (const char* cv = getenv("GI_CHUNKVIEW")) {	// "x y z yaw pitch;...": frames of the streamed world, TAG_vN
			std::string all = cv; int k = 0;
			for (size_t s = 0; s < all.size(); k++) {
				size_t e = all.find(';', s); if (e == std::string::npos) e = all.size();
				float x, y, z, yaw, pitch;
				if (sscanf(all.substr(s, e - s).c_str(), "%f %f %f %f %f", &x, &y, &z, &yaw, &pitch) == 5) {
					Camera c(glm::vec3(x, y, z), glm::vec3(0.0f, 1.0f, 0.0f), yaw, pitch, 5.0f, 0.5f);
					camPos = c.getCameraPosition(); view = c.calculateViewMatrix();
					taa.Invalidate(); fog.InvalidateHistory(); post.Invalidate(); viewSky.InvalidateHistory();
					for (int f = 0; f < 120; f++) FullFrame();
					char nm[16]; snprintf(nm, sizeof(nm), "v%d", k); SaveFull(nm);
				}
				s = e + 1;
			}
			for (auto* o : scene.GetObjects()) {	// Where every object is
				glm::vec3 b0, b1; o->GetWorldBounds(b0, b1);
				printf("[GIS] obj %s pos (%.0f %.0f %.0f) bounds (%.0f %.0f %.0f) - (%.0f %.0f %.0f)", o->GetName().c_str(), o->GetTransform().GetPosition().x, o->GetTransform().GetPosition().y, o->GetTransform().GetPosition().z, b0.x, b0.y, b0.z, b1.x, b1.y, b1.z);
				printf("%c", 10);
			}
			{	// Rivers across chunk borders: each water row on a border has its twin in the neighbour
				struct WV { glm::vec3 p; int owner; };
				std::vector<WV> rows;
				std::vector<GameObject*> rivers;
				for (auto* o : scene.GetObjects()) if (o->GetName().rfind("River_Water", 0) == 0) rivers.push_back(o);
				for (size_t r = 0; r < rivers.size(); r++) {
					const MeshData& m = rivers[r]->GetCPUMeshData();
					glm::mat4 w = rivers[r]->GetWorldMatrix();
					for (int v = 0; v < m.GetVertexCount(); v++) {
						glm::vec3 p = glm::vec3(w * glm::vec4(m.vertices[(size_t)v * 14], m.vertices[(size_t)v * 14 + 1], m.vertices[(size_t)v * 14 + 2], 1.0f));
						float fx = std::fmod(std::abs(p.x - 1000.0f), 2000.0f), fz = std::fmod(std::abs(p.z - 1000.0f), 2000.0f);
						if (std::min(fx, 2000.0f - fx) < 0.02f || std::min(fz, 2000.0f - fz) < 0.02f) rows.push_back({ p, (int)r });
					}
				}
				int matched = 0, unmatched = 0; float worstXZ = 0.0f, worstY = 0.0f; glm::vec3 twin(0.0f);
				for (const auto& a : rows) {
					float best = 1e9f, dy = 0.0f;
					for (const auto& b : rows) {
						if (b.owner == a.owner) continue;
						float dxz = glm::length(glm::vec2(a.p.x - b.p.x, a.p.z - b.p.z));
						if (dxz < best) { best = dxz; dy = std::abs(a.p.y - b.p.y); }
					}
					if (best < 0.05f) { if (matched == 0) { twin = a.p; printf("[GIS] river twin at (%.1f %.1f %.1f)", a.p.x, a.p.y, a.p.z); printf("%c", 10); } matched++; if (dy > 0.05f) { printf("[GIS]   step %.2f m at (%.1f %.1f %.1f) %s", dy, a.p.x, a.p.y, a.p.z, rivers[a.owner]->GetName().c_str()); printf("%c", 10); } worstXZ = std::max(worstXZ, best); worstY = std::max(worstY, dy); }
					else { unmatched++; if (unmatched % 9 == 1) { printf("[GIS]   no twin: (%.2f %.2f %.2f) %s, nearest %.2f", a.p.x, a.p.y, a.p.z, rivers[a.owner]->GetName().c_str(), best); printf("%c", 10); } }
				}
				printf("[GIS] river water on borders: %zu vertices, %d with a twin across (worst %.3f m apart, %.3f m in height), %d without", rows.size(), matched, worstXZ, worstY, unmatched);
				printf("%c", 10);
				if (matched > 0 && getenv("GI_TWINVIEW")) {	// A river crossing a chunk border, from 70 m away
					glm::vec3 eye = twin + glm::vec3(-55.0f, 35.0f, -45.0f);
					glm::vec3 dir = glm::normalize(twin - eye);
					Camera c(eye, glm::vec3(0.0f, 1.0f, 0.0f), glm::degrees(std::atan2(dir.z, dir.x)), glm::degrees(std::asin(dir.y)), 5.0f, 0.5f);
					camPos = c.getCameraPosition(); view = c.calculateViewMatrix();
					taa.Invalidate(); fog.InvalidateHistory(); post.Invalidate(); viewSky.InvalidateHistory();
					for (int f = 0; f < 120; f++) FullFrame();
					SaveFull("twin");
				}
				// Floating water: a river's centre line over ground far under it (the channel should be right
				// under the water), with where it is
				{
					auto groundAt = [&](float wx, float wz) -> float {
						int cx = (int)std::floor((wx + 1000.0f) / 2000.0f), cz = (int)std::floor((wz + 1000.0f) / 2000.0f);
						GameObject* t = scene.FindObject("Plane_Chunk_" + std::to_string(cx) + "_" + std::to_string(cz));
						if (!t) return -1e9f;
						const MeshData& m = t->GetCPUMeshData();
						int gg = (int)std::lround(std::sqrt((double)m.GetVertexCount()));
						if (gg < 2) return -1e9f;
						glm::vec3 l = glm::vec3(glm::inverse(t->GetWorldMatrix()) * glm::vec4(wx, 0.0f, wz, 1.0f));
						float x0 = m.vertices[0], z0 = m.vertices[2], span = m.vertices[(size_t)(gg - 1) * 14] - x0;
						float fx = glm::clamp((l.x - x0) / span * (gg - 1), 0.0f, (float)(gg - 1) - 1e-3f), fz = glm::clamp((l.z - z0) / span * (gg - 1), 0.0f, (float)(gg - 1) - 1e-3f);
						int ix = (int)fx, iz = (int)fz; float tx = fx - ix, tz = fz - iz;
						auto H = [&](int x, int z) { return m.vertices[((size_t)std::min(z, gg - 1) * gg + std::min(x, gg - 1)) * 14 + 1]; };
						float hl = glm::mix(glm::mix(H(ix, iz), H(ix + 1, iz), tx), glm::mix(H(ix, iz + 1), H(ix + 1, iz + 1), tx), tz);
						return glm::vec3(t->GetWorldMatrix() * glm::vec4(0.0f, hl, 0.0f, 1.0f)).y;
					};
					int rowsChecked = 0, floating = 0, shown = 0, nearBorder = 0, listed = 0, gaps[16] = {}; float worstGap = 0.0f; glm::vec3 worstPos(0.0f), lastFar(0.0f);
					for (auto* o : scene.GetObjects()) {
						if (o->GetName().rfind("River_Water", 0) != 0 || !o->GetVisible()) continue;
						const MeshData& m = o->GetCPUMeshData();
						glm::mat4 w = o->GetWorldMatrix();
						for (int v = 0; v < m.GetVertexCount(); v++) {	// Mid-channel
							if (m.vertices[(size_t)v * 14 + 3] > -1.5f || m.vertices[(size_t)v * 14 + 9] > 0.05f) continue;
							glm::vec3 pw = glm::vec3(w * glm::vec4(m.vertices[(size_t)v * 14], m.vertices[(size_t)v * 14 + 1], m.vertices[(size_t)v * 14 + 2], 1.0f));
							float gnd = groundAt(pw.x, pw.z);
							if (gnd < -1e8f) continue;
							rowsChecked++;
							float gap = pw.y - gnd;
							if (gap > worstGap) { worstGap = gap; worstPos = pw; }
							const float edge = 1000.0f - std::max(std::abs(pw.x - 2000.0f * std::round(pw.x / 2000.0f)), std::abs(pw.z - 2000.0f * std::round(pw.z / 2000.0f)));
							if (gap > 2.5f) { nearBorder += edge < 35.0f ? 1 : 0; gaps[std::min((int)gap, 15)]++; if (gap > 5.0f && glm::distance(lastFar, pw) > 40.0f && listed < 14) { listed++; lastFar = pw; printf("[GIS]   far over the ground: %.1f m at (%.1f %.1f %.1f), %.0f m from the border, depth %.1f", gap, pw.x, pw.y, pw.z, edge, m.vertices[(size_t)v * 14 + 8]); printf("%c", 10); } }
							if (gap > 2.5f) {
								floating++;
								if (shown < 8) { printf("[GIS]   floating river %.1f m over the ground at (%.1f %.1f %.1f) %s", gap, pw.x, pw.y, pw.z, o->GetName().c_str()); printf("%c", 10); shown++; }
							}
						}
					}
					printf("[GIS] river centre rows: %d, %d more than 2.5 m over the ground (worst %.1f m at %.1f %.1f %.1f), %d of them near a border; 3+ %d 4+ %d 5+ %d 7+ %d", rowsChecked, floating, worstGap, worstPos.x, worstPos.y, worstPos.z, nearBorder,
						floating - gaps[2], floating - gaps[2] - gaps[3], floating - gaps[2] - gaps[3] - gaps[4], floating - gaps[2] - gaps[3] - gaps[4] - gaps[5] - gaps[6]);
					printf("%c", 10);
				}
				{	// Walls of water: lake triangles that are not flat (an edge hung down to lower ground)
					int tris = 0, walls = 0, shown = 0; float worst = 0.0f; glm::vec3 worstAt(0.0f);
					for (auto* o : scene.GetObjects()) {
						if (o->GetName().rfind("Lake_Water", 0) != 0 || !o->GetVisible()) continue;
						const MeshData& m = o->GetCPUMeshData();
						glm::mat4 w = o->GetWorldMatrix();
						for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
							float y0 = m.vertices[(size_t)m.indices[t] * 14 + 1], y1 = m.vertices[(size_t)m.indices[t + 1] * 14 + 1], y2 = m.vertices[(size_t)m.indices[t + 2] * 14 + 1];
							float drop = std::max({ y0, y1, y2 }) - std::min({ y0, y1, y2 });
							tris++;
							if (drop > worst) { worst = drop; worstAt = glm::vec3(w * glm::vec4(m.vertices[(size_t)m.indices[t] * 14], std::max({ y0, y1, y2 }), m.vertices[(size_t)m.indices[t] * 14 + 2], 1.0f)); }
							if (drop > 1.5f) {
								walls++;
								if (shown < 5) { glm::vec3 pw = glm::vec3(w * glm::vec4(m.vertices[(size_t)m.indices[t] * 14], y0, m.vertices[(size_t)m.indices[t] * 14 + 2], 1.0f)); printf("[GIS]   water wall %.1f m at (%.1f %.1f %.1f) %s", drop, pw.x, pw.y, pw.z, o->GetName().c_str()); printf("%c", 10); shown++; }
							}
						}
					}
					printf("[GIS] lake triangles: %d, %d walls over 1.5 m (worst %.1f m at %.1f %.1f %.1f)", tris, walls, worst, worstAt.x, worstAt.y, worstAt.z);
					printf("%c", 10);
					if (walls > 0 && getenv("GI_WALLVIEW")) {	// The worst one, from 60 m away
						glm::vec3 eye = worstAt + glm::vec3(-45.0f, 30.0f, -40.0f);
						glm::vec3 dir = glm::normalize(worstAt - eye);
						Camera c(eye, glm::vec3(0.0f, 1.0f, 0.0f), glm::degrees(std::atan2(dir.z, dir.x)), glm::degrees(std::asin(dir.y)), 5.0f, 0.5f);
						camPos = c.getCameraPosition(); view = c.calculateViewMatrix();
						taa.Invalidate(); fog.InvalidateHistory(); post.Invalidate(); viewSky.InvalidateHistory();
						for (int f = 0; f < 120; f++) FullFrame();
						SaveFull("wall");
					}
				}
				// Terrain seams: the shared border rows of neighbouring chunk terrains
				std::vector<GameObject*> ter;
				for (auto* o : scene.GetObjects()) if (o->GetName().rfind("Plane_Chunk_", 0) == 0) ter.push_back(o);
				std::map<std::pair<int, int>, std::vector<glm::vec3>> edge;
				float seam = 0.0f; int seamN = 0, seamShown = 0;
				for (auto* t : ter) {
					const MeshData& m = t->GetCPUMeshData();
					glm::mat4 w = t->GetWorldMatrix();
					for (int v = 0; v < m.GetVertexCount(); v++) {
						glm::vec3 p = glm::vec3(w * glm::vec4(m.vertices[(size_t)v * 14], m.vertices[(size_t)v * 14 + 1], m.vertices[(size_t)v * 14 + 2], 1.0f));
						auto key = std::make_pair((int)std::lround(p.x * 4.0f), (int)std::lround(p.z * 4.0f));
						auto& list = edge[key];
						for (const auto& q : list) {
							float gap = std::abs(q.y - p.y);
							if (gap > 0.05f && seamShown < 12) { printf("[GIS]   seam %.2f m at (%.1f, %.1f): %s %.2f vs %.2f", gap, p.x, p.z, t->GetName().c_str(), p.y, q.y); printf("%c", 10); seamShown++; }
							seam = std::max(seam, gap); seamN++;
						}
						list.push_back(p);
					}
				}
				printf("[GIS] terrain seams: %d shared border vertices, worst height difference %.4f m", seamN, seam);
				printf("%c", 10);
				int lakes = 0, riverObjs = (int)rivers.size();
				for (auto* o : scene.GetObjects()) if (o->GetName().rfind("Lake_Water", 0) == 0 && o->GetVisible()) lakes++;
				printf("[GIS] water objects: %d rivers, %d lakes; world rivers %s", riverObjs, lakes, ChunkWorld::Get().WorldRiversActive() ? "on" : "off");
				printf("%c", 10);
			}
			for (auto* o : scene.GetObjects()) {	// The terrains: what draws them
				if (o->GetName().rfind("Plane", 0) != 0) continue;
				Mesh* m = o->GetMesh(); Material* mt = o->GetMaterial();
				printf("[GIS] terrain %s: visible %d mesh %p vao %u idx %d cpu %d mat %p shader %u tess %d (%.1f %.0f %.2f) layers %zu", o->GetName().c_str(), (int)o->GetVisible(), (void*)m, m ? m->GetVAO() : 0u, m ? (int)m->GetIndexCount() : 0, o->GetCPUMeshData().GetVertexCount(), (void*)mt, (mt && mt->GetShader()) ? mt->GetShader()->GetShaderID() : 0u, (int)o->GetUseTessellation(), o->GetTessLevel(), o->GetTessDistance(), o->GetTessDisplacementScale(), o->GetTextureLayers().size());
				printf("%c", 10);
				for (auto& L : o->GetTextureLayers()) { printf("[GIS]    layer tex %u (%s)", L.texture ? L.texture->GetTextureID() : 0u, L.texturePath.c_str()); printf("%c", 10); }
			}
			for (auto* g : scene.GetInstancedGroups()) {
				glm::vec3 b0, b1; g->GetGroupBounds(b0, b1);
				printf("[GIS] group %s: %u, bounds (%.0f %.0f %.0f) - (%.0f %.0f %.0f)", g->GetName().c_str(), g->GetTotalCount(), b0.x, b0.y, b0.z, b1.x, b1.y, b1.z);
				printf("%c", 10);
			}
		}
		{	// Walking away: every chunk unloaded at once (one Flush)
			for (int id : ids) world.RequestUnload(id);
			auto u0 = Clock::now(); world.Flush(scene); auto u1 = Clock::now();
			FullFrame(); glFinish(); auto u2 = Clock::now();
			printf("[GIS] unload %d chunks: %.1f ms, next frame %.1f ms, %zu objects, %zu groups", (int)ids.size(), Ms(u0, u1), Ms(u1, u2), scene.GetObjects().size(), scene.GetInstancedGroups().size());
			printf("%c", 10);
		}
		if (GameObject* river = scene.FindObject("River_Water_467")) {	// The original river: untouched by the chunks
			glm::vec3 b0, b1; river->GetWorldBounds(b0, b1);
			printf("[GIS] original river: %d vertices, bounds (%.0f %.0f %.0f) - (%.0f %.0f %.0f)", river->GetCPUMeshData().GetVertexCount(), b0.x, b0.y, b0.z, b1.x, b1.y, b1.z);
			printf("%c", 10);
		}
		world.End(scene);
		gi.Shutdown(); taa.Shutdown();
		return;
	}
	if (full && !getenv("GI_CAMS") && !getenv("GI_VIDEO")) {	// The scene's own camera
		for (int f = 0; f < 240; f++) FullFrame();
		SaveFull("c0");
		glm::vec3 tint = light.GetRenderColour(), amb = light.GetAmbientRenderColour();
		printf("[GIS] %s: full frame, exposure +%.2f EV, sun render colour (%.3f %.3f %.3f), ambient (%.3f %.3f %.3f)\n", tag,
			renderer.GetAtmosphereExposure(), tint.x, tint.y, tint.z, amb.x, amb.y, amb.z);
		gi.Shutdown(); taa.Shutdown();
		return;
	}
	if (const char* step = getenv("GI_STEP")) {	// "ambient|sun value": settle, change it, then the screen's mean per frame
		char what[16]; float v; sscanf(step, "%15s %f", what, &v);
		if (const char* s = getenv("GI_CAM")) { float x, y, z, yaw, pitch; sscanf(s, "%f %f %f %f %f", &x, &y, &z, &yaw, &pitch);
			Camera c(glm::vec3(x, y, z), glm::vec3(0.0f, 1.0f, 0.0f), yaw, pitch, 5.0f, 0.5f); camPos = c.getCameraPosition(); view = c.calculateViewMatrix(); }
		std::vector<float> px((size_t)W * H * 4);
		auto Mean = [&]() {
			glBindTexture(GL_TEXTURE_2D, col); glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px.data());
			double s2 = 0; size_t n = 0;
			for (int y = 0; y < H * 2 / 5; y++) for (int x = 0; x < W; x++) { size_t i = ((size_t)y * W + x) * 4; s2 += 0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2]; n++; }
			return s2 / n; // Bottom 40 % of the image: the ground
		};
		for (int f = 0; f < 200; f++) Frame();
		printf("[GIS] before %.4f\n", Mean());
		if (std::string(what) == "ambient") *light.GetAmbientIntensityPtr() = v;
		else { glm::vec3 d = *light.GetDirectionPtr(); float el = glm::radians(v); glm::vec2 h = glm::normalize(glm::vec2(d.x, d.z));
			light.SetDirection(-glm::vec3(-h.x * std::cos(el), std::sin(el), -h.y * std::cos(el))); }
		for (int f = 0; f < 240; f++) { Frame(); if (f < 10 || f % 10 == 0) printf("[GIS] frame %d %.4f\n", f, Mean()); }
		return;
	}
	// GI_VIDEO=FILE: a camera path played frame by frame, each frame's picture (RGBA8, dithered, top row
	// first) written to the standard input of the command in GI_VIDEOPIPE. One line per frame:
	//   x y z yaw pitch roll fov  sunElevation sunAzimuth  sunR sunG sunB  exposureEV timeScale hidden
	// A line {"giEnabled": false, ...} changes those settings from the next frame on ("noMirror": no planar mirror).
	// hidden: 1 grass, 2 trees, 4 ferns, 8 rocks, 16 dead wood; +32: a cut (settles first). GI_VIDEOHIDE "name|name": objects left out
	if (const char* pathFile = getenv("GI_VIDEO")) {
		REQUIRE(full);
		struct Shot { float v[14]; int hidden; std::string settings; };
		std::vector<Shot> shots;
		std::string change;
		{
			std::ifstream f(pathFile); std::string line;
			while (std::getline(f, line)) {
				if (!line.empty() && line[0] == '{') { change = line; continue; }
				Shot s{}; float* v = s.v;
				if (sscanf(line.c_str(), "%f %f %f %f %f %f %f %f %f %f %f %f %f %f %d", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8, v + 9, v + 10, v + 11, v + 12, v + 13, &s.hidden) == 15) { s.settings.swap(change); shots.push_back(s); }
			}
		}
		REQUIRE(!shots.empty());
		if (const char* names = getenv("GI_VIDEOHIDE")) {
			std::string all = names;
			for (size_t s = 0; s < all.size();) {
				size_t e = all.find('|', s); if (e == std::string::npos) e = all.size();
				if (GameObject* o = scene.FindObject(all.substr(s, e - s).c_str())) o->SetVisible(false); else printf("[GIS] video: no object %s\n", all.substr(s, e - s).c_str());
				s = e + 1;
			}
		}
		// To 8 bits with a triangular dither (the sky's slow gradients would band), top row first
		const char* vs = "#version 460\nlayout(location=0) in vec3 p; void main(){ gl_Position = vec4(p.xy, 0.0, 1.0); }";
		const char* fs = "#version 460\nlayout(binding=0) uniform sampler2D t; uniform int frame; out vec4 o;\n"
			"float h(uvec3 v){ v = v * 1664525u + 1013904223u; v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y; v ^= v >> 16u; v.x += v.y * v.z; return float(v.x) / 4294967295.0; }\n"
			"void main(){ ivec2 q = ivec2(gl_FragCoord.xy); vec3 c = texelFetch(t, ivec2(q.x, textureSize(t, 0).y - 1 - q.y), 0).rgb;\n"
			"float n = h(uvec3(q, frame)) + h(uvec3(q, frame + 7919)) - 1.0; o = vec4(clamp(c, 0.0, 1.0) + n / 255.0, 1.0); }";
		auto Compile = [](GLenum type, const char* text) { GLuint s = glCreateShader(type); glShaderSource(s, 1, &text, nullptr); glCompileShader(s); GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok); REQUIRE(ok); return s; };
		GLuint toBytes = glCreateProgram(); glAttachShader(toBytes, Compile(GL_VERTEX_SHADER, vs)); glAttachShader(toBytes, Compile(GL_FRAGMENT_SHADER, fs)); glLinkProgram(toBytes);
		GLuint outTex, outFbo, pbo[3];
		glGenTextures(1, &outTex); glBindTexture(GL_TEXTURE_2D, outTex); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glGenFramebuffers(1, &outFbo); glBindFramebuffer(GL_FRAMEBUFFER, outFbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0);
		REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
		glGenBuffers(3, pbo);
		const size_t bytes = (size_t)W * H * 4;
		for (GLuint b : pbo) { glBindBuffer(GL_PIXEL_PACK_BUFFER, b); glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ); }
		glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
		const char* command = getenv("GI_VIDEOPIPE"); REQUIRE(command != nullptr);
		FILE* pipe = _popen(command, "wb"); REQUIRE(pipe != nullptr);

		std::vector<InstancedGroup*>& groups = scene.GetInstancedGroups();
		const std::vector<InstancedGroup*> allGroups = groups;	// (put back at the end: the scene deletes them)
		auto Kind = [](const std::string& n) {
			auto Has = [&](const char* s) { return n.find(s) != std::string::npos; };
			return Has("grass") ? 1 : Has("Cedar") ? 2 : Has("Fern") ? 4 : Has("Rock") || Has("Boulder") ? 8 : Has("Stump") || Has("Log") || Has("Branch") ? 16 : 0;
		};
		int hiddenNow = 0;
		auto Place = [&](const Shot& s) {
			const float* v = s.v;
			if (!s.settings.empty()) {
				const nlohmann::json j = nlohmann::json::parse(s.settings);
				noMirror = j.value("noMirror", noMirror);
#include "GISettings_tmp.inl"
			}
			camPos = glm::vec3(v[0], v[1], v[2]);
			const float yaw = glm::radians(v[3]), pitch = glm::radians(v[4]);
			const glm::vec3 front(std::cos(yaw) * std::cos(pitch), std::sin(pitch), std::sin(yaw) * std::cos(pitch));
			view = glm::rotate(glm::mat4(1.0f), glm::radians(v[5]), glm::vec3(0.0f, 0.0f, 1.0f)) * glm::lookAt(camPos, camPos + front, glm::vec3(0.0f, 1.0f, 0.0f));
			proj = glm::perspective(glm::radians(v[6]), (float)W / H, 0.1f, 20000.0f);
			const float el = glm::radians(v[7]), az = glm::radians(v[8]);
			light.SetDirection(-glm::vec3(std::cos(el) * std::cos(az), std::sin(el), std::cos(el) * std::sin(az)));
			*light.GetColourPtr() = glm::vec3(v[9], v[10], v[11]);
			gs.exposureCompensation = v[12]; timeScale = v[13];
			if ((s.hidden & 31) != hiddenNow) {
				hiddenNow = s.hidden & 31;
				groups.clear();
				for (InstancedGroup* g : allGroups) if (!(Kind(g->GetName()) & hiddenNow)) groups.push_back(g);
			}
		};
		if (const char* t = getenv("GI_VIDEOTIME")) simTime = (float)atof(t);	// Which clouds and waves
		const int settle = getenv("GI_SETTLE") ? atoi(getenv("GI_SETTLE")) : 180;
		auto Cut = [&](const Shot& s) {
			Place(s);
			viewSky.InvalidateHistory(); taa.Invalidate(); fog.InvalidateHistory(); post.Invalidate();
			timeScale = std::min(timeScale, 1.0f);
			for (int f = 0; f < settle; f++) { FullFrame(); if (f % 4 == 3) glFinish(); }
		};
		Cut(shots[0]);
		glFinish();
		auto t0 = std::chrono::steady_clock::now();
		const int n = (int)shots.size();
		bool written = true;
		for (int f = 0; f < n + 2 && written; f++) {
			if (f < n) {
				if (f > 0 && (shots[f].hidden & 32)) Cut(shots[f]);
				Place(shots[f]);
				FullFrame();
				glBindFramebuffer(GL_FRAMEBUFFER, outFbo); glViewport(0, 0, W, H);
				glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);
				glUseProgram(toBytes); glUniform1i(glGetUniformLocation(toBytes, "frame"), f);
				glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, col);
				Quad();
				glEnable(GL_DEPTH_TEST); glEnable(GL_CULL_FACE);
				glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[f % 3]); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
				glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
				glBindFramebuffer(GL_FRAMEBUFFER, fbo);
				glFlush();
			}
			if (f >= 2) {	// The picture of two frames ago
				glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[(f - 2) % 3]);
				const void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, bytes, GL_MAP_READ_BIT);
				written = p && fwrite(p, 1, bytes, pipe) == bytes;
				glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
				glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
			}
			if (f % 60 == 59) printf("[GIS] video %s frame %d / %d, %.1f ms each\n", tag, f + 1, n, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / (f + 1));
		}
		const int closed = _pclose(pipe);
		printf("[GIS] video %s: %d frames, encoder exit %d, %.1f s, gl error %d\n", tag, n, closed, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), (int)glGetError());
		groups = allGroups;
		CHECK(written); CHECK(closed == 0);
		gi.Shutdown();
		taa.Shutdown();
		return;
	}
	if (const char* cams = getenv("GI_CAMS")) {	// "x y z yaw pitch;x y z yaw pitch;...": one frame each, TAG_cN
		std::string all = cams;
		int k = 0;
		for (size_t s = 0; s < all.size();) {
			size_t e = all.find(';', s); if (e == std::string::npos) e = all.size();
			float x, y, z, yaw, pitch, sel, saz;
			int got = sscanf(all.substr(s, e - s).c_str(), "%f %f %f %f %f %f %f", &x, &y, &z, &yaw, &pitch, &sel, &saz);
			if (got == 7) {	// This camera's sun: elevation, azimuth (degrees)
				glm::vec3 to(std::cos(glm::radians(sel)) * std::cos(glm::radians(saz)), std::sin(glm::radians(sel)), std::cos(glm::radians(sel)) * std::sin(glm::radians(saz)));
				light.SetDirection(-to);
			}
			if (got >= 5) {
				Camera c(glm::vec3(x, y, z), glm::vec3(0.0f, 1.0f, 0.0f), yaw, pitch, 5.0f, 0.5f);
				camPos = c.getCameraPosition();
				view = c.calculateViewMatrix();
				best = 1e9;
				char nm[16]; snprintf(nm, sizeof(nm), "c%d", k);
				if (full) {
					viewSky.InvalidateHistory(); taa.Invalidate(); fog.InvalidateHistory(); post.Invalidate();
					const int settle = getenv("GI_SETTLE") ? atoi(getenv("GI_SETTLE")) : 240;
					const auto firstFrame = std::chrono::steady_clock::now();	// (glfwSetTime moves GLFW's clock)
					for (int f = 0; f < settle; f++) {
						FullFrame();
						if (getenv("GI_LOADTIMES") && k == 0 && (f == 0 || f == 9)) { glFinish(); printf("[GIS] load: frame %d ready %.0f ms after the load\n", f + 1, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - firstFrame).count()); PROCESS_MEMORY_COUNTERS pmc{}; GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)); if (f) printf("[GIS] load: memory then %.0f MB\n", pmc.WorkingSetSize / 1048576.0); }
					}
					if (!getenv("GI_NOSAVE")) SaveFull(nm);
					if (const char* pf = getenv("GI_PROFILE")) Profile(nm, atoi(pf));
					if (getenv("GI_DUMPPROBE") && renderer.GetCameraProbeID()) {	// The water's camera probe: 6 faces, rgb + alpha
						const int P = 256;
						std::vector<float> rgba((size_t)P * P * 4), rgb((size_t)P * P * 3), a((size_t)P * P * 3);
						glBindTexture(GL_TEXTURE_CUBE_MAP, renderer.GetCameraProbeID());
						for (int face = 0; face < 6; face++) {
							glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, GL_FLOAT, rgba.data());
							for (int i = 0; i < P * P; i++) { for (int c = 0; c < 3; c++) { rgb[i * 3 + c] = rgba[i * 4 + c]; a[i * 3 + c] = rgba[i * 4 + 3]; } }
							char pn[512];
							snprintf(pn, sizeof(pn), "%s/%s_%s_probe%d.pfm", outDir, tag, nm, face); SavePFM(pn, rgb, P, P);
							snprintf(pn, sizeof(pn), "%s/%s_%s_probe%d_alpha.pfm", outDir, tag, nm, face); SavePFM(pn, a, P, P);
						}
						glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
					}
					if (const char* seq = getenv("GI_SEQ")) {	// N consecutive frames after it: NAME_fJ_ldr
						// GI_SEQMOVE "forward yaw": metres and degrees per frame (10 frames of it before the first one)
						float forward = 0.0f, turn = 0.0f;
						if (const char* mv = getenv("GI_SEQMOVE")) sscanf(mv, "%f %f", &forward, &turn);
						auto Step = [&]() {
							if (forward == 0.0f && turn == 0.0f) return;
							yaw += turn;
							x += forward * std::cos(glm::radians(yaw)); z += forward * std::sin(glm::radians(yaw));
							Camera moved(glm::vec3(x, y, z), glm::vec3(0.0f, 1.0f, 0.0f), yaw, pitch, 5.0f, 0.5f);
							camPos = moved.getCameraPosition();
							view = moved.calculateViewMatrix();
						};
						if (getenv("GI_FREEZE")) { timeScale = 0.0f; for (int j = 0; j < 20; j++) FullFrame(); }
						if (getenv("GI_SEQMOVE")) for (int j = 0; j < 10; j++) { Step(); FullFrame(); }
						for (int j = 0; j < atoi(seq); j++) {
							Step();
							FullFrame();
							// (The mirror's plane: its height under the camera, its slope)
							const glm::vec4 mp = mirror.GetPlane();
							printf("[GIS] %s f%d mirror %s level %.3f blend %.2f presence %.2f", nm, j, mirror.IsActive() ? "on" : "off", -(mp.w + mp.x * camPos.x + mp.z * camPos.z) / mp.y, mirror.GetBlend(), mirror.GetPresence());
							if (const uint32_t* v = scene.GetWaterVotes()) {	// The heights that got the most votes
								double all = 0.0; for (int q = 0; q < WaterVotes::BUCKETS; q++) all += v[q];
								printf(" votes %.0f:", all);
								const int eye = (int)floor(camPos.y * 4.0f);
								for (int q = eye - 1000; q <= eye; q++) { const double w = v[((q % 1024) + 1024) % 1024]; if (all > 0.0 && w > 0.04 * all) printf(" %.2f=%.0f%%", q * 0.25, 100.0 * w / all); }
							} else printf(" votes none");
							printf("%c", 10);
							const char* every = getenv("GI_SEQEVERY");	// Only every Nth frame is saved
							if (every && j % std::max(atoi(every), 1) != 0) continue;
							char sn[32]; snprintf(sn, sizeof(sn), "%s_f%d_ldr", nm, j);
							SaveTex(col, sn, W, H, false);
						}
					}
				} else {
					for (int f = 0; f < 160; f++) { if (f == 110) best = 1e9; Frame(); }
					Save(nm);
				}
				printf("[GIS] %s c%d: scene pass %.2f ms, exposure +%.2f EV\n", tag, k, best, renderer.GetAtmosphereExposure());
			}
			k++; s = e + 1;
		}
		if (getenv("GI_VERIFYEND")) VerifyMeshes("after the frames");
		gi.Shutdown();
		taa.Shutdown();
		return;
	}
	for (int f = 0; f < 200; f++) { if (f == 150) best = 1e9; Frame(); }
	printf("[GIS] %s: scene pass %.2f ms (best of 50)\n", tag, best);
	Save("a");
	double t0 = glfwGetTime();
	while (glfwGetTime() - t0 < 1.5) Frame();
	Save("b");
	printf("[GIS] %s: camera (%.1f %.1f %.1f), frames %.2f s apart\n", tag, camPos.x, camPos.y, camPos.z, glfwGetTime() - t0);
	gi.Shutdown();
	taa.Shutdown();
}
#endif

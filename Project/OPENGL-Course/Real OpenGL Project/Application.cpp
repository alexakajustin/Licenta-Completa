#define STB_IMAGE_IMPLEMENTATION
#define NOMINMAX
#include <Windows.h>
#include "Application.h"

#include "imgui.h"
#include "External Libs/ImGUI/imgui_internal.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include <cmath>
#include <random>

#include "Rendering/Model.h"
#include "Rendering/Mesh.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include "Lighting/LightObject.h"
#include "Editor/DebugOverlay.h"
#include "External Libs/imnodes/imnodes.h"
#include "Rendering/PrimitiveGenerator.h"
#include "Core/AssetManager.h"
#include "Core/ServiceLocator.h"
#include "Nodes/AllOperations.h"
#include "Scene/SceneSerializer.h"
#include "Scene/LuaScriptComponent.h"
#include "Procedural/InteriorGenNode.h"
#include "Scene/Player.h"
#include "Core/ScriptEngine.h"
#include "Procedural/TerrainChunks.h"
#include "Procedural/ChunkWorld.h"
#include "Core/GpuDispatch.h"
#include "Editor/EditorLog.h"
#include "Editor/EditorTheme.h"
#include "Scene/UndoManager.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <map>
#include <unordered_set>
#include <fstream>
#include "External Libs/nlohmann/json.hpp"

#include <unordered_map>
#include <string>

#include "Core/AssetManager.h"
#include "Core/ServiceLocator.h"
#include "Simulation/PhysicsSystem.h"
#include "Scene/RigidBody.h"
#include "Scene/BoxCollider.h"
#include "Scene/MeshCollider.h"
#include "Scene/CapsuleCollider.h"
#include "Scene/AudioSource.h"
#include "Core/AudioSystem.h"

// OpenGL Debug Callback
void GLAPIENTRY MessageCallback(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* message, const void* userParam)
{
	if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return; // Skip notification noise
	if (id == 0x20072) return; // Skip NVIDIA video memory to host memory copy performance warning
	
	struct MessageState {
		int count;
		double lastTime;
	};
	static std::map<GLuint, MessageState> messageMap;
	double now = glfwGetTime();

	MessageState& state = messageMap[id];
	state.count++;

	// Fetch current shader info for debugging
	GLint currentProgram = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &currentProgram);
	std::string shaderName = "Unknown/None";
	if (currentProgram != 0 && ServiceLocator::GetAssetManager()->HasShader(currentProgram)) {
		shaderName = ServiceLocator::GetAssetManager()->GetShaderName(currentProgram);
	}

	// Print the first occurrence immediately
	if (state.count == 1)
	{
		fprintf(stderr, "GL CALLBACK: %s id = 0x%x, type = 0x%x, severity = 0x%x\n  [Active Shader %d: %s]\n  Message = %s\n",
			(type == GL_DEBUG_TYPE_ERROR ? "** GL ERROR **" : ""), id, type, severity, currentProgram, shaderName.c_str(), message);
		state.lastTime = now;
		
		// On the FIRST occurrence of the glUniformMatrix4fv error, dump all registered shaders
		if (id == 0x4b6) {
			fprintf(stderr, "\n=== SHADER REGISTRY DUMP ===\n");
			for (auto& [sid, sname] : ServiceLocator::GetAssetManager()->GetAllRegisteredShaders()) {
				fprintf(stderr, "  Program %u: [%s]\n", sid, sname.c_str());
			}
			fprintf(stderr, "=== END DUMP ===\n\n");
		}
		
		// Break here to catch the exact cause of the glUniform4f error
#ifdef _DEBUG
		if (std::string(message).find("glUniform4f") != std::string::npos) {
			abort();
		}
#endif
	}
	// For subsequent hits, throttle to once per second with a summary count
	else if (now - state.lastTime > 1.0)
	{
		fprintf(stderr, "GL CALLBACK [x%d more]: id = 0x%x\n  [Active Shader %d: %s]\n  Message = %s\n", 
			state.count - 1, id, currentProgram, shaderName.c_str(), message);
		state.lastTime = now;
		state.count = 1; // Reset count
	}
}

Application::Application()
	: pointLightCount(0), spotLightCount(0),
	  deltaTime(0.0f), lastTime(0.0f),
	  projection(1.0f)
{
}

Application::~Application()
{
	ServiceLocator::Provide((SceneManager*)nullptr);
	AudioSystem::GetInstance().Shutdown();
	PhysicsSystem::GetInstance().Shutdown();
}

bool Application::Init()
{
	ServiceLocator::Provide(&sceneManager);
	LoadGraphicsSettings();
	AudioSystem::GetInstance().Init();

	// Initialize ScriptEngine
	ScriptEngine::GetInstance().Init();
	ScriptEngine::GetInstance().ExecuteFile("Assets/scripts/test_script.lua");


	// Window
	mainWindow = Window(1920, 1080);
	if (mainWindow.Initialise() != 0) {
		MessageBoxA(nullptr, "The engine needs a graphics card and a driver with OpenGL 4.6.\n\nUpdate the graphics driver and try again. On a laptop with two graphics cards, choose the fast one for this program in the driver's settings.",
			"RAMY Engine", MB_OK | MB_ICONERROR);
		return false;
	}

	// Enable OpenGL Debug Output
	glEnable(GL_DEBUG_OUTPUT);
#ifdef _DEBUG
	glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);	// Reported inside the call that caused it; keeps the driver on this thread
#endif
	glDebugMessageCallback(MessageCallback, 0);

	// Camera
	camera = Camera(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), -90.0f, 0.0f, 5.0f, 0.25f);

	// Renderer (shaders + skybox)
	renderer.Init();
	sceneManager.SetMainShader(&renderer.GetMainShader());

	std::vector<std::string> skyboxFaces;
	skyboxFaces.push_back("Assets/Textures/Skybox_Cute/px.png");
	skyboxFaces.push_back("Assets/Textures/Skybox_Cute/nx.png");
	skyboxFaces.push_back("Assets/Textures/Skybox_Cute/py.png");
	skyboxFaces.push_back("Assets/Textures/Skybox_Cute/ny.png");
	skyboxFaces.push_back("Assets/Textures/Skybox_Cute/pz.png");
	skyboxFaces.push_back("Assets/Textures/Skybox_Cute/nz.png");
	renderer.LoadSkybox(skyboxFaces);

	// Resources
	LoadResources();

	// Scene
	SetupScene();

	// Projection
	UpdateProjection();

	// ImGui
	// This thread owns the GL context: GL work from worker threads is marshalled to it
	GpuDispatch::SetMainThread();
	// Initialize ImGui
	ImGui::CreateContext();
	ImNodes::CreateContext();
	ImGuiIO& io = ImGui::GetIO(); (void)io;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;       // Enable Keyboard Controls
	// Multi-viewport (docking branch): ImGui windows can leave the main window and become OS
	// windows of their own, e.g. the Script Editor on a second monitor. Layout code that works in
	// main-window coordinates offsets by GetMainViewport()->Pos.
	io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
	io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
	
	EditorTheme::LoadFonts();
	ImNodes::StyleColorsDark();
	session.Load(editorUI.GetWindowState());
	editorUI.SetSession(&session);
	editorUI.SetSurfaceAt([this](const glm::vec2& at, glm::vec3& hit) { return SurfaceAt(at, hit); });
	UpdateTheme();
	ImGui_ImplGlfw_InitForOpenGL(mainWindow.getWindow(), true);
	ImGui_ImplOpenGL3_Init("#version 460");

	// Viewport FBO initialization
	InitViewportFBO();

	// Post effects initialization
	InitPostEffects();
	editorUI.SetGraphicsSettings(&graphicsSettings);
	sceneManager.SetGraphicsSettings(&graphicsSettings);

	// Enable VSync — caps FPS to monitor refresh rate, prevents GPU from running at 100%
	glfwSwapInterval(graphicsSettings.vsync ? 1 : 0);
	vsyncApplied = graphicsSettings.vsync;
	renderScale.Init();
	savedSettings = std::make_unique<GraphicsSettings>();
	std::memcpy(savedSettings.get(), &graphicsSettings, sizeof(GraphicsSettings));

	// Initialize editor subsystems
	sceneManager.InitPicking((int)mainWindow.getBufferWidth(), (int)mainWindow.getBufferHeight());
	sceneManager.InitIcons();
	sceneManager.InitGizmo();
	assetBrowser.Init();
	scriptEditor.Init();

	sceneManager.SetLightArrays(pointLights, &pointLightCount, spotLights, &spotLightCount);

	PhysicsSystem::GetInstance().Init();

	return true;
}

void Application::LoadResources()
{
	plainTexture = Texture("Assets/Textures/grid_prototype.png");
	plainTexture.LoadTextureA();

	plainMaterial = Material(0.1f, 32.0f);
	plainMaterial.SetTiling(glm::vec2(10.0f, 10.0f));

	sceneManager.SetDefaultResources(&plainTexture, &plainMaterial);

	// Initial Directional Light - 4096 resolution for large landscapes
	mainLight = DirectionalLight(4096, 4096,
		1.0f, 1.0f, 1.0f,
		0.4f, 0.6f,
		-20.0f, -5.0f, 7.0f);
	// Shadow frustum: 250 units gives good coverage. Edge-based fading in shader handles smooth boundaries.
	mainLight.SetShadowFrustum(250.0f, 0.1f, 500.0f);
	spotLightCount = 0;
}

void Application::SetupScene()
{
	// Setup default scene: Directional Light + 100x1x100 Plane
	
	sceneManager.SetGraphicsSettings(&graphicsSettings);
	editorUI.SetGraphicsSettings(&graphicsSettings);
	
	// Create the main window
	GameObject* plane = new GameObject("Plane");
	plane->GetTransform().SetScale(glm::vec3(100.0f, 1.0f, 100.0f));
	plane->GetTransform().SetPosition(glm::vec3(0.0f, 0.0f, 0.0f));
	plane->SetMesh(PrimitiveGenerator::CreatePlane(256, 256));
	plane->SetPrimitiveType("Plane");
	sceneManager.AddObject(plane);

	GameObject* cube = new GameObject("Cube");
	cube->GetTransform().SetPosition(glm::vec3(0.0f, 1.5f, 0.0f));
	cube->SetMesh(PrimitiveGenerator::CreateCube());
	cube->SetPrimitiveType("Cube");
	sceneManager.AddObject(cube);

	// The editor camera frames the cube: in front of it, a little above, looking down at it
	camera.setYaw(-123.7f);
	camera.setPitch(-15.5f);
	camera.update();
	camera.Frame(cube->GetTransform().GetPosition(), 12.0f);

	// Reset Directional Light
	if (mainLight.GetDirectionPtr()) {
		*mainLight.GetDirectionPtr() = glm::vec3(-20.0f, -5.0f, 7.0f);
	}

	// Create Directional Light
	LightObject* sun = new LightObject("Sun", &mainLight);
	sceneManager.AddLight(sun);

	pointLightCount = 0;
	spotLightCount = 0;
}

void Application::UpdateProjection()
{
	float finalFarPlane = 20000.0f; // Stable 20km horizon
	projection = glm::perspective(glm::radians(60.0f),
		(GLfloat)mainWindow.getBufferWidth() / (GLfloat)mainWindow.getBufferHeight(),
		0.1f, finalFarPlane);
}

void Application::Run()
{
	bool quit = false;
	while (!quit)
	{
		// Input and Window system events
		glfwPollEvents();
		if (mainWindow.getShouldClose()) {
			glfwSetWindowShouldClose(mainWindow.getWindow(), GLFW_FALSE);
			session.AfterSaving(sceneManager, [&quit] { quit = true; });
		}

		// Timing
		GLfloat now = (GLfloat)glfwGetTime();
		deltaTime = std::min(now - lastTime, 0.25f);	// A scene that loaded for a minute is not a minute of flying
		lastTime = now;

		ServiceLocator::GetAssetManager()->Update();

		// Process deferred LOD generation (a few meshes per frame)
		extern void SceneManager_ProcessDeferredLODs();
		SceneManager_ProcessDeferredLODs();

		// Debug overlay timing
		debugOverlay.BeginFrame();
		debugOverlay.ResetCounters();

		// ImGui new frame
		ImGui_ImplOpenGL3_NewFrame();
		ImGui_ImplGlfw_NewFrame();
		
		// If cursor is captured for camera movement, tell ImGui to ignore mouse input
		// This prevents "hovering" over UI elements while flying around the scene
		ImGuiIO& io = ImGui::GetIO();
		if (!mainWindow.isCursorEnabled()) {
			io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
			io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX); // Teleport mouse far away so nothing is hovered
		} else {
			io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
		}

		UpdateTheme();	// Before the frame: it may have moved to another monitor
		ImGui::NewFrame();
		mainWindow.setEscapeBlocked(io.WantTextInput || sceneManager.GetActiveDragAxis() != 0 || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
		GpuDispatch::Drain(); // GL work background world generation is waiting for
		
		// Get physical framebuffer size (pixels) for 3D
		int fbw, fbh;
		glfwGetFramebufferSize(mainWindow.getWindow(), &fbw, &fbh);
		if (fbw == 0 || fbh == 0) { fbw = 1; fbh = 1; }

		// ========== Input: Editor vs Play Mode ==========
		int activeTab = editorUI.GetWindowState().activeViewportTab;

		if (playState == PlayState::PlayMode)
		{
			// Check for tab transitions to update cursor mode
			if (activeTab != lastActiveViewportTab)
			{
				if (activeTab == 0) // Switched to Scene tab
				{
					mainWindow.setCursorEnabled(true);
				}
				else if (activeTab == 1) // Switched to Game tab
				{
					Player* player = sceneManager.FindPlayer();
					if (player)
					{
						mainWindow.setCursorEnabled(false);
					}
					else
					{
						mainWindow.setCursorEnabled(true);
					}
				}
				lastActiveViewportTab = activeTab;
			}
			// Auto-attach RigidBodies to any object that has a Collider but no RigidBody
			// (Needed for Jolt physics to see procedural and existing colliders)
			for (auto* obj : sceneManager.GetObjects()) {
				if ((obj->GetComponent<BoxCollider>() || obj->GetComponent<CapsuleCollider>() || obj->GetComponent<MeshCollider>()) && !obj->GetComponent<RigidBody>()) {
					RigidBody* rb = obj->AddComponent<RigidBody>();
					rb->SetType(RigidBody::BodyType::Static);
				}
			}

			Player* player = sceneManager.FindPlayer();
			if (player && activeTab == 1)
			{
				player->Update(deltaTime, mainWindow, sceneManager, gameCamera);
			}

			PhysicsSystem::GetInstance().Update(deltaTime);

			// Script clock (Time.deltaTime / Time.time / Time.frameCount), then components
			ScriptEngine::GetInstance().BeginFrame(deltaTime);
			for (auto* obj : sceneManager.GetObjects()) {
				obj->UpdateComponents(deltaTime);
			}
			// Objects scripts spawned / destroyed during the loop above
			ScriptEngine::GetInstance().FlushDeferred(sceneManager);
		}

		// 2. Editor Camera Input (Only if Scene tab is active)
		if (activeTab == 0)
		{
			inputHandler.UpdateCamera(mainWindow, camera, deltaTime, editorUI, sceneManager.GetActiveDragAxis() != 0);
		}

		// Debug info
		debugOverlay.SetCameraInfo(camera.getCameraPosition(), camera.getCameraDirection());
		debugOverlay.SetSceneInfo((int)sceneManager.GetObjects().size(), (int)sceneManager.GetLights().size());
		debugOverlay.SetSelectionInfo(sceneManager.GetSelectedName());
		debugOverlay.SetViewportInfo(fbw, fbh);

		// Editor UI 
		// 1. Render Top Bar first
		editorUI.RenderMainMenuBar(sceneManager, sceneManager.GetNodeGraph(), &camera, playState == PlayState::PlayMode);
		session.BeginFrame(editorUI.GetWindowState(), sceneManager, playState == PlayState::PlayMode, ImGui::GetIO().Framerate,
			renderScale.GetGpuMs(), currentViewportWidth / (float)std::max(displayWidth, 1));

		// Define the progress callback for both loading projects and executing graphs
		std::string progressTitle = "Loading...";
		auto progressCallback = [&](float overallPct, float nodePct, const std::string& msg) {
			glfwPollEvents();
			ImGui_ImplOpenGL3_NewFrame();
			ImGui_ImplGlfw_NewFrame();
			ImGui::NewFrame();

			ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 28.0f, 0));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
			ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_PopupBg));
			ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::Accent);
			ImGui::Begin("ProgressWindow", nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar);

			ImGui::DockSpace(ImHashStr("EditorDock"), ImVec2(0, 0), ImGuiDockNodeFlags_KeepAliveOnly);	// The panels are not drawn meanwhile: they keep their places
			ImGui::PushFont(EditorTheme::Bold(), 0.0f);
			ImGui::TextUnformatted(progressTitle.c_str());
			ImGui::PopFont();
			ImGui::TextDisabled("%s", msg.c_str());

			ImGui::Spacing();
			char buf[32];
			snprintf(buf, sizeof(buf), "Overall: %d%%", (int)overallPct);
			ImGui::ProgressBar(overallPct / 100.0f, ImVec2(-1, 20), buf);

			ImGui::Spacing();
			snprintf(buf, sizeof(buf), "Detail: %d%%", (int)nodePct);
			ImGui::ProgressBar(nodePct / 100.0f, ImVec2(-1, 20), buf);

			ImGui::End();
			ImGui::PopStyleColor(2);
			ImGui::PopStyleVar();

			ImGui::Render();
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			// Purposefully DO NOT glClear so the app remains visible in the background
			ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
			RenderImGuiPlatformWindows();
			mainWindow.swapBuffers();
		};

		// forceLayout reset and sceneAction handling previously here were moved to the end of the loop.


		EditorUI::WindowState& uiState = editorUI.GetWindowState();

		// Update projection matrix based on FRESH viewport info
		glm::vec2 vSize = editorUI.GetViewportSize();
		int vWidth = (int)vSize.x;
		int vHeight = (int)vSize.y;
		if (vWidth < 2 || vHeight < 2) { vWidth = std::max(displayWidth, 64); vHeight = std::max(displayHeight, 64); }	// Not laid out yet, or closed to nothing
		displayWidth = vWidth;
		displayHeight = vHeight;

		float aspect = (float)vWidth / (float)vHeight;
		float finalFarPlane = 20000.0f; // Stable 20km horizon
		projection = glm::perspective(glm::radians(60.0f), aspect, 0.1f, finalFarPlane);

		// The scene is drawn at a share of the size it is shown at
		const float scale = renderScale.Update(graphicsSettings, deltaTime);
		const int sceneWidth = std::max(1, (int)std::lround(vWidth * scale)), sceneHeight = std::max(1, (int)std::lround(vHeight * scale));
		if (sceneWidth != currentViewportWidth || sceneHeight != currentViewportHeight)
		{
			ResizeViewportFBO(sceneWidth, sceneHeight);
			ResizeRefractionFBO(sceneWidth, sceneHeight); // Full resolution for crisp refraction
		}
		renderScale.BeginFrame();
		glm::mat4 view = camera.calculateViewMatrix();
		glm::vec3 activeCameraPos = camera.getCameraPosition();

		// Override the entire rendering pipeline to use the Game Camera if the Game Tab is active
		if (playState == PlayState::PlayMode && uiState.activeViewportTab == 1) {
			projection = glm::perspective(glm::radians(60.0f), aspect, 0.1f, 20000.0f);
			view = gameCamera.calculateViewMatrix();
			activeCameraPos = gameCamera.getCameraPosition();
		}
		{
			bool gameView = playState == PlayState::PlayMode && uiState.activeViewportTab == 1;
			glm::vec3 activeCamDir = gameView ? gameCamera.getCameraDirection() : camera.getCameraDirection();
			ScriptEngine::GetInstance().SetCamera(activeCameraPos, activeCamDir);
			AudioSystem::GetInstance().Update(activeCameraPos, activeCamDir);
		}

		// TAA: the scene pass draws with a sub-pixel jittered projection (the other passes, picking
		// and the editor overlays keep the plain one)
		glm::mat4 sceneProjection = taa.BeginFrame(projection, view, currentViewportWidth, currentViewportHeight,
			graphicsSettings.taaEnabled, viewportFBO);
		// Reflective objects hand their reflection to the SSR pass (attachments 2-4 of the viewport)
		reflections.BeginFrame(viewportFBO, currentViewportWidth, currentViewportHeight, graphicsSettings.ssrEnabled);

		// Main render pass — clear backbuffer (the part around the UI)
		glViewport(0, 0, fbw, fbh);
		glClearColor(0.12f, 0.12f, 0.12f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

		// Synchronize Graphics Settings
		sceneManager.SetRenderDistanceMultiplier(1.0f);
		sceneManager.SetShadowDistanceMultiplier(1.0f);

		// Update Frustum
		Frustum currentFrustum = Frustum::CreateFrustumFromMatrix(projection * view);

		if (graphicsSettings.debugFreezeCulling) {
			if (activeFrustum != &frozenFrustum) {
				frozenFrustum = currentFrustum;
				activeFrustum = &frozenFrustum;
			}
		} else {
			activeFrustum = nullptr; // Uses per-pass live frustum if null
		}

		// Tree impostors: bakes the missing ones (one per frame) before any pass draws them;
		// plants learn how they move in the wind, and the wind advances one frame
		sceneManager.UpdateImpostors(&graphicsSettings);
		renderer.SetFrameTime((float)glfwGetTime());
		renderer.UpdateWind(&graphicsSettings, deltaTime);

		// Shadow passes
		float shadowFar = graphicsSettings.shadowDistance;
		debugOverlay.BeginPass("Shadow Maps");
		renderer.DirectionalShadowMapPass(&mainLight, sceneManager, activeCameraPos, projection, view, 0.1f, shadowFar, &graphicsSettings);
		for (unsigned int i = 0; i < pointLightCount; i++) {
			if (currentFrustum.IsSphereVisible(pointLights[i].GetPosition(), pointLights[i].GetFarPlane())) {
				renderer.OmniShadowMapPass(&pointLights[i], sceneManager, &graphicsSettings);
			}
		}
		for (unsigned int i = 0; i < spotLightCount; i++) {
			if (currentFrustum.IsSphereVisible(spotLights[i].GetPosition(), spotLights[i].GetFarPlane())) {
				renderer.OmniShadowMapPass(&spotLights[i], sceneManager, &graphicsSettings);
			}
		}
		debugOverlay.EndPass("Shadow Maps");

		// Cloud shadows: before every lit pass (reflection, main, fog) samples them
		cloudShadows.Update(activeCameraPos, -glm::normalize(*mainLight.GetDirectionPtr()), graphicsSettings,
			clouds, (float)glfwGetTime(), [this]() { RenderQuad(); });
		// The atmosphere's sky view around the camera (the sky, the sky cubemap, the haze)
		renderer.UpdateAtmosphere(&graphicsSettings, mainLight, activeCameraPos);

		// Global illumination: voxels lit with this frame's shadows, probes traced through them
		// (before every lit pass reads the probes)
		debugOverlay.BeginPass("Global Illumination");
		globalIllumination.Update(sceneManager, activeCameraPos, view, mainLight, pointLights, pointLightCount,
			spotLights, spotLightCount, graphicsSettings, renderer.GetCullShaderID(),
			graphicsSettings.volumetricSkyEnabled ? renderer.GetProceduralSkyTextureID() : renderer.GetSkybox().GetTextureID());
		debugOverlay.EndPass("Global Illumination");

		// 1. Reflection pass (while water can be seen)
		const bool mirror = planarReflection.Update(sceneManager, activeCameraPos, projection, view, deltaTime);
		sceneManager.ClearPlanarReflection();
		if (mirror) {
			debugOverlay.BeginPass("Reflection");
			const float scale = glm::clamp(graphicsSettings.waterReflectionScale, 0.25f, 1.0f);
			planarReflection.Render(sceneManager, projection, view,
				std::max(1, (int)(currentViewportWidth * scale)), std::max(1, (int)(currentViewportHeight * scale)),
				[this]() { RenderQuad(); },
				[&](GLuint fbo, int w, int h, const glm::mat4& proj, const glm::mat4& mirroredView) { RenderSky(reflectionSky, fbo, w, h, proj, mirroredView, false); },
				[&](const glm::mat4& proj, int w, int h) {
					renderer.ReflectionPass(proj, view, activeCameraPos, sceneManager,
						mainLight, pointLights, pointLightCount, spotLights, spotLightCount, w, h, planarReflection.GetPlane(), &graphicsSettings);
				});
			debugOverlay.EndPass("Reflection");
		} else {
			reflectionSky.InvalidateHistory();
		}

		// 2. Final Scene Render (Viewport FBO)
		glBindFramebuffer(GL_FRAMEBUFFER, viewportFBO);
		glViewport(0, 0, currentViewportWidth, currentViewportHeight);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

		// Sky as the background of the viewport
		RenderSky(viewportSky, viewportFBO, currentViewportWidth, currentViewportHeight, projection, view, true);

		debugOverlay.BeginPass("Main Render");
		renderer.RenderPass(sceneProjection, view, activeCameraPos, sceneManager,
			mainLight, pointLights, pointLightCount, spotLights, spotLightCount, currentViewportWidth, currentViewportHeight, viewportDepth, planarReflection.GetColour(), refractionTexture, activeFrustum, &graphicsSettings);
		debugOverlay.EndPass("Main Render");

		// Ambient occlusion into the lit scene (before the fog: the air in front stays lit)
		if (graphicsSettings.aoEnabled)
		{
			debugOverlay.BeginPass("Ambient Occlusion");
			ambientOcclusion.Render(viewportFBO, viewportDepth, currentViewportWidth, currentViewportHeight,
				projection, graphicsSettings, [this]() { RenderQuad(); });
			debugOverlay.EndPass("Ambient Occlusion");
		}

		// Screen-space reflections over the probes, added onto the reflective surfaces
		if (graphicsSettings.ssrEnabled)
		{
			debugOverlay.BeginPass("Reflections");
			bool prevValid = prevSceneColor != 0 && prevSceneWidth == currentViewportWidth && prevSceneHeight == currentViewportHeight;
			reflections.Render(viewportFBO, viewportDepth, currentViewportWidth, currentViewportHeight, projection, view,
				activeCameraPos, prevValid ? prevSceneColor : 0, prevSceneViewProj, graphicsSettings, [this]() { RenderQuad(); });
			debugOverlay.EndPass("Reflections");
		}

		// Aerial perspective: the scene fades into the air with its distance (before the local fog,
		// which lies in front of it)
		if (graphicsSettings.volumetricSkyEnabled && graphicsSettings.physicalAtmosphere &&
			graphicsSettings.skyboxType == SkyboxType::Atmospheric)
		{
			debugOverlay.BeginPass("Aerial Perspective");
			glBindFramebuffer(GL_FRAMEBUFFER, viewportFBO);
			glViewport(0, 0, currentViewportWidth, currentViewportHeight);
			renderer.GetAtmosphere().ApplyAerialPerspective(viewportDepth, projection, view, activeCameraPos, graphicsSettings);
			debugOverlay.EndPass("Aerial Perspective");
		}

		// Volumetric fog over the finished scene (before the screen-space god rays)
		if (graphicsSettings.volumetricFogEnabled)
		{
			debugOverlay.BeginPass("Volumetric Fog");
			glBindFramebuffer(GL_FRAMEBUFFER, viewportFBO);
			glViewport(0, 0, currentViewportWidth, currentViewportHeight);
			volumetricFog.Render(projection, view, activeCameraPos, mainLight, viewportDepth,
				currentViewportWidth, currentViewportHeight, graphicsSettings, (float)glfwGetTime());
			debugOverlay.EndPass("Volumetric Fog");
		}
		
		glBindFramebuffer(GL_FRAMEBUFFER, 0);




		// GOD RAYS PASS
		if (graphicsSettings.godraysEnabled)
		{
			debugOverlay.BeginPass("God Rays");
			glBindFramebuffer(GL_FRAMEBUFFER, viewportFBO);
			glViewport(0, 0, currentViewportWidth, currentViewportHeight);
			
			glDisable(GL_DEPTH_TEST);
			glEnable(GL_BLEND);
			glBlendFunc(GL_ONE, GL_ONE); // Additive blending for god rays

			godrayShader.UseShader();
			
			// Matrices
			glUniformMatrix4fv(glGetUniformLocation(godrayShader.GetShaderID(), "projection"), 1, GL_FALSE, glm::value_ptr(projection));
			glUniformMatrix4fv(glGetUniformLocation(godrayShader.GetShaderID(), "view"), 1, GL_FALSE, glm::value_ptr(view));
			
			glm::mat4 invProj = glm::inverse(projection);
			glm::mat4 invView = glm::inverse(view);
			glUniformMatrix4fv(glGetUniformLocation(godrayShader.GetShaderID(), "invProjection"), 1, GL_FALSE, glm::value_ptr(invProj));
			glUniformMatrix4fv(glGetUniformLocation(godrayShader.GetShaderID(), "invView"), 1, GL_FALSE, glm::value_ptr(invView));

			// Sun data
			glm::vec3 sunDir = *mainLight.GetDirectionPtr();
			glm::vec3 dirToSun = -glm::normalize(sunDir);
			glUniform3fv(glGetUniformLocation(godrayShader.GetShaderID(), "sunDir"), 1, glm::value_ptr(dirToSun));
			glm::vec3 godraySun = mainLight.GetRenderColour();
			glUniform3fv(glGetUniformLocation(godrayShader.GetShaderID(), "sunColor"), 1, glm::value_ptr(godraySun));
			glUniform1i(glGetUniformLocation(godrayShader.GetShaderID(), "skyDrawsSun"), graphicsSettings.volumetricSkyEnabled
				&& graphicsSettings.skyboxType == SkyboxType::Atmospheric && graphicsSettings.physicalAtmosphere ? 1 : 0);

			// God ray parameters - Linked to sun intensity (Ambient + Diffuse)
			float sunIntensity = *mainLight.GetAmbientIntensityPtr() + *mainLight.GetDiffuseIntensityPtr();
			glUniform1f(glGetUniformLocation(godrayShader.GetShaderID(), "exposure"), sunIntensity * 0.036f);
			glUniform1f(glGetUniformLocation(godrayShader.GetShaderID(), "decay"), graphicsSettings.godraysDecay);
			glUniform1f(glGetUniformLocation(godrayShader.GetShaderID(), "density"), graphicsSettings.godraysDensity);
			glUniform1f(glGetUniformLocation(godrayShader.GetShaderID(), "weight"), sunIntensity * 0.014f);
			glUniform1f(glGetUniformLocation(godrayShader.GetShaderID(), "sunRays"), graphicsSettings.sunRays);
			glUniform1f(glGetUniformLocation(godrayShader.GetShaderID(), "sunSize"), graphicsSettings.sunSize);

			// Depth map
			glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, viewportDepth);
			glUniform1i(glGetUniformLocation(godrayShader.GetShaderID(), "depthMap"), 0);

			// Cloud transmittance (alpha of the accumulated sky) turns cloud gaps into light shafts
			bool cloudMask = graphicsSettings.volumetricSkyEnabled && graphicsSettings.cloudsEnabled
				&& graphicsSettings.skyboxType == SkyboxType::Atmospheric && viewportSky.GetTexture() != 0;
			glActiveTexture(GL_TEXTURE1);
			glBindTexture(GL_TEXTURE_2D, cloudMask ? viewportSky.GetTexture() : 0);
			glUniform1i(glGetUniformLocation(godrayShader.GetShaderID(), "cloudMask"), 1);
			glUniform1i(glGetUniformLocation(godrayShader.GetShaderID(), "useCloudMask"), cloudMask ? 1 : 0);
			glActiveTexture(GL_TEXTURE0);

			RenderQuad();

			glDisable(GL_BLEND);
			glEnable(GL_DEPTH_TEST);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			debugOverlay.EndPass("God Rays");
		}

		// Temporal anti-aliasing of the finished HDR scene, then exposure, tone mapping and
		// sharpening into the viewport (before the icons and the editor overlays)
		GLuint hdrImage = 0;
		if (graphicsSettings.taaEnabled)
		{
			debugOverlay.BeginPass("TAA");
			hdrImage = taa.Resolve(viewportTexture, viewportDepth, currentViewportWidth, currentViewportHeight,
				[this]() { RenderQuad(); });
			debugOverlay.EndPass("TAA");
		}
		debugOverlay.BeginPass("Tone Mapping");
		postProcess.SetExtraExposure(renderer.GetAtmosphereExposure());
		postProcess.Apply(hdrImage, viewportTexture, viewportFBO, currentViewportWidth, currentViewportHeight,
			graphicsSettings, deltaTime, hdrImage ? graphicsSettings.taaSharpness : 0.0f, [this]() { RenderQuad(); });
		debugOverlay.EndPass("Tone Mapping");
		// This frame's HDR scene: what next frame's reflections see
		prevSceneColor = hdrImage ? hdrImage : postProcess.GetScratch();
		prevSceneViewProj = projection * view;
		prevSceneWidth = currentViewportWidth;
		prevSceneHeight = currentViewportHeight;
		const GLuint shownTexture = renderScale.Present(viewportTexture, currentViewportWidth, currentViewportHeight,
			displayWidth, displayHeight, graphicsSettings.upscaleSharpness, [this]() { RenderQuad(); });
		renderScale.EndFrame();

		// Scene Selection (Move before depth clear so we can use scene depth)
		if (activeTab == 0)
		{
			inputHandler.UpdateEditor(mainWindow, camera, sceneManager, projection, editorUI, viewportFBO,
				glm::ivec2(currentViewportWidth, currentViewportHeight));
		}

		// Render gizmos/icons AFTER SSAO so depth buffer had valid object data for SSAO
		if (activeTab == 0)
		{
			glBindFramebuffer(GL_FRAMEBUFFER, renderScale.GetFBO());
			glViewport(0, 0, displayWidth, displayHeight);
			glClear(GL_DEPTH_BUFFER_BIT); // Always render gizmos/icons on top of the scene
			sceneManager.RenderIcons(projection, view);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
		}

		// Both Scene and Game tabs now use the same fully-featured viewport texture. 
		// The active camera is seamlessly swapped in the main pipeline depending on the active tab.
		editorUI.Render(sceneManager, projection, view, camera.getCameraPosition(), shownTexture, &camera, &inputHandler, shownTexture, playState == PlayState::PlayMode);
		
		NodeEditorAction graphAction = NodeEditorAction::None;
		if (!uiState.viewportOnly) {
			assetBrowser.Render(sceneManager, uiState);
			graphAction = nodeEditorUI.Render(sceneManager, &plainTexture, &plainMaterial, uiState);
			nodeBuilderUI.Render(sceneManager.GetNodeGraph(), uiState);
			scriptEditor.Render(sceneManager, uiState.isScriptEditorOpen);
			editorUI.RenderGraphicsSettings(&sceneManager);
			EditorLog::RenderConsole(&uiState.isConsoleOpen);
		}
		session.RenderDialogs(uiState, sceneManager, [this] { return SaveSceneFile(false); },
			[this](const std::string& path) { editorUI.RequestSceneLoad(path); });
		EditorLog::RenderToasts();

		// Editor picking & gizmo (REMOVED: moved up)

		glUseProgram(0);

		// Debug overlay end timing
		debugOverlay.EndFrame();

		// Debug overlay + ImGui render
		if (!uiState.viewportOnly) debugOverlay.Render(uiState);

		ImGui::Render();

		ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
		if (onFrame) onFrame(frameNumber++, *this);
		RenderImGuiPlatformWindows();

		// UpdateProjection() was removed here as it is now handled at the start of the loop with dynamic far planes

		mainWindow.swapBuffers();

		if (vsyncApplied != graphicsSettings.vsync) {
			vsyncApplied = graphicsSettings.vsync;
			glfwSwapInterval(vsyncApplied ? 1 : 0);
		}
		{
			// Another program in front: it gets the graphics card (a game being played goes on)
			int limit = graphicsSettings.frameLimit;
			if (playState != PlayState::PlayMode && graphicsSettings.backgroundFps > 0 && !FramePacer::ProgramInFront())
				limit = limit > 0 ? std::min(limit, graphicsSettings.backgroundFps) : graphicsSettings.backgroundFps;
			framePacer.Wait(limit);
		}
		SaveChangedSettings();

		// A scene opened from the Project window
		{
			std::string sceneToOpen = assetBrowser.TakeSceneOpenRequest();
			if (!sceneToOpen.empty()) editorUI.RequestSceneLoad(sceneToOpen);
		}

		// Handle pending scene file actions. What would lose unsaved work asks first, and goes on
		// from here once that is answered
		const auto asked = editorUI.GetPendingSceneAction();
		if (asked != EditorUI::SceneAction::None)
		{
			std::string path = editorUI.GetPendingScenePath();
			editorUI.ClearPendingSceneAction();
			if (asked == EditorUI::SceneAction::Save || asked == EditorUI::SceneAction::SaveAs) SaveSceneFile(asked == EditorUI::SceneAction::SaveAs);
			else {
				if (playState == PlayState::PlayMode) StopPlayMode();
				session.AfterSaving(sceneManager, [this, asked, path] { nextSceneAction = asked; nextScenePath = path; });
			}
		}
		if (nextSceneAction != EditorUI::SceneAction::None)
		{
			const auto action = nextSceneAction;
			nextSceneAction = EditorUI::SceneAction::None;
			if (action == EditorUI::SceneAction::Open) nextScenePath = SceneSerializer::OpenFileDialog();
			if (action == EditorUI::SceneAction::New) NewScene();
			else if (!nextScenePath.empty()) {
				progressTitle = "Opening " + std::filesystem::path(nextScenePath).stem().string();
				OpenScene(nextScenePath, progressCallback);
			}
		}
		if (session.AutosaveDue(sceneManager, playState == PlayState::PlayMode)) {
			const std::string copy = session.AutosavePath();
			if (SceneSerializer::SaveScene(copy, sceneManager, &camera)) printf("[Editor] Unsaved changes copied to %s\n", copy.c_str());
		}
		{
			const std::string title = session.SceneName() + (sceneManager.GetUndoManager().IsDirty() ? "* - RAMY Engine" : " - RAMY Engine");
			if (title != windowTitle) { windowTitle = title; glfwSetWindowTitle(mainWindow.getWindow(), title.c_str()); }
		}

		if (graphAction == NodeEditorAction::ExecutePipeline) {
			progressTitle = "Executing Pipeline...";
			sceneManager.ExecutePipeline(&plainTexture, &plainMaterial, progressCallback);
		}
		else if (graphAction == NodeEditorAction::ExecuteActiveTab) {
			progressTitle = "Executing Active Tab...";
			sceneManager.GetNodeGraph().Execute(sceneManager, &plainTexture, &plainMaterial, progressCallback);
		}
		// Running changes the graphs' state (seeds rolled, what nodes own): not an edit to undo
		if (graphAction != NodeEditorAction::None) {
			nodeEditorUI.OnGraphsExecuted(sceneManager);
			sceneManager.GetUndoManager().MarkDirty();
		}

		// Handle pending Play/Stop actions
		auto playAction = editorUI.GetPendingPlayAction();
		if (playAction != EditorUI::PlayAction::None)
		{
			if (playAction == EditorUI::PlayAction::Play)
			{
				StartPlayMode();
			}
			else if (playAction == EditorUI::PlayAction::Stop)
			{
				StopPlayMode();
			}
			editorUI.ClearPendingPlayAction();
		}
	}

	if (playState == PlayState::PlayMode) StopPlayMode();
	SaveGraphicsSettings();
	session.Save(editorUI.GetWindowState());
}

bool Application::SaveSceneFile(bool chooseName)
{
	if (playState == PlayState::PlayMode) {
		EditorLog::Toast(EditorLog::Level::Warning, "Stop the game to save: the scene is not where you left it while it runs.");
		return false;
	}
	std::string path = chooseName ? "" : session.ScenePath();
	if (path.empty()) path = SceneSerializer::SaveFileDialog();
	if (path.empty()) return false;
	if (!SceneSerializer::SaveScene(path, sceneManager, &camera)) {
		EditorLog::Toast(EditorLog::Level::Error, "The scene could not be saved. The file is as it was before; the Console says why.");
		return false;
	}
	sceneManager.GetUndoManager().MarkSaved();
	session.SceneOpened(path);
	session.Save(editorUI.GetWindowState());
	EditorLog::Toast(EditorLog::Level::Success, "Saved " + session.SceneName());
	return true;
}

void Application::NewScene()
{
	sceneManager.Clear();
	pointLightCount = 0;
	spotLightCount = 0;
	SetupScene();
	SceneReplaced("");
}

void Application::OpenScene(const std::string& path, const std::function<void(float, float, const std::string&)>& progress)
{
	bool opened = false;
	try {
		opened = SceneSerializer::LoadScene(path, sceneManager, mainLight, pointLights, pointLightCount, spotLights, spotLightCount,
			&plainTexture, &plainMaterial, &camera, progress);
	}
	catch (const std::exception& e) {
		// Half a scene is worse than none
		printf("[Application] ERROR: %s could not be opened: %s\n", path.c_str(), e.what());
		NewScene();
	}
	if (!opened) {
		EditorLog::Toast(EditorLog::Level::Error, std::filesystem::path(path).filename().string() + " could not be opened. The Console says why.");
		return;
	}
	SceneReplaced(path);
}

void Application::SceneReplaced(const std::string& path)
{
	globalIllumination.Invalidate();
	volumetricFog.InvalidateHistory(); taa.Invalidate(); planarReflection.InvalidateHistory(); postProcess.Invalidate(); prevSceneColor = 0;
	nodeEditorUI.ResetHistory(); // Graph undo belongs to the old scene
	sceneManager.GetUndoManager().MarkSaved();
	session.SceneOpened(path);
	session.Save(editorUI.GetWindowState());
}

void Application::SaveChangedSettings()
{
	// Kept as they are changed, not only at the end: a crash does not lose them
	if (std::memcmp(savedSettings.get(), &graphicsSettings, sizeof(GraphicsSettings)) == 0) { settingsChangedFor = 0.0f; return; }
	settingsChangedFor += deltaTime;
	if (settingsChangedFor < 2.0f || ImGui::IsAnyItemActive()) return;
	SaveGraphicsSettings();
	std::memcpy(savedSettings.get(), &graphicsSettings, sizeof(GraphicsSettings));
}

void Application::UpdateTheme()
{
	float monitorX = 1.0f, monitorY = 1.0f;
	glfwGetWindowContentScale(mainWindow.getWindow(), &monitorX, &monitorY);
	const bool playing = playState == PlayState::PlayMode;
	if (themeScale == session.uiScale && themeMonitor == monitorX && themePlaying == playing) return;
	themeScale = session.uiScale;
	themeMonitor = monitorX;
	themePlaying = playing;
	EditorTheme::Apply(themeScale, themeMonitor, playing);
}

bool Application::SurfaceAt(const glm::vec2& at, glm::vec3& hit)
{
	if (displayWidth < 1 || displayHeight < 1) return false;
	const glm::vec2 uv(at.x / displayWidth, 1.0f - at.y / displayHeight);
	if (uv.x < 0.0f || uv.y < 0.0f || uv.x >= 1.0f || uv.y >= 1.0f) return false;
	float depth = 1.0f;
	glBindFramebuffer(GL_READ_FRAMEBUFFER, viewportFBO);
	glReadPixels((int)(uv.x * currentViewportWidth), (int)(uv.y * currentViewportHeight), 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
	if (depth >= 1.0f || depth <= 0.0f) return false;
	const glm::vec4 world = glm::inverse(prevSceneViewProj) * glm::vec4(uv.x * 2.0f - 1.0f, uv.y * 2.0f - 1.0f, depth * 2.0f - 1.0f, 1.0f);
	hit = glm::vec3(world) / world.w;
	return std::isfinite(hit.x + hit.y + hit.z);
}

void Application::InitViewportFBO()
{
	int w = (int)mainWindow.getBufferWidth();
	int h = (int)mainWindow.getBufferHeight();
	if (w < 1) w = 1;
	if (h < 1) h = 1;

	currentViewportWidth = w;
	currentViewportHeight = h;

	glGenFramebuffers(1, &viewportFBO);
	glBindFramebuffer(GL_FRAMEBUFFER, viewportFBO);

	glGenTextures(1, &viewportTexture);
	glBindTexture(GL_TEXTURE_2D, viewportTexture);
	// HDR: the lights above 1 survive until the tone mapping (PostProcess) instead of clipping
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, viewportTexture, 0);

	glGenTextures(1, &viewportDepth);
	glBindTexture(GL_TEXTURE_2D, viewportDepth);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	// No wrap values needed for simple clamping usually, but good practice:
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, viewportDepth, 0);

	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		printf("Viewport Framebuffer not complete!\n");

	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	InitRefractionFBO();
}

void Application::InitRefractionFBO()
{
	glGenTextures(1, &refractionTexture);
	glBindTexture(GL_TEXTURE_2D, refractionTexture);
	
	refractionWidth = 1920; 
	refractionHeight = 1080;

	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, refractionWidth, refractionHeight, 0, GL_RGBA, GL_HALF_FLOAT, NULL); // Copy of the HDR viewport
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

void Application::ResizeRefractionFBO(int width, int height)
{
	if (refractionTexture == 0 || width <= 0 || height <= 0) return;
	if (width == refractionWidth && height == refractionHeight) return;

	refractionWidth = width;
	refractionHeight = height;

	glBindTexture(GL_TEXTURE_2D, refractionTexture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, refractionWidth, refractionHeight, 0, GL_RGBA, GL_HALF_FLOAT, NULL); // Copy of the HDR viewport
}

void Application::ResizeViewportFBO(int width, int height)
{
	if (width < 1) width = 1;
	if (height < 1) height = 1;

	if (width == currentViewportWidth && height == currentViewportHeight && viewportTexture != 0) return;

	currentViewportWidth = width;
	currentViewportHeight = height;

	// Update Texture
	glBindTexture(GL_TEXTURE_2D, viewportTexture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

	// Update Depth Buffer Texture
	glBindTexture(GL_TEXTURE_2D, viewportDepth);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);

	printf("Viewport FBO resized to %dx%d\n", width, height);
}

void Application::InitPostEffects()
{
	auto am = ServiceLocator::GetAssetManager();
	godrayShader.CreateFromFiles(am->GetShaderPath("godrays.vert").c_str(), am->GetShaderPath("godrays.frag").c_str());
	volumetricSkyShader.CreateFromFiles(am->GetShaderPath("volumetric_sky.vert").c_str(), am->GetShaderPath("volumetric_sky.frag").c_str());
	universeSkyShader.CreateFromFiles(am->GetShaderPath("volumetric_sky.vert").c_str(), am->GetShaderPath("universe_sky.frag").c_str());
	viewportSky.Init();
	reflectionSky.Init();
	clouds.Init();
	// The renderer's sky cubemap (water and material reflections) draws the same clouds
	renderer.SetClouds(&clouds);
	cloudShadows.Init();
	taa.Init();
	postProcess.Init();
	ambientOcclusion.Init();
	reflections.Init();
	globalIllumination.Init();
}

void Application::RenderSky(SkyPass& pass, GLuint fbo, int width, int height, const glm::mat4& proj, const glm::mat4& vw, bool sunDisc)
{
	if (!graphicsSettings.volumetricSkyEnabled) return;
	if (graphicsSettings.skyboxType == SkyboxType::Atmospheric) {
		// The sun's disc, the moon and the stars, but not in a mirror: the water adds the sun's glint itself
		SkyPass::Celestial celestial;
		if (sunDisc && graphicsSettings.physicalAtmosphere) {
			celestial.atmosphere = &renderer.GetAtmosphere();
			celestial.toSun = -glm::normalize(*mainLight.GetDirectionPtr());
			celestial.cameraPos = glm::vec3(glm::inverse(vw)[3]);
			celestial.time = (float)glfwGetTime();
			celestial.sunSize = graphicsSettings.sunSize;
			celestial.sunGlow = graphicsSettings.sunGlow;
		}
		pass.Render(fbo, width, height, proj, vw,
			[&](const glm::mat4& invProj, const glm::mat4& invView, int frame) { SetAtmosphericSkyUniforms(invProj, invView, frame); }, celestial, renderer.GetWind().GetCloudDrift(),
			[this]() { RenderQuad(); });
		return;
	}
	pass.InvalidateHistory();
	if (graphicsSettings.skyboxType == SkyboxType::Universe) {
		universeSkyShader.UseShader();
		const GLuint id = universeSkyShader.GetShaderID();
		glUniformMatrix4fv(glGetUniformLocation(id, "invProjection"), 1, GL_FALSE, glm::value_ptr(glm::inverse(proj)));
		glUniformMatrix4fv(glGetUniformLocation(id, "invView"), 1, GL_FALSE, glm::value_ptr(glm::inverse(vw)));
		glUniform1f(glGetUniformLocation(id, "time"), (float)glfwGetTime());
		glUniform1f(glGetUniformLocation(id, "starDensity"), graphicsSettings.universeStarDensity);
		glUniform1f(glGetUniformLocation(id, "starBrightness"), graphicsSettings.universeStarBrightness);
		glUniform1f(glGetUniformLocation(id, "nebulaIntensity"), graphicsSettings.universeNebulaIntensity);
		glUniform1f(glGetUniformLocation(id, "universeSpeed"), graphicsSettings.universeSpeed);
		glUniform3fv(glGetUniformLocation(id, "nebulaColor1"), 1, glm::value_ptr(graphicsSettings.universeNebulaColor1));
		glUniform3fv(glGetUniformLocation(id, "nebulaColor2"), 1, glm::value_ptr(graphicsSettings.universeNebulaColor2));
	}
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glViewport(0, 0, width, height);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	RenderQuad();
	glEnable(GL_DEPTH_TEST);
}

void Application::SetAtmosphericSkyUniforms(const glm::mat4& invProj, const glm::mat4& invView, int jitterFrame)
{
	volumetricSkyShader.UseShader();
	GLuint id = volumetricSkyShader.GetShaderID();
	glUniformMatrix4fv(glGetUniformLocation(id, "invProjection"), 1, GL_FALSE, glm::value_ptr(invProj));
	glUniformMatrix4fv(glGetUniformLocation(id, "invView"), 1, GL_FALSE, glm::value_ptr(invView));

	glm::vec3 dirToSun = -glm::normalize(*mainLight.GetDirectionPtr());
	glUniform3fv(glGetUniformLocation(id, "sunDir"), 1, glm::value_ptr(dirToSun));
	glUniform3fv(glGetUniformLocation(id, "sunColor"), 1, glm::value_ptr(*mainLight.GetColourPtr()));

	glUniform1i(glGetUniformLocation(id, "jitterFrame"), jitterFrame);
	glUniform1i(glGetUniformLocation(id, "cloudsEnabled"), graphicsSettings.cloudsEnabled ? 1 : 0);
	glUniform3fv(glGetUniformLocation(id, "zenithDay"), 1, glm::value_ptr(graphicsSettings.zenithDay));
	glUniform3fv(glGetUniformLocation(id, "horizonDay"), 1, glm::value_ptr(graphicsSettings.horizonDay));
	glUniform3fv(glGetUniformLocation(id, "zenithSunset"), 1, glm::value_ptr(graphicsSettings.zenithSunset));
	glUniform3fv(glGetUniformLocation(id, "horizonSunset"), 1, glm::value_ptr(graphicsSettings.horizonSunset));
	glUniform3fv(glGetUniformLocation(id, "zenithNight"), 1, glm::value_ptr(graphicsSettings.zenithNight));
	glUniform3fv(glGetUniformLocation(id, "horizonNight"), 1, glm::value_ptr(graphicsSettings.horizonNight));
	glUniform1i(glGetUniformLocation(id, "physicalAtmosphere"), graphicsSettings.physicalAtmosphere ? 1 : 0);
	glUniform3fv(glGetUniformLocation(id, "cameraWorldPos"), 1, glm::value_ptr(glm::vec3(invView[3])));
	renderer.GetAtmosphere().Bind(id);

	clouds.Bind(id, graphicsSettings, (float)glfwGetTime());
}

void Application::RenderQuad()
{
	if (quadVAO == 0)
	{
		float quadVertices[] = {
			// positions        // texture Coords
			-1.0f,  1.0f, 0.0f, 0.0f, 1.0f,
			-1.0f, -1.0f, 0.0f, 0.0f, 0.0f,
			 1.0f,  1.0f, 0.0f, 1.0f, 1.0f,
			 1.0f, -1.0f, 0.0f, 1.0f, 0.0f,
		};
		glGenVertexArrays(1, &quadVAO);
		glGenBuffers(1, &quadVBO);
		glBindVertexArray(quadVAO);
		glBindBuffer(GL_ARRAY_BUFFER, quadVBO);
		glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), &quadVertices, GL_STATIC_DRAW);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
		glEnableVertexAttribArray(1);
		glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(3 * sizeof(float)));
	}
	glBindVertexArray(quadVAO);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glBindVertexArray(0);
}

void Application::LoadGraphicsSettings()
{
	std::ifstream file("graphics_settings.json");
	if (!file.is_open()) return;

	nlohmann::json j;
	try {
		file >> j;
		


		for (int i = 0; i < 3; i++) {
			std::string n = std::to_string(i);
			if (j.contains("lod" + n + "Enabled")) graphicsSettings.lodEnabled[i] = j["lod" + n + "Enabled"];
			if (j.contains("lod" + n + "Distance")) graphicsSettings.lodDistance[i] = j["lod" + n + "Distance"];
		}
		if (j.contains("renderScale")) graphicsSettings.renderScale = j["renderScale"];
		if (j.contains("upscaleSharpness")) graphicsSettings.upscaleSharpness = j["upscaleSharpness"];
		if (j.contains("dynamicResolution")) graphicsSettings.dynamicResolution = j["dynamicResolution"];
		if (j.contains("minRenderScale")) graphicsSettings.minRenderScale = j["minRenderScale"];
		if (j.contains("targetFps")) graphicsSettings.targetFps = j["targetFps"];
		if (j.contains("vsync")) graphicsSettings.vsync = j["vsync"];
		if (j.contains("frameLimit")) graphicsSettings.frameLimit = j["frameLimit"];
		if (j.contains("backgroundFps")) graphicsSettings.backgroundFps = j["backgroundFps"];
		if (j.contains("lodCrossfade")) graphicsSettings.lodCrossfade = j["lodCrossfade"];
		if (j.contains("taaEnabled")) graphicsSettings.taaEnabled = j["taaEnabled"];
		if (j.contains("taaSharpness")) graphicsSettings.taaSharpness = j["taaSharpness"];
		if (j.contains("aoEnabled")) graphicsSettings.aoEnabled = j["aoEnabled"];
		if (j.contains("ssrEnabled")) graphicsSettings.ssrEnabled = j["ssrEnabled"];
		if (j.contains("giEnabled")) graphicsSettings.giEnabled = j["giEnabled"];
		if (j.contains("giQuality")) graphicsSettings.giQuality = j["giQuality"];
		if (j.contains("giIntensity")) graphicsSettings.giIntensity = j["giIntensity"];
		if (j.contains("giBounce")) graphicsSettings.giBounce = j["giBounce"];
		if (j.contains("giSkyColour")) graphicsSettings.giSkyColour = j["giSkyColour"];
		if (j.contains("ssrMaxDistance")) graphicsSettings.ssrMaxDistance = j["ssrMaxDistance"];
		if (j.contains("probeFacesPerFrame")) graphicsSettings.probeFacesPerFrame = j["probeFacesPerFrame"];
		if (j.contains("aoRadius")) graphicsSettings.aoRadius = j["aoRadius"];
		if (j.contains("aoStrength")) graphicsSettings.aoStrength = j["aoStrength"];
		if (j.contains("tonemapper")) graphicsSettings.tonemapper = j["tonemapper"];
		if (j.contains("autoExposure")) graphicsSettings.autoExposure = j["autoExposure"];
		if (j.contains("exposureCompensation")) graphicsSettings.exposureCompensation = j["exposureCompensation"];
		if (j.contains("exposureKey")) graphicsSettings.exposureKey = j["exposureKey"];
		if (j.contains("exposureStrength")) graphicsSettings.exposureStrength = j["exposureStrength"];
		if (j.contains("exposureRange")) graphicsSettings.exposureRange = j["exposureRange"];
		if (j.contains("exposureAdaptSpeed")) graphicsSettings.exposureAdaptSpeed = j["exposureAdaptSpeed"];
		if (j.contains("bloomIntensity")) graphicsSettings.bloomIntensity = j["bloomIntensity"];
		if (j.contains("bloomSpread")) graphicsSettings.bloomSpread = j["bloomSpread"];
		if (j.contains("sunSize")) graphicsSettings.sunSize = j["sunSize"];
		if (j.contains("sunGlow")) graphicsSettings.sunGlow = j["sunGlow"];
		if (j.contains("sunRays")) graphicsSettings.sunRays = j["sunRays"];
		if (j.contains("renderDistance")) graphicsSettings.renderDistance = j["renderDistance"];
		if (j.contains("detailDistance")) graphicsSettings.detailDistance = j["detailDistance"];
		if (j.contains("detailDensity")) graphicsSettings.detailDensity = j["detailDensity"];
		if (j.contains("impostors")) graphicsSettings.impostors = j["impostors"];
		if (j.contains("impostorResolution")) graphicsSettings.impostorResolution = j["impostorResolution"];
		if (j.contains("waterReflectionScale")) graphicsSettings.waterReflectionScale = j["waterReflectionScale"];
		if (j.contains("waterCaustics")) graphicsSettings.waterCaustics = j["waterCaustics"];
		if (j.contains("shadowSpreadUpdates")) graphicsSettings.shadowSpreadUpdates = j["shadowSpreadUpdates"];
		if (j.contains("waterDetail")) graphicsSettings.waterDetail = j["waterDetail"];
		if (j.contains("windSpeed")) graphicsSettings.windSpeed = j["windSpeed"];
		if (j.contains("windDirection")) graphicsSettings.windDirection = j["windDirection"];
		if (j.contains("windGustiness")) graphicsSettings.windGustiness = j["windGustiness"];
		if (j.contains("windTurbulence")) graphicsSettings.windTurbulence = j["windTurbulence"];
		if (j.contains("windTreeSway")) graphicsSettings.windTreeSway = j["windTreeSway"];
		if (j.contains("windLeafFlutter")) graphicsSettings.windLeafFlutter = j["windLeafFlutter"];
		if (j.contains("windGrassBend")) graphicsSettings.windGrassBend = j["windGrassBend"];
		if (j.contains("shadowDistance")) graphicsSettings.shadowDistance = j["shadowDistance"];
		if (j.contains("shadowCascades")) graphicsSettings.shadowCascades = j["shadowCascades"];
		if (j.contains("shadowResolution")) graphicsSettings.shadowResolution = j["shadowResolution"];
		if (j.contains("shadowCascadeSplit")) graphicsSettings.shadowCascadeSplit = j["shadowCascadeSplit"];
		if (j.contains("shadowLodBias")) graphicsSettings.shadowLodBias = j["shadowLodBias"];
		if (j.contains("detailShadowDistance")) graphicsSettings.detailShadowDistance = j["detailShadowDistance"];

		if (j.contains("godraysEnabled")) graphicsSettings.godraysEnabled = j["godraysEnabled"];
		if (j.contains("godraysDecay")) graphicsSettings.godraysDecay = j["godraysDecay"];
		if (j.contains("godraysDensity")) graphicsSettings.godraysDensity = j["godraysDensity"];

		if (j.contains("volumetricFogEnabled")) graphicsSettings.volumetricFogEnabled = j["volumetricFogEnabled"];
		if (j.contains("fogQuality")) graphicsSettings.fogQuality = j["fogQuality"];
		if (j.contains("fogDensity")) graphicsSettings.fogDensity = j["fogDensity"];
		if (j.contains("fogBaseHeight")) graphicsSettings.fogBaseHeight = j["fogBaseHeight"];
		if (j.contains("fogHeightFalloff")) graphicsSettings.fogHeightFalloff = j["fogHeightFalloff"];
		if (j.contains("fogRange")) graphicsSettings.fogRange = j["fogRange"];
		if (j.contains("fogAnisotropy")) graphicsSettings.fogAnisotropy = j["fogAnisotropy"];
		if (j.contains("fogAlbedo")) graphicsSettings.fogAlbedo = glm::vec3(j["fogAlbedo"][0].get<float>(), j["fogAlbedo"][1].get<float>(), j["fogAlbedo"][2].get<float>());
		if (j.contains("fogSunIntensity")) graphicsSettings.fogSunIntensity = j["fogSunIntensity"];
		if (j.contains("physicalAtmosphere")) graphicsSettings.physicalAtmosphere = j["physicalAtmosphere"];
		if (j.contains("atmosphereVisibility")) graphicsSettings.atmosphereVisibility = j["atmosphereVisibility"];
		if (j.contains("aerialPerspectiveScale")) graphicsSettings.aerialPerspectiveScale = j["aerialPerspectiveScale"];
		if (j.contains("skyIntensity")) graphicsSettings.skyIntensity = j["skyIntensity"];
		if (j.contains("timeOfDayExposure")) graphicsSettings.timeOfDayExposure = j["timeOfDayExposure"];
		if (j.contains("fogAmbientIntensity")) graphicsSettings.fogAmbientIntensity = j["fogAmbientIntensity"];
		if (j.contains("fogNoiseStrength")) graphicsSettings.fogNoiseStrength = j["fogNoiseStrength"];
		if (j.contains("fogNoiseScale")) graphicsSettings.fogNoiseScale = j["fogNoiseScale"];
		if (j.contains("fogWindSpeed")) graphicsSettings.fogWindSpeed = j["fogWindSpeed"];
		if (j.contains("fogTemporalBlend")) graphicsSettings.fogTemporalBlend = std::max(0.05f, j["fogTemporalBlend"].get<float>());

		if (j.contains("volumetricSkyEnabled")) graphicsSettings.volumetricSkyEnabled = j["volumetricSkyEnabled"];
		if (j.contains("cloudsEnabled")) graphicsSettings.cloudsEnabled = j["cloudsEnabled"];
		if (j.contains("cloudsDensity")) graphicsSettings.cloudsDensity = j["cloudsDensity"];
		if (j.contains("cloudsLayer")) graphicsSettings.cloudsLayer = j["cloudsLayer"];
		if (j.contains("cloudsSpeed")) graphicsSettings.cloudsSpeed = j["cloudsSpeed"];
		if (j.contains("cloudsSharpness")) graphicsSettings.cloudsSharpness = j["cloudsSharpness"];
		if (j.contains("cloudsHigh")) graphicsSettings.cloudsHigh = j["cloudsHigh"];
		if (j.contains("cloudShadowsEnabled")) graphicsSettings.cloudShadowsEnabled = j["cloudShadowsEnabled"];
		if (j.contains("cloudShadowStrength")) graphicsSettings.cloudShadowStrength = j["cloudShadowStrength"];

		if (j.contains("skyboxType")) graphicsSettings.skyboxType = (SkyboxType)j["skyboxType"];

		if (j.contains("universeStarDensity")) graphicsSettings.universeStarDensity = j["universeStarDensity"];
		if (j.contains("universeStarBrightness")) graphicsSettings.universeStarBrightness = j["universeStarBrightness"];
		if (j.contains("universeNebulaIntensity")) graphicsSettings.universeNebulaIntensity = j["universeNebulaIntensity"];
		if (j.contains("universeSpeed")) graphicsSettings.universeSpeed = j["universeSpeed"];
		
		if (j.contains("universeNebulaColor1")) {
			auto& c = j["universeNebulaColor1"];
			graphicsSettings.universeNebulaColor1 = glm::vec3(c[0], c[1], c[2]);
		}
		if (j.contains("universeNebulaColor2")) {
			auto& c = j["universeNebulaColor2"];
			graphicsSettings.universeNebulaColor2 = glm::vec3(c[0], c[1], c[2]);
		}

		if (j.contains("debugLODColoring")) graphicsSettings.debugLODColoring = j["debugLODColoring"];
		if (j.contains("debugShowBounds")) graphicsSettings.debugShowBounds = j["debugShowBounds"];
		if (j.contains("debugFreezeCulling")) graphicsSettings.debugFreezeCulling = j["debugFreezeCulling"];
		if (j.contains("showWireframe")) graphicsSettings.showWireframe = j["showWireframe"];
		if (j.contains("enableOcclusionCulling")) graphicsSettings.enableOcclusionCulling = j["enableOcclusionCulling"];
		if (j.contains("debugShowHiZ")) graphicsSettings.debugShowHiZ = j["debugShowHiZ"];
		if (j.contains("debugShowCulling")) graphicsSettings.debugShowCulling = j["debugShowCulling"];
	} catch (const std::exception& e) {
		printf("Failed to load graphics settings: %s\n", e.what());
	}
}

void Application::SaveGraphicsSettings()
{
	nlohmann::json j;
	


	for (int i = 0; i < 3; i++) {
		std::string n = std::to_string(i);
		j["lod" + n + "Enabled"] = graphicsSettings.lodEnabled[i];
		j["lod" + n + "Distance"] = graphicsSettings.lodDistance[i];
	}
	j["renderScale"] = graphicsSettings.renderScale;
	j["upscaleSharpness"] = graphicsSettings.upscaleSharpness;
	j["dynamicResolution"] = graphicsSettings.dynamicResolution;
	j["minRenderScale"] = graphicsSettings.minRenderScale;
	j["targetFps"] = graphicsSettings.targetFps;
	j["vsync"] = graphicsSettings.vsync;
	j["frameLimit"] = graphicsSettings.frameLimit;
	j["backgroundFps"] = graphicsSettings.backgroundFps;
	j["lodCrossfade"] = graphicsSettings.lodCrossfade;
	j["taaEnabled"] = graphicsSettings.taaEnabled;
	j["taaSharpness"] = graphicsSettings.taaSharpness;
	j["aoEnabled"] = graphicsSettings.aoEnabled;
	j["ssrEnabled"] = graphicsSettings.ssrEnabled;
	j["giEnabled"] = graphicsSettings.giEnabled;
	j["giQuality"] = graphicsSettings.giQuality;
	j["giIntensity"] = graphicsSettings.giIntensity;
	j["giBounce"] = graphicsSettings.giBounce;
	j["giSkyColour"] = graphicsSettings.giSkyColour;
	j["ssrMaxDistance"] = graphicsSettings.ssrMaxDistance;
	j["probeFacesPerFrame"] = graphicsSettings.probeFacesPerFrame;
	j["aoRadius"] = graphicsSettings.aoRadius;
	j["aoStrength"] = graphicsSettings.aoStrength;
	j["tonemapper"] = graphicsSettings.tonemapper;
	j["autoExposure"] = graphicsSettings.autoExposure;
	j["exposureCompensation"] = graphicsSettings.exposureCompensation;
	j["exposureKey"] = graphicsSettings.exposureKey;
	j["exposureStrength"] = graphicsSettings.exposureStrength;
	j["exposureRange"] = graphicsSettings.exposureRange;
	j["exposureAdaptSpeed"] = graphicsSettings.exposureAdaptSpeed;
	j["bloomIntensity"] = graphicsSettings.bloomIntensity;
	j["bloomSpread"] = graphicsSettings.bloomSpread;
	j["sunSize"] = graphicsSettings.sunSize;
	j["sunGlow"] = graphicsSettings.sunGlow;
	j["sunRays"] = graphicsSettings.sunRays;
	j["renderDistance"] = graphicsSettings.renderDistance;
	j["detailDistance"] = graphicsSettings.detailDistance;
	j["detailDensity"] = graphicsSettings.detailDensity;
	j["impostors"] = graphicsSettings.impostors;
	j["impostorResolution"] = graphicsSettings.impostorResolution;
	j["waterReflectionScale"] = graphicsSettings.waterReflectionScale;
	j["waterCaustics"] = graphicsSettings.waterCaustics;
	j["shadowSpreadUpdates"] = graphicsSettings.shadowSpreadUpdates;
	j["waterDetail"] = graphicsSettings.waterDetail;
	j["windSpeed"] = graphicsSettings.windSpeed;
	j["windDirection"] = graphicsSettings.windDirection;
	j["windGustiness"] = graphicsSettings.windGustiness;
	j["windTurbulence"] = graphicsSettings.windTurbulence;
	j["windTreeSway"] = graphicsSettings.windTreeSway;
	j["windLeafFlutter"] = graphicsSettings.windLeafFlutter;
	j["windGrassBend"] = graphicsSettings.windGrassBend;
	j["shadowDistance"] = graphicsSettings.shadowDistance;
	j["shadowCascades"] = graphicsSettings.shadowCascades;
	j["shadowResolution"] = graphicsSettings.shadowResolution;
	j["shadowCascadeSplit"] = graphicsSettings.shadowCascadeSplit;
	j["shadowLodBias"] = graphicsSettings.shadowLodBias;
	j["detailShadowDistance"] = graphicsSettings.detailShadowDistance;

	j["godraysEnabled"] = graphicsSettings.godraysEnabled;
	j["godraysDecay"] = graphicsSettings.godraysDecay;
	j["godraysDensity"] = graphicsSettings.godraysDensity;

	j["volumetricFogEnabled"] = graphicsSettings.volumetricFogEnabled;
	j["fogQuality"] = graphicsSettings.fogQuality;
	j["fogDensity"] = graphicsSettings.fogDensity;
	j["fogBaseHeight"] = graphicsSettings.fogBaseHeight;
	j["fogHeightFalloff"] = graphicsSettings.fogHeightFalloff;
	j["fogRange"] = graphicsSettings.fogRange;
	j["fogAnisotropy"] = graphicsSettings.fogAnisotropy;
	j["fogAlbedo"] = { graphicsSettings.fogAlbedo.x, graphicsSettings.fogAlbedo.y, graphicsSettings.fogAlbedo.z };
	j["fogSunIntensity"] = graphicsSettings.fogSunIntensity;
	j["physicalAtmosphere"] = graphicsSettings.physicalAtmosphere;
	j["atmosphereVisibility"] = graphicsSettings.atmosphereVisibility;
	j["aerialPerspectiveScale"] = graphicsSettings.aerialPerspectiveScale;
	j["skyIntensity"] = graphicsSettings.skyIntensity;
	j["timeOfDayExposure"] = graphicsSettings.timeOfDayExposure;
	j["fogAmbientIntensity"] = graphicsSettings.fogAmbientIntensity;
	j["fogNoiseStrength"] = graphicsSettings.fogNoiseStrength;
	j["fogNoiseScale"] = graphicsSettings.fogNoiseScale;
	j["fogWindSpeed"] = graphicsSettings.fogWindSpeed;
	j["fogTemporalBlend"] = graphicsSettings.fogTemporalBlend;

	j["volumetricSkyEnabled"] = graphicsSettings.volumetricSkyEnabled;
	j["cloudsEnabled"] = graphicsSettings.cloudsEnabled;
	j["cloudsDensity"] = graphicsSettings.cloudsDensity;
	j["cloudsLayer"] = graphicsSettings.cloudsLayer;
	j["cloudsSpeed"] = graphicsSettings.cloudsSpeed;
	j["cloudsSharpness"] = graphicsSettings.cloudsSharpness;
	j["cloudsHigh"] = graphicsSettings.cloudsHigh;
	j["cloudShadowsEnabled"] = graphicsSettings.cloudShadowsEnabled;
	j["cloudShadowStrength"] = graphicsSettings.cloudShadowStrength;

	j["skyboxType"] = (int)graphicsSettings.skyboxType;

	j["universeStarDensity"] = graphicsSettings.universeStarDensity;
	j["universeStarBrightness"] = graphicsSettings.universeStarBrightness;
	j["universeNebulaIntensity"] = graphicsSettings.universeNebulaIntensity;
	j["universeSpeed"] = graphicsSettings.universeSpeed;
	
	j["universeNebulaColor1"] = { graphicsSettings.universeNebulaColor1.x, graphicsSettings.universeNebulaColor1.y, graphicsSettings.universeNebulaColor1.z };
	j["universeNebulaColor2"] = { graphicsSettings.universeNebulaColor2.x, graphicsSettings.universeNebulaColor2.y, graphicsSettings.universeNebulaColor2.z };

	j["debugLODColoring"] = graphicsSettings.debugLODColoring;
	j["debugShowBounds"] = graphicsSettings.debugShowBounds;
	j["debugFreezeCulling"] = graphicsSettings.debugFreezeCulling;
	j["showWireframe"] = graphicsSettings.showWireframe;
	j["enableOcclusionCulling"] = graphicsSettings.enableOcclusionCulling;
	j["debugShowHiZ"] = graphicsSettings.debugShowHiZ;
	j["debugShowCulling"] = graphicsSettings.debugShowCulling;

	std::ofstream file("graphics_settings.json");
	if (file.is_open()) {
		file << j.dump(4);
	}
}

void Application::RenderImGuiPlatformWindows()
{
	// Windows dragged out of the main window (multi-viewport) are rendered into their own OS
	// windows; they share the main GL context's objects, then the main context is restored.
	if (!(ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)) return;
	GLFWwindow* backupContext = glfwGetCurrentContext();
	ImGui::UpdatePlatformWindows();
	ImGui::RenderPlatformWindowsDefault();
	glfwMakeContextCurrent(backupContext);
}

void Application::Shutdown()
{
	// Background world generation stops while GL is still alive
	ChunkWorld::Get().End(sceneManager);
	// So do models still loading: their threads wait for this one, and the program would never end
	ServiceLocator::GetAssetManager()->WaitForAll();

	if (viewportFBO) glDeleteFramebuffers(1, &viewportFBO);
	if (viewportTexture) glDeleteTextures(1, &viewportTexture);
	if (viewportDepth) glDeleteTextures(1, &viewportDepth);
	if (refractionTexture) glDeleteTextures(1, &refractionTexture);


	renderScale.Shutdown();
	viewportSky.Shutdown();
	reflectionSky.Shutdown();
	planarReflection.Shutdown();
	cloudShadows.Shutdown();
	taa.Shutdown();
	postProcess.Shutdown();
	ambientOcclusion.Shutdown();
	reflections.Shutdown();
	globalIllumination.Shutdown();
	clouds.Shutdown();
	if (quadVAO) glDeleteVertexArrays(1, &quadVAO);
	if (quadVBO) glDeleteBuffers(1, &quadVBO);

	ImGui_ImplOpenGL3_Shutdown();
	ImGui_ImplGlfw_Shutdown();
	ImNodes::DestroyContext();
	ImGui::DestroyContext();
}

// =====================================================================
// Game Viewport FBO
// =====================================================================

void Application::InitGameViewportFBO()
{
	int w = 640;
	int h = 480;

	currentGameViewportWidth = w;
	currentGameViewportHeight = h;

	glGenFramebuffers(1, &gameViewportFBO);
	glBindFramebuffer(GL_FRAMEBUFFER, gameViewportFBO);

	glGenTextures(1, &gameViewportTexture);
	glBindTexture(GL_TEXTURE_2D, gameViewportTexture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gameViewportTexture, 0);

	glGenTextures(1, &gameViewportDepth);
	glBindTexture(GL_TEXTURE_2D, gameViewportDepth);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, gameViewportDepth, 0);

	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		printf("Game Viewport Framebuffer not complete!\n");

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Application::ResizeGameViewportFBO(int width, int height)
{
	if (width < 1) width = 1;
	if (height < 1) height = 1;
	if (width == currentGameViewportWidth && height == currentGameViewportHeight && gameViewportTexture != 0) return;

	currentGameViewportWidth = width;
	currentGameViewportHeight = height;

	glBindTexture(GL_TEXTURE_2D, gameViewportTexture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, width, height, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);

	glBindTexture(GL_TEXTURE_2D, gameViewportDepth);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
}

// =====================================================================
// Play Mode State Transitions
// =====================================================================

void Application::StartPlayMode()
{
	printf("[Application] Entering Play Mode.\n");
	playState = PlayState::PlayMode;
	lastActiveViewportTab = -1; // Reset tab tracking
	volumetricFog.InvalidateHistory(); taa.Invalidate(); planarReflection.InvalidateHistory(); postProcess.Invalidate(); prevSceneColor = 0; // Camera cut: last frame's fog belongs to the editor camera

	// Backup all object transforms so we can restore them when stopping
	transformBackups.clear();
	for (auto* obj : sceneManager.GetObjects())
	{
		TransformBackup backup;
		backup.position = obj->GetTransform().GetPosition();
		backup.rotation = obj->GetTransform().GetRotation();
		backup.scale = obj->GetTransform().GetScale();
		transformBackups[obj] = backup;
	}

	ScriptEngine::GetInstance().ResetClock();
	PhysicsSystem::GetInstance().ResetAccumulator();
	PhysicsSystem::GetInstance().ClearContacts();

	// Sync/Recreate Jolt bodies for any pre-existing RigidBodies, start AudioSources, and Reload Lua scripts
	for (auto* obj : sceneManager.GetObjects())
	{
		if (auto* rb = obj->GetComponent<RigidBody>())
		{
			rb->RecreateBody();
		}
		for (const auto& comp : obj->GetComponents())
		{
			if (auto* audio = dynamic_cast<AudioSource*>(comp.get())) audio->OnPlayStart();
			if (auto* script = dynamic_cast<LuaScriptComponent*>(comp.get())) script->ReloadScript();
		}
	}

	Player* player = sceneManager.FindPlayer();
	if (player)
	{
		// Initialize game camera from the player's position + eye height and rotation
		glm::vec3 playerPos = player->GetGameObject()->GetTransform().GetPosition();
		glm::vec3 playerRot = player->GetGameObject()->GetTransform().GetRotation(); // Euler angles (pitch, yaw, roll)
		
		// Default OpenGL camera has yaw = -90.0f pointing along negative Z.
		// If the player has 0 rotation in editor, they face along negative Z (yaw = -90.0f).
		float initialYaw = -90.0f + playerRot.y;
		float initialPitch = playerRot.x;

		gameCamera = Camera(
			playerPos + glm::vec3(0.0f, player->GetEyeHeight(), 0.0f),
			glm::vec3(0.0f, 1.0f, 0.0f),
			initialYaw, initialPitch, 5.0f, 0.15f
		);

		// Reset the player's runtime physics state with initial rotation
		player->ResetPlayState(initialYaw, initialPitch);
	}

	// Keep cursor enabled by default so the user can interact with the scene/editor.
	// (They can lock/unlock it by pressing ESC or switching to the Game tab if a player exists).
	mainWindow.setCursorEnabled(true);
}

void Application::StopPlayMode()
{
	printf("[Application] Exiting Play Mode.\n");
	playState = PlayState::EditMode;
	lastActiveViewportTab = -1; // Reset tab tracking
	volumetricFog.InvalidateHistory(); taa.Invalidate(); planarReflection.InvalidateHistory(); postProcess.Invalidate(); prevSceneColor = 0;

	// What scripts spawned (streamed terrain chunks, world chunks...) goes with Play mode, what they
	// destroyed comes back
	ScriptEngine::GetInstance().CleanupPlaySpawns(sceneManager);
	TerrainChunks::Get().CancelAll();
	ChunkWorld::Get().End(sceneManager);

	// Restore all object transforms to their pre-play state (those still there: some may have been
	// deleted by hand meanwhile)
	const std::unordered_set<GameObject*> present(sceneManager.GetObjects().begin(), sceneManager.GetObjects().end());
	for (auto& [obj, backup] : transformBackups)
	{
		if (!present.count(obj)) continue;
		obj->GetTransform().SetPosition(backup.position);
		obj->GetTransform().SetRotation(backup.rotation);
		obj->GetTransform().SetScale(backup.scale);

		// Recreate body at original transform to clear velocities and snap back
		if (auto* rb = obj->GetComponent<RigidBody>())
		{
			rb->RecreateBody();
		}
	}
	transformBackups.clear();

	// Scripts and audio stop running: saving a script in edit mode must not start it
	for (auto* obj : sceneManager.GetObjects())
	{
		for (const auto& comp : obj->GetComponents())
		{
			if (auto* script = dynamic_cast<LuaScriptComponent*>(comp.get())) script->Stop();
			if (auto* audio = dynamic_cast<AudioSource*>(comp.get())) audio->OnPlayStop();
			if (auto* player = dynamic_cast<Player*>(comp.get())) player->DestroyCharacter();
		}
	}
	AudioSystem::GetInstance().StopAll();
	PhysicsSystem::GetInstance().ResetAccumulator();
	PhysicsSystem::GetInstance().ClearContacts();

	// Restore cursor for editor interaction
	mainWindow.setCursorEnabled(true);
}

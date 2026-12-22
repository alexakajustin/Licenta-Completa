#pragma once

#include "GraphicsSettings.h"


#include "Core/Window.h"
#include "Core/Camera.h"
#include "Rendering/Renderer.h"
#include "Scene/SceneManager.h"
#include "Core/InputHandler.h"
#include "Editor/EditorUI.h"
#include "Editor/AssetBrowser.h"
#include "Editor/DebugOverlay.h"
#include "Nodes/NodeGraph.h"
#include "Editor/NodeEditorUI.h"
#include "Editor/NodeBuilderUI.h"
#include "Editor/ScriptEditor.h"
#include "Rendering/Texture.h"
#include "Rendering/Material.h"
#include "Lighting/DirectionalLight.h"
#include "Lighting/PointLight.h"
#include "Lighting/SpotLight.h"
#include "CommonValues.h"
#include "Rendering/Shader.h"
#include "Rendering/VolumetricFog.h"
#include "Rendering/CloudShadows.h"
#include "Rendering/CloudVolume.h"
#include "Rendering/TemporalAA.h"
#include "Rendering/PostProcess.h"
#include "Rendering/AmbientOcclusion.h"
#include "Rendering/PlanarReflection.h"
#include "Rendering/SkyPass.h"
#include "Rendering/Reflections.h"
#include "Rendering/GlobalIllumination.h"
#include <vector>
#include <unordered_map>

/**
 * @class Application
 * @brief Main engine application controller managing systems lifecycle, rendering loop, and UI.
 */
class Application
{
public:
	/**
	 * @brief Constructor initializes basic timing fields.
	 */
	Application();

	/**
	 * @brief Destructor shuts down subsystem components.
	 */
	~Application();

	/**
	 * @brief Initializes the application window, OpenGL context, renderer, scene, and ImGui.
	 * @return True if initialization succeeded, false otherwise.
	 */
	bool Init();

	/**
	 * @brief Starts and runs the main loop until the window is closed.
	 */
	void Run();

	/**
	 * @brief Performs cleanup of OpenGL assets and subsystems.
	 */
	void Shutdown();

private:
	// ========== Play Mode ==========
	enum class PlayState { EditMode, PlayMode };
	PlayState playState = PlayState::EditMode;
	int lastActiveViewportTab = -1;

	void StartPlayMode();
	void StopPlayMode();

	// Transform backup for restoring scene state after Play Mode
	struct TransformBackup {
		glm::vec3 position;
		glm::vec3 rotation;
		glm::vec3 scale;
	};
	std::unordered_map<GameObject*, TransformBackup> transformBackups;

	// Game camera (drives the player's view during play mode)
	Camera gameCamera;
	/**
	 * @brief Loads default textures and setups default resources.
	 */
	void LoadResources();

	/**
	 * @brief Creates the initial game object scene hierarchy and lights.
	 */
	void SetupScene();

	/**
	 * @brief Updates the projection matrix based on current window dimensions.
	 */
	void UpdateProjection();

	/**
	 * @brief Loads graphics options from the graphics_settings.json file.
	 */
	void LoadGraphicsSettings();

	/**
	 * @brief Saves current graphics settings to graphics_settings.json.
	 */
	void SaveGraphicsSettings();


	// Core systems
	Window mainWindow;
	Camera camera;
	Renderer renderer;
	SceneManager sceneManager;
	InputHandler inputHandler;
	EditorUI editorUI;
	AssetBrowser assetBrowser;
	DebugOverlay debugOverlay;
	NodeEditorUI nodeEditorUI;
	NodeBuilderUI nodeBuilderUI;
	ScriptEditor scriptEditor;

	// Resources
	Texture plainTexture;
	Material plainMaterial;

	// Lighting
	DirectionalLight mainLight;
	PointLight pointLights[MAX_POINT_LIGHTS];
	SpotLight spotLights[MAX_SPOT_LIGHTS];
	unsigned int pointLightCount;
	unsigned int spotLightCount;

	// Viewport FBO
	void InitViewportFBO();
	void ResizeViewportFBO(int width, int height);
	void SetupDockSpace();
	void SetupModernTheme();
	void RenderImGuiPlatformWindows();
	void SetupModernNodeTheme();
	GLuint viewportFBO = 0;
	SkyPass viewportSky, reflectionSky; // The ray-marched sky of each view, with its own history
	PlanarReflection planarReflection;  // The scene mirrored in the water nearest the camera
	void RenderSky(SkyPass& pass, GLuint fbo, int width, int height, const glm::mat4& proj, const glm::mat4& vw, bool sunDisc);
	// Tileable 3D noise volumes for the clouds (generated once by cloud_noise.glsl)
	CloudVolume clouds;
	TemporalAA taa;              // Temporal anti-aliasing of the viewport
	PostProcess postProcess;     // Exposure, tone mapping and sharpening of the HDR viewport
	AmbientOcclusion ambientOcclusion; // GTAO, half resolution
	Reflections reflections;     // SSR over the reflection probes
	GlobalIllumination globalIllumination; // Voxel-traced probes: the ambient light
	GLuint prevSceneColor = 0;   // Last frame's HDR scene (TAA history or the post scratch): SSR reads it
	glm::mat4 prevSceneViewProj = glm::mat4(1.0f);
	int prevSceneWidth = 0, prevSceneHeight = 0;
	CloudShadowMap cloudShadows; // The clouds' shadows on the scene (sampled by every lit shader)
	void SetAtmosphericSkyUniforms(const glm::mat4& invProj, const glm::mat4& invView, int jitterFrame);
	GLuint viewportTexture = 0;
	GLuint viewportDepth = 0;
	int currentViewportWidth = 0;
	int currentViewportHeight = 0;

	// Game Viewport FBO (for the player camera during Play Mode)
	void InitGameViewportFBO();
	void ResizeGameViewportFBO(int width, int height);
	GLuint gameViewportFBO = 0;
	GLuint gameViewportTexture = 0;
	GLuint gameViewportDepth = 0;
	int currentGameViewportWidth = 0;
	int currentGameViewportHeight = 0;

	// Water Refraction FBO
	void InitRefractionFBO();
	void ResizeRefractionFBO(int width, int height);
	GLuint refractionFBO = 0;
	GLuint refractionTexture = 0;
	GLuint refractionDepth = 0;
	int refractionWidth = 0;
	int refractionHeight = 0;

	// Post-processing
	void InitPostEffects();
	void RenderQuad();
	
	Shader godrayShader;
	Shader volumetricSkyShader;
	Shader universeSkyShader;
	VolumetricFog volumetricFog;

	GLuint quadVAO = 0;
	GLuint quadVBO = 0;

public:
	GraphicsSettings& GetGraphicsSettings() { return graphicsSettings; }
private:
	GraphicsSettings graphicsSettings;

	// Models
	// (None currently hardcoded in Application)

	// Frame timing
	GLfloat deltaTime;
	GLfloat lastTime;

	// Window tracking
	int lastWindowWidth = 0;
	int lastWindowHeight = 0;

	// Projection
	glm::mat4 projection;
	
	// Debug Culling
	struct Frustum* activeFrustum = nullptr;
	struct Frustum frozenFrustum;
};

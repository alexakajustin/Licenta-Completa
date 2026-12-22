#pragma once

#include <vector>
#include <unordered_map>
#include <cstdint>
#include <cmath>
#include <GL/glew.h>
#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "CommonValues.h"
#include "Rendering/Shader.h"
#include "Lighting/DirectionalLight.h"
#include "Lighting/PointLight.h"
#include "Lighting/SpotLight.h"
#include "Rendering/Skybox.h"
#include "Rendering/Wind.h"
#include "Rendering/Atmosphere.h"

class SceneManager;
class Camera;
class Window;
class CloudVolume;
struct GraphicsSettings;

/**
 * @class Renderer
 * @brief Handles rendering operations, drawing stages, shadow map generation, and viewport/reflection passes.
 */
class Renderer
{
public:
	/**
	 * @brief Constructor initializing default shader locations.
	 */
	Renderer();

	/**
	 * @brief Destructor releasing instanced hybrid shaders.
	 */
	~Renderer();

	/**
	 * @brief Compiles primary render shaders and setup default state.
	 */
	void Init();

	/**
	 * @brief Configures the standard cubemap skybox texture set.
	 * @param faces Vector of 6 filepaths for standard skybox faces.
	 */
	void LoadSkybox(const std::vector<std::string>& faces);

	// Render passes
	
	/**
	 * @brief Shadow mapping generation pass for directional lights.
	 * @param light Pointer to target directional light.
	 * @param scene Scene containing geometry.
	 * @param cameraPos Position of current camera.
	 * @param projection Active projection matrix.
	 * @param view Active view matrix.
	 * @param near Near clipping plane distance.
	 * @param far Far clipping plane distance.
	 * @param gs Active configuration settings.
	 */
	void DirectionalShadowMapPass(DirectionalLight* light, SceneManager& scene, const glm::vec3& cameraPos, const glm::mat4& projection, const glm::mat4& view, float near, float far, const GraphicsSettings* gs);
	
	/**
	 * @brief Shadow mapping generation pass for omnidirectional point lights.
	 * @param light Pointer to target point light.
	 * @param scene Scene containing geometry.
	 * @param gs Active configuration settings.
	 */
	void OmniShadowMapPass(PointLight* light, SceneManager& scene, const GraphicsSettings* gs);
	
	/**
	 * @brief Core scene rendering pass.
	 * @param projection Projection transformation matrix.
	 * @param view View transformation matrix.
	 * @param cameraPos Camera position vector.
	 * @param scene Target scene manager.
	 * @param mainLight Directional light.
	 * @param pointLights Array of point lights.
	 * @param pointLightCount Active point light count.
	 * @param spotLights Array of spot lights.
	 * @param spotLightCount Active spot light count.
	 * @param fbw Viewport width.
	 * @param fbh Viewport height.
	 * @param sceneDepthTexture Optional reference to depth texture.
	 * @param reflectionTexture Optional reference to reflection texture.
	 * @param refractionTexture Optional reference to refraction texture.
	 * @param debugFrustum Optional custom culling frustum.
	 * @param gs Global configuration settings.
	 */
	void RenderPass(const glm::mat4& projection, const glm::mat4& view, const glm::vec3& cameraPos, SceneManager& scene, 
		DirectionalLight& mainLight, PointLight* pointLights, unsigned int pointLightCount,
		SpotLight* spotLights, unsigned int spotLightCount, int fbw, int fbh, GLuint sceneDepthTexture = 0, GLuint reflectionTexture = 0, GLuint refractionTexture = 0,
		const struct Frustum* debugFrustum = nullptr, const GraphicsSettings* gs = nullptr);

	/**
	 * @brief Reflection water rendering pass.
	 * @param projection Projection transformation matrix.
	 * @param view View transformation matrix.
	 * @param cameraPos Camera position vector.
	 * @param scene Target scene manager.
	 * @param mainLight Directional light.
	 * @param pointLights Array of point lights.
	 * @param pointLightCount Active point light count.
	 * @param spotLights Array of spot lights.
	 * @param spotLightCount Active spot light count.
	 * @param fbw Viewport width.
	 * @param fbh Viewport height.
	 * @param waterPlane The water's plane (n.xyz, d: n.p + d = 0, n pointing up): mirror and clip boundary.
	 * @param gs Global configuration settings.
	 */
	void ReflectionPass(const glm::mat4& projection, const glm::mat4& view,
						const glm::vec3& cameraPos, SceneManager& scene,
						DirectionalLight& mainLight,
						PointLight* pointLights, unsigned int pointLightCount,
						SpotLight* spotLights, unsigned int spotLightCount,
						int fbw, int fbh, const glm::vec4& waterPlane, const GraphicsSettings* gs = nullptr);

	/// The plane through height 'height' above 'anchor' (x, z) rising by 'slope' (dy/dx, dy/dz):
	/// a river's surface runs downhill, a lake's is level (slope 0)
	static glm::vec4 WaterPlane(float height, const glm::vec2& slope, const glm::vec2& anchor)
	{
		glm::vec3 n = glm::normalize(glm::vec3(-slope.x, 1.0f, -slope.y));
		return glm::vec4(n, -glm::dot(n, glm::vec3(anchor.x, height, anchor.y)));
	}
	/// Mirror across a plane (n.xyz unit, d): p' = p - 2 (n.p + d) n
	static glm::mat4 MirrorMatrix(const glm::vec4& plane)
	{
		glm::vec3 n(plane);
		glm::mat4 m(1.0f);
		for (int c = 0; c < 3; c++)
			for (int r = 0; r < 3; r++) m[c][r] -= 2.0f * n[r] * n[c];
		m[3] = glm::vec4(-2.0f * plane.w * n, 1.0f);
		return m;
	}

	/**
	 * @brief Gets reference to main shader object.
	 */
	Shader& GetMainShader() { return mainShader; }

	const Skybox& GetSkybox() const { return skybox; }

	/**
	 * @brief Gets reference to terrain displacement tessellation shader.
	 */
	Shader& GetTessShader() { return tessShader; }

	/**
	 * @brief Gets reference to shadow tessellation shader.
	 */
	Shader& GetTessShadowShader() { return directionalShadowTessShader; }

	/**
	 * @brief Gets reference to directional shadow shader.
	 */
	Shader& GetDirectionalShadowShader() { return directionalShadowShader; }

	/**
	 * @brief Automates shader instancification hybrid caching for GPU draw calls.
	 */
	Shader* GetInstancedShader(Shader* original);

	// The scene's wind (Wind.h): once per frame, before any pass draws
	void UpdateWind(const GraphicsSettings* gs, float deltaTime) { wind.Update(gs, deltaTime); }
	// The clock of the frame about to be drawn (seconds): wind, waves and clouds stand at the same
	// moment in all its passes (the shadow of a blade of grass, its mirror image, the blade itself)
	void SetFrameTime(float seconds) { frameTime = seconds; }
	float FrameTime() const;
	const WindSystem& GetWind() const { return wind; }

	GLuint GetProceduralSkyTextureID() const { return proceduralSkyTextureId; }
	// The physical atmosphere, shared by the sky cubemap here and the main sky pass (Application)
	Atmosphere& GetAtmosphere() { return atmosphere; }
	static bool AtmosphereLit(const GraphicsSettings* gs);
	// EV the exposure adds for the time of day (UpdateAtmosphere)
	float GetAtmosphereExposure() const { return atmosphereExposure; }
	// Once a frame, before the sky: the atmosphere's sky view around the camera
	void UpdateAtmosphere(const GraphicsSettings* gs, DirectionalLight& mainLight, const glm::vec3& cameraPos);
	GLuint GetCullShaderID() const { return instancedCullShader.GetShaderID(); }
	// Cloud noise volumes of the main sky (Application), so the sky cubemap has the same clouds
	void SetClouds(const CloudVolume* volume) { clouds = volume; }

	/**
	 * @brief Renders the scene into a cubemap from the given world position.
	 *        Used as a per-frame environment map for dynamic object reflections.
	 * @param capturePos  World-space position to capture from.
	 * @param scene       Scene to render.
	 * @param mainLight   Directional light.
	 * @param pointLights Array of point lights.
	 * @param pointLightCount Active point light count.
	 * @param spotLights  Array of spot lights.
	 * @param spotLightCount Active spot light count.
	 * @param gs          Graphics settings.
	 */
	// Reflection probe of a reflective object: where its cubemap was captured and the proxy box
	// its reflections are parallax-corrected against (shader.frag). False: none yet.
	bool GetReflectionProbe(const class GameObject* obj, glm::vec3& position, glm::vec3& boxMin, glm::vec3& boxMax) const;

	/// Returns the scene environment cubemap rendered this frame.
	GLuint GetSceneCubemapID() const { return sceneCubemapId; }

	/// Returns true if currently rendering a dynamic cubemap face to prevent recursive feedback bindings.
	bool IsRenderingCubemap() const { return isRenderingCubemap; }

	// Environment around the camera (sky + scene, alpha = scene coverage): what water reflects
	// where screen-space reflection has nothing (rays leaving the screen, far water). 0: none yet.
	GLuint GetCameraProbeID() const { return cameraProbe.facesCaptured == 6 ? cameraProbe.cubemap : 0; }


private:
	WindSystem wind;
	float frameTime = -1.0f;	// SetFrameTime (not told: the clock itself)
	Shader mainShader;
	Shader directionalShadowShader;
	Shader omniShadowShader;
	Shader instancedCullShader;    // GPU compute shader for frustum culling
	Shader instancedRenderShader;  // Vertex/Fragment shader for instanced objects
	Shader instancedShadowShader;  // Vertex/Fragment shader for instanced shadow pass (directional)
	Shader instancedOmniShadowShader; // Vertex/Geom/Fragment shader for instanced omni shadow pass (point/spot)
	Shader tessShader;             // Tessellation shader (vert+tcs+tes+frag) for GPU displacement
	Shader directionalShadowTessShader; // Tessellation shader for shadow pass
	Skybox skybox;

	bool isRenderingCubemap = false;

	// Reflection probes (Reflections.h): one HDR cubemap per reflective object, captured whole on
	// first sight, then refreshed a few faces per frame round-robin
	static constexpr int PROBE_SIZE = 256;
	struct ReflectionProbe {
		glm::vec3 position = glm::vec3(0.0f), boxMin = glm::vec3(0.0f), boxMax = glm::vec3(0.0f);
		int facesCaptured = 0;
		int dirtyFaces = 0;   // Bit per face still showing an older state of the scene
		bool seen = false;
	};
	uint64_t probeSceneSignature = 0; // What the probes show: lights and object placements
	std::unordered_map<const class GameObject*, ReflectionProbe> probes;
	uint32_t probeCursor = 0;
	void UpdateReflectionProbes(const glm::vec3& cameraPos, SceneManager& scene, DirectionalLight& mainLight,
		PointLight* pointLights, unsigned int pointLightCount, SpotLight* spotLights, unsigned int spotLightCount,
		const GraphicsSettings* gs);
	void CaptureProbeFace(class GameObject* obj, const glm::vec3& capturePos, int face, SceneManager& scene,
		DirectionalLight& mainLight, PointLight* pointLights, unsigned int pointLightCount,
		SpotLight* spotLights, unsigned int spotLightCount, const GraphicsSettings* gs);
	// One face of a cubemap: the sky, then the scene (without 'exclude'). skyAlphaZero: the sky
	// leaves alpha at 0 and the scene writes 1 (the shader can tell them apart)
	void RenderCubemapFace(GLuint cubemap, GLuint fbo, const glm::vec3& capturePos, int face, SceneManager& scene,
		class GameObject* exclude, DirectionalLight& mainLight, PointLight* pointLights, unsigned int pointLightCount,
		SpotLight* spotLights, unsigned int spotLightCount, const GraphicsSettings* gs, bool skyAlphaZero);

	// The camera probe: re-placed when the camera moved away or after a while (sun, clouds),
	// a face per frame
	struct CameraProbe {
		GLuint cubemap = 0, fbo = 0, depth = 0;
		glm::vec3 position = glm::vec3(1e30f);
		int facesCaptured = 0;
		int dirtyFaces = 0;
		double roundStarted = -1e9;
	} cameraProbe;
	void UpdateCameraProbe(const glm::vec3& cameraPos, SceneManager& scene, DirectionalLight& mainLight,
		PointLight* pointLights, unsigned int pointLightCount, SpotLight* spotLights, unsigned int spotLightCount,
		const GraphicsSettings* gs);

	GLuint proceduralSkyTextureId = 0;
	GLuint skyboxFBO = 0;
	GLuint skyboxQuadVAO = 0;
	GLuint skyboxQuadVBO = 0;

	// Scene environment cubemap (128x128 per face, rendered once per frame)
	GLuint sceneCubemapId  = 0;
	GLuint sceneCubemapFBO = 0;
	GLuint sceneCubemapDepthRBO = 0;
	Shader volumetricSkyShader;
	Shader universeSkyShader;

	// Time-sliced like a realtime reflection probe: one cube face per call, all six when the sun
	// or the sky settings change (the clouds drift too slowly for the lag to show)
	void UpdateProceduralSkybox(DirectionalLight& mainLight, const GraphicsSettings* gs, float time);
	struct SkyCubemapState {
		int skyboxType, cloudsEnabled;
		float cloudsDensity, cloudsSpeed, cloudsSharpness, cloudsLayer, cloudsHigh;
		glm::vec3 sunDir, sunColour;
		glm::vec3 colours[6];
		float universe[4];
		glm::vec3 nebula[2];
		int cloudsReady;
		float atmosphere[4];
	};
	SkyCubemapState lastSkyState = {};
	bool skyCubemapValid = false;
	int skyCubemapFace = 0;
	const CloudVolume* clouds = nullptr;
	Atmosphere atmosphere;
	float atmosphereExposure = 0.0f;
	glm::vec3 skyCameraPos = glm::vec3(0.0f);

	// Cached uniform locations (fetched once at init)
	GLint uniformModel, uniformProjection, uniformView, uniformEyePosition,
		uniformSpecularIntensity, uniformShininess, uniformMaterialColor,
		uniformTiling, uniformOffset,
		uniformOmniLightPos, uniformFarPlane,
		uniformUseNormalMap, uniformUseDiffuseTexture, uniformUseInstancing;

	void CacheUniforms();
	
	std::map<std::string, Shader*> instancedShaderCache; // Key: vertexPath + fragmentPath
};

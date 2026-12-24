#include "Rendering/Renderer.h"
#include "Rendering/CloudVolume.h"
#include "Scene/SceneManager.h"
#include "Core/Camera.h"
#include "Core/Window.h"
#include "Core/Frustum.h"
#include "Rendering/InstancedGroup.h"
#include "Rendering/Material.h"
#include "Rendering/LODPolicy.h"
#include "Editor/DebugOverlay.h"
#include <GLFW/glfw3.h>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cfloat>
#include <fstream>
#include <sstream>
#include "Rendering/CascadedShadowMap.h"
#include "GraphicsSettings.h"
#include "Core/AssetManager.h"
#include "Core/ServiceLocator.h"

Renderer::Renderer()
	: uniformModel(-1), uniformProjection(-1), uniformView(-1),
	  uniformEyePosition(-1), uniformSpecularIntensity(-1), uniformShininess(-1),
	  uniformTiling(-1), uniformOffset(-1),
	  uniformOmniLightPos(-1), uniformFarPlane(-1), 
	  uniformUseNormalMap(-1), uniformUseDiffuseTexture(-1), uniformUseInstancing(-1),
	  proceduralSkyTextureId(0), skyboxFBO(0), skyboxQuadVAO(0), skyboxQuadVBO(0)
{
}

Renderer::~Renderer()
{
	for (auto const& [path, shader] : instancedShaderCache) {
		delete shader;
	}
	instancedShaderCache.clear();

	if (proceduralSkyTextureId) glDeleteTextures(1, &proceduralSkyTextureId);
	if (skyboxFBO) glDeleteFramebuffers(1, &skyboxFBO);
	if (skyboxQuadVAO) glDeleteVertexArrays(1, &skyboxQuadVAO);
	if (skyboxQuadVBO) glDeleteBuffers(1, &skyboxQuadVBO);

	// Scene cubemap cleanup
	if (cameraProbe.cubemap) glDeleteTextures(1, &cameraProbe.cubemap);
	if (cameraProbe.fbo) glDeleteFramebuffers(1, &cameraProbe.fbo);
	if (cameraProbe.depth) glDeleteRenderbuffers(1, &cameraProbe.depth);
	if (sceneCubemapId)  glDeleteTextures(1, &sceneCubemapId);
	if (sceneCubemapFBO) glDeleteFramebuffers(1, &sceneCubemapFBO);
	if (sceneCubemapDepthRBO) glDeleteRenderbuffers(1, &sceneCubemapDepthRBO);
}




void Renderer::UpdateAtmosphere(const GraphicsSettings* gs, DirectionalLight& mainLight, const glm::vec3& cameraPos)
{
	skyCameraPos = cameraPos;
	glm::vec3 toSun = -glm::normalize(*mainLight.GetDirectionPtr());
	atmosphere.Update(*gs, toSun, cameraPos);
	// The sunlight on the scene crosses the same air as the sky's (relative to a sun overhead)
	if (AtmosphereLit(gs)) {
		// The sky's light lasts through civil twilight (the sun 6 degrees under): a grey
		// fade, its colour is the sky's own (the GI probes see the sky)
		glm::vec3 t = atmosphere.SunTransmittance(cameraPos.y, toSun);
		float el = std::asin(glm::clamp(toSun.y, -1.0f, 1.0f)) + 0.105f;
		glm::vec3 later = atmosphere.SunTransmittance(cameraPos.y, glm::normalize(glm::vec3(toSun.x, 0.0f, toSun.z) * std::cos(el) + glm::vec3(0.0f, std::sin(el), 0.0f)));
		// (then moonlight: never pitch black, but well under the last of the dusk)
		float sky = std::max(glm::dot(later, glm::vec3(0.2126f, 0.7152f, 0.0722f)), glm::mix(0.008f, 0.03f, glm::smoothstep(-0.21f, -0.10f, toSun.y)));
		// The light colours are display-encoded (as the scene's): the linear fractions encoded
		auto enc = [](glm::vec3 v) { return glm::pow(glm::max(v, glm::vec3(0.0f)), glm::vec3(1.0f / 2.2f)); };
		// The ambient is the sky's light: its brightness as above, its colour the open sky's own
		// (blue by day, violet in the blue hour), not the sun's. The light's colour keeps only
		// its brightness there
		// By night the last of the sky's light is the red rim of the twilight: moonlight takes over
		glm::vec3 irr = atmosphere.SkyIrradiance() + glm::vec3(0.45f, 0.70f, 1.10f) * 0.003f;
		float irrLum = glm::dot(irr, glm::vec3(0.2126f, 0.7152f, 0.0722f));
		glm::vec3 hue = irrLum > 1e-9f ? irr / irrLum : glm::vec3(1.0f);
		glm::vec3 own = *mainLight.GetColourPtr();
		float ownLum = glm::dot(own, glm::vec3(0.2126f, 0.7152f, 0.0722f));
		glm::vec3 ambient = enc(sky * hue) * ownLum / glm::max(own, glm::vec3(1e-3f));
		mainLight.SetRenderTint(enc(t), ambient);
		// The scene's light level (the sun on the ground + the sky's), like a camera adapting
		// to the time of day: a sunset ~2 EV, the blue hour ~6 EV under a sun 20 degrees up.
		// The exposure gives back part of it (sunset still darker, the blue hour dim)
		const glm::vec3 L(0.2126f, 0.7152f, 0.0722f);
		float level = glm::dot(t, L) * std::max(toSun.y, 0.0f) + 0.15f * sky;
		// It stops adapting there: a night stays a night
		atmosphereExposure = std::max(0.0f, -1.6f - std::log2(std::max(level, 0.006f))) / 2.2f * glm::clamp(gs->timeOfDayExposure, 0.0f, 1.0f);
	} else {
		mainLight.SetRenderTint(glm::vec3(1.0f), glm::vec3(1.0f));
		atmosphereExposure = 0.0f;
	}
}

bool Renderer::AtmosphereLit(const GraphicsSettings* gs)
{
	return gs && gs->volumetricSkyEnabled && gs->physicalAtmosphere && gs->skyboxType == SkyboxType::Atmospheric;
}

void Renderer::Init()
{
	mainShader.CreateFromFiles("Assets/Shaders/shader.vert", "Assets/Shaders/shader.frag");
	atmosphere.Init();
	directionalShadowShader.CreateFromFiles("Shaders/directional_shadow_map.vert", "Shaders/directional_shadow_map.frag");
	omniShadowShader.CreateFromFiles("Shaders/omni_shadow_map.vert", "Shaders/omni_shadow_map.frag");

	// GPU-Driven Instanced Rendering shaders (OpenGL 4.3+)
	instancedCullShader.CreateComputeShader("Assets/Shaders/compute_cull.glsl");
	instancedRenderShader.CreateFromFiles("Assets/Shaders/instanced_object.vert", "Assets/Shaders/shader.frag");
	instancedShadowShader.CreateFromFiles("Shaders/instanced_shadow.vert", "Shaders/instanced_shadow.frag");
	instancedOmniShadowShader.CreateFromFiles("Shaders/instanced_omni_shadow.vert", "Shaders/omni_shadow_map.frag");

	tessShader.CreateFromFiles(
		"Assets/Shaders/shader_tess.vert",
		"Assets/Shaders/terrain_tess.tcs",
		"Assets/Shaders/terrain_tess.tes",
		"Assets/Shaders/shader.frag");

	directionalShadowTessShader.CreateFromFiles(
		"Assets/Shaders/shader_tess.vert",
		"Assets/Shaders/directional_shadow_map_tess.tcs",
		"Assets/Shaders/directional_shadow_map_tess.tes",
		"Shaders/directional_shadow_map.frag"
	);

	// Filter across cube faces: rough reflections read the blurred mip levels of the sky cubemap
	glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);

	// Initialize procedural sky cubemap texture (256x256 per face, mip-mapped: water and glossy
	// materials blur their reflections by sampling coarser levels)
	glGenTextures(1, &proceduralSkyTextureId);
	glBindTexture(GL_TEXTURE_CUBE_MAP, proceduralSkyTextureId);
	for (unsigned int i = 0; i < 6; ++i) {
		glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_R11F_G11F_B10F, 256, 256, 0, GL_RGB, GL_HALF_FLOAT, nullptr); // HDR, like the sky it stands for
	}
	glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_CUBE_MAP, 0);

	volumetricSkyShader.CreateFromFiles("Assets/Shaders/volumetric_sky.vert", "Assets/Shaders/volumetric_sky.frag");
	universeSkyShader.CreateFromFiles("Assets/Shaders/volumetric_sky.vert", "Assets/Shaders/universe_sky.frag");
	
	CacheUniforms();
}

void Renderer::LoadSkybox(const std::vector<std::string>& faces)
{
	skybox = Skybox(faces);
}

void Renderer::CacheUniforms()
{
	uniformModel = mainShader.GetModelLocation();
	uniformProjection = mainShader.GetProjectionLocation();
	uniformView = mainShader.GetViewLocation();
	uniformEyePosition = mainShader.GetEyePositionLocation();
	uniformSpecularIntensity = mainShader.GetSpecularIntensityLocation();
	uniformShininess = mainShader.GetShininessLocation();
	uniformMaterialColor = glGetUniformLocation(mainShader.GetShaderID(), "material.baseColor");
	uniformTiling = mainShader.GetTilingLocation();
	uniformOffset = mainShader.GetOffsetLocation();
	uniformOmniLightPos = mainShader.getOmniLightPosLocation();
	uniformFarPlane = mainShader.getFarPlaneLocation();
	uniformUseNormalMap = glGetUniformLocation(mainShader.GetShaderID(), "useNormalMap");
	uniformUseDiffuseTexture = glGetUniformLocation(mainShader.GetShaderID(), "useDiffuseTexture");
	uniformUseInstancing = glGetUniformLocation(mainShader.GetShaderID(), "useInstancing");
}

void Renderer::DirectionalShadowMapPass(DirectionalLight* light, SceneManager& scene, const glm::vec3& cameraPos, const glm::mat4& projection, const glm::mat4& view, float near, float far, const GraphicsSettings* gs)
{
	// 1. Cascade array (resolution / count from the settings) and the cascade matrices
	int numCascades = (gs && gs->shadowCascades >= 1 && gs->shadowCascades <= 4) ? gs->shadowCascades : 4;
	light->EnsureCascadeMap(gs ? gs->shadowResolution : 2048, numCascades);
	CascadedShadowMap* csm = (CascadedShadowMap*)light->GetShadowMap();
	if (!csm) return;
	light->CalculateCascadedLightMatrices(view, projection, near, far, numCascades, gs ? gs->shadowCascadeSplit : 0.75f, gs && gs->shadowSpreadUpdates);
	const auto& matrices = light->GetCascadedLightMatrices();
	const auto& texels = light->GetCascadeTexelSizes();

	glViewport(0, 0, csm->GetShadowWidth(), csm->GetShadowHeight());
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);      // Ensure depth writing is ON
	glDepthFunc(GL_LESS);
	glDisable(GL_BLEND);       // No blending for shadow map generation

	float sw = (float)csm->GetShadowWidth();
	float sh = (float)csm->GetShadowHeight();
	float time = FrameTime();
	auto& groups = scene.GetInstancedGroups();

	// 2. Each cascade draws only what can land in its own box
	GLuint actualCascades = std::min((GLuint)matrices.size(), csm->GetCascadeCount());
	for (GLuint i = 0; i < actualCascades; i++)
	{
		if (!light->CascadeNeedsRender((int)i)) continue;	// Last frames' map still covers it
		csm->WriteLayer(i);
		glClearColor(0.0f, 0.0f, 0.0f, 0.0f); // Clear to 0.0 (no occlusion)
		glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);

		const glm::mat4& lightProjView = matrices[i];
		Frustum cascadeFrustum = Frustum::CreateFrustumFromMatrix(lightProjView);

		// Scene objects inside the cascade's box (it reaches far toward the light, so casters
		// beyond the shadow distance still count). Culling off: single-sided objects (chairs,
		// table tops) must cast from both sides.
		glDisable(GL_CULL_FACE);
		scene.RenderAll(glm::mat4(1.0f), glm::mat4(1.0f), cameraPos, light, nullptr, 0, nullptr, 0, 0.0f,
			&cascadeFrustum, &directionalShadowShader, sw, sh, this, 0, 0, 0, glm::vec4(0.0f), lightProjView, gs, 1.0e9f);

		// Instanced groups: the LOD the camera sees in the first cascade, cheaper ones further
		// out (shadowLodBias levels per cascade); casters thinner than one texel are skipped
		if (!groups.empty() && instancedCullShader.GetShaderID()) {
			InstancedGroup::CullPass pass;
			pass.viewProj = lightProjView;
			pass.cameraPos = cameraPos;
			pass.settings = gs;
			pass.projScale = projection[1][1];
			pass.maxDrawDistance = gs ? gs->renderDistance : 2000.0f;
			pass.lodMin = std::min((int)i * (gs ? gs->shadowLodBias : 1), MAX_LOD_LEVELS - 1);
			pass.minScreenSize = LODPolicy::CULL_SCREEN_SIZE;
			pass.minCasterSize = i < texels.size() ? texels[i] : 0.0f;
			// Grass: the density the camera sees, but only close by (fades out over the last 15%)
			float detailEnd = std::max(gs ? gs->detailDistance : 150.0f, 1.0f);
			pass.detailRange = glm::vec2(detailEnd * 0.3f, detailEnd);
			pass.detailDensity = gs ? gs->detailDensity : 1.0f;
			pass.detailMaxDistance = gs ? gs->detailShadowDistance : 25.0f;
			// Tree impostors cast too, as cards facing the light (the camera's representation)
			pass.impostors = !gs || gs->impostors;
			pass.orthographic = true;
			pass.lightDir = -glm::normalize(*light->GetDirectionPtr());
			for (auto* group : groups)
				if (group) group->CullAndDrawShadow(instancedCullShader.GetShaderID(), instancedShadowShader, pass, lightProjView, time);
		}
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glEnable(GL_CULL_FACE); // Re-enable culling
}

void Renderer::OmniShadowMapPass(PointLight* light, SceneManager& scene, const GraphicsSettings* gs)
{
	glViewport(0, 0, light->GetShadowMap()->GetShadowWidth(), light->GetShadowMap()->GetShadowHeight());

	float sw = (float)light->GetShadowMap()->GetShadowWidth();
	float sh = (float)light->GetShadowMap()->GetShadowHeight();
	float time = FrameTime();

	// Calculate all 6 face view-projection matrices
	std::vector<glm::mat4> lightMatrices = light->CalculateLightTransform();

	// Bind the FBO
	glBindFramebuffer(GL_FRAMEBUFFER, light->GetShadowMap()->GetFBO());

	for (int face = 0; face < 6; face++) {
		// Attach the specific face of the depth and color cubemaps to FBO
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, light->GetShadowMap()->GetTextureID(), 0);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, light->GetShadowMap()->GetColorTextureID(), 0);

		// Clear depth and color for this face
		glClearColor(1.0f, 1.0f, 1.0f, 1.0f); // Default alpha 1.0
		glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);

		// Render standard scene objects
		omniShadowShader.UseShader();
		GLint shadowModelLoc = omniShadowShader.GetModelLocation();
		GLint omniLightPosLoc = omniShadowShader.getOmniLightPosLocation();
		GLint farPlaneLoc = omniShadowShader.getFarPlaneLocation();
		GLint lightMatLoc = glGetUniformLocation(omniShadowShader.GetShaderID(), "lightMatrix");

		glUniform3f(omniLightPosLoc, light->GetPosition().x, light->GetPosition().y, light->GetPosition().z);
		glUniform1f(farPlaneLoc, light->GetFarPlane());
		if (lightMatLoc != -1) {
			glUniformMatrix4fv(lightMatLoc, 1, GL_FALSE, glm::value_ptr(lightMatrices[face]));
		}
		// Only what this face sees
		const Frustum faceFrustum = Frustum::CreateFrustumFromMatrix(lightMatrices[face]);
		scene.RenderAll(glm::mat4(1.0f), glm::mat4(1.0f), light->GetPosition(), nullptr, nullptr, 0, nullptr, 0, 0.0f, &faceFrustum, &omniShadowShader, sw, sh, this, 0, 0, 0, glm::vec4(0.0f), lightMatrices[face], gs, light->GetFarPlane());

		// Render GPU-Driven Instanced Groups
		auto& groups = scene.GetInstancedGroups();
		if (!groups.empty() && instancedCullShader.GetShaderID()) {
			instancedOmniShadowShader.UseShader();
			GLint instLightMatLoc = glGetUniformLocation(instancedOmniShadowShader.GetShaderID(), "lightMatrix");
			if (instLightMatLoc != -1) {
				glUniformMatrix4fv(instLightMatLoc, 1, GL_FALSE, glm::value_ptr(lightMatrices[face]));
			}
			
			for (auto* group : groups) {
				if (!group) continue;
				group->CullAndDrawShadowOmni(
					instancedCullShader.GetShaderID(),
					instancedOmniShadowShader,
					light->GetPosition(),
					light->GetFarPlane(),
					lightMatrices[face],
					light->GetPosition(),
					gs,
					time
				);
			}
		}
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glEnable(GL_CULL_FACE);
	glEnable(GL_BLEND);
}

void Renderer::RenderPass(const glm::mat4& projection, const glm::mat4& view,
						  const glm::vec3& cameraPos, SceneManager& scene,
						  DirectionalLight& mainLight,
						  PointLight* pointLights, unsigned int pointLightCount,
						  SpotLight* spotLights, unsigned int spotLightCount,
						  int fbw, int fbh, GLuint sceneDepthTexture, GLuint reflectionTexture, GLuint refractionTexture,
						  const Frustum* debugFrustum, const GraphicsSettings* gs)
{
	DebugOverlay* profiler = DebugOverlay::GetInstance();
	if (profiler) profiler->BeginObject("[Sky cubemap]", 0);
	UpdateProceduralSkybox(mainLight, gs, FrameTime());
	if (profiler) profiler->EndObject();

	// Reflection probes of the reflective objects: captured once, then a few faces per frame
	if (profiler) profiler->BeginObject("[Reflection probes]", 0);
	UpdateReflectionProbes(cameraPos, scene, mainLight, pointLights, pointLightCount, spotLights, spotLightCount, gs);
	if (profiler) profiler->EndObject();

	// The surroundings of the camera, for water reflections beyond what is on screen
	if (profiler) profiler->BeginObject("[Camera probe]", 0);
	UpdateCameraProbe(cameraPos, scene, mainLight, pointLights, pointLightCount, spotLights, spotLightCount, gs);
	if (profiler) profiler->EndObject();

	if (gs && gs->showWireframe) {
		glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
	} else {
		glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	}

	glViewport(0, 0, fbw, fbh);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_DEPTH_BUFFER_BIT);

	// Skybox (Render if Volumetric Sky is disabled)
	if (!gs || !gs->volumetricSkyEnabled) {
		glDisable(GL_BLEND);
		glDisable(GL_CULL_FACE);
		skybox.DrawSkybox(view, projection);
		glEnable(GL_CULL_FACE);
	}

	// Enable alpha blending for transparent materials (Unity-style Fade)
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	// Main shader
	mainShader.UseShader();

	// Safe defaults: ensure textureLayerCount=0 at frame start so the vertex shader
	// never reads stale state before any object has overridden it.
	GLint layerCountLoc = glGetUniformLocation(mainShader.GetShaderID(), "textureLayerCount");
	if (layerCountLoc != -1) glUniform1i(layerCountLoc, 0);

	glUniformMatrix4fv(uniformProjection, 1, GL_FALSE, glm::value_ptr(projection));
	glUniformMatrix4fv(uniformView, 1, GL_FALSE, glm::value_ptr(view));
	glUniform3f(uniformEyePosition, cameraPos.x, cameraPos.y, cameraPos.z);
	
	GLint clipPlaneLoc = glGetUniformLocation(mainShader.GetShaderID(), "clipPlane");
	if (clipPlaneLoc != -1) {
		glUniform4f(clipPlaneLoc, 0.0f, 0.0f, 0.0f, 1.0f);
	}

	mainShader.SetDirectionalLight(&mainLight);
	mainShader.SetPointLights(pointLights, pointLightCount, 4, 0);
	mainShader.SetSpotLights(spotLights, spotLightCount, 4 + pointLightCount, pointLightCount);
	
	// Cascade matrices, splits, texel sizes, shadow distance
	mainShader.SetCascadedShadows(mainLight);
	
	GLint vLoc = glGetUniformLocation(mainShader.GetShaderID(), "viewMatrix");
	if (vLoc != -1) {
		glUniformMatrix4fv(vLoc, 1, GL_FALSE, glm::value_ptr(view));
	}

	mainLight.GetShadowMap()->Read(GL_TEXTURE3);
	mainLight.GetShadowMap()->ReadColor(GL_TEXTURE20);
	mainShader.SetTexture(0);
	mainShader.SetNormalMap(1);
	mainShader.SetDirectionalShadowMap(3);
	mainShader.SetDirectionalShadowColorMap(20);

	// mainShader.Validate(); 
	
	// Scene objects with Frustum Culling
	Frustum liveFrustum = Frustum::CreateFrustumFromMatrix(projection * view);
	const Frustum* activeFrustum = debugFrustum ? debugFrustum : &liveFrustum;
	float time = FrameTime();

	// Pass instanced shaders to scene manager for GPU-driven rendering
	scene.SetCullShader(&instancedCullShader);
	scene.SetInstancedRenderShader(&instancedRenderShader);

	scene.RenderAll(projection, view, cameraPos, &mainLight, pointLights, pointLightCount, spotLights, spotLightCount, time, activeFrustum, nullptr, (float)fbw, (float)fbh, this, sceneDepthTexture, reflectionTexture, refractionTexture, glm::vec4(0, 0, 0, 1), glm::mat4(1.0f), gs);

	// Reset polygon mode after main render pass
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

	// Disable blending for overlays
	glDisable(GL_BLEND);
	// NOTE: Gizmo/icon rendering is handled in Application::Run()
}

void Renderer::ReflectionPass(const glm::mat4& projection, const glm::mat4& view,
							  const glm::vec3& cameraPos, SceneManager& scene,
							  DirectionalLight& mainLight,
							  PointLight* pointLights, unsigned int pointLightCount,
							  SpotLight* spotLights, unsigned int spotLightCount,
							  int fbw, int fbh, const glm::vec4& waterPlane, const GraphicsSettings* gs)
{
	if (gs && gs->showWireframe) {
		glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
	} else {
		glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	}

	glViewport(0, 0, fbw, fbh);
	glClear(GL_DEPTH_BUFFER_BIT);

	// Reflect camera across the water plane (level for a lake, following a river's slope)
	glm::mat4 reflectionMatrix = MirrorMatrix(waterPlane);
	glm::mat4 reflectedView = view * reflectionMatrix;

	glm::vec3 reflectedCamPos = glm::vec3(reflectionMatrix * glm::vec4(cameraPos, 1.0f));
	// Only what lies above the water (n.p + d > 0)
	const glm::vec4 reflectionClipPlane = waterPlane + glm::vec4(0.0f, 0.0f, 0.0f, 0.01f);

	// Under the water is clipped by the water's own surface (its height map), not the plane
	scene.UpdateWaterClipMap();
	scene.SetWaterClipActive(true, reflectedCamPos);
	// (bound below, after the skybox)

	// Flip face winding since reflection inverts the coordinate system
	glFrontFace(GL_CW);

	// Enable clip plane to only render above water
	glEnable(GL_CLIP_DISTANCE0);

	// Skybox (reflected) - Render if Volumetric Sky is disabled
	if (!gs || !gs->volumetricSkyEnabled) {
		glDisable(GL_BLEND);
		glDisable(GL_CULL_FACE);
		skybox.DrawSkybox(reflectedView, projection);
		glEnable(GL_CULL_FACE);
	}

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	// Main shader
	mainShader.UseShader();

	GLint layerCountLoc = glGetUniformLocation(mainShader.GetShaderID(), "textureLayerCount");
	if (layerCountLoc != -1) glUniform1i(layerCountLoc, 0);

	glUniformMatrix4fv(uniformProjection, 1, GL_FALSE, glm::value_ptr(projection));
	glUniformMatrix4fv(uniformView, 1, GL_FALSE, glm::value_ptr(reflectedView));
	glUniform3f(uniformEyePosition, reflectedCamPos.x, reflectedCamPos.y, reflectedCamPos.z);

	// Set clip plane: render only stuff ABOVE water (n.p + d > 0)
	GLint clipPlaneLoc = glGetUniformLocation(mainShader.GetShaderID(), "clipPlane");
	if (clipPlaneLoc != -1) {
		glUniform4fv(clipPlaneLoc, 1, glm::value_ptr(reflectionClipPlane));
	}
	scene.BindWaterClipMap();
	scene.SetWaterClipUniforms(mainShader.GetShaderID(), true);

	mainShader.SetDirectionalLight(&mainLight);
	mainShader.SetPointLights(pointLights, pointLightCount, 4, 0);
	mainShader.SetSpotLights(spotLights, spotLightCount, 4 + pointLightCount, pointLightCount);

	mainShader.SetCascadedShadows(mainLight);
	
	GLint vLoc = glGetUniformLocation(mainShader.GetShaderID(), "viewMatrix");
	if (vLoc != -1) {
		glUniformMatrix4fv(vLoc, 1, GL_FALSE, glm::value_ptr(reflectedView));
	}

	mainLight.GetShadowMap()->Read(GL_TEXTURE3);
	mainLight.GetShadowMap()->ReadColor(GL_TEXTURE20);
	mainShader.SetTexture(0);
	mainShader.SetNormalMap(1);
	mainShader.SetDirectionalShadowMap(3);
	mainShader.SetDirectionalShadowColorMap(20);

	Frustum frustum = Frustum::CreateFrustumFromMatrix(projection * reflectedView);
	float time = FrameTime();

	// Render opaque scene objects only (no transparent/water) with clip plane active
	scene.RenderAll(projection, reflectedView, reflectedCamPos, &mainLight, pointLights, pointLightCount, spotLights, spotLightCount, time, &frustum, nullptr, (float)fbw, (float)fbh, this, 0, 0, 0, reflectionClipPlane, glm::mat4(1.0f), gs);

	// Restore state
	scene.SetWaterClipActive(false);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glDisable(GL_CLIP_DISTANCE0);
	glFrontFace(GL_CCW);
	glDisable(GL_BLEND);

	// Reset clip plane to neutral on the main shader
	if (clipPlaneLoc != -1) {
		mainShader.UseShader(); // MUST BIND BEFORE SETTING UNIFORM
		glUniform4f(clipPlaneLoc, 0.0f, 0.0f, 0.0f, 1.0f);
	}
	scene.SetWaterClipUniforms(mainShader.GetShaderID(), false);
}

float Renderer::FrameTime() const
{
	return frameTime >= 0.0f ? frameTime : (float)glfwGetTime();
}

Shader* Renderer::GetInstancedShader(Shader* original)
{
	if (!original) return &instancedRenderShader;

	std::string vertPath = original->GetVertexPath();
	std::string fragPath = original->GetFragmentPath();
	if (vertPath.empty() || fragPath.empty()) return &instancedRenderShader;

	// Use combined path as key
	std::string cacheKey = vertPath + "||" + fragPath;
	if (instancedShaderCache.count(cacheKey)) {
		return instancedShaderCache[cacheKey];
	}

	// 1. Read the header template
	std::ifstream hFile("Assets/Shaders/instanced_header.glsl");
	std::string hSource = "";
	if (hFile.is_open()) {
		std::stringstream hStream;
		hStream << hFile.rdbuf();
		hFile.close();
		hSource = hStream.str();
	}

	// 2. Read the original vertex shader (includes resolved)
	std::string vSource = Shader::ReadFile(vertPath.c_str());
	if (vSource.empty()) return &instancedRenderShader;
	// 3. Robust Patching Logic for multi-stage pipelines
	auto patchSource = [&](std::string& src, int stageType, bool hasTessPipe = false) {
		// stageType: 0=VS, 1=TCS, 2=TES, 3=FS
		
		// Neutralize conflicting globals
		auto neutralize = [&](const std::string& target, const std::string& replacement) {
			size_t pos = 0;
			while ((pos = src.find(target, pos)) != std::string::npos) {
				src.replace(pos, target.length(), replacement);
				pos += replacement.length();
			}
		};

		neutralize("uniform mat4 model", "uniform mat4 _unused_model");
		neutralize("in mat4 instanceMatrix", "in mat4 _unused_inst");
		neutralize("attribute mat4 instanceMatrix", "attribute mat4 _unused_inst2");
		neutralize("modelMatrix = instanceMatrix;", "modelMatrix = model; // GPU-driven override");
		neutralize("out float vFadeFactor;", "// Redefined by header");
		neutralize("in float vFadeFactor;", "// Redefined by header");
		neutralize("varying float vFadeFactor;", "// Redefined by header");
		neutralize("vFadeFactor = 0.0;", "// vFadeFactor set by ResolveInstancedModelMatrix()");
		neutralize("vIsSelected = 0.0;", "// vIsSelected set by ResolveInstancedModelMatrix()");

		// Update version and prepend header
		size_t vPos = src.find("#version");
		if (vPos != std::string::npos) {
			size_t eol = src.find("\n", vPos);
			src.replace(vPos, eol - vPos, "#version 430 core");
			
			eol = src.find("\n", vPos);
			std::string injection = "\n";
			if (stageType == 0) injection += "#define IS_VERTEX_SHADER\n";
			else if (stageType == 1) injection += "#define IS_TCS\n";
			else if (stageType == 2) injection += "#define IS_TES\n";
			else if (stageType == 3) injection += "#define IS_FRAG\n";
			
			if (hasTessPipe) injection += "#define HAS_TESSELLATION\n";
			injection += hSource + "\n";
			src.insert(eol + 1, injection);
		}

		// Inject main() logic
		size_t mainPos = src.find("void main()");
		if (mainPos != std::string::npos) {
			mainPos = src.find("{", mainPos);
			if (mainPos != std::string::npos) {
				std::string logic = "\n";
				if (stageType == 0) { // VS
					logic += "    mat4 model; model = ResolveInstancedModelMatrix();\n";
					logic += "    vData.vFadeFactor = _instanceFadeFactor;\n";
					logic += "    vData.iInstanceID = gl_InstanceID;\n";
					logic += "    vIsSelected = _instanceIsSelected;\n";
					if (hasTessPipe) logic += "    vFadeFactor = _instanceFadeFactor;\n"; 
				} else if (stageType == 1) { // TCS
					logic += "    vDataOut[gl_InvocationID].iInstanceID = vDataIn[gl_InvocationID].iInstanceID;\n";
					logic += "    vDataOut[gl_InvocationID].vFadeFactor = vDataIn[gl_InvocationID].vFadeFactor;\n";
				} else if (stageType == 2) { // TES
					logic += "    mat4 model; model = ResolveInstancedModelMatrix();\n";
					logic += "    vData.vFadeFactor = _instanceFadeFactor;\n";
					logic += "    vData.iInstanceID = vDataIn[0].iInstanceID;\n";
				}
				src.insert(mainPos + 1, logic);
			}
		}
	};

	// 5. Handle Tessellation if the original shader has it
	bool hasTess = original && original->HasTessellation();

	// 4. Patch Vertex Shader
	patchSource(vSource, 0, hasTess);

	std::string tcsSource = "";
	std::string tesSource = "";
	if (hasTess) {
		tcsSource = original->ReadFile(original->GetTCSPath().c_str());
		tesSource = original->ReadFile(original->GetTESPath().c_str());

		patchSource(tcsSource, 1, true);
		patchSource(tesSource, 2, true);
	}

	// 7. Create the hybrid shader
	Shader* hybrid = new Shader();
	std::string fSource = Shader::ReadFile(fragPath.c_str());
	if (fSource.empty()) { delete hybrid; return &instancedRenderShader; }

	// 6. Patch Fragment Shader
	patchSource(fSource, 3, hasTess);

	if (hasTess) {
		hybrid->CreateFromString(vSource.c_str(), tcsSource.c_str(), tesSource.c_str(), fSource.c_str());
	} else {
		hybrid->CreateFromString(vSource.c_str(), fSource.c_str());
	}

	ServiceLocator::GetAssetManager()->RegisterShader(hybrid->GetShaderID(), "Instanced Hybrid: " + cacheKey);

	printf("[Renderer] Created 'Instancified' hybrid: %s%s\n", cacheKey.c_str(), hasTess ? " (Tessellation)" : "");
	
#ifdef _DEBUG	// To read what the patching made
	std::ofstream dbg("debug_patched_shader.vert");
	dbg << vSource;
	dbg.close();
	if (hasTess) {
		std::ofstream dbgT("debug_patched_shader.tes");
		dbgT << tesSource;
		dbgT.close();
	}
#endif
	
	instancedShaderCache[cacheKey] = hybrid;
	return hybrid;
}

// =====================================================================
// Reflection probes: one cubemap per reflective object
// =====================================================================

bool Renderer::GetReflectionProbe(const GameObject* obj, glm::vec3& position, glm::vec3& boxMin, glm::vec3& boxMax) const
{
	auto it = probes.find(obj);
	if (it == probes.end() || it->second.facesCaptured == 0) return false;
	position = it->second.position;
	boxMin = it->second.boxMin;
	boxMax = it->second.boxMax;
	return true;
}

void Renderer::UpdateReflectionProbes(const glm::vec3& cameraPos, SceneManager& scene,
	DirectionalLight& mainLight, PointLight* pointLights, unsigned int pointLightCount,
	SpotLight* spotLights, unsigned int spotLightCount, const GraphicsSettings* gs)
{
	// The reflective objects, and the box everything visible fits in (the proxy the reflections
	// are parallax-corrected against: the floor reflects the walls where they are)
	std::vector<GameObject*> reflective;
	glm::vec3 sceneMin(FLT_MAX), sceneMax(-FLT_MAX);
	// What the probes show, as a hash: the lights and where every object is. While it stays the
	// same nothing is re-captured (a still scene costs nothing); when it changes, every face is
	// refreshed again at the per-frame budget.
	uint64_t signature = 1469598103934665603ull;
	auto Mix = [&](const float* v, int n) {
		for (int i = 0; i < n; i++) {
			uint32_t bits;
			std::memcpy(&bits, &v[i], 4);
			signature = (signature ^ bits) * 1099511628211ull;
		}
	};
	Mix(&(*mainLight.GetDirectionPtr())[0], 3);
	glm::vec3 litColours[2] = { mainLight.GetRenderColour(), mainLight.GetAmbientRenderColour() };
	Mix(&litColours[0][0], 6);
	Mix(mainLight.GetAmbientIntensityPtr(), 1);
	Mix(mainLight.GetDiffuseIntensityPtr(), 1);
	for (unsigned int i = 0; i < pointLightCount; i++) {
		Mix(&(*pointLights[i].GetPositionPtr())[0], 3);
		Mix(&(*pointLights[i].GetColourPtr())[0], 3);
	}
	for (unsigned int i = 0; i < spotLightCount; i++) {
		Mix(&(*spotLights[i].GetPositionPtr())[0], 3);
		Mix(&(*spotLights[i].GetColourPtr())[0], 3);
	}
	for (auto* obj : scene.GetObjects()) {
		if (!obj || !obj->GetVisible()) continue;
		glm::vec3 bmin, bmax;
		obj->GetWorldBounds(bmin, bmax);
		Mix(&bmin[0], 3);
		Mix(&bmax[0], 3);
		if (bmin.x <= bmax.x && std::isfinite(bmin.x) && std::isfinite(bmax.x)) {
			sceneMin = glm::min(sceneMin, bmin);
			sceneMax = glm::max(sceneMax, bmax);
		}
		if (obj->GetMaterial() && obj->GetMaterial()->GetReflectivity() > 0.0f) reflective.push_back(obj);
	}
	for (auto& [o, p] : probes) p.seen = false;

	// Where a probe captures from: the object's centre; a flat one (floor, mirror) from just in
	// front of it, on the camera's side. Its proxy box: the scene around it, at most 400 m away.
	auto Place = [&](GameObject* obj, ReflectionProbe& p) {
		glm::vec3 bmin, bmax;
		obj->GetWorldBounds(bmin, bmax);
		glm::vec3 center = (bmin + bmax) * 0.5f, size = bmax - bmin;
		int thin = 0;
		for (int a = 1; a < 3; a++) if (size[a] < size[thin]) thin = a;
		float largest = std::max(size.x, std::max(size.y, size.z));
		glm::vec3 pos = center;
		if (size[thin] < largest * 0.15f) {
			float side = cameraPos[thin] >= center[thin] ? 1.0f : -1.0f;
			pos[thin] = (side > 0.0f ? bmax[thin] : bmin[thin]) + side * std::clamp(largest * 0.05f, 0.5f, 2.0f);
		}
		p.position = pos;
		glm::vec3 lo = sceneMin.x <= sceneMax.x ? sceneMin : pos - 400.0f;
		glm::vec3 hi = sceneMin.x <= sceneMax.x ? sceneMax : pos + 400.0f;
		p.boxMin = glm::min(glm::max(lo, pos - 400.0f), pos - 0.5f) - 0.05f;
		p.boxMax = glm::max(glm::min(hi, pos + 400.0f), pos + 0.5f) + 0.05f;
	};
	auto Mips = [&](GameObject* obj) {
		glBindTexture(GL_TEXTURE_CUBE_MAP, obj->GetCustomCubemapID());
		glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
		glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
	};

	// A new probe: all six faces at once (it appears with the scene, while loading)
	std::vector<GameObject*> fresh;
	for (auto* obj : reflective) {
		ReflectionProbe& p = probes[obj];
		p.seen = true;
		if (obj->GetCustomCubemapID() != 0 && p.facesCaptured > 0) continue;
		Place(obj, p);
		for (int face = 0; face < 6; face++)
			CaptureProbeFace(obj, p.position, face, scene, mainLight, pointLights, pointLightCount, spotLights, spotLightCount, gs);
		Mips(obj);
		p.facesCaptured = 6;
		p.dirtyFaces = 0;
		fresh.push_back(obj);
	}
	for (auto it = probes.begin(); it != probes.end();) {
		if (it->second.seen) ++it; else it = probes.erase(it); // Its object is gone or hidden
	}

	// The scene changed (a light, an object moved): every face shows an older state now
	if (signature != probeSceneSignature) {
		probeSceneSignature = signature;
		for (auto* obj : reflective)
			if (std::find(fresh.begin(), fresh.end(), obj) == fresh.end()) probes[obj].dirtyFaces = 0x3F;
	}

	// Then a few out-of-date faces per frame, round-robin: changes show up in the reflections
	// within a fraction of a second, for the cost of 1-2 small views (and none in a still scene)
	int budget = gs ? std::max(gs->probeFacesPerFrame, 0) : 2;
	int total = (int)reflective.size() * 6;
	std::vector<GameObject*> touched;
	for (int tries = 0; budget > 0 && tries < total; tries++) {
		int index = (int)(probeCursor++ % (uint32_t)total);
		GameObject* obj = reflective[index / 6];
		int face = index % 6;
		ReflectionProbe& p = probes[obj];
		if (!(p.dirtyFaces & (1 << face))) continue;
		if (p.dirtyFaces == 0x3F) Place(obj, p); // A new round: from where the object is now
		CaptureProbeFace(obj, p.position, face, scene, mainLight, pointLights, pointLightCount, spotLights, spotLightCount, gs);
		p.dirtyFaces &= ~(1 << face);
		budget--;
		if (std::find(touched.begin(), touched.end(), obj) == touched.end()) touched.push_back(obj);
	}
	for (auto* obj : touched) Mips(obj);
}

void Renderer::CaptureProbeFace(GameObject* obj, const glm::vec3& capturePos, int face, SceneManager& scene,
	DirectionalLight& mainLight, PointLight* pointLights, unsigned int pointLightCount,
	SpotLight* spotLights, unsigned int spotLightCount, const GraphicsSettings* gs)
{
	if (!obj) return;
	GLuint cubemapId = obj->GetCustomCubemapID();
	GLuint cubemapFBO = obj->GetCustomCubemapFBO();
	GLuint cubemapDepthRBO = obj->GetCustomCubemapDepthRBO();

	// Lazy init: HDR cubemap with mips (rough reflections read the blurred levels)
	if (cubemapId == 0) {
		int levels = 1 + (int)std::floor(std::log2((float)PROBE_SIZE));
		glGenTextures(1, &cubemapId);
		glBindTexture(GL_TEXTURE_CUBE_MAP, cubemapId);
		glTexStorage2D(GL_TEXTURE_CUBE_MAP, levels, GL_RGBA16F, PROBE_SIZE, PROBE_SIZE);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
		glBindTexture(GL_TEXTURE_CUBE_MAP, 0);

		glGenFramebuffers(1, &cubemapFBO);
		glGenRenderbuffers(1, &cubemapDepthRBO);
		glBindRenderbuffer(GL_RENDERBUFFER, cubemapDepthRBO);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, PROBE_SIZE, PROBE_SIZE);
		GLint oldFbo = 0;
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
		glBindFramebuffer(GL_FRAMEBUFFER, cubemapFBO);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, cubemapDepthRBO);
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)oldFbo);

		obj->SetCustomCubemapID(cubemapId);
		obj->SetCustomCubemapFBO(cubemapFBO);
		obj->SetCustomCubemapDepthRBO(cubemapDepthRBO);
	}

	RenderCubemapFace(cubemapId, cubemapFBO, capturePos, face, scene, obj, mainLight, pointLights, pointLightCount,
		spotLights, spotLightCount, gs, false);
}

void Renderer::RenderCubemapFace(GLuint cubemapId, GLuint cubemapFBO, const glm::vec3& capturePos, int face, SceneManager& scene,
	GameObject* exclude, DirectionalLight& mainLight, PointLight* pointLights, unsigned int pointLightCount,
	SpotLight* spotLights, unsigned int spotLightCount, const GraphicsSettings* gs, bool skyAlphaZero)
{
	static const glm::vec3 dirs[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
	static const glm::vec3 ups[6] = { {0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0} };
	const glm::mat4 captureProj = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 1000.0f);
	const glm::mat4 captureView = glm::lookAt(capturePos, capturePos + dirs[face], ups[face]);

	GLint oldFBO = 0, oldViewport[4];
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFBO);
	glGetIntegerv(GL_VIEWPORT, oldViewport);
	isRenderingCubemap = true;

	glBindFramebuffer(GL_FRAMEBUFFER, cubemapFBO);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, cubemapId, 0);
	glViewport(0, 0, PROBE_SIZE, PROBE_SIZE);
	glClearColor(0.0f, 0.0f, 0.0f, skyAlphaZero ? 0.0f : 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);

	// The sky behind everything (its alpha left as cleared when the scene is told apart)
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	if (skyAlphaZero) glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
	if (!gs || !gs->volumetricSkyEnabled) skybox.DrawSkybox(captureView, captureProj);
	else skybox.DrawSkyboxFromCubemap(proceduralSkyTextureId, captureView, captureProj);
	if (skyAlphaZero) glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glEnable(GL_CULL_FACE);

	// The scene (no shadow re-render, no water); alpha accumulates its coverage
	scene.SetExcludeObject(exclude);
	glEnable(GL_BLEND);
	if (skyAlphaZero) glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	else glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	Frustum faceFrustum = Frustum::CreateFrustumFromMatrix(captureProj * captureView);
	scene.RenderAll(
		captureProj, captureView, capturePos,
		&mainLight, pointLights, pointLightCount, spotLights, spotLightCount,
		FrameTime(), &faceFrustum, nullptr,
		(float)PROBE_SIZE, (float)PROBE_SIZE,
		this, 0, 0, 0,
		glm::vec4(0, 0, 0, 1), glm::mat4(1.0f), gs);
	glDisable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	scene.SetExcludeObject(nullptr);

	isRenderingCubemap = false;
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)oldFBO);
	glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

void Renderer::UpdateCameraProbe(const glm::vec3& cameraPos, SceneManager& scene, DirectionalLight& mainLight,
	PointLight* pointLights, unsigned int pointLightCount, SpotLight* spotLights, unsigned int spotLightCount,
	const GraphicsSettings* gs)
{
	if (!scene.HasWater()) return;	// Nothing else reads it
	CameraProbe& p = cameraProbe;
	if (p.cubemap == 0) {
		int levels = 1 + (int)std::floor(std::log2((float)PROBE_SIZE));
		glGenTextures(1, &p.cubemap);
		glBindTexture(GL_TEXTURE_CUBE_MAP, p.cubemap);
		glTexStorage2D(GL_TEXTURE_CUBE_MAP, levels, GL_RGBA16F, PROBE_SIZE, PROBE_SIZE);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
		glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
		glGenFramebuffers(1, &p.fbo);
		glGenRenderbuffers(1, &p.depth);
		glBindRenderbuffer(GL_RENDERBUFFER, p.depth);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, PROBE_SIZE, PROBE_SIZE);
		GLint oldFbo = 0;
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
		glBindFramebuffer(GL_FRAMEBUFFER, p.fbo);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, p.depth);
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)oldFbo);
	}

	// A new round from where the camera is: it moved away, or the light / clouds had time to change
	double now = FrameTime();
	bool moved = glm::distance(cameraPos, p.position) > 8.0f;
	if (p.dirtyFaces == 0 && (moved || now - p.roundStarted > 3.0)) {
		p.position = cameraPos;
		p.dirtyFaces = 0x3F;
		p.roundStarted = now;
	}
	if (p.dirtyFaces == 0) return;

	// The first round all at once (nothing to show before), then one face per frame
	int budget = p.facesCaptured < 6 ? 6 : 1;
	for (int face = 0; face < 6 && budget > 0; face++) {
		if (!(p.dirtyFaces & (1 << face))) continue;
		RenderCubemapFace(p.cubemap, p.fbo, p.position, face, scene, nullptr, mainLight, pointLights, pointLightCount,
			spotLights, spotLightCount, gs, true);
		p.dirtyFaces &= ~(1 << face);
		p.facesCaptured = std::min(6, p.facesCaptured + 1);
		budget--;
	}
	glBindTexture(GL_TEXTURE_CUBE_MAP, p.cubemap);
	glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
	glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
}

void Renderer::UpdateProceduralSkybox(DirectionalLight& mainLight, const GraphicsSettings* gs, float time)
{
	if (!gs || !gs->volumetricSkyEnabled) return;

	// 1. Create FBO and Quad VAO/VBO if not initialized
	if (skyboxFBO == 0) {
		glGenFramebuffers(1, &skyboxFBO);
	}
	if (skyboxQuadVAO == 0) {
		float quadVertices[] = {
			-1.0f,  1.0f, 0.0f, 0.0f, 1.0f,
			-1.0f, -1.0f, 0.0f, 0.0f, 0.0f,
			 1.0f,  1.0f, 0.0f, 1.0f, 1.0f,
			 1.0f, -1.0f, 0.0f, 1.0f, 0.0f,
		};
		glGenVertexArrays(1, &skyboxQuadVAO);
		glGenBuffers(1, &skyboxQuadVBO);
		glBindVertexArray(skyboxQuadVAO);
		glBindBuffer(GL_ARRAY_BUFFER, skyboxQuadVBO);
		glBufferData(GL_ARRAY_BUFFER, sizeof(quadVertices), &quadVertices, GL_STATIC_DRAW);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)0);
		glEnableVertexAttribArray(1);
		glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), (void*)(3 * sizeof(float)));
		glBindVertexArray(0);
	}

	// 2. Set viewport to match the cubemap size
	GLint oldViewport[4];
	glGetIntegerv(GL_VIEWPORT, oldViewport);
	glViewport(0, 0, 256, 256);

	GLint oldFBO = 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFBO);

	// 3. Bind FBO and disable testing/blending for screen-space draw
	glBindFramebuffer(GL_FRAMEBUFFER, skyboxFBO);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);

	// 4. Select shader
	Shader* skyShader = nullptr;
	if (gs->skyboxType == SkyboxType::Atmospheric) {
		skyShader = &volumetricSkyShader;
	} else if (gs->skyboxType == SkyboxType::Universe) {
		skyShader = &universeSkyShader;
	}
	if (!skyShader) {
		glEnable(GL_DEPTH_TEST);
		glEnable(GL_BLEND);
		glBindFramebuffer(GL_FRAMEBUFFER, oldFBO);
		glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
		return;
	}

	skyShader->UseShader();

	// 5. Setup Projection and View matrices for the 6 faces
	glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f);
	glm::mat4 invProj = glm::inverse(proj);

	glm::mat4 views[] = {
		glm::lookAt(glm::vec3(0.0f), glm::vec3( 1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)), // POSITIVE_X
		glm::lookAt(glm::vec3(0.0f), glm::vec3(-1.0f,  0.0f,  0.0f), glm::vec3(0.0f, -1.0f,  0.0f)), // NEGATIVE_X
		glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  1.0f,  0.0f), glm::vec3(0.0f,  0.0f,  1.0f)), // POSITIVE_Y
		glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f, -1.0f,  0.0f), glm::vec3(0.0f,  0.0f, -1.0f)), // NEGATIVE_Y
		glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f,  1.0f), glm::vec3(0.0f, -1.0f,  0.0f)), // POSITIVE_Z
		glm::lookAt(glm::vec3(0.0f), glm::vec3( 0.0f,  0.0f, -1.0f), glm::vec3(0.0f, -1.0f,  0.0f))  // NEGATIVE_Z
	};

	// 6. Upload common uniforms
	glUniform1f(glGetUniformLocation(skyShader->GetShaderID(), "time"), time);
	if (gs->skyboxType == SkyboxType::Atmospheric) {
		glm::vec3 sunDir = *mainLight.GetDirectionPtr();
		glm::vec3 dirToSun = -glm::normalize(sunDir);
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "sunDir"), 1, glm::value_ptr(dirToSun));
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "sunColor"), 1, glm::value_ptr(*mainLight.GetColourPtr()));
		glUniform1i(glGetUniformLocation(skyShader->GetShaderID(), "cloudsEnabled"), gs->cloudsEnabled ? 1 : 0);
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "zenithDay"), 1, glm::value_ptr(gs->zenithDay));
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "horizonDay"), 1, glm::value_ptr(gs->horizonDay));
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "zenithSunset"), 1, glm::value_ptr(gs->zenithSunset));
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "horizonSunset"), 1, glm::value_ptr(gs->horizonSunset));
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "zenithNight"), 1, glm::value_ptr(gs->zenithNight));
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "horizonNight"), 1, glm::value_ptr(gs->horizonNight));
		glUniform1i(glGetUniformLocation(skyShader->GetShaderID(), "physicalAtmosphere"), gs->physicalAtmosphere ? 1 : 0);
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "cameraWorldPos"), 1, glm::value_ptr(skyCameraPos));
		atmosphere.Bind(skyShader->GetShaderID());
		if (clouds) clouds->Bind(skyShader->GetShaderID(), *gs, time);
	} else {
		glUniform1f(glGetUniformLocation(skyShader->GetShaderID(), "starDensity"), gs->universeStarDensity);
		glUniform1f(glGetUniformLocation(skyShader->GetShaderID(), "starBrightness"), gs->universeStarBrightness);
		glUniform1f(glGetUniformLocation(skyShader->GetShaderID(), "nebulaIntensity"), gs->universeNebulaIntensity);
		glUniform1f(glGetUniformLocation(skyShader->GetShaderID(), "universeSpeed"), gs->universeSpeed);
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "nebulaColor1"), 1, glm::value_ptr(gs->universeNebulaColor1));
		glUniform3fv(glGetUniformLocation(skyShader->GetShaderID(), "nebulaColor2"), 1, glm::value_ptr(gs->universeNebulaColor2));
	}

	glBindVertexArray(skyboxQuadVAO);

	// Time slicing (Unity's "Individual faces" for realtime reflection probes): one face per
	// frame, all six at once when the sun or the sky settings changed
	SkyCubemapState state;
	std::memset(&state, 0, sizeof(state));
	state.skyboxType = (int)gs->skyboxType;
	state.cloudsEnabled = gs->cloudsEnabled ? 1 : 0;
	state.cloudsDensity = gs->cloudsDensity;
	state.cloudsLayer = gs->cloudsLayer;
	state.cloudsHigh = gs->cloudsHigh;
	state.cloudsSpeed = gs->cloudsSpeed;
	state.cloudsSharpness = gs->cloudsSharpness;
	state.atmosphere[0] = gs->physicalAtmosphere ? 1.0f : 0.0f;
	state.atmosphere[1] = gs->atmosphereVisibility;
	state.atmosphere[2] = gs->skyIntensity;
	state.atmosphere[3] = std::floor(skyCameraPos.y / 50.0f); // The sky seen from another altitude
	state.sunDir = *mainLight.GetDirectionPtr();
	state.sunColour = *mainLight.GetColourPtr();
	state.colours[0] = gs->zenithDay;     state.colours[1] = gs->horizonDay;
	state.colours[2] = gs->zenithSunset;  state.colours[3] = gs->horizonSunset;
	state.colours[4] = gs->zenithNight;   state.colours[5] = gs->horizonNight;
	state.universe[0] = gs->universeStarDensity;     state.universe[1] = gs->universeStarBrightness;
	state.universe[2] = gs->universeNebulaIntensity; state.universe[3] = gs->universeSpeed;
	state.nebula[0] = gs->universeNebulaColor1;
	state.nebula[1] = gs->universeNebulaColor2;
	state.cloudsReady = clouds && clouds->Ready() ? 1 : 0;
	bool allFaces = !skyCubemapValid || std::memcmp(&state, &lastSkyState, sizeof(state)) != 0;
	lastSkyState = state;
	skyCubemapValid = true;
	int firstFace = allFaces ? 0 : skyCubemapFace;
	int faceCount = allFaces ? 6 : 1;
	skyCubemapFace = (skyCubemapFace + 1) % 6;

	for (int f = 0; f < faceCount; f++) {
		int i = (firstFace + f) % 6;
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, proceduralSkyTextureId, 0);
		glClear(GL_COLOR_BUFFER_BIT);

		glm::mat4 invView = glm::inverse(views[i]);
		glUniformMatrix4fv(glGetUniformLocation(skyShader->GetShaderID(), "invProjection"), 1, GL_FALSE, glm::value_ptr(invProj));
		glUniformMatrix4fv(glGetUniformLocation(skyShader->GetShaderID(), "invView"), 1, GL_FALSE, glm::value_ptr(invView));

		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	}

	// Blurred levels for rough reflections (they also average out the clouds' per-texel jitter)
	glBindTexture(GL_TEXTURE_CUBE_MAP, proceduralSkyTextureId);
	glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
	glBindTexture(GL_TEXTURE_CUBE_MAP, 0);

	glBindVertexArray(0);
	glEnable(GL_DEPTH_TEST);
	glEnable(GL_BLEND);
	glBindFramebuffer(GL_FRAMEBUFFER, oldFBO);
	glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
}

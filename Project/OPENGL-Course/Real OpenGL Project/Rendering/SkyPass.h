#pragma once

#include <GL/glew.h>
#include <glm/glm.hpp>
#include <functional>

#include "Rendering/Shader.h"

class Atmosphere;

/**
 * @class SkyPass
 * @brief The ray-marched sky of one view (the viewport, a planar reflection), at a fraction of its cost.
 *
 * The clouds are marched at a reduced resolution, every frame through another point of each pixel.
 * The frames are gathered by view direction into a full-resolution image (sky_temporal.frag), so a
 * still or slowly turning view ends up as sharp as one marched in full. Then the sun's disc, the
 * moon and the stars are drawn on it, behind the clouds (sky_composite.frag). One instance per view:
 * each keeps its own history.
 */
class SkyPass
{
public:
	/// Binds the sky shader with its uniforms: inverse projection, inverse view, jitter frame
	using BindSky = std::function<void(const glm::mat4& invProjection, const glm::mat4& invView, int frame)>;

	/// What stands in the sky beyond the clouds. Null atmosphere: nothing is drawn over the sky
	struct Celestial
	{
		const Atmosphere* atmosphere = nullptr;
		glm::vec3 toSun = glm::vec3(0.0f, 1.0f, 0.0f);
		glm::vec3 cameraPos = glm::vec3(0.0f);
		float time = 0.0f;
		float sunSize = 1.0f;	// Times the real sun's
		float sunGlow = 1.0f;	// The bright air close around it
	};

	void Init();
	void Shutdown();

	/**
	 * @brief Draws the sky over the whole target (depth untouched).
	 * @param cloudDrift How far the wind has carried the clouds (WindSystem::GetCloudDrift).
	 * @param resolutionDivisor The march runs at 1 / divisor of the target's width and height.
	 */
	void Render(GLuint targetFBO, int width, int height, const glm::mat4& projection, const glm::mat4& view,
		const BindSky& bindSky, const Celestial& celestial, const glm::vec2& cloudDrift, const std::function<void()>& renderQuad, int resolutionDivisor = 2);

	/// Forgets the accumulated frames (camera cut, the view was not drawn for a while)
	void InvalidateHistory() { historyValid = false; }

	/// The accumulated sky (rgb, a = cloud transmittance), 0 before the first frame
	GLuint GetTexture() const { return historyValid ? history[historyIndex] : 0; }

private:
	void Allocate(int width, int height, int marchedWidth, int marchedHeight);

	Shader temporalShader, compositeShader;
	GLuint marchFBO = 0, marchTexture = 0, distanceTexture = 0;
	GLuint historyFBO[2] = { 0, 0 }, history[2] = { 0, 0 };
	int marchWidth = 0, marchHeight = 0;
	int fullWidth = 0, fullHeight = 0;
	int historyIndex = 0;            // Written last
	bool historyValid = false;
	glm::mat4 prevViewProjRot = glm::mat4(1.0f);
	glm::vec3 prevCamera = glm::vec3(0.0f);
	glm::vec2 prevCloudDrift = glm::vec2(0.0f);
	unsigned int frame = 0;
	int gathered = 0;                // Frames in the history
};

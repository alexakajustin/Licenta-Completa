#pragma once

#include <GL/glew.h>
#include <glm/glm.hpp>
#include <functional>

#include "Rendering/Shader.h"
#include "Rendering/TemporalAA.h"

class SceneManager;

/**
 * @class PlanarReflection
 * @brief The mirror image of the scene in the water nearest the camera (water_common.glsl reads it).
 *
 *  - the plane: the water surface's own height and slope around the camera (level for a lake,
 *    downhill for a river), smoothed over time so vertex steps do not show,
 *  - skipped while no water can be seen: none inside the view, or none of its pixels passed the
 *    depth test for a while (occlusion queries read frames later, never waited for). Water that
 *    comes into view is mirrored from its first frame,
 *  - HDR colour (RGBA16F) with mips and anisotropic filtering, so bright sky keeps its range and
 *    the water averages all a pixel mirrors; alpha: how far that is (water_mirror_distance.frag),
 *    in a form that can be averaged too. Clamped at the edges,
 *  - rendered with a slightly wider view than the camera's (rays the ripples turn past the
 *    screen's edge still find something),
 *  - with a temporal history of its own (TemporalAA): the dithered fades between LODs and the thin
 *    leaves are averaged in the mirror itself, before the water looks it up. The view's own history
 *    cannot do it: the water moves over them, so they came out as a flickering screen of dots.
 */
class PlanarReflection
{
public:
	~PlanarReflection();
	void Shutdown();

	/**
	 * @brief Finds the water and its plane, decides whether to render this frame. Once per frame.
	 * @return False: no mirror this frame (GetColour() is 0; the water falls back to screen space).
	 */
	bool Update(SceneManager& scene, const glm::vec3& cameraPos, const glm::mat4& projection, const glm::mat4& view, float deltaTime);

	/**
	 * @brief Renders the mirror. After Update() returned true.
	 * @param renderQuad Draws the full-screen quad (the temporal resolve).
	 * @param drawSky   Draws the sky into the bound framebuffer (fbo, w, h), seen from this (mirrored) view.
	 * @param drawScene Draws the scene mirrored in GetPlane(), the camera's own view given with this projection
	 *                  (Renderer::ReflectionPass).
	 */
	void Render(SceneManager& scene, const glm::mat4& projection, const glm::mat4& view, int width, int height,
		const std::function<void()>& renderQuad,
		const std::function<void(GLuint fbo, int w, int h, const glm::mat4& projection, const glm::mat4& mirroredView)>& drawSky,
		const std::function<void(const glm::mat4& projection, int w, int h)>& drawScene);

	/// Camera cut, scene load: the next frame starts a new history
	void InvalidateHistory() { taa.Invalidate(); }

	bool IsActive() const { return active; }
	GLuint GetColour() const { return active ? colour : 0; }
	GLuint GetDepth() const { return active ? depth : 0; }
	const glm::vec4& GetPlane() const { return plane; }
	int GetWidth() const { return targetWidth; }
	int GetHeight() const { return targetHeight; }

private:
	void Allocate(int width, int height);

	void StoreDistance(const glm::mat4& projection);

	GLuint fbo = 0, colour = 0, depth = 0;
	GLuint distanceFbo = 0, emptyVao = 0;	// The colour alone: the depth is read while alpha is written
	Shader distanceShader;
	TemporalAA taa;
	bool loaded = false;					// distanceShader and taa
	int targetWidth = 0, targetHeight = 0;
	bool active = false;
	bool waterWasInView = false;
	int framesSinceInView = 0;
	glm::vec4 plane = glm::vec4(0.0f, 1.0f, 0.0f, 1.0e9f);	// None: far below everything
	float smoothedHeight = -1.0e9f;
	glm::vec2 smoothedSlope = glm::vec2(0.0f);
};

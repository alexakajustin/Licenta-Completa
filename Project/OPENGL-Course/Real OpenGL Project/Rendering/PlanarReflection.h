#pragma once

#include <GL/glew.h>
#include <glm/glm.hpp>
#include <functional>

#include "Rendering/Shader.h"
#include "Rendering/TemporalAA.h"
#include "Rendering/WaterMirrorLevel.h"

class SceneManager;

/**
 * @class PlanarReflection
 * @brief The mirror image of the scene in the water (water_common.glsl reads it).
 *
 *  - the plane: level, at the height most of the water that is seen lies at (WaterMirrorLevel.h).
 *    When that becomes another water, the mirror made so far stays and the new one fades in over it:
 *    each is looked up with the camera and plane it was made with. A mirror that starts anew fades
 *    in too,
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
	void InvalidateHistory();

	bool IsActive() const { return active; }
	GLuint GetColour() const { return active ? images[now].colour : 0; }
	GLuint GetDepth() const { return active ? images[now].depth : 0; }
	const glm::vec4& GetPlane() const { return plane; }
	float GetBlend() const { return blend; }		// This mirror's share, the rest is the one before it
	float GetPresence() const { return presence; }	// Both, against what the water shows without a mirror
	int GetWidth() const { return images[now].width; }
	int GetHeight() const { return images[now].height; }

private:
	struct Image {
		GLuint fbo = 0, colour = 0, depth = 0;
		GLuint distanceFbo = 0;				// The colour alone: the depth is read while alpha is written
		int width = 0, height = 0;
		int frames = 0;						// Rendered since it was started
		glm::vec4 plane = glm::vec4(0.0f, 1.0f, 0.0f, 1.0e9f);
		glm::mat4 viewProj = glm::mat4(1.0f);
	};
	static void Allocate(Image& image, int width, int height);
	static void Release(Image& image);

	void StoreDistance(const Image& image, const glm::mat4& projection);

	Image images[2];						// This water's mirror and the one before it
	int now = 0;
	float blend = 1.0f, presence = 1.0f;
	WaterMirrorLevel level;
	GLuint emptyVao = 0;
	Shader distanceShader;
	TemporalAA taa;
	bool loaded = false;					// distanceShader and taa
	bool active = false;
	bool waterWasInView = false;
	int framesSinceInView = 0;
	glm::vec4 plane = glm::vec4(0.0f, 1.0f, 0.0f, 1.0e9f);	// None: far below everything
};
